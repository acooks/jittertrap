#define _GNU_SOURCE
#include <time.h>
#include <arpa/inet.h>
#include <sys/time.h>
#include <sys/mman.h>
#include <net/ethernet.h>
#include <arpa/inet.h>
#include <sched.h>
#include <string.h>
#include <stdint.h>
#include <pcap.h>
#include <pcap/sll.h>
#include <pthread.h>
#include <poll.h>
#include <errno.h>
#include <unistd.h>

#include "utlist.h"

/*
 * CRC32C Hardware-Accelerated Hash Function
 * ==========================================
 * Uses SSE4.2 CRC32C instructions when available for ~20-30 cycle hash
 * vs ~50 cycles for Jenkins hash.
 *
 * CRC32C is particularly good for network data - designed for error detection
 * in ethernet/SCTP and has excellent distribution properties.
 *
 * x86-64 only guarantees SSE2, so the build does not assume SSE4.2: only this
 * function is compiled for it, and the CPU is checked when the hash is used.
 * Other CPUs, and other architectures, use uthash's Jenkins hash. A process
 * always uses the same hash, so the choice is consistent within a table.
 *
 * Must be defined BEFORE including uthash.h to override the default hash.
 */
#if defined(__x86_64__)
#include <nmmintrin.h>

/*
 * CRC32C hash for flow keys using SSE4.2 intrinsics.
 * Processes 8 bytes at a time for maximum throughput.
 */
__attribute__((target("sse4.2")))
static uint32_t flow_hash_crc32c(const void *key, size_t len)
{
	const uint8_t *data = (const uint8_t *)key;
	uint64_t h = 0;  /* CRC32C initial value */

	/* Process 8 bytes at a time */
	while (len >= 8) {
		h = _mm_crc32_u64(h, *(const uint64_t *)data);
		data += 8;
		len -= 8;
	}

	/* Process remaining 4 bytes */
	if (len >= 4) {
		h = _mm_crc32_u32((uint32_t)h, *(const uint32_t *)data);
		data += 4;
		len -= 4;
	}

	/* Process remaining bytes */
	while (len > 0) {
		h = _mm_crc32_u8((uint32_t)h, *data);
		data++;
		len--;
	}

	return (uint32_t)h;
}

/* Override uthash's default hash function */
#define HASH_FUNCTION(keyptr, keylen, hashv)                                  \
	do {                                                                  \
		if (__builtin_cpu_supports("sse4.2"))                         \
			(hashv) = flow_hash_crc32c((keyptr), (keylen));       \
		else                                                          \
			HASH_JEN((keyptr), (keylen), (hashv));                \
	} while (0)

#endif /* __x86_64__ */

#include "uthash.h"

#include "flow.h"
#include "decode.h"
#include "timeywimey.h"
#include "tcp_rtt.h"
#include "tcp_window.h"
#include "video_detect.h"
#include "video_metrics.h"
#include "rtsp_tap.h"

#include "intervals.h"

/*
 * TIME DOMAIN ARCHITECTURE
 * ========================
 * Two distinct time domains are used in this module:
 *
 * 1. PACKET TIME (struct timeval from pcap_pkthdr->ts)
 *    - Unix epoch time (seconds since 1970)
 *    - Used for: sliding window expiration, flow activity tracking
 *    - All expire_old_*() functions use this domain
 *    - Stored in: pkt_ring[].timestamp, last_pkt_time, tcp/window/video last_activity
 *
 * 2. MONOTONIC TIME (struct timespec from CLOCK_MONOTONIC)
 *    - Uptime since boot (immune to NTP adjustments)
 *    - Used for: 1ms tick scheduling, interval table rotation
 *    - Stored in: interval_start[], interval_end[]
 *
 * CRITICAL: Do not mix these domains in comparisons. The expire_old_packets()
 * function must receive PACKET TIME, while expire_old_interval_tables() uses
 * MONOTONIC TIME (which is self-consistent within the interval table domain).
 */

/* Global RTSP tap state - shared across all packet processing */
static struct rtsp_tap_state g_rtsp_tap;

/* Optional packet capture callback - set by server if needed */
static void (*pcap_store_callback)(const struct pcap_pkthdr *, const uint8_t *) = NULL;
static void (*pcap_iface_callback)(int dlt) = NULL;

void tt_set_pcap_callback(void (*store_cb)(const struct pcap_pkthdr *, const uint8_t *),
                          void (*iface_cb)(int dlt))
{
	pcap_store_callback = store_cb;
	pcap_iface_callback = iface_cb;
}

#define PCAP_BUF_STORE(hdr, data) do { \
	if (pcap_store_callback) pcap_store_callback(hdr, data); \
} while(0)

/* Optional RTP forward callback for VLC passthrough */
static tt_rtp_forward_cb rtp_forward_callback = NULL;

void tt_set_rtp_forward_callback(tt_rtp_forward_cb cb)
{
	rtp_forward_callback = cb;
}

/* IPG tracking state - stored per flow in the hash table */
struct ipg_state {
	struct timeval last_pkt_time;  /* Timestamp of last packet */
	uint32_t ipg_hist[IPG_HIST_BUCKETS];
	uint32_t ipg_samples;
	int64_t ipg_sum_us;            /* Sum of all IPG values for mean calc */
	uint8_t initialized;           /* 1 if we've seen at least one packet */
};

/*
 * Per-interval delta tracking for deferred interval table updates.
 * Instead of doing INTERVAL_COUNT hash lookups per packet, we accumulate
 * deltas in the ref table entry and commit to interval tables at boundaries.
 */
struct interval_delta {
	int64_t bytes;                 /* Bytes accumulated since last commit */
	int64_t packets;               /* Packets accumulated since last commit */
	/* Window stats accumulated since last commit */
	uint64_t window_sum;           /* Sum of window values */
	uint32_t window_samples;       /* Number of window samples */
	uint32_t window_min;           /* Min window value (init to UINT32_MAX) */
	uint32_t window_max;           /* Max window value */
	uint64_t events;               /* TCP events (ORed) accumulated this interval */
};

struct flow_hash {
	struct flow_record f;
	struct ipg_state ipg;          /* IPG tracking state */
	uint32_t pkt_count_this_second;  /* Packets in the current PPS window */
	uint8_t pps_window_seen;         /* A PPS window boundary has passed */
	/*
	 * Per-interval deltas for deferred commit.
	 * This trades memory (sizeof(interval_delta) * INTERVAL_COUNT per flow)
	 * for CPU cycles (eliminates INTERVAL_COUNT hash lookups per packet).
	 */
	struct interval_delta interval_delta[INTERVAL_COUNT];
	union {
		UT_hash_handle r_hh;  /* sliding window reference table */
		UT_hash_handle ts_hh; /* time series tables */
	};
	/* Pool management: index of this entry in the pool, or UINT32_MAX if malloc'd */
	uint32_t pool_idx;
};

/*
 * Flow Pool Allocator
 * ===================
 * Pre-allocated pool of flow_hash entries to eliminate malloc() stalls
 * on the packet processing hot path. Uses a simple free list for O(1)
 * allocation and deallocation.
 *
 * When the pool is exhausted, falls back to malloc() to avoid packet drops.
 * Pool size is configurable at compile time via FLOW_POOL_SIZE.
 *
 * Memory usage: FLOW_POOL_SIZE * sizeof(flow_hash) + free list array
 * Default 64K entries * ~1KB = ~64MB (adjust based on expected flow count)
 */
#ifndef FLOW_POOL_SIZE
#define FLOW_POOL_SIZE (1 << 16)  /* 65536 entries - adjust as needed */
#endif

/* Marker for entries allocated via malloc (not from pool) */
#define FLOW_POOL_IDX_MALLOC UINT32_MAX

struct flow_pool {
	struct flow_hash *entries;     /* Pool memory - dynamically allocated */
	uint32_t *free_list;           /* Stack of free indices */
	uint32_t free_head;            /* Top of free list stack (next to alloc) */
	uint32_t size;                 /* Total pool size */
	uint32_t malloc_count;         /* Count of malloc fallbacks (for stats) */
};

static struct flow_pool ref_flow_pool = {
	.entries = NULL,
	.free_list = NULL,
	.free_head = 0,
	.size = 0,
	.malloc_count = 0
};

/* Separate pool for interval table entries (different lifetime) */
static struct flow_pool interval_flow_pool = {
	.entries = NULL,
	.free_list = NULL,
	.free_head = 0,
	.size = 0,
	.malloc_count = 0
};

/*
 * Initialize a flow pool with the given size.
 * Returns 0 on success, -1 on failure.
 */
static int flow_pool_init(struct flow_pool *pool, uint32_t size)
{
	pool->entries = calloc(size, sizeof(struct flow_hash));
	if (!pool->entries)
		return -1;

	pool->free_list = malloc(size * sizeof(uint32_t));
	if (!pool->free_list) {
		free(pool->entries);
		pool->entries = NULL;
		return -1;
	}

	/* Initialize free list as a stack: [0, 1, 2, ..., size-1] */
	for (uint32_t i = 0; i < size; i++) {
		pool->free_list[i] = i;
		pool->entries[i].pool_idx = i;
	}

	pool->free_head = size;  /* Stack grows downward */
	pool->size = size;
	pool->malloc_count = 0;

	return 0;
}

/*
 * Free a flow pool's memory.
 */
static void flow_pool_cleanup(struct flow_pool *pool)
{
	free(pool->entries);
	free(pool->free_list);
	pool->entries = NULL;
	pool->free_list = NULL;
	pool->free_head = 0;
	pool->size = 0;
}

/*
 * Allocate a flow_hash from the pool.
 * Returns pointer to zeroed entry, or NULL on failure.
 * Falls back to malloc() if pool is exhausted.
 */
static struct flow_hash *flow_pool_alloc(struct flow_pool *pool)
{
	if (pool->free_head > 0) {
		/* Pop from free list stack */
		uint32_t idx = pool->free_list[--pool->free_head];
		struct flow_hash *entry = &pool->entries[idx];
		memset(entry, 0, sizeof(*entry));
		entry->pool_idx = idx;
		return entry;
	}

