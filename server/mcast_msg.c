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

static int by_bytes(const void *a, const void *b)
{
	uint64_t x = (*(const struct mcast_group *const *)a)->bytes;
	uint64_t y = (*(const struct mcast_group *const *)b)->bytes;

	return x > y ? -1 : x < y ? 1 : by_addr(a, b);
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
                        const struct mcast_member *m, uint64_t now)
{
	addr_str(m->addr, out->addr);
	out->version = m->version;
	out->exclude = m->exclude;
	out->presumed = mcast_member_is_presumed(m, now);
	out->left_s = seconds(now, m->expires);
	out->num_sources = min(m->num_sources, JT_MCAST_MAX_SOURCES);
	out->more_sources =
	    m->more_sources || m->num_sources > JT_MCAST_MAX_SOURCES;
	for (int i = 0; i < out->num_sources; i++)
		addr_str(m->sources[i], out->sources[i]);
}

static int is_wanted(const struct mcast_group *g, struct in_addr sender)
{
	for (unsigned int i = 0; i < g->num_members; i++) {
		const struct mcast_member *m = &g->members[i];
		int listed = 0;

		if (m->more_sources)
			return 1; /* Unknown, so nothing to warn about */
		for (int k = 0; k < (int)m->num_sources; k++)
			listed |= m->sources[k].s_addr == sender.s_addr;
		if (listed != !!m->exclude)
			return 1;
	}
	return 0;
}

static int by_traffic(const void *a, const void *b)
{
	const struct jt_mcast_group *x = *(struct jt_mcast_group *const *)a;
	const struct jt_mcast_group *y = *(struct jt_mcast_group *const *)b;

	if (x->bytes != y->bytes)
		return x->bytes > y->bytes ? -1 : 1;
	return x < y ? -1 : x > y;
}

/* Each group gets one place, then each that needs it another, and so on until
 * there are no more: a few big groups don't leave the others without. Those
 * with most traffic go first. */
static void share_places(struct jt_msg_mcast *m)
{
	int members = JT_MCAST_MAX_MEMBERS;
	int senders = JT_MCAST_MAX_SENDERS;
	struct jt_mcast_group *order[JT_MCAST_MAX_GROUPS];
	int given;

	for (int i = 0; i < m->num_groups; i++)
		order[i] = &m->groups[i];
	qsort(order, (size_t)m->num_groups, sizeof(order[0]), by_traffic);
	do {
		given = 0;
		for (int i = 0; i < m->num_groups; i++) {
			struct jt_mcast_group *g = order[i];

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

static void fill_group(struct jt_mcast_group *out, const struct mcast_group *g)
{
	addr_str(g->addr, out->addr);
	out->total_members = (int)g->num_members;
	out->total_senders = (int)g->num_senders;
	out->packets = (int64_t)g->packets;
	out->bytes = (int64_t)g->bytes;
}

/* Those of its members and senders there is a place for */
static void fill_group_lists(struct jt_msg_mcast *m,
                             const struct jt_mcast_group *out,
                             const struct mcast_group *g, uint64_t now)
{
	for (int i = 0; i < out->num_members; i++)
		fill_member(&m->members[m->num_members++], &g->members[i], now);
	for (int i = 0; i < out->num_senders; i++) {
		struct jt_mcast_sender *s = &m->senders[m->num_senders++];

		addr_str(g->senders[i].addr, s->addr);
		s->packets = (int64_t)g->senders[i].packets;
		s->bytes = (int64_t)g->senders[i].bytes;
		s->idle_s = seconds(g->senders[i].last_packet, now);
		s->unwanted = !is_wanted(g, g->senders[i].addr);
	}
}

static int has_problem(const struct mcast_group *g)
{
	return !g->num_members || !g->num_senders;
}

/* Which of the n groups are in the message, in order of address, if not all
 * fit: those with most traffic, but at least half are for those without
 * members or senders, if there are so many. Returns how many. */
static int choose_groups(const struct mcast_group **groups, int n)
{
	int problems = 0;
	int others;
	int chosen = 0;

	for (int i = 0; i < n; i++)
		problems += has_problem(groups[i]);
	others = min(n - problems, JT_MCAST_MAX_GROUPS -
	                               min(problems, JT_MCAST_MAX_GROUPS / 2));
	problems = min(problems, JT_MCAST_MAX_GROUPS - others);

	qsort(groups, (size_t)n, sizeof(groups[0]), by_bytes);
	for (int i = 0; i < n; i++) {
		int *left = has_problem(groups[i]) ? &problems : &others;

		if (*left) {
			(*left)--;
			groups[chosen++] = groups[i];
		}
	}
	qsort(groups, (size_t)chosen, sizeof(groups[0]), by_addr);
	return chosen;
}

void mcast_msg_fill(struct jt_msg_mcast *m, const struct mcast_table *t,
                    uint64_t now)
{
	const struct mcast_group *groups[MCAST_MAX_GROUPS];
	const struct mcast_querier *in_charge = mcast_table_querier(t);
	const struct mcast_querier *queriers;
	const struct mcast_group *g = NULL;
	unsigned int n;

	memset(m, 0, sizeof(*m));
	m->capturing = 1;
	m->time_ms = (int64_t)now;
	m->since_ms = (int64_t)mcast_table_since(t);
	m->incomplete = mcast_table_is_incomplete(t, now);

	queriers = mcast_table_queriers(t, &n);
	m->num_queriers = min((int)n, JT_MCAST_MAX_QUERIERS);
	for (int i = 0; i < m->num_queriers; i++) {
		fill_querier(&m->queriers[i], &queriers[i]);
		m->queriers[i].in_charge = &queriers[i] == in_charge;
	}

	while ((g = mcast_table_next(t, g)))
		groups[m->total_groups++] = g;
	m->num_groups = choose_groups(groups, m->total_groups);
	for (int i = 0; i < m->num_groups; i++)
		fill_group(&m->groups[i], groups[i]);
	share_places(m);
	for (int i = 0; i < m->num_groups; i++)
		fill_group_lists(m, &m->groups[i], groups[i], now);
}
