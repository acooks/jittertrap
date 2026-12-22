#define _GNU_SOURCE
#include <pcap.h>
#include <stddef.h>
#include <time.h>
#include <net/ethernet.h>
#include <arpa/inet.h>
#include <netinet/ip.h>
#include <netinet/ip_icmp.h>
#include <netinet/icmp6.h>
#include <pcap/sll.h>

#include "flow.h"
#include "decode.h"

/* Internal versions that track packet start for L4 offset calculation */
static int decode_ip4_internal(const uint8_t *packet,
                               const uint8_t *end_of_packet,
                               const uint8_t *packet_start,
                               struct flow_pkt *pkt, char *errstr);
static int decode_ip6_internal(const uint8_t *packet,
                               const uint8_t *end_of_packet,
                               const uint8_t *packet_start,
                               struct flow_pkt *pkt, char *errstr);

/* 802.1ad (QinQ) service tag, as 802.1Q's ETHERTYPE_VLAN */
#ifndef ETHERTYPE_QINQ
#define ETHERTYPE_QINQ 0x88a8
#endif

/* Network byte order, at any alignment */
static uint16_t read_be16(const uint8_t *p)
{
	return (uint16_t)(p[0] << 8 | p[1]);
}

/*
 * The transport header at next, of protocol proto, which must fit before
 * end_of_packet. Records where TCP and UDP headers start, from packet_start
 * (if given).
 */
static int decode_l4(uint8_t proto, const void *next,
                     const uint8_t *end_of_packet,
                     const uint8_t *packet_start, struct flow_pkt *pkt,
                     char *errstr)
{
	/* What each decoder reads: TCP's fixed header, 8 bytes of the rest */
	size_t need = proto == IPPROTO_TCP ? 20 : 8;
	int ret;

	if ((const uint8_t *)next + need > end_of_packet) {
		snprintf(errstr, DECODE_ERRBUF_SIZE,
		         "*** Truncated protocol [0x%02x] header", proto);
		return -1;
	}

	switch (proto) {
	case IPPROTO_TCP:
		ret = decode_tcp(next, pkt, errstr);
		break;
	case IPPROTO_UDP:
		ret = decode_udp(next, pkt, errstr);
		break;
	case IPPROTO_ICMP:
		return decode_icmp(next, pkt, errstr);
	case IPPROTO_IGMP:
		return decode_igmp(next, pkt, errstr);
	case IPPROTO_ICMPV6:
		return decode_icmp6(next, end_of_packet, pkt, errstr);
	case IPPROTO_ESP:
		return decode_esp(next, pkt, errstr);
	default:
		snprintf(errstr, DECODE_ERRBUF_SIZE,
		         "*** Protocol [0x%02x] unknown", proto);
		return -1;
	}
	/* TCP and UDP: where the header starts, for the per-packet code */
	if (ret == 0 && packet_start) {
		pkt->l4_offset =
		    (uint16_t)((const uint8_t *)next - packet_start);
		pkt->has_l4_offset = 1;
	}
	return ret;
}

int decode_ethernet(const struct pcap_pkthdr *h, const uint8_t *wirebits,
                    struct flow_pkt *pkt, char *errstr)
{
	const uint8_t *end_of_packet = wirebits + h->caplen;
	const uint8_t *packet_start = wirebits;
	int ret;

	pkt->timestamp.tv_sec = h->ts.tv_sec;
	pkt->timestamp.tv_usec = h->ts.tv_usec;
	pkt->flow_rec.bytes = h->len;
	pkt->flow_rec.packets = 1;
	pkt->has_l4_offset = 0;  /* Default: no L4 offset */

	if (h->caplen < HDR_LEN_ETHER) {
		snprintf(errstr, DECODE_ERRBUF_SIZE, "*** Truncated Ethernet frame");
		return -1;
	}

	/* The EtherType, after any number of VLAN tags (802.1Q, 802.1ad),
	 * each 4 bytes before it */
	size_t type_at = offsetof(struct hdr_ethernet, type);
	uint16_t type = read_be16(wirebits + type_at);

	while (type == ETHERTYPE_VLAN || type == ETHERTYPE_QINQ) {
		type_at += HDR_LEN_ETHER_VLAN - HDR_LEN_ETHER;
		if (type_at + 2 > h->caplen) {
			snprintf(errstr, DECODE_ERRBUF_SIZE,
			         "*** Truncated VLAN tag");
			return -1;
		}
		type = read_be16(wirebits + type_at);
	}
	const uint8_t *payload = wirebits + type_at + 2;