	/* Pool exhausted - fall back to malloc */
	pool->malloc_count++;
	struct flow_hash *entry = calloc(1, sizeof(struct flow_hash));
	if (entry)
		entry->pool_idx = FLOW_POOL_IDX_MALLOC;
	return entry;
}

/*
 * Free a flow_hash back to the pool.
 * Handles both pool entries and malloc'd entries.
 */
static void flow_pool_free(struct flow_pool *pool, struct flow_hash *entry)
{
	if (!entry)
		return;

	if (entry->pool_idx == FLOW_POOL_IDX_MALLOC) {
		/* Was allocated via malloc, not from pool */
		free(entry);
		return;
	}

	/* Return to pool's free list */
	pool->free_list[pool->free_head++] = entry->pool_idx;
}

struct flow_pkt_list {
	struct flow_pkt pkt;
	struct flow_pkt_list *next, *prev;
};

/*
 * Ring buffer for packet list - eliminates per-packet malloc/free.
 *
 * Size is configurable at runtime via tt_set_ring_size().
 * Must be a power of 2 for efficient modulo via bitmask.
 * Default 262144 entries supports ~87K pps with 3-second window.
 *
 * For high-rate capture (10M pps with 3s window), use 32M entries (~2GB).
 * Allocations >= 2MB use hugepages when available for TLB efficiency.
 */
struct ring_buffer {
	struct pkt_ring_entry *entries;  /* Dynamically allocated */
	size_t size;                     /* Must be power of 2 */
	size_t mask;                     /* size - 1, for fast modulo */
	uint32_t head;                   /* Next write position */
	uint32_t tail;                   /* Oldest valid entry */
	int using_hugepages;             /* 1 if allocated with mmap/hugepages */
};

static struct ring_buffer pkt_ring = {
	.entries = NULL,
	.size = 0,
	.mask = 0,
	.head = 0,
	.tail = 0,
	.using_hugepages = 0
};

static struct timeval last_pkt_time = { 0 };  /* Most recent packet timestamp */

/* Helper macros for ring buffer access */
#define PKT_RING_ENTRY(idx) (pkt_ring.entries[(idx) & pkt_ring.mask])
#define PKT_RING_COUNT() ((pkt_ring.head - pkt_ring.tail) & UINT32_MAX)

/* Threshold for hugepage allocation (2MB) */
#define HUGEPAGE_THRESHOLD (2 * 1024 * 1024)

/*
 * Helper to check if a value is a power of 2.
 * Returns 1 if n is a power of 2, 0 otherwise.
 */
static inline int is_power_of_2(size_t n)
{
	return n > 0 && (n & (n - 1)) == 0;
}

/*
 * Round up to the next power of 2.
 * If n is already a power of 2, returns n.
 */
static inline size_t next_power_of_2(size_t n)
{
	if (n == 0) return 1;
	if (is_power_of_2(n)) return n;
	n--;
	n |= n >> 1;
	n |= n >> 2;
	n |= n >> 4;
	n |= n >> 8;
	n |= n >> 16;
#if SIZE_MAX > UINT32_MAX
	n |= n >> 32;
#endif
	return n + 1;
}

/*
 * Free the ring buffer memory.
 * Handles both hugepage (mmap) and regular (aligned_alloc) allocations.
 */
static void ring_buffer_free(void)
{
	if (pkt_ring.entries == NULL)
		return;

	size_t size_bytes = pkt_ring.size * sizeof(struct pkt_ring_entry);

	if (pkt_ring.using_hugepages) {
		munmap(pkt_ring.entries, size_bytes);
	} else {
		free(pkt_ring.entries);
	}

	pkt_ring.entries = NULL;
	pkt_ring.size = 0;
	pkt_ring.mask = 0;
	pkt_ring.head = 0;
	pkt_ring.tail = 0;
	pkt_ring.using_hugepages = 0;
}

/*
 * Allocate the ring buffer with the specified number of entries.
 * Uses hugepages for allocations >= 2MB when available.
 *
 * entries: Must be a power of 2, or will be rounded up to next power of 2.
 * Returns 0 on success, -1 on failure.
 */
static int ring_buffer_alloc(size_t entries)
{
	/* Free existing buffer if any */
	ring_buffer_free();

	/* Ensure power of 2 */
	size_t size = next_power_of_2(entries);
	size_t size_bytes = size * sizeof(struct pkt_ring_entry);

	struct pkt_ring_entry *ptr = NULL;
	int using_hugepages = 0;

	/* Try hugepages for large allocations */
	if (size_bytes >= HUGEPAGE_THRESHOLD) {
		ptr = mmap(NULL, size_bytes,
		           PROT_READ | PROT_WRITE,
		           MAP_PRIVATE | MAP_ANONYMOUS | MAP_HUGETLB,
		           -1, 0);
		if (ptr != MAP_FAILED) {
			using_hugepages = 1;
		} else {
			ptr = NULL;  /* Fall through to aligned_alloc */
		}
	}

	/* Fallback to aligned_alloc (cache-line aligned) */
	if (ptr == NULL) {
		ptr = aligned_alloc(64, size_bytes);
		if (ptr == NULL)
			return -1;
		/* Zero the buffer */
		memset(ptr, 0, size_bytes);
	}

	pkt_ring.entries = ptr;
	pkt_ring.size = size;
	pkt_ring.mask = size - 1;
	pkt_ring.head = 0;
	pkt_ring.tail = 0;
	pkt_ring.using_hugepages = using_hugepages;

	return 0;
}

/*
 * Set ring buffer size at runtime.
 * Must be called before tt_intervals_init() for the setting to take effect.
 * entries: Target size (will be rounded up to next power of 2).
 * Returns 0 on success, -1 on error.
 */
int tt_set_ring_size(size_t entries)
{
	if (entries == 0)
		return -1;

	return ring_buffer_alloc(entries);
}

/*
 * Get current ring buffer size (number of entries).
 * Returns 0 if ring buffer not yet allocated.
 */
size_t tt_get_ring_size(void)
{
	return pkt_ring.size;
}


typedef int (*pcap_decoder)(const struct pcap_pkthdr *h,
                            const uint8_t *wirebits,
                            struct flow_pkt *pkt,
                            char *errstr);

/* userdata for callback used in pcap_dispatch */
struct pcap_handler_user {
	pcap_decoder decoder; /* callback / function pointer */
	int datalink_type;    /* DLT_EN10MB or DLT_LINUX_SLL */
	struct {
		int err;
		char errstr[DECODE_ERRBUF_SIZE];
	} result;
};

struct pcap_info {
	pcap_t *handle;
	int selectable_fd;
	struct pcap_handler_user decoder_cbdata;
};

struct tt_thread_private {
	struct pcap_info pi;
};

/* long, continuous sliding window tracking top flows */
static struct flow_hash *flow_ref_table = NULL;

/* Legacy: packet list linked list head - no longer used with ring buffer */
/* static struct flow_pkt_list *pkt_list_ref_head = NULL; */

/* flows recorded as period-on-period intervals */
static struct flow_hash *incomplete_flow_tables[INTERVAL_COUNT] = { NULL };
static struct flow_hash *complete_flow_tables[INTERVAL_COUNT] = { NULL };

static struct timeval interval_end[INTERVAL_COUNT] = { 0 };
static struct timeval interval_start[INTERVAL_COUNT] = { 0 };

static struct timeval ref_window_size;

static struct {
	int64_t bytes;
	int64_t packets;
} totals;

/*
 * Free all entries in a flow hash table and reset the head pointer to NULL.
 * The table_head pointer is passed by reference (pointer-to-pointer) so we
 * can update the caller's head pointer directly, avoiding confusion about
 * which variable HASH_DELETE modifies.
 *
 * Uses the interval_flow_pool since interval tables use that pool.
 */
static void free_flow_table(struct flow_hash **table_head)
{
	struct flow_hash *iter, *tmp;

	HASH_ITER(ts_hh, *table_head, iter, tmp)
	{
		HASH_DELETE(ts_hh, *table_head, iter);
		flow_pool_free(&interval_flow_pool, iter);
	}
	/* table_head is already NULL after all deletions, but be explicit */
	*table_head = NULL;
}

/*
 * Rotate interval table: swap incomplete → complete (O(1) pointer swap).
 * This is called at each interval boundary to finalize the current interval's
 * data and prepare for the next interval.
 *
 * Previous approach: copy all entries (O(n) allocations)
 * Optimized approach: swap pointers (O(1))
 *
 * The only O(n) work is freeing the old complete table, which is unavoidable.
 */
static void clear_table(int table_idx)
{
	/* Step 1: Free the old complete table (data from 2 intervals ago) */
	free_flow_table(&complete_flow_tables[table_idx]);

	/* Step 2: Swap - incomplete becomes complete (O(1) pointer assignment) */
	complete_flow_tables[table_idx] = incomplete_flow_tables[table_idx];

	/* Step 3: Reset incomplete to empty table for next interval */
	incomplete_flow_tables[table_idx] = NULL;
}

/*
 * Packets-per-second samples are counted over their own one-second window.
 * The display intervals can't be used for this: the smallest one is only a
 * few milliseconds in jt-server, so its per-interval count is nowhere near a
 * per-second rate (a 30 pps stream measured as "1 pps").
 *
 * The count lives in the flow's reference-table entry, so it relies on the
 * reference window being at least this long (jt-server uses 1 s).
 */
static const struct timeval pps_window = { .tv_sec = 1, .tv_usec = 0 };
static struct timeval pps_window_end;

/* initialise interval start and end times */
static void init_intervals(struct timeval now)
{
	for (int i = 0; i < INTERVAL_COUNT; i++) {
		interval_start[i] = now;
		interval_end[i] = tv_add(interval_start[i], tt_intervals[i]);
	}
	pps_window_end = tv_add(now, pps_window);
}

/* Forward declaration for pps_to_bucket (defined later with other bucket functions) */
static inline int pps_to_bucket(uint32_t pps);

/* Compute window conditions at interval boundary (before table rotation).
 * This detects conditions like low window, zero-window, and starvation
 * based on accumulated window statistics during the interval.
 */
