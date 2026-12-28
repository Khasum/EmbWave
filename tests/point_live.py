"""Linux M11.1 integration test. Only the example launched here is observed.

Usage: python3 tests/point_live.py EMBWAVE_COLLECTOR POINT_PIPELINE
Requires GNU readelf, objdump and addr2line. No elevated privileges or
system policy changes. Exit 77 when this host cannot allocate a breakpoint.
"""
from contextlib import contextmanager
from pathlib import Path
import os
import re
import select
import shutil
import subprocess as sp
import sys
import time

from hw_breakpoint_line import relocate
from watch_live import check, command, receive, running


SOURCE = Path(__file__).resolve().parents[1] / "examples" / "point_pipeline.cpp"


def location(exe):
    def tool(name, *args):
        return sp.check_output([name, *args, exe], timeout=8,
                               env=dict(os.environ, LC_ALL="C", DEBUGINFOD_URLS=""),
                               encoding="utf-8", errors="replace")

    match = re.search(r"Build ID: ([\da-f]+)", tool("readelf", "-W", "-n"))
    check(match, "example requires an ELF Build ID")
    build = match[1]
    line, = (i for i, s in enumerate(SOURCE.read_text(encoding="utf-8").splitlines(), 1)
             if s.strip() == "counter = frame_id;")
    rows = tool("readelf", "-W", "--debug-dump=decodedline")
    pattern = r"^\s*point_pipeline\.cpp\s+%d\s+(0x[0-9a-fA-F]+)" % line
    candidates = {int(v, 16) for v in re.findall(pattern, rows, re.MULTILINE)}
    asm = tool("objdump", "--no-show-raw-insn", "--disassemble=publish_frame")
    ops = {int(v, 16) for v in re.findall(r"^\s*([0-9a-fA-F]+):\s+\S+", asm, re.MULTILINE)}
    # Exercise the shared instruction, not the function entry or return.
    pc, = candidates & ops
    resolved = sp.check_output(["addr2line", "-s", "-e", exe, hex(pc)], timeout=5,
                               encoding="utf-8", env=dict(os.environ, DEBUGINFOD_URLS=""))
    check(resolved.split()[0] == "{}:{}".format(SOURCE.name, line), "source line mismatch")
    for row in tool("readelf", "-W", "-l").splitlines():
        fields = row.split()
        if fields[:1] == ["LOAD"] and "E" in "".join(fields[6:-1]):
            off, base, size = (int(fields[i], 16) for i in (1, 2, 4))
            if base <= pc < base + size:
                return build, off + pc - base
    raise AssertionError("store outside executable PT_LOAD")


@contextmanager
def process(args):
    with sp.Popen(args, stdin=sp.PIPE, stdout=sp.PIPE, bufsize=0) as proc:
        try:
            yield proc
        finally:
            if proc.poll() is None:
                proc.kill()
            proc.wait(timeout=3)


def reader_for(collector, pid, case=""):
    args = command(collector, pid, case)
    args[1] = "--point"
    return process(args)


def send(proc, line):
    proc.stdin.write((line + "\n").encode("ascii"))


def response(reader, want, allow_skip=False):
    deadline = time.monotonic() + 4
    while True:
        frame = receive(reader, deadline)
        if frame["type"] == want:
            return frame
        if frame["type"] == "idle":
            continue
        if (allow_skip and frame["type"] == "error"
                and frame["code"] in ("permission", "unsupported", "slots")):
            print("SKIP: hardware breakpoint capability:", frame["code"])
            sys.exit(77)
        raise AssertionError("expected {}, got {} {}".format(want, frame["type"],
                                                            frame.get("code", "")))


