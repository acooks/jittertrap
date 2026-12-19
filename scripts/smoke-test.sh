#!/bin/sh
# Check an installed jittertrap package: the service user exists, jt-server
# loads its private libdatachannel from LIBDIR, nothing is missing or built
# with ASan, and the web root it was built for is populated.
#
# usage: scripts/smoke-test.sh LIBDIR    e.g. /usr/lib/jittertrap
set -eu

libdir=${1:?usage: $0 LIBDIR}

getent passwd jittertrap >/dev/null
ldd /usr/bin/jt-server | grep -q "=> $libdir/libdatachannel"
if ldd /usr/bin/jt-server /usr/bin/jittertrap-cli | grep 'not found\|libasan'; then
	exit 1
fi
jt-server -h 2>&1 | grep -q '/usr/share/jittertrap/html'
test -f /usr/share/jittertrap/html/index.html
