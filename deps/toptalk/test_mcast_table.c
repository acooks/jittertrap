/* Unit tests for mcast_table.c */

#undef NDEBUG
#include <arpa/inet.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "mcast_table.h"

#define SEC 1000ULL
#define DEFAULT_MEMBERSHIP (260 * SEC)

static struct mcast_table *t;

static struct in_addr ip(const char *s)
{
	struct in_addr a;

	assert(inet_pton(AF_INET, s, &a) == 1);
	return a;
}

/* v1 and v2 reports and leaves */
static void old(const char *src, enum igmp_kind kind, int version,
                const char *group, uint64_t now)
{
	struct igmp_msg msg = { .kind = kind, .version = version };

	msg.group = ip(group);
	mcast_table_igmp(t, ip(src), &msg, now);
}

static void v3(const char *src, enum igmp_record_type type, const char *group,
               const char *source, uint64_t now)
{
	uint8_t rec[12] = { type };
	struct igmp_msg msg = { .kind = IGMP_REPORT, .version = 3 };

	inet_pton(AF_INET, group, rec + 4);
	if (source) {
		rec[3] = 1;
		inet_pton(AF_INET, source, rec + 8);
	}
	msg.records = rec;
	msg.num_records = 1;
	mcast_table_igmp(t, ip(src), &msg, now);
}

static void ask(const char *src, int version, const char *group,
                uint32_t max_resp_ms, uint8_t robustness, uint32_t interval,
                uint64_t now)
{
	struct igmp_msg msg = { .kind = IGMP_QUERY, .version = version,
	                        .max_resp_ms = max_resp_ms,
	                        .robustness = robustness,
	                        .interval_sec = interval };

	msg.group = ip(group);
	mcast_table_igmp(t, ip(src), &msg, now);
}

static const struct mcast_member *member(const char *group, const char *addr)
{
	const struct mcast_group *g = mcast_table_find(t, ip(group));

	for (unsigned int i = 0; g && i < g->num_members; i++) {
		if (g->members[i].addr.s_addr == ip(addr).s_addr)
			return &g->members[i];
	}
	return NULL;
}

#define G "239.1.1.1"
#define A "10.0.0.1"
#define B "10.0.0.2"

static void test_v2(void)
{
	old(A, IGMP_REPORT, 2, G, 0);
	assert(member(G, A)->version == 2 && member(G, A)->exclude);
	assert(member(G, A)->expires == DEFAULT_MEMBERSHIP);
	/* B's report keeps A, which stays quiet */
	old(B, IGMP_REPORT, 2, G, 100 * SEC);
	assert(member(G, A)->expires == 100 * SEC + DEFAULT_MEMBERSHIP);
	assert(member(G, A)->presumed_from == DEFAULT_MEMBERSHIP);

	old(B, IGMP_LEAVE, 2, G, 101 * SEC);
	assert(!member(G, B) && member(G, A));
	old(B, IGMP_LEAVE, 2, "239.9.9.9", 101 * SEC); /* never joined */
	assert(mcast_table_num_groups(t) == 1);

	mcast_table_expire(t, 100 * SEC + DEFAULT_MEMBERSHIP - 1);
	assert(member(G, A));
	mcast_table_expire(t, 100 * SEC + DEFAULT_MEMBERSHIP);
	assert(!member(G, A));
}

