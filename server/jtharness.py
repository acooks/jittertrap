"""Shared helpers for jt-server integration tests.

Starts a jt-server under test, connects websocket clients, manages dummy
interfaces and scans the server log for sanitizer reports.
"""

import asyncio
import json
import os
import re
import signal
import socket
import subprocess
import sys
import zlib
from contextlib import asynccontextmanager
from pathlib import Path

try:
    import websockets
except ImportError:
    print("Error: websockets module not found. Install with: pip install websockets")
    sys.exit(2)

# Memory errors and UB fail a test; LeakSanitizer reports are shown but
# don't fail it (the server has known leaks on interface switches).
SANITIZER_ERRORS = ("ERROR: AddressSanitizer", "runtime error:")
LEAK_MARKER = "ERROR: LeakSanitizer"


def sh(cmd, check=False):
    r = subprocess.run(cmd, shell=True, capture_output=True, text=True)
    if check and r.returncode != 0:
        raise RuntimeError(f"{cmd!r} failed: {r.stderr}")
    return r


def ensure_iface(name):
    sh(f"sudo -n ip link del {name} 2>/dev/null")
    sh(f"sudo -n ip link add {name} type dummy", check=True)
    sh(f"sudo -n ip link set {name} up", check=True)


def remove_iface(name):
    sh(f"sudo -n ip link del {name} 2>/dev/null")


def port_listening(port):
    with socket.socket() as s:
        return s.connect_ex(("127.0.0.1", port)) == 0


def stop(proc):
    """SIGINT (the server's clean-shutdown signal, so ASan can report leaks),
    then SIGKILL if it doesn't exit."""
    for sig, timeout in ((signal.SIGINT, 5), (signal.SIGKILL, 3)):
        if proc.poll() is not None:
            return
        try:
            os.killpg(proc.pid, sig)
            proc.wait(timeout=timeout)
        except (ProcessLookupError, subprocess.TimeoutExpired):
            pass


class SanitizerError(RuntimeError):
    """The server log gained a memory-error/UB report during shutdown."""


class ServerLog:
    """The server's stdout/stderr log, read incrementally so each sanitizer
    report is returned once (the teardown check sees only new text)."""

    def __init__(self, path):
        self.path = path
        self._offset = 0

    def new_report(self):
        """Memory-error/UB report written since the last call, or None.
        Leak reports are echoed to stdout but not returned."""
        with open(self.path) as f:
            f.seek(self._offset)
            text = f.read()
            self._offset = f.tell()
        leak = text.find(LEAK_MARKER)
        if leak >= 0:
            print("note: LeakSanitizer report (not a failure):\n" + text[leak:leak + 600])
        for marker in SANITIZER_ERRORS:
            idx = text.find(marker)
            if idx >= 0:
                return text[max(0, idx - 200):idx + 2000]
        return None

    def tail(self, n=60):
        with open(self.path) as f:
            return "".join(f.readlines()[-n:])


@asynccontextmanager
async def server(binary, port, allowed, tag, extra_args=()):
    """Start jt-server; yield (ServerLog, proc); stop it on exit.

    On a clean exit from the block the server is stopped with SIGINT and any
    memory-error/UB report not yet seen via log.new_report() raises
    SanitizerError, so teardown-time reports aren't missed."""
    # Otherwise the readiness check below would find the other listener and
    # the test would talk to the wrong server.
    if port_listening(port):
        raise RuntimeError(f"port {port} is already in use; pass a different --port")
    log = ServerLog(f"/tmp/jts-{tag}-{os.getpid()}.log")
    env = os.environ.copy()
    env.setdefault("ASAN_OPTIONS", "detect_leaks=1:halt_on_error=0:exitcode=23")
    with open(log.path, "w") as out:
        proc = subprocess.Popen([binary, "-p", str(port), "-a", allowed, *extra_args],
                                stdout=out, stderr=subprocess.STDOUT, env=env,
                                preexec_fn=os.setpgrp)
    try:
        for _ in range(50):
            if proc.poll() is not None:
                sys.stderr.write(log.tail(200))
                raise RuntimeError("server exited during startup")
            if port_listening(port):
                break
            await asyncio.sleep(0.05)
        else:
            raise RuntimeError(f"server not listening on {port} after 2.5s")
        yield log, proc
    finally:
        stop(proc)
    report = log.new_report()
    if report:
        raise SanitizerError(report)


def ws_connect(port, origin=None):
    """Open a websocket to jt-server using its subprotocol, sending an
    Origin header only if one is given (as a browser would)."""
    return websockets.connect(f"ws://localhost:{port}/", subprotocols=["jittertrap"],
                              compression=None, origin=origin)


def ws_dictionary():
    """The compression dictionary, from the C source."""
    src = (Path(__file__).parent / "../messages/src/jt_ws_compress.c").read_text()
    body = src.split("jt_ws_dictionary[] =", 1)[1].split(";\n", 1)[0]
    body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
    return "".join(json.loads(s) for s in re.findall(r'"(?:\\.|[^"\\])*"', body)).encode()


WS_DICTIONARY = ws_dictionary()


def parse_frame(raw):
    """The message in a websocket frame from the server: JSON text, or raw
    deflate after a header byte in a binary frame."""
    if isinstance(raw, bytes):
        raw = zlib.decompressobj(-zlib.MAX_WBITS, zdict=WS_DICTIONARY).decompress(raw[1:])
    return json.loads(raw)
