/* Unit tests for rtp_frame.c */

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rtp_frame.h"

#define ADD(f, ...)                                                            \
	do {                                                                   \
		const uint8_t p_[] = { __VA_ARGS__ };                          \
		rtp_frame_add(f, p_, sizeof(p_));                              \
	} while (0)

/* Finish the frame and check what it holds; key is whether a decoder can start there */
#define EXPECT(f, key, ...)                                                    \
	do {                                                                   \
		const uint8_t e_[] = { __VA_ARGS__ };                          \
		const uint8_t *d_;                                             \
		struct rtp_frame_info i_;                                      \
		assert(rtp_frame_finish(f, &d_, &i_) == sizeof(e_));           \
		assert(!memcmp(d_, e_, sizeof(e_)));                           \
		assert(i_.can_start == (key));                                           \
	} while (0)

static void expect_nothing(struct rtp_frame *f)
{
	const uint8_t *d;
	struct rtp_frame_info info;

	assert(rtp_frame_finish(f, &d, &info) == 0);
}

static void test_h264(struct rtp_frame *f)
{
	rtp_frame_reset(f, 0);

	/* A keyframe without parameter sets is no place to start */
	ADD(f, 0x65, 1);
	EXPECT(f, 0, 0, 0, 0, 2, 0x65, 1);

	/* SEI and two slices make one frame */
	ADD(f, 0x06, 0x05);
	ADD(f, 0x61, 0xaa);
	ADD(f, 0x61, 0xbb);
	EXPECT(f, 0, 0, 0, 0, 2, 0x06, 0x05, 0, 0, 0, 2, 0x61, 0xaa, 0, 0, 0, 2,
	       0x61, 0xbb);

	/* STAP-A of SPS and PPS, then a fragmented IDR; the AUD is dropped */
	ADD(f, 0x09, 0xf0);
	ADD(f, 0x78, 0, 2, 0x67, 1, 0, 2, 0x68, 2);
	ADD(f, 0x7c, 0x85, 3);
	ADD(f, 0x7c, 0x05, 4);
	ADD(f, 0x7c, 0x45, 5);
	EXPECT(f, 1, 0, 0, 0, 2, 0x67, 1, 0, 0, 0, 2, 0x68, 2, 0, 0, 0, 4, 0x65,
	       3, 4, 5);

	/* Later keyframes get the stored parameter sets */
	ADD(f, 0x65, 9);
	EXPECT(f, 1, 0, 0, 0, 2, 0x67, 1, 0, 0, 0, 2, 0x68, 2, 0, 0, 0, 2, 0x65,
	       9);

	/* A fragment without its start, and one without its end */
	ADD(f, 0x7c, 0x41, 1);
	ADD(f, 0x7c, 0x81, 1);
	expect_nothing(f);
	ADD(f, 0x7c, 0x81, 1);
	ADD(f, 0x61, 7);
	EXPECT(f, 0, 0, 0, 0, 2, 0x61, 7);

	/* Parts are missing: what there is of a slice is kept, and a parameter
	 * set after that is stored */
	ADD(f, 0x7c, 0x85, 3);
	rtp_frame_lost(f);
	ADD(f, 0x7c, 0x45, 5);
	ADD(f, 0x68, 9);
	assert(f->damaged);
	EXPECT(f, 1, 0, 0, 0, 2, 0x67, 1, 0, 0, 0, 2, 0x68, 9, 0, 0, 0, 2, 0x65,
	       3);
	assert(!f->damaged);

	/* ...but not a parameter set that was cut short */
	ADD(f, 0x7c, 0x88, 7);
	rtp_frame_lost(f);
	ADD(f, 0x7c, 0x48, 7);
	ADD(f, 0x65, 1);
	EXPECT(f, 1, 0, 0, 0, 2, 0x67, 1, 0, 0, 0, 2, 0x68, 9, 0, 0, 0, 2, 0x65,
	       1);

	/* Malformed: empty, no FU header, STAP-A longer than the packet */
	rtp_frame_add(f, (const uint8_t *)"", 0);
	ADD(f, 0x7c);
	ADD(f, 0x78, 0, 9, 0x61);
	ADD(f, 0x78, 0, 0);
	expect_nothing(f);
}

#define STARTS(f, ...)                                                         \
	rtp_frame_starts_with(f, (const uint8_t[]){ __VA_ARGS__ },             \
	                      sizeof((const uint8_t[]){ __VA_ARGS__ }))

