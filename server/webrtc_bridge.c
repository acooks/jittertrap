/*
 * webrtc_bridge.c - WebRTC bridge for in-browser video playback
 *
 * Converts RTP streams from the tap to WebRTC for browser playback.
 * Uses libdatachannel for WebRTC stack (DTLS, SRTP, ICE, SDP).
 */

#include "webrtc_bridge.h"

#ifdef ENABLE_WEBRTC_PLAYBACK

#include <rtc/rtc.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <pthread.h>
#include <syslog.h>
#include <ctype.h>

#include "flow.h"
#include "rtp_frame.h"

#define MAX_VIEWERS 8
#define FKEY_MAX_LEN 256

/* Sent packets kept in case the browser asks for them again: enough for the
 * largest frame, in libdatachannel's fragments of about 1220 bytes */
#define NACK_HISTORY 2048
_Static_assert(NACK_HISTORY > RTP_FRAME_MAX_SIZE / 1200,
               "NACK_HISTORY is less than a frame");
/* Viewer timeout: close viewers that haven't received packets for this long */
#define VIEWER_TIMEOUT_SEC 30

/*
 * SDP Parsing for H.264 payload type extraction
 *
 * Chrome and Firefox offer different H.264 payload types.
 * We need to parse the SDP to find a compatible one.
 *
 * Example SDP lines:
 *   a=rtpmap:109 H264/90000
 *   a=fmtp:109 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f
 */

struct h264_sdp_info {
	int payload_type;
	int packetization_mode;
	char profile_level_id[7];  /* 6 hex chars + null */
};

#define MAX_H264_PROFILES 8

/*
 * Parse SDP offer to find H.264 payload types and their profiles.
 * Returns number of H.264 profiles found.
 */
static int parse_sdp_h264_profiles(const char *sdp,
                                   struct h264_sdp_info *profiles,
                                   int max_profiles)
{
	int count = 0;
	const char *line = sdp;

	/* First pass: find all H264 rtpmap entries */
	while (line && count < max_profiles) {
		const char *next = strchr(line, '\n');

		/* Look for "a=rtpmap:NNN H264/90000" */
		if (strncmp(line, "a=rtpmap:", 9) == 0) {
			int pt;
			char codec[32] = {0};
			if (sscanf(line + 9, "%d %31[^/]/90000", &pt, codec) == 2) {
				if (strcmp(codec, "H264") == 0) {
					profiles[count].payload_type = pt;
					profiles[count].packetization_mode = 1;  /* default */
					profiles[count].profile_level_id[0] = '\0';
					syslog(LOG_DEBUG, "webrtc_bridge: found H264 PT %d", pt);
					count++;
				}
			}
		}

		line = next ? next + 1 : NULL;
	}

	/* Second pass: find fmtp lines to get profile-level-id */
	for (int i = 0; i < count; i++) {
		char fmtp_prefix[32];
		snprintf(fmtp_prefix, sizeof(fmtp_prefix),
		         "a=fmtp:%d ", profiles[i].payload_type);
		size_t prefix_len = strlen(fmtp_prefix);

		line = sdp;
		while (line) {
			const char *next = strchr(line, '\n');

			if (strncmp(line, fmtp_prefix, prefix_len) == 0) {
				const char *params = line + prefix_len;

				/* Extract profile-level-id */
				const char *plid = strstr(params, "profile-level-id=");
				if (plid) {
					plid += 17;  /* skip "profile-level-id=" */
					int j;
					for (j = 0; j < 6 && isxdigit((unsigned char)plid[j]); j++) {
						profiles[i].profile_level_id[j] = plid[j];
					}
					profiles[i].profile_level_id[j] = '\0';
				}

				/* Extract packetization-mode */
				const char *pm = strstr(params, "packetization-mode=");
				if (pm) {
					profiles[i].packetization_mode = atoi(pm + 19);
				}

				break;
			}

			line = next ? next + 1 : NULL;
		}
	}

	return count;
}

/*
 * Check if the browser's SDP offer contains a specific codec.
 * Returns the payload type if found, -1 if not.
 */
static int sdp_find_codec_pt(const char *sdp, const char *codec_name)
{
	const char *line = sdp;

	while (line) {
		const char *next = strchr(line, '\n');

		/* Look for "a=rtpmap:NNN CODEC/clock" */
		if (strncmp(line, "a=rtpmap:", 9) == 0) {
			char codec[32] = {0};
			int pt;
			if (sscanf(line + 9, "%d %31[^/]/", &pt, codec) == 2) {
				if (strcasecmp(codec, codec_name) == 0) {
					return pt;
				}
			}
		}

		line = next ? next + 1 : NULL;
	}

	return -1;
}

