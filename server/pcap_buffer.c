/*
 * pcap_buffer.c - Rolling packet capture buffer implementation
 *
 * Packets are kept in arrival order: an entry ring indexes a data pool that
 * is written as a byte ring (see reserve_data_unlocked()).
 *
 * Two locks, taken in this order:
 *   cfg_lock - serialises config, state and storage changes, and file
 *              writing. The capture thread never takes it.
 *   pkt_lock - held briefly, by the capture thread and by every write.
 * Both are static so that re-initialising the buffer never touches a lock
 * another thread is holding or waiting on.
 *
 * Writes take both locks, except the capture thread's (stored packets,
 * indices, counters and datalink_type), which take pkt_lock only. So
 * pkt_lock alone reads anything, and cfg_lock alone reads anything else.
 *
 * While the state is WRITING, store_packet stores nothing, so write_file
 * reads packets with cfg_lock alone. pcap_buf_reset() may still reset the
 * indices meanwhile, but write_file works from its own copy of them, and
 * the pool's bytes stay put.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <syslog.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <time.h>

#include "pcap_buffer.h"

/* Internal buffer structure */
struct pcap_buffer {
	/* Entry ring buffer (index array) */
	struct pcap_buf_entry *entries;
	uint32_t entry_capacity;     /* Maximum number of entries */
	uint32_t entry_count;        /* Current number of entries */
	uint32_t write_idx;          /* Next write position */
	uint32_t read_idx;           /* Oldest entry position */

	/* Data pool (contiguous memory for packet data) */
	uint8_t *data_pool;
	uint32_t data_pool_size;
	uint32_t data_write_pos;     /* Next write position in data pool */
	uint32_t data_used;          /* Bytes of live packet data */

	/* State and configuration */
	pcap_buf_state_t state;
	struct pcap_buf_config config;
	/* config.max_memory_bytes before pcap_buf_limit_memory: a repeat of
	 * the same request changes nothing, though free memory has */
	uint32_t asked_memory_bytes;
	uint64_t dropped_packets;    /* Evicted or too large, since reset */

	/* Trigger state */
	struct timeval trigger_time;
	char trigger_reason[PCAP_BUF_TRIGGER_REASON_LEN];
	struct timeval post_trigger_deadline;

	/* Initialization flag */
	int initialized;
};

/* Allocations that init, destroy and resize swap in and out of buf */
struct pcap_storage {
	struct pcap_buf_entry *entries;
	uint32_t entry_capacity;
	uint8_t *data_pool;
	uint32_t data_pool_size;
};

/* Global buffer instance */
static struct pcap_buffer buf = { 0 };
static pthread_mutex_t cfg_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t pkt_lock = PTHREAD_MUTEX_INITIALIZER;

static struct timeval tv_add_sec(struct timeval tv, uint32_t sec);
static int tv_cmp(struct timeval a, struct timeval b);

/*
 * Query available system memory from /proc/meminfo or sysinfo
 */
uint64_t pcap_buf_get_available_memory(void)
{
	struct sysinfo si;
	uint64_t available = 0;
	FILE *f;
	char line[256];

	/* Try /proc/meminfo first for MemAvailable */
	f = fopen("/proc/meminfo", "r");
	if (f) {
		while (fgets(line, sizeof(line), f)) {
			if (strncmp(line, "MemAvailable:", 13) == 0) {
				unsigned long mem_kb;
				if (sscanf(line + 13, "%lu", &mem_kb) == 1) {
					available = mem_kb * 1024ULL;
				}
				break;
			}
		}
		fclose(f);
	}

	/* Fallback to sysinfo if /proc/meminfo didn't work */
	if (available == 0) {
		if (sysinfo(&si) == 0) {
			available = ((uint64_t)si.freeram + si.bufferram) *
			            si.mem_unit;
		}
	}

	return available;
}

/*
 * Calculate optimal buffer size for given parameters
 */
uint32_t pcap_buf_calculate_optimal_size(uint32_t duration_sec,
                                         uint32_t avg_pkt_size,
                                         uint64_t bitrate_bps)
{
	uint64_t bytes_per_sec;
	uint32_t pkts_per_sec;
	uint64_t total_pkts;
	uint32_t mem_per_pkt;
	uint64_t total_mem;

	if (avg_pkt_size == 0)
		avg_pkt_size = 500;

	bytes_per_sec = bitrate_bps / 8;
	pkts_per_sec = (uint32_t)(bytes_per_sec / avg_pkt_size);
	total_pkts = (uint64_t)pkts_per_sec * duration_sec;

	/* Memory per packet = data + entry overhead */
	mem_per_pkt = avg_pkt_size + sizeof(struct pcap_buf_entry);

	/* Total memory needed + 20% overhead */
	total_mem = (total_pkts * mem_per_pkt * 12) / 10;

	/* Cap at uint32_t max */
	if (total_mem > UINT32_MAX)
		return UINT32_MAX;

	return (uint32_t)total_mem;
}

