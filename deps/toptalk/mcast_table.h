#ifndef MCAST_TABLE_H
#define MCAST_TABLE_H

#include <stdint.h>
#include <netinet/in.h>

#include "igmp.h"

/*
 * Who is subscribed to which IPv4 multicast group, who sends to it, and who
 * asks (the queriers), from the IGMP messages and the traffic seen: what the
 * table of a switch that snoops IGMP should hold.
 *
 * Subscribers are kept per host, as v3 hosts all report. With v1 and v2 only
 * one host per group answers a query and the others keep quiet, so one that
 * answers keeps the others alive too. Some may be gone: see
 * mcast_member_is_presumed.
 *
 * What comes from the network is limited in number: when there is no room, see
 * mcast_table_is_incomplete. Not thread-safe. Times are in ms, from any clock that
 * doesn't go back.
 */

#define MCAST_MAX_GROUPS 512
#define MCAST_MAX_MEMBERS 128 /* per group */
#define MCAST_MAX_SENDERS 32  /* per group */
#define MCAST_MAX_SOURCES 16  /* per member */
#define MCAST_MAX_QUERIERS 8

/* A sender is forgotten after this long without a packet */
#define MCAST_SENDER_TIMEOUT_MS 30000

/* Used until a querier says otherwise, as v1's and v2's don't (RFC 3376, 8) */
#define MCAST_DEFAULT_ROBUSTNESS 2
#define MCAST_DEFAULT_INTERVAL_SEC 125
#define MCAST_DEFAULT_MAX_RESP_MS 10000

/* How long a subscription or querier lasts without being heard from is at least
 * and at most this: a forged query could otherwise make it a second, or days */
#define MCAST_MIN_LIFETIME_MS 10000
#define MCAST_MAX_LIFETIME_MS 3600000

/* A group whose last subscription ran out is kept this long without a sender, to
 * tell why the stream stopped */
#define MCAST_RAN_OUT_KEEP_MS 600000

/* A querier that asked before, and didn't tell how often, isn't missed until
 * after this long: some ask only every 5 minutes */
#define MCAST_QUERIER_MISSED_MS 360000

/* A querier that asks out of turn twice within this time, or 3 times its
 * interval if that is longer, goes on doing so. When one takes over from
 * another, or starts, it does it once. */
#define MCAST_OUT_OF_TURN_MS 600000

/* Answers can be this much later than asked for, on their way */
#define MCAST_ANSWER_GRACE_MS 2000

/* The least time to answer a query about a group */
#define MCAST_MIN_GROUP_RESP_MS 1000

struct mcast_member {
	struct in_addr addr;
	uint8_t version;       /* of the IGMP it speaks */
	uint8_t exclude;       /* Wants every source but these; else only these */
	uint8_t num_sources;
	uint8_t more_sources;  /* There were some there was no room for */
	struct in_addr sources[MCAST_MAX_SOURCES];
	uint8_t leaving;       /* Asked if it's still there, as someone left */
	uint64_t renewed;       /* By its last report, or that of others */
	uint64_t presumed_from; /* When its own last report runs out */
	uint64_t expires;       /* Later, if others reported since */
};

struct mcast_sender {
	struct in_addr addr;
	uint64_t packets;
	uint64_t bytes;
	uint64_t recent_bytes; /* The older, the less they count */
	uint8_t weight; /* See mcast_table_expire */
	uint64_t last_packet;
};

/* A member whose subscription ran out */
struct mcast_ended_member {
	struct in_addr addr;
	uint8_t num_sources; /* If it wanted only those; else 0 */
};

#define MCAST_MAX_ENDED 8 /* per group; if there are more, they aren't kept */