static void compute_window_conditions(int table_idx)
{
	struct flow_hash *iter, *tmp;

	HASH_ITER(ts_hh, incomplete_flow_tables[table_idx], iter, tmp) {
		struct flow_window_info *w = &iter->f.window;

		if (w->window_samples == 0)
			continue;

		uint32_t avg_window = w->window_sum / w->window_samples;
		w->window_conditions = 0;

		/* Zero window seen in this interval */
		if (w->window_min == 0) {
			w->window_conditions |= WINDOW_COND_ZERO_SEEN;
		}

		/* Threshold: low if below 25% of max seen, minimum 1 MSS */
		uint32_t threshold = w->window_max / 4;
		if (threshold < 1460)
			threshold = 1460;

		if (avg_window < threshold) {
			w->window_conditions |= WINDOW_COND_LOW;
			w->low_window_streak++;

			/* Hysteresis: starving after 3+ consecutive low intervals */
			if (w->low_window_streak >= 3) {
				w->window_conditions |= WINDOW_COND_STARVING;
			}
		} else {
			/* Recovered from low window */
			if (w->low_window_streak > 0) {
				w->window_conditions |= WINDOW_COND_RECOVERED;
			}
			w->low_window_streak = 0;
		}
	}
}

/* Forward declaration for commit_interval_deltas (defined later) */
static void commit_interval_deltas(int table_idx);

/* At each one-second boundary, add every flow's packet count for the
 * second just ended to its PPS histogram. */
static void sample_pps(struct timeval now)
{
	struct flow_hash *iter, *tmp;

	if (tv_cmp(now, pps_window_end) <= 0)
		return;

	HASH_ITER(r_hh, flow_ref_table, iter, tmp) {
		uint32_t pps = iter->pkt_count_this_second;
		/* A flow's first window started part-way through, so its
		 * count is not a full second's worth: don't sample it. */
		if (pps > 0 && iter->pps_window_seen) {
			int bucket = pps_to_bucket(pps);
			iter->f.pps.pps_hist[bucket]++;
			iter->f.pps.pps_samples++;
			iter->f.pps.pps_sum += pps;
			iter->f.pps.pps_sum_sq += (uint64_t)pps * pps;
		}
		iter->pkt_count_this_second = 0;
		iter->pps_window_seen = 1;
	}
	pps_window_end = tv_add(pps_window_end, pps_window);
}

static void expire_old_interval_tables(struct timeval now)
{
	sample_pps(now);

	for (int i = 0; i < INTERVAL_COUNT; i++) {
		struct timeval interval = tt_intervals[i];

		/* interval elapsed? */
		if (0 < tv_cmp(now, interval_end[i])) {

			/* Commit accumulated deltas from ref table to interval table.
			 * This is where the deferred work happens - once per interval
			 * boundary instead of once per packet. */
			commit_interval_deltas(i);

			/* Compute window conditions before rotating tables */
			compute_window_conditions(i);

			/* clear the hash table */
			clear_table(i);
			interval_start[i] = interval_end[i];
			interval_end[i] = tv_add(interval_end[i], interval);
		}
	}
}

/* Map IPG value in microseconds to histogram bucket (same scale as jitter) */
static inline int ipg_to_bucket(int64_t ipg_us)
{
	if (ipg_us < 10) return 0;
	if (ipg_us < 50) return 1;
	if (ipg_us < 100) return 2;
	if (ipg_us < 500) return 3;
	if (ipg_us < 1000) return 4;
	if (ipg_us < 2000) return 5;
	if (ipg_us < 5000) return 6;
	if (ipg_us < 10000) return 7;
	if (ipg_us < 20000) return 8;
	if (ipg_us < 50000) return 9;
	if (ipg_us < 100000) return 10;
	return 11;  /* >= 100ms */
}

/* Map packet size in bytes to histogram bucket (20 buckets)
 *
 * Designed to capture VoIP, MPEG-TS video, and tunnel MTU ceilings.
 * See struct flow_pkt_size_info in flow.h for bucket descriptions.
 */
static inline int pkt_size_to_bucket(uint32_t bytes)
{
	/* Small packets (VoIP focus) */
	if (bytes < 64) return 0;        /* <64B - undersized */
	if (bytes < 100) return 1;       /* 64-100B - minimum ACKs */
	if (bytes < 160) return 2;       /* 100-160B - G.729 VoIP */
	if (bytes < 220) return 3;       /* 160-220B - G.711 20ms */
	if (bytes < 300) return 4;       /* 220-300B - G.711 30ms */

	/* Medium packets (MPEG-TS focus) */
	if (bytes < 400) return 5;       /* 300-400B - MPEG-TS 2x */
	if (bytes < 576) return 6;       /* 400-576B - MPEG-TS 3x */
	if (bytes < 760) return 7;       /* 576-760B - MPEG-TS 4x */
	if (bytes < 950) return 8;       /* 760-950B - MPEG-TS 5x */
	if (bytes < 1140) return 9;      /* 950-1140B - MPEG-TS 6x */
	if (bytes < 1320) return 10;     /* 1140-1320B - MPEG-TS 7x */

	/* Near MTU (tunnel ceiling focus) */
	if (bytes < 1400) return 11;     /* 1320-1400B - pre-tunnel */
	if (bytes < 1430) return 12;     /* 1400-1430B - WireGuard */
	if (bytes < 1460) return 13;     /* 1430-1460B - VXLAN */
	if (bytes < 1480) return 14;     /* 1460-1480B - GRE */
	if (bytes < 1492) return 15;     /* 1480-1492B - MPLS */

	/* Full MTU */
	if (bytes < 1500) return 16;     /* 1492-1500B - near MTU */
	if (bytes < 1518) return 17;     /* 1500-1518B - standard */

	/* Oversized */
	if (bytes < 2000) return 18;     /* 1518-2000B - VLAN/small jumbo */
	return 19;                       /* >=2000B - jumbo frames */
}

/* Map PPS (packets per second) to histogram bucket (log scale) */
static inline int pps_to_bucket(uint32_t pps)
{
	if (pps < 10) return 0;
	if (pps < 50) return 1;
	if (pps < 100) return 2;
	if (pps < 500) return 3;
	if (pps < 1000) return 4;
	if (pps < 2000) return 5;
	if (pps < 5000) return 6;
	if (pps < 10000) return 7;
	if (pps < 20000) return 8;
	if (pps < 50000) return 9;
	if (pps < 100000) return 10;
	return 11;  /* >= 100K pps */
}

/* Update IPG tracking for a flow */
static void update_ipg(struct ipg_state *ipg, const struct timeval *pkt_time)
{
	if (!ipg->initialized) {
		ipg->last_pkt_time = *pkt_time;
		ipg->initialized = 1;
		return;
	}

	/* Calculate time delta from last packet */
	int64_t delta_us = (pkt_time->tv_sec - ipg->last_pkt_time.tv_sec) * 1000000LL +
	                   (pkt_time->tv_usec - ipg->last_pkt_time.tv_usec);

	/* Only track positive deltas (handle out-of-order timestamps) */
	if (delta_us > 0) {
		int bucket = ipg_to_bucket(delta_us);
		ipg->ipg_hist[bucket]++;
		ipg->ipg_samples++;
		ipg->ipg_sum_us += delta_us;
	}

	ipg->last_pkt_time = *pkt_time;
}

/*
 * Entry for top-N flow selection.
 * Stores a copy of the flow key and byte count so we can safely look up
 * the flow after expiration (which may free flow_hash entries).
 */
struct top_flow_entry {
	struct flow flow;	/* Copy of flow key for hash lookup */
	int64_t bytes;		/* Byte count at selection time (for sorting) */
};

/*
 * Compare two top_flow_entry structs for sorting.
 * Returns negative if a should come before b (higher priority),
 * positive if b should come before a, zero if equal.
 *
 * Sort order:
 * 1. Higher bytes first (descending)
 * 2. If bytes equal, use flow key as stable tie-breaker (memcmp)
 *
 * The tie-breaker ensures deterministic ordering when flows have
 * equal byte counts, preventing color/position jitter in the UI.
 */
static inline int top_flow_cmp(const struct top_flow_entry *a,
                               const struct top_flow_entry *b)
{
	if (a->bytes != b->bytes) {
		return (a->bytes > b->bytes) ? -1 : 1;  /* Descending by bytes */
	}
	/* Tie-breaker: compare flow keys for deterministic ordering */
	return memcmp(&a->flow, &b->flow, sizeof(struct flow));
}

/*
 * Top-N selection: Find the N flows with highest byte count.
 * O(n) complexity instead of O(n log n) for full sort.
 *
 * Copies flow keys (not pointers) so the result is safe to use after
 * expire_old_packets() which may free flow_hash entries.
 *
 * Uses a simple insertion-sort approach for the top[] array since N is small
 * (MAX_FLOW_COUNT is typically 5-20).
 *
 * Sorting is stable: flows with equal byte counts are ordered deterministically
 * by their flow key (memcmp), preventing UI jitter from non-deterministic
 * hash table iteration order.
 */
static void find_top_n_flows(struct top_flow_entry *top, int n, int *out_count)
{
	struct flow_hash *iter, *tmp;
	int count = 0;

	HASH_ITER(r_hh, flow_ref_table, iter, tmp) {
		struct top_flow_entry candidate = {
			.flow = iter->f.flow,
			.bytes = iter->f.bytes
		};

		if (count < n) {
			/* Fill the top array first */
			top[count] = candidate;
			count++;
			/* Keep sorted with insertion sort (stable tie-breaker) */
			for (int i = count - 1; i > 0; i--) {
				if (top_flow_cmp(&top[i], &top[i-1]) < 0) {
					struct top_flow_entry t = top[i];
					top[i] = top[i-1];
					top[i-1] = t;
				} else {
					break;  /* Already sorted */
				}
			}
		} else if (top_flow_cmp(&candidate, &top[n-1]) < 0) {
			/* This flow ranks higher than the smallest in top - replace it */
			top[n-1] = candidate;
			/* Re-sort to maintain order */
			for (int i = n - 1; i > 0; i--) {
				if (top_flow_cmp(&top[i], &top[i-1]) < 0) {
					struct top_flow_entry t = top[i];
					top[i] = top[i-1];
					top[i-1] = t;
				} else {
					break;  /* Already sorted */
				}
			}
		}
	}
	*out_count = count;
}

