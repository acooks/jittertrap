#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <sys/socket.h>
#include <netinet/tcp.h>
#include <stdbool.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <inttypes.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <assert.h>
#include <syslog.h>
#include <net/if.h>
#include <unistd.h>

#include <jansson.h>
#include "jittertrap.h"
#include "jt_server_message_handler.h"

#include "iface_stats.h"
#include "sampling_thread.h"
#include "compute_thread.h"
#include "tt_thread.h"
#include "netem.h"

#include "mq_msg_stats.h"
#include "mq_ws_tiered.h"
#include "mq_msg_tt.h"

#include "jt_message_types.h"
#include "jt_messages.h"

#include "pcap_buffer.h"
#ifdef ENABLE_WEBRTC_PLAYBACK
#include "webrtc_bridge.h"
#endif

/* Limits on client-supplied impairment and pcap settings. Comfortably
 * above what the UI offers, low enough to keep the arithmetic and the
 * post-trigger wait bounded. */
#define NETEM_MAX_DELAY_MS 60000
#define NETEM_MAX_LOSS 1000		/* 0.1% units, i.e. 100% */
#define PCAP_MAX_DURATION_SEC 3600
#define PCAP_MAX_POST_TRIGGER_SEC 60


#define QUOTE(str) #str
#define EXPAND_AND_QUOTE(str) QUOTE(str)

enum {
	JT_STATE_STOPPING,
	JT_STATE_STOPPED,
	JT_STATE_STARTING,
	JT_STATE_RUNNING,
	JT_STATE_PAUSED
};

int g_jt_state = JT_STATE_STOPPED;  /* Start stopped, init on first client connect */
char g_selected_iface[MAX_IFACE_LEN];
unsigned long stats_consumer_id;
unsigned long tt_consumer_id;

/* Serializes interface switches between the websocket request thread
 * (client-initiated dev_select) and the netlink monitor thread
 * (auto-promote when the active interface vanishes). Held across the
 * tt_thread_restart call, which is otherwise unsafe to invoke
 * concurrently. */
static pthread_mutex_t iface_switch_mutex = PTHREAD_MUTEX_INITIALIZER;

#ifndef DISABLE_IMPAIRMENTS
static int netem_msg_is_valid(const struct jt_msg_netem_params *p1)
{
	if (!is_iface_allowed(p1->iface)) {
		syslog(LOG_WARNING,
		       "ignoring set_netem for iface [%s]: not in allowed list [%s]\n",
		       p1->iface, get_allowed_ifaces());
		return 0;
	}
	/* delay/jitter in ms, loss in 0.1% units (unpacker guarantees >= 0) */
	if (p1->delay > NETEM_MAX_DELAY_MS || p1->jitter > NETEM_MAX_DELAY_MS ||
	    p1->loss > NETEM_MAX_LOSS) {
		syslog(LOG_WARNING,
		       "ignoring set_netem: out of range delay=%d jitter=%d loss=%d\n",
		       p1->delay, p1->jitter, p1->loss);
		return 0;
	}
	return 1;
}
#endif

static int set_netem(void *data)
{
#ifdef DISABLE_IMPAIRMENTS
	(void)data;
	syslog(LOG_WARNING,
	       "ignoring set_netem request: impairments disabled at compile time\n");
	return 0;
#else
	struct jt_msg_netem_params *p1 = data;

	if (!netem_msg_is_valid(p1))
		return -1;

	struct netem_params p2 = {
		.delay = p1->delay,
		.jitter = p1->jitter,
		.loss = p1->loss,
		.rate = (uint32_t)p1->rate,
	};

	netem_set_params(p1->iface, &p2);
	jt_srv_send_netem_params();
	return 0;
#endif
}

/* Caller must hold iface_switch_mutex. */
static int do_select_iface(const char *iface)
{
	if (!is_iface_allowed(iface)) {
		syslog(LOG_WARNING,
		       "ignoring request to switch to iface: [%s] - "
		       "iface not in allowed list: [%s]\n",
		       iface, get_allowed_ifaces());
		return -1;
	}
	if (if_nametoindex(iface) == 0) {
		syslog(LOG_WARNING,
		       "ignoring request to switch to iface: [%s] - "
		       "no such iface\n", iface);
		return -1;
	}
	snprintf(g_selected_iface, MAX_IFACE_LEN, "%s", iface);
	syslog(LOG_INFO, "switching to iface: [%s]\n", iface);
	sample_iface(iface);
	/* Without top talkers (it logs why), the rest still works */
	tt_thread_restart((char *)iface);

	jt_srv_send_select_iface();
	jt_srv_send_netem_params();
	jt_srv_send_sample_period();
	return 0;
}

static int select_iface(void *data)
{
	char(*iface)[MAX_IFACE_LEN] = data;
	int ret;

	pthread_mutex_lock(&iface_switch_mutex);
	ret = do_select_iface(*iface);
	pthread_mutex_unlock(&iface_switch_mutex);
	return ret;
}

static void get_first_iface(char *iface)
{
	char **ifaces = netem_list_ifaces();
	char **i = ifaces;
	assert(NULL != i);
	if (NULL == *i) {
		syslog(LOG_WARNING, "No interfaces available. "
		       "Allowed interfaces: %s\n",
		       get_allowed_ifaces());
		iface[0] = '\0';
	} else {
		snprintf(iface, MAX_IFACE_LEN, "%s", *i);
	}

	while (*i) {
		free(*i);
		i++;
	}

	free(ifaces);
}