/*
 * Where captures are written: set by pcap_buf_ensure_directory, cleared by
 * pcap_buf_remove_directory. Captures hold the traffic of every host on the
 * interface, so the directory is private, and once it is made it is used
 * only through pcap_dir_fd, never by a path someone else could swap: files
 * are created with openat, and written and served (pcap_buf_serve_dir)
 * through /proc/self/fd/<pcap_dir_fd>.
 */
static char pcap_dir[PATH_MAX];
static int pcap_dir_fd = -1;
static char pcap_fd_dir[32];

/* The captures in the directory, oldest first. Only this process writes
 * there, so the names are enough to find them by. */
#define CAPTURE_NAME_LEN 64
static struct capture {
	char name[CAPTURE_NAME_LEN];
	uint64_t size;
} captures[PCAP_BUF_KEEP_CAPTURES];
static unsigned int n_captures;

/* Numbers the captures, so that no name is used twice */
static unsigned int capture_seq;

const char *pcap_buf_dir(void)
{
	return pcap_dir;
}

const char *pcap_buf_serve_dir(void)
{
	return pcap_fd_dir;
}

/* Capture directories are made from this, by mkdtemp */
#define DIR_PREFIX "jittertrap-"
#define DIR_TEMPLATE DIR_PREFIX "XXXXXX"

/* Ours, closed to everyone else, and not deleted (by a /tmp cleaner) */
static int dir_is_private(int fd)
{
	struct stat st;

	return fstat(fd, &st) == 0 && S_ISDIR(st.st_mode) &&
	       st.st_uid == geteuid() && !(st.st_mode & 077) && st.st_nlink;
}

/* Captures are named CAPTURE_PREFIX <time>-<number> CAPTURE_SUFFIX */
#define CAPTURE_PREFIX "capture_"
#define CAPTURE_SUFFIX ".pcap"

static int is_capture_name(const char *name)
{
	size_t n = strlen(name), p = strlen(CAPTURE_PREFIX),
	       sfx = strlen(CAPTURE_SUFFIX);

	return n > p + sfx && !strncmp(name, CAPTURE_PREFIX, p) &&
	       !strcmp(name + n - sfx, CAPTURE_SUFFIX);
}

/* Empty the directory open as fd, of captures only if captures_only; -1 if
 * any of what it was to remove is left */
static int empty_dir(int fd, int captures_only)
{
	struct dirent *e;
	int rfd = openat(fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	DIR *d = rfd >= 0 ? fdopendir(rfd) : NULL;
	int err = 0;

	if (!d) {
		if (rfd >= 0)
			close(rfd);
		return -1;
	}
	while ((e = readdir(d)))
		if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") &&
		    (!captures_only || is_capture_name(e->d_name)) &&
		    unlinkat(fd, e->d_name, 0) &&
		    unlinkat(fd, e->d_name, AT_REMOVEDIR))
			err = -1;
	closedir(d);
	return err;
}

/*
 * Remove the captures in the capture directories in base that a jt-server
 * which died without cleaning up left behind: ours, private, and no longer
 * locked by a running one; and the directories, if that empties them. On a
 * router the captures would otherwise sit in RAM.
 */