	switch (type) {
	case ETHERTYPE_IP:
		ret = decode_ip4_internal(payload, end_of_packet, packet_start,
		                          pkt, errstr);
		break;
	case ETHERTYPE_IPV6:
		ret = decode_ip6_internal(payload, end_of_packet, packet_start,
		                          pkt, errstr);
		break;
	case ETHERTYPE_ARP:
		snprintf(errstr, DECODE_ERRBUF_SIZE, "%s", "ARP ignored");
		ret = -1;
		break;
	case ETHERTYPE_LLDP:
		snprintf(errstr, DECODE_ERRBUF_SIZE, "%s", "LLDP ignored");
		ret = -1;
		break;
	default:
		/* we don't know how to decode other types right now. */
		snprintf(errstr, DECODE_ERRBUF_SIZE,
		         "EtherType [0x%04x] ignored", type);
		ret = -1;
		break;
	}
	return ret;
}

int decode_linux_sll(const struct pcap_pkthdr *h, const uint8_t *wirebits,
                     struct flow_pkt *pkt, char *errstr)
{
	const struct sll_header *sll;
	const uint8_t *end_of_packet = wirebits + h->caplen;
	const uint8_t *packet_start = wirebits;
	int ret;

	pkt->timestamp.tv_sec = h->ts.tv_sec;
	pkt->timestamp.tv_usec = h->ts.tv_usec;
	pkt->flow_rec.bytes = h->len;
	pkt->flow_rec.packets = 1;
	pkt->has_l4_offset = 0;  /* Default: no L4 offset */

	if (h->caplen < SLL_HDR_LEN) {
		snprintf(errstr, DECODE_ERRBUF_SIZE, "*** Truncated SLL header");
		return -1;
	}
	sll = (struct sll_header *)wirebits;
	switch (ntohs(sll->sll_protocol)) {
	case ETHERTYPE_IP:
		ret = decode_ip4_internal(wirebits + SLL_HDR_LEN, end_of_packet,
		                          packet_start, pkt, errstr);
		break;
	case ETHERTYPE_IPV6:
		ret = decode_ip6_internal(wirebits + SLL_HDR_LEN, end_of_packet,
		                          packet_start, pkt, errstr);
		break;
	default:
		snprintf(errstr, DECODE_ERRBUF_SIZE,
		         "sll proto: %x. Linux 'cooked' decoding is TODO",
		         ntohs(sll->sll_protocol));
		ret = -1;
	}
	return ret;
}

/* Internal version with packet_start for L4 offset calculation */
static int decode_ip6_internal(const uint8_t *packet,
                               const uint8_t *end_of_packet,
                               const uint8_t *packet_start,
                               struct flow_pkt *pkt, char *errstr)
{
	const void *next = (uint8_t *)packet + sizeof(struct hdr_ipv6);
	const struct hdr_ipv6 *ip6_packet = (const struct hdr_ipv6 *)packet;
	uint8_t next_hdr, hdr_len;
	size_t total_ext_len;
	int is_ext_header = 1;

	if (packet + sizeof(struct hdr_ipv6) > end_of_packet) {
		snprintf(errstr, DECODE_ERRBUF_SIZE, "*** Truncated IPv6 header");
		return -1;
	}

	pkt->flow_rec.flow.ethertype = ETHERTYPE_IPV6;
	pkt->flow_rec.flow.src_ip6 = (ip6_packet->ip6_src);
	pkt->flow_rec.flow.dst_ip6 = (ip6_packet->ip6_dst);
	pkt->flow_rec.flow.tclass = (htonl(ip6_packet->vcf) & 0x0fc00000) >> 20;

	next_hdr = ip6_packet->next_hdr;
	while (is_ext_header) {

		/* Optional headers */
		switch (next_hdr) {
		case IPPROTO_HOPOPTS:
		case IPPROTO_ROUTING:
		case IPPROTO_FRAGMENT:
		case IPPROTO_DSTOPTS: /* IPv6 Destination Options */
			/* Its next header and length, then the rest */
			if ((const uint8_t *)next + 2 > end_of_packet) {
				snprintf(errstr, DECODE_ERRBUF_SIZE,
				         "*** Truncated IPv6 extension header");
				return -1;
			}
			hdr_len = *((const uint8_t *)next + 1);
			total_ext_len = (hdr_len + 1) * 8;

			if ((const uint8_t *)next + total_ext_len >
			    end_of_packet) {
				snprintf(
				    errstr, DECODE_ERRBUF_SIZE,
				    "*** Invalid IPv6 extension header length");
				return -1; // Packet is malformed
			}
			next_hdr = *((const uint8_t *)next);
			next = (const uint8_t *)next + total_ext_len;
			break;
		default:
			is_ext_header = 0;
			break;
		}
	}

