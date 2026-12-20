/* Write each message type's test message, as text and as the compressed
 * frame jt-server sends, into the directory given. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <jansson.h>

#include "jt_message_types.h"
#include "jt_messages.h"
#include "jt_ws_compress.h"

static void put(const char *dir, const char *name, const void *data,
                size_t len)
{
	char path[512];
	FILE *f;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	f = fopen(path, "wb");
	if (!f || fwrite(data, 1, len, f) != len || fclose(f)) {
		perror(path);
		exit(1);
	}
}

static void write_seeds(const char *dir, const int *types)
{
	for (; *types != JT_MSG_END; types++) {
		const struct jt_msg_type *t = &jt_messages[*types];
		const char *msg = t->get_test_msg();
		unsigned char *z;
		size_t zlen;
		char name[128];

		snprintf(name, sizeof(name), "%s.json", t->key);
		put(dir, name, msg, strlen(msg));
		if (jt_ws_compress(msg, strlen(msg), &z, &zlen) == 0) {
			snprintf(name, sizeof(name), "%s.z", t->key);
			put(dir, name, z, zlen);
			free(z);
		}
	}
}

int main(int argc, char *argv[])
{
	if (argc != 2) {
		fprintf(stderr, "usage: %s DIR\n", argv[0]);
		return 1;
	}
	write_seeds(argv[1], jt_msg_types_s2c);
	write_seeds(argv[1], jt_msg_types_c2s);
	return 0;
}
