/*
 * jt_ws_compress.h - compressed websocket messages, as jt-server sends them
 * and jittertrap-cli reads them. The web client has its own copy of the
 * dictionary (html5-client/src/js/jittertrap-websocket.js; its tests check
 * that the two match).
 *
 * A message worth compressing goes in a binary frame: JT_WS_COMPRESS_HEADER,
 * then the JSON in raw deflate (no zlib header) with the preset dictionary
 * jt_ws_dictionary. Other messages go in text frames, uncompressed.
 */

#ifndef JT_WS_COMPRESS_H
#define JT_WS_COMPRESS_H

#include <stddef.h>

#define JT_WS_COMPRESS_HEADER 0x01

/* Messages compressed: longer than MIN bytes, at most MAX */
#define JT_WS_COMPRESS_MIN 128
#define JT_WS_COMPRESS_MAX (64 * 1024)

extern const char jt_ws_dictionary[];
extern const size_t jt_ws_dictionary_len;	/* without the NUL */

/*
 * Compress a message of len bytes into a binary frame, in *out (to free)
 * of *out_len bytes. Returns 0 on success, 1 if not worth it (too short or
 * too long, or less than 10% smaller), -1 on error.
 */
int jt_ws_compress(const char *msg, size_t len, unsigned char **out,
                   size_t *out_len);

/* The message in a binary frame, NUL-terminated (to free), or NULL if the
 * frame is not one jt_ws_compress makes. */
char *jt_ws_decompress(const unsigned char *frame, size_t len);

#endif /* JT_WS_COMPRESS_H */
