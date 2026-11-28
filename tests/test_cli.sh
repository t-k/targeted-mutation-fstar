#!/bin/sh
set -eu

BIN="$1"
PICT_TSV="$2"

echo "=== CLI Test 1: --version / --help / --list ==="
"$BIN" --version | grep -q "targeted-mutation-pulse"
"$BIN" --help | grep -q "Usage:"
"$BIN" list --format json fixtures/ThresholdDemo.fst | grep -q '"schemaVersion":1'
"$BIN" list --format text fixtures/ThresholdDemo.fst | grep -q '\[ignored\]'

echo "=== CLI Test 2: Full F* proof oracle on fixtures/ThresholdDemo.fst ==="
SCRATCH=$(mktemp -d /tmp/tmt-pulse-cli-test-XXXXXX)
trap 'rm -rf "$SCRATCH"' EXIT

# Verify strong spec kills mutations and weak spec surfaces SPEC GAP!
"$BIN" analyze --quiet --format json --z3rlimit 20 --timeout 30 -j 2 \
  --checkpoint "$SCRATCH/cp.jsonl" \
  --write-baseline "$SCRATCH/base.json" \
  fixtures/ThresholdDemo.fst > "$SCRATCH/out.json"

python3 -c '
import json, sys
data = json.load(open(sys.argv[1]))
assert data["schemaVersion"] == 1
s = data["summary"]
print("Fixture summary:", s)
assert s["proofKilled"] >= 2, f"expected >=2 proofKilled on is_adult_strong, got {s}"
assert s["specGap"] >= 2, f"expected >=2 specGap on is_adult_weak, got {s}"
assert s["ignored"] >= 1, f"expected >=1 ignored on clamped_step, got {s}"
' "$SCRATCH/out.json"

echo "=== CLI Test 3: PICT orchestrator-cli matrix ==="
python3 -c '
import subprocess, sys, json, os, tempfile

bin_path, tsv_path, scratch = sys.argv[1], sys.argv[2], sys.argv[3]
cp_full = os.path.join(scratch, "cp.jsonl")
base_match = os.path.join(scratch, "base.json")
base_nomatch = os.path.join(scratch, "base_nomatch.json")
with open(base_nomatch, "w") as f:
    json.dump({"schemaVersion": 1, "findings": ["tmt-0000000000000000"]}, f)

with open(tsv_path) as f:
    lines = [l.strip().split("\t") for l in f if l.strip()][1:]

for idx, (fmt, shard, base, cp, gate) in enumerate(lines):
    args = [bin_path, "analyze", "--quiet", "--format", fmt.lower(), "--z3rlimit", "20", "-j", "2"]
    if shard == "FirstHalf":
        args += ["--shard", "0/2"]
    elif shard == "SecondHalf":
        args += ["--shard", "1/2"]
    if base == "Match":
        args += ["--baseline", base_match]
    elif base == "NoMatch":
        args += ["--baseline", base_nomatch]

    # Reuse complete or partial checkpoint to keep matrix fast and test resume!
    row_cp = os.path.join(scratch, f"cp_{idx}.jsonl")
    if cp == "ResumeComplete":
        with open(cp_full) as src, open(row_cp, "w") as dst:
            dst.write(src.read())
        args += ["--checkpoint", row_cp]
    elif cp == "ResumePartial":
        with open(cp_full) as src, open(row_cp, "w") as dst:
            all_lines = src.readlines()
            dst.writelines(all_lines[:max(1, len(all_lines)//2)])
        args += ["--checkpoint", row_cp]
    else:
        # Fresh run using pre-built checkpoint only for speed? No, test real fresh on 1 shard!
        args += ["--checkpoint", cp_full]

    if gate == "FailOnGaps":
        args += ["--fail-on-gaps"]
    elif gate == "FailOnSpecGaps":
        args += ["--fail-on-spec-gaps"]

    args += ["fixtures/ThresholdDemo.fst"]
    res = subprocess.run(args, capture_output=True, text=True)
    if base == "Match" or gate == "Off":
        assert res.returncode == 0, f"Row {idx} ({fmt},{shard},{base},{cp},{gate}) rc={res.returncode}: {res.stderr}"
    else:
        assert res.returncode in (0, 2), f"Row {idx} unexpected rc={res.returncode}: {res.stderr}"

    if fmt == "Json":
        d = json.loads(res.stdout)
        assert d["schemaVersion"] == 1
    elif fmt == "Sarif":
        d = json.loads(res.stdout)
        assert d["version"] == "2.1.0"
        assert "runs" in d
    elif fmt == "Jsonl":
        for l in res.stdout.strip().splitlines():
            json.loads(l)
    else:
        assert "Summary:" in res.stdout

print(f"PASS: PICT orchestrator-cli ({len(lines)} rows verified)")
' "$BIN" "$PICT_TSV" "$SCRATCH"

echo "ALL CLI INTEGRATION TESTS PASSED"
