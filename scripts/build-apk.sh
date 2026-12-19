#!/bin/sh
# Build the jittertrap .apk for the Alpine release this runs on, install it,
# and check that it works.
#
# Meant for a throwaway container: it installs packages and creates a
# signing key. Run as root from the top of a checkout that has its
# submodules, e.g.
#
#   podman run --rm -v "$PWD:/src:Z" -w /src alpine:3.25 scripts/build-apk.sh dist
#
# The package lands in OUTDIR as jittertrap-<version>-r<rel>_alpine<release>_<arch>.apk
set -eu

out=${1:?usage: $0 OUTDIR}

# Keep the package index: abuild before Alpine 3.25 installs the build
# dependencies from it.
apk update
apk add alpine-sdk
# The tree may belong to another uid (a bind mount, a CI workspace). Trust
# it for this run only, not in root's global git config.
export GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=safe.directory GIT_CONFIG_VALUE_0='*'

# abuild signs the package and the index of the repository it builds into
# with a throwaway key, trusted here so the index can be built (-i would need
# doas). Users install the package with --allow-untrusted, as below.
export ABUILD_USERDIR=$(mktemp -d)
abuild-keygen -a -n
cp "$ABUILD_USERDIR"/*.rsa.pub /etc/apk/keys/
repo=$(mktemp -d)
cd packaging/alpine
abuild -F -r -P "$repo"
rm -rf src pkg
cd - >/dev/null

. /etc/os-release
arch=$(apk --print-arch)
built=$(echo "$repo"/*/"$arch"/jittertrap-[0-9]*.apk)
dest="$out/$(basename "$built" .apk)_alpine${VERSION_ID%.*}_$arch.apk"
mkdir -p "$out"
cp "$built" "$dest"

apk add --allow-untrusted "$built"
scripts/smoke-test.sh /usr/lib/jittertrap
test -x /etc/init.d/jittertrap && test -L /etc/init.d/jittertrap-monitor
echo "OK: $dest"
