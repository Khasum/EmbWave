"""M10 ELF identity / separate DWARF / diagnostics. Linux, no system policy changes."""
import ctypes
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess as sp
import sys
import tempfile

from watch_live import check, command, event, inspecting, rejected, running


def inspect(collector, exe, case=""):
    with sp.Popen([exe], stdin=sp.DEVNULL, stdout=sp.DEVNULL) as app:
        try:
            args = command(collector, app.pid, case)
            args[1] = "--watch-info"
            data = sp.check_output(args, timeout=6)
            check(len(data) > 4 and int.from_bytes(data[:4], "big") == len(data)-4,
                  "info payload framing")
            reply = json.loads(data[4:])
            check(reply["probeNote"] and "address" not in reply, "capability and privacy")
            running(app.pid)
            return reply
        finally:
            app.terminate()
            app.wait(timeout=2)


def matched(collector, exe, expected, observe):
    info = inspect(collector, exe)
    check(info["type"] == "info" and info["symbolCode"] == "ok", info)
    check(info["debugFile"] == expected and info["embedded"] == (not expected), info)
    check(info["exe"] == str(exe) and info["variablesCount"] > 0, info)
    check(info["code"] == ("ok" if info["readable"] else "permission"), info)
    if observe:
        with inspecting(collector, exe) as (reader, pid):
            catalog = event(reader, "catalog")
            check(catalog["debugFile"] == expected and catalog["buildId"] == info["buildId"],
                  "catalog and preflight differ")
            ids = {v["name"]: i for i, v in enumerate(catalog["variables"])}
            reader.stdin.write("SET 1 10 {}\n".format(ids["sensor::serial"]).encode())
            check(event(reader, "sample", 1)["values"] == [str(0xfedcba9876543210)],
                  "external symbols selected incorrect storage")
            reader.stdin.write(b"STOP\n")
            check(reader.wait(timeout=3) == 0, "STOP")
            running(pid)
    return info


def mismatch(collector, exe, word, observe):
    info = inspect(collector, exe)
    check(info["symbolCode"] == "mismatch" and word in info["symbolNote"], info)
    check(not info["debugFile"] and not info["variablesCount"], info)
    if observe:
        with inspecting(collector, exe) as (reader, pid):
            rejected(reader, "symbols")
            running(pid)


def objcopy(*args):
    sp.run(["objcopy", *args], check=True, timeout=5)


