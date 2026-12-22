#include <stdio.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <jansson.h>

#include "jt_message_types.h"
#include "jt_messages.h"

#include "jt_msg_stats.h"
#include "jt_msg_list_ifaces.h"
#include "jt_msg_select_iface.h"
#include "jt_msg_netem_params.h"
#include "jt_msg_sample_period.h"
#include "jt_msg_set_netem.h"
#include "jt_ws_compress.h"
#include "jt_msg_toptalk.h"

/*
 * Is every value in `want` present, and equal, in `got`? Objects are
 * compared key by key (extra keys in `got`, e.g. defaults the packer adds,
 * are fine); arrays element by element; anything else with json_equal.
 * Reports the first mismatch, prefixed by its path.
 */
static int json_subset(const json_t *want, const json_t *got, const char *path)
{
	char sub[256];

	if (strcmp(path, "stats.p.t") == 0)
		return 0;	/* jt_stats_packer stamps the send time */

	if (json_is_object(want)) {
		const char *key;
		json_t *val;
		if (!json_is_object(got)) {
			fprintf(stderr, "error: %s: expected an object\n", path);
			return -1;
		}
		json_object_foreach((json_t *)want, key, val) {
			snprintf(sub, sizeof(sub), "%s.%s", path, key);
			if (json_subset(val, json_object_get(got, key), sub))
				return -1;
		}
		return 0;
	}
	if (json_is_array(want)) {
		size_t i;
		json_t *val;
		if (!json_is_array(got) || json_array_size(got) != json_array_size(want)) {
			fprintf(stderr, "error: %s: array length differs\n", path);
			return -1;
		}
		json_array_foreach((json_t *)want, i, val) {
			snprintf(sub, sizeof(sub), "%s[%zu]", path, i);
			if (json_subset(val, json_array_get(got, i), sub))
				return -1;
		}
		return 0;
	}
	if (!got || !json_equal(want, got)) {
		char *w = json_dumps(want, JSON_ENCODE_ANY);
		char *g = got ? json_dumps(got, JSON_ENCODE_ANY) : NULL;
		fprintf(stderr, "error: %s: sent %s, got back %s\n", path, w, g ? g : "(missing)");
		free(w);
		free(g);
		return -1;
	}
	return 0;
}

static int test_unpack_pack_unpack(int msg_id)
{
	json_error_t err;
	json_t *token;
	void *data;
	const struct jt_msg_type *msg_type;
	int error;

	msg_type = &jt_messages[msg_id];
	assert(msg_type);
	assert(msg_type->type);

	const char *test_msg = msg_type->get_test_msg();
	printf("key : %s\n", msg_type->key);
	printf("testing message: \n\t%s\n", test_msg);

	/* load it */
	token = json_loads(test_msg, 0, &err);

	if (!token) {
		fprintf(stderr, "error: on line %d: %s\n", err.line, err.text);
		return -1;
	}

	/* unpack string to struct */
	error = msg_type->to_struct(token, &data);
	json_decref(token);

	if (error) {
		fprintf(stderr, "error: unpacking string to struct failed\n");
		return -1;
	}

	/* re-pack struct to json string */
	char *s;
	error = msg_type->to_json_string(data, &s);
	msg_type->free(data);
	if (error) {
		fprintf(stderr, "error: packing struct into string failed\n");
		free(s);
		return -1;
	}
	printf("json_str: %s\n", s);


	/* load it a second time */
	token = json_loads(s, 0, &err);
	free(s);

	if (!token) {
		fprintf(stderr, "error on second load: %s\n", err.text);
		return -1;
	}

	/* every field we sent must survive the round trip unchanged */
	json_t *want = json_loads(test_msg, 0, NULL);
	error = json_subset(want, token, msg_type->key);
	json_decref(want);
	if (error) {
		json_decref(token);
		return -1;
	}
	error = jt_msg_match_type(token, msg_id);
	if (error) {
		fprintf(stderr, "error: message type doesn't match!\n");
		return -1;
	}

	/* unpack string a second time */
	error = msg_type->to_struct(token, &data);
	json_decref(token);
	if (error) {
		fprintf(stderr, "error: second unpacking string to struct failed\n");
		return -1;
	}
	msg_type->free(data);

	printf("\n%s message load->unpack->pack->load->unpack OK.\n\n\n",
	       msg_type->key);
	return 0;
}

static int test_messages(const int *msg_type_arr)
{
	const int *msg_type_idx = msg_type_arr;

	for (msg_type_idx = msg_type_arr; *msg_type_idx != JT_MSG_END;
	     msg_type_idx++) {
		if (0 != test_unpack_pack_unpack(*msg_type_idx)) {
			return -1;
		}
	}
	return 0;
}