/* FIXME: this is fugly. */
static void mq_stats_msg_to_jt_msg_stats(struct mq_stats_msg *mq_s,
                                         struct jt_msg_stats *msg_s)
{
	snprintf(msg_s->iface, MAX_IFACE_LEN, "%s", mq_s->iface);

	msg_s->mean_rx_bytes = mq_s->mean_rx_bytes;
	msg_s->mean_tx_bytes = mq_s->mean_tx_bytes;
	msg_s->mean_rx_packets = mq_s->mean_rx_packets;
	msg_s->mean_tx_packets = mq_s->mean_tx_packets;

	msg_s->mean_whoosh = mq_s->mean_whoosh;
	msg_s->max_whoosh = mq_s->max_whoosh;
	msg_s->sd_whoosh = mq_s->sd_whoosh;

	msg_s->min_rx_packet_gap = mq_s->min_rx_packet_gap;
	msg_s->max_rx_packet_gap = mq_s->max_rx_packet_gap;
	msg_s->mean_rx_packet_gap = mq_s->mean_rx_packet_gap;

	msg_s->min_tx_packet_gap = mq_s->min_tx_packet_gap;
	msg_s->max_tx_packet_gap = mq_s->max_tx_packet_gap;
	msg_s->mean_tx_packet_gap = mq_s->mean_tx_packet_gap;

	msg_s->interval_ns = mq_s->interval_ns;
}

/* Tier-specific message producers */
inline static int message_producer_1(struct mq_ws_1_msg *m, void *data)
{
	char *s = (char *)data;
	snprintf(m->m, MAX_JSON_MSG_LEN, "%s", s);
	return 0;
}

inline static int message_producer_2(struct mq_ws_2_msg *m, void *data)
{
	char *s = (char *)data;
	snprintf(m->m, MAX_JSON_MSG_LEN, "%s", s);
	return 0;
}

inline static int message_producer_3(struct mq_ws_3_msg *m, void *data)
{
	char *s = (char *)data;
	snprintf(m->m, MAX_JSON_MSG_LEN, "%s", s);
	return 0;
}

inline static int message_producer_4(struct mq_ws_4_msg *m, void *data)
{
	char *s = (char *)data;
	snprintf(m->m, MAX_JSON_MSG_LEN, "%s", s);
	return 0;
}

inline static int message_producer_5(struct mq_ws_5_msg *m, void *data)
{
	char *s = (char *)data;
	snprintf(m->m, MAX_JSON_MSG_LEN, "%s", s);
	return 0;
}

/* Route message to appropriate tier based on interval */
static int jt_srv_send_tiered(int msg_type, void *msg_data, uint64_t interval_ns)
{
	char *tmpstr;
	int cb_err, err = 0;
	int tier;

	/* convert from jt_msg_* to string */
	err = jt_messages[msg_type].to_json_string(msg_data, &tmpstr);
	if (err) {
		return -1;
	}

	tier = mq_ws_interval_to_tier(interval_ns);

	/* write the json string to the appropriate tier queue */
	switch (tier) {
	case 1:
		err = mq_ws_1_produce(message_producer_1, tmpstr, &cb_err);
		break;
	case 2:
		err = mq_ws_2_produce(message_producer_2, tmpstr, &cb_err);
		break;
	case 3:
		err = mq_ws_3_produce(message_producer_3, tmpstr, &cb_err);
		break;
	case 4:
		err = mq_ws_4_produce(message_producer_4, tmpstr, &cb_err);
		break;
	case 5:
	default:
		err = mq_ws_5_produce(message_producer_5, tmpstr, &cb_err);
		break;
	}

	free(tmpstr);
	return err;
}

/* Send config/control messages to tier 5 (guaranteed delivery) */
int jt_srv_send(int msg_type, void *msg_data)
{
	char *tmpstr;
	int cb_err, err = 0;

	/* convert from jt_msg_* to string */
	err = jt_messages[msg_type].to_json_string(msg_data, &tmpstr);
	if (err) {
		return -1;
	}

	/* Config messages always go to tier 5 (lowest rate, guaranteed) */
	err = mq_ws_5_produce(message_producer_5, tmpstr, &cb_err);
	free(tmpstr);
	return err;
}

int jt_srv_send_netem_params(void)
{
	struct netem_params p;
	struct jt_msg_netem_params *m =
	    malloc(sizeof(struct jt_msg_netem_params));
	assert(m);

	memcpy(p.iface, g_selected_iface, MAX_IFACE_LEN);

	if (0 != netem_get_params(p.iface, &p)) {
		/* There need not be a netem qdisc on the interface */
		m->delay = -1;
		m->jitter = -1;
		m->loss = -1;
		m->rate = -1;
	} else {
		m->delay = p.delay;
		m->jitter = p.jitter;
		m->loss = p.loss;
		m->rate = (int)p.rate;
	}
	snprintf(m->iface, MAX_IFACE_LEN, "%s", p.iface);

	int err = jt_srv_send(JT_MSG_NETEM_PARAMS_V1, m);
	free(m);
	return err;
}

