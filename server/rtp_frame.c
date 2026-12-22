/*
 * rtp_frame.c - Reassembles H.264/H.265 frames from RTP payloads
 * (RFC 6184, RFC 7798)
 */

#include <stdlib.h>
#include <string.h>

#include "rtp_frame.h"
#include "video_detect.h" /* NAL unit types */

#define LEN_SIZE 4 /* length before each NAL unit */
#define HEADROOM \
	(RTP_FRAME_MAX_PARAM_SETS * (LEN_SIZE + RTP_FRAME_MAX_PARAM_SIZE))
#define INITIAL_CAP (64 * 1024)

static void put_len(uint8_t *p, size_t len)
{
	p[0] = (len >> 24) & 0xFF;
	p[1] = (len >> 16) & 0xFF;
	p[2] = (len >> 8) & 0xFF;
	p[3] = len & 0xFF;
}

static int nal_type(const struct rtp_frame *f, uint8_t first)
{
	return f->h265 ? (first >> 1) & H265_NAL_TYPE_MASK
	               : first & H264_NAL_TYPE_MASK;
}

/* Index of a parameter set in f->params, or -1 if it isn't one */
static int param_index(const struct rtp_frame *f, int type)
{
	if (f->h265)
		return type >= H265_NAL_VPS && type <= H265_NAL_PPS ? type - H265_NAL_VPS
		                                            : -1;
	return type == H264_NAL_SPS || type == H264_NAL_PPS ? type - H264_NAL_SPS : -1;
}

/* Append to the open NAL unit, after room for its length */
static void append(struct rtp_frame *f, const uint8_t *data, size_t len)
{
	size_t end = HEADROOM + f->len + LEN_SIZE + f->open_len;

	if (end + len > f->cap) {
		size_t cap = f->cap ? f->cap : INITIAL_CAP;
		uint8_t *buf;

		while (cap < end + len)
			cap *= 2;
		buf = cap <= RTP_FRAME_MAX_SIZE ? realloc(f->buf, cap) : NULL;
		if (!buf) {
			f->damaged = 1;
			f->open_len = 0;
			return;
		}
		f->buf = buf;
		f->cap = cap;
	}
	memcpy(f->buf + end, data, len);
	f->open_len += len;
}

/* The open NAL unit is complete: keep it, or store a parameter set */
static void close_nal(struct rtp_frame *f)
{
	uint8_t *nal;
	size_t len = f->open_len;
	int type, param;

	f->open_len = 0;
	if (!len)
		return;

	nal = f->buf + HEADROOM + f->len + LEN_SIZE;
	type = nal_type(f, nal[0]);
	param = param_index(f, type);
	if (param >= 0) {
		if (len <= RTP_FRAME_MAX_PARAM_SIZE) {
			memcpy(f->params[param].data, nal, len);
			f->params[param].len = len;
		}
		return;
	}
	/* Optional, and it would have to come before the parameter sets */
	if (type == (f->h265 ? H265_NAL_AUD : H264_NAL_AUD))
		return;

	if (f->h265 ? H265_NAL_IS_IRAP(type) : type == H264_NAL_IDR)
		f->keyframe = 1;

	put_len(nal - LEN_SIZE, len);
	f->len += LEN_SIZE + len;
}

static void add_nal(struct rtp_frame *f, const uint8_t *nal, size_t len)
{
	f->open_len = 0; /* the end of a fragmented one was lost */
	append(f, nal, len);
	close_nal(f);
}

static void add_aggregate(struct rtp_frame *f, const uint8_t *p, size_t len,
                          size_t min_nal)
{
	while (len >= 2) {
		size_t nal_len = (p[0] << 8) | p[1];

		p += 2;
		len -= 2;
		if (nal_len < min_nal || nal_len > len)
			break;
		add_nal(f, p, nal_len);
		p += nal_len;
		len -= nal_len;
	}
}

/* hdr is the NAL unit's own header, rebuilt from the fragment's */
static void add_fragment(struct rtp_frame *f, uint8_t fu_header,
                         const uint8_t *hdr, size_t hdr_len,
                         const uint8_t *data, size_t len)
{
	if (fu_header & 0x80) {
		f->open_len = 0;
		append(f, hdr, hdr_len);
	}
	if (!f->open_len)
		return; /* the start was lost */
	append(f, data, len);
	if (fu_header & 0x40)
		close_nal(f);
}