/*
 * Check if the browser's SDP offer contains a specific codec.
 * Returns 1 if found, 0 if not.
 */
static int sdp_has_codec(const char *sdp, const char *codec_name)
{
	return sdp_find_codec_pt(sdp, codec_name) >= 0;
}

/*
 * Select best H.264 profile from parsed SDP.
 * Prefers Constrained Baseline (42e01f) with packetization-mode=1.
 * Returns payload type, or -1 if no compatible profile found.
 */
static int select_h264_profile(struct h264_sdp_info *profiles, int count,
                               char *profile_str, size_t profile_str_len)
{
	int best_idx = -1;
	int best_score = -1;

	for (int i = 0; i < count; i++) {
		int score = 0;

		/* Must have packetization-mode=1 for fragmentation support */
		if (profiles[i].packetization_mode != 1)
			continue;

		/* Score based on profile compatibility */
		if (profiles[i].profile_level_id[0] != '\0') {
			/* Constrained Baseline (42e0xx) - most compatible */
			if (strncasecmp(profiles[i].profile_level_id, "42e0", 4) == 0)
				score = 100;
			/* Baseline (42xx) */
			else if (strncasecmp(profiles[i].profile_level_id, "42", 2) == 0)
				score = 80;
			/* Constrained High (640c) - good for quality */
			else if (strncasecmp(profiles[i].profile_level_id, "640c", 4) == 0)
				score = 60;
			/* Main (4d) */
			else if (strncasecmp(profiles[i].profile_level_id, "4d", 2) == 0)
				score = 40;
			/* High (64) */
			else if (strncasecmp(profiles[i].profile_level_id, "64", 2) == 0)
				score = 30;
			/* Any other profile */
			else
				score = 10;
		} else {
			/* No profile specified, assume baseline */
			score = 5;
		}

		if (score > best_score) {
			best_score = score;
			best_idx = i;
		}
	}

	if (best_idx < 0)
		return -1;

	/* Build profile string for libdatachannel */
	if (profiles[best_idx].profile_level_id[0] != '\0') {
		snprintf(profile_str, profile_str_len,
		         "profile-level-id=%s;packetization-mode=1",
		         profiles[best_idx].profile_level_id);
	} else {
		snprintf(profile_str, profile_str_len,
		         "packetization-mode=1");
	}

	syslog(LOG_INFO, "webrtc_bridge: selected H.264 PT %d (%s)",
	       profiles[best_idx].payload_type, profile_str);

	return profiles[best_idx].payload_type;
}

/* Viewer state */
struct webrtc_viewer {
	int in_use;
	int pc;                      /* PeerConnection handle */
	int track;                   /* Video track handle */
	char fkey[FKEY_MAX_LEN];     /* Flow key being viewed */
	uint32_t ssrc;               /* RTP SSRC */
	int codec;                   /* rtcCodec enum value */
	uint64_t packets_sent;
	uint64_t bytes_sent;
	volatile int ready;          /* Track is open and ready */
	char *local_sdp;             /* Generated local SDP (answer) */
	pthread_cond_t sdp_cond;     /* Signal when SDP is ready */
	int sdp_ready;               /* Flag for SDP availability */
	int waiting_for_keyframe;    /* 1 = skip frames until a keyframe */
	unsigned int session;        /* Tells apart the uses of this slot */
	const void *owner;           /* Client that made the offer */
	time_t last_packet_time;     /* Last time a packet was forwarded */
};

static struct webrtc_viewer viewers[MAX_VIEWERS];

/*
 * The frame being put together for each viewer. Only the capture thread
 * (webrtc_bridge_forward_rtp) touches these, so closing a viewer can't free
 * a buffer in use; it starts afresh when the slot's session changes.
 */
static struct {
	struct rtp_frame frame;
	unsigned int session;
} assembly[MAX_VIEWERS];
static pthread_mutex_t viewers_lock = PTHREAD_MUTEX_INITIALIZER;
static int initialized = 0;

/* Callback: PeerConnection state change */
static void on_state_change(int pc, rtcState state, void *ptr)
{
	int viewer_id = (int)(intptr_t)ptr;
	const char *state_str = "unknown";

	switch (state) {
	case RTC_NEW: state_str = "new"; break;
	case RTC_CONNECTING: state_str = "connecting"; break;
	case RTC_CONNECTED: state_str = "connected"; break;
	case RTC_DISCONNECTED: state_str = "disconnected"; break;
	case RTC_FAILED: state_str = "failed"; break;
	case RTC_CLOSED: state_str = "closed"; break;
	}

	syslog(LOG_INFO, "webrtc_bridge: viewer %d PC state: %s", viewer_id, state_str);

	/* Clean up on disconnect/fail/close */
	if (state == RTC_DISCONNECTED || state == RTC_FAILED || state == RTC_CLOSED) {
		pthread_mutex_lock(&viewers_lock);
		if (viewer_id >= 0 && viewer_id < MAX_VIEWERS &&
		    viewers[viewer_id].in_use && viewers[viewer_id].pc == pc) {
			/* Stop forwarding immediately */
			viewers[viewer_id].ready = 0;
			viewers[viewer_id].track = -1;
		}
		pthread_mutex_unlock(&viewers_lock);
	}
}

