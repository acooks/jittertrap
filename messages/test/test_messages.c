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

	printf("Achievement unlocked: all message tests passed.\n");
}
