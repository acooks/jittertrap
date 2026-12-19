#include <stdint.h>
#include <string.h>
#include <jansson.h>

#include "jt_messages.h"

/*
 * FIXME: This will break when another top-level key:value pair is present.
 *
 * All messages must have format:
 * {'msg':'type', 'p':{}}
 */
int jt_msg_match_type(json_t *root, int type_id)
{
        json_t *msg_type;
        int cmp;
        msg_type = json_object_get(root, "msg");
        if (!msg_type || JSON_STRING != json_typeof(msg_type)) {
                fprintf(stderr, "not a jt message\n");
                return -1;
        }
        cmp = strcmp(jt_messages[type_id].key, json_string_value(msg_type));
        if (cmp != 0) {
#if DEBUG
                fprintf(stderr, "[%s] type doesn't match [%s]\n",
                                jt_messages[type_id].key,
                                json_string_value(msg_type));
#endif
                return -1;
        }
        return 0;
}

int jt_msg_get_uint(json_t *obj, const char *key, json_int_t max, json_int_t *out)
{
	json_t *token = json_object_get(obj, key);
	if (!token)
		return 1;
	if (!json_is_integer(token))
		return -1;
	json_int_t v = json_integer_value(token);
	if (v < 0 || v > max)
		return -1;
	*out = v;
	return 0;
}