static void test_v3(void)
{
	/* Every source, then not one, then leave */
	v3(A, IGMP_TO_EXCLUDE, G, NULL, 0);
	assert(member(G, A)->exclude && member(G, A)->num_sources == 0);
	v3(A, IGMP_BLOCK_OLD, G, "1.1.1.1", 0);
	assert(member(G, A)->exclude && member(G, A)->num_sources == 1);
	v3(A, IGMP_ALLOW_NEW, G, "1.1.1.1", 0);
	assert(member(G, A)->num_sources == 0);
	v3(A, IGMP_TO_INCLUDE, G, NULL, 0);
	assert(!member(G, A));

	/* One source, two, the first again, one, none */
	v3(A, IGMP_ALLOW_NEW, G, "1.1.1.1", 0);
	assert(!member(G, A)->exclude && member(G, A)->num_sources == 1);
	v3(A, IGMP_ALLOW_NEW, G, "2.2.2.2", 0);
	v3(A, IGMP_ALLOW_NEW, G, "1.1.1.1", 0);
	assert(member(G, A)->num_sources == 2);
	v3(A, IGMP_BLOCK_OLD, G, "1.1.1.1", 0);
	assert(member(G, A)->num_sources == 1);
	assert(member(G, A)->sources[0].s_addr == ip("2.2.2.2").s_addr);
	v3(A, IGMP_BLOCK_OLD, G, "2.2.2.2", 0);
	assert(!member(G, A));

	/* Leaving without having joined */
	v3(A, IGMP_TO_INCLUDE, "239.2.2.2", NULL, 0);
	v3(A, IGMP_BLOCK_OLD, "239.2.2.2", "1.1.1.1", 0);
	assert(!mcast_table_find(t, ip("239.2.2.2")));

	/* v3 hosts all report: another's doesn't keep this one */
	v3(A, IGMP_IS_EXCLUDE, G, NULL, 0);
	old(B, IGMP_REPORT, 2, G, 100 * SEC);
	assert(member(G, A)->expires == DEFAULT_MEMBERSHIP);
}

static void test_queriers(void)
{
	unsigned int n;

	assert(!mcast_table_querier(t));
	/* Its timers are used: 3 x 20 s + 4 s */
	ask("10.0.0.9", 3, "0.0.0.0", 4000, 3, 20, 1 * SEC);
	assert(mcast_table_membership_ms(t) == 64 * SEC);
	assert(mcast_table_querier(t)->expires == 63 * SEC);
	/* The lowest address is in charge, but not 0.0.0.0. v2 doesn't tell. */
	ask("0.0.0.0", 2, "0.0.0.0", 10000, 0, 0, 2 * SEC);
	assert(mcast_table_querier(t)->addr.s_addr == ip("10.0.0.9").s_addr);
	ask("9.0.0.10", 2, "0.0.0.0", 10000, 0, 0, 2 * SEC);
	assert(mcast_table_querier(t)->addr.s_addr == ip("9.0.0.10").s_addr);
	assert(mcast_table_membership_ms(t) == DEFAULT_MEMBERSHIP);
	mcast_table_queriers(t, &n);
	assert(n == 3);

	/* Asked about a group, those who don't answer in time are gone. That
	 * shorter response time isn't the one for the timers. */
	old(A, IGMP_REPORT, 2, G, 10 * SEC);
	v3(B, IGMP_IS_EXCLUDE, G, NULL, 10 * SEC);
	ask("9.0.0.10", 2, G, 1000, 0, 0, 11 * SEC);
	assert(mcast_table_membership_ms(t) == DEFAULT_MEMBERSHIP);
	assert(mcast_table_querier(t)->last_query == 2 * SEC);
	v3(B, IGMP_IS_EXCLUDE, G, NULL, 12 * SEC);
	mcast_table_expire(t, 13 * SEC);
	assert(!member(G, A) && member(G, B));

	/* Only the one that stopped asking is forgotten */
	ask("9.0.0.10", 2, "0.0.0.0", 10000, 0, 0, 127 * SEC);
	assert(mcast_table_querier(t)->prev_query == 2 * SEC);
	mcast_table_expire(t, 127 * SEC);
	mcast_table_queriers(t, &n);
	assert(n == 2);
}