int jt_srv_send_select_iface(void)
{
	char iface[MAX_IFACE_LEN];
	memcpy(&iface, g_selected_iface, MAX_IFACE_LEN);

	return jt_srv_send(JT_MSG_SELECT_IFACE_V1, &iface);
}

int jt_srv_send_iface_list(void)
{
	struct jt_iface_list *il;
	char **iface;
	int idx;
	char **ifaces = netem_list_ifaces();

	il = malloc(sizeof(struct jt_iface_list));
	assert(il);

	il->count = 0;
	iface = ifaces;
	assert(NULL != iface);
	if (NULL == *iface) {
		fprintf(stderr, "No interfaces available. "
		                "Allowed interfaces: %s\n",
		        get_allowed_ifaces());
		free(ifaces);
		free(il);
		return -1;
	} else {
		char buff[128] = {0};
		char *offset = buff;
		int blen = sizeof(buff);
		do {
			snprintf(offset, blen, "%s ", *iface);
			blen -= strlen(offset);
			offset += strlen(offset);

			(il->count)++;
			iface++;
		} while (*iface);

		syslog(LOG_INFO, "available ifaces: %s", buff);
	}

	il->ifaces = malloc(il->count * MAX_IFACE_LEN);
	assert(il->ifaces);

	for (iface = ifaces, idx = 0; NULL != *iface && idx < il->count;
	     idx++) {
		strncpy(il->ifaces[idx], *iface, MAX_IFACE_LEN);
		free(*iface);
		iface++;
	}

	free(ifaces);
	int err = jt_srv_send(JT_MSG_IFACE_LIST_V1, il);
	jt_messages[JT_MSG_IFACE_LIST_V1].free(il);
	return err;
}

int jt_srv_send_sample_period(void)
{
	int sp;
	sp = get_sample_period();
	return jt_srv_send(JT_MSG_SAMPLE_PERIOD_V1, &sp);
}

int jt_srv_send_pcap_config(void)
{
	struct pcap_buf_config buf_cfg;
	struct jt_msg_pcap_config msg;

	if (pcap_buf_get_config(&buf_cfg) != 0) {
		/* Buffer not initialized */
		msg.enabled = 0;
		msg.max_memory_mb = PCAP_BUF_DEFAULT_MAX_MEM_MB;
		msg.duration_sec = PCAP_BUF_DEFAULT_DURATION_SEC;
		msg.pre_trigger_sec = PCAP_BUF_DEFAULT_PRE_TRIGGER;
		msg.post_trigger_sec = PCAP_BUF_DEFAULT_POST_TRIGGER;
	} else {
		pcap_buf_state_t state = pcap_buf_get_state();
		msg.enabled = (state != PCAP_BUF_STATE_DISABLED) ? 1 : 0;
		msg.max_memory_mb = buf_cfg.max_memory_bytes / (1024 * 1024);
		msg.duration_sec = buf_cfg.duration_sec;
		msg.pre_trigger_sec = buf_cfg.pre_trigger_sec;
		msg.post_trigger_sec = buf_cfg.post_trigger_sec;
	}

	return jt_srv_send(JT_MSG_PCAP_CONFIG_V1, &msg);
}

int jt_srv_send_pcap_status(void)
{
	struct pcap_buf_stats buf_stats;
	struct jt_msg_pcap_status msg;
	struct timeval now;

	if (pcap_buf_get_stats(&buf_stats) != 0) {
		/* Buffer not initialized */
		memset(&msg, 0, sizeof(msg));
		msg.state = PCAP_BUF_STATE_DISABLED;
	} else {
		msg.state = buf_stats.state;
		msg.total_packets = buf_stats.total_packets;
		msg.total_bytes = buf_stats.total_bytes;
		msg.dropped_packets = buf_stats.dropped_packets;
		msg.current_memory_bytes = buf_stats.current_memory;
		msg.buffer_percent = buf_stats.buffer_percent;

		/* Calculate oldest packet age */
		gettimeofday(&now, NULL);
		if (buf_stats.oldest_ts_sec > 0 && now.tv_sec >= (time_t)buf_stats.oldest_ts_sec) {
			msg.oldest_age_sec = now.tv_sec - buf_stats.oldest_ts_sec;
		} else {
			msg.oldest_age_sec = 0;
		}
	}

	return jt_srv_send(JT_MSG_PCAP_STATUS_V1, &msg);
}

int jt_srv_send_pcap_ready(struct pcap_buf_trigger_result *result)
{
	struct jt_msg_pcap_ready msg;
	char *basename_ptr;

	/* Extract just the filename for the URL path */
	basename_ptr = strrchr(result->filepath, '/');
	if (basename_ptr) {
		snprintf(msg.filename, sizeof(msg.filename),
		         "/pcap%s", basename_ptr);
	} else {
		/* No slash in path - use filename directly, truncate if needed */
		snprintf(msg.filename, sizeof(msg.filename),
		         "/pcap/%.240s", result->filepath);
	}

	msg.file_size = result->file_size;
	msg.packet_count = result->packet_count;
	msg.duration_sec = result->duration_sec;

	return jt_srv_send(JT_MSG_PCAP_READY_V1, &msg);
}

