/* Unit tests for mcast_msg.c */

#undef NDEBUG
#include <arpa/inet.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jansson.h>

#include "jt_message_types.h"
#include "jt_messages.h"

#include "mcast_msg.h"

static struct jt_msg_mcast m;

static struct in_addr ip(uint32_t a)
{
	return (struct in_addr){ htonl(a) };
}

static void join(struct mcast_table *t, uint32_t host, uint32_t group)
{
	struct igmp_msg msg = { .kind = IGMP_REPORT, .version = 2,
	                        .group = ip(group) };

	mcast_table_igmp(t, ip(host), &msg, 1000);
}

static void test_one(void)
{
	struct mcast_table *t = mcast_table_new(500);
	struct igmp_msg query = { .kind = IGMP_QUERY, .version = 2,
	                          .max_resp_ms = 10000 };

	mcast_table_igmp(t, ip(0x0A000001), &query, 1000);
	mcast_table_igmp(t, ip(0x0A000001), &query, 61000);
	join(t, 0x0A000002, 0xEF010102);
	mcast_table_data(t, ip(0x0A000003), ip(0xEF010101), 100, 1000);

	mcast_msg_fill(&m, t, 61000);
	assert(m.time_ms == 61000 && m.since_ms == 500);
	assert(!m.incomplete);
	assert(m.capturing && m.total_groups == 2 && m.num_groups == 2);
	assert(m.num_queriers == 1 && m.queriers[0].in_charge);
	assert(m.queriers[0].seen_gap_s == 60);
	/* In order of address */
	assert(!strcmp(m.groups[0].addr, "239.1.1.1"));
	assert(m.groups[0].num_senders == 1 && m.groups[0].num_members == 0);
	assert(m.groups[0].bytes == 100 && m.groups[0].left_s == 0);
	assert(m.senders[0].bytes == 100 && m.senders[0].idle_s == 60);
	assert(m.groups[1].num_members == 1 && m.members[0].left_s == 200);
	assert(m.members[0].exclude && !m.members[0].presumed);
	mcast_table_free(t);
}

/* More than fits: the totals still say how many there are */
static void test_full(void)
{
	struct mcast_table *t = mcast_table_new(500);
	int members = 0;
	char *s;

	/* The first two are big, the others have one member */
	for (uint32_t g = 0; g < 300; g++) {
		for (uint32_t h = 0; h < (g < 2 ? 100 : 1); h++)
			join(t, 0x0A000001 + h, 0xEF000000 + g);
	}
	mcast_msg_fill(&m, t, 1000);
	assert(m.total_groups == 300 && m.num_groups == JT_MCAST_MAX_GROUPS);
	assert(m.num_members == JT_MCAST_MAX_MEMBERS);
	for (int i = 0; i < m.num_groups; i++) {
		assert(m.groups[i].total_members == (i < 2 ? 100 : 1));
		assert(m.groups[i].left_s == 260);
		/* One place each while there are any */
		assert(m.groups[i].num_members == (i < JT_MCAST_MAX_MEMBERS));
		members += m.groups[i].num_members;
	}
	assert(members == m.num_members);
	mcast_table_free(t);

	/* With places to spare, the big ones share them */
	t = mcast_table_new(500);
	for (uint32_t h = 0; h < 100; h++) {
		join(t, 0x0A000001 + h, 0xEF000001);
		join(t, 0x0A000001 + h, 0xEF000002);
	}
	join(t, 0x0A000001, 0xEF000003);
	mcast_msg_fill(&m, t, 1000);
	assert(m.groups[2].num_members == 1);
	assert(m.groups[0].num_members >= (JT_MCAST_MAX_MEMBERS - 1) / 2);
	assert(m.num_members == JT_MCAST_MAX_MEMBERS);
	assert(jt_mcast_packer(&m, &s) == 0);
	free(s);
	mcast_table_free(t);
}

int main(void)
{
	test_one();
	test_full();
	printf("test-mcast-msg: all tests passed\n");
	return 0;
}
