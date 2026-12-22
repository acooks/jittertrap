/*
 * mcast_table.c - Multicast groups with their subscribers and senders
 */

#include <stdlib.h>
#include <string.h>

#include "mcast_table.h"

#define NUM_BUCKETS 256 /* a power of 2 */

struct general_query {
	uint64_t time; /* 0: none */
	uint64_t max_resp_ms;
};

#define NUM_QUERIES 3

/* Not uthash, which exits when it's out of memory */
struct mcast_table {
	struct mcast_group *buckets[NUM_BUCKETS];
	unsigned int num_groups;
	unsigned int num_ended; /* of them, as of the last mcast_table_expire */
	struct mcast_querier queriers[MCAST_MAX_QUERIERS];
	unsigned int num_queriers;
	struct general_query queries[NUM_QUERIES]; /* by any querier, last first */
	uint64_t several_until; /* More than one querier goes on asking */
	uint64_t incomplete_until;
	uint64_t since;
	uint64_t faded; /* Until when recent_bytes are */
};

struct mcast_table *mcast_table_new(uint64_t now)
{
	struct mcast_table *t = calloc(1, sizeof(*t));

	if (t)
		t->since = t->faded = now;
	return t;
}

uint64_t mcast_table_since(const struct mcast_table *t)
{
	return t->since;
}

static void free_group(struct mcast_group *g)
{
	free(g->members);
	free(g->senders);
	free(g);
}

void mcast_table_free(struct mcast_table *t)
{
	if (!t)
		return;
	for (int i = 0; i < NUM_BUCKETS; i++) {
		while (t->buckets[i]) {
			struct mcast_group *g = t->buckets[i];

			t->buckets[i] = g->next;
			free_group(g);
		}
	}
	free(t);
}

static unsigned int bucket_of(struct in_addr group)
{
	uint32_t a = ntohl(group.s_addr);

	return (a * 2654435761u) >> 24 & (NUM_BUCKETS - 1);
}

static struct mcast_group *find_group(const struct mcast_table *t,
                                      struct in_addr group)
{
	struct mcast_group *g = t->buckets[bucket_of(group)];

	while (g && g->addr.s_addr != group.s_addr)
		g = g->next;
	return g;
}

const struct mcast_group *mcast_table_find(const struct mcast_table *t,
                                           struct in_addr group)
{
	return find_group(t, group);
}

static void no_room(struct mcast_table *t, uint64_t now)
{
	t->incomplete_until = now + mcast_table_membership_ms(t);
}

/* Whether it's kept only to tell that its subscriptions ran out, if at all */
static int is_ended(const struct mcast_group *g)
{
	return !g->num_members && !g->num_senders;
}

static void remove_group(struct mcast_table *t, struct mcast_group **link)
{
	struct mcast_group *g = *link;

	*link = g->next;
	free_group(g);
	t->num_groups--;
}

static void drop_ended_groups(struct mcast_table *t)
{
	t->num_ended = 0;
	for (int i = 0; i < NUM_BUCKETS; i++) {
		struct mcast_group **link = &t->buckets[i];

		while (*link) {
			if (is_ended(*link))
				remove_group(t, link);
			else
				link = &(*link)->next;
		}
	}
}

static struct mcast_group *get_group(struct mcast_table *t,
                                     struct in_addr group, uint64_t now)
{
	struct mcast_group *g = find_group(t, group);
	unsigned int bucket = bucket_of(group);

	if (g)
		return g;
	if (t->num_groups >= MCAST_MAX_GROUPS && t->num_ended)
		drop_ended_groups(t);
	if (t->num_groups < MCAST_MAX_GROUPS)
		g = calloc(1, sizeof(*g));
	if (!g) {
		no_room(t, now);
		return NULL;
	}
	g->addr = group;
	g->next = t->buckets[bucket];
	t->buckets[bucket] = g;
	t->num_groups++;
	return g;
}

/* Room for one more in an array of n that doubles when it's full: at 0, 4, 8,
 * 16... Returns 0 if there can't be, and the array is as it was. */
static int grow(void **array, unsigned int n, unsigned int max, size_t size)
{
	void *bigger;

	if (n >= max)
		return 0;
	if (n && (n < 4 || (n & (n - 1))))
		return 1;
	bigger = realloc(*array, (n ? n * 2 : 4) * size);
	if (!bigger)
		return 0;
	*array = bigger;
	return 1;
}