	return decode_l4(next_hdr, next, end_of_packet, packet_start, pkt,
	                 errstr);
}

/* Public wrapper for backwards compatibility */
int decode_ip6(const uint8_t *packet, const uint8_t *end_of_packet,
               struct flow_pkt *pkt, char *errstr)
{
	return decode_ip6_internal(packet, end_of_packet, NULL, pkt, errstr);
}

/* Internal version with packet_start for L4 offset calculation */
static int decode_ip4_internal(const uint8_t *packet,
                               const uint8_t *end_of_packet,
                               const uint8_t *packet_start,
                               struct flow_pkt *pkt, char *errstr)
{
	const void *next;
	const struct hdr_ipv4 *ip4_packet = (const struct hdr_ipv4 *)packet;
	unsigned int size_ip;

	if (packet + 20 > end_of_packet) {
		snprintf(errstr, DECODE_ERRBUF_SIZE, "*** Truncated IPv4 header");
		return -1;
	}
	size_ip = IP_HL(ip4_packet) * 4;
	if (size_ip < 20 || packet + size_ip > end_of_packet) {
		snprintf(errstr, DECODE_ERRBUF_SIZE,
		         "*** Invalid IP header length: %u bytes", size_ip);
		return -1;
	}
	next = ((const uint8_t *)ip4_packet + size_ip);

	pkt->flow_rec.flow.ethertype = ETHERTYPE_IP;
	pkt->flow_rec.flow.src_ip = (ip4_packet->ip_src);
	pkt->flow_rec.flow.dst_ip = (ip4_packet->ip_dst);
	pkt->flow_rec.flow.tclass = IPTOS_DSCP(ip4_packet->ip_tos);

	/* By the IP header's length, as short frames are padded. Not fragments:
	 * they aren't whole messages. */
	size_t len_ip = ntohs(ip4_packet->ip_len);
	if (ip4_packet->ip_p == IPPROTO_IGMP && packet_start &&
	    len_ip > size_ip && len_ip <= (size_t)(end_of_packet - packet) &&
	    !(ntohs(ip4_packet->ip_off) & (IP_MF | IP_OFFMASK))) {
		pkt->igmp_offset =
		    (uint16_t)((const uint8_t *)next - packet_start);
		pkt->igmp_len = (uint16_t)(len_ip - size_ip);
	}

	return decode_l4(ip4_packet->ip_p, next, end_of_packet, packet_start,
	                 pkt, errstr);
}

/* Public wrapper for backwards compatibility */
int decode_ip4(const uint8_t *packet, const uint8_t *end_of_packet,
               struct flow_pkt *pkt, char *errstr)
{
	return decode_ip4_internal(packet, end_of_packet, NULL, pkt, errstr);
}

int decode_tcp(const struct hdr_tcp *packet, struct flow_pkt *pkt, char *errstr)
{
	unsigned int size_tcp = (TH_OFF(packet) * 4);

	if (size_tcp < 20) {
		snprintf(errstr, DECODE_ERRBUF_SIZE,
		         "*** Invalid TCP header length: %u bytes", size_tcp);
		return -1;
	}

	pkt->flow_rec.flow.proto = IPPROTO_TCP;
	pkt->flow_rec.flow.sport = ntohs(packet->sport);
	pkt->flow_rec.flow.dport = ntohs(packet->dport);
	return 0;
}