/* t1 is the packet timestamp; deadline is the end of the current tick */
static int has_aged(struct timeval t1, struct timeval deadline)
{
	struct timeval expiretime = tv_add(t1, ref_window_size);

	return (tv_cmp(expiretime, deadline) < 0);
}

/* Delete packet from reference table using compact ring entry.
 * Subtracts bytes and 1 packet from the flow's totals.
 */
static void delete_pkt_from_ref_table_compact(const struct flow *flow, int64_t bytes)
{
	struct flow_hash *fte;

	HASH_FIND(r_hh, flow_ref_table, flow, sizeof(struct flow), fte);
	assert(fte);

	fte->f.bytes -= bytes;
	fte->f.packets -= 1;  /* Ring entries always represent 1 packet */

	assert(fte->f.bytes >= 0);
	assert(fte->f.packets >= 0);

	if (0 == fte->f.bytes) {
		HASH_DELETE(r_hh, flow_ref_table, fte);
		flow_pool_free(&ref_flow_pool, fte);
	}
}

/* remove pkt from the sliding window packet list as well as reference table */
static void delete_pkt_ring(struct pkt_ring_entry *entry)
{
	delete_pkt_from_ref_table_compact(&entry->flow, entry->bytes);

	totals.bytes -= entry->bytes;
	totals.packets -= 1;  /* Ring entries always represent 1 packet */

	assert(totals.bytes >= 0);
	assert(totals.packets >= 0);

	/* Ring buffer: increment tail to mark entry as freed */
	pkt_ring.tail++;
}

/*
 * remove the expired packets from the flow reference table,
 * and update totals for the sliding window reference interval
 *
 * NB: this must be called in both the packet receive and stats calculation
 * paths, because the total bytes/packets depend on the pkt_list and we don't
 * want to walk the whole list and redo the sum on every tick.
 */
static void expire_old_packets(struct timeval deadline)
{
	/* Ring buffer expiration: iterate from tail while entries are expired.
	 * Prefetch next entry to improve cache performance when expiring
	 * multiple consecutive entries. */
	while (pkt_ring.tail != pkt_ring.head) {
		struct pkt_ring_entry *entry = &PKT_RING_ENTRY(pkt_ring.tail);

		/* Prefetch next entry while processing current */
		if (pkt_ring.tail + 1 != pkt_ring.head) {
			__builtin_prefetch(&PKT_RING_ENTRY(pkt_ring.tail + 1), 0, 1);
		}

		if (has_aged(entry->timestamp, deadline)) {
			delete_pkt_ring(entry);
		} else {
			break;  /* Rest are newer, stop */
		}
	}

	/* Also expire old RTT, window, and video tracking entries */
	tcp_rtt_expire_old(deadline, ref_window_size);
	tcp_window_expire_old(deadline, ref_window_size);
	video_metrics_expire_old(deadline, ref_window_size);
}


static void clear_ref_table(void)
{
	/* Ring buffer: delete all entries from tail to head */
	while (pkt_ring.tail != pkt_ring.head) {
		struct pkt_ring_entry *entry = &PKT_RING_ENTRY(pkt_ring.tail);
		delete_pkt_ring(entry);
	}

	assert(totals.packets == 0);
	assert(totals.bytes == 0);
}

/*
 * Clear all the flow tables (reference table and interval tables), to purge
 * stale flows when restarting the thread (eg. switching interfaces)
 */
void clear_all_tables(void)
{
	/* clear ref table */
	clear_ref_table();

	/* clear interval tables */
	for (int i = 0; i < INTERVAL_COUNT; i++)
		clear_table(i);
}

/*
 * add the packet to the flow reference table.
 *
 * The reference table stores all the flows observed in a sliding window that
 * is as long as the longest of the period-on-period-type intervals.
 */
static void add_flow_to_ref_table(struct flow_pkt *pkt)
{
	struct flow_hash *fte;

	/* Check if ring is full - must expire oldest entry before overwriting.
	 * This ensures every packet added is eventually subtracted exactly once. */
	if ((pkt_ring.head - pkt_ring.tail) >= pkt_ring.size) {
		delete_pkt_ring(&PKT_RING_ENTRY(pkt_ring.tail));
	}

	/* Store compact entry in ring buffer for sliding window byte counts.
	 * Only stores flow key, bytes, and timestamp - not the full flow_pkt. */
	PKT_RING_ENTRY(pkt_ring.head) = (struct pkt_ring_entry){
		.flow = pkt->flow_rec.flow,
		.bytes = pkt->flow_rec.bytes,
		.timestamp = pkt->timestamp
	};
	pkt_ring.head++;

	/* Update the flow accounting table */
	/* id already in the hash? */
	HASH_FIND(r_hh, flow_ref_table, &(pkt->flow_rec.flow),
	          sizeof(struct flow), fte);
	if (!fte) {
		fte = flow_pool_alloc(&ref_flow_pool);
		if (!fte)
			return;  /* Drop packet on allocation failure */
		/* flow_pool_alloc already zeros the struct */
		memcpy(&(fte->f), &(pkt->flow_rec), sizeof(struct flow_record));
		/* Initialize interval deltas - window_min to UINT32_MAX */
		for (int i = 0; i < INTERVAL_COUNT; i++) {
			fte->interval_delta[i].window_min = UINT32_MAX;
		}
		HASH_ADD(r_hh, flow_ref_table, f.flow, sizeof(struct flow),
		         fte);
	} else {
		fte->f.bytes += pkt->flow_rec.bytes;
		fte->f.packets += pkt->flow_rec.packets;
	}

	/* Accumulate interval deltas for deferred commit.
	 * This replaces INTERVAL_COUNT hash lookups with simple array updates. */
	for (int i = 0; i < INTERVAL_COUNT; i++) {
		fte->interval_delta[i].bytes += pkt->flow_rec.bytes;
		fte->interval_delta[i].packets += pkt->flow_rec.packets;
	}

	/* Accumulate window stats for each interval if TCP packet with window */
	if (pkt->has_tcp_window) {
		uint32_t w = pkt->tcp_scaled_window;
		for (int i = 0; i < INTERVAL_COUNT; i++) {
			fte->interval_delta[i].window_sum += w;
			fte->interval_delta[i].window_samples++;
			if (w < fte->interval_delta[i].window_min)
				fte->interval_delta[i].window_min = w;
			if (w > fte->interval_delta[i].window_max)
				fte->interval_delta[i].window_max = w;
		}
	}

	/* Update IPG tracking for this flow */
	update_ipg(&fte->ipg, &pkt->timestamp);

	/* Update packet size histogram for this flow */
	uint32_t frame_size = (uint32_t)pkt->flow_rec.bytes;
	int size_bucket = pkt_size_to_bucket(frame_size);
	fte->f.pkt_size.frame_hist[size_bucket]++;
	fte->f.pkt_size.frame_samples++;
	fte->f.pkt_size.frame_sum += frame_size;
	fte->f.pkt_size.frame_sum_sq += (uint64_t)frame_size * frame_size;
	if (fte->f.pkt_size.frame_min == 0 || frame_size < fte->f.pkt_size.frame_min)
		fte->f.pkt_size.frame_min = frame_size;
	if (frame_size > fte->f.pkt_size.frame_max)
		fte->f.pkt_size.frame_max = frame_size;

	/* Count packets for the per-second PPS sample */
	fte->pkt_count_this_second++;

	totals.bytes += pkt->flow_rec.bytes;
	assert(totals.bytes >= 0);
	totals.packets += pkt->flow_rec.packets;
	assert(totals.packets >= 0);
}

/*
 * Commit accumulated interval deltas from ref table to interval table.
 * Called at interval boundary before table rotation.
 *
 * This function iterates all flows in the ref table and commits their
 * accumulated deltas for the specified interval to the interval table.
 * After commit, the deltas are reset for the next interval.
 */
static void commit_interval_deltas(int table_idx)
{
	struct flow_hash *iter, *tmp;

	HASH_ITER(r_hh, flow_ref_table, iter, tmp) {
		/* Prefetch next hash table entry for smoother iteration */
		if (tmp) {
			__builtin_prefetch(&tmp->interval_delta[table_idx], 0, 1);
		}

		struct interval_delta *delta = &iter->interval_delta[table_idx];

		/* Skip flows with no activity in this interval */
		if (delta->bytes == 0 && delta->packets == 0)
			continue;

		/* Find or create entry in interval table */
		struct flow_hash *fte;
		HASH_FIND(ts_hh, incomplete_flow_tables[table_idx],
		          &iter->f.flow, sizeof(struct flow), fte);

		if (!fte) {
			/* Create new entry in interval table */
			fte = flow_pool_alloc(&interval_flow_pool);
			if (!fte) {
				/* Reset delta even on failure to avoid accumulation */
				goto reset_delta;
			}
			/* flow_pool_alloc already zeros the struct */
			/* Copy flow key and basic info from ref table */
			memcpy(&fte->f.flow, &iter->f.flow, sizeof(struct flow));
			fte->f.window.window_min = UINT32_MAX;
			HASH_ADD(ts_hh, incomplete_flow_tables[table_idx],
			         f.flow, sizeof(struct flow), fte);
		}

		/* Accumulate delta into interval table entry */
		fte->f.bytes += delta->bytes;
		fte->f.packets += delta->packets;

		/* Accumulate window stats */
		if (delta->window_samples > 0) {
			fte->f.window.window_sum += delta->window_sum;
			fte->f.window.window_samples += delta->window_samples;
			if (delta->window_min < fte->f.window.window_min)
				fte->f.window.window_min = delta->window_min;
			if (delta->window_max > fte->f.window.window_max)
				fte->f.window.window_max = delta->window_max;
		}

		/* Propagate TCP events */
		if (delta->events != 0) {
			fte->f.window.recent_events |= delta->events;
		}

reset_delta:
		/* Reset delta for next interval */
		delta->bytes = 0;
		delta->packets = 0;
		delta->window_sum = 0;
		delta->window_samples = 0;
		delta->window_min = UINT32_MAX;
		delta->window_max = 0;
		delta->events = 0;
	}
}

