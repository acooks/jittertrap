/*
 * igmp.c - Reads IGMP messages
 */

#include <string.h>

#include "igmp.h"

/* Message types on the wire */
#define TYPE_QUERY 0x11
#define TYPE_V1_REPORT 0x12
#define TYPE_V2_REPORT 0x16
#define TYPE_V2_LEAVE 0x17
#define TYPE_V3_REPORT 0x22

#define HDR_LEN 8         /* also of a record without its sources */
#define V3_QUERY_HDR_LEN 12
#define ADDR_LEN 4

static uint16_t read_be16(const uint8_t *p)
{
	return p[0] << 8 | p[1];
}

static struct in_addr read_addr(const uint8_t *p)
{
	struct in_addr a;

	memcpy(&a, p, sizeof(a));
	return a;
}

struct in_addr igmp_source(const uint8_t *sources, unsigned int i)
{
	return read_addr(sources + i * ADDR_LEN);
}

static int is_multicast(struct in_addr a)
{
	return IN_MULTICAST(ntohl(a.s_addr));
}

/* Over the whole message, its checksum included, this is 0 */
static uint16_t checksum(const uint8_t *data, size_t len)
{
	uint32_t sum = 0;

	for (; len >= 2; data += 2, len -= 2) {
		sum += read_be16(data);
		sum = (sum & 0xFFFF) + (sum >> 16);
	}
	if (len)
		sum += data[0] << 8;
	sum = (sum & 0xFFFF) + (sum >> 16);
	return ~sum & 0xFFFF;
}

/* v3's times: from 128 up, 3 bits of exponent and 4 of mantissa */
static uint32_t decode_time(uint8_t code)
{
	if (code < 128)
		return code;
	return (uint32_t)((code & 0x0F) | 0x10) << (((code >> 4) & 0x07) + 3);
}

static int parse_query(const uint8_t *data, size_t len, struct igmp_msg *msg)
{
	uint8_t max_resp_code = data[1];

	msg->kind = IGMP_QUERY;
	/* v1 has general queries only: what the group says is to be ignored */
	if (len == HDR_LEN && !max_resp_code) {
		msg->version = 1;
		msg->group.s_addr = 0;
		return 0;
	}

	/* The group can be 0 (any) */
	if (msg->group.s_addr && !is_multicast(msg->group))
		return -1;

	/* RFC 3376, 7.1: the length tells v3 from the others, and queries of
	 * the lengths between are to be ignored */
	if (len == HDR_LEN) {
		msg->version = 2;
		msg->max_resp_ms = max_resp_code * 100;
		return 0;
	}
	if (len < V3_QUERY_HDR_LEN)
		return -1;

	msg->version = 3;
	msg->max_resp_ms = decode_time(max_resp_code) * 100;
	msg->suppress = data[8] >> 3 & 1;
	msg->robustness = data[8] & 0x07;
	msg->interval_sec = decode_time(data[9]);
	msg->num_sources = read_be16(data + 10);
	msg->sources = data + V3_QUERY_HDR_LEN;
	if ((size_t)msg->num_sources * ADDR_LEN > len - V3_QUERY_HDR_LEN)
		return -1;
	/* Only a query about a group can be about sources */
	return msg->num_sources && !msg->group.s_addr ? -1 : 0;
}

/* A record's length, with its sources and auxiliary data */
static size_t record_len(const uint8_t *rec)
{
	return HDR_LEN + (size_t)read_be16(rec + 2) * ADDR_LEN +
	       (size_t)rec[1] * 4;
}

static int parse_v3_report(const uint8_t *data, size_t len,
                           struct igmp_msg *msg)
{
	const uint8_t *rec = data + HDR_LEN;
	size_t left = len - HDR_LEN;

	msg->kind = IGMP_REPORT;
	msg->version = 3;
	msg->group.s_addr = 0; /* the number of records is there */
	msg->num_records = read_be16(data + 6);
	msg->records = rec;

	for (unsigned int i = 0; i < msg->num_records; i++) {
		size_t n;

		if (left < HDR_LEN)
			return -1;
		n = record_len(rec);
		if (left < n)
			return -1;
		rec += n;
		left -= n;
	}
	return 0;
}

int igmp_parse(const uint8_t *data, size_t len, struct igmp_msg *msg)
{
	if (len < HDR_LEN || checksum(data, len))
		return -1;

	memset(msg, 0, sizeof(*msg));
	msg->group = read_addr(data + 4);

	switch (data[0]) {
	case TYPE_QUERY:
		return parse_query(data, len, msg);
	case TYPE_V3_REPORT:
		return parse_v3_report(data, len, msg);
	case TYPE_V1_REPORT:
		msg->kind = IGMP_REPORT;
		msg->version = 1;
		break;
	case TYPE_V2_REPORT:
		msg->kind = IGMP_REPORT;
		msg->version = 2;
		break;
	case TYPE_V2_LEAVE:
		msg->kind = IGMP_LEAVE;
		msg->version = 2;
		break;
	default:
		return -1;
	}
	return is_multicast(msg->group) ? 0 : -1;
}

int igmp_next_record(struct igmp_msg *msg, struct igmp_record *rec)
{
	while (msg->num_records) {
		const uint8_t *p = msg->records;

		msg->records += record_len(p);
		msg->num_records--;

		rec->group = read_addr(p + 4);
		if (p[0] < IGMP_IS_INCLUDE || p[0] > IGMP_BLOCK_OLD ||
		    !is_multicast(rec->group))
			continue;
		rec->type = p[0];
		rec->num_sources = read_be16(p + 2);
		rec->sources = p + HDR_LEN;
		return 1;
	}
	return 0;
}