static void remove_stale_dirs(const char *base)
{
	struct dirent *e;
	DIR *d = opendir(base);

	if (!d)
		return;
	while ((e = readdir(d))) {
		int fd;

		if (strncmp(e->d_name, DIR_PREFIX, strlen(DIR_PREFIX)) ||
		    strlen(e->d_name) != strlen(DIR_TEMPLATE))
			continue;
		fd = openat(dirfd(d), e->d_name,
		            O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (fd < 0)
			continue;
		if (dir_is_private(fd) && flock(fd, LOCK_EX | LOCK_NB) == 0 &&
		    empty_dir(fd, 1) == 0)
			unlinkat(dirfd(d), e->d_name, AT_REMOVEDIR);
		close(fd);
	}
	closedir(d);
}

/*
 * Make a directory with mkdtemp (mode 0700, unpredictable name) in $TMPDIR
 * or /tmp: private to the service under systemd's PrivateTmp=, shared
 * otherwise. Return it open and holding a shared lock, which keeps
 * systemd-tmpfiles from aging it (it locks what it scans only briefly, so
 * the blocking lock waits only briefly) and remove_stale_dirs from
 * removing it.
 */
static int make_dir(char path[PATH_MAX])
{
	const char *base = getenv("TMPDIR");
	int fd;

	if (!base || base[0] != '/')
		base = "/tmp";
	remove_stale_dirs(base);
	/* Checked again once locked: until then, another jt-server starting
	 * up may take it for a dead one's and remove it. Checked before, so
	 * as not to wait on the lock of something someone else put there. */
	for (int tries = 0; tries < 3; tries++) {
		if (snprintf(path, PATH_MAX, "%s/" DIR_TEMPLATE, base) >=
		        PATH_MAX ||
		    !mkdtemp(path))
			return -1;
		fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (fd >= 0 && dir_is_private(fd) && flock(fd, LOCK_SH) == 0 &&
		    dir_is_private(fd))
			return fd;
		if (fd >= 0)
			close(fd);
		rmdir(path);
	}
	return -1;
}

/*
 * Empty the directory we hold open, via pcap_dir_fd (not its path), then
 * rmdir pcap_dir only if it is still that directory. Logs if anything,
 * the directory included, is left.
 */
static void remove_dir(void)
{
	struct stat ours, there;
	int err = empty_dir(pcap_dir_fd, 0);

	if (fstat(pcap_dir_fd, &ours) == 0 && lstat(pcap_dir, &there) == 0 &&
	    ours.st_dev == there.st_dev && ours.st_ino == there.st_ino &&
	    rmdir(pcap_dir))
		err = -1;
	if (err)
		fprintf(stderr, "pcap_buffer: could not remove %s\n", pcap_dir);
	n_captures = 0;
}

/*
 * Make the directory, or replace one that was deleted (by a cleaner that
 * ignores the lock) or made accessible to others, removing the old one.
 * The replacement takes over pcap_dir_fd's number, so pcap_buf_serve_dir
 * doesn't change.
 */
int pcap_buf_ensure_directory(void)
{
	char path[PATH_MAX];
	int fd;

	if (pcap_dir_fd >= 0 && dir_is_private(pcap_dir_fd))
		return 0;
	fd = make_dir(path);
	if (fd < 0)
		return -1;
	if (pcap_dir_fd < 0) {
		pcap_dir_fd = fd;
		snprintf(pcap_fd_dir, sizeof(pcap_fd_dir), "/proc/self/fd/%d", fd);
	} else {
		int err;

		remove_dir();
		err = dup3(fd, pcap_dir_fd, O_CLOEXEC);

		close(fd);
		if (err < 0) {
			rmdir(path);
			return -1;
		}
	}
	memcpy(pcap_dir, path, sizeof(pcap_dir));
	return 0;
}

void pcap_buf_remove_directory(void)
{
	/* Not while a capture is being written there */
	pthread_mutex_lock(&cfg_lock);
	if (pcap_dir_fd >= 0) {
		remove_dir();
		close(pcap_dir_fd);
		pcap_dir_fd = -1;
		pcap_dir[0] = '\0';
		pcap_fd_dir[0] = '\0';
	}
	pthread_mutex_unlock(&cfg_lock);
}

/*
 * Make room for a new capture: delete the oldest captures until fewer than
 * PCAP_BUF_KEEP_CAPTURES are left, taking up at most max_bytes between them,
 * but never the newest. Clients download a capture as soon as it is
 * written, and a download under way keeps its file open, so captures need
 * keeping only briefly.
 */
static void prune_captures(uint64_t max_bytes)
{
	uint64_t bytes = 0;

	for (unsigned int i = 0; i < n_captures; i++)
		bytes += captures[i].size;
	while (n_captures >= PCAP_BUF_KEEP_CAPTURES ||
	       (n_captures > 1 && bytes > max_bytes)) {
		unlinkat(pcap_dir_fd, captures[0].name, 0);
		bytes -= captures[0].size;
		memmove(captures, captures + 1, --n_captures * sizeof(*captures));
	}
}

static void free_storage(struct pcap_storage *s)
{
	free(s->entries);
	free(s->data_pool);
	s->entries = NULL;
	s->data_pool = NULL;
}

/*
 * Allocate the entry ring and data pool for max_memory_bytes into s.
 */
static int alloc_storage(struct pcap_storage *s, uint32_t max_memory_bytes)
{
	uint64_t entry_mem;

	/* Assume minimum 64 bytes per packet for entry count calculation */
	s->entry_capacity = max_memory_bytes / 64;
	if (s->entry_capacity < 1000)
		s->entry_capacity = 1000;

	entry_mem = (uint64_t)s->entry_capacity * sizeof(struct pcap_buf_entry);
	if (entry_mem >= max_memory_bytes) {
		fprintf(stderr, "pcap_buffer: max_memory too small\n");
		return -1;
	}

	/* The data pool gets the memory left after the entry array */
	s->data_pool_size = max_memory_bytes - entry_mem;
	s->entries = calloc(s->entry_capacity, sizeof(struct pcap_buf_entry));
	s->data_pool = malloc(s->data_pool_size);
	if (!s->entries || !s->data_pool) {
		fprintf(stderr, "pcap_buffer: failed to allocate %u bytes\n",
		        max_memory_bytes);
		free_storage(s);
		return -1;
	}
	return 0;
}

/* Forget every stored packet. Caller holds pkt_lock. */
static void reset_contents_unlocked(void)
{
	buf.entry_count = 0;
	buf.write_idx = 0;
	buf.read_idx = 0;
	buf.data_write_pos = 0;
	buf.data_used = 0;
	buf.dropped_packets = 0;
}

/*
 * Exchange buf's storage with s's and empty buf. s gets the old storage,
 * for the caller to free once the locks are dropped. Caller holds both locks.
 */
static void swap_storage_unlocked(struct pcap_storage *s)
{
	struct pcap_storage old = {
		.entries = buf.entries,
		.entry_capacity = buf.entry_capacity,
		.data_pool = buf.data_pool,
		.data_pool_size = buf.data_pool_size,
	};

	buf.entries = s->entries;
	buf.entry_capacity = s->entry_capacity;
	buf.data_pool = s->data_pool;
	buf.data_pool_size = s->data_pool_size;
	*s = old;
	reset_contents_unlocked();
}

static void lock_both(void)
{
	pthread_mutex_lock(&cfg_lock);
	pthread_mutex_lock(&pkt_lock);
}

static void unlock_both(void)
{
	pthread_mutex_unlock(&pkt_lock);
	pthread_mutex_unlock(&cfg_lock);
}

/* Caller holds cfg_lock, so state writes take both locks */
static void set_state(pcap_buf_state_t state)
{
	pthread_mutex_lock(&pkt_lock);
	buf.state = state;
	pthread_mutex_unlock(&pkt_lock);
}

#define MIN_MEM_BYTES ((uint64_t)PCAP_BUF_MIN_MEM_MB * 1024 * 1024)

uint32_t pcap_buf_limit_memory(uint32_t asked, uint64_t available)
{
	uint64_t ceiling = available / 2;

	if (ceiling < MIN_MEM_BYTES)
		ceiling = MIN_MEM_BYTES;
	if (asked <= ceiling)
		return asked;
	syslog(LOG_NOTICE,
	       "pcap buffer: %u MB asked for, %u MB available: using %u MB\n",
	       (unsigned)(asked >> 20), (unsigned)(available >> 20),
	       (unsigned)(ceiling >> 20));
	return (uint32_t)ceiling;
}

/*
 * Initialize the pcap buffer
 */
int pcap_buf_init(struct pcap_buf_config *config)
{
	struct pcap_buf_config cfg;
	struct pcap_storage s = { 0 };
	uint32_t entry_capacity;
	uint32_t asked;

	/* duration_sec is a divisor; the trigger window must fit in it */
	if (config && (config->duration_sec == 0 ||
	               config->pre_trigger_sec > config->duration_sec))
		return -1;

	if (config) {
		cfg = *config;
		asked = config->max_memory_bytes;
		cfg.max_memory_bytes =
		    pcap_buf_limit_memory(asked,
		                          pcap_buf_get_available_memory());
	} else {
		/* Defaults: 10% of available memory, clamped */
		uint64_t max_mem = pcap_buf_get_available_memory() / 10;

		if (max_mem < MIN_MEM_BYTES)
			max_mem = MIN_MEM_BYTES;
		if (max_mem > PCAP_BUF_DEFAULT_MAX_MEM_MB * 1024 * 1024)
			max_mem = PCAP_BUF_DEFAULT_MAX_MEM_MB * 1024 * 1024;

		cfg.max_memory_bytes = max_mem;
		asked = max_mem;
		cfg.duration_sec = PCAP_BUF_DEFAULT_DURATION_SEC;
		cfg.pre_trigger_sec = PCAP_BUF_DEFAULT_PRE_TRIGGER;
		cfg.post_trigger_sec = PCAP_BUF_DEFAULT_POST_TRIGGER;
		cfg.datalink_type = DLT_EN10MB;
		cfg.snaplen = BUFSIZ;
	}

	if (alloc_storage(&s, cfg.max_memory_bytes) != 0)
		return -1;
	entry_capacity = s.entry_capacity;

	lock_both();
	swap_storage_unlocked(&s);
	buf.config = cfg;
	buf.asked_memory_bytes = asked;
	buf.state = PCAP_BUF_STATE_DISABLED;
	buf.initialized = 1;
	unlock_both();

	/* A previous buffer, if this re-initialised one */
	free_storage(&s);

	fprintf(stderr, "pcap_buffer: initialized with %u MB max memory, "
	        "%u entry capacity\n",
	        cfg.max_memory_bytes / (1024 * 1024), entry_capacity);

	return 0;
}

/*
 * Destroy the pcap buffer
 */
void pcap_buf_destroy(void)
{
	struct pcap_storage s = { 0 };

	lock_both();
	swap_storage_unlocked(&s);
	buf.state = PCAP_BUF_STATE_DISABLED;
	buf.initialized = 0;
	unlock_both();

	free_storage(&s);
}

/* Move between DISABLED and RECORDING; other states are left alone */
static int set_recording(int on)
{
	int err = -1;

	pthread_mutex_lock(&cfg_lock);
	if (buf.initialized) {
		if (!on)
			set_state(PCAP_BUF_STATE_DISABLED);
		else if (buf.state == PCAP_BUF_STATE_DISABLED)
			set_state(PCAP_BUF_STATE_RECORDING);
		err = 0;
	}
	pthread_mutex_unlock(&cfg_lock);
	return err;
}

/*
 * Enable packet recording
 */
int pcap_buf_enable(void)
{
	return set_recording(1);
}

/*
 * Disable packet recording
 */
int pcap_buf_disable(void)
{
	return set_recording(0);
}

/*
 * Drop all packets and record the datalink type of the packets to come.
 * Called on the capture thread, so not under cfg_lock.
 */
void pcap_buf_reset(int dlt)
{
	pthread_mutex_lock(&pkt_lock);
	reset_contents_unlocked();
	buf.config.datalink_type = dlt;
	pthread_mutex_unlock(&pkt_lock);
}

/*
 * Compare two timevals
 * Returns: -1 if a < b, 0 if a == b, 1 if a > b
 */
static int tv_cmp(struct timeval a, struct timeval b)
{
	if (a.tv_sec < b.tv_sec)
		return -1;
	if (a.tv_sec > b.tv_sec)
		return 1;
	if (a.tv_usec < b.tv_usec)
		return -1;
	if (a.tv_usec > b.tv_usec)
		return 1;
	return 0;
}

/*
 * Add seconds to timeval
 */
static struct timeval tv_add_sec(struct timeval tv, uint32_t sec)
{
	tv.tv_sec += sec;
	return tv;
}

/*
 * Subtract seconds from timeval
 */
static struct timeval tv_sub_sec(struct timeval tv, uint32_t sec)
{
	if (tv.tv_sec >= (time_t)sec) {
		tv.tv_sec -= sec;
	} else {
		tv.tv_sec = 0;
		tv.tv_usec = 0;
	}
	return tv;
}

/* Remove the oldest packet (caller holds pkt_lock, entry_count > 0) */
static void drop_oldest_unlocked(void)
{
	buf.data_used -= buf.entries[buf.read_idx].caplen;
	buf.read_idx = (buf.read_idx + 1) % buf.entry_capacity;
	buf.entry_count--;
}

/* Remove the oldest packet to make room, counting it as dropped */
static void evict_oldest_packet_unlocked(void)
{
	buf.dropped_packets++;
	drop_oldest_unlocked();
}

/*
 * Expire packets older than duration window (unlocked)
 */
static void expire_old_packets_unlocked(struct timeval now)
{
	struct timeval cutoff = tv_sub_sec(now, buf.config.duration_sec);

	while (buf.entry_count > 0 &&
	       tv_cmp(buf.entries[buf.read_idx].ts, cutoff) < 0)
		drop_oldest_unlocked();
}

/*
 * Make room for len (<= data_pool_size) bytes of packet data, evicting the
 * oldest packets as needed, and return the offset to write them at.
 *
 * Data is written in arrival order, so live data starts at the oldest
 * entry's offset and ends at data_write_pos. When the end of the pool has no
 * room, writing wraps to offset 0 and the unused tail is skipped; until the
 * packets before the wrap are evicted, the free space is the gap between
 * data_write_pos and the oldest entry.
 */
static uint32_t reserve_data_unlocked(uint32_t len)
{
	for (;;) {
		uint32_t pos = buf.data_write_pos;
		uint32_t oldest;
		int wrapped;

		if (buf.entry_count == 0)
			return 0;

		oldest = buf.entries[buf.read_idx].data_offset;
		/* pos == oldest: the pool is full, unless all live packets
		 * are empty */
		wrapped = pos < oldest ||
		          (pos == oldest && buf.data_used > 0);

		if (wrapped) {
			if (oldest - pos >= len)
				return pos;
		} else if (buf.data_pool_size - pos >= len) {
			return pos;
		} else if (oldest >= len) {
			return 0;
		}

		evict_oldest_packet_unlocked();
	}
}

/*
 * Store a packet in the buffer (unlocked)
 */
static int store_packet_unlocked(const struct pcap_pkthdr *hdr,
                                 const uint8_t *data)
{
	struct pcap_buf_entry *entry;

	if (hdr->caplen > buf.data_pool_size) {
		/* Packet too large for data pool */
		buf.dropped_packets++;
		return -1;
	}

	if (buf.entry_count == buf.entry_capacity)
		evict_oldest_packet_unlocked();

	/* Store the packet */
	entry = &buf.entries[buf.write_idx];
	entry->ts = hdr->ts;
	entry->caplen = hdr->caplen;
	entry->len = hdr->len;
	entry->data_offset = reserve_data_unlocked(hdr->caplen);

	memcpy(buf.data_pool + entry->data_offset, data, hdr->caplen);

	/* Update positions and counts */
	buf.data_write_pos = entry->data_offset + hdr->caplen;
	buf.write_idx = (buf.write_idx + 1) % buf.entry_capacity;
	buf.entry_count++;

	buf.data_used += hdr->caplen;

	return 0;
}

/*
 * Store a packet in the ring buffer (public API)
 * This is the hot path: it only ever waits for pkt_lock's short sections.
 */
int pcap_buf_store_packet(const struct pcap_pkthdr *hdr,
                          const uint8_t *data)
{
	int result = 0;

	/* Reject NULL pointers */
	if (!hdr || (!data && hdr->caplen > 0))
		return -1;

	pthread_mutex_lock(&pkt_lock);

	if (!buf.initialized) {
		pthread_mutex_unlock(&pkt_lock);
		return -1;
	}

	/* Check state */
	if (buf.state != PCAP_BUF_STATE_RECORDING &&
	    buf.state != PCAP_BUF_STATE_TRIGGERED) {
		pthread_mutex_unlock(&pkt_lock);
		return 0;
	}

	/* Expire old packets based on duration */
	expire_old_packets_unlocked(hdr->ts);

	/* Store the packet */
	result = store_packet_unlocked(hdr, data);

	pthread_mutex_unlock(&pkt_lock);

	return result;
}

/*
 * Trigger a capture
 */
int pcap_buf_trigger(const char *trigger_reason)
{
	char reason[PCAP_BUF_TRIGGER_REASON_LEN];

	snprintf(reason, sizeof(reason), "%s",
	         trigger_reason ? trigger_reason : "Manual trigger");

	lock_both();

	if (!buf.initialized || buf.state != PCAP_BUF_STATE_RECORDING) {
		unlock_both();
		return -1;
	}

	gettimeofday(&buf.trigger_time, NULL);
	buf.post_trigger_deadline = tv_add_sec(buf.trigger_time,
	                                       buf.config.post_trigger_sec);
	memcpy(buf.trigger_reason, reason, sizeof(reason));
	buf.state = PCAP_BUF_STATE_TRIGGERED;

	unlock_both();

	fprintf(stderr, "pcap_buffer: triggered - %s\n", reason);

	return 0;
}

/*
 * Check if post-trigger recording is complete
 */
int pcap_buf_post_trigger_complete(void)
{
	struct timeval now;
	int complete = 1;

	pthread_mutex_lock(&pkt_lock);

	if (buf.initialized && buf.state == PCAP_BUF_STATE_TRIGGERED) {
		gettimeofday(&now, NULL);
		complete = buf.config.post_trigger_sec == 0 ||
		           tv_cmp(now, buf.post_trigger_deadline) >= 0;
	}

	pthread_mutex_unlock(&pkt_lock);

	return complete;
}

/*
 * Write buffered packets to a pcap file. Packets are read without pkt_lock
 * (see the top of this file), so capture carries on during the write.
 */
int pcap_buf_write_file(struct pcap_buf_trigger_result *result)
{
	pcap_t *pd;
	pcap_dumper_t *dumper;
	char name[CAPTURE_NAME_LEN], fd_path[96];
	int fd = -1;
	struct timeval start_time, end_time;
	uint32_t idx, count;
	uint32_t packets_written = 0;
	int datalink_type, write_err, saved_errno;
	struct stat st;

	if (!result)
		return -1;

	memset(result, 0, sizeof(*result));

	lock_both();

	if (!buf.initialized || buf.state != PCAP_BUF_STATE_TRIGGERED) {
		unlock_both();
		return -1;
	}

	buf.state = PCAP_BUF_STATE_WRITING;
	idx = buf.read_idx;
	count = buf.entry_count;
	datalink_type = buf.config.datalink_type;

	pthread_mutex_unlock(&pkt_lock);

	/* Calculate time window */
	start_time = tv_sub_sec(buf.trigger_time, buf.config.pre_trigger_sec);
	end_time = tv_add_sec(buf.trigger_time, buf.config.post_trigger_sec);

	/* No directory from startup means none is served at /pcap: don't
	 * make one now. */
	if (pcap_dir_fd < 0 || pcap_buf_ensure_directory() != 0) {
		fprintf(stderr, "pcap_buffer: no capture directory\n");
		goto fail;
	}
	prune_captures(buf.config.max_memory_bytes);

	pd = pcap_open_dead(datalink_type, buf.config.snaplen);
	if (!pd) {
		fprintf(stderr, "pcap_buffer: pcap_open_dead failed\n");
		goto fail;
	}

	/* capture_<trigger time>-<sequence>.pcap: never a name already sent
	 * to clients, even if that capture has been deleted since or the
	 * clock went back. Created here, never an existing file or link, then
	 * opened for libpcap through the directory's fd. The client is sent
	 * the path's basename to download. */
	snprintf(name, sizeof(name), CAPTURE_PREFIX "%ld-%u" CAPTURE_SUFFIX,
	         (long)buf.trigger_time.tv_sec, ++capture_seq);
	if (snprintf(result->filepath, sizeof(result->filepath), "%s/%s",
	             pcap_dir, name) >= (int)sizeof(result->filepath))
		errno = ENAMETOOLONG;
	else
		fd = openat(pcap_dir_fd, name, O_WRONLY | O_CREAT | O_EXCL |
		            O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd >= 0)
		close(fd);
	snprintf(fd_path, sizeof(fd_path), "%s/%s", pcap_fd_dir, name);
	dumper = fd >= 0 ? pcap_dump_open(pd, fd_path) : NULL;
	if (!dumper) {
		fprintf(stderr, "pcap_buffer: can't create %s: %s\n",
		        result->filepath, fd >= 0 ? pcap_geterr(pd) :
		        strerror(errno));
		if (fd >= 0)
			unlinkat(pcap_dir_fd, name, 0);
		pcap_close(pd);
		goto fail;
	}

	for (uint32_t i = 0; i < count; i++) {
		struct pcap_buf_entry *entry = &buf.entries[idx];

		/* Check if packet is within time window */
		if (tv_cmp(entry->ts, start_time) >= 0 &&
		    tv_cmp(entry->ts, end_time) <= 0) {
			struct pcap_pkthdr hdr = {
				.ts = entry->ts,
				.caplen = entry->caplen,
				.len = entry->len
			};

			pcap_dump((u_char *)dumper, &hdr,
			          buf.data_pool + entry->data_offset);
			packets_written++;
		}

		idx = (idx + 1) % buf.entry_capacity;
	}

	/* pcap_dump doesn't report errors, such as a full disk: they stay
	 * on the stream, along with any from flushing it */
	pcap_dump_flush(dumper);
	write_err = ferror(pcap_dump_file(dumper));
	saved_errno = errno;
	pcap_dump_close(dumper);
	pcap_close(pd);
	if (write_err) {
		fprintf(stderr, "pcap_buffer: can't write %s: %s\n",
		        result->filepath, strerror(saved_errno));
		unlinkat(pcap_dir_fd, name, 0);
		goto fail;
	}

	/* Get file size */
	if (fstatat(pcap_dir_fd, name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
		result->file_size = st.st_size;
	}
	captures[n_captures].size = result->file_size;
	memcpy(captures[n_captures++].name, name, sizeof(name));

	result->packet_count = packets_written;
	result->duration_sec = buf.config.pre_trigger_sec +
	                       buf.config.post_trigger_sec;
	result->success = 1;

	fprintf(stderr, "pcap_buffer: wrote %u packets to %s (%lu bytes)\n",
	        packets_written, result->filepath,
	        (unsigned long)result->file_size);

	/* Return to recording state */
	set_state(PCAP_BUF_STATE_RECORDING);
	pthread_mutex_unlock(&cfg_lock);
	return 0;

fail:
	set_state(PCAP_BUF_STATE_RECORDING);
	pthread_mutex_unlock(&cfg_lock);
	return -1;
}

/*
 * Update buffer configuration. A new max_memory_bytes reallocates the
 * buffer, which empties it; recording state is kept. datalink_type is
 * ignored: it belongs to the packets, and only pcap_buf_reset() changes it.
 */
int pcap_buf_set_config(struct pcap_buf_config *config)
{
	struct pcap_storage s = { 0 };
	uint32_t max_mem = 0;
	int resize;

	if (!config || config->duration_sec == 0 ||
	    config->pre_trigger_sec > config->duration_sec)
		return -1;

	pthread_mutex_lock(&cfg_lock);

	if (!buf.initialized) {
		pthread_mutex_unlock(&cfg_lock);
		return -1;
	}

	resize = config->max_memory_bytes != 0 &&
	         config->max_memory_bytes != buf.asked_memory_bytes;
	if (resize) {
		max_mem = pcap_buf_limit_memory(config->max_memory_bytes,
		                                pcap_buf_get_available_memory());
		if (alloc_storage(&s, max_mem) != 0) {
			pthread_mutex_unlock(&cfg_lock);
			return -1;
		}
	}

	pthread_mutex_lock(&pkt_lock);

	buf.config.duration_sec = config->duration_sec;
	buf.config.pre_trigger_sec = config->pre_trigger_sec;
	buf.config.post_trigger_sec = config->post_trigger_sec;

	if (config->snaplen != 0) {
		buf.config.snaplen = config->snaplen;
	}

	if (resize) {
		swap_storage_unlocked(&s);
		buf.config.max_memory_bytes = max_mem;
		buf.asked_memory_bytes = config->max_memory_bytes;
	}

	unlock_both();

	/* The old storage, if resized */
	free_storage(&s);

	return 0;
}

/*
 * Get current configuration
 */
int pcap_buf_get_config(struct pcap_buf_config *config)
{
	int err = -1;

	if (!config)
		return -1;

	pthread_mutex_lock(&pkt_lock);
	if (buf.initialized) {
		*config = buf.config;
		err = 0;
	}
	pthread_mutex_unlock(&pkt_lock);

	return err;
}

/*
 * Get current statistics
 */
int pcap_buf_get_stats(struct pcap_buf_stats *stats)
{
	int err = -1;

	if (!stats)
		return -1;

	memset(stats, 0, sizeof(*stats));

	pthread_mutex_lock(&pkt_lock);
	if (buf.initialized) {
		stats->total_packets = buf.entry_count;
		stats->total_bytes = buf.data_used;
		stats->current_memory = buf.data_used;
		stats->dropped_packets = buf.dropped_packets;
		stats->state = buf.state;
		if (buf.entry_count > 0) {
			uint32_t newest = (buf.write_idx + buf.entry_capacity - 1) %
			                  buf.entry_capacity;

			stats->oldest_ts_sec = buf.entries[buf.read_idx].ts.tv_sec;
			stats->newest_ts_sec = buf.entries[newest].ts.tv_sec;
			/* How much of the time window the stored packets span */
			stats->buffer_percent = (stats->newest_ts_sec -
			                         stats->oldest_ts_sec) * 100 /
			                        buf.config.duration_sec;
			if (stats->buffer_percent > 100)
				stats->buffer_percent = 100;
		}
		err = 0;
	}
	pthread_mutex_unlock(&pkt_lock);

	return err;
}

/*
 * Get current state
 */
pcap_buf_state_t pcap_buf_get_state(void)
{
	pcap_buf_state_t state;

	pthread_mutex_lock(&pkt_lock);
	state = buf.initialized ? buf.state : PCAP_BUF_STATE_DISABLED;
	pthread_mutex_unlock(&pkt_lock);

	return state;
}
