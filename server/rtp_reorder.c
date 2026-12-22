/*
 * rtp_reorder.c - Puts a stream's RTP packets back in order
 */

#include <stdlib.h>
#include <string.h>

#include "rtp_reorder.h"

#define SLOT(r, seq) (&(r)->slots[(seq) % RTP_REORDER_SLOTS])

static uint16_t seq_of(const uint8_t *packet)
{
	return packet[2] << 8 | packet[3];
}

/* How far a is after b, across the wrap */
static int seq_diff(uint16_t a, uint16_t b)
{
	return (int16_t)(a - b);
}

/* Returns 0 if out of memory */
static int copy_packet(struct rtp_reorder_packet *p, const uint8_t *packet,
                       size_t len, uint64_t now_ms)
{
	p->data = malloc(len);
	if (!p->data)
		return 0;
	memcpy(p->data, packet, len);
	p->len = len;
	p->arrival_ms = now_ms;
	return 1;
}

static void drop_aside(struct rtp_reorder *r)
{
	while (r->num_aside)
		free(r->aside[--r->num_aside].data);
}

/* Deliver the held packet with this number, and go on after it */
static void deliver_held(struct rtp_reorder *r, uint16_t seq, int lost,
                         rtp_reorder_deliver deliver, void *ctx)
{
	uint8_t *data = SLOT(r, seq)->data;

	SLOT(r, seq)->data = NULL;
	r->held--;
	r->next = seq + 1;
	deliver(ctx, data, SLOT(r, seq)->len, lost);
	free(data);
}

/* Deliver those that are due: in order, or held long enough (or all) */
static void deliver_due(struct rtp_reorder *r, uint64_t now_ms, int all,
                        rtp_reorder_deliver deliver, void *ctx)
{
	while (r->held) {
		uint16_t seq = r->next;

		while (!SLOT(r, seq)->data)
			seq++;
		if (seq != r->next && !all &&
		    now_ms - SLOT(r, seq)->arrival_ms < RTP_REORDER_HOLD_MS)
			return;
		deliver_held(r, seq, seq != r->next, deliver, ctx);
	}
}

/* Go on from the packets set aside */
static void resync(struct rtp_reorder *r, uint64_t now_ms,
                   rtp_reorder_deliver deliver, void *ctx)
{
	uint16_t first = seq_of(r->aside[0].data);

	deliver_due(r, now_ms, 1, deliver, ctx);

	for (int i = 1; i < r->num_aside; i++) {
		uint16_t seq = seq_of(r->aside[i].data);

		if (seq_diff(seq, first) < 0)
			first = seq;
	}
	for (int i = 0; i < r->num_aside; i++) {
		struct rtp_reorder_packet *slot =
		    SLOT(r, seq_of(r->aside[i].data));

		*slot = r->aside[i];
		r->held++;
	}
	r->num_aside = 0;
	deliver_held(r, first, 1, deliver, ctx);
}

/* Returns 1 if the stream now goes on from the packets set aside */
static int set_aside(struct rtp_reorder *r, const uint8_t *packet, size_t len,
                     uint64_t now_ms, int run)
{
	for (int i = 0; i < r->num_aside; i++) {
		if (seq_of(r->aside[i].data) == seq_of(packet))
			return 0; /* a duplicate */
	}
	if (r->num_aside &&
	    abs(seq_diff(seq_of(packet),
	                 seq_of(r->aside[r->num_aside - 1].data))) >
	        RTP_REORDER_RUN_STEP)
		drop_aside(r);
	if (copy_packet(&r->aside[r->num_aside], packet, len, now_ms))
		r->num_aside++;
	return r->num_aside >= run;
}

void rtp_reorder_add(struct rtp_reorder *r, const uint8_t *packet, size_t len,
                     uint64_t now_ms, rtp_reorder_deliver deliver, void *ctx)
{
	uint16_t seq = seq_of(packet);
	int ahead;

	if (!r->started) {
		r->started = 1;
		r->next = seq;
		r->last_ms = now_ms;
	}

	ahead = seq_diff(seq, r->next);
	if (ahead < 0 || ahead >= RTP_REORDER_SLOTS) {
		int late = ahead < 0 && ahead > -RTP_REORDER_SLOTS;

		if (late && now_ms - r->last_ms < RTP_REORDER_STOPPED_MS)
			return;
		if (set_aside(r, packet, len, now_ms,
		              late ? RTP_REORDER_LATE_RUN
		                   : RTP_REORDER_FAR_RUN)) {
			resync(r, now_ms, deliver, ctx);
			r->last_ms = now_ms;
		}
	} else {
		drop_aside(r);
		r->last_ms = now_ms;
		if (ahead == 0) {
			deliver(ctx, packet, len, 0);
			r->next++;
		} else if (!SLOT(r, seq)->data) { /* else a duplicate */
			r->held += copy_packet(SLOT(r, seq), packet, len,
			                       now_ms);
		}
	}

	deliver_due(r, now_ms, 0, deliver, ctx);
}

void rtp_reorder_reset(struct rtp_reorder *r)
{
	if (!r->started)
		return;
	drop_aside(r);
	for (int i = 0; r->held; i++) {
		if (r->slots[i].data) {
			free(r->slots[i].data);
			r->slots[i].data = NULL;
			r->held--;
		}
	}
	r->started = 0;
}
