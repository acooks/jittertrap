#!/usr/bin/env python3
"""Integration test: multicast groups reach the clients (issue #69).

On a dummy interface, this machine joins and leaves groups and sends to one,
and queries are sent as a router would. The mcast messages must say so, come
about once a second however many clients there are, and start afresh on
another interface.

Requires: jt-server able to capture (root or setcap), passwordless sudo for
ip and python3, python3 with the websockets module.
"""

import argparse
import asyncio
import socket
import sys
import time

from jtharness import (SanitizerError, ensure_iface, parse_frame, remove_iface,
                       server, sh, ws_connect)

IFACE = "jt-mcast-test"
OTHER = "jt-mcast-other"
HOST = "198.51.100.1"
GROUP = "239.7.7.7"
SSM_GROUP = "232.7.7.7"
SOURCE = "10.9.9.9"
DATA_GROUP = "239.8.8.8"
IP_ADD_SOURCE_MEMBERSHIP = 39

# A v3 general query, every 60 s, robustness 2 (sent as root: a raw socket)
SEND_QUERY = f"""
import socket, struct
m = struct.pack("!BBH4sBBH", 0x11, 100, 0, bytes(4), 2, 60, 0)
s = sum(struct.unpack("!6H", m)); s = (s >> 16) + (s & 0xffff)
m = m[:2] + struct.pack("!H", ~s & 0xffff) + m[4:]
r = socket.socket(socket.AF_INET, socket.SOCK_RAW, 2)
r.setsockopt(0, socket.IP_MULTICAST_IF, socket.inet_aton("{HOST}"))
r.sendto(m, ("224.0.0.1", 0))
"""


class Client:
    def __init__(self, ws):
        self.ws = ws
        self.msgs = []  # (when, params)
        self.task = asyncio.create_task(self._read())

    async def _read(self):
        async for raw in self.ws:
            msg = parse_frame(raw)
            if msg["msg"] == "mcast":
                self.msgs.append((time.monotonic(), msg["p"]))

    async def wait(self, what, want, timeout=4):
        """The first message from now on for which want(params) is true."""
        seen = len(self.msgs)
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            for _, p in self.msgs[seen:]:
                if want(p):
                    return p
            await asyncio.sleep(0.05)
        last = self.msgs[-1][1] if self.msgs else None
        raise AssertionError(f"{what}: not within {timeout} s. Last message: {last}")


def group(p, addr):
    return next((g for g in p["groups"] if g["addr"] == addr), None)


def members(p, addr):
    g = group(p, addr)
    return g["members"] if g else []


async def check(port):
    host = socket.inet_aton(HOST)
    async with ws_connect(port) as ws, ws_connect(port) as ws2:
        c, c2 = Client(ws), Client(ws2)
        await ws.send('{"msg":"dev_select","p":{"iface":"%s"}}' % IFACE)
        await c.wait("capturing", lambda p: p["capturing"])

        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.setsockopt(0, socket.IP_MULTICAST_IF, host)
        s.setsockopt(0, socket.IP_ADD_MEMBERSHIP, socket.inet_aton(GROUP) + host)
        s.setsockopt(0, IP_ADD_SOURCE_MEMBERSHIP,
                     socket.inet_aton(SSM_GROUP) + host + socket.inet_aton(SOURCE))
        for _ in range(50):
            s.sendto(b"x" * 100, (DATA_GROUP, 5000))

        p = await c.wait("join", lambda p: members(p, GROUP) and members(p, SSM_GROUP)
                         and group(p, DATA_GROUP))
        m = members(p, GROUP)[0]
        assert m["addr"] == HOST and m["exclude"] and not m["sources"], m
        m = members(p, SSM_GROUP)[0]
        assert not m["exclude"] and m["sources"] == [SOURCE], m
        p = await c.wait("50 packets", lambda p: group(p, DATA_GROUP)["senders"][0]["packets"] == 50)
        sender = group(p, DATA_GROUP)["senders"][0]
        assert sender["addr"] == HOST and sender["bytes"] == 50 * 142, sender
        assert sender["unwanted"], sender  # nobody has joined it
        assert not p["queriers"], p["queriers"]
        print("ok: joins, one for a single source, and a sender's packets")

        sh(f"sudo -n python3 -c '{SEND_QUERY}'", check=True)
        p = await c.wait("querier", lambda p: p["queriers"])
        q = p["queriers"][0]
        assert (q["addr"], q["version"], q["interval_s"], q["in_charge"]) == (HOST, 3, 60, True), q
        print("ok: the querier and its interval")

        s.setsockopt(0, socket.IP_DROP_MEMBERSHIP, socket.inet_aton(GROUP) + host)
        await c.wait("leave", lambda p: not members(p, GROUP) and members(p, SSM_GROUP))
        print("ok: leave")

        for client in (c, c2):
            times = [t for t, _ in client.msgs if t > time.monotonic() - 4]
            gaps = [b - a for a, b in zip(times, times[1:])]
            assert gaps and 0.5 < min(gaps) and max(gaps) < 1.5, f"gaps {gaps}"
        print("ok: one message a second for each of two clients")

        await ws.send('{"msg":"dev_select","p":{"iface":"%s"}}' % OTHER)
        await c.wait("fresh start", lambda p: p["capturing"] and not group(p, SSM_GROUP)
                     and not p["queriers"])
        print("ok: another interface starts afresh")
        s.close()


async def run(args):
    for i in (IFACE, OTHER):
        ensure_iface(i)
    sh(f"sudo -n ip addr add {HOST}/24 dev {IFACE}", check=True)
    try:
        async with server(args.binary, args.port, f"{IFACE}:{OTHER}", "mcast") as (log, _):
            try:
                await check(args.port)
            except AssertionError as e:
                print(f"FAIL: {e}\n{log.tail(30)}")
                return 1
    except SanitizerError as e:
        print(f"FAIL: sanitizer report in server log\n{e}")
        return 1
    finally:
        for i in (IFACE, OTHER):
            remove_iface(i)
    print("All multicast integration tests passed.")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", default="./jt-server")
    parser.add_argument("--port", type=int, default=8771)
    return asyncio.run(run(parser.parse_args()))


if __name__ == "__main__":
    sys.exit(main())
