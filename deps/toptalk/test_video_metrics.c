/* Unit tests for the RTP metrics in video_metrics.c */

#undef NDEBUG
#include <assert.h>
#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>

#include "flow.h"
#include "video_detect.h"
#include "video_metrics.h"

static struct flow flow;
static struct timeval arrival;

static void begin(void)
{
	video_metrics_cleanup();
	video_metrics_init();
	arrival.tv_sec = 1000;
	flow.ethertype = 0x0800;
	flow.proto = IPPROTO_UDP;
}

static void packet(uint16_t seq, uint32_t ts, int keyframe)
{
	struct rtp_info info = {
		.ssrc = 1, .last_seq = seq, .rtp_timestamp = ts,
		.codec = VIDEO_CODEC_H264, .payload_type = 96,
	};
	assert(video_metrics_rtp_process(&flow, &info, arrival) == 0);
	assert(video_metrics_update_frame(&flow, 1, keyframe, ts, 100) == 0);
}

static struct rtp_info metrics(void)
{
	struct flow_video_info v;

	assert(video_metrics_get(&flow, &v) == 0);
	return v.rtp;
}

static uint32_t loss_after(const int *seqs, int n)
{
	begin();
	for (int i = 0; i < n; i++)
		packet(seqs[i], 0, 0);
	return metrics().seq_loss;
}
#define LOSS(...)                                                              \
	loss_after((const int[]){ __VA_ARGS__ },                               \
	           sizeof((const int[]){ __VA_ARGS__ }) / sizeof(int))

static void test_loss(void)
{
	assert(LOSS(100, 101, 102) == 0);
	assert(LOSS(100, 102, 101, 103) == 0);         /* reordered (#125) */
	assert(LOSS(102, 100, 101, 103) == 0);         /* from the start */
	assert(LOSS(100, 103, 104) == 2);
	assert(LOSS(65534, 65535, 1, 0, 2) == 0);      /* wraps, reordered */
	assert(LOSS(65534, 1) == 2);
	assert(LOSS(100, 102, 5000, 5001, 5002) == 1); /* restarted */
	assert(LOSS(100, 101, 30000, 102, 103) == 0);  /* one stray packet */
	assert(LOSS(1, 1, 2, 2, 3, 3, 6) == 2);        /* duplicates */
	/* Restarted and reordered, then 20004 is lost */
	assert(LOSS(100, 20001, 20000, 20003, 20002, 20005) == 1);

	/* An outage: the timestamp goes on, unlike when a source restarts */
	begin();
	packet(100, 0, 0);
	arrival.tv_sec += 1;
	packet(4600, 90000, 0);
	packet(4601, 90000, 0);
	assert(metrics().seq_loss == 4499);
	begin(); /* ...with every packet twice */
	packet(100, 0, 0);
	packet(100, 0, 0);
	arrival.tv_sec += 1;
	packet(4600, 90000, 0);
	packet(4600, 90000, 0);
	packet(4601, 90000, 0);
	packet(4601, 90000, 0);
	assert(metrics().seq_loss == 4499);
	begin();
	packet(100, 0, 0);
	arrival.tv_sec += 1;
	packet(4600, 1234567, 0);
	packet(4601, 1234567, 0);
	assert(metrics().seq_loss == 0);

	/* Every other pair swapped, over several wraps */
	begin();
	for (int i = 0; i < 200000; i += 2) {
		packet(i + 1, 0, 0);
		packet(i, 0, 0);
	}
	assert(metrics().seq_loss == 0);
}

static void test_frames(void)
{
	uint16_t seq = 0;

	/* ffmpeg: SPS and PPS, then the IDR in several slices, then 9 frames */
	begin();
	for (int gop = 0; gop < 3; gop++) {
		uint32_t ts = gop * 30000;

		packet(seq++, ts, 0);
		packet(seq++, ts, 1);
		packet(seq++, ts, 1);
		for (int i = 1; i < 10; i++)
			packet(seq++, ts + i * 3000, 0);
	}
	assert(metrics().frame_count == 30);
	assert(metrics().keyframe_count == 3);
	assert(metrics().gop_frames == 10);

	/* Packets of neighbouring frames, and of a keyframe, interleaved */
	begin();
	packet(1, 3000, 1);
	packet(3, 6000, 0);
	packet(2, 3000, 1);
	packet(5, 9000, 0);
	packet(4, 6000, 0);
	assert(metrics().frame_count == 3);
	assert(metrics().keyframe_count == 1);

	/* B-frames: timestamps go back, but each is a new frame */
	begin();
	packet(1, 3000, 1);
	packet(2, 12000, 0);
	packet(3, 6000, 0);
	packet(4, 9000, 0);
	assert(metrics().frame_count == 4);
}

int main(void)
{
	test_loss();
	test_frames();
	video_metrics_cleanup();
	printf("test-video-metrics: all tests passed\n");
	return 0;
}
