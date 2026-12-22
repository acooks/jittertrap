/* Unit tests for igmp.c */

#undef NDEBUG
#include <arpa/inet.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "igmp.h"

static struct igmp_msg msg;

/* Fill in the checksum and parse. On the heap at its exact size, so that ASan
 * sees any read past the end; kept until the next one, as msg points in it. */
static int parse(const uint8_t *data, size_t len)
{
	static uint8_t *copy;
	uint32_t sum = 0;

	free(copy);
	copy = malloc(len ? len : 1);
	assert(copy);
	memcpy(copy, data, len);
	if (len >= 4) {
		copy[2] = copy[3] = 0;
		for (size_t i = 0; i < len; i++)
			sum += i % 2 ? copy[i] : copy[i] << 8;
		while (sum >> 16)
			sum = (sum & 0xFFFF) + (sum >> 16);
		copy[2] = ~sum >> 8 & 0xFF;
		copy[3] = ~sum & 0xFF;
	}
	return igmp_parse(copy, len, &msg);
}

#define PARSE(...)                                                             \
	parse((const uint8_t[]){ __VA_ARGS__ },                                \
	      sizeof((const uint8_t[]){ __VA_ARGS__ }))

static int is_addr(struct in_addr a, const char *want)
{
	return a.s_addr == inet_addr(want);
}

static void test_v1_v2(void)
{
	/* General queries: v1 has no response time */
	assert(PARSE(0x11, 0, 0, 0, 0, 0, 0, 0) == 0);
	assert(msg.kind == IGMP_QUERY && msg.version == 1);
	assert(msg.max_resp_ms == 0 && msg.group.s_addr == 0);
	/* ...nor a group, whatever it says there */
	assert(PARSE(0x11, 0, 0, 0, 239, 1, 2, 3) == 0);
	assert(msg.version == 1 && msg.group.s_addr == 0);
	assert(PARSE(0x11, 0, 0, 0, 10, 0, 0, 1) == 0);
	assert(PARSE(0x11, 100, 0, 0, 0, 0, 0, 0) == 0);
	assert(msg.version == 2 && msg.max_resp_ms == 10000);
	/* v2's isn't in v3's floating point */
	assert(PARSE(0x11, 200, 0, 0, 239, 1, 2, 3) == 0);
	assert(msg.version == 2 && msg.max_resp_ms == 20000);
	assert(is_addr(msg.group, "239.1.2.3"));

	assert(PARSE(0x12, 0, 0, 0, 239, 1, 2, 3) == 0);
	assert(msg.kind == IGMP_REPORT && msg.version == 1);
	assert(PARSE(0x16, 0, 0, 0, 239, 1, 2, 3) == 0);
	assert(msg.kind == IGMP_REPORT && msg.version == 2);
	assert(is_addr(msg.group, "239.1.2.3"));
	assert(PARSE(0x17, 0, 0, 0, 239, 1, 2, 3) == 0);
	assert(msg.kind == IGMP_LEAVE && msg.version == 2);

	/* Not multicast */
	assert(PARSE(0x11, 100, 0, 0, 10, 0, 0, 1) == -1);
	assert(PARSE(0x16, 0, 0, 0, 10, 0, 0, 1) == -1);
	assert(PARSE(0x17, 0, 0, 0, 0, 0, 0, 0) == -1);
	/* Unknown type (DVMRP), and too short */
	assert(PARSE(0x13, 0, 0, 0, 239, 1, 2, 3) == -1);
	assert(PARSE(0x16, 0, 0, 0, 239, 1, 2) == -1);
	assert(PARSE(0) == -1);
	/* Wrong checksum */
	assert(igmp_parse((const uint8_t[]){ 0x16, 0, 1, 2, 239, 1, 2, 3 }, 8,
	                  &msg) == -1);
	/* A captured v2 report for 239.255.255.250, with its own checksum */
	assert(igmp_parse((const uint8_t[]){ 0x16, 0, 0xfa, 0x04, 0xef, 0xff,
	                                     0xff, 0xfa }, 8, &msg) == 0);
}

