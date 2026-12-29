#!/usr/bin/env python3
"""Verify that release collectors expose the same DWARF capability.

The collector loads elfutils/libdw at runtime.  This check intentionally
inspects the ELF contract and embedded capability markers without executing a
target architecture binary.
"""
import argparse
import json
import struct
from pathlib import Path


ARCHES = {62: "x86_64", 183: "aarch64"}
REQUIRED_MARKERS = (
    b"--managed",
    b"--watch-info",
    b"--watch-run",
    b"LOCALS ",
    b"libdw.so.1",
)


def inspect(path: Path, expected: str, version: str) -> dict:
    data = path.read_bytes()
    if len(data) < 64 or data[:4] != b"\x7fELF":
        raise RuntimeError(f"{path} is not an ELF file")
    if data[4] != 2 or data[5] != 1:
        raise RuntimeError(f"{path} is not a little-endian 64-bit ELF")
    machine = struct.unpack_from("<H", data, 18)[0]
    actual = ARCHES.get(machine)
    if actual != expected:
        raise RuntimeError(f"{path} architecture is {actual or machine}, expected {expected}")
    missing = [marker.decode("ascii", "replace") for marker in REQUIRED_MARKERS if marker not in data]
    if missing:
        raise RuntimeError(f"{path} is missing libdw capability markers: {', '.join(missing)}")
    if f"embwave-collector {version}\0".encode() not in data:
        raise RuntimeError(f"{path} does not carry collector version {version}")
    return {
        "path": str(path),
        "architecture": actual,
        "bytes": len(data),
        "libdw": True,
        "markers": len(REQUIRED_MARKERS),
    }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--x86-collector", type=Path, required=True)
    parser.add_argument("--arm64-collector", type=Path, required=True)
    parser.add_argument("--version", default="0.8.1")
    args = parser.parse_args()
    report = {
        "schema_version": 1,
        "version": args.version,
        "collectors": [
            inspect(args.x86_collector.resolve(), "x86_64", args.version),
            inspect(args.arm64_collector.resolve(), "aarch64", args.version),
        ],
    }
    print(json.dumps(report, ensure_ascii=False, sort_keys=True))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, RuntimeError, ValueError) as error:
        print(f"libdw parity check failed: {error}")
        raise SystemExit(2)
