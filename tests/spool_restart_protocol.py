"""Black-box cross-collector condition spool recovery test.

The test seeds a valid non-empty EWSP file for the same process instance,
terminates the first collector, starts a second collector, and retrieves the
old session through DISCOVER and paged GET-SESSION. It needs no Perf breakpoint.
"""
import json
import os
from pathlib import Path
import select
import signal
import struct
import subprocess as sp
import sys
import tempfile
import time


def check(condition, label):
    if not condition:
        raise AssertionError(label)


def target_identity(pid):
    stat = Path(f"/proc/{pid}/stat").read_bytes().rsplit(b")", 1)[1].split()
    ticks = stat[19].decode()
    boot = Path("/proc/sys/kernel/random/boot_id").read_text().strip()
    return ticks, boot


def target_command(collector, pid):
    ticks, boot = target_identity(pid)
    return [collector, "--point", str(pid), ticks, boot]


def launch(collector):
    target = sp.Popen(["sleep", "30"], stdin=sp.DEVNULL,
                      stdout=sp.DEVNULL, stderr=sp.DEVNULL)
    print(target.pid, flush=True)
    time.sleep(0.03)
    os.execv(collector, target_command(collector, target.pid))


def launch_existing(collector, pid):
    check(Path(f"/proc/{pid}").exists(), "target disappeared before collector restart")
    print(pid, flush=True)
    time.sleep(0.03)
    os.execv(collector, target_command(collector, pid))


def exact(reader, size, deadline):
    data = bytearray()
    while len(data) < size:
        left = deadline - time.monotonic()
        check(left > 0 and select.select([reader.stdout], [], [], left)[0],
              "frame timeout")
        chunk = os.read(reader.stdout.fileno(), size - len(data))
        check(chunk, "truncated frame")
        data.extend(chunk)
    return bytes(data)


def receive(reader, timeout=5):
    deadline = time.monotonic() + timeout
    size = int.from_bytes(exact(reader, 4, deadline), "big")
    check(0 < size <= 16 * 1024 * 1024, "invalid frame length")
    return json.loads(exact(reader, size, deadline))


def wait_type(reader, kind):
    for _ in range(8):
        frame = receive(reader)
        if frame.get("type") == kind:
            return frame
    raise AssertionError(f"missing {kind} frame")


def send(reader, line):
    reader.stdin.write((line + "\n").encode("ascii"))


def fnv1a(data):
    value = 1469598103934665603
    for byte in data:
        value ^= byte
        value = (value * 1099511628211) & ((1 << 64) - 1)
    return value


def crc32(data):
    value = 0xffffffff
    for byte in data:
        value ^= byte
        for _ in range(8):
            value = (value >> 1) ^ (0xedb88320 if value & 1 else 0)
    return value ^ 0xffffffff


def write_historical_spool(directory, pid, build, nonce):
    ticks, boot = target_identity(pid)
    identity = f"{pid}\n{ticks}\n{boot}\n{build}\n{nonce}".encode()
    payload = json.dumps({
        "type": "condition-segment", "version": 1, "tag": "legacy",
        "fieldIndex": 0, "comparator": 1, "threshold": "0",
        "preWindowNs": "0", "postWindowNs": "0", "repeat": False,
        "cooldownNs": "0", "historyCapacity": 64, "triggerNs": "100",
        "firstNs": "100", "lastNs": "100", "preWindowComplete": True,
        "postWindowComplete": True, "interrupted": False,
        "missingConditions": "0", "reason": "test",
        "samples": [{"ns": "100", "value": "1"}],
    }, separators=(",", ":")).encode()
    header = b"EWSP001\0" + struct.pack("<II", 1, len(identity)) + identity
    second = payload.replace(b'"triggerNs":"100"', b'"triggerNs":"200"')
    second = second.replace(b'"firstNs":"100"', b'"firstNs":"200"')
    second = second.replace(b'"lastNs":"100"', b'"lastNs":"200"')
    second = second.replace(b'"ns":"100"', b'"ns":"200"')
    records = (struct.pack("<IQQI", len(payload), 1, 100, crc32(payload)) + payload +
               struct.pack("<IQQI", len(second), 2, 200, crc32(second)) + second)
    path = Path(directory) / f"condition-{fnv1a(identity):016x}.ewsp"
    path.write_bytes(header + records)
    os.chmod(path, 0o600)
    return path


