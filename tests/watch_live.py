"""Black-box Linux test: python3 watch_live.py EMBWAVE_COLLECTOR WATCH_SIGNALS."""
import ctypes
from contextlib import contextmanager
import json
import math
import os
from pathlib import Path
import select
import shutil
import signal
import subprocess as sp
import sys
import tempfile
import time


def check(condition, label):
    if not condition:
        raise AssertionError(label)


def command(collector, pid, case=""):
    stat = Path("/proc/{}/stat".format(pid)).read_bytes().rsplit(b")", 1)[1].split()
    ticks = int(stat[19]) + int(case == "ticks")
    boot = Path("/proc/sys/kernel/random/boot_id").read_text().strip()
    if case == "boot":
        boot = ("0" if boot[0] != "0" else "1") + boot[1:]
    return [collector, "--watch", str(pid), str(ticks), boot]


def launch(collector, example, case):
    # Yama scope 1 permits a parent to inspect its own child. The independent
    # example has already exec'd before its parent becomes the collector.
    target = sp.Popen([example], stdin=sp.DEVNULL, stdout=sp.DEVNULL)
    print(target.pid, flush=True)
    time.sleep(0.03)
    os.execv(collector, command(collector, target.pid, case))


@contextmanager
def inspecting(collector, example, case=""):
    with sp.Popen([sys.executable, __file__, "--launch", collector, example, case],
                  stdin=sp.PIPE, stdout=sp.PIPE, bufsize=0) as reader:
        pid = int(reader.stdout.readline())
        try:
            yield reader, pid
        finally:
            if reader.poll() is None:
                reader.kill()
            reader.wait(timeout=2)
            # Our test process adopts the example when the collector exits.
            if os.waitpid(pid, os.WNOHANG)[0] == 0:
                os.kill(pid, signal.SIGKILL)
                os.waitpid(pid, 0)


def receive(reader, deadline):
    def exact(size):
        data = bytearray()
        while len(data) < size:
            left = deadline - time.monotonic()
            check(left > 0 and select.select([reader.stdout], [], [], left)[0], "frame timeout")
            chunk = os.read(reader.stdout.fileno(), size - len(data))
            check(chunk, "truncated frame or early EOF")
            data.extend(chunk)
        return data

    size = int.from_bytes(exact(4), "big")
    check(0 < size <= 16 * 1024 * 1024, "invalid frame length")
    return json.loads(exact(size))


def event(reader, kind, rev=None):
    deadline = time.monotonic() + 5
    while True:
        frame = receive(reader, deadline)
        tag = frame["type"]
        if tag == kind and (tag != "sample" or frame["rev"] == rev):
            return frame
        if tag == "idle" or (tag == "sample" and rev is not None and frame["rev"] < rev):
            continue  # Pre-change samples can already be in the pipe.
        raise AssertionError("expected {}, got {} {}".format(kind, tag, frame.get("code", "")))


def rejected(reader, *codes, pending=False):
    deadline = time.monotonic() + 5
    frame = receive(reader, deadline)
    while frame["type"] == "idle" or (pending and frame["type"] == "sample"):
        frame = receive(reader, deadline)
    check(frame["type"] == "error", "unexpected data instead of error")
    check(frame["code"] in codes and frame["message"], "wrong diagnostic: " + frame["code"])
    check(reader.wait(timeout=2) > 0, "error should terminate the watch")


def running(pid):
    status = Path("/proc/{}/status".format(pid)).read_text().splitlines()
    fields = dict(line.split(":", 1) for line in status if ":" in line)
    check(fields["State"].split()[0] in ("S", "R", "D") and int(fields["TracerPid"]) == 0,
          "target was stopped, exited or traced")


