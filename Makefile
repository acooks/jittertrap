
include make.config

DEFINES += "-DMAX_FLOW_COUNT=$(MAX_FLOW_COUNT)"
DEFINES += "-DINTERVAL_COUNT=$(INTERVAL_COUNT)"
export DEFINES

SUBDIRS = deps/toptalk messages server cli-client html5-client docs
CLEANDIRS = $(SUBDIRS:%=clean-%)
TESTDIRS = $(SUBDIRS:%=test-%)
INSTALLDIRS = server cli-client html5-client

.PHONY: all $(SUBDIRS) help config

all: $(SUBDIRS)
	@echo "Done."

help:
	@echo "JitterTrap Build System"
	@echo "======================="
	@echo ""
	@echo "Targets:"
	@echo "  all                Build everything (default)"
	@echo "  clean              Remove build artifacts"
	@echo "  distclean          Also remove the bundled libdatachannel build"
	@echo "  install            Install to DESTDIR (default: /); run make first"
	@echo "  test               Run all tests"
	@echo "  config             Show current build configuration"
	@echo "  help               Show this help message"
	@echo "  deps-libdatachannel  Build bundled libdatachannel (for WebRTC)"
	@echo ""
	@echo "Analysis targets:"
	@echo "  cppcheck           Run cppcheck static analysis"
	@echo "  clang-analyze      Run clang static analyzer"
	@echo "  coverity-build     Create Coverity analysis archive"
	@echo "  coverage           Generate code coverage report"
	@echo ""
	@echo "Configuration:"
	@echo "  Override settings on command line or edit make.config"
	@echo "  Example: make SAMPLE_PERIOD_US=500 WEB_SERVER_PORT=8080"
	@echo ""
	@echo "  Run 'make config' to see current settings"

config:
	@echo "Current Build Configuration"
	@echo "==========================="
	@echo ""
	@echo "Branding:"
	@echo "  PRODUCT_BRANDING        = $(PRODUCT_BRANDING)"
	@echo ""
	@echo "Network Capture:"
	@echo "  SAMPLE_PERIOD_US        = $(SAMPLE_PERIOD_US) (sampling interval in microseconds)"
	@echo "  ALLOWED_IFACES          = $(ALLOWED_IFACES) (empty = all interfaces)"
	@echo "  MAX_IFACE_LEN           = $(MAX_IFACE_LEN)"
	@echo ""
	@echo "Web Server:"
	@echo "  WEB_SERVER_PORT         = $(WEB_SERVER_PORT)"
	@echo "  WEB_SERVER_DOCUMENT_ROOT= $(WEB_SERVER_DOCUMENT_ROOT)"
	@echo ""
	@echo "Web UI JavaScript:"
	@echo "  JQUERY_JS               = $(JQUERY_JS)"
	@echo "  MUSTACHE_JS             = $(MUSTACHE_JS)"
	@echo "  CBUFFER_JS              = $(CBUFFER_JS)"
	@echo "  BOOTSTRAP_JS            = $(BOOTSTRAP_JS)"
	@echo "  D3_JS                   = $(D3_JS)"
	@echo "  PAKO_JS                 = $(PAKO_JS)"
	@echo ""
	@echo "Performance:"
	@echo "  RT_CPU                  = $(RT_CPU) (CPU core for sampling thread)"
	@echo "  RT_CPU_TOPTALK          = $(RT_CPU_TOPTALK) (CPU core for packet capture threads)"
	@echo "  INTERVAL_COUNT          = $(INTERVAL_COUNT) (time intervals to track)"
	@echo "  MAX_FLOW_COUNT          = $(MAX_FLOW_COUNT) (max concurrent flows)"
	@echo ""
	@echo "Feature Flags:"
	@echo "  DISABLE_IMPAIRMENTS     = $(DISABLE_IMPAIRMENTS) (set to 1 to disable)"
	@echo "  DISABLE_PCAP            = $(DISABLE_PCAP) (set to 1 to disable)"
	@echo "  ENABLE_WEBRTC_PLAYBACK  = $(ENABLE_WEBRTC_PLAYBACK) (set to 1 to enable, requires libdatachannel)"

$(SUBDIRS):
	@echo "Making $@"
	@$(MAKE) --silent -C $@

