#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <getopt.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>

#include <libwebsockets.h>

#include "proto.h"

static volatile int force_exit = 0;

void sighandler(int sig __attribute__((unused)))
{
	force_exit = 1;
}

static struct option options[] = { { "help", no_argument, NULL, 'h' },
	                           { "debug", required_argument, NULL, 'd' },
	                           { "port", required_argument, NULL, 'p' },
	                           { "ssl", no_argument, NULL, 's' },
	                           { "insecure", no_argument, NULL, 'k' },
	                           { "version", required_argument, NULL, 'v' },
	                           { NULL, 0, 0, 0 } };


int main(int argc, char **argv)
{
	int n = 0;
	int ret = 0;
	int port = 80;
	struct lws_context *context;
	const char *address;
	struct lws *wsi_jt;
	int ietf_version = -1; /* latest */
	struct lws_context_creation_info info = {0};
	struct lws_client_connect_info ccinfo = {0};

	fprintf(stderr, "jittertrap test client\n");

	while (n >= 0) {
		n = getopt_long(argc, argv, "v:hskp:d:", options, NULL);
		if (n < 0)
			continue;
		switch (n) {
		case 'd':
			lws_set_log_level(atoi(optarg), NULL);
			break;
		case 'k':
			ccinfo.ssl_connection |= LCCSCF_ALLOW_SELFSIGNED;
			/* fall through: -k implies -s */
		case 's':
			ccinfo.ssl_connection |= LCCSCF_USE_SSL;
			info.options |= LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT;
			break;
		case 'p':
			port = atoi(optarg);
			break;
		case 'v':
			ietf_version = atoi(optarg);
			break;
		case 'h':
		default:
			goto usage;
		}
	}

	if (optind >= argc)
		goto usage;

	signal(SIGINT, sighandler);

	address = argv[optind];

	/*
	 * create the websockets context.  This tracks open connections and
	 * knows how to route any traffic and which protocol version to use,
	 * and if each connection is client or server side.
	 *
	 * For this client-only demo, we tell it to not listen on any port.
	 */

	info.port = CONTEXT_PORT_NO_LISTEN;
	info.protocols = protocols;
	info.gid = -1;
	info.uid = -1;

	context = lws_create_context(&info);
	if (context == NULL) {
		fprintf(stderr, "Creating libwebsocket context failed\n");
		return 1;
	}

	/* create a client websocket */
	ccinfo.port = port;
	ccinfo.path = "/";
	ccinfo.context = context;
	ccinfo.address = address;
	ccinfo.host = address;
	ccinfo.origin = address;
	ccinfo.protocol = protocols[PROTOCOL_JITTERTRAP].name;
	ccinfo.ietf_version_or_minus_one = ietf_version;
	wsi_jt = lws_client_connect_via_info(&ccinfo);

	if (wsi_jt == NULL) {
		fprintf(stderr, "libwebsocket connect failed\n");
		ret = 1;
		goto bail;
	}

	fprintf(stderr, "Waiting for connect...\n");

	do {
		const struct timespec rqtp = {.tv_sec = 0, .tv_nsec = 1E5 };
		nanosleep(&rqtp, NULL);
	} while (!force_exit && !connection_closed &&
	         lws_service(context, 0) >= 0);
	if (connection_closed)
		ret = 1;

bail:
	fprintf(stderr, "Exiting\n");

	lws_context_destroy(context);

	return ret;

usage:
	fprintf(stderr, "Usage: jittertrap-cli [-p PORT] [-s | -k] [-d LEVEL] "
	                "[-v VERSION] SERVER\n");
	return n == 'h' ? 0 : 1;
}
