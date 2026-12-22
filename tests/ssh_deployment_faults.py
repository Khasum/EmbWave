"""Exercise the deployment command provided by ssh_fault_test in a private WSL directory."""

import hashlib
import json
import os
from pathlib import Path
import select
import shutil
import subprocess
import sys
import tempfile


def check(condition, reason):
    if not condition:
        raise RuntimeError(reason)


def test(root):
    print(root, flush=True)
    directory, command = json.load(sys.stdin)
    directory = Path(directory)
    check(directory.parent == root and directory.name.startswith("embwave-"), "unexpected deployment path")
    collector = directory / "embwave-collector"
    stub = b'#!/bin/sh\nprintf "%s\\n" "$*"\n'
    digest = hashlib.sha256(stub).hexdigest().encode()

    def launch(control, status, prepare=None):
        with subprocess.Popen(["sh", "-c", command], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE) as child:
            try:
                if status != 74:
                    check(select.select([child.stdout], [], [], 3)[0], "greeting timeout")
                    check(child.stdout.readline().startswith(b"EMBWAVE-M3 "), "missing architecture")
                    check(directory.stat().st_mode & 0o777 == 0o700, "directory permissions")
                    if prepare:
                        prepare()
                output, _ = child.communicate(control, timeout=3)
                check(child.returncode == status, f"exit status {child.returncode} expected {status}")
                return output
            finally:
                if child.poll() is None:
                    child.kill()

    # Model an incomplete userspace without changing the machine's PATH.
    tools = root / "bin"
    tools.mkdir()
    for name in ("sh", "uname"):
        (tools / name).symlink_to(shutil.which(name))
    missing = subprocess.run(["sh", "-c", command], env=dict(os.environ, PATH=str(tools)),
                             input=b"", capture_output=True, timeout=3)
    check(missing.returncode == 81 and not directory.exists(), "deployed without cleanup tools")

    launch(b"STOP\n", 0)
    check(not directory.exists(), "cancelled upload left a directory")
    launch(b"", 80)
    check(not directory.exists(), "stdin EOF left a directory")
    def upload():
        collector.write_bytes(stub)

    launch(b"START 0000\n", 77, upload)
    check(not directory.exists(), "checksum failure left an upload")
    args = launch(b"START " + digest + b"\n", 0, upload)
    check(args == b"--format protobuf --interval-ms 1000 --count 0 --managed --system-only\n",
          "unexpected collector arguments")
    check(not directory.exists(), "normal completion left an upload")

    # Only the stub running inside our test directory terminates itself.
    crashed = b"#!/bin/sh\nkill -KILL $$\n"
    launch(b"START " + hashlib.sha256(crashed).hexdigest().encode() + b"\n", 137,
           lambda: collector.write_bytes(crashed))
    check(not directory.exists(), "terminated collector left an upload")

    # A nonempty directory must be reported, never recursively deleted.
    marker = directory / "keep"
    launch(b"STOP\n", 79, lambda: marker.write_bytes(b"unrelated"))
    check(marker.read_bytes() == b"unrelated", "unrelated file removed")
    launch(b"STOP\n", 74)  # A subsequent attempt cannot take over this directory.
    check(marker.read_bytes() == b"unrelated", "existing directory modified")
    directory.rename(root / "other-session")

    target = root / "other-session" / "keep"
    launch(b"START 0000\n", 79, lambda: collector.symlink_to(target))
    check(collector.is_symlink() and target.read_bytes() == b"unrelated", "symlink target modified")
    directory.rename(root / "unexpected-link")

    def replace_directory():
        directory.rename(root / "original")
        directory.mkdir()
        collector.write_bytes(b"other-session")

    launch(b"STOP\n", 79, replace_directory)
    check(collector.read_bytes() == b"other-session", "replacement directory modified")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="embwave-fault-", dir="/tmp") as path:
        test(Path(path))
