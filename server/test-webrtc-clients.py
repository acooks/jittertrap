#!/usr/bin/env python3
"""Integration test: each client's video viewers are its own (issue #126).

The answer to a WebRTC offer, or the error, goes only to the client that made
it; other clients can't stop its viewer; its viewers are closed when it
disconnects; and the server stops cleanly with a viewer open.

Requires: jt-server built with ENABLE_WEBRTC_PLAYBACK and able to capture
(root or setcap), passwordless sudo for `ip link`, python3 with the
websockets module.
"""

import argparse
import asyncio
import json
import signal
import sys

from jtharness import (SanitizerError, ensure_iface, parse_frame, remove_iface, server,
                       ws_connect)

IFACE = "jt-webrtc"
MAX_VIEWERS = 8  # webrtc_bridge.c
H264, H265 = 0, 3  # rtcCodec
SDP = "\r\n".join([
    "v=0", "o=- 1 2 IN IP4 127.0.0.1", "s=-", "t=0 0", "a=group:BUNDLE 0",
    "m=video 9 UDP/TLS/RTP/SAVPF 96", "c=IN IP4 0.0.0.0", "a=rtcp-mux",
    "a=ice-ufrag:abcd", "a=ice-pwd:abcdefghijklmnopqrstuvwx",
    "a=fingerprint:sha-256 " + ":".join(["AB"] * 32),
    "a=setup:actpass", "a=mid:0", "a=recvonly", "a=rtpmap:96 H264/90000",
    "a=fmtp:96 packetization-mode=1;profile-level-id=42e01f", ""])


async def video_messages(ws, seconds):
    """The WebRTC messages that arrive within a time"""
    found = []
    try:
        async with asyncio.timeout(seconds):
            while True:
                m = parse_frame(await ws.recv())
                if m["msg"].startswith(("webrtc_", "video_")):
                    found.append(m)
    except TimeoutError:
        return found


async def offer(ws, codec=H264):
    await ws.send(json.dumps({"msg": "webrtc_offer", "p": {
        "fkey": "test", "ssrc": 1, "codec": codec, "sdp": SDP}}))


async def stop(ws, viewer_id):
    await ws.send(json.dumps({"msg": "webrtc_stop", "p": {"viewer_id": viewer_id}}))


async def run(binary, port):
    failures = []

    def check(ok, what):
        print(("PASS" if ok else "FAIL") + f": {what}")
        if not ok:
            failures.append(what)

    def is_only(msgs, kind, code=None):
        return ([m["msg"] for m in msgs] == [kind]
                and (code is None or msgs[0]["p"]["code"] == code))

    async with server(binary, port, IFACE, "webrtc") as (_, proc):
        async with ws_connect(port) as a, ws_connect(port) as b:
            await offer(a, H265)
            ma, mb = await asyncio.gather(video_messages(a, 1.5), video_messages(b, 1.5))
            check(is_only(ma, "video_error", "codec_unsupported"), "the error reaches its client")
            check(mb == [], "the error doesn't reach another client")

            # a takes every slot
            for _ in range(MAX_VIEWERS):
                await offer(a)
            ma, mb = await asyncio.gather(video_messages(a, 1.5), video_messages(b, 1.5))
            ids = {m["p"]["viewer_id"] for m in ma if m["msg"] == "webrtc_answer"}
            check(len(ids) == MAX_VIEWERS, "every answer reaches its client")
            check(mb == [], "the answers don't reach another client")

            for i in range(MAX_VIEWERS):
                await stop(b, i)
            await offer(b)
            check(is_only(await video_messages(b, 1), "video_error", "no_slots"),
                  "a client can't stop another's viewers")

            await stop(a, 3)
            await asyncio.sleep(0.3)
            await offer(b)
            check(is_only(await video_messages(b, 1), "webrtc_answer"),
                  "a client can stop its own viewer")

            a.transport.abort()  # as when a browser goes away
            await asyncio.sleep(0.5)
            for _ in range(MAX_VIEWERS - 1):
                await offer(b)
            mb = await video_messages(b, 1.5)
            check([m["msg"] for m in mb] == ["webrtc_answer"] * (MAX_VIEWERS - 1),
                  "disconnecting closes a client's viewers")

            proc.send_signal(signal.SIGINT)
            for _ in range(50):
                if proc.poll() is not None:
                    break
                await asyncio.sleep(0.1)
            # Not its exit status: LeakSanitizer fails on a setcap binary
            check(proc.returncode is not None, "the server stops with viewers open")
    return failures


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--binary", default="./jt-server")
    ap.add_argument("--port", type=int, default=8765)
    args = ap.parse_args()
    ensure_iface(IFACE)
    try:
        failures = asyncio.run(run(args.binary, args.port))
    except SanitizerError as e:
        print(f"FAIL: sanitizer report\n{e}")
        return 1
    finally:
        remove_iface(IFACE)
    print("FAILED" if failures else "All tests passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
