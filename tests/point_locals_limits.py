"""Validate eight simultaneous numeric fields on a temporary copy of point_locals."""
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile
import time

from point_live import process, reader_for, rejected, response, send, threads, wait_ack
from point_locals_live import BASE, SOURCE, arm_command, catalogue, location
from watch_live import check, receive, running


# Leave the demo unchanged. Compile these locals in the same scope as its
# original store, resolving the new PC and variables by DWARF on each target.
EXTRA = """    volatile std::uint64_t maximum = UINT64_MAX;
    volatile std::int64_t minimum = INT64_MIN;
    volatile std::int8_t little = -13;
    volatile std::uint16_t half = 65535;
    volatile double fraction = -21.123456789123;
    volatile double overflow = __builtin_inf();
    volatile float invalid = __builtin_nanf("");
    volatile bool odd = (frame_id & 1);
"""
TYPES = {"maximum": ("u", 8), "minimum": ("i", 8), "little": ("i", 1), "half": ("u", 2),
         "fraction": ("f", 8), "overflow": ("f", 8), "invalid": ("f", 4), "odd": ("b", 1)}


def verify(reader, target):
    send(target, "parse")
    deadline = time.monotonic() + 8
    seen = 0
    while seen < 1000:
        batch = receive(reader, deadline)
        if batch["type"] == "idle":
            continue
        check(batch["type"] == "events", "expected events: " + str(batch.get("message")))
        for _, _, values in batch["events"]:
            seen += 1
            check(len(values) == 8 and
                  values[:4] == ["18446744073709551615", "-9223372036854775808", "-13", "65535"] and
                  isinstance(values[4], str) and float(values[4]) == -21.123456789123 and
                  values[5:] == [None, None, str(seen % 2)], "numeric limit mismatch: " + str(values))
    wait_ack(target, "{} {}".format(BASE + 1000, BASE))
    send(reader, "DISARM")
    while True:
        frame = receive(reader, deadline)
        if frame["type"] == "done":
            check(frame["hits"] == "1000" and seen == 1000 and
                  frame["lost"] == frame["throttle"] == "0", "incorrect final counts")
            break
        check(frame["type"] in ("idle", "events") and not frame.get("events"), "extra events")
    print("PASS: 1000 snapshots, eight fields, signed and unsigned limits, double, Inf/NaN nulls, bool")


def exercise(collector, exe, source):
    build, offset = location(exe, source)
    with process([exe, "--controlled"]) as target:
        wait_ack(target, "ready")
        with reader_for(collector, target.pid) as reader:
            task, _ = threads(reader, build, target.pid, allow_skip=True)
            fields = catalogue(reader, build, offset)
            ids = []
            for name, expected in TYPES.items():
                f = fields[name]
                check(not f["reason"] and (f["kind"], f["bytes"]) == expected,
                      "invalid field metadata: " + str(f))
                ids.append(f["id"])
            send(reader, arm_command(task, build, offset, 1, ids))
            check(response(reader, "armed", allow_skip=True)["ids"] == ids, "field order")
            verify(reader, target)
            send(reader, arm_command(task, build, offset, 1, ids + [fields["residual"]["id"]]))
            rejected(reader, "locals")
            running(target.pid)
            print("PASS: ninth valid field rejected")
        target.stdin.close()
        check(target.wait(timeout=3) == 0, "example exit")


def main(collector, compiler="g++"):
    if not all(shutil.which(tool) for tool in (compiler, "readelf", "objdump", "addr2line")):
        print("SKIP: GNU binutils and host C++ compiler required")
        return 77
    with tempfile.TemporaryDirectory(prefix="ew-point-limits-") as tmp:
        source, exe = Path(tmp) / SOURCE.name, Path(tmp) / "limits"
        marker = "    counter = frame_id;"
        code = SOURCE.read_text(encoding="utf-8")
        check(code.count(marker) == 1, "fixture store missing or ambiguous")
        source.write_text(code.replace(marker, EXTRA + marker), encoding="utf-8")
        sp.check_call([compiler, "-std=c++17", "-O2", "-g", "-fPIE", "-pie", "-Wl,--build-id",
                       "-pthread", source, "-o", exe], timeout=20)
        exercise(collector, exe, source)
    return 0


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:]))
