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
	assert(m.groups[0].packets == 1 && m.groups[0].bytes == 100);
	assert(m.senders[0].bytes == 100 && m.senders[0].idle_s == 60);
	assert(m.groups[1].num_members == 1 && m.members[0].left_s == 200);
	assert(m.members[0].exclude && !m.members[0].presumed);
	assert(!m.members[0].overdue && !m.groups[1].overdue);
	assert(!m.no_querier && !m.several_queriers && !m.rare_gap_s);
	assert(m.lifetime_s == 260);

	/* It didn't answer the query at 61 s, and then its subscription ends */
	mcast_msg_fill(&m, t, 80000);
	assert(m.members[0].overdue && m.groups[1].overdue == 1);
	mcast_table_data(t, ip(0x0A000003), ip(0xEF010102), 100, 260000);
	mcast_table_expire(t, 270000);
	mcast_msg_fill(&m, t, 280000);
	assert(m.num_groups == 1 && m.groups[0].total_members == 0);
	assert(m.groups[0].ran_out_s == 11);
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
	mcast_table_expire(t, 1000);
	mcast_msg_fill(&m, t, 1000);
	assert(m.total_groups == 300 && m.num_groups == JT_MCAST_MAX_GROUPS);
	assert(m.num_members == JT_MCAST_MAX_MEMBERS);
	for (int i = 0; i < m.num_groups; i++) {
		assert(m.groups[i].total_members == (i < 2 ? 100 : 1));
		/* One place each while there are any */
		assert(m.groups[i].num_members == (i < JT_MCAST_MAX_MEMBERS));
		members += m.groups[i].num_members;
	}
	assert(members == m.num_members);

	/* One with traffic is there, wherever its address is */
	mcast_table_data(t, ip(0x0A000001), ip(0xEFFFFFFF), 100, 1000);
	mcast_table_expire(t, 1000);
	mcast_msg_fill(&m, t, 1000);
	assert(m.total_groups == 301 && m.num_groups == JT_MCAST_MAX_GROUPS);
	assert(!strcmp(m.groups[m.num_groups - 1].addr, "239.255.255.255"));
	mcast_table_free(t);

	/* With places to spare, the big ones share them */
	t = mcast_table_new(500);
	for (uint32_t h = 0; h < 100; h++) {
		join(t, 0x0A000001 + h, 0xEF000001);
		join(t, 0x0A000001 + h, 0xEF000002);
	}
	join(t, 0x0A000001, 0xEF000003);
	mcast_table_expire(t, 1000);
	mcast_msg_fill(&m, t, 1000);
	assert(m.groups[2].num_members == 1);
	assert(m.groups[0].num_members >= (JT_MCAST_MAX_MEMBERS - 1) / 2);
	assert(m.num_members == JT_MCAST_MAX_MEMBERS);
	assert(jt_mcast_packer(&m, &s) == 0);
	free(s);
	mcast_table_free(t);
}

/* Groups with a problem and busy ones both get in, and the busiest group's
 * sender is there */
static void test_choice(void)
{
	struct mcast_table *t = mcast_table_new(500);
	int problems = 0;

	for (uint32_t g = 0; g < 200; g++) {
		join(t, 0x0A000001, 0xEF000000 + g);
		mcast_table_data(t, ip(0x0A000002), ip(0xEF000000 + g), 100 + g, 1000);
		join(t, 0x0A000001, 0xEF010000 + g);
	}
	mcast_table_expire(t, 1000);
	mcast_msg_fill(&m, t, 1000);
	assert(m.total_groups == 400 && m.num_groups == JT_MCAST_MAX_GROUPS);
	for (int i = 0; i < m.num_groups; i++)
		problems += !m.groups[i].total_senders;
	assert(problems == JT_MCAST_MAX_GROUPS / 2);
	assert(!strcmp(m.groups[JT_MCAST_MAX_GROUPS / 2 - 1].addr, "239.0.0.199"));
	assert(m.groups[JT_MCAST_MAX_GROUPS / 2 - 1].num_senders == 1);
	mcast_table_free(t);
}