def threads(reader, build, pid, allow_skip=False):
    msg = response(reader, "threads", allow_skip)
    check(msg["buildId"] == build, "Build ID mismatch")
    rows = msg["threads"]
    check(len(rows) == 3 and len({t["tid"] for t in rows}) == 3, "thread enumeration")
    for t in rows:
        path = Path("/proc/{}/task/{}".format(pid, t["tid"]))
        start = (path / "stat").read_bytes().rsplit(b")", 1)[1].split()[19].decode()
        check(t["start"] == start and (path / "comm").read_text().strip() == t["name"],
              "wrong thread identity")
    by_name = {t["name"]: t for t in rows}
    return by_name["ew-parse"], by_name["ew-send"]


def arm(reader, build, task, offset, every, pc, allow_skip=False):
    send(reader, "ARM {} {} {} {} {}".format(build, task["tid"], task["start"], offset, every))
    frame = response(reader, "armed", allow_skip)
    check(frame["tid"] == task["tid"] and frame["every"] == every and
          frame["pc"] == str(pc), "incorrect point or thread")


def rejected(reader, *codes):
    deadline = time.monotonic() + 4
    while True:
        frame = receive(reader, deadline)
        if frame["type"] in ("idle", "events") and not frame.get("events"):
            continue
        check(frame["type"] == "error" and frame.get("code") in codes and frame.get("message"),
              "expected {} got {} {}".format(codes, frame["type"], frame.get("code")))
        return


def wait_ack(target, expected):
    check(select.select([target.stdout], [], [], 3)[0] and
          target.stdout.readline().decode().strip() == expected, "fixture acknowledgement")