/* Propagate events to all interval deltas for this flow.
 * Events are accumulated in the ref table's interval_delta structures
 * and committed to interval tables at interval boundaries.
 *
 * This replaces INTERVAL_COUNT hash lookups with a single ref table lookup.
 */
static void propagate_events_to_intervals(const struct flow *flow, uint64_t events)
{
	if (events == 0)
		return;

	/* Look up the flow in the ref table (single hash lookup) */
	struct flow_hash *fte;
	HASH_FIND(r_hh, flow_ref_table, flow, sizeof(struct flow), fte);
	if (!fte)
		return;

	/* Accumulate events in all interval deltas */
	for (int i = 0; i < INTERVAL_COUNT; i++) {
		fte->interval_delta[i].events |= events;
	}
}

static inline unsigned int rate_calc(struct timeval interval, int bytes)
{
	double dt = interval.tv_sec + interval.tv_usec * 1E-6;
	return (unsigned int)((float)bytes / dt);
}

/*
 * Fill per-interval flow data for display.
 * Takes a flow key and looks up the flow in the reference table.
 * Returns 0 on success, -1 if flow not found.
 */
static int fill_short_int_flows(struct flow_record st_flows[INTERVAL_COUNT],
                                const struct flow *flow_key,
                                struct timeval deadline)
{
	struct flow_hash *ref_flow;
	struct flow_hash *fti; /* flow table iter (short-interval tables */
	struct flow_hash *te;  /* flow table entry */

	/* Look up the flow by key */
	HASH_FIND(r_hh, flow_ref_table, flow_key, sizeof(struct flow), ref_flow);
	if (!ref_flow) {
		return -1;  /* Flow not found */
	}

	/*
	 * PHASE 1: Populate per-interval data (bytes, packets, events) from interval tables.
	 * Each interval has its own complete_flow_tables[] entry containing data accumulated
	 * during that specific measurement period. Events (recent_events) are per-interval
	 * so that markers appear at their correct historical timestamps.
	 */
	for (int i = INTERVAL_COUNT - 1; i >= 0; i--) {
		fti = complete_flow_tables[i];
		memcpy(&st_flows[i], &(ref_flow->f),
		       sizeof(struct flow_record));

		if (!fti) {
			/* table doesn't have anything in it yet */
			st_flows[i].bytes = 0;
			st_flows[i].packets = 0;
			st_flows[i].window.recent_events = 0;
			continue;
		}

		/* try to find the reference flow in the short flow table */
		HASH_FIND(ts_hh, fti, &(ref_flow->f.flow),
		          sizeof(struct flow), te);

		st_flows[i].bytes = te ? te->f.bytes : 0;
		st_flows[i].packets = te ? te->f.packets : 0;
		/* Get events accumulated during this interval (like bytes/packets) */
		st_flows[i].window.recent_events = te ? te->f.window.recent_events : 0;

		/* Copy per-interval window stats if available */
		if (te && te->f.window.window_samples > 0) {
			/* Average window for this interval */
			st_flows[i].window.rwnd_bytes =
			    te->f.window.window_sum / te->f.window.window_samples;
			/* Copy raw stats for client use */
			st_flows[i].window.window_sum = te->f.window.window_sum;
			st_flows[i].window.window_samples = te->f.window.window_samples;
			st_flows[i].window.window_min = te->f.window.window_min;
			st_flows[i].window.window_max = te->f.window.window_max;
			/* Copy computed conditions */
			st_flows[i].window.window_conditions = te->f.window.window_conditions;
			st_flows[i].window.low_window_streak = te->f.window.low_window_streak;
		} else {
			/* No per-interval window data - will use fallback from tcp_window_get_info */
			st_flows[i].window.window_sum = 0;
			st_flows[i].window.window_samples = 0;
			st_flows[i].window.window_min = 0;
			st_flows[i].window.window_max = 0;
			st_flows[i].window.window_conditions = 0;
		}

		/* convert to bytes per second */
		st_flows[i].bytes =
		    rate_calc(tt_intervals[i], st_flows[i].bytes);
		/* convert to packets per second */
		st_flows[i].packets =
		    rate_calc(tt_intervals[i], st_flows[i].packets);
	}

	/*
	 * PHASE 2: Populate cached RTT and window info for this flow.
	 * This is done here (in the writer thread context) to avoid
	 * race conditions with the reader thread accessing the hash tables.
	 * We only need to do this once and copy to all intervals.
	 *
	 * IMPORTANT: st_flows[0] serves two roles:
	 * 1. "Live" snapshot: Gets current rwnd_bytes, window_scale, counts from tcp_window hash
	 * 2. Template: Other intervals copy these "live" values but keep their own recent_events
	 *
	 * The recent_events field must use per-interval data (from interval tables) for ALL
	 * intervals including [0], so markers appear at the correct historical timestamps.
	 */
	int64_t rtt_us;
	enum tcp_conn_state tcp_state;
	int saw_syn;
	struct tcp_window_info win_info;

	/* Save interval 0's per-interval events before we overwrite with
	 * tcp_window_get_info() data. We want per-interval events for consistency
	 * with other intervals, not cumulative events from the tcp_window hash.
	 */
	uint64_t interval0_events = st_flows[0].window.recent_events;

	/* Get RTT info */
	if (tcp_rtt_get_info(&ref_flow->f.flow, &rtt_us, &tcp_state, &saw_syn) == 0) {
		st_flows[0].rtt.rtt_us = rtt_us;
		st_flows[0].rtt.tcp_state = tcp_state;
		st_flows[0].rtt.saw_syn = saw_syn;
	} else {
		st_flows[0].rtt.rtt_us = -1;
		st_flows[0].rtt.tcp_state = -1;
		st_flows[0].rtt.saw_syn = 0;
	}

	/* Get window/congestion info - live snapshot values.
	 * NOTE: win_info.recent_events is CUMULATIVE (never cleared) from the tcp_window
	 * hash table. We DON'T use this for st_flows[].recent_events because markers
	 * need to appear at their historical timestamps. Per-interval events were
	 * already populated from interval tables above. We only use the counts/scale. */
	if (tcp_window_get_info(&ref_flow->f.flow, &win_info) == 0) {
		st_flows[0].window.rwnd_bytes = win_info.rwnd_bytes;
		st_flows[0].window.window_scale = win_info.window_scale;
		st_flows[0].window.zero_window_cnt = win_info.zero_window_count;
		st_flows[0].window.dup_ack_cnt = win_info.dup_ack_count;
		st_flows[0].window.retransmit_cnt = win_info.retransmit_count;
		st_flows[0].window.ece_cnt = win_info.ece_count;
		/* NOT copying: win_info.recent_events - see comment above */
	} else {
		st_flows[0].window.rwnd_bytes = -1;
		st_flows[0].window.window_scale = -1;
		st_flows[0].window.zero_window_cnt = 0;
		st_flows[0].window.dup_ack_cnt = 0;
		st_flows[0].window.retransmit_cnt = 0;
		st_flows[0].window.ece_cnt = 0;
	}

	/* Restore interval 0's per-interval events */
	st_flows[0].window.recent_events = interval0_events;

	/* Get TCP health info (RTT histogram and health status) */
	struct tcp_health_result health_result;
	if (tcp_rtt_get_health(&ref_flow->f.flow,
	                       st_flows[0].window.retransmit_cnt,
	                       ref_flow->f.packets,
	                       st_flows[0].window.zero_window_cnt,
	                       &health_result) == 0) {
		memcpy(st_flows[0].health.rtt_hist, health_result.rtt_hist,
		       sizeof(st_flows[0].health.rtt_hist));
		st_flows[0].health.rtt_samples = health_result.rtt_samples;
		st_flows[0].health.health_status = health_result.health_status;
		st_flows[0].health.health_flags = health_result.health_flags;
	} else {
		memset(&st_flows[0].health, 0, sizeof(st_flows[0].health));
	}

	/* Get video stream metrics (for UDP flows) */
	struct flow_video_info video_info;
	if (video_metrics_get(&ref_flow->f.flow, &video_info) == 0) {
		st_flows[0].video = video_info;
	} else {
		memset(&st_flows[0].video, 0, sizeof(st_flows[0].video));
	}

	/* Copy IPG histogram from flow tracking state */
	memcpy(st_flows[0].ipg.ipg_hist, ref_flow->ipg.ipg_hist,
	       sizeof(st_flows[0].ipg.ipg_hist));
	st_flows[0].ipg.ipg_samples = ref_flow->ipg.ipg_samples;
	st_flows[0].ipg.ipg_mean_us = ref_flow->ipg.ipg_samples > 0 ?
	                              ref_flow->ipg.ipg_sum_us / ref_flow->ipg.ipg_samples : 0;

	/*
	 * PHASE 3: Copy live snapshot to all intervals, preserving per-interval events.
	 * The live values (RTT, window size, counts, health, etc.) from PHASE 2 apply
	 * to all intervals. However, recent_events must remain per-interval so that
	 * markers appear at their correct historical timestamps.
	 *
	 * Note: Loop starts at i=1 because st_flows[0] already has live values and
	 * its recent_events was already restored after PHASE 2.
	 */
	for (int i = 1; i < INTERVAL_COUNT; i++) {
		/* Save interval-specific events (already read from interval table in PHASE 1) */
		uint64_t interval_events = st_flows[i].window.recent_events;
		st_flows[i].rtt = st_flows[0].rtt;
		st_flows[i].window = st_flows[0].window;
		st_flows[i].health = st_flows[0].health;
		st_flows[i].ipg = st_flows[0].ipg;
		st_flows[i].video = st_flows[0].video;
		/* Restore interval-specific events */
		st_flows[i].window.recent_events = interval_events;
	}

	return 0;
}