/* The querier's settings, or the defaults for those it doesn't tell */
static uint64_t robustness_of(const struct mcast_querier *q)
{
	return q && q->robustness ? q->robustness : MCAST_DEFAULT_ROBUSTNESS;
}

static uint64_t interval_ms_of(const struct mcast_querier *q)
{
	return 1000ULL * (q && q->interval_sec ? q->interval_sec
	                                       : MCAST_DEFAULT_INTERVAL_SEC);
}

static uint64_t max_resp_ms_of(const struct mcast_querier *q)
{
	return q && q->max_resp_ms ? q->max_resp_ms : MCAST_DEFAULT_MAX_RESP_MS;
}

/* Whether anyone asks in v1 or v2, which v3 hosts then speak too */
static int asked_in_older(const struct mcast_table *t)
{
	for (unsigned int i = 0; i < t->num_queriers; i++) {
		if (t->queriers[i].version < 3)
			return 1;
	}
	return 0;
}

static uint64_t limit_lifetime(uint64_t ms)
{
	if (ms < MCAST_MIN_LIFETIME_MS)
		return MCAST_MIN_LIFETIME_MS;
	return ms < MCAST_MAX_LIFETIME_MS ? ms : MCAST_MAX_LIFETIME_MS;
}

static struct mcast_member *find_member(struct mcast_group *g,
                                        struct in_addr addr)
{
	for (unsigned int i = 0; i < g->num_members; i++) {
		if (g->members[i].addr.s_addr == addr.s_addr)
			return &g->members[i];
	}
	return NULL;
}

static struct mcast_member *add_member(struct mcast_table *t,
                                       struct mcast_group *g,
                                       struct in_addr addr, uint64_t now)
{
	void *members = g->members;
	struct mcast_member *m;

	if (!grow(&members, g->num_members, MCAST_MAX_MEMBERS, sizeof(*m))) {
		g->members_left_out = 1;
		no_room(t, now);
		return NULL;
	}
	g->members = members;
	m = &g->members[g->num_members++];
	memset(m, 0, sizeof(*m));
	m->addr = addr;
	g->ran_out = 0;
	return m;
}

static void remove_member(struct mcast_group *g, struct mcast_member *m)
{
	*m = g->members[--g->num_members];
}

static void add_source(struct mcast_member *m, struct in_addr source)
{
	for (unsigned int i = 0; i < m->num_sources; i++) {
		if (m->sources[i].s_addr == source.s_addr)
			return;
	}
	if (m->num_sources < MCAST_MAX_SOURCES)
		m->sources[m->num_sources++] = source;
	else
		m->more_sources = 1;
}

static void remove_source(struct mcast_member *m, struct in_addr source)
{
	for (unsigned int i = 0; i < m->num_sources; i++) {
		if (m->sources[i].s_addr == source.s_addr) {
			m->sources[i] = m->sources[--m->num_sources];
			return;
		}
	}
}

/* Whether a member is subscribed to nothing, which is how v3 leaves */
static int wants_nothing(const struct mcast_member *m)
{
	return !m->exclude && !m->num_sources && !m->more_sources;
}

static void renew(struct mcast_member *m, uint64_t now, uint64_t expires)
{
	m->renewed = now;
	m->expires = expires;
	m->leaving = 0;
}

static void heard_from(const struct mcast_table *t, struct mcast_member *m,
                       uint8_t version, uint64_t now)
{
	m->version = version;
	renew(m, now, now + mcast_table_membership_ms(t));
	m->presumed_from = m->expires;
}

/* A host that isn't a member leaves, or blocks sources if there are any. If its
 * subscription ran out here, it was still there. When all such have left,
 * nothing is wrong any more. */
static void late_leave(struct mcast_group *g, struct in_addr addr,
                       unsigned int num_blocked)
{
	if (!g->ran_out || g->num_ended > MCAST_MAX_ENDED)
		return;
	for (unsigned int i = 0; i < g->num_ended; i++) {
		if (g->ended[i].addr.s_addr != addr.s_addr)
			continue;
		if (num_blocked && (!g->ended[i].num_sources ||
		                    num_blocked < g->ended[i].num_sources))
			return; /* It still wants others */
		g->ended[i] = g->ended[--g->num_ended];
		if (!g->num_ended)
			g->ran_out = 0;
		return;
	}
}

