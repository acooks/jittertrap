/*
 * Captured packets, through what jt-server does with each: toptalk's
 * per-packet path (decoding, stats, TCP, video, RTSP).
 *
 * An input is a byte whose low bit picks the link type (Ethernet or Linux
 * cooked), then packets, each a 2-byte big-endian length and its bytes.
 * Several packets per input reach the code that keeps state between them.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <pcap.h>
#include <pcap/sll.h>

#include "flow.h"
#include "intervals.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	static struct timeval now = { 1000000, 0 };
	static int ready;
	int datalink;

	if (!ready) {
		if (tt_bench_init())
			abort();
		tt_bench_start_intervals(now);
		ready = 1;
	}
	if (size < 1)
		return 0;
	datalink = data[0] & 1 ? DLT_LINUX_SLL : DLT_EN10MB;
	data++;
	size--;

	while (size >= 2) {
		size_t len = (size_t)data[0] << 8 | data[1];
		struct pcap_pkthdr h = { .ts = now };
		uint8_t *pkt;

		data += 2;
		size -= 2;
		if (len > size)
			len = size;
		/* A copy of its own, so that ASan sees reads past its end */
		pkt = malloc(len ? len : 1);
		if (!pkt)
			abort();
		memcpy(pkt, data, len);
		h.caplen = h.len = len;
		tt_bench_handle_packet(datalink, &h, pkt);
		free(pkt);
		data += len;
		size -= len;

		now.tv_usec += 1000;
		if (now.tv_usec >= 1000000) {
			now.tv_sec++;
			now.tv_usec -= 1000000;
		}
		tt_bench_expire_intervals(now);
	}
	return 0;
}