def measure(reader, pid):
    variables = event(reader, "catalog")["variables"]
    index = {v["name"]: i for i, v in enumerate(variables)}
    check(all(v["type"] and v.keys() == {"name", "type", "integer", "size", "kind"}
              and v["kind"] in {"i", "u", "f", "b"} and v["size"] in {1, 2, 4, 8}
              for v in variables), "catalog exposes names and scalar types only, never addresses")
    check(variables[index["sensor::serial"]]["integer"] is True and
          variables[index["wave_sine"]]["integer"] is False, "numeric precision metadata")

    def subscribe(rev, period, names):
        ids = "".join(" " + str(index[name]) for name in names)
        reader.stdin.write("SET {} {}{}\n".format(rev, period, ids).encode())

    reader.stdin.write(b"PI")
    time.sleep(0.02)
    reader.stdin.write(b"NG\n")
    start = time.monotonic_ns() // 1000
    subscribe(1, 20, ["wave_sine", "frame_count", "wave_triangle", "telemetry.gate",
                      "telemetry.temperature", "telemetry.channels[0]", "sensor::serial", "bias"])
    points = [event(reader, "sample", 1) for _ in range(60)]
    running(pid)
    stamps = [f["us"] for f in points]
    check(all(a < b for a, b in zip(stamps, stamps[1:])), "non-monotonic samples")
    check(start - 100000 <= stamps[0] and stamps[-1] <= time.monotonic_ns() // 1000,
          "device monotonic timestamps in microseconds")
    check(1_000_000 < stamps[-1] - stamps[0] < 3_000_000, "20 ms cadence")
    rows = [p["values"] for p in points]
    for values in rows:
        check(len(values) == 8 and all(isinstance(v, str) for v in values), "lossless values")
        check(float(values[4]) == 37.25 and values[5:] == ["-1234", str(0xfedcba9876543210), "-70001"],
              "float, array member, unsigned 64-bit and signed static constants")
    for i in (0, 2):
        wave = [float(v[i]) for v in rows]
        check(all(-1 <= y <= 1 for y in wave) and min(wave) < -0.85 and max(wave) > 0.85,
              "wave extrema")
    counts = [int(v[1]) for v in rows]
    check(counts == sorted(counts) and counts[-1] > counts[0], "advancing counter")
    check({v[3] for v in rows} == {"0", "1"}, "binary gate")

    subscribe(2, 10, ["telemetry.channels[2]", "telemetry.phase", "telemetry.channels[1]",
                      "wave_sine", "wave_triangle"])
    coherent = 0
    for _ in range(32):
        a, b, c, sine, triangle = event(reader, "sample", 2)["values"]
        check(a == "2047" and b in ("1", "2") and 0 <= int(c) < 2048, "new subscription")
        # The application is still running. A read can straddle two updates.
        phase = int(c) / 2048
        if (abs(float(sine) - math.sin(2 * math.pi * phase)) < 0.01 and
                abs(float(triangle) - (1 - 4 * abs(phase - 0.5))) < 0.01):
            coherent += 1
    check(coherent >= 28, "waveforms inconsistent with the generator phase")
    subscribe(3, 10, [])
    event(reader, "idle", 3)
    subscribe(4, 50, ["frame_count"])
    count, = event(reader, "sample", 4)["values"]
    check(int(count) > counts[-1], "resume after clearing all variables")


def main(collector, example):
    yama = Path("/proc/sys/kernel/yama/ptrace_scope")
    scope = int(yama.read_text()) if yama.exists() else 0
    status = Path("/proc/self/status").read_text().splitlines()
    privileged = any(int(r.split()[1], 16) & (1 << 19) for r in status if r.startswith("CapEff:"))
    if scope == 3 or (scope == 2 and not privileged):
        print("SKIP: Yama policy disallows even parent observation")
        return 77

    # PR_SET_CHILD_SUBREAPER is local to this test runner. Neither the example
    # nor the collector needs a debugging exemption or elevated privileges.
    check(ctypes.CDLL(None).prctl(36, 1, 0, 0, 0) == 0, "cannot adopt test processes")
    with inspecting(collector, example) as (reader, pid):
        measure(reader, pid)
        reader.stdin.write(b"STOP\n")
        check(reader.wait(timeout=2) == 0, "STOP")
        running(pid)
    with inspecting(collector, example) as (reader, pid):
        event(reader, "catalog")
        reader.stdin.close()
        check(reader.wait(timeout=2) == 0, "EOF")
        running(pid)
    print("PASS: 8 live signals, exact integers, waveforms, dynamic selection, STOP and EOF")
    with inspecting(collector, example) as (reader, pid):
        event(reader, "catalog")
        reader.stdin.write(b"SET 1 10 0\n")
        event(reader, "sample", 1)
        os.kill(pid, signal.SIGTERM)
        rejected(reader, "identity", "read", pending=True)
    for case in ("ticks", "boot"):
        with inspecting(collector, example, case) as (reader, pid):
            rejected(reader, "identity")
            running(pid)
    for invalid in (b"SET 1 9 0", b"SET 1 1001 0", b"SET 1 20 999999", b"SET 1 20 0 0",
                    b"SET 1 10 0 1 2 3 4 5 6 7 8", b"SET 0 20 0", b"SET 1 20 x", b"UNKNOWN"):
        with inspecting(collector, example) as (reader, pid):
            event(reader, "catalog")
            reader.stdin.write(invalid + b"\n")
            rejected(reader, "command")
            running(pid)
    print("PASS: target exit, stale PID/boot and malformed commands")

    if shutil.which("strip"):
        with tempfile.TemporaryDirectory(dir=".") as tmp:
            stripped = os.path.join(tmp, "no-debug")
            sp.run(["strip", "--strip-debug", "-o", stripped, example], check=True, timeout=5)
            with inspecting(collector, stripped) as (reader, pid):
                rejected(reader, "symbols")
                running(pid)
        print("PASS: stripped executable rejected, target unaffected")

    if scope == 1 and not privileged:
        with sp.Popen([example]) as target:
            try:
                with sp.Popen(command(collector, target.pid), stdin=sp.PIPE, stdout=sp.PIPE,
                              bufsize=0) as reader:
                    try:
                        rejected(reader, "permission")
                        running(target.pid)
                    finally:
                        if reader.poll() is None:
                            reader.kill()
            finally:
                target.terminate()
        print("PASS: Yama denied sibling access, target unaffected")
    return 0


if __name__ == "__main__":
    if sys.argv[1] == "--launch":
        launch(*sys.argv[2:])
    sys.exit(main(*sys.argv[1:]))
