include $(TOPDIR)/rules.mk

LUCI_TITLE:=LuCI support for JitterTrap
LUCI_DESCRIPTION:=Configure the JitterTrap network measurement daemon and open its web UI.
LUCI_DEPENDS:=+jittertrap
LUCI_PKGARCH:=all

JT_SRC:=$(abspath $(CURDIR)/../../..)
PKG_VERSION:=$(shell cat $(JT_SRC)/VERSION)
PKG_RELEASE:=1

PKG_MAINTAINER:=Andrew Cooks <acooks@rationali.st>
PKG_LICENSE:=GPL-2.0-only

include $(TOPDIR)/feeds/luci/luci.mk

# call BuildPackage - OpenWrt buildroot signature