/* Callback: ICE gathering state change */
static void on_gathering_state_change(int pc, rtcGatheringState state, void *ptr)
{
	(void)pc; /* unused */
	int viewer_id = (int)(intptr_t)ptr;
	const char *state_str = "unknown";

	switch (state) {
	case RTC_GATHERING_NEW: state_str = "new"; break;
	case RTC_GATHERING_INPROGRESS: state_str = "in-progress"; break;
	case RTC_GATHERING_COMPLETE: state_str = "complete"; break;
	}

	syslog(LOG_DEBUG, "webrtc_bridge: viewer %d ICE gathering: %s",
	       viewer_id, state_str);
}

/* Callback: Track opened */
static void on_track_open(int id, void *ptr)
{
	(void)id; /* unused */
	int viewer_id = (int)(intptr_t)ptr;

	pthread_mutex_lock(&viewers_lock);
	if (viewer_id >= 0 && viewer_id < MAX_VIEWERS &&
	    viewers[viewer_id].in_use) {
		viewers[viewer_id].ready = 1;
		syslog(LOG_INFO, "webrtc_bridge: viewer %d track opened, ssrc=%u",
		       viewer_id, viewers[viewer_id].ssrc);
	}
	pthread_mutex_unlock(&viewers_lock);
}

/* Callback: Track closed */
static void on_track_closed(int id, void *ptr)
{
	(void)id; /* unused */
	int viewer_id = (int)(intptr_t)ptr;

	syslog(LOG_INFO, "webrtc_bridge: viewer %d track closed", viewer_id);

	pthread_mutex_lock(&viewers_lock);
	if (viewer_id >= 0 && viewer_id < MAX_VIEWERS &&
	    viewers[viewer_id].in_use) {
		/* Stop forwarding immediately */
		viewers[viewer_id].ready = 0;
		viewers[viewer_id].track = -1;
	}
	pthread_mutex_unlock(&viewers_lock);
}

/* Callback: Track error */
static void on_track_error(int id, const char *error, void *ptr)
{
	(void)id; /* unused */
	int viewer_id = (int)(intptr_t)ptr;
	syslog(LOG_ERR, "webrtc_bridge: viewer %d track error: %s",
	       viewer_id, error ? error : "(null)");
}

/* Callback: Local description generated (answer) */
static void on_local_description(int pc, const char *sdp, const char *type, void *ptr)
{
	(void)pc;
	int viewer_id = (int)(intptr_t)ptr;

	syslog(LOG_DEBUG, "webrtc_bridge: viewer %d local description type=%s",
	       viewer_id, type ? type : "(null)");

	pthread_mutex_lock(&viewers_lock);
	if (viewer_id >= 0 && viewer_id < MAX_VIEWERS &&
	    viewers[viewer_id].in_use && sdp) {
		/* Store the SDP and signal that it's ready */
		viewers[viewer_id].local_sdp = strdup(sdp);
		viewers[viewer_id].sdp_ready = 1;
		pthread_cond_signal(&viewers[viewer_id].sdp_cond);
	}
	pthread_mutex_unlock(&viewers_lock);
}

int webrtc_bridge_init(void)
{
	if (initialized)
		return 0;

	/* Initialize libdatachannel logging */
	rtcInitLogger(RTC_LOG_WARNING, NULL);

	memset(viewers, 0, sizeof(viewers));
	initialized = 1;

	syslog(LOG_INFO, "webrtc_bridge: initialized");
	return 0;
}

void webrtc_bridge_cleanup(void)
{
	if (!initialized)
		return;

	pthread_mutex_lock(&viewers_lock);
	for (int i = 0; i < MAX_VIEWERS; i++) {
		if (viewers[i].in_use) {
			if (viewers[i].track >= 0)
				rtcDeleteTrack(viewers[i].track);
			if (viewers[i].pc >= 0)
				rtcDeletePeerConnection(viewers[i].pc);
			viewers[i].in_use = 0;
		}
	}
	pthread_mutex_unlock(&viewers_lock);

	rtcCleanup();
	initialized = 0;

	syslog(LOG_INFO, "webrtc_bridge: cleanup complete");
}

