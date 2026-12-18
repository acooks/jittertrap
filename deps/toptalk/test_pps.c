/*
 * Packets-per-second statistics: feed a constant-rate flow through the
 * stats path, advancing the interval clocks every millisecond as the
 * capture thread does, and check the reported rate.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <net/ethernet.h>

#include "flow.h"
#include "intervals.h"

static int failures;

#define CHECK(cond, ...) do { \
	if (!(cond)) { \
		printf("  FAIL: " __VA_ARGS__); \
		printf("\n"); \
		failures++; \
	} \
} while (0)

/* The flow starts part-way through a one-second PPS window. */
#define START_MS 300

static struct timeval ms_to_tv(long ms)
{
	return (struct timeval){ .tv_sec = 100 + ms / 1000,
	                         .tv_usec = (ms % 1000) * 1000 };
}

/* Send `pps` packets per second for `seconds`, ticking every millisecond.
 * Returns the flow's PPS stats. */
static struct flow_pps_info run_constant_rate(unsigned pps, unsigned seconds,
                                              uint16_t sport)
{
	struct flow_pkt pkt;
	struct flow_pps_info info;

	memset(&pkt, 0, sizeof(pkt));
	pkt.flow_rec.flow.ethertype = ETHERTYPE_IP;
	inet_pton(AF_INET, "10.0.1.1", &pkt.flow_rec.flow.src_ip);
	inet_pton(AF_INET, "10.0.1.2", &pkt.flow_rec.flow.dst_ip);
	pkt.flow_rec.flow.sport = sport;
	pkt.flow_rec.flow.dport = 5004;
	pkt.flow_rec.flow.proto = IPPROTO_UDP;
	pkt.flow_rec.bytes = 1200;
	pkt.flow_rec.packets = 1;

	tt_bench_start_intervals(ms_to_tv(0));
	unsigned sent = 0;
	for (long ms = START_MS; ms < START_MS + (long)seconds * 1000; ms++) {
		/* packet k is due at START_MS + k * 1000 / pps ms (at most one
		 * per ms for the rates tested here) */
		if (sent * 1000UL / pps <= (unsigned long)(ms - START_MS)) {
			pkt.timestamp = ms_to_tv(ms);
			tt_bench_update_stats(&pkt);
			sent++;
		}
		tt_bench_expire_intervals(ms_to_tv(ms));
	}

	memset(&info, 0, sizeof(info));
	int err = tt_bench_get_pps(&pkt.flow_rec.flow, &info);
	assert(!err);
	return info;
}

static void test_rate(unsigned pps, int bucket, uint16_t sport)
{
	unsigned seconds = 5;
	struct flow_pps_info info = run_constant_rate(pps, seconds, sport);
	uint64_t mean = info.pps_samples ? info.pps_sum / info.pps_samples : 0;

	/* Windows end at 1s, 2s, ... 5s: the first (partial) one is discarded,
	 * and the last one (5s-5.3s) hasn't closed, leaving 4 full seconds. */
	printf("%u pps for %us: %u samples, mean %lu pps\n", pps, seconds,
	       info.pps_samples, (unsigned long)mean);
	CHECK(info.pps_samples == seconds - 1,
	      "expected one sample per full second (%u), got %u", seconds - 1,
	      info.pps_samples);
	CHECK(mean == pps, "expected mean %u pps, got %lu", pps,
	      (unsigned long)mean);
	CHECK(info.pps_hist[bucket] == info.pps_samples,
	      "expected every sample in histogram bucket %d", bucket);
}

int main(void)
{
	assert(tt_bench_init() == 0);

	test_rate(30, 1, 40000);	/* RTP video: bucket 10-50 */
	test_rate(400, 3, 40001);	/* bucket 100-500 */

	tt_bench_cleanup();
	if (failures) {
		printf("%d PPS check(s) failed\n", failures);
		return 1;
	}
	printf("All PPS tests passed\n");
	return 0;
}
