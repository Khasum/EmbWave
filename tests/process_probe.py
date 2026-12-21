"""A short-lived, local WSL process for the opt-in Qt lifecycle test.

Use a distinct kernel name without changing the executable, and create small
changes in the three sampled metrics. EOF, a stop line or the deadline ends
this process. The test never sends signals to unrelated PIDs.
"""
import ctypes
import os
import select
import sys
import threading
import time


def main():
    os.nice(10)
    if ctypes.CDLL(None).prctl(15, b"ew-m5-probe", 0, 0, 0) != 0:  # PR_SET_NAME
        raise RuntimeError("could not name probe")
    print(os.getpid(), flush=True)
    finish = time.monotonic() + 200
    block = None
    while time.monotonic() < finish:
        phase = int(time.monotonic()) % 8
        if phase < 4 and block is None:
            block = bytearray(3 * 1024 * 1024)
            threading.Thread(target=time.sleep, args=(3,), daemon=True).start()
        elif phase >= 4:
            block = None
        until = time.monotonic() + phase * .003
        while time.monotonic() < until:
            pass
        if select.select([sys.stdin], [], [], .25)[0]:
            return


if __name__ == "__main__":
    main()
