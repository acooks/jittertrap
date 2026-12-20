/*
 * Websocket messages, through what jt-server and jittertrap-cli do with
 * them: decompress a binary frame, parse the JSON, unpack it as each message
 * type, and print what unpacks.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <jansson.h>

#include "jt_message_types.h"
#include "jt_messages.h"
#include "jt_ws_compress.h"

static void unpack_as_each(json_t *root, const int *types)
{
	for (; *types != JT_MSG_END; types++) {
		const struct jt_msg_type *t = &jt_messages[*types];
		/* Its own copy: unpackers clear "p" (on failure, too) */
		json_t *copy = json_deep_copy(root);
		void *data;
		char out[4096];

		if (!copy)
			abort();
		if (t->to_struct(copy, &data) == 0) {
			if (t->print)
				t->print(data, out, sizeof(out));
			t->free(data);
		}
		json_decref(copy);
	}
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	json_t *root;
	char *text;

	if (size > 0 && data[0] == JT_WS_COMPRESS_HEADER) {
		text = jt_ws_decompress(data, size);
		if (!text)
			return 0;
	} else {
		text = malloc(size + 1);
		if (!text)
			abort();
		memcpy(text, data, size);
		text[size] = '\0';
	}
	root = json_loads(text, 0, NULL);
	free(text);
	if (!root)
		return 0;
	unpack_as_each(root, jt_msg_types_s2c);
	unpack_as_each(root, jt_msg_types_c2s);
	json_decref(root);
	return 0;
}
