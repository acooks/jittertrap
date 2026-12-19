#!/usr/bin/env python3
"""Integration test: jittertrap-cli reads what jt-server sends.

The server compresses most messages (see messages/include/jt_ws_compress.h),
so the client must decompress them and print the stats in them, with no
errors; and exit when the server goes away.

Requires: jt-server able to capture (root or setcap), python3 with the
websockets module (for the harness).
"""

import argparse
import asyncio
import signal
import subprocess
import sys

from jtharness import SanitizerError, server

SECONDS = 3


def start_client(cli, port):
    return subprocess.Popen([cli, "-p", str(port), "localhost"],
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)


async def run(binary, cli, port):
    problems = []
    async with server(binary, port, "lo", "cli-client") as (log, proc):
        client = start_client(cli, port)
        # Stays connected until the server stops
        orphan = start_client(cli, port)
        await asyncio.sleep(SECONDS)
        client.send_signal(signal.SIGINT)
        out, err = client.communicate(timeout=10)
        if proc.poll() is not None:
            problems.append("server exited")
    try:
        orphan.communicate(timeout=10)
        if orphan.returncode != 1:
            problems.append(f"client exited with {orphan.returncode} when the server stopped")
    except subprocess.TimeoutExpired:
        orphan.kill()
        problems.append("client still running after the server stopped")

    stats = out.count("T: ")
    if stats < SECONDS * 10:
        problems.append(f"only {stats} stats messages printed in {SECONDS} s")
    for line in ("Iface list: ", "Selected Iface lo", "Sampling period: "):
        if line not in out:
            problems.append(f"no {line!r} line")
    errors = [l for l in err.splitlines()
              if "error" in l.lower() or "can't" in l or "dropped" in l or "failed" in l]
    if errors:
        problems.append("errors:\n" + "\n".join(errors[:5]))
    if client.returncode != 0:
        problems.append(f"client exited with {client.returncode} when interrupted")
    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", default="./jt-server")
    parser.add_argument("--cli", default="../cli-client/jittertrap-cli")
    parser.add_argument("--port", type=int, default=8769)
    args = parser.parse_args()
    try:
        problems = asyncio.run(run(args.binary, args.cli, args.port))
    except SanitizerError as e:
        problems = ["sanitizer report at server shutdown:\n" + str(e)]
    for p in problems:
        print("FAIL: " + p.replace("\n", "\n      "))
    if problems:
        return 1
    print("jittertrap-cli test passed.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