static int set_pcap_config(void *data)
{
#ifdef DISABLE_PCAP
	(void)data;
	syslog(LOG_WARNING,
	       "ignoring set_pcap_config request: pcap disabled at compile time\n");
	return 0;
#else
	struct jt_msg_pcap_config *cfg = data;
	struct pcap_buf_config buf_cfg;

	/* Client input is untrusted. duration_sec is a divisor in the pcap
	 * buffer, post_trigger_sec bounds how long a capture takes,
	 * and max_memory_mb is allocated up front. */
	if (cfg->duration_sec == 0 || cfg->duration_sec > PCAP_MAX_DURATION_SEC ||
	    cfg->pre_trigger_sec > cfg->duration_sec ||
	    cfg->post_trigger_sec > PCAP_MAX_POST_TRIGGER_SEC ||
	    cfg->max_memory_mb > PCAP_BUF_MAX_MEM_MB) {
		syslog(LOG_WARNING,
		       "ignoring pcap_config: out of range duration=%u pre=%u "
		       "post=%u memory=%uMB\n",
		       cfg->duration_sec, cfg->pre_trigger_sec,
		       cfg->post_trigger_sec, cfg->max_memory_mb);
		return -1;
	}

	/* Get current config as base */
	if (pcap_buf_get_config(&buf_cfg) != 0) {
		/* Initialize with defaults if not yet initialized */
		buf_cfg.max_memory_bytes = cfg->max_memory_mb * 1024 * 1024;
		buf_cfg.duration_sec = cfg->duration_sec;
		buf_cfg.pre_trigger_sec = cfg->pre_trigger_sec;
		buf_cfg.post_trigger_sec = cfg->post_trigger_sec;
		buf_cfg.datalink_type = DLT_EN10MB;
		buf_cfg.snaplen = BUFSIZ;

		if (pcap_buf_init(&buf_cfg) != 0) {
			syslog(LOG_ERR, "Failed to initialize pcap buffer\n");
			return -1;
		}
	} else {
		/* Update existing config */
		buf_cfg.duration_sec = cfg->duration_sec;
		buf_cfg.pre_trigger_sec = cfg->pre_trigger_sec;
		buf_cfg.post_trigger_sec = cfg->post_trigger_sec;

		/* As asked: 0 keeps the size (buf_cfg's is after the limit) */
		buf_cfg.max_memory_bytes = cfg->max_memory_mb * 1024 * 1024;

		pcap_buf_set_config(&buf_cfg);
	}

	/* Enable or disable based on config */
	if (cfg->enabled) {
		pcap_buf_enable();
	} else {
		pcap_buf_disable();
	}

	/* Send updated config and status back to client */
	jt_srv_send_pcap_config();
	jt_srv_send_pcap_status();

	return 0;
#endif
}

/* Set while a capture is being taken: from its trigger until its file is
 * written and announced. The websocket thread sets it. */
static atomic_int capturing;

#ifndef DISABLE_PCAP
/* Wait for the post-trigger packets and write the file. A thread of its own,
 * because the websocket thread serves every client. */
static void *capture_run(void *unused)
{
	struct pcap_buf_trigger_result result;

	(void)unused;
	while (!pcap_buf_post_trigger_complete()) {
		usleep(100000); /* 100ms */
	}

	if (pcap_buf_write_file(&result))
		syslog(LOG_ERR, "PCAP file write failed\n");
	else
		jt_srv_send_pcap_ready(&result);
	jt_srv_send_pcap_status();

	atomic_store(&capturing, 0);
	wake_service_loop(); /* for jt_srv_handle_deferred */
	return NULL;
}
#endif

static int trigger_pcap(void *data)
{
#ifdef DISABLE_PCAP
	(void)data;
	syslog(LOG_WARNING,
	       "ignoring pcap trigger request: pcap disabled at compile time\n");
	return 0;
#else
	struct jt_msg_pcap_trigger *trigger = data;
	pthread_t thread;
	int err;

	syslog(LOG_INFO, "PCAP trigger requested: %s\n", trigger->reason);

	/* Trigger the capture */
	err = pcap_buf_trigger(trigger->reason);
	if (err) {
		syslog(LOG_ERR, "PCAP trigger failed\n");
		return -1;
	}

	atomic_store(&capturing, 1);
	if (pthread_create(&thread, NULL, capture_run, NULL)) {
		syslog(LOG_ERR, "can't start a thread for the capture\n");
		capture_run(NULL); /* the clients have to wait for it */
		return 0;
	}
	pthread_setname_np(thread, "jt-pcap-write");
	pthread_detach(thread);

	return 0;
#endif
}

/*
 * Messages that would disturb the capture being taken (an interface switch
 * empties the buffer), and those that came after them, wait here until it is
 * done; then jt_srv_handle_deferred handles them in order. Only the websocket
 * thread uses this.
 */
#define MAX_DEFERRED 64

static struct {
	int msg_type;
	void *data;
} deferred[MAX_DEFERRED];
static int num_deferred;

/* Whether the last one waiting of this type says the same. Every browser
 * sends the same settings after an interface switch. */
