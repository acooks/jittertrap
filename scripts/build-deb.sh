#!/bin/sh
# Build the jittertrap .deb for the Debian or Ubuntu release this runs on,
# install it, and check that it works.
#
# Meant for a throwaway container: it installs packages. Run as root from the
# top of a checkout that has its submodules, e.g.
#
#   podman run --rm -v "$PWD:/src:Z" -w /src ubuntu:24.04 scripts/build-deb.sh dist
#
# The package lands in OUTDIR as jittertrap_<version>_<distro><release>_<arch>.deb
set -eu

out=${1:?usage: $0 OUTDIR}

export DEBIAN_FRONTEND=noninteractive
apt-get update
apt-get install -y --no-install-recommends build-essential
apt-get build-dep -y --no-install-recommends ./

# The tree may belong to another uid (a bind mount, a CI workspace). Trust
# it for this run only, not in root's global git config.
export GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=safe.directory GIT_CONFIG_VALUE_0='*'

dpkg-buildpackage -b -us -uc

. /etc/os-release
ver=$(dpkg-parsechangelog -S Version)
arch=$(dpkg --print-architecture)
deb="$out/jittertrap_${ver}_${ID}${VERSION_ID}_${arch}.deb"
mkdir -p "$out"
mv "../jittertrap_${ver}_${arch}.deb" "$deb"

apt-get install -y --no-install-recommends "$(realpath "$deb")"
scripts/smoke-test.sh /usr/lib/jittertrap
test "$(dpkg -L jittertrap | grep -c '/systemd/system/jittertrap.*\.service$')" = 2
echo "OK: $deb"
