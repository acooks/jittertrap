#!/usr/bin/env python3
"""Integration test: taking a capture doesn't hold up the clients.

A trigger waits for the post-trigger packets, then writes the file. Every
client must keep getting its messages meanwhile, and requests must still be
carried out in the order they came.

Requires: jt-server able to capture (root or setcap), passwordless sudo
for `ip link`/`tc`, python3 with the websockets module.
"""

import argparse
import asyncio
import json
import sys
import time

from jtharness import SanitizerError, ensure_iface, parse_frame, remove_iface, server, sh, ws_connect

IFACE = "jt-cap-test"
OTHER_IFACE = "jt-cap-other"
POST_TRIGGER_SEC = 2
MAX_GAP_SEC = 1.0


def config(duration):
    return json.dumps({"msg": "pcap_config", "p": {
        "enabled": 1, "max_memory_mb": 16, "duration_sec": duration,
        "pre_trigger_sec": 5, "post_trigger_sec": POST_TRIGGER_SEC}})


def dev_select(iface):
    return json.dumps({"msg": "dev_select", "p": {"iface": iface}})


def set_netem(iface, delay):
    return json.dumps({"msg": "set_netem", "p": {
        "dev": iface, "delay": delay, "jitter": 0, "loss": 0}})


TRIGGER = json.dumps({"msg": "pcap_trigger", "p": {"reason": "test"}})


async def collect(ws, events):
    async for raw in ws:
        events.append((time.monotonic(), parse_frame(raw)))


async def wait_for(events, matches, timeout):
    """The time of the first message that matches, or None"""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        for when, msg in list(events):
            if matches(msg):
                return when
        await asyncio.sleep(0.05)
    return None


def has_duration(sec):
    return lambda m: m["msg"] == "pcap_config" and m["p"]["duration_sec"] == sec


async def run(port):
    async with ws_connect(port) as a, ws_connect(port) as b:
        seen_a, seen_b = [], []
        tasks = [asyncio.create_task(collect(a, seen_a)),
                 asyncio.create_task(collect(b, seen_b))]
        try:
            await a.send(dev_select(IFACE))
            await a.send(config(11))
            if not await wait_for(seen_b, has_duration(11), 5):
                return "the first settings were not applied"
            await asyncio.sleep(1)

            start = time.monotonic()
            await a.send(TRIGGER)
            # More than can wait, as from many browsers at once
            for _ in range(80):
                await b.send(config(13))
                await b.send(dev_select(OTHER_IFACE))
                await b.send(TRIGGER)  # one of these waits, for OTHER_IFACE
            await b.send(config(12))
            await b.send(config(0))  # invalid: must not replace the last one
            ready = await wait_for(seen_b, lambda m: m["msg"] == "pcap_ready",
                                   POST_TRIGGER_SEC + 5)
            if not ready:
                return "no capture"
            if ready - start < POST_TRIGGER_SEC - 0.1:
                return f"the capture came after only {ready - start:.1f} s"
            applied = await wait_for(seen_b, has_duration(12), POST_TRIGGER_SEC + 5)
            if not applied:
                return "the settings sent during the capture were not applied"
            if applied < ready:
                return "the settings overtook the capture before them"

            switched = await wait_for(
                seen_b, lambda m: m["msg"] == "dev_select" and
                m["p"]["iface"] == OTHER_IFACE, 5)
            if not switched:
                return "the interface was not switched after the capture"
            if switched < ready:
                return "the interface was switched during the capture"

            captures = sum(m["msg"] == "pcap_ready" for _, m in seen_b)
            if captures != 2:
                return f"{captures} captures, not one for each interface"

            for name, seen in (("a", seen_a), ("b", seen_b)):
                times = [start] + [t for t, _ in seen if start < t < ready] + [ready]
                gap = max(y - x for x, y in zip(times, times[1:]))
                print(f"client {name}: longest silence {gap:.2f} s")
                if gap > MAX_GAP_SEC:
                    return f"client {name} got nothing for {gap:.1f} s"
        finally:
            for t in tasks:
                t.cancel()
    return None


async def finish_without_clients(port):
    """What waits for a capture is carried out though every client has left."""
    def netem():
        return "delay 7ms" in sh(f"sudo -n tc qdisc show dev {OTHER_IFACE}").stdout

    async with ws_connect(port) as ws:
        await ws.send(dev_select(IFACE))
        await asyncio.sleep(1)
        await ws.send(TRIGGER)
        await ws.send(dev_select(OTHER_IFACE))
        for delay in [*range(100, 200), 7]:  # more than can wait: the last counts
            await ws.send(set_netem(OTHER_IFACE, delay))
        await ws.send(set_netem(OTHER_IFACE, 10 ** 6))  # invalid
        await asyncio.sleep(0.5)
        if netem():
            return "the impairment went before the interface switch"
    await asyncio.sleep(POST_TRIGGER_SEC + 1)
    return None if netem() else "the impairment was not set after the capture"


async def stop_during_capture(port, proc):
    """Stopping mid-capture must neither hang nor crash."""
    async with ws_connect(port) as ws:
        await ws.send(TRIGGER)
        await asyncio.sleep(0.5)
        proc.terminate()
        try:
            await asyncio.wait_for(asyncio.to_thread(proc.wait), 4)
        except asyncio.TimeoutError:
            return "the server didn't stop during a capture"
    return None


async def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", default="./jt-server")
    parser.add_argument("--port", type=int, default=8769)
    args = parser.parse_args()

    ensure_iface(IFACE)
    ensure_iface(OTHER_IFACE)
    try:
        async with server(args.binary, args.port, f"{IFACE}:{OTHER_IFACE}", "capture") as (log, proc):
            error = (await run(args.port) or
                     await finish_without_clients(args.port) or
                     await stop_during_capture(args.port, proc))
            if error:
                print(log.tail())
    except SanitizerError as e:
        error = f"sanitizer report:\n{e}"
    finally:
        remove_iface(IFACE)
        remove_iface(OTHER_IFACE)
    print(f"FAIL: {error}" if error else "Capture thread test passed.")
    return 1 if error else 0


if __name__ == "__main__":
    sys.exit(asyncio.run(main()))