/* An IGMPv3 host that wants another sender doesn't receive this one */
static void test_unwanted(void)
{
	/* Only from 10.0.0.2 */
	static const uint8_t record[] = { IGMP_IS_INCLUDE, 0, 0, 1,
	                                  232, 1, 1, 1, 10, 0, 0, 2 };
	struct igmp_msg msg = { .kind = IGMP_REPORT, .version = 3,
	                        .records = record, .num_records = 1 };
	struct mcast_table *t = mcast_table_new(500);

	mcast_table_igmp(t, ip(0x0A000008), &msg, 1000);
	mcast_table_data(t, ip(0x0A000002), ip(0xE8010101), 100, 1000);
	mcast_table_data(t, ip(0x0A000003), ip(0xE8010101), 100, 1000);
	mcast_table_expire(t, 1000);
	mcast_msg_fill(&m, t, 1000);
	assert(m.num_senders == 2);
	for (int i = 0; i < 2; i++)
		assert(m.senders[i].unwanted == !strcmp(m.senders[i].addr, "10.0.0.3"));

	join(t, 0x0A000009, 0xE8010101); /* wants any */
	mcast_table_expire(t, 1000);
	mcast_msg_fill(&m, t, 1000);
	assert(!m.senders[0].unwanted && !m.senders[1].unwanted);
	mcast_table_free(t);
}

/* What was sent long ago counts for little */
static void test_recent(void)
{
	struct mcast_table *t = mcast_table_new(500);
	char last[INET_ADDRSTRLEN] = "239.0.255.255";

	for (uint32_t g = 0; g < 200; g++) {
		join(t, 0x0A000001, 0xEF000000 + g);
		mcast_table_data(t, ip(0x0A000002), ip(0xEF000000 + g), 1000000, 1000);
	}
	mcast_table_expire(t, 25000);
	join(t, 0x0A000001, 0xEF00FFFF);
	mcast_table_data(t, ip(0x0A000002), ip(0xEF00FFFF), 100000, 25000);
	/* Its second sender sends most */
	mcast_table_data(t, ip(0x0A000003), ip(0xEF00FFFF), 200000, 25000);
	mcast_table_expire(t, 25000);
	mcast_msg_fill(&m, t, 25000);
	assert(m.total_groups == 201 && m.num_groups < 200);
	assert(!strcmp(m.groups[m.num_groups - 1].addr, last));
	assert(!strcmp(m.senders[m.num_senders - 1].addr, "10.0.0.3") ||
	       !strcmp(m.senders[m.num_senders - 2].addr, "10.0.0.3"));
	mcast_table_free(t);
}

/* The one that didn't answer is there, if not all members are */
static void test_overdue_first(void)
{
	struct mcast_table *t = mcast_table_new(500);
	struct igmp_msg query = { .kind = IGMP_QUERY, .version = 3,
	                          .max_resp_ms = 1000 };
	uint8_t record[] = { IGMP_IS_EXCLUDE, 0, 0, 0, 239, 0, 0, 0 };

	for (int asked = 0; asked < 2; asked++) {
		for (int g = 0; g < 100; g++) {
			for (int h = 0; h < 20; h++) {
				struct igmp_msg msg = { .kind = IGMP_REPORT,
				                        .version = 3,
				                        .records = record,
				                        .num_records = 1 };

				record[7] = (uint8_t)g;
				if (!asked || g != 50 || h != 15)
					mcast_table_igmp(t, ip(0x0A000001 + h), &msg,
					                 1000 + 2000 * asked);
			}
		}
		mcast_table_igmp(t, ip(0x0A0000FF), &query, 2000);
	}
	mcast_msg_fill(&m, t, 9000);
	for (int i = 0, first = 0; i < 100; first += m.groups[i++].num_members) {
		assert(m.groups[i].overdue == (i == 50));
		assert(m.members[first].overdue == (i == 50));
	}
	mcast_table_free(t);
}

/* Groups that ended, though they had traffic, leave the places to live ones */
static void test_ended_last(void)
{
	struct mcast_table *t = mcast_table_new(500);

	for (uint32_t g = 0; g < 100; g++) {
		join(t, 0x0A000001, 0xEF000000 + g);
		mcast_table_data(t, ip(0x0A000002), ip(0xEF000000 + g), 1 << 30,
		                 230000);
	}
	for (uint32_t g = 0; g < 100; g++)
		mcast_table_data(t, ip(0x0A000002), ip(0xEF010000 + g), 100,
		                 262000);
	mcast_table_expire(t, 262000);
	mcast_msg_fill(&m, t, 262000);
	assert(m.total_groups == 200 && m.num_groups == JT_MCAST_MAX_GROUPS);
	assert(m.num_senders == 100);
	mcast_table_free(t);
}

int main(void)
{
	test_ended_last();
	test_overdue_first();
	test_one();
	test_choice();
	test_unwanted();
	test_recent();
	test_full();
	printf("test-mcast-msg: all tests passed\n");
	return 0;
}
