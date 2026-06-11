include $(TOPDIR)/rules.mk

LUCI_TITLE:=LuCI support for JitterTrap
LUCI_DESCRIPTION:=Configure the JitterTrap network measurement daemon and open its web UI.
LUCI_DEPENDS:=+jittertrap
LUCI_PKGARCH:=all

PKG_MAINTAINER:=Andrew Cooks <acooks@gmail.com>
PKG_LICENSE:=GPL-2.0

include $(TOPDIR)/feeds/luci/luci.mk

# call BuildPackage - OpenWrt buildroot signature