/* v1 and v2 hosts, and v3 hosts asked in v2, leave it to one to answer */
static void test_quiet_hosts(void)
{
	v3(A, IGMP_IS_EXCLUDE, G, NULL, 0);
	ask("10.0.0.9", 2, "0.0.0.0", 10000, 0, 0, 200 * SEC);
	old(B, IGMP_REPORT, 2, G, 205 * SEC);
	assert(!mcast_member_is_presumed(member(G, A), 205 * SEC));
	mcast_table_expire(t, 300 * SEC);
	assert(mcast_member_is_presumed(member(G, A), 300 * SEC));
	assert(!mcast_member_is_presumed(member(G, B), 300 * SEC));

	/* A v1 host doesn't answer queries about a group */
	old("10.0.0.3", IGMP_REPORT, 1, G, 300 * SEC);
	ask("10.0.0.9", 2, G, 1000, 0, 0, 301 * SEC);
	mcast_table_expire(t, 310 * SEC);
	assert(member(G, "10.0.0.3") && member(G, A));
}

static void test_odd_queries(void)
{
	const struct mcast_querier *q;
	unsigned int n;
	char addr[INET_ADDRSTRLEN];

	/* One that only asks from 0.0.0.0 sets the timers all the same */
	ask("0.0.0.0", 3, "0.0.0.0", 10000, 2, 300, 0);
	assert(!mcast_table_querier(t));
	assert(mcast_table_membership_ms(t) == 610 * SEC);

	/* Even with no time to answer, there is some */
	v3(A, IGMP_IS_EXCLUDE, G, NULL, 0);
	ask("10.0.0.9", 3, G, 0, 2, 125, 1 * SEC);
	mcast_table_expire(t, 1 * SEC);
	assert(member(G, A));
	mcast_table_expire(t, 3 * SEC);
	assert(!member(G, A));

	/* Timers of days are cut short, and the last querier gets a place */
	for (int i = 1; i <= 20; i++) {
		snprintf(addr, sizeof(addr), "0.0.0.%d", i);
		ask(addr, 3, "0.0.0.0", 3174400, 7, 31744, (3 + i) * SEC);
	}
	assert(mcast_table_membership_ms(t) == MCAST_MAX_LIFETIME_MS);
	ask("10.0.0.9", 2, "0.0.0.0", 10000, 0, 0, 30 * SEC);
	q = mcast_table_queriers(t, &n);
	assert(n == MCAST_MAX_QUERIERS);
	while (n && q[n - 1].addr.s_addr != ip("10.0.0.9").s_addr)
		n--;
	assert(n);
	mcast_table_expire(t, 30 * SEC + MCAST_MAX_LIFETIME_MS);
	mcast_table_queriers(t, &n);
	assert(n == 0);
}

/* More sources than there is room for. Each change is sent twice, as v3 does. */
static void test_many_sources(void)
{
	char addr[INET_ADDRSTRLEN];

	for (int i = 0; i < 40; i++) {
		snprintf(addr, sizeof(addr), "1.1.1.%d", i / 2);
		v3(A, IGMP_ALLOW_NEW, G, addr, 0);
	}
	/* It blocks all those there was room for, but wants the others */
	for (int i = 0; i < 2 * MCAST_MAX_SOURCES; i++) {
		snprintf(addr, sizeof(addr), "1.1.1.%d", i / 2);
		v3(A, IGMP_BLOCK_OLD, G, addr, 10 * SEC);
	}
	assert(member(G, A)->num_sources == 0 && member(G, A)->more_sources);
	/* That may also have been all: it doesn't last longer for it */
	assert(member(G, A)->expires == DEFAULT_MEMBERSHIP);
	v3(A, IGMP_TO_INCLUDE, G, NULL, 11 * SEC);
	assert(!member(G, A));
}

