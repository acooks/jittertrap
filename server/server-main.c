#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <getopt.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <assert.h>

#include <syslog.h>
#include <unistd.h>

#include <libwebsockets.h>

#include "proto.h"
#include "proto-jittertrap.h"
#include "jt_server_message_handler.h"
#include "pcap_buffer.h"
#include "netem.h"
#include "capabilities.h"
#include "ws_origin.h"
#include "mq_ws_tiered.h"
#ifdef ENABLE_WEBRTC_PLAYBACK
#include "webrtc_bridge.h"
#endif

char *resource_path = WEB_SERVER_DOCUMENT_ROOT;

static struct lws_context *context;

/*
 * SIGINT and SIGTERM (how service managers stop us) are blocked in every
 * thread and taken by wait_for_stop with sigwait, so no signal handler
 * runs. context_lock keeps lws_cancel_service from running on a context
 * that is being destroyed.
 */
static pthread_mutex_t context_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_int force_exit;

void wake_service_loop(void)
{
	pthread_mutex_lock(&context_lock);
	if (context)
		lws_cancel_service(context);
	pthread_mutex_unlock(&context_lock);
}

static void *wait_for_stop(void *signals)
{
	int sig;

	sigwait(signals, &sig);
	force_exit = 1;
	wake_service_loop();
	return NULL;
}

/* Refuse websockets opened by pages from other sites (see ws_origin.h). */
static int origin_rejected(struct lws *wsi)
{
	char origin[256] = "", host[256] = "";

	if (lws_hdr_copy(wsi, origin, sizeof origin, WSI_TOKEN_ORIGIN) >= 0 &&
	    lws_hdr_copy(wsi, host, sizeof host, WSI_TOKEN_HOST) >= 0 &&
	    ws_origin_allowed(origin, host))
		return 0;

	syslog(LOG_WARNING,
	       "Rejected websocket from Origin \"%.100s\" (Host \"%.100s\"). "
	       "If this is your own proxy, allow it with --allow-origin\n",
	       origin, host);
	return 1;
}

/* lws's static-file handler, which also sees every websocket upgrade
 * before a protocol is chosen: check Origin there, so all protocols are
 * covered. */
static int callback_http(struct lws *wsi, enum lws_callback_reasons reason,
                         void *user, void *in, size_t len)
{
	if (reason == LWS_CALLBACK_HTTP_CONFIRM_UPGRADE && origin_rejected(wsi))
		return -1;
	return lws_callback_http_dummy(wsi, reason, user, in, len);
}

/* list of supported protocols and callbacks */
static struct lws_protocols protocols[] = {
	    /* first protocol must always be HTTP handler */

	    [PROTOCOL_HTTP] =
	        {
	            .name = "http-only",
	            .callback = callback_http
	        },
	    [PROTOCOL_JITTERTRAP] =
	        {
	            .name = "jittertrap",
	            .callback = callback_jittertrap,
	            .per_session_data_size =
	                sizeof(struct per_session_data__jittertrap),
	            .rx_buffer_size = 32768,  /* Large enough for Chromium's SDP offers */
	            .tx_packet_size = 16384,
	        },
	    /* terminator */
	    [PROTOCOL_TERMINATOR] = {.name = NULL,
	                             .callback = NULL,
	                             .per_session_data_size = 0,
	                             .rx_buffer_size = 0 }
};

static struct option options[] = {
	{ "help", no_argument, NULL, 'h' },
	{ "port", required_argument, NULL, 'p' },
	{ "interface", required_argument, NULL, 'i' },
	{ "allowed", required_argument, NULL, 'a' },
	{ "resource_path", required_argument, NULL, 'r' },
	{ "allow-origin", required_argument, NULL, 'O' },
#ifndef LWS_NO_DAEMONIZE
	{ "daemonize", no_argument, NULL, 'D' },
#endif
	{ NULL, 0, 0, 0 }
};


/* MIME type for pcap files */
static const struct lws_protocol_vhost_options pcap_mimetype = {
        NULL,                           /* next */
        NULL,                           /* options */
        ".pcap",                        /* extension */
        "application/vnd.tcpdump.pcap"  /* MIME type */
};

/* Mount for pcap file downloads - must be first in chain */
static struct lws_http_mount pcap_mount = {
        .mount_next             = NULL,             /* will be set to &mount */
        .mountpoint             = "/pcap",          /* mountpoint URL */
        .origin                 = NULL,             /* set to the pcap dir */
        .def                    = NULL,             /* no default filename */
        .protocol               = NULL,
        .cgienv                 = NULL,
        .extra_mimetypes        = &pcap_mimetype,
        .interpret              = NULL,
        .cgi_timeout            = 0,
        .cache_max_age          = 0,
        .auth_mask              = 0,
        .cache_reusable         = 0,
        .cache_revalidate       = 0,
        .cache_intermediaries   = 0,
        .origin_protocol        = LWSMPRO_FILE,     /* files in a dir */
        .mountpoint_len         = 5,                /* strlen("/pcap") */
        .basic_auth_login_file  = NULL
};