struct mcast_group {
	struct in_addr addr;
	struct mcast_member *members;
	unsigned int num_members;
	int members_left_out; /* There was no room for some, which may be there */
	uint64_t ran_out; /* When the last members' subscriptions did, without
	                   * them leaving. 0: they didn't, or there are new
	                   * members, or they have left since */
	struct mcast_ended_member ended[MCAST_MAX_ENDED]; /* These did */
	unsigned int num_ended; /* May be more than fit */
	struct mcast_sender *senders;
	unsigned int num_senders;
	uint64_t packets; /* of all senders, forgotten ones too */
	uint64_t bytes;
	uint64_t recent_bytes; /* as in a sender, as is this: */
	uint8_t weight;
	struct mcast_group *next; /* in the same hash bucket */
};

struct mcast_querier {
	struct in_addr addr;
	uint8_t version;
	uint8_t robustness;    /* 0: not told */
	uint32_t interval_sec; /* 0: not told */
	uint32_t max_resp_ms;
	uint64_t last_query;   /* general ones only, as is prev_query: */
	uint64_t prev_query;   /* the time between them. 0: none yet */
	uint64_t out_of_turn;  /* When it last asked though it shouldn't have */
	uint64_t last_seen;    /* any query */
	uint64_t expires;
};

struct mcast_table;

struct mcast_table *mcast_table_new(uint64_t now); /* NULL if out of memory */
void mcast_table_free(struct mcast_table *t);

/* An IGMP message from the host src. Uses up msg's records. */
void mcast_table_igmp(struct mcast_table *t, struct in_addr src,
                      struct igmp_msg *msg, uint64_t now);

/* Packets of other kinds sent to a multicast group */
void mcast_table_data(struct mcast_table *t, struct in_addr src,
                      struct in_addr group, uint32_t bytes, uint64_t now);

/* Forget what has expired. Call it regularly, and before reading. It also sets
 * the weights, to compare groups or senders by recent traffic: one more is about
 * twice as much. They change only when the traffic clearly does, so that similar
 * ones don't take turns. 0: none. */
void mcast_table_expire(struct mcast_table *t, uint64_t now);

/* Every group, in no order: start with NULL. NULL after the last one. */
const struct mcast_group *mcast_table_next(const struct mcast_table *t,
                                           const struct mcast_group *g);
const struct mcast_group *mcast_table_find(const struct mcast_table *t,
                                           struct in_addr group);
unsigned int mcast_table_num_groups(const struct mcast_table *t);
const struct mcast_querier *mcast_table_queriers(const struct mcast_table *t,
                                                 unsigned int *n);

/* The one in charge: of those there are, the one with the lowest address
 * (RFC 2236). Not 0.0.0.0, which some switches ask from. NULL if none. */
const struct mcast_querier *mcast_table_querier(const struct mcast_table *t);

/* How long a subscription lasts without a new report. If there are several
 * queriers, by the one that allows the most: another may be a forged one. */
uint64_t mcast_table_membership_ms(const struct mcast_table *t);

/* Whether the member's own report has run out, but it's still listed because
 * another reported: it may be keeping quiet, or be gone */
int mcast_member_is_presumed(const struct mcast_member *m, uint64_t now);

/* Members that were not renewed since this time haven't answered a general
 * query, nor others for them, though the time to do so is over: their
 * subscriptions are going to run out. 0: no such query. */
uint64_t mcast_table_answers_due(const struct mcast_table *t, uint64_t now);

/* What can make subscriptions run out */
struct mcast_querier_problems {
	int none;      /* Long enough to be sure, and there are subscriptions
	                * that need one */
	int several;   /* One should keep quiet when it hears the other */
	uint64_t rare_gap_ms; /* Time between queries, if subscriptions run out in
	                       * between, or if a single query or answer is
	                       * lost; else 0 */
	uint64_t lifetime_ms; /* Of a subscription, by what the queriers tell */
};
void mcast_table_querier_problems(const struct mcast_table *t, uint64_t now,
                                  struct mcast_querier_problems *p);

/* When it was made: nothing from before is in it */
uint64_t mcast_table_since(const struct mcast_table *t);

/* Whether there may be groups, members or senders that aren't in the table, as
 * there was no room: until a subscription left out would have expired */
int mcast_table_is_incomplete(const struct mcast_table *t, uint64_t now);

#endif