/* One forged query doesn't make members or the real querier go away */
static void test_forged_queries(void)
{
	char addr[INET_ADDRSTRLEN];

	ask("10.0.0.9", 2, "0.0.0.0", 10000, 0, 0, 0);
	ask("10.0.0.1", 3, "0.0.0.0", 100, 1, 1, 1 * SEC);
	v3(A, IGMP_IS_EXCLUDE, G, NULL, 1 * SEC);
	assert(member(G, A)->expires == 1 * SEC + DEFAULT_MEMBERSHIP);
	/* Also when it's the only one there is */
	mcast_table_free(t);
	t = mcast_table_new(0);
	ask("10.0.0.1", 3, "0.0.0.0", 100, 1, 1, 1 * SEC);
	assert(mcast_table_membership_ms(t) == MCAST_MIN_LIFETIME_MS);

	ask("10.0.0.1", 2, "0.0.0.0", 10000, 0, 0, 2 * SEC);
	for (int i = 101; i < 120; i++) {
		snprintf(addr, sizeof(addr), "10.0.0.%d", i);
		ask(addr, 2, "0.0.0.0", 10000, 0, 0, i * SEC);
	}
	assert(mcast_table_querier(t)->addr.s_addr == ip("10.0.0.1").s_addr);
	/* It's about groups, not queriers */
	assert(!mcast_table_is_incomplete(t, 120 * SEC));
}

/* Presumed by the timers there were when it reported */
static void test_presumed_by_own_timers(void)
{
	ask("10.0.0.9", 3, "0.0.0.0", 10000, 2, 300, 0);
	old(A, IGMP_REPORT, 2, G, 0); /* until 610 s */
	mcast_table_expire(t, 606 * SEC); /* the querier is gone */
	assert(!mcast_table_querier(t));
	assert(!mcast_member_is_presumed(member(G, A), 606 * SEC));
	assert(mcast_member_is_presumed(member(G, A), 610 * SEC));

	/* A v1 host only presumed to be there doesn't keep the others */
	old("10.0.0.3", IGMP_REPORT, 1, G, 606 * SEC);
	old(B, IGMP_REPORT, 2, G, 850 * SEC);
	ask("10.0.0.9", 2, G, 1000, 0, 0, 860 * SEC);
	mcast_table_expire(t, 865 * SEC);
	assert(member(G, B)); /* it still counts */
	ask("10.0.0.9", 2, G, 1000, 0, 0, 870 * SEC);
	mcast_table_expire(t, 875 * SEC);
	assert(!member(G, B));
}

static void test_senders(void)
{
	const struct mcast_group *g;

	mcast_table_data(t, ip(A), ip(G), 1000, 0);
	mcast_table_data(t, ip(A), ip(G), 500, 20 * SEC);
	mcast_table_data(t, ip(B), ip(G), 100, 0);
	g = mcast_table_find(t, ip(G));
	assert(g->num_senders == 2 && g->num_members == 0);
	assert(g->senders[0].packets == 2 && g->senders[0].bytes == 1500);
	mcast_table_expire(t, 30 * SEC);
	assert(g->num_senders == 1);
	assert(g->senders[0].addr.s_addr == ip(A).s_addr);
	mcast_table_expire(t, 50 * SEC);
	assert(!mcast_table_find(t, ip(G)));
}

/* Members left out that keep quiet, as another answers, are still missing */
static void test_left_out(void)
{
	char addr[INET_ADDRSTRLEN];

	for (int i = 0; i <= MCAST_MAX_MEMBERS; i++) {
		assert(!mcast_table_is_incomplete(t, 0));
		snprintf(addr, sizeof(addr), "10.1.0.%d", i);
		old(addr, IGMP_REPORT, 2, G, 0);
	}
	old("10.1.0.0", IGMP_REPORT, 2, G, 200 * SEC);
	assert(mcast_table_is_incomplete(t, 400 * SEC));
	assert(!mcast_table_is_incomplete(t, 200 * SEC + DEFAULT_MEMBERSHIP));
}

