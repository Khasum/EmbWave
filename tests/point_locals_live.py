"""End-to-end checks for M11.2 hardware snapshots, on this test's own children.

Usage: python3 tests/point_locals_live.py EMBWAVE_COLLECTOR POINT_LOCALS
Use an ordinary Linux account, GNU binutils and the host C++ compiler.
"""
from pathlib import Path
import os
import re
import select
import shutil
import subprocess as sp
import sys
import tempfile
import time

from hw_breakpoint_line import relocate, tool
from point_live import arm as arm_events, capture as capture_events
from point_live import process, reader_for, rejected, response, send, threads, wait_ack
from watch_live import check, receive, running


SOURCE = Path(__file__).resolve().parents[1] / "examples" / "point_locals.cpp"
BASE = 1 << 53
EXPECTED = {"frame_id": ("u", 8), "residual": ("i", 4), "velocity": ("f", 4)}


def location(exe, source=SOURCE):
    build = re.search(r"Build ID: ([\da-f]+)", tool("readelf", "-W", "-n", exe))[1]
    line, = (i for i, s in enumerate(source.read_text(encoding="utf-8").splitlines(), 1)
             if s.strip() == "counter = frame_id;")
    rows = tool("readelf", "-W", "--debug-dump=decodedline", exe)
    pattern = r"^\s*" + re.escape(source.name) + r"\s+%d\s+(0x[0-9a-fA-F]+)" % line
    candidates = {int(v, 16) for v in re.findall(pattern, rows, re.MULTILINE)}
    asm = tool("objdump", "--no-show-raw-insn", "--disassemble=publish_snapshot", exe)
    ops = {int(v, 16) for v in re.findall(r"^\s*([0-9a-fA-F]+):\s+\S+", asm, re.MULTILINE)}
    pc, = candidates & ops
    resolved = tool("addr2line", "-s", "-e", exe, hex(pc))
    check(resolved.split()[0] == "{}:{}".format(source.name, line), "source line mismatch")
    for row in tool("readelf", "-W", "-l", exe).splitlines():
        fields = row.split()
        if fields[:1] == ["LOAD"] and "E" in "".join(fields[6:-1]):
            off, base, size = (int(fields[i], 16) for i in (1, 2, 4))
            if base <= pc < base + size:
                return build, off + pc - base
    raise AssertionError("sample outside executable PT_LOAD")


def catalogue(reader, build, offset):
    send(reader, "LOCALS {} {}".format(build, offset))
    msg = response(reader, "locals")
    check(msg["buildId"] == build and msg["offset"] == str(offset), "wrong catalogue identity")
    rows = msg["fields"]
    if not rows and "libdw.so.1" in msg["note"]:
        print("SKIP: unavailable DWARF runtime:", msg["note"])
        sys.exit(77)
    check([row["id"] for row in rows] == list(range(len(rows))), "non-indexed ids")
    fields = {row["name"]: row for row in rows}
    check(set(EXPECTED) <= fields.keys(), "missing locals: " + str(msg))
    for name, expected in EXPECTED.items():
        row = fields[name]
        check(not row["reason"] and row["location"] and row["type"] and
              (row["kind"], row["bytes"]) == expected, "wrong field metadata: " + str(row))
    check(fields["echoes"]["reason"], "unsupported array must have a diagnostic")
    return fields


def arm_command(task, build, offset, every, ids):
    return "ARM {} {} {} {} {} {}".format(build, task["tid"], task["start"], offset,
                                           every, ",".join(map(str, ids)))


