include $(TOPDIR)/rules.mk

PKG_NAME:=jittertrap
PKG_VERSION:=0.1
PKG_RELEASE:=1

PKG_SOURCE_URL:=https://github.com/acooks/jittertrap.git
PKG_SOURCE_PROTO:=git
PKG_SOURCE_DATE:=2026-05-14
PKG_SOURCE_VERSION:=30f707588df3f1f7e40a0b7b685f04ef8cf01e3c
# libdatachannel submodule is only needed for WebRTC playback, which is
# disabled below
PKG_SOURCE_SUBMODULES:=skip
PKG_MIRROR_HASH:=4e1016a6e2a48dc8c5e5f345b51d1c09d10bffbc2079dbeaf3f7099549df172c

PKG_MAINTAINER:=Andrew Cooks <acooks@gmail.com>
PKG_LICENSE:=GPL-2.0
PKG_LICENSE_FILES:=LICENSE

PKG_BUILD_PARALLEL:=1

include $(INCLUDE_DIR)/package.mk

define Package/jittertrap
  SECTION:=net
  CATEGORY:=Network
  TITLE:=Jitter and latency measurement tool
  URL:=https://github.com/acooks/jittertrap
  DEPENDS:=+libwebsockets-openssl +jansson +libpcap +libcap +zlib +libnl-core +libnl-route
  USERID:=jittertrap=387:jittertrap=387
endef

define Package/jittertrap/description
  Jittertrap is a tool for measuring and analyzing jitter and latency.
  This package contains the jt-server daemon and the html5 web client.
endef

define Package/jittertrap/conffiles
/etc/config/jittertrap
endef

# /var is tmpfs on OpenWrt, so move the document root to /usr/share
JT_DOCROOT:=/usr/share/jittertrap

# port 80 (upstream default) is taken by uhttpd/LuCI
JT_PORT:=8080

JT_MAKE_FLAGS = \
	$(MAKE_FLAGS) \
	BUILD_TYPE=release \
	ENABLE_WEBRTC_PLAYBACK=0 \
	WEB_SERVER_PORT=$(JT_PORT) \
	WEB_SERVER_DOCUMENT_ROOT=$(JT_DOCROOT)

define Build/Compile
	+$(MAKE_VARS) $(MAKE) $(PKG_JOBS) -C $(PKG_BUILD_DIR)/deps/toptalk toptalk.a $(JT_MAKE_FLAGS)
	+$(MAKE_VARS) $(MAKE) $(PKG_JOBS) -C $(PKG_BUILD_DIR)/messages jt-messages.a $(JT_MAKE_FLAGS)
	+$(MAKE_VARS) $(MAKE) $(PKG_JOBS) -C $(PKG_BUILD_DIR)/server jt-server $(JT_MAKE_FLAGS)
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
	$(INSTALL_DIR) $(1)$(JT_DOCROOT)
	$(CP) $(PKG_BUILD_DIR)/html5-client/output/* $(1)$(JT_DOCROOT)/
endef

$(eval $(call BuildPackage,jittertrap))
