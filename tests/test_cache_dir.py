"""Exercise the external cache contract without requiring F*."""
import csv
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def check(binary, cache, timeout, quiet):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        calls = root / "calls"
        fstar = root / "fstar"
        fstar.write_text(f'#!/bin/sh\necho called >> "{calls}"\n')
        fstar.chmod(0o755)
        path = root / "cache"
        args = [binary, "analyze", "--no-config", "--proof-only", "--format", "json",
                "--fstar", str(fstar), "--fn", "is_adult_weak", "--only-rule",
                "mach-cmp-boundary/v1", "-j", "1", "fixtures/ThresholdDemo.fst"]
        if cache != "absent":
            args.extend(["--cache-dir", str(path)])
        if cache not in ("absent", "missing"):
            path.mkdir()
        if cache in ("unrelated", "mixed"):
            (path / "Demo.fst.checked.tmp").write_text("data")
        if cache == "directory":
            (path / "Demo.fst.checked").mkdir()
        if cache == "hidden":
            (path / ".Demo.fst.checked").write_text("hidden")
        if cache == "zero":
            (path / "Demo.fst.checked").touch()
        if cache in ("valid", "mixed"):
            (path / "Demo.fst.checked").write_text("fixture")
        if timeout != "default":
            args.extend(["--timeout", "120" if timeout == "explicit" else "0"])
        if quiet == "on":
            args.append("--quiet")
        res = subprocess.run(args, capture_output=True, text=True)
        report = json.loads(res.stdout)
        if cache not in ("absent", "valid", "mixed"):
            assert res.returncode == 1 and not calls.exists(), res.stderr
            assert report["evaluation"] == "baseline-failed" and report["baselineStage"] == "fstar"
            message = report["baselineError"]
            assert str(path) in message and message in res.stderr
            if cache != "missing":
                assert ".checked" in message and "without --cache-dir" in message
            return
        assert res.returncode == 2 and calls.exists(), res.stderr  # the gap fails by default
        reuse = cache != "absent" and quiet == "off"
        assert ("Building baseline F* cache" in res.stderr) == (cache == "absent" and quiet == "off")
        assert ("Reusing" in res.stderr) == reuse, res.stderr
        if reuse:
            limit = {"default": "30s", "explicit": "120s", "disabled": "disabled"}[timeout]
            assert str(path) in res.stderr and "skipping F* baseline" in res.stderr
            assert "timeout auto-scaling" in res.stderr and f"per-trial timeout: {limit}" in res.stderr


with open("verification/pict/cache-dir.tsv") as table:
    for row in csv.DictReader(table, delimiter="\t"):
        try:
            check(sys.argv[1], row["Cache"], row["Timeout"], row["Quiet"])
        except Exception:
            print(row, file=sys.stderr)
            raise
print("PASS: external F* cache validation and timeout diagnostics")