/* Find a free viewer slot */
static int find_free_viewer(void)
{
	for (int i = 0; i < MAX_VIEWERS; i++) {
		if (!viewers[i].in_use)
			return i;
	}
	return -1;
}

int webrtc_bridge_handle_offer(const char *sdp_offer,
                               const char *fkey,
                               uint32_t ssrc,
                               int codec,
                               char *sdp_answer,
                               size_t answer_len,
                               const void *owner)
{
	static unsigned int last_session;

	if (!initialized) {
		syslog(LOG_ERR, "webrtc_bridge: not initialized");
		return WEBRTC_ERR_NOT_INIT;
	}

	if (!sdp_offer || !fkey || !sdp_answer || answer_len == 0) {
		syslog(LOG_ERR, "webrtc_bridge: invalid parameters");
		return WEBRTC_ERR_BAD_PARAMS;
	}

	syslog(LOG_DEBUG, "webrtc_bridge: received SDP offer:\n%s", sdp_offer);

	pthread_mutex_lock(&viewers_lock);

	int viewer_id = find_free_viewer();
	if (viewer_id < 0) {
		pthread_mutex_unlock(&viewers_lock);
		syslog(LOG_WARNING, "webrtc_bridge: no free viewer slots (max=%d)",
		       MAX_VIEWERS);
		return WEBRTC_ERR_NO_SLOTS;
	}

	struct webrtc_viewer *v = &viewers[viewer_id];
	memset(v, 0, sizeof(*v));
	v->in_use = 1;
	v->pc = -1;
	v->track = -1;
	strncpy(v->fkey, fkey, FKEY_MAX_LEN - 1);
	v->ssrc = ssrc;
	v->codec = codec;
	v->local_sdp = NULL;
	v->sdp_ready = 0;
	v->owner = owner;
	v->session = ++last_session;
	v->waiting_for_keyframe = 1;  /* Wait for IDR before streaming */
	v->last_packet_time = time(NULL);  /* Initialize activity timestamp */
	pthread_cond_init(&v->sdp_cond, NULL);

	pthread_mutex_unlock(&viewers_lock);

	/* Create PeerConnection with no ICE servers (LAN only) */
	rtcConfiguration config = {0};
	config.iceServers = NULL;
	config.iceServersCount = 0;
	/* Force media transport even without data channels */
	config.forceMediaTransport = true;
	/* Disable auto-negotiation so we control when the answer is generated */
	config.disableAutoNegotiation = true;

	int pc = rtcCreatePeerConnection(&config);
	if (pc < 0) {
		syslog(LOG_ERR, "webrtc_bridge: failed to create PeerConnection");
		goto error;
	}

	pthread_mutex_lock(&viewers_lock);
	v->pc = pc;
	pthread_mutex_unlock(&viewers_lock);

	/* Set callbacks - MUST set local description callback BEFORE setRemoteDescription */
	rtcSetUserPointer(pc, (void *)(intptr_t)viewer_id);
	rtcSetStateChangeCallback(pc, on_state_change);
	rtcSetGatheringStateChangeCallback(pc, on_gathering_state_change);
	rtcSetLocalDescriptionCallback(pc, on_local_description);

	char profile_str[64] = "";
	int selected_pt = 96;  /* Default dynamic payload type */
	const char *codec_name = "unknown";

	/*
	 * Handle codec-specific SDP parsing and validation.
	 * We need to check if the browser supports the requested codec.
	 */
	switch (codec) {
	case RTC_CODEC_H265: {
		codec_name = "H265";
		int h265_pt = sdp_find_codec_pt(sdp_offer, "H265");
		if (h265_pt < 0) {
			syslog(LOG_WARNING, "webrtc_bridge: H.265 requested but browser "
			       "does not support H.265 in WebRTC");
			goto error_codec_unsupported;
		}
		selected_pt = h265_pt;
		syslog(LOG_INFO, "webrtc_bridge: H.265 support detected in browser (PT %d)",
		       selected_pt);
		break;
	}

	case RTC_CODEC_H264: {
		codec_name = "H264";
		struct h264_sdp_info h264_profiles[MAX_H264_PROFILES];
		int num_profiles = parse_sdp_h264_profiles(sdp_offer, h264_profiles,
		                                           MAX_H264_PROFILES);

		if (num_profiles > 0) {
			selected_pt = select_h264_profile(h264_profiles, num_profiles,
			                                  profile_str, sizeof(profile_str));
		}

		if (selected_pt < 0) {
			/* Fallback to PT 96 with default profile if parsing failed */
			syslog(LOG_WARNING, "webrtc_bridge: no compatible H.264 profile found, "
			       "using fallback PT 96");
			selected_pt = 96;
			snprintf(profile_str, sizeof(profile_str),
			         "profile-level-id=42e01f;packetization-mode=1");
		}
		break;
	}

	case RTC_CODEC_VP8:
		codec_name = "VP8";
		if (!sdp_has_codec(sdp_offer, "VP8")) {
			syslog(LOG_WARNING, "webrtc_bridge: VP8 requested but browser "
			       "does not support VP8");
			goto error_codec_unsupported;
		}
		/* VP8 doesn't need profile string */
		break;

	case RTC_CODEC_VP9:
		codec_name = "VP9";
		if (!sdp_has_codec(sdp_offer, "VP9")) {
			syslog(LOG_WARNING, "webrtc_bridge: VP9 requested but browser "
			       "does not support VP9");
			goto error_codec_unsupported;
		}
		/* VP9 doesn't need profile string */
		break;

	case RTC_CODEC_AV1:
		codec_name = "AV1";
		if (!sdp_has_codec(sdp_offer, "AV1")) {
			syslog(LOG_WARNING, "webrtc_bridge: AV1 requested but browser "
			       "does not support AV1");
			goto error_codec_unsupported;
		}
		break;

	default:
		syslog(LOG_ERR, "webrtc_bridge: unknown codec %d requested", codec);
		goto error_codec_unsupported;
	}

	syslog(LOG_INFO, "webrtc_bridge: using codec %s (PT %d)", codec_name, selected_pt);

	/* Set remote description (browser's offer) */
	if (rtcSetRemoteDescription(pc, sdp_offer, "offer") < 0) {
		syslog(LOG_ERR, "webrtc_bridge: failed to set remote description");
		goto error;
	}

	/* Add video track - mid must match browser's offer (typically "0") */
	rtcTrackInit track_init = {0};
	track_init.direction = RTC_DIRECTION_SENDONLY;
	track_init.codec = codec;
	track_init.payloadType = selected_pt;
	track_init.ssrc = ssrc;
	track_init.mid = "0";  /* Must match browser's offer mid */
	track_init.name = "video";
	track_init.profile = profile_str;

	int track = rtcAddTrackEx(pc, &track_init);
	if (track < 0) {
		syslog(LOG_ERR, "webrtc_bridge: failed to add track");
		goto error;
	}

	pthread_mutex_lock(&viewers_lock);
	v->track = track;
	pthread_mutex_unlock(&viewers_lock);

	/* Set track callbacks */
	rtcSetUserPointer(track, (void *)(intptr_t)viewer_id);
	rtcSetOpenCallback(track, on_track_open);
	rtcSetClosedCallback(track, on_track_closed);
	rtcSetErrorCallback(track, on_track_error);

	/*
	 * Set up video packetizer. We will depacketize incoming RTP to extract
	 * NAL units, then let libdatachannel re-packetize them into SRTP.
	 * This is necessary because WebRTC requires SRTP encryption.
	 */
	{
		rtcPacketizerInit pkt_init = {0};
		pkt_init.ssrc = ssrc;
		pkt_init.cname = "jittertrap";
		pkt_init.payloadType = selected_pt;
		pkt_init.clockRate = 90000;
		pkt_init.sequenceNumber = 0;
		pkt_init.timestamp = 0;

		int pkt_ret = -1;
		if (codec == RTC_CODEC_H264) {
			pkt_ret = rtcSetH264Packetizer(track, &pkt_init);
			syslog(LOG_INFO, "webrtc_bridge: rtcSetH264Packetizer returned %d", pkt_ret);
		} else if (codec == RTC_CODEC_H265) {
			pkt_ret = rtcSetH265Packetizer(track, &pkt_init);
			syslog(LOG_INFO, "webrtc_bridge: rtcSetH265Packetizer returned %d for track %d",
			       pkt_ret, track);
		}
		/* VP8/VP9/AV1 would need their own packetizers if supported */

		if (pkt_ret < 0 && (codec == RTC_CODEC_H264 || codec == RTC_CODEC_H265)) {
			syslog(LOG_ERR, "webrtc_bridge: failed to set %s packetizer (ret=%d)",
			       codec == RTC_CODEC_H264 ? "H264" : "H265", pkt_ret);
			goto error;
		}

		/* Enable NACK responder to handle retransmission requests from browser */
		int nack_ret = rtcChainRtcpNackResponder(track, NACK_HISTORY);
		if (nack_ret < 0) {
			syslog(LOG_WARNING, "webrtc_bridge: failed to chain NACK responder (ret=%d)", nack_ret);
		} else {
			syslog(LOG_INFO, "webrtc_bridge: NACK responder enabled for track %d", track);
		}
	}

	/* Generate the answer - this triggers the local description callback */
	if (rtcSetLocalDescription(pc, NULL) < 0) {
		syslog(LOG_ERR, "webrtc_bridge: failed to set local description");
		goto error;
	}

	/* Wait for the local description callback to provide the SDP answer */
	pthread_mutex_lock(&viewers_lock);
	struct timespec timeout;
	clock_gettime(CLOCK_REALTIME, &timeout);
	timeout.tv_sec += 5; /* 5 second timeout */

	while (!v->sdp_ready) {
		int rc = pthread_cond_timedwait(&v->sdp_cond, &viewers_lock, &timeout);
		if (rc != 0) {
			syslog(LOG_ERR, "webrtc_bridge: timeout waiting for SDP answer");
			goto error_locked;
		}
	}

	if (!v->local_sdp) {
		syslog(LOG_ERR, "webrtc_bridge: SDP answer is null");
		goto error_locked;
	}

	/* Copy the SDP answer to the output buffer */
	snprintf(sdp_answer, answer_len, "%s", v->local_sdp);
	free(v->local_sdp);
	v->local_sdp = NULL;
	pthread_mutex_unlock(&viewers_lock);

	syslog(LOG_INFO, "webrtc_bridge: viewer %d created for flow %s ssrc %u",
	       viewer_id, fkey, ssrc);
	syslog(LOG_DEBUG, "webrtc_bridge: viewer %d SDP answer:\n%s",
	       viewer_id, sdp_answer);

	return viewer_id;

error:
	pthread_mutex_lock(&viewers_lock);

error_locked:
	/* Mark as not in use first to stop any callbacks from accessing */
	v->in_use = 0;
	v->ready = 0;

	/* Capture handles before clearing them */
	int err_track = v->track;
	int err_pc = v->pc;
	v->track = -1;
	v->pc = -1;

	if (v->local_sdp) {
		free(v->local_sdp);
		v->local_sdp = NULL;
	}
	pthread_cond_destroy(&v->sdp_cond);
	pthread_mutex_unlock(&viewers_lock);

	/* Delete track and PC after releasing lock (these may block/callback) */
	if (err_track >= 0)
		rtcDeleteTrack(err_track);
	if (err_pc >= 0)
		rtcDeletePeerConnection(err_pc);

	return WEBRTC_ERR_SDP_FAILED;

error_codec_unsupported:
	/* Clean up viewer slot - PC may or may not exist at this point */
	pthread_mutex_lock(&viewers_lock);
	v->in_use = 0;
	v->ready = 0;
	{
		int unsup_pc = v->pc;
		v->pc = -1;
		v->track = -1;
		pthread_cond_destroy(&v->sdp_cond);
		pthread_mutex_unlock(&viewers_lock);

		if (unsup_pc >= 0)
			rtcDeletePeerConnection(unsup_pc);
	}

	return WEBRTC_ERR_CODEC_UNSUP;
}