/* More of everything than there is room for */
static void test_limits(void)
{
	const struct mcast_group *g = NULL;
	unsigned int n = 0;
	char addr[INET_ADDRSTRLEN];

	for (int i = 0; i < 1000; i++) {
		snprintf(addr, sizeof(addr), "239.1.%d.%d", i / 250, i % 250);
		old(A, IGMP_REPORT, 2, addr, 0);
		mcast_table_data(t, ip(A), ip(addr), 1, 0);
		snprintf(addr, sizeof(addr), "10.1.%d.%d", i / 250, i % 250);
		old(addr, IGMP_REPORT, 2, "239.1.0.0", 0);
		mcast_table_data(t, ip(addr), ip("239.1.0.0"), 1, 0);
		v3(B, IGMP_ALLOW_NEW, "239.1.0.1", addr, 0);
		ask(addr, 2, "0.0.0.0", 1000, 0, 0, 0);
	}
	assert(mcast_table_num_groups(t) == MCAST_MAX_GROUPS);
	while ((g = mcast_table_next(t, g)))
		n++;
	assert(n == MCAST_MAX_GROUPS);
	g = mcast_table_find(t, ip("239.1.0.0"));
	assert(g->num_members == MCAST_MAX_MEMBERS);
	assert(g->num_senders == MCAST_MAX_SENDERS);
	assert(member("239.1.0.1", B)->num_sources == MCAST_MAX_SOURCES);
	assert(member("239.1.0.1", B)->more_sources);
	/* Until those left out would have expired: by the timers of the
	 * querier, the last one having come after they did */
	assert(mcast_table_is_incomplete(t, 200 * SEC));
	assert(!mcast_table_is_incomplete(t, 300 * SEC));
	mcast_table_expire(t, 1000 * SEC);
	mcast_table_expire(t, 1600 * SEC);
	assert(mcast_table_num_groups(t) == 0 && !mcast_table_next(t, NULL));
}

static void ask_v2(const char *src, uint64_t now)
{
	ask(src, 2, "0.0.0.0", 10000, 0, 0, now);
}

static int is_overdue(const char *addr, uint64_t now)
{
	return member(G, addr)->renewed < mcast_table_answers_due(t, now);
}

/* A host that doesn't answer a query in time */
static void test_overdue(void)
{
	ask_v2(A, 1 * SEC);
	old(B, IGMP_REPORT, 2, G, 5 * SEC);
	assert(!is_overdue(B, 120 * SEC));
	ask_v2(A, 126 * SEC);
	assert(!is_overdue(B, 137 * SEC));
	assert(is_overdue(B, 139 * SEC));
	/* Another answers, late, for both */
	old("10.0.0.3", IGMP_REPORT, 2, G, 140 * SEC);
	assert(!is_overdue(B, 141 * SEC));
	/* While there is time to answer this one, the last one counts */
	ask_v2(A, 251 * SEC);
	assert(!is_overdue(B, 255 * SEC));
	assert(is_overdue(B, 270 * SEC));
	ask_v2(A, 376 * SEC);
	assert(is_overdue(B, 377 * SEC));
}

static uint64_t ran_out(void)
{
	return mcast_table_find(t, ip(G))->ran_out;
}

/* Subscriptions that end by themselves, unlike after leaving */
static void test_ran_out(void)
{
	ask_v2(A, 1 * SEC);
	old(B, IGMP_REPORT, 2, G, 5 * SEC);
	mcast_table_data(t, ip(A), ip(G), 100, 264 * SEC);
	mcast_table_expire(t, 264 * SEC);
	assert(member(G, B) && !ran_out());
	mcast_table_expire(t, 265 * SEC);
	assert(!member(G, B) && ran_out() == 265 * SEC);
	old(B, IGMP_REPORT, 2, G, 270 * SEC);
	assert(!ran_out());

	/* Someone left, and nobody says to be still there */
	ask(A, 2, G, 1000, 0, 0, 280 * SEC);
	mcast_table_data(t, ip(A), ip(G), 100, 281 * SEC);
	mcast_table_expire(t, 290 * SEC);
	assert(!member(G, B) && !ran_out());
}

