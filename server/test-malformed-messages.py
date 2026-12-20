#!/usr/bin/env python3
"""Integration test: jt-server survives malformed client messages.

Every websocket client is untrusted. Each case sends one message on a
fresh connection, then checks that the server process is still alive,
still accepts connections, and that its (ASan) log has no sanitizer
report. Also checks that set_netem honours the interface allowlist.

Requires: jt-server able to capture (root or setcap), passwordless sudo
for `ip link`/`tc`, python3 with the websockets module.
"""

import argparse
import asyncio
import json
import socket
import sys
import time

from jtharness import SanitizerError, ensure_iface, remove_iface, server, sh, ws_connect

ALLOWED_IFACE = "jt-ws-ok"
OTHER_IFACE = "jt-ws-other"
# Allowed too, but can't be captured on: one is down, one doesn't exist
DOWN_IFACE = "jt-ws-down"
GONE_IFACE = "jt-ws-gone"
ALLOWED = f"{ALLOWED_IFACE}:{DOWN_IFACE}:{GONE_IFACE}"
# TEST-NET-1 (RFC 5737): routed out of the dummy ALLOWED_IFACE and dropped
TRAFFIC_NET = "192.0.2.1/24"
TRAFFIC_DST = "192.0.2.2"


def tc_has_netem(iface):
    return "netem" in sh(f"sudo -n tc qdisc show dev {iface}").stdout


def send_capture_traffic():
    """Push packets through the captured interface for a while, so they
    reach the pcap buffer even if capture only just started (it starts
    with the first client). A zero duration_sec divided by zero there."""
    # An earlier case may have left a netem qdisc here (on unfixed servers a
    # negative delay became ~71 minutes), which would hold our packets.
    sh(f"sudo -n tc qdisc del dev {ALLOWED_IFACE} root 2>/dev/null")
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        for _ in range(15):
            s.sendto(b"x" * 64, (TRAFFIC_DST, 9))
            time.sleep(0.1)
    return None


def no_netem_on(iface):
    """Hook: the rejected set_netem must not have reached the kernel."""
    def hook():
        return f"netem qdisc was applied to {iface}" if tc_has_netem(iface) else None
    return hook


# (description, message, optional hook). The hook runs (in a thread) after
# the message is sent, while the client is still connected; it returns an
# error string or None.
CASES = [
    ("set_netem without params", {"msg": "set_netem"}, None),
    ("set_netem with empty params", {"msg": "set_netem", "p": {}}, None),
    ("set_netem with non-object params", {"msg": "set_netem", "p": 7}, None),
    ("set_netem with non-string dev", {"msg": "set_netem", "p": {"dev": 1}}, None),
    ("set_netem missing numeric fields", {"msg": "set_netem", "p": {"dev": "lo"}}, None),
    ("set_netem with negative delay",
     {"msg": "set_netem", "p": {"dev": ALLOWED_IFACE, "delay": -1, "jitter": 0, "loss": 0}},
     no_netem_on(ALLOWED_IFACE)),
    ("set_netem outside the allowlist",
     {"msg": "set_netem", "p": {"dev": OTHER_IFACE, "delay": 100, "jitter": 0, "loss": 0}},
     no_netem_on(OTHER_IFACE)),
    ("dev_select without params", {"msg": "dev_select"}, None),
    ("dev_select with non-string iface", {"msg": "dev_select", "p": {"iface": []}}, None),
    ("dev_select an interface that doesn't exist",
     {"msg": "dev_select", "p": {"iface": GONE_IFACE}}, None),
    ("dev_select an interface that is down",
     {"msg": "dev_select", "p": {"iface": DOWN_IFACE}}, None),
    ("dev_select back to one that works",
     {"msg": "dev_select", "p": {"iface": ALLOWED_IFACE}}, None),
    ("pcap_trigger without params", {"msg": "pcap_trigger"}, None),
    ("pcap_config without params", {"msg": "pcap_config"}, None),
    ("pcap_config with zero duration",
     {"msg": "pcap_config", "p": {"enabled": 1, "max_memory_mb": 16, "duration_sec": 0,
                                  "pre_trigger_sec": 0, "post_trigger_sec": 0}},
     send_capture_traffic),
    ("pcap_config with duration that wraps uint32",
     {"msg": "pcap_config", "p": {"enabled": 1, "max_memory_mb": 16,
                                  "duration_sec": 2**32, "pre_trigger_sec": 0,
                                  "post_trigger_sec": 0}}, send_capture_traffic),
    ("pcap_config with huge memory",
     {"msg": "pcap_config", "p": {"enabled": 1, "max_memory_mb": 4095, "duration_sec": 10,
                                  "pre_trigger_sec": 1, "post_trigger_sec": 1}}, None),
    ("webrtc_offer without params", {"msg": "webrtc_offer"}, None),
    ("webrtc_ice without params", {"msg": "webrtc_ice"}, None),
    ("webrtc_stop without params", {"msg": "webrtc_stop"}, None),
    ("message type with known prefix", {"msg": "set_netemXYZ", "p": {}}, None),
    ("unknown message type", {"msg": "no_such_message", "p": {}}, None),
    ("not an object", [1, 2, 3], None),
]


