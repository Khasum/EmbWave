"""Bounded Linux process fixture. Pipe stdin from the supervising test.
Close stdin to release all sleepers. No signals are sent to unrelated PIDs.
"""
import argparse
import os
import select
import signal
import sys
import time


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--target", type=int, choices=range(1, 601), metavar="1..600", default=500)
    parser.add_argument("--seconds", type=int, default=300)
    parser.add_argument("--churn", type=int, choices=range(0, 51), metavar="0..50", default=0,
                        help="replace up to this many sleepers once per second")
    args = parser.parse_args()
    if not 1 <= args.seconds <= 90000:
        parser.error("invalid duration")
    children = set()
    deadline = time.monotonic() + args.seconds
    # Each child inherits the read end only. Even SIGKILL of the supervisor
    # closes the last writer, so all remaining children see EOF.
    r, w = os.pipe()

    def spawn():
        pid = os.fork()
        if pid == 0:
            os.close(w)
            signal.signal(signal.SIGTERM, signal.SIG_DFL)
            os.read(r, 1)
            os._exit(0)
        children.add(pid)

    def retire():
        # Exactly one reader consumes each byte. Waiting for any of our
        # children avoids racing a new fork's signal handler setup.
        os.write(w, b"x")
        pid, _ = os.waitpid(-1, 0)
        children.remove(pid)

    def stop(*_):
        nonlocal deadline
        deadline = 0

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    try:
        count = sum(name.isdigit() for name in os.listdir("/proc"))
        for _ in range(args.target - count):
            spawn()
        print("ready", len(children), flush=True)
        while time.monotonic() < deadline:
            if select.select([sys.stdin], [], [], 1)[0]:
                break
            for _ in range(min(len(children), args.churn)):
                retire()
                spawn()
    finally:
        os.close(w)
        os.close(r)
        for pid in children:
            os.waitpid(pid, 0)


if __name__ == "__main__":
    main()