# Build bundled libdatachannel for WebRTC support
# This is needed because Ubuntu 22.04 doesn't have libdatachannel,
# and Fedora's version has bugs affecting H.265 playback.
# install/.built-from holds the submodule commit last built; a different
# HEAD (including an uninitialised submodule) triggers a rebuild. After
# patching the submodule in place, delete that file to rebuild.
.PHONY: deps-libdatachannel
deps-libdatachannel:
	@cd deps/libdatachannel && \
	if [ -n "$(wildcard deps/libdatachannel/install/lib*/libdatachannel.so)" ] && \
	   [ "$$(cat install/.built-from 2>/dev/null)" = "$$(git rev-parse HEAD)" ]; then \
		echo "libdatachannel already built"; \
	else \
		echo "Building bundled libdatachannel..."; \
		git submodule update --init --recursive --depth 1 && \
		mkdir -p build && cd build && \
		cmake .. -DCMAKE_BUILD_TYPE=Release \
			-DCMAKE_INSTALL_PREFIX=../install \
			-DNO_WEBSOCKET=ON -DNO_EXAMPLES=ON -DNO_TESTS=ON && \
		$(MAKE) -j$$(nproc) && $(MAKE) install && cd .. && \
		git rev-parse HEAD > install/.built-from; \
	fi && \
	if [ "$$(git rev-parse HEAD)" != "$$(git -C ../.. rev-parse HEAD:deps/libdatachannel)" ]; then \
		echo "WARNING: deps/libdatachannel is not at the commit this repository pins;"; \
		echo "         run 'git submodule update deps/libdatachannel' to use it."; \
	fi

# Server depends on the bundled libdatachannel when WebRTC is enabled and
# LIBDATACHANNEL_DIR doesn't name another copy
ifeq ($(ENABLE_WEBRTC_PLAYBACK)$(LIBDATACHANNEL_DIR), 1)
server: | messages deps/toptalk deps-libdatachannel
else
server: | messages deps/toptalk
endif
cli-client: | messages

update-cbuffer:
	git subtree split --prefix deps/cbuffer --annotate='split ' --rejoin
	git subtree pull --prefix deps/cbuffer https://github.com/acooks/cbuffer.git master --squash

update-toptalk:
	git subtree split --prefix deps/toptalk --annotate='split ' --rejoin
	git subtree pull --prefix deps/toptalk https://github.com/acooks/toptalk.git master --squash


# Remember to add the coverity bin directory to your PATH
coverity-build: $(CLEANDIRS)
	cov-build --dir cov-int make messages server cli-client
	@tar caf jittertrap-coverity-build.lzma cov-int
	@echo Coverity build archive: jittertrap-coverity-build.lzma

coverity-clean:
	rm -rf cov-int jittertrap-coverity-build.lzma

cppcheck:
	cppcheck --enable=style,warning,performance,portability messages/ server/ cli-client/

clang-analyze:
	scan-build $(MAKE) messages server cli-client

coverage:
	CFLAGS="-fprofile-arcs -ftest-coverage" $(MAKE) clean test
	lcov -c --no-external -d server -d cli-client -d messages -o jittertrap.lcov


# distclean also removes the bundled libdatachannel build, which clean keeps
# because it is slow to rebuild. Packages build from here (dh_auto_clean runs
# distclean when it exists), so they never ship a library built elsewhere.
.PHONY: distclean
distclean: clean
	rm -rf deps/libdatachannel/build deps/libdatachannel/install

.PHONY: clean $(CLEANDIRS)
clean: $(CLEANDIRS)
$(CLEANDIRS):
	@echo "Cleaning $@"
	@$(MAKE) --silent -C $(@:clean-%=%) clean

# Copies what `make` built, like `cmake --install`: run make first. It never
# builds, so `sudo make install` writes nothing as root into the source tree.
install: override DESTDIR := $(abspath $(DESTDIR))
install:
	for d in $(INSTALLDIRS); do $(MAKE) -C $$d check-install || exit 1; done
	for d in $(INSTALLDIRS); do $(MAKE) -C $$d install DESTDIR=$(DESTDIR) || exit 1; done

test: $(TESTDIRS)

$(TESTDIRS):
	@echo "Test $@"
	@$(MAKE) --silent -C $(@:test-%=%) test

# AddressSanitizer testing
.PHONY: test-asan
test-asan:
	@echo "Running AddressSanitizer tests..."
	@$(MAKE) -C server test-asan
	@echo "All ASan tests passed!"

.PHONY: test-video-asan
test-video-asan:
	@echo "Running video AddressSanitizer tests..."
	@$(MAKE) -C server test-video-asan
	@echo "All video ASan tests passed!"

# Fuzzing targets
.PHONY: fuzz-build
fuzz-build:
	@echo "Building fuzz harnesses..."
	@$(MAKE) -C server/fuzz

.PHONY: fuzz
fuzz: fuzz-build
	@echo "Running fuzzer (press Ctrl+C to stop)..."
	@$(MAKE) -C server/fuzz run-fuzz-rtp

.PHONY: fuzz-quick
fuzz-quick: fuzz-build
	@echo "Running 60-second fuzz session..."
	@$(MAKE) -C server/fuzz fuzz-quick
