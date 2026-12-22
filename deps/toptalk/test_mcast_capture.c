/* From captured frames to the table of multicast groups */

#undef NDEBUG
#include <arpa/inet.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "flow.h"
#include "intervals.h"

#define ETH 14
#define PROTO_IGMP 2
#define PROTO_UDP 17

/* What is in the table for 239.1.2.3, and how many groups there are */
struct seen {
	unsigned int groups, members, senders;
	uint64_t bytes;
};

static void look(const struct mcast_table *t, uint64_t now, void *data)
{
	struct seen *s = data;
	struct in_addr group = { htonl(0xEF010203) };
	const struct mcast_group *g = mcast_table_find(t, group);

	(void)now;
	memset(s, 0, sizeof(*s));
	s->groups = mcast_table_num_groups(t);
	if (g) {
		s->members = g->num_members;
		s->senders = g->num_senders;
		s->bytes = g->num_senders ? g->senders[0].bytes : 0;
	}
}

static struct seen table(void)
{
	struct seen s;

	assert(tt_mcast_read(look, &s) == 0);
	return s;
}

/* An IPv4 packet in an Ethernet frame of frame_len bytes, with ip_off. On the
 * heap at its exact size, so that ASan sees any read past the end. */
static void capture(uint8_t proto, uint32_t dst, const uint8_t *payload,
                    size_t len, uint16_t ip_off, size_t frame_len)
{
	size_t whole = ETH + 20 + len;
	uint8_t *f = calloc(1, whole > frame_len ? whole : frame_len);
	uint8_t *exact = malloc(frame_len);
	struct pcap_pkthdr h = { .ts = { 100, 0 } };
	uint8_t *ip = f + ETH;

	assert(f && exact);
	f[12] = 0x08;
	ip[0] = 0x45;
	ip[2] = (20 + len) >> 8;
	ip[3] = (20 + len) & 0xFF;
	ip[6] = ip_off >> 8;
	ip[7] = ip_off & 0xFF;
	ip[9] = proto;
	ip[12] = 10;
	ip[15] = 1;
	dst = htonl(dst);
	memcpy(ip + 16, &dst, 4);
	memcpy(ip + 20, payload, len);
	memcpy(exact, f, frame_len);
	h.caplen = h.len = frame_len;
	tt_bench_handle_packet(DLT_EN10MB, &h, exact);
	free(f);
	free(exact);
}

int main(void)
{
	/* Join and leave 239.1.2.3: v2, with their checksums */
	const uint8_t join[8] = { 0x16, 0, 0xf8, 0xfa, 239, 1, 2, 3 };
	const uint8_t leave[8] = { 0x17, 0, 0xf7, 0xfa, 239, 1, 2, 3 };
	const uint8_t udp[16] = { 0x13, 0x88, 0x13, 0x89, 0, 16 };
	const uint32_t group = 0xEF010203;
	struct seen s;

	assert(tt_mcast_read(look, &s) == -1); /* before there is a table */
	assert(tt_bench_init() == 0);
	tt_bench_start_intervals((struct timeval){ 100, 0 });
	assert(table().groups == 0);

	/* Not whole: a fragment, and cut short by the capture */
	capture(PROTO_IGMP, group, join, 8, 0x2000, 60);
	capture(PROTO_IGMP, group, join, 8, 1, 60);
	capture(PROTO_IGMP, group, join, 8, 0, ETH + 20 + 7);
	assert(table().groups == 0);

	/* Padded to 60 bytes, as short frames are. It isn't a sender. */
	capture(PROTO_IGMP, group, join, 8, 0, 60);
	s = table();
	assert(s.groups == 1 && s.members == 1 && s.senders == 0);

	/* Traffic to a group, and not to one */
	capture(PROTO_UDP, group, udp, 16, 0, 60);
	capture(PROTO_UDP, group, udp, 16, 0, 60);
	capture(PROTO_UDP, 0x0A000002, udp, 16, 0, 60);
	s = table();
	assert(s.groups == 1 && s.senders == 1 && s.bytes == 120);

	capture(PROTO_IGMP, 0xE0000002, leave, 8, 0, 60);
	s = table();
	assert(s.members == 0 && s.senders == 1);

	/* Another interface starts with an empty table */
	tt_bench_cleanup();
	assert(tt_mcast_read(look, &s) == -1);
	assert(tt_bench_init() == 0);
	assert(table().groups == 0);
	tt_bench_cleanup();

	printf("test-mcast-capture: all tests passed\n");
	return 0;
}