/* A v1 or v2 report: for every source */
static void old_report(struct mcast_table *t, struct in_addr src,
                       const struct igmp_msg *msg, uint64_t now)
{
	struct mcast_group *g = get_group(t, msg->group, now);
	int all_quiet = asked_in_older(t);
	uint64_t expires = now + mcast_table_membership_ms(t);
	struct mcast_member *m;

	if (!g)
		return;
	m = find_member(g, src);
	if (!m)
		m = add_member(t, g, src, now);
	if (m) {
		m->exclude = 1;
		m->num_sources = m->more_sources = 0;
		heard_from(t, m, msg->version, now);
	}
	/* The others heard it too, those left out included, and won't answer
	 * themselves. Nor will those that spoke v3, if they are asked in an
	 * older version. */
	if (g->members_left_out)
		no_room(t, now);
	for (unsigned int i = 0; i < g->num_members; i++) {
		if (g->members[i].version < 3 || all_quiet)
			renew(&g->members[i], now, expires);
	}
}

static void v3_record(struct mcast_table *t, struct in_addr src,
                      const struct igmp_record *rec, uint64_t now)
{
	int add, whole = rec->type <= IGMP_TO_EXCLUDE;
	struct mcast_group *g = find_group(t, rec->group);
	struct mcast_member *m = g ? find_member(g, src) : NULL;

	if (!m) {
		if (g && !rec->num_sources && rec->type == IGMP_TO_INCLUDE)
			late_leave(g, src, 0);
		if (g && rec->num_sources && rec->type == IGMP_BLOCK_OLD)
			late_leave(g, src, rec->num_sources);
		/* Leaving, or blocking a source, without having joined */
		if (rec->type == IGMP_BLOCK_OLD ||
		    ((rec->type == IGMP_IS_INCLUDE ||
		      rec->type == IGMP_TO_INCLUDE) && !rec->num_sources))
			return;
		g = get_group(t, rec->group, now);
		m = g ? add_member(t, g, src, now) : NULL;
		if (!m)
			return;
	}

	if (whole) {
		m->exclude = rec->type == IGMP_IS_EXCLUDE ||
		             rec->type == IGMP_TO_EXCLUDE;
		m->num_sources = m->more_sources = 0;
	}
	/* ALLOW_NEW adds to the sources wanted, or takes from those excluded.
	 * BLOCK_OLD does the opposite. */
	add = whole || (rec->type == IGMP_ALLOW_NEW) != m->exclude;
	for (unsigned int i = 0; i < rec->num_sources; i++) {
		struct in_addr source = igmp_source(rec->sources, i);

		if (add)
			add_source(m, source);
		else
			remove_source(m, source);
	}

	/* With more sources than there was room for, blocking some may be how it
	 * leaves. It's kept until its next whole report, or it expires. */
	if (wants_nothing(m))
		remove_member(g, m);
	else if (rec->type != IGMP_BLOCK_OLD || !m->more_sources)
		heard_from(t, m, 3, now);
}

/* If there's no room, a new one takes the place of the one not seen for longest,
 * except the one in charge */
static struct mcast_querier *get_querier(struct mcast_table *t,
                                         struct in_addr addr)
{
	const struct mcast_querier *in_charge = mcast_table_querier(t);
	struct mcast_querier *q = NULL;

	for (unsigned int i = 0; i < t->num_queriers; i++) {
		struct mcast_querier *other = &t->queriers[i];

		if (other->addr.s_addr == addr.s_addr)
			return other;
		if (other != in_charge &&
		    (!q || other->last_seen < q->last_seen))
			q = other;
	}
	if (t->num_queriers < MCAST_MAX_QUERIERS)
		q = &t->queriers[t->num_queriers++];
	memset(q, 0, sizeof(*q));
	q->addr = addr;
	return q;
}

/* The querier asks who is still there, having heard someone leave: those that
 * don't answer soon are gone */