def read_pid_line(reader):
    line = bytearray()
    while not line.endswith(b"\n"):
        line.extend(os.read(reader.stdout.fileno(), 1))
    return int(line)


def start_wrapper(directory, args):
    env = dict(os.environ, EMBWAVE_SPOOL_DIR=directory)
    reader = sp.Popen([sys.executable, __file__, *args],
                      stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.DEVNULL,
                      env=env, bufsize=0)
    pid = read_pid_line(reader)
    initial = wait_type(reader, "threads")
    return reader, pid, initial


def main(collector):
    with tempfile.TemporaryDirectory(prefix="embwave-spool-restart-") as directory:
        first, pid, initial = start_wrapper(directory, ["--launch", collector])
        try:
            build = initial.get("buildId", "")
            check(build, "initial target build id")
            old_nonce = "previous-session"
            path = write_historical_spool(directory, pid, build, old_nonce)
            check(path.exists() and path.stat().st_mode & 0o777 == 0o600,
                  "historical spool file permissions")
            send(first, "STOP")
            check(first.wait(timeout=3) == 0, "first collector STOP")
            check(Path(f"/proc/{pid}").exists(), "target exited with first collector")

            second, second_pid, restarted = start_wrapper(
                directory, ["--launch-existing", collector, str(pid)])
            try:
                check(second_pid == pid and restarted.get("buildId") == build,
                      "collector restart target identity")
                send(second, "CONDITION-SPOOL DISCOVER")
                discovery = wait_type(second, "condition-spool-discover")
                sessions = discovery.get("sessions", [])
                check(discovery.get("ready") is True and
                      any(row.get("sessionNonce") == old_nonce for row in sessions),
                      "historical session discovery after collector restart")
                old = next(row for row in sessions if row.get("sessionNonce") == old_nonce)
                check(old.get("hasRecords") is True,
                      "non-empty historical discovery metadata")
                send(second, f"CONDITION-SPOOL GET-SESSION {old_nonce} 0 1 256000")
                page = wait_type(second, "condition-spool-get")
                check(page.get("ready") is True and page.get("historical") is True and
                      page.get("sessionNonce") == old_nonce and len(page["records"]) == 1 and
                      page.get("hasMore") is True and page.get("nextOrdinal") == "1",
                      "first historical page after collector restart")
                record = page["records"][0]
                check(record["ordinal"] == "1" and record["timestampNs"] == "100",
                      "historical record metadata")
                stored = json.loads(record["payload"])
                check(stored.get("type") == "condition-segment" and
                      stored.get("version") == 1 and stored["samples"][0]["value"] == "1",
                      "historical condition payload")
                send(second, f"CONDITION-SPOOL GET-SESSION {old_nonce} 1 1 256000")
                tail = wait_type(second, "condition-spool-get")
                check(tail.get("ready") is True and tail.get("historical") is True and
                      len(tail["records"]) == 1 and tail.get("hasMore") is False,
                      "second historical page after collector restart")
                check(tail["records"][0]["ordinal"] == "2" and
                      tail["records"][0]["timestampNs"] == "200",
                      "historical page continuation metadata")
                send(second, "STOP")
                check(second.wait(timeout=3) == 0, "second collector STOP")
            finally:
                if second.poll() is None:
                    second.kill()
                    second.wait(timeout=3)
        finally:
            if first.poll() is None:
                first.kill()
                first.wait(timeout=3)
            if Path(f"/proc/{pid}").exists():
                os.kill(pid, signal.SIGKILL)
        print("PASS: non-empty condition spool recovery across collector restart")


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "--launch-existing":
        launch_existing(sys.argv[2], int(sys.argv[3]))
    elif len(sys.argv) == 3 and sys.argv[1] == "--launch":
        launch(sys.argv[2])
    elif len(sys.argv) == 2:
        try:
            main(sys.argv[1])
        except Exception as error:
            raise SystemExit(f"FAIL: {type(error).__name__}: {error}")
    else:
        raise SystemExit("usage: spool_restart_protocol.py COLLECTOR")
