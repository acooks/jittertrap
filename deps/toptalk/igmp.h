#ifndef IGMP_H
#define IGMP_H

#include <stddef.h>
#include <stdint.h>
#include <netinet/in.h>

/*
 * Reads IGMP messages: v1 (RFC 1112), v2 (RFC 2236) and v3 (RFC 3376).
 * Addresses are in network byte order, as in the rest of toptalk.
 */

enum igmp_kind {
	IGMP_QUERY,
	IGMP_REPORT, /* v3: read its records with igmp_next_record */
	IGMP_LEAVE   /* v2 */
};

/* v3 group record types, as on the wire */
enum igmp_record_type {
	IGMP_IS_INCLUDE = 1,
	IGMP_IS_EXCLUDE = 2,
	IGMP_TO_INCLUDE = 3,
	IGMP_TO_EXCLUDE = 4,
	IGMP_ALLOW_NEW = 5,
	IGMP_BLOCK_OLD = 6
};

struct igmp_msg {
	enum igmp_kind kind;
	uint8_t version; /* 1 to 3 */

	/* The group reported, left or asked about; 0 in a general query (one
	 * for all groups) and in a v3 report */
	struct in_addr group;

	/* Queries */
	uint32_t max_resp_ms;  /* Hosts answer within this; 0 in v1, which
	                        * doesn't say (hosts take 10 s) */
	/* ...v3 */
	uint8_t suppress;      /* Other routers keep their timers as they are */
	uint8_t robustness;    /* Losses to allow for; 0: not told */
	uint32_t interval_sec; /* Time between general queries; 0: not told */
	const uint8_t *sources; /* 4 bytes each, asked about in the group */
	uint16_t num_sources;

	/* v3 reports */
	const uint8_t *records;
	uint16_t num_records;
};

struct igmp_record {
	enum igmp_record_type type;
	struct in_addr group;
	const uint8_t *sources; /* 4 bytes each */
	uint16_t num_sources;
};

/*
 * Read the message in an IP packet's payload. len is the payload's length
 * according to the IP header: the version of a query depends on it, and short
 * Ethernet frames are padded. The caller must check that all of it was
 * captured: data must hold len bytes. msg points into data.
 *
 * Returns 0, or -1 if this isn't a valid message of those above. Then msg is
 * undefined. In a valid one all sources and records are complete.
 */
int igmp_parse(const uint8_t *data, size_t len, struct igmp_msg *msg);

/*
 * Take the next record from a v3 report: advances msg->records. Skips those
 * of an unknown type, as RFC 3376 asks, or not for a multicast group.
 * Returns 0 if there are no more.
 */
int igmp_next_record(struct igmp_msg *msg, struct igmp_record *rec);

/* The checksum to put in a message in which it's still 0. Of a message with the
 * right one in it, this is 0. */
uint16_t igmp_checksum(const uint8_t *data, size_t len);

/* The i'th of the sources of a query or a record */
struct in_addr igmp_source(const uint8_t *sources, unsigned int i);

#endif