static void group_query(struct mcast_table *t, const struct igmp_msg *msg,
                        uint64_t now)
{
	struct mcast_group *g = find_group(t, msg->group);
	uint64_t max_resp_ms = msg->max_resp_ms > MCAST_MIN_GROUP_RESP_MS
	                           ? msg->max_resp_ms
	                           : MCAST_MIN_GROUP_RESP_MS;
	uint64_t expires = now + max_resp_ms *
	                   (msg->robustness ? msg->robustness
	                                    : MCAST_DEFAULT_ROBUSTNESS);

	/* About some sources only, or not to change timers */
	if (!g || msg->num_sources || msg->suppress)
		return;
	/* v1 hosts don't answer these, and others may leave it to them */
	for (unsigned int i = 0; i < g->num_members; i++) {
		if (g->members[i].version == 1 &&
		    !mcast_member_is_presumed(&g->members[i], now))
			return;
	}
	for (unsigned int i = 0; i < g->num_members; i++) {
		if (g->members[i].expires > expires) {
			g->members[i].expires = expires;
			g->members[i].leaving = 1;
		}
	}
}

/* Seen twice, as on a bridge, or from two queriers at once */
static int is_same_query(uint64_t last, uint64_t now)
{
	return last && now - last < 1000;
}

static void general_query(struct mcast_table *t, uint64_t max_resp_ms,
                          uint64_t now)
{
	if (is_same_query(t->queries[0].time, now))
		return;
	memmove(&t->queries[1], &t->queries[0],
	        (NUM_QUERIES - 1) * sizeof(t->queries[0]));
	t->queries[0] = (struct general_query){ now, max_resp_ms };
}

/* q asks. It shouldn't if one with a lower address has asked since it last did,
 * unless that one is gone. */
static void check_turn(struct mcast_table *t, struct mcast_querier *q,
                       uint64_t now)
{
	uint64_t since = now - q->out_of_turn;
	uint64_t window = 3 * (now - q->last_query);
	int out_of_turn = 0;

	for (unsigned int i = 0; i < t->num_queriers && q->last_query; i++) {
		const struct mcast_querier *p = &t->queriers[i];

		out_of_turn |= p->addr.s_addr &&
		               ntohl(p->addr.s_addr) < ntohl(q->addr.s_addr) &&
		               p->last_query > q->last_query;
	}
	if (!out_of_turn)
		return;
	if (window < MCAST_OUT_OF_TURN_MS)
		window = MCAST_OUT_OF_TURN_MS;
	if (q->out_of_turn && since < window) {
		/* Until it should have happened again, twice */
		uint64_t until = now + 2 * since + MCAST_DEFAULT_MAX_RESP_MS;

		if (until > t->several_until)
			t->several_until = until;
	}
	q->out_of_turn = now;
}

static void query(struct mcast_table *t, struct in_addr src,
                  const struct igmp_msg *msg, uint64_t now)
{
	struct mcast_querier *q = get_querier(t, src);

	if (msg->group.s_addr)
		group_query(t, msg, now);

	q->last_seen = now;
	q->version = msg->version;
	q->robustness = msg->robustness; /* 0 before v3, as is */
	q->interval_sec = msg->interval_sec;
	/* One about a group asks for an answer sooner than general ones do */
	if (!msg->group.s_addr) {
		q->max_resp_ms = msg->max_resp_ms;
		if (!is_same_query(q->last_query, now)) {
			check_turn(t, q, now);
			q->prev_query = q->last_query;
			q->last_query = now;
		}
		general_query(t, max_resp_ms_of(q), now);
	}
	/* As long as another router would wait before taking over */
	q->expires = now + limit_lifetime(robustness_of(q) * interval_ms_of(q) +
	                                  max_resp_ms_of(q) / 2);
}

void mcast_table_igmp(struct mcast_table *t, struct in_addr src,
                      struct igmp_msg *msg, uint64_t now)
{
	struct igmp_record rec;
	struct mcast_group *g;
	struct mcast_member *m;

	switch (msg->kind) {
	case IGMP_QUERY:
		query(t, src, msg, now);
		break;
	case IGMP_LEAVE:
		g = find_group(t, msg->group);
		m = g ? find_member(g, src) : NULL;
		if (m)
			remove_member(g, m);
		else if (g)
			late_leave(g, src, 0);
		break;
	case IGMP_REPORT:
		if (msg->version < 3) {
			old_report(t, src, msg, now);
			break;
		}
		while (igmp_next_record(msg, &rec))
			v3_record(t, src, &rec, now);
		break;
	}
}