void rtp_frame_add(struct rtp_frame *f, const uint8_t *payload, size_t len)
{
	size_t hdr_len = f->h265 ? 2 : 1;
	int type;

	if (len < hdr_len)
		return;
	type = nal_type(f, payload[0]);

	if (f->h265) {
		if (type < H265_NAL_AP) {
			add_nal(f, payload, len);
		} else if (type == H265_NAL_AP) {
			add_aggregate(f, payload + 2, len - 2, hdr_len);
		} else if (type == H265_NAL_FU && len >= 3) {
			uint8_t hdr[2] = {
				(payload[0] & 0x81) | (payload[2] & 0x3F) << 1,
				payload[1],
			};
			add_fragment(f, payload[2], hdr, sizeof(hdr),
			             payload + 3, len - 3);
		}
	} else {
		if (type >= 1 && type < H264_NAL_STAP_A) {
			add_nal(f, payload, len);
		} else if (type == H264_NAL_STAP_A) {
			add_aggregate(f, payload + 1, len - 1, hdr_len);
		} else if (type == H264_NAL_FU_A && len >= 2) {
			uint8_t hdr = (payload[0] & 0xE0) | (payload[1] & 0x1F);

			add_fragment(f, payload[1], &hdr, 1, payload + 2,
			             len - 2);
		}
	}
}

/* Whether every parameter set the codec needs has been seen */
static int have_params(const struct rtp_frame *f)
{
	int n = f->h265 ? 3 : 2;

	for (int i = 0; i < n; i++) {
		if (!f->params[i].len)
			return 0;
	}
	return 1;
}

void rtp_frame_lost(struct rtp_frame *f)
{
	f->damaged = 1;
	/* A cut slice still has some of the picture; the rest is no use */
	if (f->open_len &&
	    param_index(f, nal_type(f, f->buf[HEADROOM + f->len + LEN_SIZE])) < 0)
		close_nal(f);
	f->open_len = 0;
}

/* Whether a NAL unit (or the start of one) comes first in its frame */
static int nal_starts_frame(const struct rtp_frame *f, const uint8_t *nal,
                            size_t len)
{
	int type;

	if (!len)
		return 0;
	type = nal_type(f, nal[0]);
	if (param_index(f, type) >= 0)
		return 1;
	/* A slice is if its first field says so: first_slice_segment_in_pic,
	 * or first_mb_in_slice, whose 0 is coded as a 1 bit */
	if (f->h265)
		return type == H265_NAL_AUD || type == H265_NAL_PREFIX_SEI ||
		       (type < H265_NAL_VPS && len > 2 && nal[2] & 0x80);
	return type == H264_NAL_AUD || type == H264_NAL_SEI ||
	       (type >= H264_NAL_SLICE && type <= H264_NAL_IDR && len > 1 &&
	        nal[1] & 0x80);
}

int rtp_frame_starts_with(const struct rtp_frame *f, const uint8_t *payload,
                          size_t len)
{
	size_t hdr_len = f->h265 ? 2 : 1;
	uint8_t nal[3];
	int type;

	if (len < hdr_len)
		return 0;
	type = nal_type(f, payload[0]);

	if (type == (f->h265 ? H265_NAL_AP : H264_NAL_STAP_A))
		return len > hdr_len + 2 &&
		       nal_starts_frame(f, payload + hdr_len + 2,
		                        len - hdr_len - 2);
	if (type != (f->h265 ? H265_NAL_FU : H264_NAL_FU_A))
		return nal_starts_frame(f, payload, len);
	if (len < hdr_len + 3)
		return 0;
	if (!(payload[hdr_len] & 0x80))
		return 0;
	/* As the NAL unit it is the start of */
	nal[0] = f->h265 ? (payload[hdr_len] & 0x3F) << 1
	                 : payload[hdr_len] & 0x1F;
	nal[1] = f->h265 ? payload[1] : payload[2];
	nal[2] = payload[3];
	return nal_starts_frame(f, nal, sizeof(nal));
}

static void clear_frame(struct rtp_frame *f)
{
	f->len = 0;
	f->open_len = 0;
	f->keyframe = 0;
	f->damaged = 0;
}

size_t rtp_frame_finish(struct rtp_frame *f, const uint8_t **data,
                        struct rtp_frame_info *info)
{
	size_t start = HEADROOM;
	size_t len = f->len;

	info->can_start = len && f->keyframe && have_params(f);
	info->damaged = f->damaged;
	if (len && f->keyframe) {
		for (int i = RTP_FRAME_MAX_PARAM_SETS - 1; i >= 0; i--) {
			size_t n = f->params[i].len;

			if (!n)
				continue;
			start -= LEN_SIZE + n;
			put_len(f->buf + start, n);
			memcpy(f->buf + start + LEN_SIZE, f->params[i].data, n);
			len += LEN_SIZE + n;
		}
	}
	*data = len ? f->buf + start : NULL;
	clear_frame(f);
	return len;
}

void rtp_frame_reset(struct rtp_frame *f, int h265)
{
	clear_frame(f);
	memset(f->params, 0, sizeof(f->params));
	f->h265 = h265;
}

void rtp_frame_free(struct rtp_frame *f)
{
	free(f->buf);
	memset(f, 0, sizeof(*f));
}