static int is_repeat(int msg_type, const void *data)
{
	for (int i = num_deferred - 1; i >= 0; i--) {
		if (deferred[i].msg_type != msg_type)
			continue;
		if (msg_type == JT_MSG_PCAP_CONFIG_V1)
			return !memcmp(deferred[i].data, data,
			               sizeof(struct jt_msg_pcap_config));
		if (msg_type == JT_MSG_SELECT_IFACE_V1)
			return !strcmp(deferred[i].data, data);
		return 0;
	}
	return 0;
}

#ifndef DISABLE_IMPAIRMENTS
/* Let a set_netem take the place of one that is waiting for the same
 * interface, if no switch or capture is to come between them. Impairment
 * programs send many. */
static int replace_netem(const struct jt_msg_netem_params *p1)
{
	for (int i = num_deferred - 1; i >= 0; i--) {
		struct jt_msg_netem_params *waiting = deferred[i].data;

		if (deferred[i].msg_type == JT_MSG_SELECT_IFACE_V1 ||
		    deferred[i].msg_type == JT_MSG_PCAP_TRIGGER_V1)
			return 0;
		if (deferred[i].msg_type == JT_MSG_SET_NETEM_V1 &&
		    !strcmp(waiting->iface, p1->iface)) {
			*waiting = *p1;
			return 1;
		}
	}
	return 0;
}
#endif

/* Returns 1 if the message was taken: it waits, or there's no need for it */
static int defer_msg(int msg_type, void *data)
{
	if (!atomic_load(&capturing) && !num_deferred)
		return 0;

	switch (msg_type) {
	case JT_MSG_SET_NETEM_V1:
#ifdef DISABLE_IMPAIRMENTS
		return 0;
#else
		/* Harmless to a capture, but not to go before a switch */
		if (!num_deferred || !netem_msg_is_valid(data))
			return 0;
		if (replace_netem(data)) {
			jt_messages[msg_type].free(data);
			return 1;
		}
		break;
#endif
	case JT_MSG_PCAP_TRIGGER_V1:
		/* Every client is sent the capture already on its way. Once
		 * its file is being written, it's too late to be in it. */
		if (num_deferred
		        ? deferred[num_deferred - 1].msg_type == msg_type
		        : pcap_buf_get_state() == PCAP_BUF_STATE_TRIGGERED) {
			syslog(LOG_INFO, "PCAP trigger ignored: already "
			       "taking a capture\n");
			jt_messages[msg_type].free(data);
			return 1;
		}
		break;
	case JT_MSG_SELECT_IFACE_V1:
	case JT_MSG_PCAP_CONFIG_V1:
		break;
	default:
		return 0;
	}

	if (is_repeat(msg_type, data)) {
		jt_messages[msg_type].free(data);
	} else if (num_deferred == MAX_DEFERRED) {
		syslog(LOG_WARNING, "[%s] ignored: too many are waiting for "
		       "the capture\n", jt_messages[msg_type].key);
		jt_messages[msg_type].free(data);
	} else {
		deferred[num_deferred].msg_type = msg_type;
		deferred[num_deferred++].data = data;
	}
	return 1;
}

void jt_srv_handle_deferred(void)
{
	while (num_deferred && !atomic_load(&capturing)) {
		int msg_type = deferred[0].msg_type;
		void *data = deferred[0].data;

		memmove(deferred, deferred + 1,
		        --num_deferred * sizeof(deferred[0]));
		switch (msg_type) {
		case JT_MSG_SELECT_IFACE_V1:
			select_iface(data);
			break;
		case JT_MSG_SET_NETEM_V1:
			set_netem(data);
			break;
		case JT_MSG_PCAP_CONFIG_V1:
			set_pcap_config(data);
			break;
		case JT_MSG_PCAP_TRIGGER_V1:
			trigger_pcap(data);
			break;
		}
		jt_messages[msg_type].free(data);
	}
}

/* ========== WebRTC handlers ========== */

/* Make a message for the client being handled, rather than for all of them */
static int make_reply(int msg_type, void *msg_data, char **reply)
{
	return jt_messages[msg_type].to_json_string(msg_data, reply) ? -1 : 0;
}

