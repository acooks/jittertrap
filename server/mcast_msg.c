/*
 * mcast_msg.c - The table of multicast groups as a message for the clients
 */

#include <arpa/inet.h>
#include <stdlib.h>
#include <string.h>

#include <jansson.h>

#include "jt_message_types.h"
#include "jt_messages.h"

#include "mcast_msg.h"

static int min(int a, int b)
{
	return a < b ? a : b;
}

static void addr_str(struct in_addr a, char out[INET_ADDRSTRLEN])
{
	inet_ntop(AF_INET, &a, out, INET_ADDRSTRLEN);
}

/* Until or since, in whole seconds; 0 if it isn't */
static int seconds(uint64_t from, uint64_t to)
{
	return to > from ? (int)((to - from) / 1000) : 0;
}

static int by_addr(const void *a, const void *b)
{
	uint32_t x = ntohl((*(const struct mcast_group *const *)a)->addr.s_addr);
	uint32_t y = ntohl((*(const struct mcast_group *const *)b)->addr.s_addr);

	return x < y ? -1 : x > y;
}

static int by_weight(const void *a, const void *b)
{
	int x = (*(const struct mcast_group *const *)a)->weight;
	int y = (*(const struct mcast_group *const *)b)->weight;

	return x != y ? y - x : by_addr(a, b);
}

static int senders_by_weight(const void *a, const void *b)
{
	const struct mcast_sender *x = *(const struct mcast_sender *const *)a;
	const struct mcast_sender *y = *(const struct mcast_sender *const *)b;
	int more = y->weight - x->weight;

	if (more)
		return more;
	return ntohl(x->addr.s_addr) < ntohl(y->addr.s_addr) ? -1 : 1;
}

static void fill_querier(struct jt_mcast_querier *out,
                         const struct mcast_querier *q)
{
	addr_str(q->addr, out->addr);
	out->version = q->version;
	out->interval_s = (int)q->interval_sec;
	out->seen_gap_s =
	    q->prev_query ? seconds(q->prev_query, q->last_query) : 0;
}

static void fill_member(struct jt_mcast_member *out,
                        const struct mcast_member *m, uint64_t due,
                        uint64_t now)
{
	addr_str(m->addr, out->addr);
	out->version = m->version;
	out->exclude = m->exclude;
	out->presumed = mcast_member_is_presumed(m, now);
	out->overdue = m->renewed < due;
	out->left_s = seconds(now, m->expires);
	out->num_sources = min(m->num_sources, JT_MCAST_MAX_SOURCES);
	out->more_sources =
	    m->more_sources || m->num_sources > JT_MCAST_MAX_SOURCES;
	for (int i = 0; i < out->num_sources; i++)
		addr_str(m->sources[i], out->sources[i]);
}

/* Whether a member receives what the sender sends, or may do */
static int is_wanted(const struct mcast_group *g, struct in_addr sender)
{
	if (g->members_left_out)
		return 1;
	for (unsigned int i = 0; i < g->num_members; i++) {
		const struct mcast_member *m = &g->members[i];
		int listed = 0;

		if (m->more_sources)
			return 1;
		for (int k = 0; k < (int)m->num_sources; k++)
			listed |= m->sources[k].s_addr == sender.s_addr;
		if (listed != !!m->exclude)
			return 1;
	}
	return 0;
}

/* A group of the message, and what it's made from */
struct place {
	struct jt_mcast_group *out;
	const struct mcast_group *g;
};

static int places_by_weight(const void *a, const void *b)
{
	const struct place *x = a;
	const struct place *y = b;

	return by_weight(&x->g, &y->g);
}

/* Each group gets one place, then each that needs it another, and so on until
 * there are no more: a few big groups don't leave the others without. Those
 * with most traffic go first. */
static void share_places(struct jt_msg_mcast *m,
                         const struct mcast_group *const *groups)
{
	int members = JT_MCAST_MAX_MEMBERS;
	int senders = JT_MCAST_MAX_SENDERS;
	struct place order[JT_MCAST_MAX_GROUPS];
	int given;

	for (int i = 0; i < m->num_groups; i++)
		order[i] = (struct place){ &m->groups[i], groups[i] };
	qsort(order, (size_t)m->num_groups, sizeof(order[0]), places_by_weight);
	do {
		given = 0;
		for (int i = 0; i < m->num_groups; i++) {
			struct jt_mcast_group *g = order[i].out;

			if (members && g->num_members < g->total_members) {
				g->num_members++;
				members--;
				given = 1;
			}
			if (senders && g->num_senders < g->total_senders) {
				g->num_senders++;
				senders--;
				given = 1;
			}
		}
	} while (given);
}

/* due: see mcast_table_answers_due */
static int num_overdue(const struct mcast_group *g, uint64_t due)
{
	int n = 0;

	for (unsigned int i = 0; i < g->num_members; i++)
		n += g->members[i].renewed < due;
	return n;
}

static void fill_group(struct jt_mcast_group *out, const struct mcast_group *g,
                       uint64_t due, uint64_t now)
{
	addr_str(g->addr, out->addr);
	out->total_members = (int)g->num_members;
	out->total_senders = (int)g->num_senders;
	out->overdue = num_overdue(g, due);
	if (g->ran_out)
		out->ran_out_s = 1 + seconds(g->ran_out, now); /* not 0 */
	out->packets = (int64_t)g->packets;
	out->bytes = (int64_t)g->bytes;
}

