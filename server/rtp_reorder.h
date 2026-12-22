/*
 * rtp_reorder.h - Puts a stream's RTP packets back in order
 *
 * A packet that arrives early waits for the ones before it, for up to
 * RTP_REORDER_HOLD_MS; then those are taken as lost.
 *
 * Packets that don't belong near the next one are set aside. They are strays,
 * dropped when the stream goes on, unless enough come in a row: then the
 * source has restarted (or much was lost), and the stream goes on from them.
 */

#ifndef RTP_REORDER_H
#define RTP_REORDER_H

#include <stddef.h>
#include <stdint.h>

#define RTP_REORDER_HOLD_MS 50
#define RTP_REORDER_SLOTS 1024 /* a power of 2 */

/* In a row, to go on from them: late ones may be just late, or copies, so
 * for those the stream must also have stopped */
#define RTP_REORDER_FAR_RUN 2
#define RTP_REORDER_LATE_RUN 8
#define RTP_REORDER_STOPPED_MS 500
/* ...each this close to the one before, as they can be reordered too */
#define RTP_REORDER_RUN_STEP 64

struct rtp_reorder_packet {
	uint8_t *data; /* NULL if empty */
	size_t len;
	uint64_t arrival_ms;
};

struct rtp_reorder {
	int started;
	uint16_t next;    /* the sequence number to deliver next */
	unsigned int held;
	struct rtp_reorder_packet slots[RTP_REORDER_SLOTS]; /* by seq. number */
	struct rtp_reorder_packet aside[RTP_REORDER_LATE_RUN];
	int num_aside;
	uint64_t last_ms; /* when one last came that belongs */
};

/* Takes the packets in order; lost is set if any are missing before this one */
typedef void (*rtp_reorder_deliver)(void *ctx, const uint8_t *packet,
                                    size_t len, int lost);

/* Add an RTP packet (at least a whole header), and deliver those that are due.
 * now_ms is any clock that doesn't go back. */
void rtp_reorder_add(struct rtp_reorder *r, const uint8_t *packet, size_t len,
                     uint64_t now_ms, rtp_reorder_deliver deliver, void *ctx);

/* Drop what is held, and start a new stream. *r must be zeroed at first. */
void rtp_reorder_reset(struct rtp_reorder *r);

#endif /* RTP_REORDER_H */