int decode_tcp_extended(const struct hdr_tcp *packet,
                        const uint8_t *end_of_packet,
                        struct flow_pkt_tcp *pkt,
                        char *errstr)
{
	unsigned int size_tcp;

	if ((const uint8_t *)packet + 20 > end_of_packet) {
		snprintf(errstr, DECODE_ERRBUF_SIZE, "*** Truncated TCP header");
		return -1;
	}
	size_tcp = TH_OFF(packet) * 4;
	if (size_tcp < 20) {
		snprintf(errstr, DECODE_ERRBUF_SIZE,
		         "*** Invalid TCP header length: %u bytes", size_tcp);
		return -1;
	}

	pkt->base.flow_rec.flow.proto = IPPROTO_TCP;
	pkt->base.flow_rec.flow.sport = ntohs(packet->sport);
	pkt->base.flow_rec.flow.dport = ntohs(packet->dport);

	/* Extract TCP-specific fields for RTT/window tracking */
	pkt->seq = ntohl(packet->seq);
	pkt->ack = ntohl(packet->ack);
	pkt->flags = packet->flags;
	pkt->window = ntohs(packet->win);

	/* Calculate payload length: end of packet - start of payload */
	const uint8_t *tcp_start = (const uint8_t *)packet;
	const uint8_t *payload_start = tcp_start + size_tcp;
	if (payload_start <= end_of_packet) {
		pkt->payload_len = end_of_packet - payload_start;
	} else {
		pkt->payload_len = 0;
	}

	return 0;
}

int decode_udp(const struct hdr_udp *packet, struct flow_pkt *pkt, char *errstr)
{
	(void)errstr;
	pkt->flow_rec.flow.proto = IPPROTO_UDP;
	pkt->flow_rec.flow.sport = ntohs(packet->sport);
	pkt->flow_rec.flow.dport = ntohs(packet->dport);
	return 0;
}

int decode_icmp(const struct hdr_icmp *packet, struct flow_pkt *pkt,
                char *errstr)
{
	(void)errstr;
	(void)packet;
	pkt->flow_rec.flow.proto = IPPROTO_ICMP;

	/* ICMP doesn't have ports, but we depend on that for the flow  */
	if (packet->type == ICMP_ECHO) {
		pkt->flow_rec.flow.dport = (ICMP_ECHO << 8) | packet->code;
		pkt->flow_rec.flow.sport = ntohl(packet->hdr_data) >> 16;
	} else if (packet->type == ICMP_ECHOREPLY) {
		pkt->flow_rec.flow.sport = (ICMP_ECHO << 8) | packet->code;
		pkt->flow_rec.flow.dport = ntohl(packet->hdr_data) >> 16;
	} else {
		pkt->flow_rec.flow.sport = packet->type;
		pkt->flow_rec.flow.dport = packet->hdr_data;
	}
	return 0;
}

int decode_igmp(const struct hdr_icmp *packet, struct flow_pkt *pkt,
                char *errstr)
{
	(void)errstr;
	(void)packet;
	pkt->flow_rec.flow.proto = IPPROTO_IGMP;
	/* IGMP doesn't have ports, but we depend on that for the flow */
	pkt->flow_rec.flow.sport = 0;
	pkt->flow_rec.flow.dport = 0;
	return 0;
}

int decode_icmp6(const struct hdr_icmp *packet, const uint8_t *end_of_packet,
                 struct flow_pkt *pkt, char *errstr)
{
	(void)end_of_packet;
	(void)errstr;

	pkt->flow_rec.flow.proto = IPPROTO_ICMPV6;

	/* Create unique flows for Echo Request (128) and Echo Reply (129) */
	if (packet->type == ICMP6_ECHO_REQUEST) {
		/* Use the ICMP identifier to create a unique flow "port" */
		pkt->flow_rec.flow.dport =
		    (ICMP6_ECHO_REQUEST << 8) | packet->code;
		pkt->flow_rec.flow.sport =
		    ntohl(packet->hdr_data) >> 16;
	} else if (packet->type == ICMP6_ECHO_REPLY) {
		pkt->flow_rec.flow.sport =
		    (ICMP6_ECHO_REPLY << 8) | packet->code;
		pkt->flow_rec.flow.dport =
		    ntohl(packet->hdr_data) >> 16;
	} else {
		/* Aggregate all other ICMPv6 types */
		pkt->flow_rec.flow.sport = packet->type;
		pkt->flow_rec.flow.dport = 0;
	}
	return 0;
}

int decode_esp(const struct hdr_esp *packet, struct flow_pkt *pkt, char *errstr)
{
	(void)errstr;
	(void)packet;
	pkt->flow_rec.flow.proto = IPPROTO_ESP;
	pkt->flow_rec.flow.sport = 0;
	pkt->flow_rec.flow.dport = 0;
	return 0;
}