/* The group stays for a while without a sender too, unless there's no room */
static void test_ended_groups(void)
{
	char group[INET_ADDRSTRLEN];

	old(B, IGMP_REPORT, 2, G, 1 * SEC);
	mcast_table_expire(t, 300 * SEC);
	assert(ran_out() == 300 * SEC);
	mcast_table_expire(t, 899 * SEC);
	assert(ran_out());
	for (int i = 0; i < MCAST_MAX_GROUPS; i++) {
		snprintf(group, sizeof(group), "239.2.%d.%d", i >> 8, i & 255);
		mcast_table_data(t, ip(A), ip(group), 100, 899 * SEC);
	}
	assert(!mcast_table_find(t, ip(G)) && mcast_table_find(t, ip(group)));
	assert(!mcast_table_is_incomplete(t, 899 * SEC));
}

static void test_ended_group_is_forgotten(void)
{
	old(B, IGMP_REPORT, 2, G, 1 * SEC);
	mcast_table_expire(t, 300 * SEC);
	mcast_table_expire(t, 900 * SEC);
	assert(!mcast_table_find(t, ip(G)));
}

static int weight_after(uint32_t bytes, uint64_t now)
{
	mcast_table_data(t, ip(A), ip(G), bytes, now);
	mcast_table_expire(t, now);
	return mcast_table_find(t, ip(G))->weight;
}

/* Around a power of 2, it stays the same */
static void test_weight(void)
{
	int w = weight_after(1040000, 100);

	assert(w == 20);
	assert(weight_after(15000, 200) == w);  /* 1055000 */
	assert(weight_after(945000, 300) == 21); /* 2000000 */
	mcast_table_expire(t, 2 * SEC + 300);  /* a quarter less */
	assert(mcast_table_find(t, ip(G))->weight == 21);
	mcast_table_data(t, ip(A), ip(G), 1, 29 * SEC);
	mcast_table_expire(t, 30 * SEC);
	assert(mcast_table_find(t, ip(G))->weight < 18);
}

static struct mcast_querier_problems problems(uint64_t now)
{
	struct mcast_querier_problems p;

	mcast_table_expire(t, now);
	mcast_table_querier_problems(t, now, &p);
	return p;
}

static void test_no_querier(void)
{
	/* Always passed on by switches */
	old(B, IGMP_REPORT, 2, "224.0.0.251", 1 * SEC);
	assert(!problems(140 * SEC).none);
	old(B, IGMP_REPORT, 2, G, 100 * SEC);
	assert(!problems(135 * SEC).none);
	assert(problems(136 * SEC).none);
	/* Also after the subscriptions ran out */
	assert(problems(400 * SEC).none);
	ask_v2(A, 401 * SEC);
	assert(!problems(402 * SEC).none);
	/* It may be one that asks rarely */
	old(B, IGMP_REPORT, 2, G, 600 * SEC);
	assert(!problems(700 * SEC).none);
	assert(problems(762 * SEC).none);
}

static void test_rare_queries(void)
{
	old(B, IGMP_REPORT, 2, G, 1 * SEC);
	for (int i = 0; i < 3; i++) {
		ask_v2(A, (1 + 300 * i) * SEC);
		ask_v2(A, (1 + 300 * i) * SEC + 5); /* seen twice */
		old(B, IGMP_REPORT, 2, G, (2 + 300 * i) * SEC);
		assert(problems((3 + 300 * i) * SEC).rare_gap_ms ==
		       (i == 2 ? 300 * SEC : 0));
	}
	/* It seems gone, but it's known to be slow. Until it is gone. */
	old(B, IGMP_REPORT, 2, G, 870 * SEC);
	assert(problems(870 * SEC).rare_gap_ms && !problems(870 * SEC).none);
	assert(!problems(1212 * SEC).rare_gap_ms && problems(1212 * SEC).none);
}