int webrtc_bridge_add_ice_candidate(int viewer_id,
                                    const char *candidate,
                                    const char *mid,
                                    const void *owner)
{
	if (!initialized || viewer_id < 0 || viewer_id >= MAX_VIEWERS)
		return -1;

	pthread_mutex_lock(&viewers_lock);

	if (!viewers[viewer_id].in_use || viewers[viewer_id].pc < 0 ||
	    viewers[viewer_id].owner != owner) {
		pthread_mutex_unlock(&viewers_lock);
		return -1;
	}

	int pc = viewers[viewer_id].pc;
	pthread_mutex_unlock(&viewers_lock);

	if (rtcAddRemoteCandidate(pc, candidate, mid) < 0) {
		syslog(LOG_WARNING, "webrtc_bridge: failed to add ICE candidate");
		return -1;
	}

	return 0;
}

/* Send the frame put together so far (if any) and start the next */
static void send_frame(struct webrtc_viewer *v, int track,
                       struct rtp_frame *frame)
{
	const uint8_t *data;
	int can_start;
	size_t len = rtp_frame_finish(frame, &data, &can_start);

	if (!len)
		return;

	if (v->waiting_for_keyframe && !can_start)
		return;
	v->waiting_for_keyframe = 0;

	if (rtcSetTrackRtpTimestamp(track, frame->timestamp) < 0) {
		static int err_logged = 0;
		if (err_logged < 10) {
			syslog(LOG_WARNING, "webrtc_bridge: can't set the RTP "
			       "timestamp for track %d", track);
			err_logged++;
		}
	}
	rtcSendMessage(track, (const char *)data, (int)len);
}

