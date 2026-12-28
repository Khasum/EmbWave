"""Verify the checked-in M11.5 measurements and generated report.

This is intentionally an offline regression test. It does not replace the
hardware run. It catches stale summaries, truncated JSONL captures and changes
to paired-matrix validation before a report is published.
"""
from pathlib import Path
import csv
import hashlib
import json
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
DATA = ROOT / "docs" / "m115"
TOOL = ROOT / "tools" / "point_impact_view.py"


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="embwave-m115-") as directory:
        output = Path(directory)
        for name in ("orin.jsonl", "wsl.jsonl"):
            shutil.copy2(DATA / name, output / name)
        subprocess.run(
            [sys.executable, str(TOOL), str(output), "--html", str(output / "report.html")],
            check=True,
            cwd=ROOT,
        )
        generated = output / "summary.csv"
        committed = DATA / "summary.csv"
        if digest(generated) != digest(committed):
            raise AssertionError("checked-in M11.5 summary.csv is stale")
        rows = list(csv.DictReader(generated.open(newline="", encoding="utf-8")))
        if len(rows) != 78 or {row["host"] for row in rows} != {"Orin", "WSL2"}:
            raise AssertionError("M11.5 report does not contain both 39-row host matrices")
        for name, host, arch in (("orin.jsonl", "Orin", "aarch64"),
                                 ("wsl.jsonl", "WSL2", "x86_64")):
            start = json.loads((DATA / name).read_text(encoding="utf-8").splitlines()[0])
            if start.get("arch") != arch:
                raise AssertionError(f"{host} raw record has unexpected architecture")
            host_rows = [row for row in rows if row["host"] == host]
            if len(host_rows) != 39 or {int(row["hz"]) for row in host_rows} != {1000, 5000, 10000}:
                raise AssertionError(f"{host} matrix is incomplete")
            if {int(row["points"]) for row in host_rows} != {0, 1, 4}:
                raise AssertionError(f"{host} point-count coverage is incomplete")
            required_modes = {(0, 0, 1)} | {
                (points, fields, every)
                for points in (1, 4)
                for fields, every in ((0, 1000000), (0, 1), (1, 1),
                                      (4, 1), (8, 1), (8, 10))
            }
            modes = {(int(row["points"]), int(row["fields"]), int(row["every"]))
                     for row in host_rows}
            if modes != required_modes:
                raise AssertionError(f"{host} variable and hit-frequency coverage is incomplete")
            if any(int(row["failed"]) for row in host_rows):
                raise AssertionError(f"{host} contains failed benchmark trials")
        report = output / "report.html"
        if not report.is_file() or report.stat().st_size < 10000:
            raise AssertionError("M11.5 report was not generated")
        if digest(report) != digest(DATA / "report.html"):
            raise AssertionError("checked-in M11.5 report.html is stale")
    print("M11.5 report verified: 78 conditions")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