static void test_usual_queries(void)
{
	/* One is lost */
	static const int v2[] = { 1, 126, 376, 501 };
	/* Rare, but the querier says so */
	static const int slow[] = { 1000, 1600, 2200 };

	for (int i = 0; i < 4; i++) {
		ask_v2(A, v2[i] * SEC);
		assert(!problems((v2[i] + 1) * SEC).rare_gap_ms);
	}
	for (int i = 0; i < 3; i++) {
		ask(A, 3, "0.0.0.0", 10000, 2, 600, slow[i] * SEC);
		assert(!problems((slow[i] + 1) * SEC).rare_gap_ms);
	}
	/* Longer than subscriptions are kept here */
	for (int i = 0; i < 3; i++) {
		ask(A, 3, "0.0.0.0", 10000, 7, 600, (3000 + 600 * i) * SEC);
		assert(!problems((3001 + 600 * i) * SEC).rare_gap_ms);
	}
}

static void test_several_queriers(void)
{
	/* One takes over from the other */
	ask_v2(B, 1 * SEC);
	ask_v2(B, 126 * SEC);
	ask_v2(A, 130 * SEC);
	ask_v2(A, 255 * SEC);
	assert(!problems(256 * SEC).several);
	/* The other goes on */
	ask_v2(B, 376 * SEC);
	assert(!problems(377 * SEC).several);
	ask_v2(A, 380 * SEC);
	ask_v2(B, 501 * SEC);
	assert(problems(502 * SEC).several);
	assert(problems(625 * SEC).several);
	/* Until it stops */
	ask_v2(A, 505 * SEC);
	ask_v2(A, 630 * SEC);
	assert(!problems(900 * SEC).several);
}

/* With other intervals it doesn't come and go, though they ask by turns */
static void test_several_at_odds(void)
{
	for (int now = 1; now < 1000; now++) {
		if (now % 125 == 0)
			ask_v2(A, now * SEC);
		if (now % 60 == 0)
			ask_v2(B, now * SEC);
		assert(problems(now * SEC).several == (now >= 300));
	}
}

/* One that starts again asks before it has heard the one in charge */
static void test_querier_restarts(void)
{
	ask_v2(B, 1 * SEC);
	ask_v2(B, 126 * SEC);
	ask_v2(A, 130 * SEC);
	ask_v2(A, 255 * SEC);
	ask_v2(B, 270 * SEC);
	ask_v2(B, 301 * SEC);
	ask_v2(A, 380 * SEC);
	assert(!problems(381 * SEC).several);
}

/* The one in charge asks often, in pairs, and there's a third that stops */
static void test_three_queriers(void)
{
	for (int now = 1; now < 400; now++) {
		if (now % 5 < 2)
			ask_v2(A, now * SEC);
		if (now % 125 == 0)
			ask_v2(B, now * SEC);
		if (now % 20 == 0 && now < 200)
			ask_v2("10.0.0.3", now * SEC);
		assert(problems(now * SEC).several == (now >= 60 && now < 170) ||
		       now >= 170);
	}
	assert(problems(400 * SEC).several);
	assert(problems(600 * SEC).several);
}

/* Both ask only every 10 minutes, as they tell */
static void test_several_slow(void)
{
	for (int now = 600; now <= 3600; now += 600) {
		ask(A, 3, "0.0.0.0", 10000, 2, 600, now * SEC);
		ask(B, 3, "0.0.0.0", 10000, 2, 600, (now + 60) * SEC);
		assert(problems((now + 61) * SEC).several == (now >= 1800));
	}
}

