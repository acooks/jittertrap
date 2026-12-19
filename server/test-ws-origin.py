#!/usr/bin/env python3
"""Integration test: jt-server refuses websockets opened by other sites.

A browser sends the page's origin with every websocket handshake. The
server must accept its own origin and clients that send no Origin (not
browsers), reject any other origin, and accept the extra origins given
with --allow-origin.

Requires: jt-server able to capture (root or setcap), python3 with the
websockets module.
"""

import argparse
import asyncio
import sys

from jtharness import SanitizerError, server, websockets, ws_connect

PROXY_ORIGIN = "https://jt.example.com:8443"


async def connects(port, origin):
    try:
        async with ws_connect(port, origin):
            return True
    except (websockets.exceptions.InvalidHandshake, OSError, EOFError):
        return False


def cases(port):
    """{extra server args: [(description, Origin header or None, accepted?)]}"""
    own = f"http://localhost:{port}"
    return {
        (): [
            ("no Origin (not a browser)", None, True),
            ("own origin", own, True),
            ("other site", "http://evil.example", False),
            ("same host, other port", "http://localhost:1", False),
            ("opaque origin", "null", False),
        ],
        ("--allow-origin", PROXY_ORIGIN): [
            ("--allow-origin lists it", PROXY_ORIGIN, True),
            ("own origin with --allow-origin", own, True),
            ("other site with --allow-origin", "http://evil.example", False),
        ],
    }


async def check(port, log, proc, origin, want):
    """Problems with one handshake, as a list of strings."""
    problems = []
    got = await connects(port, origin)
    if got != want:
        problems.append(f"{'accepted' if got else 'rejected'}, "
                        f"want {'accepted' if want else 'rejected'}")
    if proc.poll() is not None:
        problems.append("server exited")
    # Each origin appears once per server run, so its warning is this case's
    logged = origin is not None and f'Rejected websocket from Origin "{origin}"' in log.tail()
    if logged == want:
        problems.append("rejection warning " + ("unexpected" if want else "missing"))
    report = log.new_report()
    if report:
        problems.append("sanitizer report:\n" + report)
    return problems


async def run_all(binary, port):
    failed = 0
    for extra_args, group in cases(port).items():
        try:
            async with server(binary, port, "lo", "ws-origin", extra_args) as (log, proc):
                for desc, origin, want in group:
                    problems = await check(port, log, proc, origin, want)
                    print(f"{'FAIL' if problems else 'ok  '}: {desc}")
                    for p in problems:
                        print("      " + p.replace("\n", "\n      "))
                    failed += bool(problems)
        except SanitizerError as e:
            failed += 1
            print("FAIL: sanitizer report at server shutdown\n" + str(e))

    if failed:
        print(f"{failed} case(s) failed")
        return 1
    print("All websocket Origin tests passed.")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", default="./jt-server")
    parser.add_argument("--port", type=int, default=8768)
    args = parser.parse_args()
    return asyncio.run(run_all(args.binary, args.port))


if __name__ == "__main__":
    sys.exit(main())