static void update_stats_tables(struct flow_pkt *pkt)
{
	/*
	 * expire the old packets in the receive path
	 * NB: must be called in stats path as well.
	 */
	expire_old_packets(pkt->timestamp);

	/* Prefetch the flow key area for hash lookup.
	 * The hash function will access pkt->flow_rec.flow,
	 * so prefetch it into L1 cache before the lookup. */
	__builtin_prefetch(&pkt->flow_rec.flow, 0, 3);

	/* Add to ref table and accumulate interval deltas.
	 * The interval deltas are committed at interval boundaries
	 * (in expire_old_interval_tables -> commit_interval_deltas),
	 * eliminating INTERVAL_COUNT hash lookups per packet. */
	add_flow_to_ref_table(pkt);

	/* Track latest packet time for stats path expiration */
	last_pkt_time = pkt->timestamp;
}

/*
 * Benchmark hooks: expose internals for performance testing.
 */

/* Initialize just the data structures needed for benchmarking (no pcap) */
int tt_bench_init(void)
{
	ref_window_size = (struct timeval){.tv_sec = 3, .tv_usec = 0 };
	flow_ref_table = NULL;

	/* Allocate ring buffer */
	if (pkt_ring.entries == NULL) {
		if (ring_buffer_alloc(TT_DEFAULT_RING_SIZE) != 0) {
			return 1;
		}
	} else {
		pkt_ring.head = 0;
		pkt_ring.tail = 0;
	}
	last_pkt_time = (struct timeval){ 0 };

	/* Initialize flow pools */
	if (ref_flow_pool.entries == NULL) {
		if (flow_pool_init(&ref_flow_pool, FLOW_POOL_SIZE) != 0) {
			ring_buffer_free();
			return 1;
		}
	}
	if (interval_flow_pool.entries == NULL) {
		if (flow_pool_init(&interval_flow_pool, FLOW_POOL_SIZE * 2) != 0) {
			flow_pool_cleanup(&ref_flow_pool);
			ring_buffer_free();
			return 1;
		}
	}

	totals.bytes = 0;
	totals.packets = 0;

	return 0;
}

/* Cleanup benchmark resources */
void tt_bench_cleanup(void)
{
	/* Clear flow tables */
	struct flow_hash *iter, *tmp;
	HASH_ITER(r_hh, flow_ref_table, iter, tmp) {
		HASH_DELETE(r_hh, flow_ref_table, iter);
		flow_pool_free(&ref_flow_pool, iter);
	}
	flow_ref_table = NULL;

	for (int i = 0; i < INTERVAL_COUNT; i++) {
		free_flow_table(&incomplete_flow_tables[i]);
		free_flow_table(&complete_flow_tables[i]);
	}

	ring_buffer_free();
	flow_pool_cleanup(&ref_flow_pool);
	flow_pool_cleanup(&interval_flow_pool);
}

/* Process a packet through the stats update path */
void tt_bench_update_stats(struct flow_pkt *pkt)
{
	update_stats_tables(pkt);
}

void tt_bench_start_intervals(struct timeval now)
{
	init_intervals(now);
}

void tt_bench_expire_intervals(struct timeval now)
{
	expire_old_interval_tables(now);
}

int tt_bench_get_pps(const struct flow *key, struct flow_pps_info *out)
{
	struct flow_hash *fte;

	HASH_FIND(r_hh, flow_ref_table, key, sizeof(struct flow), fte);
	if (!fte)
		return -1;
	*out = fte->f.pps;
	return 0;
}

#define DEBUG 1
#if DEBUG
static void dbg_per_second(struct tt_top_flows *t5)
{
	double dt = ref_window_size.tv_sec + ref_window_size.tv_usec * 1E-6;

	printf("\rref window: %f, flows:  %ld total bytes:   %ld, Bps: %lu total packets: %ld, pps: %lu\n",
	dt, t5->flow_count, totals.bytes, t5->total_bytes, totals.packets, t5->total_packets);
}
#endif

static void tt_get_top5(struct tt_top_flows *t5, struct timeval deadline)
{
	struct top_flow_entry top_flows[MAX_FLOW_COUNT];
	int top_count = 0;

	/*
	 * Use top-N selection instead of full sort.
	 * O(n) vs O(n log n) - benchmark showed 86% fewer cycles.
	 */
	find_top_n_flows(top_flows, MAX_FLOW_COUNT, &top_count);

	/*
	 * Expire old packets using PACKET TIME domain (not monotonic deadline).
	 * This ensures correct comparison against packet timestamps in the ring buffer.
	 * Only expire if we've seen at least one packet.
	 */
	if (last_pkt_time.tv_sec != 0 || last_pkt_time.tv_usec != 0) {
		expire_old_packets(last_pkt_time);
	}

	/* Check if the interval is complete and then rotate tables.
	 * Interval tables use MONOTONIC TIME domain (self-consistent). */
	expire_old_interval_tables(deadline);

	/* For each of the top N flows in the reference table,
	 * fill the counts from the short-interval flow tables.
	 * Note: fill_short_int_flows returns -1 if flow was expired, skip those. */
	for (int i = 0; i < top_count; i++) {
		if (fill_short_int_flows(t5->flow[i], &top_flows[i].flow, deadline) < 0) {
			/* Flow was expired between selection and fill - skip */
			continue;
		}
	}

	t5->flow_count = HASH_CNT(r_hh, flow_ref_table);
	t5->total_bytes = rate_calc(ref_window_size, totals.bytes);
	t5->total_packets = rate_calc(ref_window_size, totals.packets);
	t5->timestamp = deadline;

#if DEBUG
	if (t5->flow_count == 0 &&
	    (t5->total_bytes > 0 || t5->total_packets > 0)) {
		fprintf(stderr, "logic error in %s. flows is 0, but bytes and packets are > 0\n", __func__);
		dbg_per_second(t5);
		assert(0);
	} else if (t5->flow_count > 0 && totals.bytes == 0) {
		fprintf(stderr, "logic error in %s. flows is >0, but bytes are 0\n", __func__);
		dbg_per_second(t5);
		assert(0);
	} else if (t5->flow_count > 0 && totals.packets == 0) {
		fprintf(stderr, "logic error in %s. flows is >0, but packets are 0\n", __func__);
		dbg_per_second(t5);
		assert(0);
	}
#endif
}

int tt_get_flow_count(void)
{
	return HASH_CNT(r_hh, flow_ref_table);
}

void tt_update_ref_window_size(struct tt_thread_info *ti, struct timeval t)
{
	pthread_mutex_lock(&ti->t5_mutex);
	ref_window_size = t;
	pthread_mutex_unlock(&ti->t5_mutex);
}

/* Find UDP payload in packet for video stream detection.
 * Returns pointer to UDP payload or NULL if not found.
 * Also sets payload_len to the UDP payload length.
 */
static const uint8_t *find_udp_payload(const struct pcap_pkthdr *h,
                                       const uint8_t *wirebits,
                                       int datalink_type,
                                       size_t *payload_len)
{
	const uint8_t *ptr = wirebits;
	const uint8_t *end_of_packet = wirebits + h->caplen;
	uint16_t ethertype;

	*payload_len = 0;

	/* Skip link layer header based on datalink type */
	if (datalink_type == DLT_EN10MB) {
		const struct hdr_ethernet *eth = (const struct hdr_ethernet *)ptr;
		ethertype = ntohs(eth->type);

		if (ethertype == VLAN_TPID) {
			ptr += HDR_LEN_ETHER_VLAN;
			ethertype = ntohs(eth->tagged_type);
		} else {
			ptr += HDR_LEN_ETHER;
		}
	} else if (datalink_type == DLT_LINUX_SLL) {
		const struct sll_header *sll = (const struct sll_header *)ptr;
		ethertype = ntohs(sll->sll_protocol);
		ptr += SLL_HDR_LEN;
	} else {
		return NULL;
	}

	/* Skip IP header */
	if (ethertype == ETHERTYPE_IP) {
		const struct hdr_ipv4 *ip = (const struct hdr_ipv4 *)ptr;
		if (ip->ip_p != IPPROTO_UDP)
			return NULL;
		unsigned int ip_hdr_len = IP_HL(ip) * 4;
		ptr += ip_hdr_len;
	} else if (ethertype == ETHERTYPE_IPV6) {
		const struct hdr_ipv6 *ip6 = (const struct hdr_ipv6 *)ptr;
		uint8_t next_hdr = ip6->next_hdr;
		ptr += sizeof(struct hdr_ipv6);

		/* Skip extension headers to find UDP */
		while (ptr < end_of_packet) {
			if (next_hdr == IPPROTO_UDP) {
				break;
			}
			if (next_hdr == IPPROTO_HOPOPTS ||
			    next_hdr == IPPROTO_ROUTING ||
			    next_hdr == IPPROTO_FRAGMENT ||
			    next_hdr == IPPROTO_DSTOPTS) {
				if (ptr + 2 > end_of_packet)
					return NULL;
				next_hdr = ptr[0];
				uint8_t hdr_len = ptr[1];
				size_t ext_len = (hdr_len + 1) * 8;
				ptr += ext_len;
			} else {
				return NULL;
			}
		}
		if (next_hdr != IPPROTO_UDP)
			return NULL;
	} else {
		return NULL;
	}

	if (ptr + sizeof(struct hdr_udp) > end_of_packet)
		return NULL;

	/* Skip UDP header (8 bytes) to get to payload */
	const struct hdr_udp *udp = (const struct hdr_udp *)ptr;
	uint16_t udp_len = ntohs(udp->ip_len);

	ptr += sizeof(struct hdr_udp);

	/* Calculate actual payload length */
	if (udp_len > sizeof(struct hdr_udp)) {
		*payload_len = udp_len - sizeof(struct hdr_udp);
		/* Clamp to actual captured data */
		if (ptr + *payload_len > end_of_packet) {
			*payload_len = end_of_packet - ptr;
		}
	}

	if (*payload_len == 0)
		return NULL;

	return ptr;
}

/* Find TCP header in packet for RTT tracking.
 * Returns pointer to TCP header or NULL if not found.
 * Also sets end_of_packet pointer for payload length calculation.
 */
