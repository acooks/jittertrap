/*
 * IGMP messages, read as toptalk does. An input is one message; its checksum
 * is corrected first, or hardly any input would get past it.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "igmp.h"

static volatile uint32_t sink;

static void read_sources(const uint8_t *sources, unsigned int n)
{
	for (unsigned int i = 0; i < n; i++)
		sink += igmp_source(sources, i).s_addr;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	struct igmp_msg msg;
	struct igmp_record rec;
	uint32_t sum = 0;
	/* A copy of its own, so that ASan sees reads past its end */
	uint8_t *copy = malloc(size ? size : 1);

	if (!copy)
		abort();
	memcpy(copy, data, size);
	if (size >= 4) {
		copy[2] = copy[3] = 0;
		for (size_t i = 0; i < size; i++) {
			sum += i % 2 ? copy[i] : copy[i] << 8;
			sum = (sum & 0xFFFF) + (sum >> 16);
		}
		copy[2] = ~sum >> 8 & 0xFF;
		copy[3] = ~sum & 0xFF;
	}

	if (igmp_parse(copy, size, &msg) == 0) {
		if (msg.version < 1 || msg.version > 3)
			abort();
		read_sources(msg.sources, msg.num_sources);
		while (igmp_next_record(&msg, &rec))
			read_sources(rec.sources, rec.num_sources);
	}
	free(copy);
	return 0;
}
