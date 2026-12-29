"""Real F* smoke tests for missing include entries and proof error excerpts."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

binary = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    lib = root / "lib"
    lib.mkdir()
    (lib / "fstar.include").write_text("legacy\n")
    source = root / "Demo.fst"
    good = "module Demo\nlet f (x:int) : b:bool{b <==> x >= 10} = x >= 10\n"
    source.write_text(good)
    args = ["--no-config", "--format", "json", "--only-rule", "infix-cmp-boundary/v1", "Demo.fst"]
    if len(sys.argv) > 2:
        args.extend(["-I", str(Path(sys.argv[2]).resolve())])
    subprocess.run([binary, "list", "-I", "lib", *args], cwd=root, check=True, stdout=subprocess.PIPE)
    cmd = [binary, "analyze", "--proof-only", "-I", "lib", *args]
    for baseline in (False, True):
        if baseline:
            source.write_text(good.replace("= x >= 10\n", "= x > 10\n"))
        result = subprocess.run(cmd, cwd=root, text=True, capture_output=True)
        assert result.returncode == int(baseline), result
        report = json.loads(result.stdout)
        if baseline:
            assert report["evaluation"] == "baseline-failed", report
            detail = report["baselineError"]
        else:
            assert report["summary"]["proofKilled"] == 1, report
            detail = report["results"][0]["detail"]
        assert "* Error" in detail and "Demo.fst(" in detail, detail
        assert "Creating new z3proc" not in result.stdout + result.stderr, result
        print(detail)
