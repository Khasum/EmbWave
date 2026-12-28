"""M13.4 live condition spool integration test.

This test needs a Linux host that can allocate a Perf hardware breakpoint.
It exits 77 when the kernel or the current account cannot provide one.
"""
import json
import os
from pathlib import Path
import select
import shutil
import sys
import tempfile
import time

from hw_breakpoint_line import relocate
from point_live import location, process, reader_for, response, send, threads, wait_ack
from watch_live import check, receive, running


def main(collector, sample):
    if not all(shutil.which(tool) for tool in ("readelf", "objdump", "addr2line")):
        print("SKIP: GNU binutils required")
        return 77
    sample = Path(sample).resolve()
    build, offset = location(sample)
    previous_spool = os.environ.get("EMBWAVE_SPOOL_DIR")
    with tempfile.TemporaryDirectory(prefix="embwave-spool-live-") as spool:
        os.environ["EMBWAVE_SPOOL_DIR"] = spool
        try:
            with process([str(sample), "--controlled"]) as target:
                wait_ack(target, "ready")
                pid = target.pid
                pc = relocate(pid, sample, offset)
                with reader_for(collector, pid) as reader:
                    parse, _ = threads(reader, build, pid, allow_skip=True)
                    send(reader, "LOCALS {} {}".format(build, offset))
                    catalogue = response(reader, "locals")
                    if not catalogue["fields"] and "libdw" in catalogue.get("note", ""):
                        print("SKIP: local snapshots need libdw")
                        return 77
                    fields = {field["name"]: field["id"] for field in catalogue["fields"]
                              if not field.get("reason")}
                    check("frame_id" in fields, "frame_id local is unavailable")
                    field_id = fields["frame_id"]
                    spec = "A:{}:{}:{}:1,{}".format(parse["tid"], parse["start"], offset, field_id)
                    send(reader, "GROUP {} {}".format(build, spec))
                    armed = response(reader, "armed", allow_skip=True)
                    check(armed["tag"] == "A" and armed["pc"] == str(pc), "point arm mismatch")
                    check(response(reader, "started")["count"] == 1, "point group start")
                    send(reader, "CONDITION A {} 1 0 0 0 0 64".format(field_id))
                    condition = response(reader, "condition-armed")
                    check(condition["tag"] == "A", "condition arm mismatch")

                    send(target, "parse")
                    got_segment = None
                    got_ack = False
                    deadline = time.monotonic() + 8
                    while not got_ack:
                        left = deadline - time.monotonic()
                        check(left > 0, "live condition capture timed out")
                        ready = select.select([reader.stdout, target.stdout], [], [], left)[0]
                        if reader.stdout in ready:
                            frame = receive(reader, deadline)
                            if frame.get("type") == "condition-segment":
                                got_segment = frame
                        if target.stdout in ready:
                            wait_ack(target, "1000 0")
                            got_ack = True
                    check(got_segment is not None, "missing live condition segment")
                    send(reader, "DISARM")
                    done = False
                    deadline = time.monotonic() + 6
                    while not done:
                        frame = receive(reader, deadline)
                        if frame.get("type") == "done":
                            done = True
                    send(reader, "CONDITION-SPOOL LIST")
                    listing = response(reader, "condition-spool-list")
                    check(listing.get("ready") is True and listing["records"],
                          "live condition segment was not persisted")
                    check(int(listing.get("enqueued", "0")) >= 1 and
                          int(listing.get("written", "0")) >= 1 and
                          listing.get("dropped") == "0" and
                          listing.get("writeFailed") == "0", "spool write counters")
                    send(reader, "CONDITION-SPOOL GET 0 64 262144")
                    page = response(reader, "condition-spool-get")
                    check(page["records"], "live spool GET returned no records")
                    payload = page["records"][0].get("payload")
                    check(isinstance(payload, str), "spool payload is not JSON text")
                    stored = json.loads(payload)
                    check(stored.get("type") == "condition-segment" and
                          stored.get("version") == 1, "stored condition segment invalid")
                    send(reader, "STOP")
                    check(reader.wait(timeout=3) == 0, "collector STOP")
                running(pid)
        finally:
            if previous_spool is None:
                os.environ.pop("EMBWAVE_SPOOL_DIR", None)
            else:
                os.environ["EMBWAVE_SPOOL_DIR"] = previous_spool
    print("PASS: non-empty condition spool LIST/GET")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: spool_protocol_live.py COLLECTOR POINT_PIPELINE")
    try:
        raise SystemExit(main(*sys.argv[1:]))
    except Exception as error:
        raise SystemExit("FAIL: {}: {}".format(type(error).__name__, error))