async def send_one(port, msg, hook):
    """Send msg, then run hook while still connected: some effects only
    happen for connected clients (e.g. periodic pcap status updates)."""
    err = None
    try:
        async with ws_connect(port) as ws:
            await ws.send(json.dumps(msg))
            await asyncio.sleep(0.2)
            if hook:
                err = await asyncio.to_thread(hook)
    except Exception:
        pass  # the server may drop the connection; liveness is what counts
    return err


async def server_ok(port, proc):
    """Alive and still serving: a new client gets its initial messages."""
    if proc.poll() is not None:
        return False
    try:
        async with ws_connect(port) as ws:
            await asyncio.wait_for(ws.recv(), timeout=2)
        return True
    except Exception:
        return False


async def health(port, proc, log, problems):
    """problems, plus any sign the server is unwell, with the log tail."""
    if not await server_ok(port, proc):
        problems.append(f"server died (exit {proc.poll()})")
    report = log.new_report()
    if report:
        problems.append("sanitizer report:\n" + report)
    elif problems:
        problems.append("server log tail:\n" + log.tail(25))
    return problems


async def check_case(port, proc, log, msg, hook):
    err = await send_one(port, msg, hook)
    return await health(port, proc, log, [err] if err else [])


def report(desc, problems):
    """Print the outcome; True if it failed."""
    print(f"{'FAIL' if problems else 'ok  '}: {desc}")
    for p in problems:
        print("      " + p.replace("\n", "\n      "))
    return bool(problems)


async def none_allowed_present(binary, port):
    """Every allowed interface is missing when the first client connects:
    the server waits for one to appear."""
    async with server(binary, port, GONE_IFACE, "malformed-none") as (log, proc):
        problems = await health(port, proc, log, [])
    return report("no allowed interface present", problems)


async def run_all(binary, port):
    ensure_iface(ALLOWED_IFACE)
    ensure_iface(OTHER_IFACE)
    ensure_iface(DOWN_IFACE)
    sh(f"sudo -n ip link set {DOWN_IFACE} down", check=True)
    sh(f"sudo -n ip addr add {TRAFFIC_NET} dev {ALLOWED_IFACE}", check=True)
    failed = 0
    pending = list(CASES)
    try:
        # One server for all cases; start a fresh one after any failure so a
        # crash doesn't mask the cases after it.
        while pending:
            try:
                async with server(binary, port, ALLOWED, "malformed") as (log, proc):
                    while pending:
                        desc, msg, hook = pending.pop(0)
                        problems = await check_case(port, proc, log, msg, hook)
                        if report(desc, problems):
                            failed += 1
                            break
            except SanitizerError as e:
                failed += report("sanitizer report at server shutdown", [str(e)])
        try:
            failed += await none_allowed_present(binary, port)
        except SanitizerError as e:
            failed += report("sanitizer report at server shutdown", [str(e)])
    finally:
        remove_iface(ALLOWED_IFACE)
        remove_iface(OTHER_IFACE)
        remove_iface(DOWN_IFACE)

    if failed:
        print(f"{failed} case(s) failed")
        return 1
    print("All malformed-message tests passed.")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", default="./jt-server")
    parser.add_argument("--port", type=int, default=8767)
    args = parser.parse_args()
    return asyncio.run(run_all(args.binary, args.port))


if __name__ == "__main__":
    sys.exit(main())