static const struct hdr_tcp *find_tcp_header(const struct pcap_pkthdr *h,
                                             const uint8_t *wirebits,
                                             int datalink_type,
                                             const uint8_t **end_of_packet)
{
	const uint8_t *ptr = wirebits;
	*end_of_packet = wirebits + h->caplen;
	uint16_t ethertype;

	/* Skip link layer header based on datalink type */
	if (datalink_type == DLT_EN10MB) {
		const struct hdr_ethernet *eth = (const struct hdr_ethernet *)ptr;
		ethertype = ntohs(eth->type);

		if (ethertype == VLAN_TPID) {
			ptr += HDR_LEN_ETHER_VLAN;
			ethertype = ntohs(eth->tagged_type);
		} else {
			ptr += HDR_LEN_ETHER;
		}
	} else if (datalink_type == DLT_LINUX_SLL) {
		const struct sll_header *sll = (const struct sll_header *)ptr;
		ethertype = ntohs(sll->sll_protocol);
		ptr += SLL_HDR_LEN;
	} else {
		return NULL;
	}

	/* Skip IP header */
	if (ethertype == ETHERTYPE_IP) {
		const struct hdr_ipv4 *ip = (const struct hdr_ipv4 *)ptr;
		if (ip->ip_p != IPPROTO_TCP)
			return NULL;
		unsigned int ip_hdr_len = IP_HL(ip) * 4;
		ptr += ip_hdr_len;
	} else if (ethertype == ETHERTYPE_IPV6) {
		const struct hdr_ipv6 *ip6 = (const struct hdr_ipv6 *)ptr;
		uint8_t next_hdr = ip6->next_hdr;
		ptr += sizeof(struct hdr_ipv6);

		/* Skip extension headers to find TCP */
		while (ptr < *end_of_packet) {
			if (next_hdr == IPPROTO_TCP) {
				break;  /* Found TCP */
			}
			/* Handle known extension headers */
			if (next_hdr == IPPROTO_HOPOPTS ||
			    next_hdr == IPPROTO_ROUTING ||
			    next_hdr == IPPROTO_FRAGMENT ||
			    next_hdr == IPPROTO_DSTOPTS) {
				if (ptr + 2 > *end_of_packet)
					return NULL;
				next_hdr = ptr[0];
				uint8_t hdr_len = ptr[1];
				size_t ext_len = (hdr_len + 1) * 8;
				ptr += ext_len;
			} else {
				/* Not TCP and not a known extension header */
				return NULL;
			}
		}
		if (next_hdr != IPPROTO_TCP)
			return NULL;
	} else {
		return NULL;
	}

	if (ptr >= *end_of_packet)
		return NULL;

	return (const struct hdr_tcp *)ptr;
}

static void handle_packet(uint8_t *user, const struct pcap_pkthdr *pcap_hdr,
                          const uint8_t *wirebits)
{
	struct pcap_handler_user *cbdata = (struct pcap_handler_user *)user;
	char errstr[DECODE_ERRBUF_SIZE];
	struct flow_pkt pkt = { 0 };

	/* Store raw packet in rolling buffer for pcap capture */
	PCAP_BUF_STORE(pcap_hdr, wirebits);

	if (0 == cbdata->decoder(pcap_hdr, wirebits, &pkt, errstr)) {
		update_stats_tables(&pkt);

		/* Process TCP packets for RTT tracking */
		if (pkt.flow_rec.flow.proto == IPPROTO_TCP) {
			const uint8_t *end_of_packet = wirebits + pcap_hdr->caplen;
			const struct hdr_tcp *tcp_hdr;

			/* Use stored L4 offset if available (avoids re-parsing headers) */
			if (pkt.has_l4_offset) {
				tcp_hdr = (const struct hdr_tcp *)(wirebits + pkt.l4_offset);
			} else {
				/* Fallback to find_tcp_header for edge cases */
				tcp_hdr = find_tcp_header(pcap_hdr, wirebits,
				                          cbdata->datalink_type,
				                          &end_of_packet);
			}
			if (tcp_hdr) {
				struct flow_pkt_tcp tcp_pkt = { 0 };
				if (0 == decode_tcp_extended(tcp_hdr, end_of_packet,
				                             &tcp_pkt, errstr)) {
					tcp_rtt_process_packet(&pkt.flow_rec.flow,
					                       tcp_pkt.seq,
					                       tcp_pkt.ack,
					                       tcp_pkt.flags,
					                       tcp_pkt.payload_len,
					                       pkt.timestamp);
					uint32_t scaled_window = 0;
					uint64_t tcp_events = tcp_window_process_packet(
					                          &pkt.flow_rec.flow,
					                          (const uint8_t *)tcp_hdr,
					                          end_of_packet,
					                          tcp_pkt.seq,
					                          tcp_pkt.ack,
					                          tcp_pkt.flags,
					                          tcp_pkt.window,
					                          tcp_pkt.payload_len,
					                          pkt.timestamp,
					                          &scaled_window);

					/* Store scaled window in pkt for interval accumulation */
					pkt.tcp_scaled_window = scaled_window;
					pkt.has_tcp_window = 1;

					/* Propagate events to the REVERSE flow's interval tables.
					 * TCP window/congestion events detected in packets FROM host A
					 * affect the flow TO host A (the sender can't send more).
					 * E.g., zero-window advertised by server in server->client packets
					 * should appear on client->server flow (where server's window is shown).
					 */
					if (tcp_events != 0) {
						struct flow rev_flow = flow_reverse(&pkt.flow_rec.flow);
						propagate_events_to_intervals(&rev_flow, tcp_events);
					}

					/* Process RTSP traffic on port 554 */
					if (tcp_pkt.payload_len > 0 &&
					    (pkt.flow_rec.flow.sport == 554 ||
					     pkt.flow_rec.flow.dport == 554)) {
						/* Calculate TCP payload pointer */
						unsigned int tcp_hdr_len = TH_OFF(tcp_hdr) * 4;
						const uint8_t *tcp_payload =
						    (const uint8_t *)tcp_hdr + tcp_hdr_len;
						if (tcp_payload + tcp_pkt.payload_len <= end_of_packet) {
							uint64_t ts_ns =
							    (uint64_t)pkt.timestamp.tv_sec * 1000000000ULL +
							    (uint64_t)pkt.timestamp.tv_usec * 1000ULL;
							rtsp_tap_process_packet(&g_rtsp_tap,
							                        &pkt.flow_rec.flow,
							                        tcp_payload,
							                        tcp_pkt.payload_len,
							                        ts_ns);
						}
					}
				}
			}
		}

		/* Process UDP packets for video stream detection and metrics */
		if (pkt.flow_rec.flow.proto == IPPROTO_UDP) {
			size_t udp_payload_len;
			const uint8_t *udp_payload = find_udp_payload(pcap_hdr,
			                                              wirebits,
			                                              cbdata->datalink_type,
			                                              &udp_payload_len);
			if (udp_payload && udp_payload_len > 0) {
				struct flow_video_info video_info;
				enum video_stream_type vtype =
				    video_detect(udp_payload, udp_payload_len, &video_info);

					if (vtype == VIDEO_STREAM_RTP) {
					/* Process RTP metrics */
					video_metrics_rtp_process(&pkt.flow_rec.flow,
					                          &video_info.rtp,
					                          pkt.timestamp);

					/* Extract RTP payload for frame/keyframe tracking */
					size_t rtp_hdr_size = RTP_HDR_MIN_SIZE +
					    (RTP_CSRC_COUNT((struct hdr_rtp *)udp_payload) * 4);
					if (RTP_EXTENSION((struct hdr_rtp *)udp_payload) &&
					    udp_payload_len > rtp_hdr_size + 4) {
						uint16_t ext_len = ntohs(*(uint16_t *)(udp_payload + rtp_hdr_size + 2));
						rtp_hdr_size += 4 + (ext_len * 4);
					}

					if (udp_payload_len > rtp_hdr_size) {
						const uint8_t *rtp_payload = udp_payload + rtp_hdr_size;
						size_t rtp_payload_len = udp_payload_len - rtp_hdr_size;
						uint32_t rtp_ts = video_detect_get_rtp_timestamp(
						    udp_payload, udp_payload_len);

						/* Detect keyframe for frame counting */
						int is_keyframe = video_detect_is_keyframe(
						    rtp_payload, rtp_payload_len, video_info.rtp.codec);

						/* Update frame metrics (called per-packet for bitrate) */
						video_metrics_update_frame(&pkt.flow_rec.flow,
						                           video_info.rtp.ssrc,
						                           is_keyframe,
						                           rtp_ts,
						                           udp_payload_len);
					}

					/* Forward to VLC passthrough if callback registered */
					if (rtp_forward_callback) {
						rtp_forward_callback(&pkt.flow_rec.flow,
						                     udp_payload,
						                     udp_payload_len);
					}
				} else if (vtype == VIDEO_STREAM_MPEG_TS) {
					/* Process MPEG-TS metrics */
					video_metrics_mpegts_process(&pkt.flow_rec.flow,
					                             &video_info.mpegts,
					                             udp_payload,
					                             udp_payload_len);
				} else {
					/* Try audio detection if no video detected */
					struct rtp_info audio_info;
					if (audio_detect_rtp(udp_payload, udp_payload_len, &audio_info)) {
						/* Process RTP audio metrics */
						video_metrics_rtp_process(&pkt.flow_rec.flow,
						                          &audio_info,
						                          pkt.timestamp);
						/* Store audio info in video union (reuses RTP fields) */
						video_info.stream_type = VIDEO_STREAM_RTP;
						video_info.rtp = audio_info;
					}
				}

				/* Store in packet's flow record for aggregation */
				pkt.flow_rec.video = video_info;
			}
		}

		cbdata->result.err = 0;
	} else {
		cbdata->result.err = -1;
		snprintf(cbdata->result.errstr, DECODE_ERRBUF_SIZE, "%s", errstr);
	}
}