def exercise(collector, example, root, observe):
    os.environ["HOME"] = str(root)
    info = matched(collector, example, "", observe)
    for case in ("ticks", "boot"):
        check(inspect(collector, example, case)["code"] == "identity", "stale target")
    build_id = info["buildId"]
    print("PASS: embedded ELF, identity, capabilities and direct read status:", info["code"])

    stripped, linked = root/"plain", root/"linked"
    side = root/"my target.debug"
    objcopy("--only-keep-debug", example, side)
    objcopy("--strip-debug", example, stripped)
    objcopy("--add-gnu-debuglink=" + str(side), stripped, linked)
    if inspect(collector, stripped)["symbolCode"] != "missing":
        raise AssertionError("unrelated adjacent filename accepted")
    matched(collector, linked, str(side), observe)
    # An ELF without a Build ID must carry a valid debuglink to opt into
    # separate symbols. Matching a basename alone can never be sufficient.
    no_id, crc_only = root/"no-id", root/"crc-only"
    objcopy("--remove-section=.note.gnu.build-id", stripped, no_id)
    objcopy("--add-gnu-debuglink=" + str(side), no_id, crc_only)
    check(inspect(collector, no_id)["symbolCode"] == "missing", "no identity")
    crc_info = matched(collector, crc_only, str(side), observe)
    check(not crc_info["buildId"] and "CRC" in crc_info["symbolNote"], crc_info)
    original = side.read_bytes()
    side.write_bytes(original+b"bad crc")
    mismatch(collector, linked, "CRC", observe)
    mismatch(collector, crc_only, "CRC", False)
    side.write_bytes(original)
    nested = root/".debug"/side.name
    nested.parent.mkdir()
    side.rename(nested)
    matched(collector, linked, str(nested), observe)
    nested.unlink()
    print("PASS: .gnu_debuglink match, CRC mismatch, adjacent .debug directory")

    if build_id:
        check(len(build_id) >= 4 and set(build_id) <= set("0123456789abcdef"), build_id)
        cache = root/".cache"/"embwave"/"symbols"/(build_id+".debug")
        cache.parent.mkdir(parents=True)
        cache.symlink_to(example)
        check(inspect(collector, stripped)["symbolCode"] == "invalid", "cache symlink followed")
        cache.unlink()
        shutil.copyfile(collector, cache)
        cache.chmod(0o600)
        mismatch(collector, stripped, "Build ID", observe)
        cache.write_bytes(original)
        cache.chmod(0o660)
        check(inspect(collector, stripped)["symbolCode"] == "invalid", "shared cache accepted")
        cache.chmod(0o600)
        matched(collector, linked, str(cache), observe)
        matched(collector, stripped, str(cache), observe)
        compressed = root/"compressed"
        if not sp.run(["objcopy", "--compress-debug-sections=zlib", example, compressed],
                      timeout=5, stderr=sp.DEVNULL).returncode:
            fallback = inspect(collector, compressed)
            check(fallback["embedded"] and fallback["symbolCode"] == "ok" and
                  fallback["debugFile"] == str(cache), "uncompressed fallback")

        # A matching ELF note never makes a different machine eligible.
        altered = bytearray(original)
        struct.pack_into("<H", altered, 18, 183 if info["arch"] == "x86_64" else 62)
        cache.write_bytes(altered)
        mismatch(collector, stripped, "架构", False)

        # Storage permissions and ranges come from the *running image*.
        # Remove the sidecar's non-executable PT_LOAD ranges to prove this.
        altered = bytearray(original)
        phoff = struct.unpack_from("<Q", altered, 32)[0]
        entsize, count = struct.unpack_from("<HH", altered, 54)
        for i in range(count):
            pos = phoff + i*entsize
            kind, flags = struct.unpack_from("<II", altered, pos)
            if kind == 1:
                struct.pack_into("<I", altered, pos+4, flags | 1)
        cache.write_bytes(altered)
        matched(collector, stripped, str(cache), observe)
        cache.unlink()
        print("PASS: cached Build ID, wrong ELF / architecture, symlink, executable bounds")

    if shutil.which("g++"):
        no_vars = root/"no-vars"
        sp.run(["g++", "-g", "-O0", "-x", "c++", "-", "-o", no_vars], check=True,
               input=b'extern "C" unsigned sleep(unsigned);\nint main(){sleep(20);}\n', timeout=8)
        empty = inspect(collector, no_vars)
        check(empty["symbolCode"] == "no_variables" and empty["embedded"], empty)
        print("PASS: missing debug info distinguished from zero static variables")


def main(collector, example):
    if not shutil.which("objcopy"):
        print("SKIP: GNU objcopy unavailable")
        return 77
    yama = Path("/proc/sys/kernel/yama/ptrace_scope")
    scope = int(yama.read_text()) if yama.exists() else 0
    status = Path("/proc/self/status").read_text().splitlines()
    privileged = any(int(r.split()[1], 16) & (1 << 19) for r in status if r.startswith("CapEff:"))
    observe = scope < 2 or (scope == 2 and privileged)
    if observe:
        check(ctypes.CDLL(None).prctl(36, 1, 0, 0, 0) == 0, "cannot adopt test processes")
    with tempfile.TemporaryDirectory() as tmp:
        exercise(str(Path(collector).resolve()), Path(example).resolve(), Path(tmp).resolve(), observe)
    return 0


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:]))
