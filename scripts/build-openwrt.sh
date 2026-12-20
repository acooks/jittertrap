#!/bin/sh
# Build the OpenWrt packages (jittertrap and luci-app-jittertrap) with the
# OpenWrt SDK this runs in, from the checkout this script is in. Meant for
# the openwrt/sdk container images, which hold the SDK in /builder, e.g.
#
#   podman run --rm -v "$PWD:/src:ro" -v "$PWD/dist:/out" \
#     docker.io/openwrt/sdk:x86_64-25.12.6 /src/scripts/build-openwrt.sh /out
#
# No submodules needed: the packages leave out WebRTC playback. They land in
# OUTDIR as jittertrap-<version>-r<rel>_openwrt<release>_<arch>.apk and
# luci-app-jittertrap-<version>-r<rel>_openwrt<release>.apk; JT_LUCI=0
# leaves out the latter, which is the same for every architecture.
set -eu

out=${1:?usage: $0 OUTDIR}
src=$(cd "$(dirname "$0")/.." && pwd)
cd /builder

# The feed for this checkout, and the feeds its dependencies come from
grep -v '^src-git \(routing\|telephony\|video\) ' feeds.conf.default > feeds.conf
echo "src-link jittertrap $src/contrib/openwrt" >> feeds.conf
./scripts/feeds update -a
./scripts/feeds install -p jittertrap -a

make defconfig >/dev/null
pkgs=jittertrap
[ "${JT_LUCI:-1}" = 0 ] || pkgs="$pkgs luci-app-jittertrap"
for p in $pkgs; do
	# On failure, again one job at a time for a readable log
	make -j"$(nproc)" package/$p/compile || {
		make package/$p/compile V=s -j1
		exit 1
	}
done

# The SDK's release (25.12.6 -> 25.12) and package architecture
release=$(sed -n 's/^VERSION_NUMBER:=.*,\([0-9]*\.[0-9]*\).*/\1/p' include/version.mk)
arch=$(sed -n 's/^CONFIG_TARGET_ARCH_PACKAGES="\(.*\)"/\1/p' .config)
mkdir -p "$out"
for f in bin/packages/"$arch"/jittertrap/*.apk; do
	name=$(basename "$f" .apk)
	case $name in
	luci-app-*) dest=$out/${name}_openwrt$release.apk ;;	# any arch
	*) dest=$out/${name}_openwrt${release}_$arch.apk ;;
	esac
	cp "$f" "$dest"
	echo "OK: $dest"
done