static int handle_webrtc_offer(void *data, const void *client, char **reply)
{
#ifdef ENABLE_WEBRTC_PLAYBACK
	struct jt_msg_webrtc_offer *msg = data;
	char sdp_answer[8192];
	int viewer_id;

	syslog(LOG_INFO, "WebRTC offer received: fkey=%s ssrc=%u codec=%d\n",
	       msg->fkey, msg->ssrc, msg->codec);

	viewer_id = webrtc_bridge_handle_offer(msg->sdp, msg->fkey, msg->ssrc,
	                                        msg->codec, sdp_answer,
	                                        sizeof(sdp_answer), client);
	if (viewer_id < 0) {
		struct jt_msg_video_error errmsg;
		const char *code;
		const char *message;

		switch (viewer_id) {
		case WEBRTC_ERR_NO_SLOTS:
			code = "no_slots";
			message = "Maximum concurrent viewers reached. Please close another video and try again.";
			syslog(LOG_WARNING, "WebRTC offer rejected: no viewer slots available\n");
			break;
		case WEBRTC_ERR_NOT_INIT:
			code = "not_initialized";
			message = "WebRTC bridge not initialized";
			syslog(LOG_ERR, "WebRTC offer failed: bridge not initialized\n");
			break;
		case WEBRTC_ERR_BAD_PARAMS:
			code = "bad_params";
			message = "Invalid WebRTC offer parameters";
			syslog(LOG_ERR, "WebRTC offer failed: bad parameters\n");
			break;
		case WEBRTC_ERR_CODEC_UNSUP:
			code = "codec_unsupported";
			message = "H.265/HEVC is not supported by your browser for WebRTC playback. "
			          "Try Chrome 136+ or Safari, or use a different stream.";
			syslog(LOG_WARNING, "WebRTC offer rejected: H.265 not supported by browser\n");
			break;
		case WEBRTC_ERR_SDP_FAILED:
		default:
			code = "webrtc_failed";
			message = "Failed to create WebRTC session";
			syslog(LOG_ERR, "WebRTC offer failed: SDP negotiation error\n");
			break;
		}

		snprintf(errmsg.code, sizeof(errmsg.code), "%s", code);
		snprintf(errmsg.message, sizeof(errmsg.message), "%s", message);
		make_reply(JT_MSG_VIDEO_ERROR_V1, &errmsg, reply);
		return -1;
	}

	/* Send answer back to browser */
	struct jt_msg_webrtc_answer answer;
	answer.viewer_id = viewer_id;
	snprintf(answer.sdp, sizeof(answer.sdp), "%s", sdp_answer);
	if (make_reply(JT_MSG_WEBRTC_ANSWER_V1, &answer, reply)) {
		webrtc_bridge_close_viewer(viewer_id, client);
		return -1;
	}

	syslog(LOG_INFO, "WebRTC answer sent, viewer_id=%d\n", viewer_id);
	return 0;
#else
	(void)data;
	(void)client;
	syslog(LOG_WARNING, "WebRTC playback not enabled (compile with ENABLE_WEBRTC_PLAYBACK=1)\n");
	struct jt_msg_video_error errmsg;
	snprintf(errmsg.code, sizeof(errmsg.code), "not_available");
	snprintf(errmsg.message, sizeof(errmsg.message),
	         "WebRTC playback not enabled on server");
	make_reply(JT_MSG_VIDEO_ERROR_V1, &errmsg, reply);
	return -1;
#endif
}

static int handle_webrtc_ice(void *data, const void *client)
{
#ifdef ENABLE_WEBRTC_PLAYBACK
	struct jt_msg_webrtc_ice *msg = data;

	syslog(LOG_DEBUG, "WebRTC ICE candidate: viewer_id=%d mid=%s\n",
	       msg->viewer_id, msg->mid);

	int err = webrtc_bridge_add_ice_candidate(msg->viewer_id,
	                                           msg->candidate, msg->mid,
	                                           client);
	if (err != 0) {
		syslog(LOG_ERR, "WebRTC add ICE candidate failed\n");
		return -1;
	}
	return 0;
#else
	(void)data;
	(void)client;
	return -1;
#endif
}

static int handle_webrtc_stop(void *data, const void *client)
{
#ifdef ENABLE_WEBRTC_PLAYBACK
	struct jt_msg_webrtc_stop *msg = data;

	syslog(LOG_INFO, "WebRTC stop requested: viewer_id=%d\n", msg->viewer_id);

	webrtc_bridge_close_viewer(msg->viewer_id, client);
	return 0;
#else
	(void)data;
	(void)client;
	return 0;
#endif
}

int jt_srv_send_webrtc_status(int viewer_id)
{
#ifdef ENABLE_WEBRTC_PLAYBACK
	struct jt_msg_webrtc_status msg;
	uint64_t packets_sent, bytes_sent;
	int waiting_for_keyframe;

	msg.viewer_id = viewer_id;

	if (webrtc_bridge_get_stats(viewer_id, &packets_sent, &bytes_sent,
	                            &waiting_for_keyframe) == 0) {
		msg.active = 1;
		msg.waiting_for_keyframe = waiting_for_keyframe;
		msg.packets_sent = packets_sent;
		msg.bytes_sent = bytes_sent;
	} else {
		msg.active = 0;
		msg.waiting_for_keyframe = 0;
		msg.packets_sent = 0;
		msg.bytes_sent = 0;
	}

	return jt_srv_send(JT_MSG_WEBRTC_STATUS_V1, &msg);
#else
	(void)viewer_id;
	return -1;
#endif
}

static int stats_consumer(struct mq_stats_msg *m, void *data)
{
	struct jt_msg_stats *s = (struct jt_msg_stats *)data;
	mq_stats_msg_to_jt_msg_stats(m, s);
	/* Route to tiered queue based on interval */
	if (0 == jt_srv_send_tiered(JT_MSG_STATS_V1, s, m->interval_ns)) {
		return 0;
	}
	return 1;
}

int jt_srv_send_stats(void)
{
	struct jt_msg_stats *msg_stats;
	int err, cb_err;

	do {
		/* convert from struct iface_stats to struct jt_msg_stats */
		msg_stats = malloc(sizeof(struct jt_msg_stats));
		assert(msg_stats);
		err = mq_stats_consume(stats_consumer_id, stats_consumer,
		                       msg_stats, &cb_err);
		/* cleanup */
		jt_messages[JT_MSG_STATS_V1].free(msg_stats);
	} while (JT_WS_MQ_OK == err);

	return 0;
}

