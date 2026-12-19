#include <stdio.h>
#include <stdlib.h>
#include <getopt.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>

#include <libwebsockets.h>
#include <jansson.h>

#include "proto.h"
#include "jt_messages.h"
#include "jt_ws_compress.h"
#include "jt_client_msg_handler.h"

int connection_closed;

/* The most a message may take as it arrives */
#define MAX_MSG_LEN (1024 * 1024)

/*
 * Handle a message when its last fragment arrives: JSON in a text frame,
 * compressed (see jt_ws_compress.h) in a binary one.
 */
static void receive(struct lws *wsi, const void *in, size_t len)
{
	static char *rx;
	static size_t rx_len, cap;
	char *json;

	if (rx_len + len >= MAX_MSG_LEN) {
		fprintf(stderr, "message too long, dropped\n");
		rx_len = 0;
		return;
	}
	if (rx_len + len + 1 > cap) {
		char *b = realloc(rx, (rx_len + len + 1) * 2);

		if (!b) {
			fprintf(stderr, "out of memory, message dropped\n");
			rx_len = 0;
			return;
		}
		rx = b;
		cap = (rx_len + len + 1) * 2;
	}
	memcpy(rx + rx_len, in, len);
	rx_len += len;
	rx[rx_len] = '\0';
	if (!lws_is_final_fragment(wsi))
		return;
	len = rx_len;
	rx_len = 0;
	if (!lws_frame_is_binary(wsi)) {
		jt_client_msg_handler(rx);
	} else if ((json = jt_ws_decompress((unsigned char *)rx, len))) {
		jt_client_msg_handler(json);
		free(json);
	} else {
		fprintf(stderr, "can't decompress a message\n");
	}
}

struct lws_protocols protocols[] = {
	    [PROTOCOL_JITTERTRAP] =
	        {
	            .name = "jittertrap",
	            .callback = callback_jittertrap,
	            .per_session_data_size = 0,
	            .rx_buffer_size = 4096,
	        },
	    {.name = NULL,
	     .callback = NULL,
	     .per_session_data_size = 0,
	     .rx_buffer_size = 0 } /* end */
};

/* jittertrap protocol */
int callback_jittertrap(struct lws *wsi, enum lws_callback_reasons reason,
                        void *user __attribute__((unused)), void *in,
                        size_t len)
{
	switch (reason) {

	case LWS_CALLBACK_CLIENT_ESTABLISHED:
		fprintf(stderr, "connected\n");
		break;

	case LWS_CALLBACK_CLIENT_CONNECTION_ERROR:
		fprintf(stderr, "can't connect: %s\n",
		        in ? (char *)in : "unknown error");
		connection_closed = 1;
		return -1;

	case LWS_CALLBACK_CLIENT_CLOSED:
		fprintf(stderr, "connection closed\n");
		connection_closed = 1;
		return -1;

	case LWS_CALLBACK_CLIENT_RECEIVE:
		receive(wsi, in, len);
		break;

	default:
		/* fprintf(stderr, "callback reason: %d\n", reason); */
		break;
	}

	return 0;
}