void webrtc_bridge_forward_rtp(const uint8_t *rtp_packet,
                               size_t len,
                               const struct flow *f,
                               uint32_t ssrc)
{
	(void)f; /* TODO: use for flow key matching */

	if (!initialized || !rtp_packet || len == 0)
		return;

	/* Quick lockless check - avoid any lock overhead if no viewers */
	int any_viewers = 0;
	for (int i = 0; i < MAX_VIEWERS; i++) {
		if (!viewers[i].in_use) {
			/* Up to 2 MiB: don't keep it for a closed viewer */
			if (assembly[i].frame.buf)
				rtp_frame_free(&assembly[i].frame);
		} else if (viewers[i].ready && viewers[i].ssrc == ssrc) {
			any_viewers = 1;
		}
	}

	if (!any_viewers)
		return;

	if (len < 13) return; /* Need at least RTP header + 1 byte payload */

	/* Extract RTP timestamp (bytes 4-7, big-endian) */
	uint32_t rtp_timestamp = ((uint32_t)rtp_packet[4] << 24) |
	                         ((uint32_t)rtp_packet[5] << 16) |
	                         ((uint32_t)rtp_packet[6] << 8) |
	                         ((uint32_t)rtp_packet[7]);

	const uint8_t *payload = rtp_packet + 12;
	size_t payload_len = len - 12;

	/* Handle RTP header extensions if present */
	if (rtp_packet[0] & 0x10) {
		if (payload_len < 4) return;
		uint16_t ext_len = (payload[2] << 8) | payload[3];
		size_t ext_bytes = 4 + ext_len * 4;
		if (payload_len < ext_bytes) return;
		payload += ext_bytes;
		payload_len -= ext_bytes;
	}

	if (payload_len < 1) return;

	/*
	 * Process each matching viewer.
	 * We don't hold the lock while calling rtcSendMessage to avoid deadlock
	 * with libdatachannel callbacks that also need the lock.
	 */
	for (int i = 0; i < MAX_VIEWERS; i++) {
		struct webrtc_viewer *v = &viewers[i];

		/* Quick lockless check */
		if (!v->in_use || !v->ready || v->ssrc != ssrc)
			continue;

		int track = v->track;
		if (track < 0)
			continue;

		struct rtp_frame *frame = &assembly[i].frame;
		if (assembly[i].session != v->session) {
			assembly[i].session = v->session;
			rtp_frame_reset(frame, v->codec == RTC_CODEC_H265);
		}

		/* The marker bit ends a frame; if that packet was lost, the
		 * next frame's timestamp does */
		if (frame->timestamp != rtp_timestamp) {
			send_frame(v, track, frame);
			frame->timestamp = rtp_timestamp;
		}
		rtp_frame_add(frame, payload, payload_len);
		if (rtp_packet[1] & 0x80)
			send_frame(v, track, frame);

		v->packets_sent++;
		v->bytes_sent += len;
		v->last_packet_time = time(NULL);
	}
}

