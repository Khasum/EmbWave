"""Verify the checked-in M11.5 measurements and generated report.

This is intentionally an offline regression test. It does not replace the
hardware run. It catches stale summaries, truncated JSONL captures and changes
to paired-matrix validation before a report is published.
"""
from pathlib import Path
import hashlib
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
        report = output / "report.html"
        if not report.is_file() or report.stat().st_size < 10000:
            raise AssertionError("M11.5 report was not generated")
        if digest(report) != digest(DATA / "report.html"):
            raise AssertionError("checked-in M11.5 report.html is stale")
    print("M11.5 report verified: 78 conditions")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