def capture(reader, target, stage, every, totals):
    # Both workers execute exactly the same instruction, in disjoint windows.
    # Mixing in the unselected thread would inflate counts or violate timing.
    last_ns = 0
    hits = 0
    seen = 0
    start_ns = 0

    def consume(frame):
        nonlocal hits, seen, last_ns
        check(frame["type"] in ("events", "done"), "expected event batch")
        check(frame["lost"] == "0" and frame["throttle"] == "0", "lost or throttled")
        check(isinstance(frame["hits"], str) and hits <= int(frame["hits"]) <= 1000,
              "non-monotonic or cross-thread hit count")
        hits = int(frame["hits"])
        for timestamp, cpu in frame.get("events", []):
            check(isinstance(timestamp, str) and timestamp.isdigit(), "timestamp encoding")
            now = int(timestamp)
            check(start_ns and start_ns <= now <= time.monotonic_ns() and now > last_ns,
                  "timestamps outside selected thread window or not increasing")
            check(isinstance(cpu, int) and cpu >= 0, "invalid CPU")
            last_ns = now
            seen += 1

    for worker in ("send" if stage == "parse" else "parse", stage):
        if worker == stage:
            start_ns = time.monotonic_ns()
        send(target, worker)
        deadline = time.monotonic() + 4
        while True:
            left = deadline - time.monotonic()
            check(left > 0, "fixture blocked")
            ready = select.select([reader.stdout, target.stdout], [], [], left)[0]
            if reader.stdout in ready:
                frame = receive(reader, deadline)
                if frame["type"] != "idle":
                    consume(frame)
            if target.stdout in ready:
                totals[worker] += 1000
                wait_ack(target, "{parse} {send}".format(**totals))
                break
        if worker != stage:
            check(hits == 0 and seen == 0, "unselected thread produced events")

    # Require independent real-time delivery before requesting the final drain.
    deadline = time.monotonic() + 4
    while not seen:
        frame = receive(reader, deadline)
        if frame["type"] != "idle":
            consume(frame)
    send(reader, "DISARM")
    deadline = time.monotonic() + 4
    while True:
        frame = receive(reader, deadline)
        if frame["type"] != "idle":
            consume(frame)
        if frame["type"] == "done":
            break
    check(hits == 1000 and seen == 1000 // every, "wrong hit or sample count")
    print("PASS: {} every={} hits={} samples={}".format(stage, every, hits, seen))


def test_permission(collector):
    # Refuse access on this fixture only. Elevated runners can legitimately
    # inspect a non-dumpable process, so the refusal check is unprivileged.
    if os.geteuid() == 0 or int(Path("/proc/self/status").read_text().split("CapEff:")[1].split()[0], 16):
        return
    script = ("import ctypes,sys; "
              "sys.exit(1) if ctypes.CDLL(None).prctl(4,0,0,0,0) else None; "
              "print('ready',flush=True); sys.stdin.read()")
    with process([sys.executable, "-c", script]) as target:
        wait_ack(target, "ready")
        with reader_for(collector, target.pid) as reader:
            rejected(reader, "permission")
        running(target.pid)
    print("PASS: non-dumpable target refused")


def main(collector, sample):
    if not all(shutil.which(tool) for tool in ("readelf", "objdump", "addr2line")):
        print("SKIP: GNU binutils required")
        return 77
    sample = Path(sample).resolve()
    build, offset = location(sample)
    totals = {"parse": 0, "send": 0}
    with process([sample, "--controlled"]) as target:
        wait_ack(target, "ready")
        pid = target.pid
        pc = relocate(pid, sample, offset)
        with reader_for(collector, pid) as reader:
            parse, sender = threads(reader, build, pid, allow_skip=True)
            for worker, task, every in (("parse", parse, 1), ("parse", parse, 10),
                                       ("send", sender, 3)):
                send(reader, "PING")
                arm(reader, build, task, offset, every, pc, allow_skip=not totals["parse"])
                capture(reader, target, worker, every, totals)
                running(pid)
                send(reader, "LIST")
                check(threads(reader, build, pid) == (parse, sender), "identity drift")
            send(reader, "STOP")
            check(reader.wait(timeout=3) == 0, "disarmed STOP")

        for case in ("ticks", "boot"):
            with reader_for(collector, pid, case) as reader:
                rejected(reader, "identity")
        bad_build = ("0" if build[0] != "0" else "1") + build[1:]
        tid, started = parse["tid"], int(parse["start"])
        for code, values in (
                ("build", (bad_build, tid, started, offset, 1)),
                ("thread", (build, tid, started + 1, offset, 1)),
                ("offset", (build, tid, started, sample.stat().st_size + 4096, 1)),
                ("command", (build, tid, started, offset, 0)),
                ("command", (build, tid, started, offset, 1000001))):
            with reader_for(collector, pid) as reader:
                threads(reader, build, pid)
                send(reader, "ARM {} {} {} {} {}".format(*values))
                rejected(reader, code)
                running(pid)
        print("PASS: stale PID/boot, wrong build, stale TID, invalid offset and sampling period")

        for disconnect in ("STOP", "EOF"):
            with reader_for(collector, pid) as reader:
                threads(reader, build, pid)
                arm(reader, build, parse, offset, 1, pc)
                if disconnect == "STOP":
                    send(reader, "STOP")
                else:
                    reader.stdin.close()
                check(reader.wait(timeout=3) == 0, "armed " + disconnect)
                running(pid)
        print("PASS: independent cleanup on STOP, control EOF and reattach")

        with reader_for(collector, pid) as reader:
            threads(reader, build, pid)
            arm(reader, build, parse, offset, 1, pc)
            send(target, "end-parse")
            wait_ack(target, "{parse} {send}".format(**totals))
            rejected(reader, "thread")
            running(pid)
        with reader_for(collector, pid) as reader:
            remaining = response(reader, "threads")["threads"]
            check(sender in remaining and parse not in remaining, "retired thread listed")
            leader, = (t for t in remaining if t["tid"] == pid)
            arm(reader, build, leader, offset, 1, pc)
            send(target, "reexec")
            wait_ack(target, "ready")
            rejected(reader, "identity")
            running(pid)
        with reader_for(collector, pid) as reader:
            _, sender = threads(reader, build, pid)
            pc = relocate(pid, sample, offset)
            arm(reader, build, sender, offset, 1, pc)
            target.stdin.close()
            check(target.wait(timeout=3) == 0, "example exit")
            rejected(reader, "identity", "thread")
        print("PASS: selected thread exit, same-PID exec, process exit")

    test_permission(collector)
    return 0


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:]))
