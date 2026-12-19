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
# One binary per ldd, as musl's checks only its first argument. A missing
# library makes musl's ldd fail; glibc's prints "not found".
for bin in /usr/bin/jt-server /usr/bin/jittertrap-cli; do
	libs=$(ldd "$bin" 2>&1) || { echo "$libs"; exit 1; }
	if echo "$libs" | grep 'not found\|libasan'; then
		exit 1
	fi
done
jt-server -h 2>&1 | grep -q '/usr/share/jittertrap/html'
test -f /usr/share/jittertrap/html/index.html