static void test_starts(struct rtp_frame *f)
{
	rtp_frame_reset(f, 0);
	assert(STARTS(f, 0x67, 1, 2, 3));
	assert(STARTS(f, 0x06, 5, 1, 1, 0x80));
	assert(STARTS(f, 0x09, 0xf0)); /* AUD */
	assert(!STARTS(f, 0x7c, 0x85)); /* cut short */
	assert(!STARTS(f, 0x78, 0, 2));
	assert(STARTS(f, 0x78, 0, 2, 0x67, 1));  /* STAP-A */
	assert(STARTS(f, 0x65, 0x88, 1, 2));     /* first_mb_in_slice 0 */
	assert(!STARTS(f, 0x65, 0x48, 1, 2));    /* ...not 0 */
	assert(STARTS(f, 0x7c, 0x85, 0x88, 1));  /* FU-A: first of it */
	assert(!STARTS(f, 0x7c, 0x85, 0x48, 1));
	assert(!STARTS(f, 0x7c, 0x05, 0x88, 1)); /* ...middle */

	rtp_frame_reset(f, 1);
	assert(STARTS(f, 0x40, 1, 2, 3, 4));
	assert(STARTS(f, 0x4e, 1, 5, 1, 1));
	assert(STARTS(f, 0x46, 1, 0x50)); /* AUD */
	assert(STARTS(f, 0x02, 1, 0x80, 1, 2));  /* first_slice_segment */
	assert(!STARTS(f, 0x02, 1, 0x40, 1, 2));
	assert(STARTS(f, 0x62, 1, 0x93, 0x80, 1)); /* FU */
	assert(!STARTS(f, 0x62, 1, 0x93, 0x40, 1));
	assert(!STARTS(f, 0x62, 1, 0x13, 0x80, 1));
}

static void test_h265(struct rtp_frame *f)
{
	rtp_frame_reset(f, 1);

	/* reset forgets the parameter sets */
	ADD(f, 0x26, 1);
	EXPECT(f, 0, 0, 0, 0, 2, 0x26, 1);

	/* AP of VPS and SPS, a PPS, then a fragmented IDR_W_RADL */
	ADD(f, 0x60, 1, 0, 3, 0x40, 1, 7, 0, 3, 0x42, 1, 8);
	ADD(f, 0x44, 1, 9);
	ADD(f, 0x62, 1, 0x93, 0xaa);
	ADD(f, 0x62, 1, 0x53, 0xbb);
	EXPECT(f, 1, 0, 0, 0, 3, 0x40, 1, 7, 0, 0, 0, 3, 0x42, 1, 8, 0, 0, 0, 3,
	       0x44, 1, 9, 0, 0, 0, 4, 0x26, 1, 0xaa, 0xbb);

	/* Two slices */
	ADD(f, 0x02, 1, 1);
	ADD(f, 0x02, 1, 2);
	EXPECT(f, 0, 0, 0, 0, 3, 0x02, 1, 1, 0, 0, 0, 3, 0x02, 1, 2);
}

/* A NAL unit of n fragments of 1000 bytes */
static void add_big(struct rtp_frame *f, int n)
{
	uint8_t p[1002] = { 0x7c };

	for (int i = 0; i < n; i++) {
		p[1] = 1 | (i == 0 ? 0x80 : 0) | (i == n - 1 ? 0x40 : 0);
		memset(p + 2, i, 1000);
		rtp_frame_add(f, p, sizeof(p));
	}
}

static void test_sizes(struct rtp_frame *f)
{
	const uint8_t *d;
	struct rtp_frame_info info;

	rtp_frame_reset(f, 0);

	/* More than 64 KiB is whole */
	add_big(f, 300);
	assert(rtp_frame_finish(f, &d, &info) == 4 + 1 + 300000);
	assert(d[5 + 299999] == (299 & 0xff));

	/* Too large is dropped, and the next frame is fine */
	add_big(f, RTP_FRAME_MAX_SIZE / 1000 + 1);
	expect_nothing(f);
	ADD(f, 0x61, 7);
	EXPECT(f, 0, 0, 0, 0, 2, 0x61, 7);

	/* An oversized parameter set isn't stored */
	uint8_t sps[RTP_FRAME_MAX_PARAM_SIZE + 1] = { 0x67 };
	rtp_frame_add(f, sps, sizeof(sps));
	ADD(f, 0x68, 1);
	ADD(f, 0x65, 1);
	EXPECT(f, 0, 0, 0, 0, 2, 0x68, 1, 0, 0, 0, 2, 0x65, 1);

	/* All the largest parameter sets fit in front */
	rtp_frame_reset(f, 1);
	for (int t = 32; t <= 34; t++) {
		uint8_t ps[RTP_FRAME_MAX_PARAM_SIZE] = { t << 1, 1 };
		rtp_frame_add(f, ps, sizeof(ps));
	}
	ADD(f, 0x26, 1, 5);
	assert(rtp_frame_finish(f, &d, &info) ==
	       3 * (4 + RTP_FRAME_MAX_PARAM_SIZE) + 4 + 3);
	assert(info.can_start && d[4] == 0x40);
}

int main(void)
{
	struct rtp_frame f = { 0 };

	test_h264(&f);
	test_starts(&f);
	test_h265(&f);
	test_sizes(&f);
	rtp_frame_free(&f);
	printf("test-rtp-frame: all tests passed\n");
	return 0;
}
