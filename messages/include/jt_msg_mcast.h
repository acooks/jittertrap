#ifndef JT_MSG_MCAST_H
#define JT_MSG_MCAST_H

#include <stdint.h>
#include <netinet/in.h>

int jt_mcast_packer(void *data, char **out);
int jt_mcast_unpacker(json_t *root, void **data);
int jt_mcast_printer(void *data, char *out, int len);
int jt_mcast_free(void *data);
const char *jt_mcast_test_msg_get(void);

/* With all of these full, the message still fits in MAX_JSON_MSG_LEN */
#define JT_MCAST_MAX_QUERIERS 8
#define JT_MCAST_MAX_GROUPS 130
#define JT_MCAST_MAX_MEMBERS 120 /* of all groups together, as is this: */
#define JT_MCAST_MAX_SENDERS 120
#define JT_MCAST_MAX_SOURCES 4   /* per member */

struct jt_mcast_querier {
	char addr[INET_ADDRSTRLEN];
	int version;
	int in_charge;
	int interval_s;    /* Between its queries, as it tells; 0: it doesn't */
	int seen_gap_s;    /* ...and as seen; 0: not two yet */
};

struct jt_mcast_member {
	char addr[INET_ADDRSTRLEN];
	int version;
	int exclude;       /* Wants all sources but these; else only these */
	int presumed;      /* Hasn't reported itself lately, but another did */
	int overdue;       /* Hasn't answered the querier, nor others for it */
	int left_s;
	int more_sources;
	int num_sources;
	char sources[JT_MCAST_MAX_SOURCES][INET_ADDRSTRLEN];
};

struct jt_mcast_sender {
	char addr[INET_ADDRSTRLEN];
	int64_t packets;
	int64_t bytes;
	int idle_s;
	int unwanted;      /* No member wants what this one sends */
};

struct jt_mcast_group {
	char addr[INET_ADDRSTRLEN];
	int total_members; /* Those that didn't fit in the message included */
	int total_senders;
	int overdue;       /* How many of all members are */
	int ran_out_s;     /* Since the last subscription ran out, without
	                    * anyone leaving; 0: it didn't */
	int64_t packets;   /* Of all senders */
	int64_t bytes;
	int num_members;   /* In the message: its part of members below, which */
	int num_senders;   /* are in the order of the groups. Senders too. */
};

struct jt_msg_mcast {
	int capturing;     /* 0: nothing is known */
	int64_t time_ms;   /* When this was so, by a clock of the server */
	int64_t since_ms;  /* ...and when the capture began: counts are from there */
	int total_groups;
	int incomplete;    /* There may be more, that the server has no room for */
	/* What can make subscriptions run out: */
	int no_querier;
	int several_queriers;
	int rare_gap_s;    /* Time between queries, if too long; else 0 */
	int lifetime_s;    /* How long subscriptions last without an answer */
	int num_queriers;
	int num_groups;
	int num_members;
	int num_senders;
	struct jt_mcast_querier queriers[JT_MCAST_MAX_QUERIERS];
	struct jt_mcast_group groups[JT_MCAST_MAX_GROUPS];
	struct jt_mcast_member members[JT_MCAST_MAX_MEMBERS];
	struct jt_mcast_sender senders[JT_MCAST_MAX_SENDERS];
};

#endif
