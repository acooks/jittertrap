include ../make.config
include make.config

PROG = jt-server

DEFINES = \
 -DPROGNAME=\"$(PROG)\" \
 -DINSTALL_DATADIR=\"./\" \
 -DMAX_IFACE_LEN=$(MAX_IFACE_LEN) \
 -DSAMPLE_PERIOD_US=$(SAMPLE_PERIOD_US) \
 -DWEB_SERVER_PORT=$(WEB_SERVER_PORT) \
 -DWEB_SERVER_DOCUMENT_ROOT=\"$(WEB_SERVER_DOCUMENT_ROOT)\" \
 -DALLOWED_IFACES=$(ALLOWED_IFACES) \
 -DRT_CPU=$(RT_CPU) \
 -DRT_CPU_TOPTALK=$(RT_CPU_TOPTALK) \
 -DMAX_JSON_MSG_LEN=$(MAX_JSON_MSG_LEN) \
 -DMAX_JSON_TOKEN_LEN=$(MAX_JSON_TOKEN_LEN) \
 -DMAX_FLOW_COUNT=$(MAX_FLOW_COUNT) \
 -DINTERVAL_COUNT=$(INTERVAL_COUNT) \
 -D_GNU_SOURCE \

ifeq ($(DISABLE_IMPAIRMENTS), 1)
DEFINES += -DDISABLE_IMPAIRMENTS
endif

ifeq ($(DISABLE_PCAP), 1)
DEFINES += -DDISABLE_PCAP
endif

# WebRTC video playback support (requires libdatachannel >= 0.23.0)
#
# We bundle libdatachannel rather than using system packages because:
# 1. Ubuntu 22.04 LTS doesn't have libdatachannel in its repos
# 2. Fedora's libdatachannel 0.21.x has a bug where rtcSetH265Packetizer()
#    doesn't call emplaceRtpConfig(), breaking H.265 RTP timestamps
#    (fixed in v0.23.0 via PR #1370)
#
# The top-level make builds the bundled library (`make deps-libdatachannel`)
# and rebuilds it when the submodule moves to another commit.
#
# To use system libdatachannel instead (if >= 0.23.0):
#   make LIBDATACHANNEL_DIR=/usr
#
# A libdatachannel outside /usr (e.g. the bundled one) is private: make install
# copies it to PKGLIBDIR, with a jt-server.install whose rpath points there.
# Rpaths are absolute: the loader ignores $ORIGIN for binaries with file caps.
#
ifeq ($(ENABLE_WEBRTC_PLAYBACK), 1)
DEFINES += -DENABLE_WEBRTC_PLAYBACK
LIBDATACHANNEL_DIR ?= $(abspath ../deps/libdatachannel/install)
LIBDATACHANNEL_CFLAGS = -I$(LIBDATACHANNEL_DIR)/include
# Check for lib64 first (Fedora/RHEL), then lib (Ubuntu/Debian)
LIBDATACHANNEL_LIBDIR := $(shell if [ -d "$(LIBDATACHANNEL_DIR)/lib64" ]; then echo "$(LIBDATACHANNEL_DIR)/lib64"; else echo "$(LIBDATACHANNEL_DIR)/lib"; fi)
LIBDATACHANNEL_LDFLAGS = -L$(LIBDATACHANNEL_LIBDIR) -ldatachannel
ifneq ($(abspath $(LIBDATACHANNEL_DIR)),/usr)
INSTALLED_PROG = $(PROG).install
RPATH_FLAGS = -Wl,-rpath,$(LIBDATACHANNEL_LIBDIR)
$(INSTALLED_PROG): RPATH_FLAGS = -Wl,-rpath,$(PKGLIBDIR)
endif
# Rebuild when the library changes: a new version may change its ABI
LIBDATACHANNEL_LIB = $(wildcard $(LIBDATACHANNEL_LIBDIR)/libdatachannel.so)
else
LIBDATACHANNEL_CFLAGS =
LIBDATACHANNEL_LDFLAGS =
LIBDATACHANNEL_LIB =
endif
INSTALLED_PROG ?= $(PROG)

SOURCES = \
 server-main.c \
 proto.c \
 proto-jittertrap.c \
 mq_msg_ws_1.c \
 mq_msg_ws_2.c \
 mq_msg_ws_3.c \
 mq_msg_ws_4.c \
 mq_msg_ws_5.c \
 mq_msg_stats.c \
 mq_msg_tt.c \
 jt_server_message_handler.c \
 timeywimey.c \
 sampling_thread.c \
 compute_thread.c \
 tt_thread.c \
 realtime.c \
 sample_buf.c \
 netem.c \
 slist.c \
 intervals_user.c \
 pcap_buffer.c \
 mcast_msg.c \
 capabilities.c \
 ws_origin.c \
 webrtc_bridge.c \
 rtp_frame.c \
 rtp_reorder.c \


