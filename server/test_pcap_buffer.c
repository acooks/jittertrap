/*
 * test_pcap_buffer.c - Comprehensive tests for pcap_buffer module
 *
 * Tests follow existing codebase patterns:
 * - assert()-based verification
 * - Individual test functions returning 0 (success)
 * - printf() for progress reporting
 */

#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <dirent.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <sys/time.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <pthread.h>
#include <stdatomic.h>
#include <pcap/pcap.h>

#include "pcap_buffer.h"

/*
 * Test Helper Functions
 */

/* A second ago, so sub-second offsets from it still precede a trigger fired now */
static time_t a_second_ago(void)
{
	return time(NULL) - 1;
}

/* Create a fake pcap header with specified size and timestamp */
static struct pcap_pkthdr make_pkthdr(uint32_t caplen, time_t sec, suseconds_t usec)
{
	struct pcap_pkthdr hdr = {
		.ts = { .tv_sec = sec, .tv_usec = usec },
		.caplen = caplen,
		.len = caplen
	};
	return hdr;
}

/* Create fake packet data filled with recognizable pattern */
static uint8_t *make_packet_data(uint32_t len)
{
	uint8_t *data = malloc(len);
	if (data) {
		memset(data, 0xAB, len);
	}
	return data;
}

/* Standard test config - 1MB buffer, 30s duration */
static struct pcap_buf_config test_config(void)
{
	struct pcap_buf_config cfg = {
		.max_memory_bytes = 1024 * 1024,
		.duration_sec = 30,
		.pre_trigger_sec = 25,
		.post_trigger_sec = 5,
		.datalink_type = DLT_EN10MB,
		.snaplen = 65535
	};
	return cfg;
}

/* Small test config - 64KB buffer for overflow testing */
static struct pcap_buf_config small_config(void)
{
	struct pcap_buf_config cfg = {
		.max_memory_bytes = 64 * 1024,  /* 64KB minimum viable */
		.duration_sec = 30,
		.pre_trigger_sec = 25,
		.post_trigger_sec = 5,
		.datalink_type = DLT_EN10MB,
		.snaplen = 65535
	};
	return cfg;
}

/*
 * Basic Lifecycle Tests
 */

int test_init_destroy(void)
{
	int err;

	printf("test_init_destroy... ");

	/* Init with NULL uses defaults */
	err = pcap_buf_init(NULL);
	assert(err == 0);

	/* Should be disabled after init */
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_DISABLED);

	/* Destroy */
	pcap_buf_destroy();

	/* After destroy, should still return disabled (safe) */
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_DISABLED);

	printf("OK\n");
	return 0;
}

