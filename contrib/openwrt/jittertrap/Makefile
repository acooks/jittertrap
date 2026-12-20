include $(TOPDIR)/rules.mk

# This feed lives in the JitterTrap repository (contrib/openwrt) and builds
# the source it comes with: add it with src-git --root=contrib/openwrt, or
# src-link to a checkout. So no download, and the version is the checkout's.
JT_SRC:=$(abspath $(CURDIR)/../../..)

PKG_NAME:=jittertrap
PKG_VERSION:=$(shell cat $(JT_SRC)/VERSION)
PKG_RELEASE:=1

PKG_MAINTAINER:=Andrew Cooks <acooks@rationali.st>
PKG_LICENSE:=GPL-2.0-only
PKG_LICENSE_FILES:=LICENSE

PKG_BUILD_PARALLEL:=1
# What the package builds from; rebuild when it changes
JT_SRC_PATHS:=$(addprefix $(JT_SRC)/,LICENSE VERSION make.config messages \
	server html5-client scripts deps/toptalk)
PKG_FILE_DEPENDS:=$(JT_SRC_PATHS)

include $(INCLUDE_DIR)/package.mk

define Package/jittertrap
  SECTION:=net
  CATEGORY:=Network
  TITLE:=Network jitter and latency measurement
  URL:=https://github.com/acooks/jittertrap
  DEPENDS:=+libwebsockets-openssl +jansson +libpcap +libcap +zlib +libnl-core +libnl-route \
	+kmod-netem +libatomic +procd-ujail
  USERID:=jittertrap=387:jittertrap=387
endef

define Package/jittertrap/description
  JitterTrap measures network throughput, packet gaps and jitter, and the
  top talkers, live in a web browser, and can impair traffic (delay, jitter,
  loss, rate) to test applications. This package contains jt-server and its
  web UI, served on port 8080.
endef

define Package/jittertrap/conffiles
/etc/config/jittertrap
endef

# No WebRTC video playback: it needs the bundled C++ libdatachannel. No
# CFLAGS_OPT (-D_FORTIFY_SOURCE=2, and -flto for messages): OpenWrt's CFLAGS
# set the optimisation and _FORTIFY_SOURCE.
# toptalk's 64-bit atomics are calls into libatomic on some 32-bit CPUs
# (MIPS32)
TARGET_LDFLAGS += -Wl,--as-needed -latomic

JT_MAKE_FLAGS = \
	BUILD_TYPE=release \
	CFLAGS_OPT= \
	ENABLE_WEBRTC_PLAYBACK=0

define Build/Prepare
	$(INSTALL_DIR) $(PKG_BUILD_DIR)/deps
	$(CP) $(filter-out %/deps/toptalk,$(JT_SRC_PATHS)) $(PKG_BUILD_DIR)/
	$(CP) $(JT_SRC)/deps/toptalk $(PKG_BUILD_DIR)/deps/
	# Not what the checkout built for the host
	$(MAKE) -C $(PKG_BUILD_DIR)/deps/toptalk clean >/dev/null 2>&1
	$(MAKE) -C $(PKG_BUILD_DIR)/messages clean >/dev/null 2>&1
	$(MAKE) -C $(PKG_BUILD_DIR)/server clean >/dev/null 2>&1
endef

define Build/Compile
	+$(MAKE_VARS) $(MAKE) $(PKG_JOBS) -C $(PKG_BUILD_DIR)/deps/toptalk toptalk.a $(MAKE_FLAGS) $(JT_MAKE_FLAGS)
	+$(MAKE_VARS) $(MAKE) $(PKG_JOBS) -C $(PKG_BUILD_DIR)/messages jt-messages.a $(MAKE_FLAGS) $(JT_MAKE_FLAGS)
	+$(MAKE_VARS) $(MAKE) $(PKG_JOBS) -C $(PKG_BUILD_DIR)/server jt-server $(MAKE_FLAGS) $(JT_MAKE_FLAGS)
	$(MAKE) -C $(PKG_BUILD_DIR)/html5-client $(JT_MAKE_FLAGS)
endef

define Package/jittertrap/install
	$(INSTALL_DIR) $(1)/usr/sbin
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/server/jt-server $(1)/usr/sbin/
	$(INSTALL_DIR) $(1)/etc/config
	$(INSTALL_CONF) ./files/jittertrap.config $(1)/etc/config/jittertrap
	$(INSTALL_DIR) $(1)/etc/init.d
	$(INSTALL_BIN) ./files/jittertrap.init $(1)/etc/init.d/jittertrap
	$(INSTALL_DIR) $(1)/etc/capabilities
	$(INSTALL_DATA) ./files/jittertrap.capabilities.json $(1)/etc/capabilities/jittertrap.json
	$(INSTALL_DIR) $(1)/usr/share/jittertrap/html
	$(CP) $(PKG_BUILD_DIR)/html5-client/output/* $(1)/usr/share/jittertrap/html/
endef

$(eval $(call BuildPackage,jittertrap))