void mcast_table_data(struct mcast_table *t, struct in_addr src,
                      struct in_addr group, uint32_t bytes, uint64_t now)
{
	struct mcast_group *g = get_group(t, group, now);
	struct mcast_sender *s = NULL;

	if (!g)
		return;
	g->packets++;
	g->bytes += bytes;
	g->recent_bytes += bytes;
	for (unsigned int i = 0; i < g->num_senders && !s; i++) {
		if (g->senders[i].addr.s_addr == src.s_addr)
			s = &g->senders[i];
	}
	if (!s) {
		void *senders = g->senders;

		if (!grow(&senders, g->num_senders, MCAST_MAX_SENDERS,
		          sizeof(*s))) {
			no_room(t, now);
			return;
		}
		g->senders = senders;
		s = &g->senders[g->num_senders++];
		memset(s, 0, sizeof(*s));
		s->addr = src;
	}
	s->packets++;
	s->bytes += bytes;
	s->recent_bytes += bytes;
	s->last_packet = now;
}

static void expire_group(struct mcast_group *g, uint64_t now)
{
	unsigned int num_ended = 0;

	for (unsigned int i = 0; i < g->num_members;) {
		const struct mcast_member *m = &g->members[i];

		if (m->expires > now) {
			i++;
			continue;
		}
		/* Not those that may have been gone for long */
		if (!m->leaving && m->expires <= m->presumed_from) {
			if (num_ended < MCAST_MAX_ENDED)
				g->ended[num_ended] = (struct mcast_ended_member){
					m->addr, m->exclude ? 0 : m->num_sources };
			num_ended++;
		}
		remove_member(g, &g->members[i]);
	}
	if (num_ended && !g->num_members) {
		g->num_ended = num_ended;
		g->ran_out = now;
	}
	for (unsigned int i = 0; i < g->num_senders;) {
		if (now - g->senders[i].last_packet >= MCAST_SENDER_TIMEOUT_MS)
			g->senders[i] = g->senders[--g->num_senders];
		else
			i++;
	}
}

/* An eighth less each second */
static uint64_t fade(uint64_t bytes, uint64_t seconds)
{
	if (seconds > 300)
		return 0;
	while (bytes && seconds--)
		bytes -= (bytes + 7) / 8;
	return bytes;
}

static uint8_t new_weight(uint8_t old, uint64_t bytes)
{
	uint64_t from = old ? 1ULL << (old - 1) : 0;

	/* It was from this to twice as much. A bit out of that is still fine. */
	if (old && old < 60 && bytes >= from - from / 4 &&
	    bytes < 2 * from + from / 2)
		return old;
	return bytes ? (uint8_t)(64 - __builtin_clzll(bytes)) : 0;
}

static void fade_group(struct mcast_group *g, uint64_t seconds)
{
	g->recent_bytes = fade(g->recent_bytes, seconds);
	g->weight = new_weight(g->weight, g->recent_bytes);
	for (unsigned int i = 0; i < g->num_senders; i++) {
		struct mcast_sender *s = &g->senders[i];

		s->recent_bytes = fade(s->recent_bytes, seconds);
		s->weight = new_weight(s->weight, s->recent_bytes);
	}
}

void mcast_table_expire(struct mcast_table *t, uint64_t now)
{
	uint64_t seconds = (now - t->faded) / 1000;

	t->faded += seconds * 1000;
	t->num_ended = 0;
	for (int i = 0; i < NUM_BUCKETS; i++) {
		struct mcast_group **link = &t->buckets[i];

		while (*link) {
			struct mcast_group *g = *link;

			expire_group(g, now);
			fade_group(g, seconds);
			/* Those left out would have expired too */
			if (!mcast_table_is_incomplete(t, now))
				g->members_left_out = 0;
			if (is_ended(g) &&
			    (!g->ran_out ||
			     now - g->ran_out >= MCAST_RAN_OUT_KEEP_MS)) {
				remove_group(t, link);
				continue;
			}
			t->num_ended += is_ended(g);
			link = &g->next;
		}
	}
	for (unsigned int i = 0; i < t->num_queriers;) {
		if (t->queriers[i].expires <= now)
			t->queriers[i] = t->queriers[--t->num_queriers];
		else
			i++;
	}
}