int test_c2s_messages(void) { return test_messages(&jt_msg_types_c2s[0]); }

int test_s2c_messages(void) { return test_messages(&jt_msg_types_s2c[0]); }

/* A toptalk message with n copies of the test message's first flow */
static int unpack_flows(int n)
{
	const struct jt_msg_type *t = &jt_messages[JT_MSG_TOPTALK_V1];
	json_t *root = json_loads(t->get_test_msg(), 0, NULL);
	json_t *flows = json_object_get(json_object_get(root, "p"), "flows");
	json_t *flow = json_deep_copy(json_array_get(flows, 0));
	void *data;
	int err;

	assert(flow);
	json_array_clear(flows);
	for (int i = 0; i < n; i++)
		json_array_append(flows, flow);
	err = t->to_struct(root, &data);
	if (!err)
		t->free(data);
	json_decref(flow);
	json_decref(root);
	return err;
}

/* Malformed toptalk messages are refused, not asserted on */
static void test_toptalk_malformed(void)
{
	const char *bad[] = {
		"{\"msg\":\"toptalk\"}",
		"{\"msg\":\"toptalk\",\"p\":[]}",
		"{\"msg\":\"toptalk\",\"p\":{\"tflows\":1,\"tbytes\":1,"
		"\"tpackets\":1,\"interval_ns\":1}}",
	};

	for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		json_t *root = json_loads(bad[i], 0, NULL);
		void *data;

		assert(root);
		assert(jt_messages[JT_MSG_TOPTALK_V1].to_struct(root, &data) != 0);
		json_decref(root);
	}
}

/* Flows beyond MAX_FLOWS are left out, not written past the end */
static void test_toptalk_max_flows(void)
{
	assert(unpack_flows(MAX_FLOWS) == 0);
	assert(unpack_flows(MAX_FLOWS + 10) == 0);
}

/* The biggest multicast message there can be must fit in one to a client */
static void test_mcast_max_size(void)
{
	static struct jt_msg_mcast m;
	const char *addr = "255.255.255.255";
	char *s;

	m.total_groups = INT_MAX;
	m.time_ms = m.since_ms = INT64_MAX;
	m.rare_gap_s = m.lifetime_s = 99999;
	m.num_queriers = JT_MCAST_MAX_QUERIERS;
	m.num_groups = JT_MCAST_MAX_GROUPS;
	m.num_members = JT_MCAST_MAX_MEMBERS;
	m.num_senders = JT_MCAST_MAX_SENDERS;
	for (int i = 0; i < JT_MCAST_MAX_QUERIERS; i++) {
		m.queriers[i] = (struct jt_mcast_querier){
			.version = 3, .interval_s = 31744, .seen_gap_s = 99999 };
		strcpy(m.queriers[i].addr, addr);
	}
	for (int i = 0; i < JT_MCAST_MAX_GROUPS; i++) {
		m.groups[i].total_members = m.groups[i].total_senders = 999;
		m.groups[i].overdue = 999;
		m.groups[i].ran_out_s = 99999;
		m.groups[i].packets = m.groups[i].bytes = INT64_MAX;
		strcpy(m.groups[i].addr, addr);
	}
	m.groups[0].num_members = JT_MCAST_MAX_MEMBERS;
	m.groups[0].num_senders = JT_MCAST_MAX_SENDERS;
	for (int i = 0; i < JT_MCAST_MAX_MEMBERS; i++) {
		m.members[i].version = 3;
		m.members[i].left_s = 3600;
		m.members[i].num_sources = JT_MCAST_MAX_SOURCES;
		strcpy(m.members[i].addr, addr);
		for (int k = 0; k < JT_MCAST_MAX_SOURCES; k++)
			strcpy(m.members[i].sources[k], addr);
	}
	for (int i = 0; i < JT_MCAST_MAX_SENDERS; i++) {
		m.senders[i].packets = m.senders[i].bytes = INT64_MAX;
		m.senders[i].idle_s = 99;
		strcpy(m.senders[i].addr, addr);
	}
	assert(jt_mcast_packer(&m, &s) == 0);
	printf("biggest multicast message: %zu bytes\n", strlen(s));
	assert(strlen(s) < 65536); /* MAX_JSON_MSG_LEN */
	free(s);
}