void webrtc_bridge_close_viewer(int viewer_id, const void *owner)
{
	if (!initialized || viewer_id < 0 || viewer_id >= MAX_VIEWERS)
		return;

	pthread_mutex_lock(&viewers_lock);

	struct webrtc_viewer *v = &viewers[viewer_id];
	if (!v->in_use || v->owner != owner) {
		pthread_mutex_unlock(&viewers_lock);
		return;
	}

	syslog(LOG_INFO, "webrtc_bridge: closing viewer %d (sent %lu packets, %lu bytes)",
	       viewer_id, v->packets_sent, v->bytes_sent);

	/*
	 * Mark viewer as inactive BEFORE deleting track/PC.
	 * This prevents webrtc_bridge_forward_rtp from trying to send
	 * to a closed track (it checks ready/in_use without lock).
	 */
	int track = v->track;
	int pc = v->pc;
	v->ready = 0;
	v->in_use = 0;
	v->track = -1;
	v->pc = -1;

	pthread_mutex_unlock(&viewers_lock);

	/* Delete track and PC after releasing lock (these may block/callback) */
	if (track >= 0)
		rtcDeleteTrack(track);

	if (pc >= 0)
		rtcDeletePeerConnection(pc);

	/* Clean up remaining state (no lock needed, viewer is already marked inactive) */
	if (v->local_sdp) {
		free(v->local_sdp);
		v->local_sdp = NULL;
	}
	pthread_cond_destroy(&v->sdp_cond);
}

void webrtc_bridge_close_owner(const void *owner)
{
	/* Closes only those that are the owner's */
	for (int i = 0; i < MAX_VIEWERS; i++)
		webrtc_bridge_close_viewer(i, owner);
}

