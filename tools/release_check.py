#!/usr/bin/env python3
"""M16 release layout, architecture and compatibility checks.

This check does not execute target ELF files. It validates the source version
contract, optional Linux collector artifacts, CMake install output, and the
SHA256SUMS manifest of an extracted portable package.
"""
import argparse
import hashlib
import json
import re
import struct
import sys
from pathlib import Path


ARCHES = {62: "x86_64", 183: "aarch64"}
REQUIRED_PACKAGE_FILES = {
    "EmbWave.exe",
    "platforms/qwindows.dll",
    "qt.conf",
    "collectors/linux-arm64/embwave-collector",
    "collectors/linux-x86_64/embwave-collector",
    "LICENSE",
    "THIRD-PARTY.md",
    "docs/user-guide.md",
    "docs/compatibility.md",
}


def read_text(path):
    return Path(path).read_text(encoding="utf-8")


def source_contract(root):
    root_text = read_text(root / "CMakeLists.txt")
    collector_text = read_text(root / "collector" / "CMakeLists.txt")
    root_version = re.search(r"project\(EmbWave\s+VERSION\s+([0-9.]+)", root_text)
    collector_version = re.search(r"project\(EmbWaveCollector\s+VERSION\s+([0-9.]+)", collector_text)
    milestone = re.search(r'set\(EMBWAVE_MILESTONE\s+"([^"]+)"\)', root_text)
    proto = read_text(root / "protocol" / "snapshot.proto")
    if not root_version or not collector_version or not milestone:
        raise RuntimeError("CMake version contract is incomplete")
    if root_version.group(1) != collector_version.group(1):
        raise RuntimeError("desktop and collector versions differ")
    if not re.search(r"optional\s+uint32\s+schema_version\s*=\s*1", proto):
        raise RuntimeError("snapshot schema_version field changed")
    if "message Scheduler" not in proto or "optional Scheduler scheduler" not in proto:
        raise RuntimeError("scheduler compatibility field is missing")
    return {
        "version": root_version.group(1),
        "milestone": milestone.group(1),
        "schema_version": 1,
    }


def elf_contract(path, expected, require_libdw=False):
    data = Path(path).read_bytes()
    if len(data) < 20 or data[:4] != b"\x7fELF":
        raise RuntimeError(f"{path} is not an ELF file")
    if data[4] != 2 or data[5] != 1:
        raise RuntimeError(f"{path} is not a little-endian 64-bit ELF")
    machine = struct.unpack_from("<H", data, 18)[0]
    actual = ARCHES.get(machine)
    if actual != expected:
        raise RuntimeError(f"{path} architecture is {actual or machine}, expected {expected}")
    has_libdw = b"libdw.so.1" in data
    if require_libdw and not has_libdw:
        raise RuntimeError(f"{path} does not contain the libdw capability marker")
    return {"path": str(path), "architecture": actual, "bytes": len(data), "libdw": has_libdw}


def manifest_contract(package, require_libdw=False):
    manifest = package / "SHA256SUMS"
    if not manifest.is_file():
        raise RuntimeError(f"missing package manifest {manifest}")
    entries = {}
    for line in manifest.read_text(encoding="utf-8").splitlines():
        match = re.fullmatch(r"([0-9a-fA-F]{64})  (.+)", line)
        if not match:
            raise RuntimeError(f"invalid manifest line: {line}")
        digest, relative = match.groups()
        relative = relative.replace("\\", "/")
        if relative in entries or relative == "SHA256SUMS" or ".." in Path(relative).parts:
            raise RuntimeError(f"unsafe or duplicate manifest path: {relative}")
        entries[relative] = digest.lower()
    missing = sorted(REQUIRED_PACKAGE_FILES - set(entries))
    if missing:
        raise RuntimeError("package is missing " + ", ".join(missing))
    checked = 0
    for relative, expected in entries.items():
        path = package / Path(relative)
        if not path.is_file():
            raise RuntimeError(f"manifest file is missing: {relative}")
        actual = hashlib.sha256(path.read_bytes()).hexdigest()
        if actual != expected:
            raise RuntimeError(f"checksum mismatch: {relative}")
        if require_libdw and relative in {
            "collectors/linux-arm64/embwave-collector",
            "collectors/linux-x86_64/embwave-collector",
        } and b"libdw.so.1" not in path.read_bytes():
            raise RuntimeError(f"{relative} does not contain the libdw capability marker")
        checked += 1
    actual_files = {
        path.relative_to(package).as_posix()
        for path in package.rglob("*")
        if path.is_file() and path.name != "SHA256SUMS"
    }
    if actual_files != set(entries):
        extra = sorted(actual_files - set(entries))
        missing = sorted(set(entries) - actual_files)
        raise RuntimeError(f"manifest/file set differs, extra={extra}, missing={missing}")
    return {"path": str(package), "manifest_files": checked}


def install_contract(prefix):
    binary = Path(prefix) / "bin" / "embwave-collector"
    if not binary.is_file():
        raise RuntimeError(f"CMake install output is missing {binary}")
    return {"prefix": str(prefix), "collector": str(binary), "bytes": binary.stat().st_size}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--x86-collector", type=Path)
    parser.add_argument("--arm64-collector", type=Path)
    parser.add_argument("--install-prefix", type=Path)
    parser.add_argument("--package-dir", type=Path)
    parser.add_argument("--require-libdw", action="store_true",
                        help="require both collector ELF files to advertise libdw support")
    args = parser.parse_args()
    root = args.root.resolve()
    report = {"schema_version": 1, "root": str(root), "source": source_contract(root)}
    artifacts = []
    if args.x86_collector:
        artifacts.append(elf_contract(args.x86_collector.resolve(), "x86_64", args.require_libdw))
    if args.arm64_collector:
        artifacts.append(elf_contract(args.arm64_collector.resolve(), "aarch64", args.require_libdw))
    if artifacts:
        report["collectors"] = artifacts
    if args.install_prefix:
        report["install"] = install_contract(args.install_prefix.resolve())
    if args.package_dir:
        report["package"] = manifest_contract(args.package_dir.resolve(), args.require_libdw)
    print(json.dumps(report, ensure_ascii=False, sort_keys=True))
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, RuntimeError, ValueError) as error:
        print(f"release check failed: {error}", file=sys.stderr)
        raise SystemExit(2)
