include ../make.config

LIB = jt-messages.a

DEFINES = -DMAX_IFACE_LEN=$(MAX_IFACE_LEN)

SOURCES = \
 src/jt_msg_stats.c \
 src/jt_msg_toptalk.c \
 src/jt_msg_mcast.c \
 src/jt_msg_list_ifaces.c \
 src/jt_msg_select_iface.c \
 src/jt_msg_netem_params.c \
 src/jt_msg_sample_period.c \
 src/jt_msg_set_netem.c \
 src/jt_msg_hello.c \
 src/jt_msg_pcap.c \
 src/jt_msg_video.c \
 src/jt_messages.c \
 src/jt_ws_compress.c \

HEADERS = \
 include/jt_message_types.h \
 include/jt_msg_stats.h \
 include/jt_msg_toptalk.h \
 include/jt_msg_mcast.h \
 include/jt_msg_list_ifaces.h \
 include/jt_msg_select_iface.h \
 include/jt_msg_netem_params.h \
 include/jt_msg_sample_period.h \
 include/jt_msg_set_netem.h \
 include/jt_msg_hello.h \
 include/jt_msg_pcap.h \
 include/jt_msg_video.h \
 include/jt_ws_compress.h \

OBJECTS += jt_msg_stats.o
OBJECTS += jt_msg_toptalk.o
OBJECTS += jt_msg_mcast.o
OBJECTS += jt_msg_list_ifaces.o
OBJECTS += jt_msg_select_iface.o
OBJECTS += jt_msg_netem_params.o
OBJECTS += jt_msg_sample_period.o
OBJECTS += jt_msg_set_netem.o
OBJECTS += jt_msg_hello.o
OBJECTS += jt_msg_pcap.o
OBJECTS += jt_msg_video.o
OBJECTS += jt_messages.o
OBJECTS += jt_ws_compress.o

INCLUDES = \
 -I . \
 -I include \
 -I ../deps/toptalk

# Build type: debug (default) or release
BUILD_TYPE ?= debug

CFLAGS_HARDENED = \
 -fPIC \
 -fstack-protector \
 --param ssp-buffer-size=4 \
 -fPIE -pie -Wl,-z,relro,-z,now \
 -Warray-bounds \
 -Wstringop-overflow

ifeq ($(BUILD_TYPE),release)
CFLAGS_OPT = -O2 -D_FORTIFY_SOURCE=2 -flto
CFLAGS_SANITIZER =
LDFLAGS_SANITIZER =
else
CFLAGS_OPT = -Og
CFLAGS_SANITIZER = -fsanitize=address -fno-omit-frame-pointer
LDFLAGS_SANITIZER = -fsanitize=address
endif

CFLAGS := -Wall -Wpedantic -std=c11 $(CFLAGS_OPT) -pthread $(CFLAGS_HARDENED) $(CFLAGS_SANITIZER) $(INCLUDES) $(DEFINES) $(PKGCONFIG_LIBNL) $(CFLAGS)
LDLIBS := -ljansson -lz $(LDFLAGS_SANITIZER) $(LDLIBS)

AR ?= gcc-ar

.PHONY: all
all: $(LIB) test-packing

$(OBJECTS): %.o: src/%.c include/%.h Makefile ../make.config
	$(COMPILE.c) $< -o $@


$(LIB): $(OBJECTS) Makefile
	$(AR) cr $(LIB) *.o


.PHONY: indent
indent:
	clang-format -style=file -i $(SOURCES) $(HEADERS)


.PHONY: test-packing
test-packing: $(LIB) test/test_messages.c
	$(CC) test/test_messages.c $(SOURCES) $(INCLUDES) -o $@ $(CFLAGS) -O0 $(LDLIBS) $(LDFLAGS) $(DEFINES)


.PHONY: test
test: test-packing
	@./test-packing >/dev/null && echo -e "Test OK\n"

.PHONY: clean
clean:
	rm $(LIB) *.o *.a test-packing || true
	rm *.gcno *.gcov *.gcda || true