int webrtc_bridge_has_viewers(const char *fkey, uint32_t ssrc)
{
	(void)fkey; /* TODO: use for flow key matching */

	if (!initialized)
		return 0;

	pthread_mutex_lock(&viewers_lock);

	for (int i = 0; i < MAX_VIEWERS; i++) {
		struct webrtc_viewer *v = &viewers[i];
		if (v->in_use && v->ready && v->ssrc == ssrc) {
			/* TODO: Also match fkey */
			pthread_mutex_unlock(&viewers_lock);
			return 1;
		}
	}

	pthread_mutex_unlock(&viewers_lock);
	return 0;
}

int webrtc_bridge_get_stats(int viewer_id,
                            uint64_t *packets_sent,
                            uint64_t *bytes_sent,
                            int *waiting_for_keyframe)
{
	if (!initialized || viewer_id < 0 || viewer_id >= MAX_VIEWERS)
		return -1;

	pthread_mutex_lock(&viewers_lock);

	struct webrtc_viewer *v = &viewers[viewer_id];
	if (!v->in_use) {
		pthread_mutex_unlock(&viewers_lock);
		return -1;
	}

	if (packets_sent)
		*packets_sent = v->packets_sent;
	if (bytes_sent)
		*bytes_sent = v->bytes_sent;
	if (waiting_for_keyframe)
		*waiting_for_keyframe = v->waiting_for_keyframe;

	pthread_mutex_unlock(&viewers_lock);
	return 0;
}

void webrtc_bridge_check_timeouts(void)
{
	if (!initialized)
		return;

	time_t now = time(NULL);
	int timed_out[MAX_VIEWERS];
	const void *owners[MAX_VIEWERS];
	int num_timed_out = 0;

	/* First pass: identify timed-out viewers while holding lock */
	pthread_mutex_lock(&viewers_lock);
	for (int i = 0; i < MAX_VIEWERS; i++) {
		struct webrtc_viewer *v = &viewers[i];
		if (v->in_use && v->ready) {
			time_t idle_time = now - v->last_packet_time;
			if (idle_time > VIEWER_TIMEOUT_SEC) {
				owners[num_timed_out] = v->owner;
				timed_out[num_timed_out++] = i;
				syslog(LOG_INFO, "webrtc_bridge: viewer %d timed out "
				       "(idle %ld sec)", i, (long)idle_time);
			}
		}
	}
	pthread_mutex_unlock(&viewers_lock);

	/* Second pass: close timed-out viewers without holding lock */
	for (int i = 0; i < num_timed_out; i++) {
		webrtc_bridge_close_viewer(timed_out[i], owners[i]);
	}
}

#else /* !ENABLE_WEBRTC_PLAYBACK */

/* Stub implementations when WebRTC is disabled */

int webrtc_bridge_init(void)
{
	return 0;
}

void webrtc_bridge_cleanup(void)
{
}

int webrtc_bridge_handle_offer(const char *sdp_offer,
                               const char *fkey,
                               uint32_t ssrc,
                               int codec,
                               char *sdp_answer,
                               size_t answer_len,
                               const void *owner)
{
	(void)owner;
	(void)sdp_offer;
	(void)fkey;
	(void)ssrc;
	(void)codec;
	(void)sdp_answer;
	(void)answer_len;
	return -1;
}

int webrtc_bridge_add_ice_candidate(int viewer_id,
                                    const char *candidate,
                                    const char *mid,
                                    const void *owner)
{
	(void)owner;
	(void)viewer_id;
	(void)candidate;
	(void)mid;
	return -1;
}

void webrtc_bridge_forward_rtp(const uint8_t *rtp_packet,
                               size_t len,
                               const struct flow *f,
                               uint32_t ssrc)
{
	(void)rtp_packet;
	(void)len;
	(void)f;
	(void)ssrc;
}

void webrtc_bridge_close_viewer(int viewer_id, const void *owner)
{
	(void)viewer_id;
	(void)owner;
}

int webrtc_bridge_has_viewers(const char *fkey, uint32_t ssrc)
{
	(void)fkey;
	(void)ssrc;
	return 0;
}

int webrtc_bridge_get_stats(int viewer_id,
                            uint64_t *packets_sent,
                            uint64_t *bytes_sent,
                            int *waiting_for_keyframe)
{
	(void)viewer_id;
	(void)packets_sent;
	(void)bytes_sent;
	(void)waiting_for_keyframe;
	return -1;
}

void webrtc_bridge_check_timeouts(void)
{
	/* No-op when WebRTC is disabled */
}

#endif /* ENABLE_WEBRTC_PLAYBACK */