static int tt_consumer(struct mq_tt_msg *m, void *data)
{
	(void)data;

	//jt_messages[JT_MSG_TOPTALK_V1].print(m);

	/* Route to tiered queue based on interval */
	if (0 == jt_srv_send_tiered(JT_MSG_TOPTALK_V1, &m->m, m->m.interval_ns)) {
		return 0;
	}
	return 1;
}

int jt_srv_send_tt(void)
{
	int ret, cb_err;

	do {
		ret = mq_tt_consume(tt_consumer_id, tt_consumer, NULL, &cb_err);
	} while (JT_WS_MQ_OK == ret);

	return 0;
}

/* netem_monitor callback: kernel announced a link add/remove. Runs on the
 * netlink monitor thread. If the currently selected interface has vanished,
 * promote to the first available so capture/sampling don't sit on a phantom
 * iface. Then push a refreshed iface_list (and possibly dev_select) to clients.
 */
static void on_link_change(void)
{
	char **ifaces;
	char first[MAX_IFACE_LEN] = "";
	int found = 0;

	pthread_mutex_lock(&iface_switch_mutex);

	ifaces = netem_list_ifaces();
	for (char **p = ifaces; *p; p++) {
		if (first[0] == '\0')
			snprintf(first, sizeof first, "%s", *p);
		if (strncmp(*p, g_selected_iface, MAX_IFACE_LEN) == 0) {
			found = 1;
			break;
		}
	}
	for (char **p = ifaces; *p; p++)
		free(*p);
	free(ifaces);

	if (!found && first[0] != '\0') {
		syslog(LOG_WARNING,
		       "selected iface [%s] is gone; auto-promoting to [%s]",
		       g_selected_iface, first);
		/* Send iface_list before the auto-promote's dev_select so the
		 * client can observe that the prior selection has disappeared
		 * (and surface a notice) before being switched to the new one. */
		jt_srv_send_iface_list();
		do_select_iface(first);
	} else {
		jt_srv_send_iface_list();
	}

	pthread_mutex_unlock(&iface_switch_mutex);
}

static int jt_init(void)
{
	int err;
	char *iface;

	if (netem_init() < 0) {
		fprintf(stderr,
		        "Couldn't initialise netlink for netem module.\n");
		return -1;
	}

	/* Watch the kernel for interface add/remove and push refreshed
	 * iface lists to clients. Best-effort: failure is non-fatal. */
	netem_monitor_start(on_link_change);

	/* mq_ws is initialized in main() before WebSocket loop starts */

	iface = malloc(MAX_IFACE_LEN);
	get_first_iface(iface);
	/* With none, on_link_change selects the first that appears */
	if (iface[0])
		select_iface(iface);
	free(iface);

	mq_tt_init("tt");
	mq_stats_init("stats");
	compute_thread_init();
	intervals_thread_init();

	err = mq_stats_consumer_subscribe(&stats_consumer_id);
	assert(!err);

	err = mq_tt_consumer_subscribe(&tt_consumer_id);
	assert(!err);

	g_jt_state = JT_STATE_RUNNING;

	/* Drain any messages that accumulated during init.
	 * This prevents queue overflow between thread start and first tick. */
	jt_srv_send_stats();
	jt_srv_send_tt();

	return 0;
}

int jt_srv_pause(void)
{
	int err;

	/* The last client left before the tick that starts us: don't */
	if (JT_STATE_STARTING == g_jt_state)
		g_jt_state = JT_STATE_STOPPED;
	/* Not started (or jt_init failed) */
	if (JT_STATE_RUNNING != g_jt_state)
		return 0;

	err = mq_stats_consumer_unsubscribe(stats_consumer_id);
	assert(!err);

	err = mq_tt_consumer_unsubscribe(tt_consumer_id);
	assert(!err);

	g_jt_state = JT_STATE_PAUSED;
	return 0;
}

int jt_srv_resume(void)
{
	int err;

	if (JT_STATE_STOPPED == g_jt_state) {
		/* First client connected - mq_ws already initialized in main(),
		 * trigger full init on next tick */
		g_jt_state = JT_STATE_STARTING;
		return 0;
	}

	if (JT_STATE_STARTING == g_jt_state) {
		/* Initialization in progress, will complete on next tick */
		return 0;
	}

	if (JT_STATE_PAUSED == g_jt_state) {
		err = mq_stats_consumer_subscribe(&stats_consumer_id);
		assert(!err);

		err = mq_tt_consumer_subscribe(&tt_consumer_id);
		assert(!err);

		g_jt_state = JT_STATE_RUNNING;
	}

	return 0;
}

int jt_srv_is_ready(void)
{
	return (g_jt_state == JT_STATE_RUNNING || g_jt_state == JT_STATE_PAUSED);
}

/* Counter for periodic pcap status updates */
/* The ticks are more frequent the more clients there are */
static void send_mcast_each_second(void)
{
	static struct jt_msg_mcast msg; /* too big for the stack */
	static int64_t next_ms;
	struct timespec now;
	int64_t now_ms;

	clock_gettime(CLOCK_MONOTONIC, &now);
	now_ms = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
	if (now_ms < next_ms)
		return;
	next_ms = now_ms + 1000;

	tt_thread_get_mcast(&msg);
	jt_srv_send(JT_MSG_MCAST_V1, &msg);
}

