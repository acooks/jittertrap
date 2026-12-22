#include <string.h>
#include <jansson.h>

#include "jt_messages.h"

void jt_client_msg_handler(char *in)
{
	json_error_t error;
	json_t *root = json_loads(in, 0, &error);
	const int *msg_type;
	char printable[128];
	const char *key;
	void *data;

	if (!root) {
		fprintf(stderr, "error: on line %d: %s\n", error.line,
		        error.text);
		return;
	}

	for (msg_type = jt_msg_types_s2c; *msg_type != JT_MSG_END; msg_type++) {
		if (jt_msg_match_type(root, *msg_type))
			continue;

		if (jt_messages[*msg_type].to_struct(root, &data)) {
			fprintf(stderr, "[%s] type match, unpack failed.\n",
			        jt_messages[*msg_type].key);
			break;
		}
		jt_messages[*msg_type].print(data, printable,
		                             sizeof(printable));
		switch (*msg_type) {
		case JT_MSG_TOPTALK_V1:
			/* FIXME: printable doesn't look very usable yet. */
			break;
		case JT_MSG_MCAST_V1:
			/* Each second, it would break up the stats line */
			break;
		case JT_MSG_STATS_V1:
			/* Rewritten in place, so no newline to flush it */
			printf("\r%s", printable);
			fflush(stdout);
			break;
		default:
			printf("%s\n", printable);
		}
		jt_messages[*msg_type].free(data);
		break;
	}
	/* No match: an error, or a message for the web UI only */
	key = json_string_value(json_object_get(root, "msg"));
	if (*msg_type == JT_MSG_END && key && !strcmp(key, "error")) {
		const char *text = json_string_value(
		    json_object_get(json_object_get(root, "p"), "text"));

		fprintf(stderr, "server error: %s\n", text ? text : in);
	}
	json_decref(root);
}