const struct mcast_group *mcast_table_next(const struct mcast_table *t,
                                           const struct mcast_group *g)
{
	unsigned int i = 0;

	if (g) {
		if (g->next)
			return g->next;
		i = bucket_of(g->addr) + 1;
	}
	for (; i < NUM_BUCKETS; i++) {
		if (t->buckets[i])
			return t->buckets[i];
	}
	return NULL;
}

unsigned int mcast_table_num_groups(const struct mcast_table *t)
{
	return t->num_groups;
}

const struct mcast_querier *mcast_table_queriers(const struct mcast_table *t,
                                                 unsigned int *n)
{
	*n = t->num_queriers;
	return t->queriers;
}

const struct mcast_querier *mcast_table_querier(const struct mcast_table *t)
{
	const struct mcast_querier *lowest = NULL;

	for (unsigned int i = 0; i < t->num_queriers; i++) {
		const struct mcast_querier *q = &t->queriers[i];

		if (q->addr.s_addr &&
		    (!lowest ||
		     ntohl(q->addr.s_addr) < ntohl(lowest->addr.s_addr)))
			lowest = q;
	}
	return lowest;
}

/* As the queriers tell it, however long */
static uint64_t told_membership_ms(const struct mcast_table *t)
{
	uint64_t longest = 0;

	/* With none, once: for the defaults */
	for (unsigned int i = 0; i == 0 || i < t->num_queriers; i++) {
		const struct mcast_querier *q =
		    t->num_queriers ? &t->queriers[i] : NULL;
		uint64_t ms = robustness_of(q) * interval_ms_of(q) +
		              max_resp_ms_of(q);

		if (ms > longest)
			longest = ms;
	}
	return longest;
}

uint64_t mcast_table_membership_ms(const struct mcast_table *t)
{
	return limit_lifetime(told_membership_ms(t));
}

int mcast_member_is_presumed(const struct mcast_member *m, uint64_t now)
{
	return now >= m->presumed_from;
}

int mcast_table_is_incomplete(const struct mcast_table *t, uint64_t now)
{
	return now < t->incomplete_until;
}

uint64_t mcast_table_answers_due(const struct mcast_table *t, uint64_t now)
{
	for (int i = 0; i < NUM_QUERIES && t->queries[i].time; i++) {
		const struct general_query *q = &t->queries[i];

		if (now > q->time + q->max_resp_ms + MCAST_ANSWER_GRACE_MS)
			return q->time;
	}
	return 0;
}

/* Switches always pass on 224.0.0.x, subscribed or not */
static int needs_querier(const struct mcast_group *g)
{
	return (g->num_members || g->ran_out) &&
	       ntohl(g->addr.s_addr) >> 8 != 0xE00000;
}

/* The shorter of the last two times between queries, as one may have been
 * lost. 0: not known yet. */
static uint64_t query_gap_ms(const struct mcast_table *t)
{
	uint64_t a, b;

	if (!t->queries[2].time)
		return 0;
	a = t->queries[0].time - t->queries[1].time;
	b = t->queries[1].time - t->queries[2].time;
	return a < b ? a : b;
}

void mcast_table_querier_problems(const struct mcast_table *t, uint64_t now,
                                  struct mcast_querier_problems *p)
{
	uint64_t gap = query_gap_ms(t);
	uint64_t last = t->queries[0].time;
	uint64_t wait;
	const struct mcast_group *g = NULL;

	memset(p, 0, sizeof(*p));
	p->several = now < t->several_until;
	p->lifetime_ms = told_membership_ms(t);
	if (!last)
		wait = 1000ULL * MCAST_DEFAULT_INTERVAL_SEC +
		       MCAST_DEFAULT_MAX_RESP_MS;
	else if (gap)
		wait = 2 * gap + MCAST_DEFAULT_MAX_RESP_MS;
	else
		wait = MCAST_QUERIER_MISSED_MS;
	/* If it asks rarely, it may seem gone before it asks again */
	if (gap * robustness_of(mcast_table_querier(t)) >
	        p->lifetime_ms &&
	    now - last <= wait) {
		p->rare_gap_ms = gap;
	} else if (!t->num_queriers && now - (last ? last : t->since) > wait) {
		while (!p->none && (g = mcast_table_next(t, g)))
			p->none = needs_querier(g);
	}
}