static int pcap_status_tick = 0;
#define PCAP_STATUS_INTERVAL 100  /* Send pcap status every 100 ticks (~1s) */

int jt_server_tick(void)
{
	switch (g_jt_state) {
	case JT_STATE_STARTING:
		if (jt_init()) {
			/* Try again when the next client connects */
			syslog(LOG_ERR, "can't start: netlink unavailable\n");
			g_jt_state = JT_STATE_STOPPED;
			break;
		}
		jt_srv_send_iface_list();
		jt_srv_send_select_iface();
		jt_srv_send_netem_params();
		jt_srv_send_sample_period();
		jt_srv_send_pcap_config();
		jt_srv_send_pcap_status();
		break;
	case JT_STATE_RUNNING:
		/* queue a stats msg (if there is one) */
		jt_srv_send_stats();
		jt_srv_send_tt();
		send_mcast_each_second();

		/* Periodically send pcap status and check WebRTC viewer timeouts */
		pcap_status_tick++;
		if (pcap_status_tick >= PCAP_STATUS_INTERVAL) {
			jt_srv_send_pcap_status();
#ifdef ENABLE_WEBRTC_PLAYBACK
			webrtc_bridge_check_timeouts();
#endif
			pcap_status_tick = 0;
		}
		break;
	case JT_STATE_PAUSED:
		break;
	case JT_STATE_STOPPED:
	case JT_STATE_STOPPING:
		/* Do nothing - waiting for client or shutting down */
		break;
	}
	return 0;
}

static int jt_msg_handler(char *in_unsafe, int len, const int *msg_type_arr,
                          const void *client, char **reply)
{
	json_t *root;
	json_error_t error;
	void *data = NULL;
	const int *msg_type;
	char in_safe[MAX_JSON_MSG_LEN];
	char printable[MAX_JSON_MSG_LEN];
	int err;

	if (len <= 0) {
		syslog(LOG_ERR, "error: message cannot have negative length");
		return -1;
	}

	/* in_unsafe is not null-terminated and len doesn't include \0 */
	if ((long unsigned int)len >= sizeof(in_safe)) {
		syslog(LOG_ERR, "message too large (%d bytes, max %zu), ignored\n",
			len, sizeof(in_safe));
		return -1;
	}

	snprintf(in_safe, len+1, "%s", in_unsafe);

	root = json_loadb(in_safe, len, 0, &error);
	if (!root) {
		syslog(LOG_ERR, "error: %s loading message:%s\n",
			error.text, in_safe);
		return -1;
	}

	for (msg_type = msg_type_arr; *msg_type != JT_MSG_END; msg_type++) {
		if (jt_msg_match_type(root, *msg_type) == 0)
			break;
	}
	if (*msg_type == JT_MSG_END) {
		syslog(LOG_WARNING, "message received and ignored: %s\n", in_safe);
		json_decref(root);
		return -1;
	}

	err = jt_messages[*msg_type].to_struct(root, &data);
	json_decref(root);
	if (err) {
		syslog(LOG_ERR, "[%s] type match, unpack failed.\n",
		       jt_messages[*msg_type].key);
		return -1;
	}

	jt_messages[*msg_type].print(data, printable, sizeof(printable));
	syslog(LOG_DEBUG, "MSG received: %s", printable);

	/* Until jt_init has run (or after it failed) there's no capture or
	 * netem to act on: once it runs, clients get the state it chose */
	if (!jt_srv_is_ready() && (*msg_type == JT_MSG_SELECT_IFACE_V1 ||
	                           *msg_type == JT_MSG_SET_NETEM_V1)) {
		syslog(LOG_WARNING, "[%s] ignored: not started\n",
		       jt_messages[*msg_type].key);
		jt_messages[*msg_type].free(data);
		return -1;
	}

	if (defer_msg(*msg_type, data))
		return 0;

	switch (*msg_type) {
	case JT_MSG_SELECT_IFACE_V1:
		err = select_iface(data);
		break;
	case JT_MSG_SET_NETEM_V1:
		err = set_netem(data);
		break;
	case JT_MSG_HELLO_V1:
		syslog(LOG_INFO, "new session");
		break;
	case JT_MSG_PCAP_CONFIG_V1:
		err = set_pcap_config(data);
		break;
	case JT_MSG_PCAP_TRIGGER_V1:
		err = trigger_pcap(data);
		break;
	case JT_MSG_WEBRTC_OFFER_V1:
		err = handle_webrtc_offer(data, client, reply);
		break;
	case JT_MSG_WEBRTC_ICE_V1:
		err = handle_webrtc_ice(data, client);
		break;
	case JT_MSG_WEBRTC_STOP_V1:
		err = handle_webrtc_stop(data, client);
		break;
	default:
		/* no way to get here, right? */
		assert(0);
	}
	jt_messages[*msg_type].free(data);

	return err;
}

/* handle messages received from client in server */
int jt_server_msg_receive(const void *client, char *in, int len, char **reply)
{
	*reply = NULL;
	return jt_msg_handler(in, len, &jt_msg_types_c2s[0], client, reply);
}

void jt_server_client_closed(const void *client)
{
#ifdef ENABLE_WEBRTC_PLAYBACK
	webrtc_bridge_close_owner(client);
#else
	(void)client;
#endif
}
