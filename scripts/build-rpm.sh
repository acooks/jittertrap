#!/bin/sh
# Build the jittertrap RPM for the Fedora or EL release this runs on,
# install it, and check that it works.
#
# Meant for a throwaway container: it installs packages. Run as root from the
# top of a checkout that has its submodules, e.g.
#
#   podman run --rm -v "$PWD:/src:Z" -w /src fedora:44 scripts/build-rpm.sh dist
#
# The package lands in OUTDIR as jittertrap-<version>-<release>.<dist>.<arch>.rpm
set -eu

out=${1:?usage: $0 OUTDIR}
spec=packaging/rpm/jittertrap.spec

. /etc/os-release
# EL (ID_LIKE also lists fedora): libwebsockets is in EPEL, some -devel
# packages are in CRB, and builddep is in dnf-plugins-core. Fedora's
# image has builddep already.
case " $ID ${ID_LIKE:-} " in
*" rhel "*)
	dnf -y install epel-release dnf-plugins-core
	dnf config-manager --set-enabled crb
	;;
esac
dnf -y install rpm-build
dnf -y builddep "$spec"

# The tree may belong to another uid (a bind mount, a CI workspace). Trust
# it for this run only, not in root's global git config.
export GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=safe.directory GIT_CONFIG_VALUE_0='*'

rpmdir=$(mktemp -d)
rpmbuild -bb --build-in-place --define "_rpmdir $rpmdir" "$spec"
built=$(echo "$rpmdir"/*/jittertrap-*.rpm)
mkdir -p "$out"
cp "$built" "$out/"
built="$out/$(basename "$built")"

dnf -y install "$built"
scripts/smoke-test.sh "$(rpm --eval '%{_libdir}')/jittertrap"
test "$(rpm -ql jittertrap | grep -c '/systemd/system/jittertrap.*\.service$')" = 2
echo "OK: $built"