HEADERS = \
 proto.h \
 proto-jittertrap.h \
 mq_generic.h \
 mq_ws_tiered.h \
 mq_msg_ws_1.h \
 mq_msg_ws_2.h \
 mq_msg_ws_3.h \
 mq_msg_ws_4.h \
 mq_msg_ws_5.h \
 mq_msg_stats.h \
 mq_msg_tt.h \
 jt_server_message_handler.h \
 netem.h \
 timeywimey.h \
 iface_stats.h \
 sampling_thread.h \
 compute_thread.h \
 tt_thread.h \
 realtime.h \
 sample_buf.h \
 slist.h \
 pcap_buffer.h \
 mcast_msg.h \
 capabilities.h \
 ws_origin.h \
 webrtc_bridge.h \
 rtp_frame.h \
 rtp_reorder.h \

OBJECTS += compute_thread.o
OBJECTS += server-main.o
OBJECTS += proto.o
OBJECTS += proto-jittertrap.o
OBJECTS += mq_msg_ws_1.o
OBJECTS += mq_msg_ws_2.o
OBJECTS += mq_msg_ws_3.o
OBJECTS += mq_msg_ws_4.o
OBJECTS += mq_msg_ws_5.o
OBJECTS += mq_msg_stats.o
OBJECTS += mq_msg_tt.o
OBJECTS += jt_server_message_handler.o
OBJECTS += timeywimey.o
OBJECTS += sampling_thread.o
OBJECTS += tt_thread.o
OBJECTS += realtime.o
OBJECTS += sample_buf.o
OBJECTS += netem.o
OBJECTS += slist.o
OBJECTS += intervals_user.o
OBJECTS += pcap_buffer.o
OBJECTS += mcast_msg.o
OBJECTS += capabilities.o
OBJECTS += ws_origin.o
OBJECTS += webrtc_bridge.o
OBJECTS += rtp_frame.o
OBJECTS += rtp_reorder.o


MESSAGEHEADERS = \
 ../messages/include/jt_message_types.h \
 ../messages/include/jt_messages.h \
 ../messages/include/jt_msg_stats.h \
 ../messages/include/jt_msg_mcast.h \
 ../messages/include/jt_msg_list_ifaces.h \
 ../messages/include/jt_msg_select_iface.h \
 ../messages/include/jt_msg_netem_params.h \
 ../messages/include/jt_msg_sample_period.h \
 ../messages/include/jt_msg_set_netem.h \
 ../messages/include/jt_msg_pcap.h \
 ../messages/include/jt_msg_video.h \
 ../messages/include/jt_ws_compress.h \

MAKEDEPENDS = Makefile ../make.config $(MESSAGEHEADERS)

INCLUDES = \
 -I . \
 -I ../messages/include/ \
 -I ../deps/toptalk/ \

PKGCONFIG_LIBNL = \
 $$(pkg-config --cflags --libs libnl-3.0) \
 $$(pkg-config --cflags --libs libnl-route-3.0)

TOPTALK_LIB = ../deps/toptalk/toptalk.a
MESSAGES = ../messages/jt-messages.a

# Build type: debug (default) or release
# debug: ASan enabled, -Og optimization, better for development
# release: -O2 optimization, FORTIFY_SOURCE, better for production
BUILD_TYPE ?= debug

CFLAGS_HARDENED = \
 -fPIC \
 -fstack-protector \
 --param ssp-buffer-size=4 \
 -fPIE -pie -Wl,-z,relro,-z,now \
 -Warray-bounds \
 -Wstringop-overflow

ifeq ($(BUILD_TYPE),release)
# Release build: full optimization with FORTIFY_SOURCE
CFLAGS_OPT = -O2 -D_FORTIFY_SOURCE=2
CFLAGS_SANITIZER =
LDFLAGS_SANITIZER =
else
# Debug build: minimal optimization with ASan for catching bugs early
CFLAGS_OPT = -Og
CFLAGS_SANITIZER = -fsanitize=address -fno-omit-frame-pointer
LDFLAGS_SANITIZER = -fsanitize=address
endif