static void test_v3_query(void)
{
	assert(PARSE(0x11, 100, 0, 0, 0, 0, 0, 0, 0x02, 125, 0, 0) == 0);
	assert(msg.kind == IGMP_QUERY && msg.version == 3);
	assert(msg.max_resp_ms == 10000 && msg.robustness == 2);
	assert(msg.interval_sec == 125 && !msg.suppress);

	/* Times from 128 up: (mantissa + 16) << (exponent + 3). About sources. */
	assert(PARSE(0x11, 0x80, 0, 0, 232, 1, 2, 3, 0x0a, 0xff, 0, 2, 10, 0, 0,
	             1, 10, 0, 0, 2) == 0);
	assert(msg.max_resp_ms == 12800 && msg.interval_sec == 31744);
	assert(msg.suppress && msg.robustness == 2 && msg.num_sources == 2);
	assert(is_addr(igmp_source(msg.sources, 1), "10.0.0.2"));

	/* Lengths between v2's and v3's; sources that aren't all there, or
	 * without a group */
	assert(PARSE(0x11, 100, 0, 0, 0, 0, 0, 0, 0) == -1);
	assert(PARSE(0x11, 100, 0, 0, 0, 0, 0, 0, 0x02, 125, 0) == -1);
	assert(PARSE(0x11, 100, 0, 0, 232, 1, 2, 3, 0x02, 125, 0, 2, 10, 0, 0,
	             1) == -1);
	assert(PARSE(0x11, 100, 0, 0, 0, 0, 0, 0, 0x02, 125, 0, 1, 10, 0, 0,
	             1) == -1);
}

static void test_v3_report(void)
{
	struct igmp_record rec;

	/* A join; one of an unknown type; one with a source and auxiliary
	 * data; one not multicast; a leave */
	assert(PARSE(0x22, 0, 0, 0, 0, 0, 0, 5,
	             4, 0, 0, 0, 239, 1, 2, 3,
	             9, 0, 0, 0, 239, 9, 9, 9,
	             5, 1, 0, 1, 232, 1, 2, 3, 10, 0, 0, 1, 1, 2, 3, 4,
	             4, 0, 0, 0, 10, 0, 0, 1,
	             3, 0, 0, 0, 239, 1, 2, 4) == 0);
	assert(msg.kind == IGMP_REPORT && msg.version == 3);
	assert(igmp_next_record(&msg, &rec));
	assert(rec.type == IGMP_TO_EXCLUDE && rec.num_sources == 0);
	assert(is_addr(rec.group, "239.1.2.3"));
	assert(igmp_next_record(&msg, &rec));
	assert(rec.type == IGMP_ALLOW_NEW && rec.num_sources == 1);
	assert(is_addr(igmp_source(rec.sources, 0), "10.0.0.1"));
	assert(igmp_next_record(&msg, &rec));
	assert(rec.type == IGMP_TO_INCLUDE && is_addr(rec.group, "239.1.2.4"));
	assert(!igmp_next_record(&msg, &rec));

	/* None, though that's odd; fewer than it says; cut short in the
	 * sources and in the auxiliary data */
	assert(PARSE(0x22, 0, 0, 0, 0, 0, 0, 0) == 0);
	assert(!igmp_next_record(&msg, &rec));
	assert(PARSE(0x22, 0, 0, 0, 0, 0, 0, 2, 4, 0, 0, 0, 239, 1, 2, 3) == -1);
	assert(PARSE(0x22, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 2, 239, 1, 2, 3, 10, 0,
	             0, 1) == -1);
	assert(PARSE(0x22, 0, 0, 0, 0, 0, 0, 1, 4, 1, 0, 0, 239, 1, 2, 3) == -1);
	assert(PARSE(0x22, 0, 0, 0, 0, 0, 0, 1, 1, 255, 255, 255, 239, 1, 2, 3) ==
	       -1);
}

int main(void)
{
	test_v1_v2();
	test_v3_query();
	test_v3_report();
	printf("test-igmp: all tests passed\n");
	return 0;
}