/* Compressed messages read back as they were; bad frames don't read */
static void test_ws_compress(void)
{
	char msg[2000] = "{\"msg\":\"stats\",\"p\":{\"iface\":\"eth0\",\"s\":[";
	unsigned char *frame;
	size_t frame_len;
	char *back;

	for (int i = 0; strlen(msg) < sizeof(msg) - 40; i++)
		sprintf(msg + strlen(msg), "{\"packets\":%d,\"bytes\":%d},", i, i * 64);
	strcat(msg, "{}]}}");

	assert(jt_ws_compress(msg, strlen(msg), &frame, &frame_len) == 0);
	assert(frame[0] == JT_WS_COMPRESS_HEADER && frame_len < strlen(msg));
	back = jt_ws_decompress(frame, frame_len);
	assert(back && strcmp(back, msg) == 0);
	free(back);

	/* Truncated, trailing junk, no header */
	assert(!jt_ws_decompress(frame, frame_len - 1));
	frame = realloc(frame, frame_len + 1);
	frame[frame_len] = 0;
	assert(!jt_ws_decompress(frame, frame_len + 1));
	frame[0] = '{';
	assert(!jt_ws_decompress(frame, frame_len));
	free(frame);

	/* Too short to be worth it */
	assert(jt_ws_compress("{\"msg\":\"stats\"}", 15, &frame, &frame_len) == 1);
}

/*
 * Every message, from either end, with each field (and each field of the
 * fields, and of the first element of an array) missing or of every other
 * type: refused or unpacked, never a crash (run under ASan).
 */
static const char *const wrong_values[] = {
	"null", "true", "-1", "7", "1.5", "\"x\"", "[]", "[1]", "{}", "{\"a\":1}",
};
#define N_WRONG (sizeof(wrong_values) / sizeof(wrong_values[0]))

static int tried;

static void try_unpack(const struct jt_msg_type *t, json_t *root)
{
	/* A copy: unpackers clear "p", which the next cases still need */
	json_t *copy = json_deep_copy(root);
	void *data;

	assert(copy);
	tried++;
	if (t->to_struct(copy, &data) == 0)
		t->free(data);
	json_decref(copy);
}

static void corrupt(const struct jt_msg_type *t, json_t *root, json_t *v,
                    int depth);

/* Try each wrong value in place of slot, in obj (a key) or arr (index 0) */
static void corrupt_slot(const struct jt_msg_type *t, json_t *root,
                         json_t *obj, const char *key, json_t *arr,
                         int depth)
{
	json_t *orig = json_incref(obj ? json_object_get(obj, key)
	                               : json_array_get(arr, 0));

	if (obj) {
		json_object_del(obj, key);
		try_unpack(t, root);
	}
	for (size_t i = 0; i < N_WRONG; i++) {
		json_t *w = json_loads(wrong_values[i], JSON_DECODE_ANY, NULL);

		assert(w);
		if (obj)
			json_object_set_new(obj, key, w);
		else
			json_array_set_new(arr, 0, w);
		try_unpack(t, root);
	}
	if (obj)
		json_object_set(obj, key, orig);
	else
		json_array_set(arr, 0, orig);
	corrupt(t, root, orig, depth + 1);
	json_decref(orig);
}

static void corrupt(const struct jt_msg_type *t, json_t *root, json_t *v,
                    int depth)
{
	if (depth > 3)
		return;
	if (json_is_object(v)) {
		char keys[64][64];
		size_t n = 0;
		const char *key;
		json_t *val;

		/* Copied: corrupt_slot changes the object */
		json_object_foreach(v, key, val) {
			if (n < 64)
				snprintf(keys[n++], sizeof(keys[0]), "%s", key);
		}
		for (size_t i = 0; i < n; i++)
			corrupt_slot(t, root, v, keys[i], NULL, depth);
	} else if (json_is_array(v) && json_array_size(v) > 0) {
		corrupt_slot(t, root, NULL, NULL, v, depth);
	}
}

static void test_malformed_messages(const int *types)
{
	for (; *types != JT_MSG_END; types++) {
		const struct jt_msg_type *t = &jt_messages[*types];
		json_t *root = json_loads(t->get_test_msg(), 0, NULL);

		assert(root);
		corrupt(t, root, root, 0);
		json_decref(root);
	}
}

int main(void)
{
	int err;

	printf("testing server -> client messages...\n");
	err = test_s2c_messages();
	assert(!err);
	printf("server -> client messages passed.\n");

	printf("testing client -> server messages...\n");
	err = test_c2s_messages();
	assert(!err);

	printf("testing toptalk flow limit...\n");
	test_toptalk_max_flows();

	printf("testing malformed toptalk messages...\n");
	test_toptalk_malformed();

	printf("testing the biggest multicast message...\n");
	test_mcast_max_size();

	printf("testing malformed messages...\n");
	test_malformed_messages(jt_msg_types_s2c);
	test_malformed_messages(jt_msg_types_c2s);
	printf("%d malformed messages refused or unpacked\n", tried);

	printf("testing compressed messages...\n");
	test_ws_compress();

	printf("Achievement unlocked: all message tests passed.\n");
}
