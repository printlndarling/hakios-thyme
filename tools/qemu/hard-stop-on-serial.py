#!/usr/bin/env python3
"""Kill the QEMU child only after observing a specific serial message."""
import argparse
import os
import selectors
import signal
import subprocess
import sys
import time


def run(seconds, marker, command):
    with subprocess.Popen(
        command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT
    ) as child, selectors.DefaultSelector() as selector:
        selector.register(child.stdout, selectors.EVENT_READ)
        deadline = time.monotonic() + seconds
        tail = b""
        try:
            while selector.select(max(0, deadline - time.monotonic())):
                chunk = os.read(child.stdout.fileno(), 65536)
                if not chunk:
                    break
                sys.stdout.buffer.write(chunk)
                sys.stdout.buffer.flush()
                serial = tail + chunk
                if marker in serial:
                    child.kill()
                    if child.wait() == -signal.SIGKILL:
                        print("qemu: child killed with SIGKILL after serial marker", flush=True)
                        return 0
                    break
                tail = serial[-len(marker):]
                if time.monotonic() >= deadline:
                    break
        finally:
            if child.poll() is None:
                child.kill()
                child.wait()
    print("qemu: hard stop did not observe a live child at the serial marker", file=sys.stderr)
    return 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("seconds", type=int)
    parser.add_argument("marker")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if args.seconds <= 0 or not args.marker or not args.command:
        parser.error("expected a positive timeout, serial marker and command")
    return run(args.seconds, args.marker.encode(), args.command)


if __name__ == "__main__":
    sys.exit(main())