def capture(reader, target, worker, every, names, totals):
    """Compare each row with the worker's independent sequence, including odd u64s."""
    send(target, worker)
    deadline = time.monotonic() + 6
    previous, seen, hits = 0, 0, 0
    stopped = False
    while True:
        remaining = deadline - time.monotonic()
        check(remaining > 0, "snapshot timeout")
        pipes = [reader.stdout] if stopped else [reader.stdout, target.stdout]
        ready = select.select(pipes, [], [], remaining)[0]
        if target.stdout in ready:
            # The fixture has finished all stores. The collector may still
            # hold samples in its ring and must drain before its final count.
            final = dict(totals)
            final[worker] += 1000
            wait_ack(target, "{parse} {send}".format(**final))
            send(reader, "DISARM")
            stopped = True
        if reader.stdout not in ready:
            continue
        frame = receive(reader, deadline)
        if frame["type"] == "idle":
            continue
        check(frame["type"] in ("events", "done"), "unexpected frame: " + str(frame.get("message")))
        check(frame["lost"] == frame["throttle"] == "0", "lost or throttled")
        check(hits <= int(frame["hits"]) <= 1000, "incorrect accumulated hits")
        hits = int(frame["hits"])
        for timestamp, cpu, values in frame.get("events", []):
            check(isinstance(timestamp, str) and int(timestamp) > previous and
                  isinstance(cpu, int) and cpu >= 0, "invalid timestamp or CPU")
            previous = int(timestamp)
            seen += 1
            seq = totals[worker] + seen * every
            residual = (seq & 255) - 128
            check(len(values) == len(names) and all(isinstance(v, str) for v in values),
                  "missing, extra or non-string snapshot value: " + str(values))
            row = dict(zip(names, values))
            if "frame_id" in row:
                check(row["frame_id"] == str(seq), "64-bit frame sequence: " + str(row))
            if "residual" in row:
                check(row["residual"] == str(residual), "signed local: " + str(row))
            if "velocity" in row:
                check(float(row["velocity"]) == residual * .25, "float local: " + str(row))
        if frame["type"] == "done":
            check(stopped and hits == 1000 and seen == hits // every, "incomplete final count")
            totals[worker] += 1000
            print("PASS: {} every={} hits={} verified={} fields={}".format(
                worker, every, hits, seen, ",".join(names)))
            break


def invalid_selections(collector, pid, build, offset, fields):
    field = fields["residual"]["id"]
    for case, ids in (("duplicate", [field, field]), ("array", [fields["echoes"]["id"]]),
                      ("outside", [65535]), ("no catalogue", [field]), ("wrong PC", [field])):
        with reader_for(collector, pid) as reader:
            parse, _ = threads(reader, build, pid)
            if case != "no catalogue":
                catalogue(reader, build, offset)
            send(reader, arm_command(parse, build, offset + (4 if case == "wrong PC" else 0), 1, ids))
            rejected(reader, "locals")
            running(pid)
    print("PASS: rejected duplicate, unavailable, unknown, unbound and mismatched selections")


def exercise(collector, exe, extended=False, coordinates=None):
    build, offset = coordinates or location(exe)
    with process([exe, "--controlled"]) as target:
        wait_ack(target, "ready")
        pid = target.pid
        pc = relocate(pid, exe, offset)
        with reader_for(collector, pid) as reader:
            parse, sender = threads(reader, build, pid, allow_skip=True)
            fields = catalogue(reader, build, offset)
            print("Resolved:", ", ".join(k + "=" + fields[k]["location"] for k in EXPECTED))
            totals = {"parse": BASE, "send": BASE}
            cases = [("parse", parse, 1, ["frame_id", "residual", "velocity"])]
            if extended:
                cases += [("send", sender, 10, ["velocity", "frame_id", "residual"]),
                          ("parse", parse, 3, ["frame_id"]),
                          ("send", sender, 7, ["velocity", "residual"])]
            for worker, task, every, names in cases:
                ids = [fields[name]["id"] for name in names]
                send(reader, "PING")
                send(reader, arm_command(task, build, offset, every, ids))
                msg = response(reader, "armed", allow_skip=True)
                check(msg["ids"] == ids and msg["tid"] == task["tid"] and
                      msg["every"] == every and msg["pc"] == str(pc), "incorrect arm acknowledgement")
                capture(reader, target, worker, every, names, totals)
                running(pid)
            send(reader, "STOP")
            check(reader.wait(timeout=3) == 0, "collector exit")
        if extended:
            invalid_selections(collector, pid, build, offset, fields)
        target.stdin.close()
        check(target.wait(timeout=3) == 0, "example exit")


def stripped(collector, original):
    coordinates = location(original)
    build, offset = coordinates
    exe = original.parent / "stripped"
    sidecar = original.parent / "companion.debug"
    tool("objcopy", "--strip-debug", original, exe)
    with process([exe, "--controlled"]) as target:
        wait_ack(target, "ready")
        with reader_for(collector, target.pid) as reader:
            parse, _ = threads(reader, build, target.pid)
            send(reader, "LOCALS {} {}".format(build, offset))
            msg = response(reader, "locals")
            check(not msg["fields"] and msg["note"], "stripped executable needs diagnostic")
            # No stale values or extra fields when falling back to event-only
            # capture. The same channel must still be usable after LOCALS.
            arm_events(reader, build, parse, offset, 10, relocate(target.pid, exe, offset))
            capture_events(reader, target, "parse", 10, dict(parse=BASE, send=BASE))
            send(reader, "STOP")
            check(reader.wait(timeout=3) == 0, "event-only fallback exit")
    print("PASS: stripped executable diagnosed, event-only fallback verified")
    tool("objcopy", "--only-keep-debug", original, sidecar)
    tool("objcopy", "--add-gnu-debuglink=" + str(sidecar), exe)
    exercise(collector, exe, coordinates=coordinates)
    # A sidecar with matching ELF identity but damaged debuglink CRC must
    # be rejected. Only the temporary file created above is changed.
    with sidecar.open("ab") as stream:
        stream.write(b"bad-crc")
    with process([exe, "--controlled"]) as target:
        wait_ack(target, "ready")
        with reader_for(collector, target.pid) as reader:
            threads(reader, build, target.pid)
            send(reader, "LOCALS {} {}".format(build, offset))
            msg = response(reader, "locals")
            check(not msg["fields"] and msg["note"], "corrupted sidecar accepted")
    print("PASS: external DWARF, Build ID and debuglink CRC validation")


def main(collector, example):
    compiler = os.environ.get("CXX", "g++")
    if not all(shutil.which(name) for name in ("readelf", "objdump", "objcopy", "addr2line", compiler)):
        print("SKIP: GNU binutils and host C++ compiler required")
        return 77
    exercise(collector, Path(example).resolve(), True)
    with tempfile.TemporaryDirectory(prefix="ew-point-locals-") as tmp:
        plain = Path(tmp) / "locals-debug"
        sp.check_call([compiler, "-std=c++17", "-O0", "-gdwarf-4", "-fPIE", "-pie",
                       "-Wl,--build-id", "-pthread", SOURCE, "-o", plain], timeout=20)
        exercise(collector, plain)
        stripped(collector, plain)
    return 0


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:]))