/* A host leaves after its subscription ran out here */
static void test_late_leave(void)
{
	for (int version = 2; version <= 3; version++) {
		old(B, IGMP_REPORT, 2, G, version * 1000 * SEC);
		mcast_table_expire(t, (version * 1000 + 300) * SEC);
		assert(ran_out());
		if (version == 2)
			old(B, IGMP_LEAVE, 2, G, 2301 * SEC);
		else
			v3(B, IGMP_TO_INCLUDE, G, NULL, 3301 * SEC);
		assert(!ran_out());
	}

	/* Another is still there */
	old(A, IGMP_REPORT, 2, G, 5000 * SEC);
	old(B, IGMP_REPORT, 2, G, 5000 * SEC);
	mcast_table_expire(t, 5300 * SEC);
	old(B, IGMP_LEAVE, 2, G, 5301 * SEC);
	old(B, IGMP_LEAVE, 2, G, 5301 * SEC); /* seen twice */
	assert(ran_out());
	old(A, IGMP_LEAVE, 2, G, 5302 * SEC);
	assert(!ran_out());

	/* A vanished long before, and won't leave */
	v3(A, IGMP_TO_EXCLUDE, G, NULL, 5400 * SEC);
	v3(B, IGMP_TO_EXCLUDE, G, NULL, 5500 * SEC);
	mcast_table_expire(t, 5670 * SEC);
	mcast_table_expire(t, 5770 * SEC);
	assert(ran_out());
	v3(B, IGMP_TO_INCLUDE, G, NULL, 5771 * SEC);
	assert(!ran_out());

	v3(B, IGMP_ALLOW_NEW, "232.1.1.1", A, 6000 * SEC);
	v3(B, IGMP_ALLOW_NEW, "232.1.1.2", A, 6000 * SEC);
	v3(B, IGMP_ALLOW_NEW, "232.1.1.2", "10.0.0.9", 6000 * SEC);
	mcast_table_expire(t, 6300 * SEC);
	assert(mcast_table_find(t, ip("232.1.1.1"))->ran_out);
	v3(B, IGMP_BLOCK_OLD, "232.1.1.1", A, 6301 * SEC);
	assert(!mcast_table_find(t, ip("232.1.1.1"))->ran_out);
	/* It still wants the other source */
	v3(B, IGMP_BLOCK_OLD, "232.1.1.2", A, 6301 * SEC);
	assert(mcast_table_find(t, ip("232.1.1.2"))->ran_out);
}

/* As above, but the one in charge is gone, and the other takes over */
static void test_failover(void)
{
	ask_v2(A, 1 * SEC);
	ask_v2(A, 61 * SEC);
	for (int i = 0; i < 3; i++) {
		ask_v2(B, (181 + 60 * i) * SEC);
		assert(!problems((182 + 60 * i) * SEC).several);
	}
}

/* Each query seen twice */
static void test_several_on_a_bridge(void)
{
	for (int i = 0; i < 4; i++) {
		ask_v2(B, (1 + 125 * i) * SEC);
		ask_v2(B, (1 + 125 * i) * SEC + 3);
		ask_v2(A, (5 + 125 * i) * SEC);
		ask_v2(A, (5 + 125 * i) * SEC + 3);
		assert(problems((6 + 125 * i) * SEC).several == (i > 1));
	}
}

int main(void)
{
	void (*tests[])(void) = { test_v2, test_v3, test_queriers,
	                          test_quiet_hosts, test_odd_queries,
	                          test_many_sources, test_forged_queries,
	                          test_presumed_by_own_timers, test_senders,
	                          test_left_out, test_limits, test_overdue,
	                          test_ran_out, test_no_querier,
	                          test_rare_queries, test_usual_queries,
	                          test_several_queriers, test_failover,
	                          test_several_at_odds, test_querier_restarts,
	                          test_three_queriers, test_several_slow,
	                          test_late_leave,
	                          test_several_on_a_bridge, test_ended_groups,
	                          test_ended_group_is_forgotten, test_weight };

	for (unsigned int i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		t = mcast_table_new(0);
		assert(t);
		tests[i]();
		mcast_table_free(t);
	}
	printf("test-mcast-table: all tests passed\n");
	return 0;
}
