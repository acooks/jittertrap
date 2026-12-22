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

/* So that a few big groups don't leave the others without */
#define MAX_MEMBERS_PER_GROUP 32
#define MAX_SENDERS_PER_GROUP 16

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

static void fill_querier(struct jt_mcast_querier *out,
                         const struct mcast_querier *q, uint64_t now)
{
	addr_str(q->addr, out->addr);
	out->version = q->version;
	out->interval_s = (int)q->interval_sec;
	out->seen_gap_s =
	    q->prev_query ? seconds(q->prev_query, q->last_query) : 0;
	out->max_resp_ms = (int)q->max_resp_ms;
	out->left_s = seconds(now, q->expires);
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

static void fill_group(struct jt_msg_mcast *m, const struct mcast_group *g,
                       uint64_t now)
{
	struct jt_mcast_group *out = &m->groups[m->num_groups++];

	addr_str(g->addr, out->addr);
	out->total_members = (int)g->num_members;
	out->total_senders = (int)g->num_senders;
	out->num_members = min(min(out->total_members, MAX_MEMBERS_PER_GROUP),
	                       JT_MCAST_MAX_MEMBERS - m->num_members);
	out->num_senders = min(min(out->total_senders, MAX_SENDERS_PER_GROUP),
	                       JT_MCAST_MAX_SENDERS - m->num_senders);

	for (int i = 0; i < out->num_members; i++)
		fill_member(&m->members[m->num_members++], &g->members[i], now);
	for (int i = 0; i < out->num_senders; i++) {
		struct jt_mcast_sender *s = &m->senders[m->num_senders++];

		addr_str(g->senders[i].addr, s->addr);
		s->packets = (int64_t)g->senders[i].packets;
		s->bytes = (int64_t)g->senders[i].bytes;
		s->idle_s = seconds(g->senders[i].last_packet, now);
	}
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
	m->dropped = (int64_t)mcast_table_dropped(t);

	queriers = mcast_table_queriers(t, &n);
	m->num_queriers = min((int)n, JT_MCAST_MAX_QUERIERS);
	for (int i = 0; i < m->num_queriers; i++) {
		fill_querier(&m->queriers[i], &queriers[i], now);
		m->queriers[i].in_charge = &queriers[i] == in_charge;
	}

	while ((g = mcast_table_next(t, g)))
		groups[m->total_groups++] = g;
	qsort(groups, (size_t)m->total_groups, sizeof(groups[0]), by_addr);
	for (int i = 0; i < min(m->total_groups, JT_MCAST_MAX_GROUPS); i++)
		fill_group(m, groups[i], now);
}