int test_init_with_config(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_config read_cfg;
	int err;

	printf("test_init_with_config... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	/* Verify config was applied */
	err = pcap_buf_get_config(&read_cfg);
	assert(err == 0);
	assert(read_cfg.duration_sec == cfg.duration_sec);
	assert(read_cfg.pre_trigger_sec == cfg.pre_trigger_sec);
	assert(read_cfg.post_trigger_sec == cfg.post_trigger_sec);
	assert(read_cfg.datalink_type == cfg.datalink_type);

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

/* A requested buffer gets at most half of the free memory */
int test_limit_memory(void)
{
	const uint64_t mb = 1024 * 1024;

	printf("test_limit_memory... ");

	/* A 128 MB router with 80 MB free: the UI's 256 MB becomes 40 MB */
	assert(pcap_buf_limit_memory(256 * mb, 80 * mb) == 40 * mb);
	/* Within half: as asked */
	assert(pcap_buf_limit_memory(64 * mb, 1024 * mb) == 64 * mb);
	assert(pcap_buf_limit_memory(512 * mb, 1024 * mb) == 512 * mb);
	/* Never under the minimum, even with nothing free (or unknown) */
	assert(pcap_buf_limit_memory(256 * mb, 0) ==
	       PCAP_BUF_MIN_MEM_MB * mb);
	assert(pcap_buf_limit_memory(8 * mb, 0) == 8 * mb);

	printf("OK\n");
	return 0;
}

int test_double_init(void)
{
	struct pcap_buf_config cfg1 = test_config();
	struct pcap_buf_config cfg2 = test_config();
	int err;

	printf("test_double_init... ");

	cfg1.duration_sec = 10;
	cfg1.pre_trigger_sec = 5;
	cfg2.duration_sec = 20;
	cfg2.pre_trigger_sec = 15;

	err = pcap_buf_init(&cfg1);
	assert(err == 0);

	/* Second init should work (reinitializes) */
	err = pcap_buf_init(&cfg2);
	assert(err == 0);

	/* Verify second config is active */
	struct pcap_buf_config read_cfg;
	err = pcap_buf_get_config(&read_cfg);
	assert(err == 0);
	assert(read_cfg.duration_sec == 20);

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_destroy_without_init(void)
{
	printf("test_destroy_without_init... ");

	/* Should be safe to call destroy without init */
	pcap_buf_destroy();

	/* State should be disabled */
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_DISABLED);

	printf("OK\n");
	return 0;
}

/*
 * State Transition Tests
 */

int test_enable_disable(void)
{
	struct pcap_buf_config cfg = test_config();
	int err;

	printf("test_enable_disable... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	/* Start disabled */
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_DISABLED);

	/* Enable */
	err = pcap_buf_enable();
	assert(err == 0);
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_RECORDING);

	/* Disable */
	err = pcap_buf_disable();
	assert(err == 0);
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_DISABLED);

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_enable_when_disabled(void)
{
	struct pcap_buf_config cfg = test_config();
	int err;

	printf("test_enable_when_disabled... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	/* Enable from disabled state */
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_DISABLED);
	err = pcap_buf_enable();
	assert(err == 0);
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_RECORDING);

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_disable_when_recording(void)
{
	struct pcap_buf_config cfg = test_config();
	int err;

	printf("test_disable_when_recording... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_RECORDING);

	/* Disable while recording */
	err = pcap_buf_disable();
	assert(err == 0);
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_DISABLED);

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_store_when_disabled(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_stats stats;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	int err;

	printf("test_store_when_disabled... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	/* Stay disabled, try to store */
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_DISABLED);

	hdr = make_pkthdr(100, time(NULL), 0);
	data = make_packet_data(100);
	assert(data);

	/* Store should succeed but packet is ignored */
	err = pcap_buf_store_packet(&hdr, data);
	assert(err == 0);

	/* Stats should show no packets */
	err = pcap_buf_get_stats(&stats);
	assert(err == 0);
	assert(stats.total_packets == 0);

	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

/*
 * Packet Storage Tests
 */

int test_store_single_packet(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_stats stats;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	int err;

	printf("test_store_single_packet... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	/* Create and store a packet */
	hdr = make_pkthdr(100, time(NULL), 0);
	data = make_packet_data(100);
	assert(data);

	err = pcap_buf_store_packet(&hdr, data);
	assert(err == 0);

	/* Verify stats */
	err = pcap_buf_get_stats(&stats);
	assert(err == 0);
	assert(stats.total_packets == 1);
	assert(stats.total_bytes == 100);

	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_store_multiple_packets(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_stats stats;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	int err;
	time_t now = time(NULL);

	printf("test_store_multiple_packets... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	data = make_packet_data(100);
	assert(data);

	/* Store 100 packets */
	for (int i = 0; i < 100; i++) {
		hdr = make_pkthdr(100, now, i * 1000);
		err = pcap_buf_store_packet(&hdr, data);
		assert(err == 0);
	}

	err = pcap_buf_get_stats(&stats);
	assert(err == 0);
	assert(stats.total_packets == 100);
	assert(stats.total_bytes == 10000);

	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_store_large_packet(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_stats stats;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	int err;

	printf("test_store_large_packet... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	/* Store a large packet (near snaplen) */
	data = make_packet_data(9000);
	assert(data);

	hdr = make_pkthdr(9000, time(NULL), 0);
	err = pcap_buf_store_packet(&hdr, data);
	assert(err == 0);

	err = pcap_buf_get_stats(&stats);
	assert(err == 0);
	assert(stats.total_packets == 1);
	assert(stats.total_bytes == 9000);

	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_store_zero_length(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_stats stats;
	struct pcap_pkthdr hdr;
	uint8_t dummy = 0;
	int err;

	printf("test_store_zero_length... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	/* Store zero-length packet */
	hdr = make_pkthdr(0, time(NULL), 0);
	err = pcap_buf_store_packet(&hdr, &dummy);
	assert(err == 0);

	err = pcap_buf_get_stats(&stats);
	assert(err == 0);
	/* Zero-length packet should be stored */
	assert(stats.total_packets == 1);
	assert(stats.total_bytes == 0);

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

/*
 * Memory Limit Tests
 */

int test_buffer_overflow(void)
{
	struct pcap_buf_config cfg = small_config();
	struct pcap_buf_stats stats;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	int err;
	time_t now = time(NULL);

	printf("test_buffer_overflow... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	/* Store packets until we exceed memory (64KB buffer, 1KB packets) */
	data = make_packet_data(1024);
	assert(data);

	/* Try to store 200 packets (200KB) into 64KB buffer */
	for (int i = 0; i < 200; i++) {
		hdr = make_pkthdr(1024, now + i, 0);
		pcap_buf_store_packet(&hdr, data);
	}

	err = pcap_buf_get_stats(&stats);
	assert(err == 0);

	/* Should not exceed max memory */
	assert(stats.current_memory <= cfg.max_memory_bytes);

	/* Should have dropped some packets (can't fit 200KB in 64KB) */
	assert(stats.dropped_packets > 0 || stats.total_packets < 200);

	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_memory_near_limit(void)
{
	struct pcap_buf_config cfg = small_config();
	struct pcap_buf_stats stats;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	int err;
	time_t now = time(NULL);

	printf("test_memory_near_limit... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	/* Fill buffer close to limit */
	data = make_packet_data(100);
	assert(data);

	for (int i = 0; i < 30; i++) {
		hdr = make_pkthdr(100, now + i, 0);
		pcap_buf_store_packet(&hdr, data);
	}

	err = pcap_buf_get_stats(&stats);
	assert(err == 0);

	/* Should have stored some packets without exceeding limit */
	assert(stats.total_packets > 0);
	assert(stats.current_memory <= cfg.max_memory_bytes);

	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_packet_too_large(void)
{
	struct pcap_buf_config cfg = small_config();
	struct pcap_buf_stats stats;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	int err;

	printf("test_packet_too_large... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	/* Try to store packet larger than entire data pool (64KB buffer) */
	data = make_packet_data(128 * 1024);  /* 128KB packet */
	assert(data);

	hdr = make_pkthdr(128 * 1024, time(NULL), 0);
	err = pcap_buf_store_packet(&hdr, data);

	/* Should fail or drop the packet */
	err = pcap_buf_get_stats(&stats);
	assert(err == 0);

	/* Packet should be dropped */
	assert(stats.total_packets == 0 || stats.dropped_packets > 0);

	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

/*
 * Time-Based Behavior Tests
 */

int test_time_expiration(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_stats stats;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	int err;
	time_t now = time(NULL);

	printf("test_time_expiration... ");

	cfg.duration_sec = 10;  /* Short duration for testing */
	cfg.pre_trigger_sec = 5;

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	data = make_packet_data(100);
	assert(data);

	/* Store old packets (simulated past timestamps) */
	for (int i = 0; i < 5; i++) {
		hdr = make_pkthdr(100, now - 20 + i, 0);  /* 20 seconds ago */
		pcap_buf_store_packet(&hdr, data);
	}

	/* Store current packet - should trigger expiration of old ones */
	hdr = make_pkthdr(100, now, 0);
	pcap_buf_store_packet(&hdr, data);

	err = pcap_buf_get_stats(&stats);
	assert(err == 0);

	/* Old packets should have been expired, only recent one remains */
	/* (or fewer due to duration_sec = 10) */
	assert(stats.total_packets <= 6);

	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_timestamps_tracked(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_stats stats;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	int err;
	time_t now = time(NULL);

	printf("test_timestamps_tracked... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	data = make_packet_data(100);
	assert(data);

	/* Store packets with different timestamps */
	hdr = make_pkthdr(100, now, 0);
	pcap_buf_store_packet(&hdr, data);

	hdr = make_pkthdr(100, now + 5, 0);
	pcap_buf_store_packet(&hdr, data);

	hdr = make_pkthdr(100, now + 10, 0);
	pcap_buf_store_packet(&hdr, data);

	err = pcap_buf_get_stats(&stats);
	assert(err == 0);

	/* Check timestamp tracking */
	assert(stats.oldest_ts_sec == (uint64_t)now);
	assert(stats.newest_ts_sec == (uint64_t)(now + 10));

	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_buffer_percent(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_stats stats;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	int err;
	time_t now = time(NULL);

	printf("test_buffer_percent... ");

	cfg.duration_sec = 100;  /* 100 second window */

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	data = make_packet_data(100);
	assert(data);

	/* Store packets spanning 50 seconds */
	hdr = make_pkthdr(100, now, 0);
	pcap_buf_store_packet(&hdr, data);

	hdr = make_pkthdr(100, now + 50, 0);
	pcap_buf_store_packet(&hdr, data);

	err = pcap_buf_get_stats(&stats);
	assert(err == 0);

	/* Buffer should be ~50% full (50/100 seconds) */
	assert(stats.buffer_percent >= 40 && stats.buffer_percent <= 60);

	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

/*
 * Trigger and File Writing Tests
 */

int test_trigger_immediate(void)
{
	struct pcap_buf_config cfg = test_config();
	int err;

	printf("test_trigger_immediate... ");

	cfg.post_trigger_sec = 0;  /* Immediate */

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	err = pcap_buf_trigger("Test trigger");
	assert(err == 0);

	/* With post_trigger_sec = 0, should be immediately complete */
	assert(pcap_buf_post_trigger_complete() == 1);

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_trigger_state_change(void)
{
	struct pcap_buf_config cfg = test_config();
	int err;

	printf("test_trigger_state_change... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_RECORDING);

	err = pcap_buf_trigger("State test");
	assert(err == 0);
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_TRIGGERED);

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_trigger_when_not_recording(void)
{
	struct pcap_buf_config cfg = test_config();
	int err;

	printf("test_trigger_when_not_recording... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	/* Don't enable, try to trigger */
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_DISABLED);

	err = pcap_buf_trigger("Should fail");
	assert(err == -1);  /* Should fail */

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_write_file(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_trigger_result result;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	struct stat st;
	int err;
	time_t now = a_second_ago();

	printf("test_write_file... ");

	cfg.post_trigger_sec = 0;

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	/* Store some packets */
	data = make_packet_data(100);
	assert(data);

	for (int i = 0; i < 10; i++) {
		hdr = make_pkthdr(100, now, i * 1000);
		pcap_buf_store_packet(&hdr, data);
	}

	/* Trigger */
	err = pcap_buf_trigger("Test trigger");
	assert(err == 0);

	/* Write file */
	err = pcap_buf_write_file(&result);
	assert(err == 0);
	assert(result.success == 1);
	assert(result.packet_count > 0);

	/* Verify file exists */
	assert(stat(result.filepath, &st) == 0);
	assert(st.st_size > 0);
	assert(result.file_size == (uint64_t)st.st_size);

	/* Verify filepath is in expected location for HTTP serving */
	assert(strncmp(result.filepath, pcap_buf_dir(), strlen(pcap_buf_dir())) == 0);
	assert(strstr(result.filepath, "/capture_") != NULL);
	assert(strstr(result.filepath, ".pcap") != NULL);

	/* Cleanup */

	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_write_file_contents(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_trigger_result result;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	pcap_t *pd;
	char errbuf[PCAP_ERRBUF_SIZE];
	int packet_count = 0;
	int err;
	time_t now = a_second_ago();

	printf("test_write_file_contents... ");

	cfg.post_trigger_sec = 0;

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	/* Store packets with recognizable pattern */
	data = make_packet_data(64);
	assert(data);

	for (int i = 0; i < 5; i++) {
		hdr = make_pkthdr(64, now, i * 1000);
		pcap_buf_store_packet(&hdr, data);
	}

	err = pcap_buf_trigger("Content test");
	assert(err == 0);

	err = pcap_buf_write_file(&result);
	assert(err == 0);

	/* Open and read the pcap file */
	pd = pcap_open_offline(result.filepath, errbuf);
	assert(pd != NULL);

	/* Count packets in file */
	const u_char *pkt_data;
	struct pcap_pkthdr *pkt_hdr;
	while (pcap_next_ex(pd, &pkt_hdr, &pkt_data) == 1) {
		packet_count++;
		/* Verify packet data pattern */
		assert(pkt_hdr->caplen == 64);
		assert(pkt_data[0] == 0xAB);  /* Our test pattern */
	}

	pcap_close(pd);

	assert(packet_count == 5);
	assert(result.packet_count == 5);

	/* Cleanup */

	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_post_trigger_complete(void)
{
	struct pcap_buf_config cfg = test_config();
	int err;

	printf("test_post_trigger_complete... ");

	cfg.post_trigger_sec = 1;  /* 1 second post-trigger */

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	err = pcap_buf_trigger("Post-trigger test");
	assert(err == 0);

	/* Immediately after trigger, should not be complete */
	assert(pcap_buf_post_trigger_complete() == 0);

	/* Wait for post-trigger period */
	sleep(2);

	/* Now should be complete */
	assert(pcap_buf_post_trigger_complete() == 1);

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

/*
 * Configuration Tests
 */

int test_get_stats(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_stats stats;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	int err;
	time_t now = time(NULL);

	printf("test_get_stats... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	data = make_packet_data(200);
	assert(data);

	for (int i = 0; i < 5; i++) {
		hdr = make_pkthdr(200, now + i, 0);
		pcap_buf_store_packet(&hdr, data);
	}

	err = pcap_buf_get_stats(&stats);
	assert(err == 0);

	assert(stats.total_packets == 5);
	assert(stats.total_bytes == 1000);
	assert(stats.dropped_packets == 0);
	assert(stats.state == PCAP_BUF_STATE_RECORDING);

	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_get_set_config(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_config read_cfg;
	struct pcap_buf_config new_cfg;
	int err;

	printf("test_get_set_config... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	/* Get current config */
	err = pcap_buf_get_config(&read_cfg);
	assert(err == 0);
	assert(read_cfg.duration_sec == cfg.duration_sec);

	/* Set new config (without changing memory) */
	new_cfg = read_cfg;
	new_cfg.duration_sec = 60;
	new_cfg.pre_trigger_sec = 50;
	new_cfg.max_memory_bytes = 0;  /* Don't change memory */

	err = pcap_buf_set_config(&new_cfg);
	assert(err == 0);

	/* Verify new config */
	err = pcap_buf_get_config(&read_cfg);
	assert(err == 0);
	assert(read_cfg.duration_sec == 60);
	assert(read_cfg.pre_trigger_sec == 50);

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_set_config_reinit(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_config new_cfg;
	struct pcap_buf_config read_cfg;
	int err;

	printf("test_set_config_reinit... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	/* Change memory size - should trigger reinit */
	new_cfg = cfg;
	new_cfg.max_memory_bytes = 2 * 1024 * 1024;  /* 2MB */

	err = pcap_buf_set_config(&new_cfg);
	assert(err == 0);

	/* Verify new memory size */
	err = pcap_buf_get_config(&read_cfg);
	assert(err == 0);
	assert(read_cfg.max_memory_bytes == 2 * 1024 * 1024);

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

/* A client sends the same pcap_config on each connect: it must not empty
 * the buffer. (Here the size isn't limited by free memory; when it is, the
 * request is still what's compared.) */
int test_set_config_same_size_keeps_packets(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_stats stats;
	struct pcap_pkthdr hdr = make_pkthdr(100, time(NULL), 0);
	uint8_t *data = make_packet_data(100);

	printf("test_set_config_same_size_keeps_packets... ");
	assert(data);
	assert(pcap_buf_init(&cfg) == 0);
	assert(pcap_buf_enable() == 0);
	assert(pcap_buf_store_packet(&hdr, data) == 0);

	assert(pcap_buf_set_config(&cfg) == 0);
	assert(pcap_buf_get_stats(&stats) == 0);
	assert(stats.total_packets == 1);

	pcap_buf_destroy();
	free(data);
	printf("OK\n");
	return 0;
}

/* The trigger window must fit in the rolling window, which can't be empty */
int test_reject_invalid_window(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_config bad;
	struct pcap_buf_config read_cfg;

	printf("test_reject_invalid_window... ");

	bad = cfg;
	bad.duration_sec = 0;
	assert(pcap_buf_init(&bad) == -1);
	bad = cfg;
	bad.pre_trigger_sec = cfg.duration_sec + 1;
	assert(pcap_buf_init(&bad) == -1);

	assert(pcap_buf_init(&cfg) == 0);
	bad = cfg;
	bad.duration_sec = 0;
	assert(pcap_buf_set_config(&bad) == -1);
	bad = cfg;
	bad.pre_trigger_sec = cfg.duration_sec + 1;
	assert(pcap_buf_set_config(&bad) == -1);

	/* Rejected changes leave the config alone */
	assert(pcap_buf_get_config(&read_cfg) == 0);
	assert(read_cfg.duration_sec == cfg.duration_sec);
	assert(read_cfg.pre_trigger_sec == cfg.pre_trigger_sec);

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

/*
 * Buffer Operations Tests
 */

int test_clear(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_stats stats;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	int err;

	printf("test_clear... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	/* Store some packets */
	data = make_packet_data(100);
	assert(data);

	hdr = make_pkthdr(100, time(NULL), 0);
	pcap_buf_store_packet(&hdr, data);
	pcap_buf_store_packet(&hdr, data);
	pcap_buf_store_packet(&hdr, data);

	/* Verify packets stored */
	err = pcap_buf_get_stats(&stats);
	assert(err == 0);
	assert(stats.total_packets == 3);

	/* Clear */
	pcap_buf_reset(DLT_EN10MB);

	/* Verify cleared */
	err = pcap_buf_get_stats(&stats);
	assert(err == 0);
	assert(stats.total_packets == 0);
	assert(stats.total_bytes == 0);

	/* State should still be recording */
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_RECORDING);

	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_datalink_set(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_config read_cfg;
	int err;

	printf("test_datalink_set... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	/* Set different datalink type */
	pcap_buf_reset(DLT_LINUX_SLL);

	err = pcap_buf_get_config(&read_cfg);
	assert(err == 0);
	assert(read_cfg.datalink_type == DLT_LINUX_SLL);

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

/*
 * Error Handling Tests
 */

int test_null_params(void)
{
	struct pcap_buf_config cfg = test_config();
	int err;

	printf("test_null_params... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	/* Get config with NULL should fail */
	err = pcap_buf_get_config(NULL);
	assert(err == -1);

	/* Get stats with NULL should fail */
	err = pcap_buf_get_stats(NULL);
	assert(err == -1);

	/* Set config with NULL should fail */
	err = pcap_buf_set_config(NULL);
	assert(err == -1);

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_ensure_directory(void)
{
	struct stat st;
	int err;

	printf("test_ensure_directory... ");

	/* Ensure directory exists */
	err = pcap_buf_ensure_directory();
	assert(err == 0);

	/* Verify directory exists */
	assert(stat(pcap_buf_dir(), &st) == 0);
	assert(S_ISDIR(st.st_mode));

	/* Calling again should be idempotent */
	err = pcap_buf_ensure_directory();
	assert(err == 0);

	/* Private, and held locked against systemd-tmpfiles' aging */
	assert((st.st_mode & 0777) == 0700);
	int fd = open(pcap_buf_dir(), O_RDONLY | O_DIRECTORY);
	assert(fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == -1 &&
	       errno == EWOULDBLOCK);
	close(fd);

	/* Made readable by others: replaced, served from the same place */
	char old[PATH_MAX], served[64];
	snprintf(old, sizeof(old), "%s", pcap_buf_dir());
	snprintf(served, sizeof(served), "%s", pcap_buf_serve_dir());
	assert(chmod(old, 0755) == 0);
	char sub[PATH_MAX + 8];
	snprintf(sub, sizeof(sub), "%s/planted", old);
	assert(mkdir(sub, 0700) == 0);
	assert(pcap_buf_ensure_directory() == 0);
	assert(strcmp(old, pcap_buf_dir()) != 0);
	assert(strcmp(served, pcap_buf_serve_dir()) == 0);
	assert(stat(served, &st) == 0 && (st.st_mode & 0777) == 0700);
	assert(lstat(old, &st) == -1 && errno == ENOENT);

	printf("OK\n");
	return 0;
}

/*
 * Pre-trigger Window Tests
 */

int test_pre_trigger_window(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_trigger_result result;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	pcap_t *pd;
	char errbuf[PCAP_ERRBUF_SIZE];
	int packet_count = 0;
	int err;
	time_t now = time(NULL);

	printf("test_pre_trigger_window... ");

	cfg.duration_sec = 30;
	cfg.pre_trigger_sec = 5;   /* Only keep 5 seconds before trigger */
	cfg.post_trigger_sec = 0;  /* No post-trigger */

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	data = make_packet_data(64);
	assert(data);

	/* Store packets at different times:
	 * - 10 seconds ago (outside window, should be excluded)
	 * - 3 seconds ago (inside window, should be included)
	 * - now (inside window, should be included)
	 */
	hdr = make_pkthdr(64, now - 10, 0);
	pcap_buf_store_packet(&hdr, data);

	hdr = make_pkthdr(64, now - 3, 0);
	pcap_buf_store_packet(&hdr, data);

	hdr = make_pkthdr(64, now, 0);
	pcap_buf_store_packet(&hdr, data);

	err = pcap_buf_trigger("Pre-trigger test");
	assert(err == 0);

	err = pcap_buf_write_file(&result);
	assert(err == 0);

	/* Open and count packets in file */
	pd = pcap_open_offline(result.filepath, errbuf);
	assert(pd != NULL);

	const u_char *pkt_data;
	struct pcap_pkthdr *pkt_hdr;
	while (pcap_next_ex(pd, &pkt_hdr, &pkt_data) == 1) {
		packet_count++;
	}
	pcap_close(pd);

	/* Should have 2 packets (the ones within pre_trigger_sec window) */
	assert(packet_count == 2);

	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_trigger_while_triggered(void)
{
	struct pcap_buf_config cfg = test_config();
	int err;

	printf("test_trigger_while_triggered... ");

	cfg.post_trigger_sec = 10;  /* Long post-trigger window */

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	/* First trigger */
	err = pcap_buf_trigger("First trigger");
	assert(err == 0);
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_TRIGGERED);

	/* Second trigger while still triggered should fail */
	err = pcap_buf_trigger("Second trigger");
	assert(err == -1);

	/* State should still be triggered */
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_TRIGGERED);

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_write_without_trigger(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_trigger_result result;
	int err;

	printf("test_write_without_trigger... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	/* Try to write without triggering first */
	err = pcap_buf_write_file(&result);
	assert(err == -1);  /* Should fail */
	assert(result.success == 0);

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_store_null_data(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_stats stats;
	struct pcap_pkthdr hdr;
	int err;

	printf("test_store_null_data... ");

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	/* Try to store with NULL data pointer (non-zero length) */
	hdr = make_pkthdr(100, time(NULL), 0);
	err = pcap_buf_store_packet(&hdr, NULL);
	assert(err == -1);  /* Should fail */

	/* Should handle gracefully - no crash, no packet stored */
	err = pcap_buf_get_stats(&stats);
	assert(err == 0);
	assert(stats.total_packets == 0);

	/* NULL header should also be rejected */
	uint8_t dummy = 0;
	err = pcap_buf_store_packet(NULL, &dummy);
	assert(err == -1);

	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_sequential_captures(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_trigger_result result1, result2;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	int err;

	printf("test_sequential_captures... ");

	cfg.post_trigger_sec = 0;

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	data = make_packet_data(64);
	assert(data);

	/* First capture cycle - use current time for timestamps */
	hdr = make_pkthdr(64, time(NULL), 0);
	pcap_buf_store_packet(&hdr, data);
	pcap_buf_store_packet(&hdr, data);
	pcap_buf_store_packet(&hdr, data);

	err = pcap_buf_trigger("First capture");
	assert(err == 0);

	err = pcap_buf_write_file(&result1);
	assert(err == 0);
	assert(result1.packet_count == 3);

	/* Clear buffer for fresh second capture */
	pcap_buf_reset(DLT_EN10MB);

	/* After write_file, state returns to RECORDING automatically */
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_RECORDING);

	/* Wait a bit to ensure different filename timestamp */
	sleep(1);

	/* Second capture - use fresh current time for timestamps */
	hdr = make_pkthdr(64, time(NULL), 0);
	pcap_buf_store_packet(&hdr, data);
	pcap_buf_store_packet(&hdr, data);

	err = pcap_buf_trigger("Second capture");
	assert(err == 0);

	err = pcap_buf_write_file(&result2);
	assert(err == 0);
	assert(result2.packet_count == 2);

	/* Files should be different (different timestamps in filename) */
	assert(strcmp(result1.filepath, result2.filepath) != 0);

	/* Cleanup */
	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_pcap_datalink_in_file(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_trigger_result result;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	pcap_t *pd;
	char errbuf[PCAP_ERRBUF_SIZE];
	int err;
	time_t now = time(NULL);

	printf("test_pcap_datalink_in_file... ");

	cfg.post_trigger_sec = 0;
	cfg.datalink_type = DLT_LINUX_SLL;  /* Use non-default datalink */

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	data = make_packet_data(64);
	assert(data);

	hdr = make_pkthdr(64, now, 0);
	pcap_buf_store_packet(&hdr, data);

	err = pcap_buf_trigger("Datalink test");
	assert(err == 0);

	err = pcap_buf_write_file(&result);
	assert(err == 0);

	/* Open file and verify datalink type */
	pd = pcap_open_offline(result.filepath, errbuf);
	assert(pd != NULL);
	assert(pcap_datalink(pd) == DLT_LINUX_SLL);
	pcap_close(pd);

	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_store_during_triggered(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_trigger_result result;
	struct pcap_pkthdr hdr;
	uint8_t *data;
	pcap_t *pd;
	char errbuf[PCAP_ERRBUF_SIZE];
	int packet_count = 0;
	int err;
	time_t now = time(NULL);

	printf("test_store_during_triggered... ");

	cfg.post_trigger_sec = 2;  /* 2 second post-trigger window */

	err = pcap_buf_init(&cfg);
	assert(err == 0);

	err = pcap_buf_enable();
	assert(err == 0);

	data = make_packet_data(64);
	assert(data);

	/* Store pre-trigger packet */
	hdr = make_pkthdr(64, now, 0);
	pcap_buf_store_packet(&hdr, data);

	err = pcap_buf_trigger("Post-trigger store test");
	assert(err == 0);

	/* Store packets during post-trigger window */
	hdr = make_pkthdr(64, now + 1, 0);
	pcap_buf_store_packet(&hdr, data);

	/* Wait for post-trigger to complete */
	sleep(3);

	assert(pcap_buf_post_trigger_complete() == 1);

	err = pcap_buf_write_file(&result);
	assert(err == 0);

	/* Open and count packets - should include both pre and post trigger packets */
	pd = pcap_open_offline(result.filepath, errbuf);
	assert(pd != NULL);

	const u_char *pkt_data;
	struct pcap_pkthdr *pkt_hdr;
	while (pcap_next_ex(pd, &pkt_hdr, &pkt_data) == 1) {
		packet_count++;
	}
	pcap_close(pd);

	/* Should have at least the pre-trigger packet */
	assert(packet_count >= 1);

	free(data);
	pcap_buf_destroy();

	printf("OK\n");
	return 0;
}

int test_ops_before_init(void)
{
	struct pcap_buf_config cfg;
	struct pcap_buf_stats stats;
	int err;

	printf("test_ops_before_init... ");

	/* Make sure not initialized */
	pcap_buf_destroy();

	/* Operations should fail gracefully */
	err = pcap_buf_enable();
	assert(err == -1);

	err = pcap_buf_disable();
	assert(err == -1);

	err = pcap_buf_get_config(&cfg);
	assert(err == -1);

	err = pcap_buf_get_stats(&stats);
	assert(err == -1);

	err = pcap_buf_trigger("test");
	assert(err == -1);

	/* State should be disabled */
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_DISABLED);

	printf("OK\n");
	return 0;
}

/*
 * Main
 */

/*
 * Data pool tests: packet bytes written to the pcap must be the bytes that
 * were stored, however the pool wraps or empties.
 */

/*
 * small_config()'s data pool: what alloc_storage() in pcap_buffer.c leaves
 * after the entry array (max/64 entries; 64 KB is above the 1000 minimum).
 */
static uint32_t small_config_pool_size(void)
{
	const uint32_t mem = small_config().max_memory_bytes;
	return mem - (mem / 64) * sizeof(struct pcap_buf_entry);
}

/* Store a packet of len bytes, all set to tag, stamped sec/usec */
static int store_tagged(uint32_t len, uint8_t tag, time_t sec, suseconds_t usec)
{
	struct pcap_pkthdr hdr = make_pkthdr(len, sec, usec);
	uint8_t *data = malloc(len);
	int err;

	assert(data);
	memset(data, tag, len);
	err = pcap_buf_store_packet(&hdr, data);
	free(data);
	return err;
}

/*
 * Trigger, write the file and check that every packet in it carries the tag
 * its usec timestamp says it should, at the length tag_len() gives.
 * Returns the number of packets in the file.
 */
static int write_and_check_tags(uint32_t (*tag_len)(uint32_t))
{
	struct pcap_buf_trigger_result result;
	char errbuf[PCAP_ERRBUF_SIZE];
	struct pcap_pkthdr *pkt_hdr;
	const u_char *pkt_data;
	pcap_t *pd;
	int n = 0;

	assert(pcap_buf_trigger("tag check") == 0);
	assert(pcap_buf_write_file(&result) == 0);

	pd = pcap_open_offline(result.filepath, errbuf);
	assert(pd != NULL);
	while (pcap_next_ex(pd, &pkt_hdr, &pkt_data) == 1) {
		uint32_t seq = pkt_hdr->ts.tv_usec;

		assert(pkt_hdr->caplen == tag_len(seq));
		for (uint32_t b = 0; b < pkt_hdr->caplen; b++) {
			if (pkt_data[b] != (uint8_t)seq) {
				fprintf(stderr, "\npacket %u byte %u: 0x%02x, "
				        "want 0x%02x\n", seq, b, pkt_data[b],
				        (uint8_t)seq);
				assert(0);
			}
		}
		n++;
	}
	pcap_close(pd);
	return n;
}

static uint32_t varied_len(uint32_t seq)
{
	return 60 + (seq * 37) % 1400;
}

int test_wrap_keeps_packet_data(void)
{
	struct pcap_buf_config cfg = small_config();
	struct pcap_buf_stats stats;
	time_t now = a_second_ago();
	int n;

	printf("test_wrap_keeps_packet_data... ");

	cfg.post_trigger_sec = 0;
	assert(pcap_buf_init(&cfg) == 0);
	assert(pcap_buf_enable() == 0);

	/* Several times the pool, in mixed sizes, so it wraps repeatedly */
	for (uint32_t seq = 0; seq < 300; seq++)
		assert(store_tagged(varied_len(seq), (uint8_t)seq, now, seq) == 0);

	assert(pcap_buf_get_stats(&stats) == 0);
	n = write_and_check_tags(varied_len);
	assert(n == (int)stats.total_packets);
	assert(n > 10);

	pcap_buf_destroy();
	printf("OK\n");
	return 0;
}

/* The packet after the gap; the ones before it are GAP_PKT_LEN long */
#define GAP_SEQ 1000
#define GAP_PKT_LEN 1000

static uint32_t gap_len(uint32_t seq)
{
	return seq == GAP_SEQ ? small_config_pool_size() * 3 / 4 : GAP_PKT_LEN;
}

int test_store_after_idle_gap(void)
{
	struct pcap_buf_config cfg = small_config();
	const uint32_t pool = small_config_pool_size();
	struct pcap_buf_stats stats;
	time_t then = a_second_ago() - 2 * cfg.duration_sec;

	printf("test_store_after_idle_gap... ");

	cfg.post_trigger_sec = 0;
	assert(pcap_buf_init(&cfg) == 0);
	assert(pcap_buf_enable() == 0);

	/* Fill half the pool, then go quiet for longer than duration_sec */
	for (uint32_t seq = 0; seq < pool / 2 / GAP_PKT_LEN; seq++)
		assert(store_tagged(GAP_PKT_LEN, (uint8_t)seq, then, seq) == 0);

	/*
	 * Every packet above has expired: this one empties the buffer and
	 * is bigger than the space left after the old write position.
	 */
	assert(store_tagged(gap_len(GAP_SEQ), (uint8_t)GAP_SEQ,
	                    then + 2 * cfg.duration_sec, GAP_SEQ) == 0);

	assert(pcap_buf_get_stats(&stats) == 0);
	assert(stats.total_packets == 1);
	assert(stats.oldest_ts_sec == stats.newest_ts_sec);
	assert(write_and_check_tags(gap_len) == 1);

	pcap_buf_destroy();
	printf("OK\n");
	return 0;
}

static atomic_int storing;

static void *store_loop(void *arg)
{
	time_t now = time(NULL);

	(void)arg;
	for (uint32_t seq = 0; storing; seq = (seq + 1) % 1000000)
		store_tagged(1500, (uint8_t)seq, now, seq);
	return NULL;
}

/*
 * The capture thread keeps storing while a client changes the memory size
 * and writes captures.
 */
int test_resize_while_storing(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_trigger_result result;
	struct pcap_buf_stats stats;
	pthread_t t;

	printf("test_resize_while_storing... ");

	assert(pcap_buf_init(&cfg) == 0);
	assert(pcap_buf_enable() == 0);

	storing = 1;
	assert(pthread_create(&t, NULL, store_loop, NULL) == 0);
	for (int i = 0; i < 200; i++) {
		cfg.max_memory_bytes = (i % 2 ? 2 : 1) * 1024 * 1024;
		assert(pcap_buf_set_config(&cfg) == 0);
		assert(pcap_buf_get_stats(&stats) == 0);
		usleep(500);
		if (i % 20 == 0) {
			assert(pcap_buf_trigger("concurrent") == 0);
			assert(pcap_buf_write_file(&result) == 0);
		}
	}
	storing = 0;
	pthread_join(t, NULL);

	/* Resizing keeps recording, into a usable buffer */
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_RECORDING);
	assert(store_tagged(100, 0, time(NULL), 0) == 0);
	assert(pcap_buf_get_stats(&stats) == 0);
	assert(stats.total_packets > 0);

	pcap_buf_destroy();
	printf("OK\n");
	return 0;
}

/*
 * A /tmp cleaner deletes the directory and someone puts a symlink to their
 * own directory at its name: a new directory replaces it, served from the
 * same place, captures go there, and clean-up doesn't follow the link.
 */
int test_deleted_directory(void)
{
	char dir[PATH_MAX], victim[] = "/tmp/jt-test-victim-XXXXXX";
	char cmd[2 * PATH_MAX], file[PATH_MAX + 8], served[64];
	struct stat st;

	printf("test_deleted_directory... ");

	assert(pcap_buf_ensure_directory() == 0);
	snprintf(dir, sizeof(dir), "%s", pcap_buf_dir());
	snprintf(served, sizeof(served), "%s", pcap_buf_serve_dir());
	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
	assert(system(cmd) == 0);
	assert(mkdtemp(victim));
	snprintf(file, sizeof(file), "%s/keep", victim);
	assert(close(open(file, O_CREAT | O_WRONLY, 0600)) == 0);
	assert(symlink(victim, dir) == 0);

	assert(pcap_buf_ensure_directory() == 0);
	assert(strcmp(dir, pcap_buf_dir()) != 0);
	assert(strcmp(served, pcap_buf_serve_dir()) == 0);
	assert(lstat(pcap_buf_dir(), &st) == 0 && S_ISDIR(st.st_mode));
	pcap_buf_remove_directory();
	assert(stat(file, &st) == 0);
	assert(lstat(dir, &st) == 0 && S_ISLNK(st.st_mode));

	unlink(dir);
	unlink(file);
	rmdir(victim);
	printf("OK\n");
	return 0;
}

/* Start a buffer that writes a capture as soon as it is triggered */
static void start_capturing(struct pcap_buf_config *cfg)
{
	cfg->post_trigger_sec = 0;
	assert(pcap_buf_init(cfg) == 0);
	assert(pcap_buf_enable() == 0);
}

static void store_packets(uint32_t n, uint8_t *data)
{
	for (uint32_t i = 0; i < n; i++) {
		struct pcap_pkthdr hdr = make_pkthdr(1000, time(NULL), 0);

		assert(pcap_buf_store_packet(&hdr, data) == 0);
	}
}

/* Store a packet, trigger and write; the result is the capture written */
static int capture_one(struct pcap_buf_trigger_result *result, uint8_t *data)
{
	store_packets(1, data);
	assert(pcap_buf_trigger("test") == 0);
	return pcap_buf_write_file(result);
}

static int count_files(const char *dir)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	int n = 0;

	assert(d);
	while ((e = readdir(d)))
		n += e->d_name[0] != '.';
	closedir(d);
	return n;
}

/* The tests leave their captures for the buffer to delete, as it does in
 * the server, so the directory may already hold some */
int test_prune_captures(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_trigger_result results[PCAP_BUF_KEEP_CAPTURES + 2];
	const int n = sizeof(results) / sizeof(results[0]);
	uint8_t *data = make_packet_data(1000);

	printf("test_prune_captures... ");
	assert(data);
	start_capturing(&cfg);

	for (int i = 0; i < n; i++)
		assert(capture_one(&results[i], data) == 0);

	/* Only the newest are left, and no name was used twice */
	assert(count_files(pcap_buf_dir()) == PCAP_BUF_KEEP_CAPTURES);
	for (int i = 0; i < n; i++) {
		assert((access(results[i].filepath, F_OK) == 0) ==
		       (i >= n - PCAP_BUF_KEEP_CAPTURES));
		for (int j = 0; j < i; j++)
			assert(strcmp(results[i].filepath, results[j].filepath));
	}

	free(data);
	pcap_buf_destroy();
	printf("OK\n");
	return 0;
}

/* Captures may take up at most a buffer's worth between them, besides the
 * newest and the one being written */
int test_prune_by_size(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_trigger_result result;
	uint8_t *data = make_packet_data(1000);

	printf("test_prune_by_size... ");
	assert(data);
	start_capturing(&cfg);

	/* Captures of a full buffer: two take up more than a buffer's worth */
	for (int i = 0; i < 3; i++) {
		store_packets(cfg.max_memory_bytes / 1000, data);
		assert(capture_one(&result, data) == 0);
		assert(result.file_size * 2 > cfg.max_memory_bytes);
	}
	assert(count_files(pcap_buf_dir()) == 2);

	free(data);
	pcap_buf_destroy();
	printf("OK\n");
	return 0;
}

/* A capture that can't be written in full (here, past a file size limit,
 * like a full disk) fails, and leaves no file behind */
int test_write_error(void)
{
	struct pcap_buf_config cfg = test_config();
	struct pcap_buf_trigger_result result;
	struct rlimit old, small = { .rlim_cur = 2000 };
	uint8_t *data = make_packet_data(1000);

	printf("test_write_error... ");
	assert(data);
	start_capturing(&cfg);
	store_packets(10, data);

	assert(getrlimit(RLIMIT_FSIZE, &old) == 0);
	small.rlim_max = old.rlim_max;
	signal(SIGXFSZ, SIG_IGN);
	assert(setrlimit(RLIMIT_FSIZE, &small) == 0);
	assert(capture_one(&result, data) == -1);
	assert(setrlimit(RLIMIT_FSIZE, &old) == 0);
	signal(SIGXFSZ, SIG_DFL);

	assert(!result.success);
	assert(access(result.filepath, F_OK) == -1 && errno == ENOENT);
	assert(pcap_buf_get_state() == PCAP_BUF_STATE_RECORDING);

	/* and the next one works: the 10 packets, the failed capture's and
	 * its own */
	assert(capture_one(&result, data) == 0);
	assert(result.packet_count == 12);

	free(data);
	pcap_buf_destroy();
	printf("OK\n");
	return 0;
}

/*
 * Directories a jt-server that died left in $TMPDIR are removed when the
 * next one makes its own; a running one's, other users' and anything that
 * isn't one are left alone.
 */
int test_stale_directories(void)
{
	char base[] = "/tmp/jt-test-base-XXXXXX";
	char victim[] = "/tmp/jt-test-victim-XXXXXX";
	char p[PATH_MAX], cmd[PATH_MAX + 16];
	const char *keep[] = { "jittertrap-locked", "jittertrap-public",
	                       "other-dir-000000", "jittertrap-linkdd",
	                       "jittertrap-notour/notes.txt" };
	struct stat st;
	int held;

	printf("test_stale_directories... ");

	pcap_buf_remove_directory();
	assert(mkdtemp(base) && mkdtemp(victim));
	assert(setenv("TMPDIR", base, 1) == 0);

	/* Dead: with a capture in it */
	snprintf(p, sizeof(p), "%s/jittertrap-dead00", base);
	assert(mkdir(p, 0700) == 0);
	snprintf(p, sizeof(p), "%s/jittertrap-dead00/capture_1-1.pcap", base);
	assert(close(open(p, O_CREAT | O_WRONLY, 0600)) == 0);
	/* Running: locked as make_dir locks it */
	snprintf(p, sizeof(p), "%s/%s", base, keep[0]);
	assert(mkdir(p, 0700) == 0);
	held = open(p, O_RDONLY | O_DIRECTORY);
	assert(held >= 0 && flock(held, LOCK_SH) == 0);
	/* Not private, so not ours (chmod: the umask may be 077) */
	snprintf(p, sizeof(p), "%s/%s", base, keep[1]);
	assert(mkdir(p, 0755) == 0 && chmod(p, 0755) == 0);
	/* Not a capture directory */
	snprintf(p, sizeof(p), "%s/%s", base, keep[2]);
	assert(mkdir(p, 0700) == 0);
	/* Someone else's, with the same kind of name: only captures go */
	snprintf(p, sizeof(p), "%s/jittertrap-notour", base);
	assert(mkdir(p, 0700) == 0);
	snprintf(p, sizeof(p), "%s/jittertrap-notour/notes.txt", base);
	assert(close(open(p, O_CREAT | O_WRONLY, 0600)) == 0);
	/* A link to someone else's directory */
	snprintf(p, sizeof(p), "%s/%s", base, keep[3]);
	assert(symlink(victim, p) == 0);
	snprintf(p, sizeof(p), "%s/keep", victim);
	assert(close(open(p, O_CREAT | O_WRONLY, 0600)) == 0);

	assert(pcap_buf_ensure_directory() == 0);
	assert(strncmp(pcap_buf_dir(), base, strlen(base)) == 0);
	snprintf(p, sizeof(p), "%s/jittertrap-dead00", base);
	assert(lstat(p, &st) == -1 && errno == ENOENT);
	for (size_t i = 0; i < sizeof(keep) / sizeof(keep[0]); i++) {
		snprintf(p, sizeof(p), "%s/%s", base, keep[i]);
		assert(lstat(p, &st) == 0);
	}
	snprintf(p, sizeof(p), "%s/keep", victim);
	assert(stat(p, &st) == 0);

	pcap_buf_remove_directory();
	close(held);
	assert(unsetenv("TMPDIR") == 0);
	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", base);
	assert(system(cmd) == 0);
	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", victim);
	assert(system(cmd) == 0);
	assert(pcap_buf_ensure_directory() == 0);
	printf("OK\n");
	return 0;
}

int main(void)
{
	printf("=== pcap_buffer comprehensive tests ===\n\n");
	assert(pcap_buf_ensure_directory() == 0);

	/* Basic lifecycle */
	assert(0 == test_init_destroy());
	assert(0 == test_init_with_config());
	assert(0 == test_limit_memory());
	assert(0 == test_double_init());
	assert(0 == test_destroy_without_init());

	/* State transitions */
	assert(0 == test_enable_disable());
	assert(0 == test_enable_when_disabled());
	assert(0 == test_disable_when_recording());
	assert(0 == test_store_when_disabled());

	/* Packet storage */
	assert(0 == test_store_single_packet());
	assert(0 == test_store_multiple_packets());
	assert(0 == test_store_large_packet());
	assert(0 == test_store_zero_length());

	/* Memory limits */
	assert(0 == test_buffer_overflow());
	assert(0 == test_memory_near_limit());
	assert(0 == test_packet_too_large());

	/* Time-based behavior */
	assert(0 == test_time_expiration());
	assert(0 == test_timestamps_tracked());
	assert(0 == test_buffer_percent());

	/* Trigger and file writing */
	assert(0 == test_trigger_immediate());
	assert(0 == test_trigger_state_change());
	assert(0 == test_trigger_when_not_recording());
	assert(0 == test_write_file());
	assert(0 == test_write_file_contents());
	assert(0 == test_post_trigger_complete());

	/* Configuration */
	assert(0 == test_get_stats());
	assert(0 == test_get_set_config());
	assert(0 == test_set_config_same_size_keeps_packets());
	assert(0 == test_set_config_reinit());
	assert(0 == test_reject_invalid_window());

	/* Buffer operations */
	assert(0 == test_clear());
	assert(0 == test_datalink_set());

	/* Error handling */
	assert(0 == test_null_params());
	assert(0 == test_ops_before_init());

	/* Directory and path handling */
	assert(0 == test_ensure_directory());
	assert(0 == test_stale_directories());

	/* Pre-trigger window and edge cases */
	assert(0 == test_pre_trigger_window());
	assert(0 == test_trigger_while_triggered());
	assert(0 == test_write_without_trigger());
	assert(0 == test_store_null_data());
	assert(0 == test_sequential_captures());
	assert(0 == test_pcap_datalink_in_file());
	assert(0 == test_store_during_triggered());

	/* Data pool */
	assert(0 == test_wrap_keeps_packet_data());
	assert(0 == test_store_after_idle_gap());
	assert(0 == test_resize_while_storing());

	assert(0 == test_prune_captures());
	assert(0 == test_prune_by_size());
	assert(0 == test_write_error());
	assert(0 == test_deleted_directory());
	printf("\n=== All pcap_buffer tests passed ===\n");
	return 0;
}