/* Those members there is a place for, first those that didn't answer */
static void fill_members(struct jt_msg_mcast *m, int places,
                         const struct mcast_group *g, uint64_t due,
                         uint64_t now)
{
	for (int overdue = 1; overdue >= 0; overdue--) {
		for (unsigned int i = 0; i < g->num_members && places; i++) {
			const struct mcast_member *member = &g->members[i];

			if ((member->renewed < due) != overdue)
				continue;
			fill_member(&m->members[m->num_members++], member, due,
			            now);
			places--;
		}
	}
}

static void fill_group_lists(struct jt_msg_mcast *m,
                             const struct jt_mcast_group *out,
                             const struct mcast_group *g, uint64_t due,
                             uint64_t now)
{
	const struct mcast_sender *senders[MCAST_MAX_SENDERS];

	fill_members(m, out->num_members, g, due, now);
	for (unsigned int i = 0; i < g->num_senders; i++)
		senders[i] = &g->senders[i];
	qsort(senders, g->num_senders, sizeof(senders[0]), senders_by_weight);
	for (int i = 0; i < out->num_senders; i++) {
		struct jt_mcast_sender *s = &m->senders[m->num_senders++];

		addr_str(senders[i]->addr, s->addr);
		s->packets = (int64_t)senders[i]->packets;
		s->bytes = (int64_t)senders[i]->bytes;
		s->idle_s = seconds(senders[i]->last_packet, now);
		s->unwanted = !is_wanted(g, senders[i]->addr);
	}
}

/* Those that come first if not all fit */
enum kind { PROBLEM, FINE, ENDED, NUM_KINDS };

static enum kind kind_of(const struct mcast_group *g, uint64_t due)
{
	if (!g->num_members && !g->num_senders)
		return ENDED;
	if (num_overdue(g, due))
		return PROBLEM;
	for (unsigned int i = 0; i < g->num_senders; i++) {
		if (is_wanted(g, g->senders[i].addr))
			return FINE;
	}
	return PROBLEM; /* No senders, no members, or they want others */
}

/* Which of the n groups are in the message, in order of address, if not all
 * fit: those with most traffic, but at least half are for those with a
 * problem, if there are so many. Those that ended get what is left. Returns how
 * many. */
static int choose_groups(const struct mcast_group **groups, int n,
                         uint64_t due)
{
	uint8_t kinds[MCAST_MAX_GROUPS];
	int num[NUM_KINDS] = { 0 };
	int chosen = 0;

	if (n > JT_MCAST_MAX_GROUPS) {
		qsort(groups, (size_t)n, sizeof(groups[0]), by_weight);
		for (int i = 0; i < n; i++) {
			kinds[i] = (uint8_t)kind_of(groups[i], due);
			num[kinds[i]]++;
		}
		/* How many of each are chosen */
		num[FINE] = min(num[FINE], JT_MCAST_MAX_GROUPS -
		                min(num[PROBLEM], JT_MCAST_MAX_GROUPS / 2));
		num[PROBLEM] = min(num[PROBLEM], JT_MCAST_MAX_GROUPS - num[FINE]);
		num[ENDED] = min(num[ENDED], JT_MCAST_MAX_GROUPS - num[FINE] -
		                 num[PROBLEM]);
		for (int i = 0; i < n; i++) {
			if (num[kinds[i]]) {
				num[kinds[i]]--;
				groups[chosen++] = groups[i];
			}
		}
		n = chosen;
	}
	qsort(groups, (size_t)n, sizeof(groups[0]), by_addr);
	return n;
}

void mcast_msg_fill(struct jt_msg_mcast *m, const struct mcast_table *t,
                    uint64_t now)
{
	const struct mcast_group *groups[MCAST_MAX_GROUPS];
	const struct mcast_querier *in_charge = mcast_table_querier(t);
	const struct mcast_querier *queriers;
	struct mcast_querier_problems problems;
	const struct mcast_group *g = NULL;
	uint64_t due = mcast_table_answers_due(t, now);
	unsigned int n;

	memset(m, 0, sizeof(*m));
	m->capturing = 1;
	m->time_ms = (int64_t)now;
	m->since_ms = (int64_t)mcast_table_since(t);
	m->incomplete = mcast_table_is_incomplete(t, now);

	mcast_table_querier_problems(t, now, &problems);
	m->no_querier = problems.none;
	m->several_queriers = problems.several;
	m->rare_gap_s = (int)(problems.rare_gap_ms / 1000);
	m->lifetime_s = (int)(problems.lifetime_ms / 1000);

	queriers = mcast_table_queriers(t, &n);
	m->num_queriers = min((int)n, JT_MCAST_MAX_QUERIERS);
	for (int i = 0; i < m->num_queriers; i++) {
		fill_querier(&m->queriers[i], &queriers[i]);
		m->queriers[i].in_charge = &queriers[i] == in_charge;
	}

	while ((g = mcast_table_next(t, g)))
		groups[m->total_groups++] = g;
	m->num_groups = choose_groups(groups, m->total_groups, due);
	for (int i = 0; i < m->num_groups; i++)
		fill_group(&m->groups[i], groups[i], due, now);
	share_places(m, groups);
	for (int i = 0; i < m->num_groups; i++)
		fill_group_lists(m, &m->groups[i], groups[i], due, now);
}
