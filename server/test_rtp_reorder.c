/* Unit tests for rtp_reorder.c */

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "rtp_reorder.h"

static char got[256]; /* the sequence numbers delivered; '!' before a gap */

static void deliver(void *ctx, const uint8_t *packet, size_t len, int lost)
{
	size_t n = strlen(got);

	assert(ctx == got && len == 12);
	snprintf(got + n, sizeof(got) - n, "%s%d ", lost ? "!" : "",
	         packet[2] << 8 | packet[3]);
}

static void add(struct rtp_reorder *r, int seq, uint64_t now)
{
	uint8_t p[12] = { 0x80, 96, seq >> 8 & 0xff, seq & 0xff };

	rtp_reorder_add(r, p, sizeof(p), now, deliver, got);
}

static void expect(const char *want)
{
	if (strcmp(got, want)) {
		printf("got \"%s\", not \"%s\"\n", got, want);
		assert(0);
	}
	got[0] = '\0';
}

int main(void)
{
	static struct rtp_reorder r;

	/* In order, across the wrap */
	add(&r, 65534, 0);
	add(&r, 65535, 0);
	add(&r, 0, 0);
	expect("65534 65535 0 ");

	/* Reordered, late and duplicate */
	add(&r, 3, 1);
	add(&r, 2, 1);
	add(&r, 3, 1);
	expect("");
	add(&r, 1, 2);
	expect("1 2 3 ");
	add(&r, 2, 3);
	expect("");

	/* 4 is lost: 5 waits its time, and 7 its own */
	add(&r, 5, 100);
	add(&r, 7, 130);
	add(&r, 8, 100 + RTP_REORDER_HOLD_MS - 1);
	expect("");
	add(&r, 9, 100 + RTP_REORDER_HOLD_MS);
	expect("!5 ");
	add(&r, 10, 130 + RTP_REORDER_HOLD_MS);
	expect("!7 8 9 10 ");

	/* A stray packet is dropped, near or far, and does no harm */
	add(&r, 30000, 200);
	add(&r, 11, 200);
	add(&r, 5, 200);
	add(&r, 12, 200);
	expect("11 12 ");

	/* Two far ones in a row: what is held is delivered, then those. They
	 * can be reordered too. */
	add(&r, 14, 200);
	add(&r, 5001, 200);
	add(&r, 5000, 200);
	add(&r, 5002, 200);
	expect("!14 !5000 5001 5002 ");

	/* A stray that was captured twice is still a stray */
	add(&r, 30000, 200);
	add(&r, 30000, 200);
	add(&r, 5003, 200);
	expect("5003 ");

	/* A second copy of the stream, a burst behind */
	for (int i = 4990; i < 5004; i++)
		add(&r, i, 230);
	add(&r, 5004, 233);
	expect("5004 ");

	/* A source that starts again just behind (a capture in a loop): once
	 * it's clear that the old numbers don't go on */
	for (int i = 0; i < 20; i++)
		add(&r, 4480 + i, 240);
	expect("");
	for (int i = 0; i < RTP_REORDER_LATE_RUN - 1; i++)
		add(&r, 4500 + i, 233 + RTP_REORDER_STOPPED_MS);
	expect("");
	for (int i = RTP_REORDER_LATE_RUN - 1; i < 9; i++)
		add(&r, 4500 + i, 233 + RTP_REORDER_STOPPED_MS);
	expect("!4500 4501 4502 4503 4504 4505 4506 4507 4508 ");

	/* Every packet twice */
	for (int i = 4509; i < 4530; i++) {
		add(&r, i, 800);
		add(&r, i, 800);
	}
	assert(!strchr(got, '!') && strstr(got, "4528 4529 "));
	got[0] = '\0';

	/* As far ahead as can be held */
	add(&r, 4529 + RTP_REORDER_SLOTS, 800);
	expect("");
	add(&r, 4530, 800);
	expect("4530 ");

	rtp_reorder_reset(&r);
	assert(r.held == 0);
	add(&r, 7, 0);
	expect("7 ");

	printf("test-rtp-reorder: all tests passed\n");
	return 0;
}