CFLAGS :=  -W -Wall -pedantic -Wformat-security -std=c11 -g $(CFLAGS_OPT) -pthread $(CFLAGS_HARDENED) $(CFLAGS_SANITIZER) $(INCLUDES) $(DEFINES) $(PKGCONFIG_LIBNL) $(LIBDATACHANNEL_CFLAGS) $(CFLAGS)
LDFLAGS := -lwebsockets -ljansson -lm -lpcap -lrt -lcap -lz $(LDFLAGS_SANITIZER) $(LIBDATACHANNEL_LDFLAGS) $(LDFLAGS)

.PHONY: all
all: $(PROG) $(INSTALLED_PROG) Makefile ../make.config
	@echo -----------------------------------
	@echo Build type: $(BUILD_TYPE)
	@echo Sample period: $(SAMPLE_PERIOD_US)us
	@echo Web server port: $(WEB_SERVER_PORT)
	@echo Web server document root: $(WEB_SERVER_DOCUMENT_ROOT)
	@echo Allowed Interfaces: $(ALLOWED_IFACES)
	@echo -----------------------------------

# Their structs are used here: an object from before a change reads garbage
$(OBJECTS): $(wildcard ../deps/toptalk/*.h ../messages/include/*.h)

%.o: %.c %.h
	$(COMPILE.c) $(DEFINES) $< -o $@

# Every object, with or without a header, takes its defines from the config.
$(OBJECTS): $(LIBDATACHANNEL_LIB) $(MAKEDEPENDS) make.config

# Relink the installed binary when PKGLIBDIR (its rpath) changes: make tracks
# files, not variables. The shell writes the stamp, because make -q
# (check-install) would run $(file >).
ifneq ($(file <.pkglibdir),$(PKGLIBDIR))
.PHONY: .pkglibdir
endif
.pkglibdir:
	@printf '%s\n' '$(PKGLIBDIR)' > $@
$(PROG).install: .pkglibdir

$(PROG) $(PROG).install: $(OBJECTS) $(TOPTALK_LIB) $(MESSAGES)
	$(CC) $(OBJECTS) $(INCLUDES) $(TOPTALK_LIB) $(MESSAGES) -o $@ $(CFLAGS) $(LDFLAGS) $(RPATH_FLAGS) $(DEFINES) $(PKGCONFIG_LIBNL)

.PHONY: check-install install
check-install:
	@$(MAKE) -q $(INSTALLED_PROG) || { echo "make install: run make first"; exit 1; }

# --remove-destination gives a reinstalled library a new inode rather than
# rewriting one a running server has mapped.
install: check-install
	umask 022 && install -D -m 0755 $(INSTALLED_PROG) $(DESTDIR)$(BINDIR)/$(PROG)
ifneq ($(INSTALLED_PROG),$(PROG))
	umask 022 && install -d -m 0755 $(DESTDIR)$(PKGLIBDIR)
	cp -P --remove-destination $(LIBDATACHANNEL_LIBDIR)/libdatachannel.so.* $(DESTDIR)$(PKGLIBDIR)/
	chmod 0644 $(DESTDIR)$(PKGLIBDIR)/libdatachannel.so.*
endif
ifeq ($(abspath $(LIBDATACHANNEL_DIR)),$(abspath ../deps/libdatachannel/install))
	# The bundled library's licences, and those of the libraries built into it.
	umask 022 && install -d -m 0755 $(DESTDIR)$(LICENSEDIR)
	install -m 0644 ../deps/libdatachannel/LICENSE $(DESTDIR)$(LICENSEDIR)/libdatachannel
	for f in json/LICENSE.MIT libjuice/LICENSE libsrtp/LICENSE plog/LICENSE usrsctp/LICENSE.md; do \
		install -m 0644 ../deps/libdatachannel/deps/$$f $(DESTDIR)$(LICENSEDIR)/$${f%%/*} || exit 1; \
	done
endif


.PHONY: indent
indent:
	clang-format -style=file -i $(SOURCES) $(HEADERS)


MQ_DEPENDS = mq_generic.c mq_generic.h
MQ_WS_TIERED_SOURCES = mq_msg_ws_1.c mq_msg_ws_2.c mq_msg_ws_3.c mq_msg_ws_4.c mq_msg_ws_5.c
MQ_WS_TIERED_HEADERS = mq_ws_tiered.h mq_msg_ws_1.h mq_msg_ws_2.h mq_msg_ws_3.h mq_msg_ws_4.h mq_msg_ws_5.h
MQ_SOURCES = $(MQ_WS_TIERED_SOURCES) mq_msg_stats.c
MQ_HEADERS = $(MQ_WS_TIERED_HEADERS) mq_msg_stats.h
MQ_TEST_SOURCES = test_mq.c $(MQ_SOURCES)
MQ_MT_TEST_SOURCES = test_mq_mt.c $(MQ_SOURCES)
MQ_MULTI_TEST_SOURCES = test_multi_mq.c $(MQ_SOURCES)
MQ_TEST_HEADERS = $(MQ_WS_TIERED_HEADERS) mq_generic.h

test-mq: $(MQ_TEST_SOURCES) $(MQ_TEST_HEADERS) $(MQ_DEPENDS) $(MQ_HEADERS)
	$(CC) -o test-mq $(MQ_TEST_SOURCES) $(CFLAGS) -O0 $(DEFINES)

test-mq-mt: $(MQ_MT_TEST_SOURCES) $(MQ_TEST_HEADERS) $(MQ_HEADERS) $(MQ_DEPENDS)
	$(CC) -o test-mq-mt $(MQ_MT_TEST_SOURCES) $(CFLAGS) -O0 $(DEFINES)

test-multi-mq: $(MQ_MULTI_TEST_SOURCES) $(Q_TEST_HEADERS) $(MQ_HEADERS) $(MQ_DEPENDS)
	$(CC) -o test-multi-mq $(MQ_MULTI_TEST_SOURCES) $(CFLAGS) -O0 $(DEFINES)

test-slist: test_slist.c slist.o
	$(CC) -o test-slist test_slist.c slist.o $(CFLAGS) -O0 $(DEFINES)

test-pcap: test_pcap_buffer.c pcap_buffer.o
	$(CC) -o test-pcap test_pcap_buffer.c pcap_buffer.o $(CFLAGS) -O0 $(DEFINES) -lpcap -lpthread

test-mcast-msg: test_mcast_msg.c mcast_msg.o $(TOPTALK_LIB) $(MESSAGES)
	$(CC) -o test-mcast-msg test_mcast_msg.c mcast_msg.o $(TOPTALK_LIB) $(MESSAGES) $(INCLUDES) $(CFLAGS) -O0 $(DEFINES) $$(pkg-config --libs jansson) -lz

test-rtp-frame: test_rtp_frame.c rtp_frame.o
	$(CC) -o test-rtp-frame test_rtp_frame.c rtp_frame.o $(CFLAGS) -O0 $(DEFINES)

test-rtp-reorder: test_rtp_reorder.c rtp_reorder.o
	$(CC) -o test-rtp-reorder test_rtp_reorder.c rtp_reorder.o $(CFLAGS) -O0 $(DEFINES)

test-ws-origin: test_ws_origin.c ws_origin.o
	$(CC) -o test-ws-origin test_ws_origin.c ws_origin.o $(CFLAGS) -O0 $(DEFINES)

.PHONY: test
test: test-mq test-mq-mt test-multi-mq test-slist test-pcap test-mcast-msg test-ws-origin test-rtp-frame test-rtp-reorder
	./test-mq >/dev/null
	./test-mq-mt
	./test-multi-mq >/dev/null
	./test-slist
	./test-pcap
	./test-mcast-msg
	./test-ws-origin
	./test-rtp-frame
	./test-rtp-reorder
	@echo -e "Test OK\n"

# Integration tests run a real jt-server, which needs capture privileges.
.PHONY: check-caps
check-caps: jt-server
	@if ! getcap ./jt-server | grep cap_net_raw | grep -q cap_net_admin; then \
		echo "Grant caps first: sudo setcap 'cap_net_raw,cap_net_admin,cap_sys_nice+ep' ./jt-server"; \
		exit 1; \
	fi

# Integration test for dynamic interface list (issue #51).
# Requires:
#   - jt-server already built with caps set
#   - passwordless sudo (for `ip link` ops creating/destroying dummy devices)
#   - python3 with the websockets module
# AddressSanitizer is enabled by the default debug CFLAGS; the test scans the
# server log for ASan errors before reporting success.
.PHONY: test-iface-recovery
test-iface-recovery: jt-server check-caps
	python3 ./test-iface-recovery.py --binary ./jt-server

# Integration test for netem rate-limit (issue #24). Verifies that set_netem
# applies the kernel rate via TCA_NETEM_RATE and round-trips through the
# websocket protocol. Same runtime requirements as test-iface-recovery.
.PHONY: test-rate-limit
test-rate-limit: jt-server check-caps
	python3 ./test-rate-limit.py --binary ./jt-server

# Integration test: malformed client messages must not crash the server,
# and set_netem must honour the interface allowlist. Same runtime
# requirements as test-iface-recovery.
.PHONY: test-malformed-messages
test-malformed-messages: jt-server check-caps
	python3 ./test-malformed-messages.py --binary ./jt-server

# Integration test: a capture being taken doesn't hold up the clients. Same
# runtime requirements as test-iface-recovery.
.PHONY: test-capture-thread
test-capture-thread: jt-server check-caps
	python3 ./test-capture-thread.py --binary ./jt-server

# Integration test: multicast groups on the interface reach the clients. Same
# runtime requirements as test-iface-recovery.
.PHONY: test-mcast
test-mcast: jt-server check-caps
	python3 ./test-mcast.py --binary ./jt-server

# Integration test: a client's video viewers are its own, and only it gets the
# replies about them. Same runtime requirements as test-iface-recovery.
.PHONY: test-webrtc-clients
test-webrtc-clients: jt-server check-caps
	python3 ./test-webrtc-clients.py --binary ./jt-server

# Integration test: websockets from other sites' pages are refused (see
# ws_origin.h).
.PHONY: test-ws-origin-server
test-ws-origin-server: jt-server check-caps
	python3 ./test-ws-origin.py --binary ./jt-server

# Integration test: jittertrap-cli decompresses and prints what the server
# sends. Build the client first (make -C ../cli-client).
.PHONY: test-cli-client
test-cli-client: jt-server check-caps
	python3 ./test-cli-client.py --binary ./jt-server --cli ../cli-client/jittertrap-cli

# Performance benchmark target - builds with optimization and SPEED_TEST
# Uses high stale threshold (1M) so consumers don't get marked stale during benchmark
bench-mq-mt: $(MQ_MT_TEST_SOURCES) $(MQ_TEST_HEADERS) $(MQ_HEADERS) $(MQ_DEPENDS)
	$(CC) -o bench-mq-mt $(MQ_MT_TEST_SOURCES) $(CFLAGS) -O2 -DSPEED_TEST -DMAX_DROPPED_BEFORE_STALE=1000000 $(DEFINES)

.PHONY: benchmark
benchmark: bench-mq-mt
	@echo "Running message queue benchmark (1M iterations, no sleeps)..."
	./bench-mq-mt

TOPTALK_TEST_SOURCES = test-toptalk.c timeywimey.c

test-toptalk: $(TOPTALK_LIB) $(TOPTALK_TEST_SOURCES)
	$(CC) -o test-toptalk $(TOPTALK_TEST_SOURCES) $(TOPTALK_LIB) $(INCLUDES) $(CFLAGS) -O0 $(DEFINES) -lpcap

# AddressSanitizer test targets
# These rebuild all tests with ASan instrumentation
# Note: UBSan (-fsanitize=undefined) can be added if libubsan is available
SANITIZER_FLAGS = -fsanitize=address -fno-omit-frame-pointer -g -O1

.PHONY: test-asan
test-asan: clean
	@echo "Building and running tests with AddressSanitizer..."
	$(MAKE) CFLAGS="$(CFLAGS) $(SANITIZER_FLAGS)" LDFLAGS="$(LDFLAGS) $(SANITIZER_FLAGS)" \
		test-mq test-mq-mt test-multi-mq test-slist test-pcap test-mcast-msg test-ws-origin test-rtp-frame test-rtp-reorder
	ASAN_OPTIONS=detect_leaks=0 ./test-mq >/dev/null
	ASAN_OPTIONS=detect_leaks=0 ./test-mq-mt
	ASAN_OPTIONS=detect_leaks=0 ./test-multi-mq >/dev/null
	ASAN_OPTIONS=detect_leaks=0 ./test-slist
	ASAN_OPTIONS=detect_leaks=0 ./test-pcap
	ASAN_OPTIONS=detect_leaks=0 ./test-mcast-msg
	ASAN_OPTIONS=detect_leaks=0 ./test-ws-origin
	ASAN_OPTIONS=detect_leaks=0 ./test-rtp-frame
	ASAN_OPTIONS=detect_leaks=0 ./test-rtp-reorder
	@echo "ASan tests passed!"

.PHONY: clean
clean:
	rm $(PROG) $(PROG).install .pkglibdir *.o || true
	rm test-mq test-mq-mt test-multi-mq test-pcap test-mcast-msg test-ws-origin test-rtp-frame test-rtp-reorder bench-mq-mt || true
	rm *.gcno *.gcov *.gcda || true
