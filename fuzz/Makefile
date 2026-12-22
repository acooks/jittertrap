# Fuzz what jt-server and jittertrap-cli take from outside, with libFuzzer
# (needs clang): captured packets (fuzz-packet), the IGMP messages in
# them (fuzz-igmp) and websocket messages (fuzz-message), under ASan and UBSan.
#
#   make -C fuzz              build the fuzzers and their seed corpora
#   make -C fuzz check        replay the inputs that once crashed (regress/)
#   make -C fuzz run          check, then fuzz each for FUZZ_TIME seconds
#                             (default 60)
#
# New inputs that reach new code go in work/; crashes in crash-* files here.
# Once fixed, add a crash to regress/<fuzzer>/, so check replays it.

include ../make.config

CC = clang
FUZZ_TIME ?= 60
FUZZ_CFLAGS = -g -O1 -fno-omit-frame-pointer -std=gnu11 \
	-fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined \
	-DMAX_FLOW_COUNT=$(MAX_FLOW_COUNT) -DINTERVAL_COUNT=$(INTERVAL_COUNT) \
	-DMAX_IFACE_LEN=$(MAX_IFACE_LEN)

TOPTALK = ../deps/toptalk
TOPTALK_SRC = $(addprefix $(TOPTALK)/,decode.c igmp.c intervals.c intervals_user.c \
	mcast_table.c rtsp_tap.c tcp_rtt.c tcp_window.c timeywimey.c video_detect.c \
	video_metrics.c)
MESSAGES_SRC = $(wildcard ../messages/src/*.c)

FUZZERS = fuzz-packet fuzz-igmp fuzz-message

.PHONY: all check run clean
all: $(FUZZERS) corpus/packet corpus/igmp corpus/message

fuzz-packet: fuzz_packet.c $(TOPTALK_SRC) $(wildcard $(TOPTALK)/*.h)
	$(CC) $(FUZZ_CFLAGS) -I$(TOPTALK) fuzz_packet.c $(TOPTALK_SRC) \
		-lpcap -lpthread -lm -o $@

IGMP_SRC = $(addprefix $(TOPTALK)/,igmp.c mcast_table.c)

fuzz-igmp: fuzz_igmp.c $(IGMP_SRC) $(IGMP_SRC:.c=.h)
	$(CC) $(FUZZ_CFLAGS) -I$(TOPTALK) fuzz_igmp.c $(IGMP_SRC) -o $@

fuzz-message: fuzz_message.c $(MESSAGES_SRC) $(wildcard ../messages/include/*.h)
	$(CC) $(FUZZ_CFLAGS) -I../messages/include fuzz_message.c \
		$(MESSAGES_SRC) $(shell pkg-config --cflags --libs jansson) -lz \
		-o $@

# Seeds: well-formed inputs to start from
corpus/packet: make-packet-seeds.py
	python3 make-packet-seeds.py $@

corpus/igmp: make-packet-seeds.py
	python3 make-packet-seeds.py --igmp $@

corpus/message: message-seeds.c $(MESSAGES_SRC)
	$(CC) -g -std=gnu11 -DMAX_IFACE_LEN=$(MAX_IFACE_LEN) \
		-I../messages/include message-seeds.c $(MESSAGES_SRC) \
		$(shell pkg-config --cflags --libs jansson) -lz -o message-seeds
	mkdir -p $@ && ./message-seeds $@

check: all
	@for f in $(FUZZERS); do \
		d=regress/$${f#fuzz-}; \
		[ -d $$d ] || continue; \
		./$$f $$d/* || exit 1; \
	done

run: check
	@for f in $(FUZZERS); do \
		mkdir -p work/$${f#fuzz-} && \
		./$$f -max_total_time=$(FUZZ_TIME) -print_final_stats=1 \
			work/$${f#fuzz-} corpus/$${f#fuzz-} || exit 1; \
	done

# Leaves corpus/ and work/: the seeds are rewritten in place, and work/ is
# what fuzzing has found so far
clean:
	rm -f $(FUZZERS) message-seeds crash-* leak-* timeout-* oom-*