static int init_pcap(char **dev, struct pcap_info *pi)
{
	char errbuf[PCAP_ERRBUF_SIZE];
	int dlt; /* pcap data link type */
	pcap_if_t *alldevs;

	if (!*dev) {
		int err = pcap_findalldevs(&alldevs, errbuf);
		if (err) {
			fprintf(stderr, "Couldn't list devices: %s\n", errbuf);
			return 1;
		}

		if (!alldevs) {
			fprintf(stderr,
			        "No devices available. Check permissions.\n");
			return 1;
		}

		*dev = strdup(alldevs->name);
		pcap_freealldevs(alldevs);
	}

	if (*dev == NULL) {
		fprintf(stderr, "Couldn't find default device: %s\n", errbuf);
		return 1;
	}

	pi->handle = pcap_open_live(*dev, BUFSIZ, 1, 3, errbuf);
	if (pi->handle == NULL) {
		fprintf(stderr, "Couldn't open device %s\n", errbuf);
		return 1;
	}

	dlt = pcap_datalink(pi->handle);
	pi->decoder_cbdata.datalink_type = dlt;
	switch (dlt) {
	case DLT_EN10MB:
		pi->decoder_cbdata.decoder = decode_ethernet;
		break;
	case DLT_LINUX_SLL:
		pi->decoder_cbdata.decoder = decode_linux_sll;
		break;
	default:
		fprintf(stderr, "Device %s doesn't provide Ethernet headers - "
		                "not supported\n",
		        *dev);
		return 1;
	}

	/* Notify server of interface/datalink change if callback registered */
	if (pcap_iface_callback) {
		pcap_iface_callback(dlt);
	}

	if (pcap_setnonblock(pi->handle, 1, errbuf) != 0) {
		fprintf(stderr, "Non-blocking mode failed: %s\n", errbuf);
		return 1;
	}

	pi->selectable_fd = pcap_get_selectable_fd(pi->handle);
	if (-1 == pi->selectable_fd) {
		fprintf(stderr, "pcap handle not selectable.\n");
		return 1;
	}
	return 0;
}

static int free_pcap(struct pcap_info *pi)
{
	pcap_close(pi->handle);
	return 0;
}

#ifndef RT_CPU_TOPTALK
#ifdef RT_CPU
#define RT_CPU_TOPTALK RT_CPU
#else
#define RT_CPU_TOPTALK 0
#endif
#endif

/*
 * SCHED_FIFO, on a CPU of its own. Not with a single CPU, or where it can't
 * have its own: there it would starve everything else on that CPU.
 */
static int init_realtime(struct tt_thread_info *ti)
{
	struct sched_param schedparm = { .sched_priority = ti->thread_prio };
	cpu_set_t all, cpuset;
	int s;

	/* The process's CPUs (the main thread's), not this thread's, which
	 * another thread's pinning may have narrowed */
	if (sched_getaffinity(getpid(), sizeof(all), &all) ||
	    CPU_COUNT(&all) < 2 || !CPU_ISSET(RT_CPU_TOPTALK, &all)) {
		fprintf(stderr, "[%s] no CPU %d of its own: running without "
		        "real-time scheduling\n", ti->thread_name,
		        RT_CPU_TOPTALK);
		return 0;
	}
	CPU_ZERO(&cpuset);
	CPU_SET(RT_CPU_TOPTALK, &cpuset);
	s = pthread_setaffinity_np(pthread_self(), sizeof(cpuset), &cpuset);
	if (s != 0) {
		fprintf(stderr, "[%s] can't run on CPU %d only: %s. Running "
		        "without real-time scheduling.\n", ti->thread_name,
		        RT_CPU_TOPTALK, strerror(s));
		return 0;
	}
	/* Not sched_setscheduler, which musl doesn't implement */
	s = pthread_setschedparam(pthread_self(), SCHED_FIFO, &schedparm);
	if (s != 0) {
		/* Then not tied to that CPU either */
		pthread_setaffinity_np(pthread_self(), sizeof(all), &all);
		fprintf(stderr,
		        "[%s] Failed to set SCHED_FIFO priority %d: %s. "
		        "Running without real-time scheduling. "
		        "Grant CAP_SYS_NICE for RT priority.\n",
		        ti->thread_name, ti->thread_prio, strerror(s));
		return 0;
	}
	printf("RT thread [%s] priority [%d] CPU affinity: CPU%d\n",
	       ti->thread_name, ti->thread_prio, RT_CPU_TOPTALK);
	return 0;
}

static struct timeval ts_to_tv(struct timespec t_in)
{
	struct timeval t_out;

	t_out.tv_sec = t_in.tv_sec;
	t_out.tv_usec = t_in.tv_nsec / 1000;
	return t_out;
}

void *tt_intervals_run(void *p)
{
	struct pcap_handler_user *cbdata;
	struct tt_thread_info *ti = (struct tt_thread_info *)p;

	assert(ti);

	init_realtime(ti);

	assert(ti->priv);
	assert(ti->priv->pi.handle);
	assert(ti->priv->pi.selectable_fd);
	assert(ti->priv->pi.decoder_cbdata.decoder);

	cbdata = &ti->priv->pi.decoder_cbdata;

	struct timespec deadline;
	struct timespec interval = { .tv_sec = 0, .tv_nsec = 1E6 };

	clock_gettime(CLOCK_MONOTONIC, &deadline);
	init_intervals(ts_to_tv(deadline));

	/*
	 * We need the 1ms tick for the stats update!
	 * The 1ms has to be split between receiving packets and
	 * stats calculations, as follows:
	 *
	 * max pcap_dispatch + tt_get_top5 + mutex contention < 1ms tick
	 *            ~500us +      ~500ms +              ??? < 1ms
	 *
	 * If pcap_dispatch or tt_get_top5 takes too long,
	 * the deadline will be missed and the stats will be wrong.
	 *
	 * 1Gbps Ethernet line rate is 1.5Mpps - 666ns/pkt
	 * Say the time budget for processing packets is
	 * roughly 500ns/pkt (should be less, but unknown and
	 * machine dependent), then to cap the processing to
	 * 500us total is 1000pkts.
	 */
	int cnt, max = 1000;

	while (1) {
		deadline = ts_add(deadline, interval);

		/* Double-buffer: write to non-published buffer, then publish */
		int write_idx = atomic_load_explicit(&ti->t5_write_idx,
		                                     memory_order_relaxed);
		struct tt_top_flows *write_buf = &ti->t5_buffers[write_idx];

		tt_get_top5(write_buf, ts_to_tv(deadline));

		/* Publish: atomically update pointer for readers */
		atomic_store_explicit(&ti->t5, write_buf, memory_order_release);

		/* Swap write index for next iteration */
		atomic_store_explicit(&ti->t5_write_idx, 1 - write_idx,
		                      memory_order_relaxed);

		cnt = pcap_dispatch(ti->priv->pi.handle, max,
		                    handle_packet, (u_char *)cbdata);
		if (cnt && cbdata->result.err) {
			/* FIXME: think of an elegant way to
			 * get the errors out of this thread. */
			ti->decode_errors++;
		}
		clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, NULL);
	}

	/* close the pcap session */
	pcap_close(ti->priv->pi.handle);
	return NULL;
}

int tt_intervals_init(struct tt_thread_info *ti)
{
	int err;
	pthread_mutex_init(&(ti->t5_mutex), NULL);

	ref_window_size = (struct timeval){.tv_sec = 3, .tv_usec = 0 };
	flow_ref_table = NULL;

	/* Allocate ring buffer if not already done via tt_set_ring_size().
	 * Uses default size from TT_DEFAULT_RING_SIZE. */
	if (pkt_ring.entries == NULL) {
		if (ring_buffer_alloc(TT_DEFAULT_RING_SIZE) != 0) {
			return 1;  /* Allocation failed */
		}
	} else {
		/* Ring already allocated - just reset indices */
		pkt_ring.head = 0;
		pkt_ring.tail = 0;
	}
	last_pkt_time = (struct timeval){ 0 };

	/* Initialize flow pools for O(1) allocation */
	if (ref_flow_pool.entries == NULL) {
		if (flow_pool_init(&ref_flow_pool, FLOW_POOL_SIZE) != 0) {
			ring_buffer_free();
			return 1;
		}
	}
	if (interval_flow_pool.entries == NULL) {
		/* Interval tables need more entries: INTERVAL_COUNT tables x flows */
		if (flow_pool_init(&interval_flow_pool, FLOW_POOL_SIZE * 2) != 0) {
			flow_pool_cleanup(&ref_flow_pool);
			ring_buffer_free();
			return 1;
		}
	}

	/* Initialize TCP RTT, window, video metrics, and RTSP tap tracking */
	tcp_rtt_init();
	tcp_window_init();
	video_metrics_init();
	rtsp_tap_init(&g_rtsp_tap);

	/* Initialize double-buffer: clear both buffers, start writing to [0] */
	memset(ti->t5_buffers, 0, sizeof(ti->t5_buffers));
	atomic_store(&ti->t5, NULL);
	atomic_store(&ti->t5_write_idx, 0);

	ti->priv = calloc(1, sizeof(struct tt_thread_private));
	if (!ti->priv) { return 1; }

	err = init_pcap(&(ti->dev), &(ti->priv->pi));
	if (err)
		goto cleanup;

	totals.bytes = 0;
	totals.packets = 0;
	return 0;

cleanup:
	free(ti->priv);
	return 1;
}

int tt_intervals_free(struct tt_thread_info *ti)
{
	assert(ti);
	assert(ti->priv);

	clear_all_tables();

	/* Free ring buffer memory */
	ring_buffer_free();

	/* Free flow pools */
	flow_pool_cleanup(&ref_flow_pool);
	flow_pool_cleanup(&interval_flow_pool);

	/* Cleanup TCP RTT, window, and video metrics tracking */
	tcp_rtt_cleanup();
	tcp_window_cleanup();
	video_metrics_cleanup();

	free_pcap(&(ti->priv->pi));
	free(ti->priv);

	/* Reset double-buffer state (buffers are static, no free needed) */
	atomic_store(&ti->t5, NULL);
	atomic_store(&ti->t5_write_idx, 0);
	return 0;
}