static struct lws_http_mount mount = {
        .mount_next             = &pcap_mount,      /* chain to pcap mount */
        .mountpoint             = "/",              /* mountpoint URL */
        .origin                 = NULL,             /* resource_path, set in main() */
        .def                    = "index.html",     /* default filename */
        .protocol               = NULL,
        .cgienv                 = NULL,
        .extra_mimetypes        = NULL,
        .interpret              = NULL,
        .cgi_timeout            = 0,
        .cache_max_age          = 0,
        .auth_mask              = 0,
        .cache_reusable         = 0,
        .cache_revalidate       = 0,
        .cache_intermediaries   = 0,
        .origin_protocol        = LWSMPRO_FILE,     /* files in a dir */
        .mountpoint_len         = 1,                /* char count */
        .basic_auth_login_file  = NULL
};

int main(int argc, char **argv)
{
	int n = 0;
	sigset_t stop_signals;
	pthread_t stop_thread;
	struct lws_context *c;
	int opts = 0;
	char interface_name[128] = "";
	const char *iface = NULL;
	int syslog_options = LOG_PID | LOG_PERROR;
	struct lws_context_creation_info info;

	int debug_level = LOG_WARNING;
#ifndef LWS_NO_DAEMONIZE
	int daemonize = 0;
#endif

	memset(&info, 0, sizeof info);
	info.port = WEB_SERVER_PORT;

	while (n >= 0) {
		n = getopt_long(argc, argv, "ha:i:p:r:O:dD", options, NULL);
		if (n < 0)
			continue;
		switch (n) {
#ifndef LWS_NO_DAEMONIZE
		case 'D':
			daemonize = 1;
			syslog_options &= ~LOG_PERROR;
			break;
#endif
		case 'd':
			debug_level = LOG_DEBUG;
			break;
		case 'p':
			info.port = atoi(optarg);
			break;
		case 'i':
			strncpy(interface_name, optarg, sizeof interface_name);
			interface_name[(sizeof interface_name) - 1] = '\0';
			iface = interface_name;
			break;
		case 'a':
			set_allowed_ifaces(optarg);
			break;
		case 'O':
			ws_origin_set_allowed(optarg);
			break;
		case 'r':
			resource_path = optarg;
			break;
		case 'h':
		default:
			fprintf(stderr,
			        "Usage: " PROGNAME " [OPTIONS]\n"
			        "\n"
			        "Options:\n"
			        "  -h, --help                Show this help message\n"
			        "  -p, --port PORT           Web server port (default: %d)\n"
			        "  -i, --interface IFACE     Bind web server to interface\n"
			        "  -a, --allowed IFACES      Restrict capture to interfaces (colon-separated)\n"
			        "  -r, --resource_path DIR   Path to web content (default: %s)\n"
			        "  -O, --allow-origin LIST   Also accept websockets from these origins\n"
			        "                            (comma-separated), e.g. behind a proxy\n"
			        "                            that rewrites the Host header\n"
			        "  -d                        Enable debug logging\n"
#ifndef LWS_NO_DAEMONIZE
			        "  -D, --daemonize           Run as a daemon\n"
#endif
			        "\n"
			        "Note: The network interface for packet capture is selected\n"
			        "via the web UI. Use -a to restrict which interfaces are available.\n",
			        WEB_SERVER_PORT, WEB_SERVER_DOCUMENT_ROOT);
			exit(n == 'h' ? 0 : 1);
		}
	}
	/* The server would serve the whole filesystem. */
	if (resource_path[0] == '\0' || strcmp(resource_path, "/") == 0) {
		fprintf(stderr, "Error: the resource path (-r) must not be empty or /\n");
		return 1;
	}
	mount.origin = resource_path;

#if !defined(LWS_NO_DAEMONIZE)
	/*
	 * normally lock path would be /var/lock/lwsts or similar, to
	 * simplify getting started without having to take care about
	 * permissions or running as root, set to /tmp/.lwsts-lock
	 */
	if (daemonize && lws_daemonize("/tmp/.lwsts-lock")) {
		fprintf(stderr, "Failed to daemonize\n");
		return 1;
	}
#endif

	/* Before any other thread starts, so that all of them inherit it */
	sigemptyset(&stop_signals);
	sigaddset(&stop_signals, SIGINT);
	sigaddset(&stop_signals, SIGTERM);
	pthread_sigmask(SIG_BLOCK, &stop_signals, NULL);
	if (pthread_create(&stop_thread, NULL, wait_for_stop, &stop_signals)) {
		fprintf(stderr, "Failed to start the signal thread\n");
		return 1;
	}

	/* we will only try to log things according to our debug_level */
	setlogmask(LOG_UPTO(debug_level));
	openlog("jt-server", syslog_options, LOG_DAEMON);

	/* tell the library what debug level to emit and to send it to syslog */
	lws_set_log_level(LOG_UPTO(debug_level), lwsl_emit_syslog);

	syslog(LOG_NOTICE, "jittertrap server\n");

	/* Check and log available capabilities */
	caps_init();
	caps_log_status();

	/* Fail fast if essential capabilities are missing */
	if (!caps_can_capture()) {
		syslog(LOG_ERR,
		       "Cannot start: CAP_NET_RAW is required for packet capture.");
		if (info.port < 1024) {
			fprintf(stderr,
			        "Error: CAP_NET_RAW capability required.\n"
			        "Run as root, or grant capabilities:\n"
			        "  sudo setcap 'cap_net_raw,cap_net_admin,cap_sys_nice,cap_net_bind_service+ep' %s\n",
			        argv[0]);
		} else {
			fprintf(stderr,
			        "Error: CAP_NET_RAW capability required.\n"
			        "Run as root, or grant capabilities:\n"
			        "  sudo setcap 'cap_net_raw,cap_net_admin,cap_sys_nice+ep' %s\n",
			        argv[0]);
		}
		return 1;
	}

	/* Fail fast if privileged port requested without capability */
	if (info.port < 1024 && !caps_can_bind_low_port()) {
		syslog(LOG_ERR,
		       "Cannot bind to port %d without CAP_NET_BIND_SERVICE or root.",
		       info.port);
		fprintf(stderr,
		        "Error: Port %d requires root or CAP_NET_BIND_SERVICE.\n"
		        "Either:\n"
		        "  1. Use a non-privileged port: %s -p 8080\n"
		        "  2. Run as root\n"
		        "  3. Add capability: sudo setcap 'cap_net_raw,cap_net_admin,cap_sys_nice,cap_net_bind_service+ep' %s\n",
		        info.port, argv[0], argv[0]);
		return 1;
	}

	syslog(LOG_INFO, "Using resource path \"%s\"\n", resource_path);

	/* Initialize pcap buffer with default config. /pcap serves the
	 * capture directory; without one, there is nothing to serve. */
	if (pcap_buf_ensure_directory() == 0) {
		pcap_mount.origin = pcap_buf_serve_dir();
	} else {
		syslog(LOG_WARNING, "Could not create pcap directory\n");
		mount.mount_next = NULL;
	}
	if (pcap_buf_init(NULL) != 0) {
		syslog(LOG_WARNING, "Could not initialize pcap buffer\n");
	}

#ifdef ENABLE_WEBRTC_PLAYBACK
	/* Initialize WebRTC bridge for in-browser video playback */
	if (webrtc_bridge_init() != 0) {
		syslog(LOG_WARNING, "Could not initialize WebRTC bridge\n");
	}
#endif

	/* Initialize all 5 tiered WebSocket message queues early - must be available
	 * before any client connects and tries to subscribe */
	mq_ws_1_init("ws_tier1");
	mq_ws_2_init("ws_tier2");
	mq_ws_3_init("ws_tier3");
	mq_ws_4_init("ws_tier4");
	mq_ws_5_init("ws_tier5");

	info.iface = iface;
	info.protocols = protocols;
	info.mounts = &mount;
	info.gid = -1;
	info.uid = -1;
	info.options = opts;

	pthread_mutex_lock(&context_lock);
	context = lws_create_context(&info);
	pthread_mutex_unlock(&context_lock);
	if (context == NULL) {
		syslog(LOG_ERR, "libwebsocket init failed\n");
		pcap_buf_remove_directory();
		return -1;
	}

	n = 0;
	while (n >= 0 && !force_exit) {
		jt_srv_handle_deferred();
		lws_callback_on_writable_all_protocol(
		    context, &protocols[PROTOCOL_JITTERTRAP]);

               /*
		*  FIXME:
		*  The lws_service() timeout doesn't seem to work as expected.
		*  This helps slow things down, but it's not a proper solution.
                */
		const struct timespec rqtp = {.tv_sec = 0, .tv_nsec = 2E6 };
		nanosleep(&rqtp, NULL);

		n = lws_service(context, 1);
	}

	pthread_mutex_lock(&context_lock);
	c = context;
	context = NULL;
	pthread_mutex_unlock(&context_lock);
	lws_context_destroy(c);
	pcap_buf_remove_directory();

#ifdef ENABLE_WEBRTC_PLAYBACK
	/* Cleanup WebRTC bridge */
	webrtc_bridge_cleanup();
#endif

	syslog(LOG_INFO, "jittertrap server exited cleanly\n");

	closelog();

	/* Not return: that unloads the libraries while the sampling and capture
	 * threads still use them, and libnl aborts */
	fflush(NULL);
	_exit(0);
}
