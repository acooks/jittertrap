/*
 * rtp_frame.h - Reassembles H.264/H.265 frames from RTP payloads
 *
 * libdatachannel takes each message as one frame (it sets the RTP marker
 * bit on the last packet), so a frame's NAL units have to be sent together.
 */

#ifndef RTP_FRAME_H
#define RTP_FRAME_H

#include <stddef.h>
#include <stdint.h>

#define RTP_FRAME_MAX_PARAM_SETS 3 /* H.265: VPS, SPS, PPS */
#define RTP_FRAME_MAX_PARAM_SIZE 256

/* Larger frames are dropped */
#define RTP_FRAME_MAX_SIZE (2 * 1024 * 1024)

struct rtp_frame {
	int h265;             /* else H.264 */
	uint32_t timestamp;   /* RTP timestamp of the frame being built */

	/* Room for the parameter sets, then the NAL units, each after its
	 * 4-byte big-endian length */
	uint8_t *buf;
	size_t cap;
	size_t len;           /* complete NAL units, with their lengths */
	size_t open_len;      /* fragmented NAL unit so far; 0 if none */
	int keyframe;
	int damaged;          /* incomplete, too large or out of memory */

	/* The latest parameter sets, which a decoder needs to start */
	struct {
		uint8_t data[RTP_FRAME_MAX_PARAM_SIZE];
		size_t len;
	} params[RTP_FRAME_MAX_PARAM_SETS];
};

struct rtp_frame_info {
	int can_start; /* A decoder can start here: it's a keyframe, with
	                * every parameter set needed */
	int damaged;
};

/* Start a new stream. Keeps the buffer; *f must be zeroed the first time. */
void rtp_frame_reset(struct rtp_frame *f, int h265);

/* Free the buffer, and forget the stream */
void rtp_frame_free(struct rtp_frame *f);

/* Add an RTP packet's payload to the frame */
void rtp_frame_add(struct rtp_frame *f, const uint8_t *payload, size_t len);

/* Packets are missing before the next one added: the frame is damaged, and a
 * slice being put together is cut short there */
void rtp_frame_lost(struct rtp_frame *f);

/* Whether a payload is sure to be the first of its frame */
int rtp_frame_starts_with(const struct rtp_frame *f, const uint8_t *payload,
                          size_t len);

/*
 * End the frame, and start the next. Returns its size, or 0 if there's
 * nothing to send. *data is valid until the next rtp_frame_add. Keyframes
 * start with the parameter sets.
 */
size_t rtp_frame_finish(struct rtp_frame *f, const uint8_t **data,
                        struct rtp_frame_info *info);

#endif /* RTP_FRAME_H */
