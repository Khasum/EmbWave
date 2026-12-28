"""Black-box protocol test for condition spool commands without Perf events."""
import json
import os
from pathlib import Path
import select
import signal
import subprocess as sp
import sys
import tempfile
import time


def check(condition, label):
    if not condition:
        raise AssertionError(label)


def target_command(collector, pid):
    stat = Path(f"/proc/{pid}/stat").read_bytes().rsplit(b")", 1)[1].split()
    ticks = stat[19].decode()
    boot = Path("/proc/sys/kernel/random/boot_id").read_text().strip()
    return [collector, "--point", str(pid), ticks, boot]


def launch(collector):
    target = sp.Popen(["sleep", "30"], stdin=sp.DEVNULL,
                      stdout=sp.DEVNULL, stderr=sp.DEVNULL)
    print(target.pid, flush=True)
    time.sleep(0.03)
    os.execv(collector, target_command(collector, target.pid))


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


def main(collector):
    with tempfile.TemporaryDirectory(prefix="embwave-spool-protocol-") as directory:
        env = dict(os.environ, EMBWAVE_SPOOL_DIR=directory)
        with sp.Popen([sys.executable, __file__, "--launch", collector],
                      stdin=sp.PIPE, stdout=sp.PIPE, stderr=sp.DEVNULL,
                      env=env, bufsize=0) as reader:
            pid_line = bytearray()
            while not pid_line.endswith(b"\n"):
                pid_line.extend(os.read(reader.stdout.fileno(), 1))
            pid = int(pid_line)
            check(wait_type(reader, "threads")["type"] == "threads",
                  "initial thread listing")

            reader.stdin.write(b"CONDITION-SPOOL LIST\n")
            listing = wait_type(reader, "condition-spool-list")
            check(listing["ready"] is True and listing["records"] == [],
                  "empty spool list")
            for key in ("enqueued", "written", "dropped", "queueDropped",
                        "writeFailed", "pending", "pendingBytes"):
                check(listing.get(key) == "0", f"initial spool {key} counter")

            reader.stdin.write(b"CONDITION-SPOOL DISCOVER\n")
            discovery = wait_type(reader, "condition-spool-discover")
            check(discovery["ready"] is True and len(discovery["sessions"]) == 1,
                  "current spool discovery")
            check(discovery["sessions"][0].get("hasRecords") is False,
                  "empty spool discovery metadata")
            nonce = discovery["sessions"][0]["sessionNonce"]
            check(isinstance(nonce, str) and nonce, "discovered session nonce")

            reader.stdin.write(("CONDITION-SPOOL GET-SESSION {}\n".format(nonce)).encode())
            historical = wait_type(reader, "condition-spool-get")
            check(historical.get("historical") is True and
                  historical.get("sessionNonce") == nonce and
                  historical["records"] == [], "empty historical spool page")

            reader.stdin.write(b"CONDITION-SPOOL GET-SESSION ../invalid\n")
            rejected = wait_type(reader, "condition-spool-rejected")
            check(rejected["code"] == "command", "invalid historical session rejected")

            reader.stdin.write(b"CONDITION-SPOOL GET\n")
            page = wait_type(reader, "condition-spool-get")
            check(page["records"] == [] and page["hasMore"] is False,
                  "empty spool page")

            reader.stdin.write(b"CONDITION-SPOOL CLEAR\n")
            check(wait_type(reader, "condition-spool-cleared")["ready"] is True,
                  "spool clear")

            reader.stdin.write(b"CONDITION-SPOOL GET 0 0 10\n")
            rejected = wait_type(reader, "condition-spool-rejected")
            check(rejected["code"] == "command", "invalid page rejected")

            reader.stdin.write(b"STOP\n")
            check(reader.wait(timeout=3) == 0, "collector STOP")
            if Path(f"/proc/{pid}").exists():
                os.kill(pid, signal.SIGKILL)
        print("PASS: condition spool LIST/GET/CLEAR protocol")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--launch":
        launch(sys.argv[2])
    elif len(sys.argv) == 2:
        try:
            main(sys.argv[1])
        except Exception as error:
            raise SystemExit(f"FAIL: {type(error).__name__}: {error}")
    else:
        raise SystemExit("usage: spool_protocol.py COLLECTOR")
