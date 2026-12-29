#!/bin/sh
set -eu

BIN="$1"
PICT_TSV="$2"

echo "=== CLI Test 1: --version / --help / --list ==="
"$BIN" --version | grep -q "targeted-mutation-fstar"
"$BIN" --help | grep -q "Usage:"
"$BIN" list --format json fixtures/ThresholdDemo.fst | grep -q '"schemaVersion":1'
"$BIN" list --format text fixtures/ThresholdDemo.fst | grep -q '\[ignored\]'

echo "=== CLI Test 1b: missing include directories and F* diagnostics ==="
python3 tests/test_fstar_diagnostics.py "$BIN"

echo "=== CLI Test 2: Full F* proof oracle on fixtures/ThresholdDemo.fst ==="
SCRATCH=$(mktemp -d /tmp/tmt-pulse-cli-test-XXXXXX)
trap 'rm -rf "$SCRATCH"' EXIT

# Verify strong spec kills mutations and weak spec surfaces SPEC GAP!
rc=0
"$BIN" analyze --quiet --format json --z3rlimit 20 --timeout 30 -j 2 \
  --checkpoint "$SCRATCH/cp.jsonl" \
  --write-baseline "$SCRATCH/base.json" \
  fixtures/ThresholdDemo.fst > "$SCRATCH/out.json" || rc=$?
test "$rc" -eq 2 # gaps fail by default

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

echo "=== CLI Test 2b: F* distinguishes max boundary and negation at the same site ==="
python3 - "$BIN" <<'PY'
import json, subprocess, sys

result = subprocess.run([sys.argv[1], "analyze", "--no-config", "--fail-on-gaps", "--require-candidates",
                         "--proof-only", "--fstar-args", "--report_assumes error", "-j1",
                         "--fn", "largest_stride", "--mutators", "full", "--format", "json",
                         "fixtures/MaxStrideDemo.fst"], capture_output=True, text=True)
assert result.returncode == 2, (result.stderr, result.stdout)
report = json.loads(result.stdout)
assert report["summary"]["total"] == 2, report
edits = {r["replacement"]: r for r in report["results"]}
assert edits[">"]["verdict"] == "spec_gap" and not edits[">"]["suppressed"], edits
assert "equal endpoints" in edits[">"]["equivalenceHint"], edits
assert edits["<"]["verdict"] == "proof_killed" and "equivalenceHint" not in edits["<"], edits
PY

echo "=== CLI Test 3: PICT orchestrator-cli matrix ==="
python3 -c '
import subprocess, sys, json, os, tempfile

bin_path, tsv_path, scratch = sys.argv[1], sys.argv[2], sys.argv[3]
# The records of the full run. Rows copy them and never write to the shared file.
with open(os.path.join(scratch, "cp.jsonl")) as f:
    full_records = f.readlines()
base_match = os.path.join(scratch, "base.json")
base_nomatch = os.path.join(scratch, "base_nomatch.json")
with open(base_nomatch, "w") as f:
    json.dump({"schemaVersion": 1, "findings": ["tmt-0000000000000000"]}, f)

with open(tsv_path) as f:
    lines = [l.strip().split("\t") for l in f if l.strip()][1:]

# Exact expectation per row: the gaps of the full run that fall into the row shard.
with open(os.path.join(scratch, "out.json")) as f:
    verdicts = {r["id"]: r["verdict"] for r in json.load(f)["results"]}
gap_verdicts = {"spec_gap", "input_gap", "assertion_gap", "survived"}

def shard_ids(shard_args):
    listed = json.loads(subprocess.check_output(
        [bin_path, "list", "--format", "json", *shard_args, "fixtures/ThresholdDemo.fst"]))
    return {c["id"] for c in listed["candidates"]}

def record_ids(records):
    return [json.loads(r)["id"] for r in records]

for idx, (fmt, shard, base, cp, gate) in enumerate(lines):
    args = [bin_path, "analyze", "--quiet", "--format", fmt.lower(),
            "--z3rlimit", "20", "--timeout", "30", "-j", "2"]
    shard_args = {"All": [], "FirstHalf": ["--shard", "0/2"], "SecondHalf": ["--shard", "1/2"]}[shard]
    args += shard_args
    if base == "Match":
        args += ["--baseline", base_match]
    elif base == "NoMatch":
        args += ["--baseline", base_nomatch]

    # Every row starts from its own checkpoint file, so rows cannot affect each other.
    ids = shard_ids(shard_args)
    own = [r for r in full_records if json.loads(r)["id"] in ids]
    assert len(own) == len(ids) >= 2, (own, ids)
    start = {"Fresh": [], "ResumePartial": own[::2], "ResumeComplete": own}[cp]
    row_cp = os.path.join(scratch, f"cp_{idx}.jsonl")
    if cp != "Fresh":
        with open(row_cp, "w") as dst:
            dst.writelines(start)
    args += ["--checkpoint", row_cp]

    if gate == "FailOnGaps":
        args += ["--fail-on-gaps"]
    elif gate == "NoFailOnGaps":
        args += ["--no-fail-on-gaps"]
    elif gate == "OnlySpecGaps":
        args += ["--no-fail-on-gaps", "--fail-on-spec-gaps"]

    args += ["fixtures/ThresholdDemo.fst"]
    res = subprocess.run(args, capture_output=True, text=True)
    failing = {"NoFailOnGaps": set(), "OnlySpecGaps": {"spec_gap"}}.get(gate, gap_verdicts)
    expected = 2 if base != "Match" and {verdicts[i] for i in ids} & failing else 0
    assert res.returncode == expected, f"Row {idx} ({fmt},{shard},{base},{cp},{gate}) rc={res.returncode}, expected {expected}: {res.stderr}"

    # Only the candidates without a record are evaluated and appended.
    with open(row_cp) as f:
        records = f.readlines()
    assert records[:len(start)] == start, (idx, records)
    appended = record_ids(records[len(start):])
    assert sorted(appended) == sorted(ids - set(record_ids(start))), (idx, cp, appended)

    if fmt == "Json":
        d = json.loads(res.stdout)
        assert d["schemaVersion"] == 1
        assert d["summary"]["reusedFromCheckpoint"] == len(start), (idx, cp, d["summary"])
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

echo "=== CLI Test 4: v0.3.0 dogfood features (--exclude, scoped tmt:ignore, rich baseline, checkpoint reset) ==="
python3 -c '
import json, os, subprocess, sys

bin_path, scratch = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])

# 1. --exclude filters out matching files in list mode
res = subprocess.run([bin_path, "list", "--format", "json", "--exclude", "*Demo.fst", "fixtures"],
                     capture_output=True, text=True)
assert res.returncode == 1 and "after --exclude" in res.stderr, f"unexpected: rc={res.returncode} err={res.stderr}"

# 2. Rule-scoped tmt:ignore[rule] ignores only matching rule on that line
scoped_fst = os.path.join(scratch, "ScopedIgnore.fst")
with open(scoped_fst, "w") as f:
    f.write("module ScopedIgnore\nlet f (x:int) : bool = x < 10 && true // tmt:ignore[infix-cmp-boundary] ok\n")
res = subprocess.run([bin_path, "list", "--format", "json", scoped_fst], capture_output=True, text=True)
assert res.returncode == 0, res.stderr
cands = json.loads(res.stdout)["candidates"]
by_rule = {c["rule"]: c["ignored"] for c in cands}
assert by_rule.get("infix-cmp-boundary/v1") is True, by_rule
assert by_rule.get("boolean-op-swap/v1") is False, by_rule

# 3. Rich baseline preserves human-written reason across --write-baseline
base_path = os.path.join(scratch, "base.json")
bdata = json.load(open(base_path))
assert len(bdata["findings"]) >= 1
assert isinstance(bdata["findings"][0], dict)
assert "reason" in bdata["findings"][0] and "file" in bdata["findings"][0]
bdata["findings"][0]["reason"] = "documented equivalent contract"
with open(base_path, "w") as f:
    json.dump(bdata, f)

res = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json",
    "--checkpoint", os.path.join(scratch, "cp.jsonl"),
    "--baseline", base_path, "--write-baseline", base_path,
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res.returncode == 0, res.stderr
bdata2 = json.load(open(base_path))
assert bdata2["findings"][0]["reason"] == "documented equivalent contract", bdata2["findings"][0]

# 4. --checkpoint-reset-on-mismatch warns and clears stale context lines
stale_cp = os.path.join(scratch, "stale.jsonl")
with open(stale_cp, "w") as f:
    f.write("{\"ctx\":\"0000000000000000\",\"id\":\"tmt-0000000000000001\",\"verdictCode\":1}\n")
with open(os.path.join(scratch, "cp.jsonl")) as src, open(stale_cp, "a") as dst:
    dst.write(src.read())
res = subprocess.run([
    bin_path, "analyze", "--format", "json",
    "--checkpoint", stale_cp, "--checkpoint-reset-on-mismatch",
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res.returncode == 2, res.stderr
assert "stale entries" in res.stderr, res.stderr
assert "0000000000000000" not in open(stale_cp).read()

print("PASS: v0.3.0 dogfood CLI tests")
' "$BIN" "$SCRATCH"

echo "=== CLI Test 5: v0.4.0 dogfood fixes (list formats, selector validation, syntax forms, --check-dependents, partial baseline merge) ==="
python3 -c '
import json, os, subprocess, sys

bin_path, scratch = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])

# 1. ISSUE-002: list --format jsonl emits valid JSONL; list --format sarif exits 1
res = subprocess.run([bin_path, "list", "--format", "jsonl", "fixtures/ThresholdDemo.fst"],
                     capture_output=True, text=True)
assert res.returncode == 0, res.stderr
lines = [l for l in res.stdout.strip().splitlines() if l.strip()]
assert len(lines) >= 6
for l in lines:
    obj = json.loads(l)
    assert "id" in obj and "rule" in obj and "file" in obj

res = subprocess.run([bin_path, "list", "--format", "sarif", "fixtures/ThresholdDemo.fst"],
                     capture_output=True, text=True)
assert res.returncode == 1 and "sarif" in res.stderr.lower(), (res.returncode, res.stderr)

# 2. ISSUE-003 + cross-language: --fn typo, --lines missing file, --lines out of range, --only-rule suggestion, --require-candidates
res = subprocess.run([bin_path, "analyze", "--fn", "is_adult_wek", "--fail-on-gaps", "fixtures/ThresholdDemo.fst"],
                     capture_output=True, text=True)
assert res.returncode == 1 and "not found" in res.stderr, (res.returncode, res.stderr)

res = subprocess.run([bin_path, "list", "--lines", "MissingFile.fst:1", "fixtures/ThresholdDemo.fst"],
                     capture_output=True, text=True)
assert res.returncode == 1 and "did not match" in res.stderr, (res.returncode, res.stderr)

res = subprocess.run([bin_path, "list", "--lines", "fixtures/ThresholdDemo.fst:999", "fixtures/ThresholdDemo.fst"],
                     capture_output=True, text=True)
assert res.returncode == 1 and "exceeds file length" in res.stderr, (res.returncode, res.stderr)

res = subprocess.run([bin_path, "list", "--only-rule", "mach-cmp-boundry", "fixtures/ThresholdDemo.fst"],
                     capture_output=True, text=True)
assert res.returncode == 1 and "Did you mean" in res.stderr and "mach-cmp-boundary/v1" in res.stderr, (res.returncode, res.stderr)

res = subprocess.run([bin_path, "list", "--since", "HEAD", "--require-candidates", "fixtures/ThresholdDemo.fst"],
                     capture_output=True, text=True)
assert res.returncode == 1 and "zero mutation candidates" in res.stderr, (res.returncode, res.stderr)

# 3. ISSUE-006: all 4 F* syntax forms extracted
syn_fst = os.path.join(scratch, "SyntaxForms.fst")
with open(syn_fst, "w") as f:
    f.write(
        "module SyntaxForms\n"
        "module Money = FStar.UInt32\n"
        "open FStar.UInt32\n"
        "let qualified (a: Money.t) : Tot bool = FStar.UInt32.gte a 5000ul\n"
        "let aliased (a: Money.t) : Tot bool = Money.gte a 5000ul\n"
        "let opened (a: Money.t) : Tot bool = gte a 5000ul\n"
        "module U32 = FStar.UInt32\n"
        "let conventional (a: U32.t) : Tot bool = U32.gte a 5000ul\n"
    )
res = subprocess.run([bin_path, "list", "--format", "json", "--only-rule", "mach-cmp-boundary/v1", syn_fst],
                     capture_output=True, text=True)
assert res.returncode == 0, res.stderr
cands = json.loads(res.stdout)["candidates"]
assert len(cands) == 4, f"expected 4 mach-cmp-boundary candidates, got {len(cands)}: {cands}"

# 4. Partial-scope --write-baseline preserves out-of-scope entries & reasons
partial_base = os.path.join(scratch, "partial_base.json")
with open(os.path.join(scratch, "base.json")) as src, open(partial_base, "w") as dst:
    dst.write(src.read())
b_before = json.load(open(partial_base))
assert len(b_before["findings"]) >= 2
b_before["findings"][-1]["reason"] = "keep out-of-scope reason"
with open(partial_base, "w") as f:
    json.dump(b_before, f)
kept_id = b_before["findings"][-1]["id"]

res = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json",
    "--fn", "is_adult_strong",
    "--baseline", partial_base, "--write-baseline", partial_base,
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res.returncode == 0, res.stderr
b_after = json.load(open(partial_base))
ids_after = {x["id"]: x["reason"] for x in b_after["findings"]}
assert kept_id in ids_after and ids_after[kept_id] == "keep out-of-scope reason", b_after

# 5. ISSUE-004: --check-dependents catches mutant that breaks downstream caller proof
dep_dir = os.path.join(scratch, "dep_case")
os.makedirs(dep_dir, exist_ok=True)
with open(os.path.join(dep_dir, "Policy.fst"), "w") as f:
    f.write(
        "module Policy\n"
        "module U32 = FStar.UInt32\n"
        "let free_ship (amount: U32.t) : bool = U32.gte amount 5000ul\n"
    )
with open(os.path.join(dep_dir, "Caller.fst"), "w") as f:
    f.write(
        "module Caller\n"
        "module U32 = FStar.UInt32\n"
        "open Policy\n"
        "let boundary_is_free () : Lemma (free_ship 5000ul == true) = ()\n"
    )
res_mod = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--z3rlimit", "20", "-j", "1",
    "--only-rule", "mach-cmp-boundary/v1",
    os.path.join(dep_dir, "Policy.fst"), os.path.join(dep_dir, "Caller.fst")
], capture_output=True, text=True)
assert res_mod.returncode == 2, res_mod.stderr
d_mod = json.loads(res_mod.stdout)
assert d_mod["verificationScope"] == "module"
assert d_mod["summary"]["specGap"] == 1, d_mod

res_dep = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--z3rlimit", "20", "-j", "1",
    "--check-dependents", "--only-rule", "mach-cmp-boundary/v1",
    os.path.join(dep_dir, "Policy.fst"), os.path.join(dep_dir, "Caller.fst")
], capture_output=True, text=True)
assert res_dep.returncode == 0, res_dep.stderr
d_dep = json.loads(res_dep.stdout)
assert d_dep["verificationScope"] == "module+dependents"
assert d_dep["summary"]["proofKilled"] == 1, d_dep
assert "Caller.fst" in d_dep["results"][0].get("detail", ""), d_dep["results"][0]

# Also verify single-file target discovers sibling Caller.fst under --check-dependents
fstar = os.environ.get("FSTAR_EXE") or "docs.local/toolchains/fstar/bin/fstar.exe"
if os.path.isfile(fstar):
    fstar = os.path.abspath(fstar)
res_single = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--z3rlimit", "20", "-j", "1",
    "--check-dependents", "--only-rule", "mach-cmp-boundary/v1",
    "--fstar", fstar, "Policy.fst"
], cwd=dep_dir, capture_output=True, text=True)
assert res_single.returncode == 0, res_single.stderr
d_single = json.loads(res_single.stdout)
assert d_single["summary"]["proofKilled"] == 1, d_single
assert "Caller.fst" in d_single["results"][0].get("detail", ""), d_single["results"][0]

# A downstream interface that remains true for both mutants must not cause a rejection.
lib = os.path.join(dep_dir, "lib")
os.makedirs(lib)
os.rename(os.path.join(dep_dir, "Caller.fst"), os.path.join(lib, "Caller.fst"))
with open(os.path.join(lib, "Caller.fsti"), "w") as f:
    f.write("module Caller\nval sanity : unit -> Lemma (Policy.free_ship 6000ul == true)\n")
with open(os.path.join(lib, "Caller.fst"), "w") as f:
    f.write("module Caller\nlet sanity () = ()\n")
res_intf = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fstar, "--fstar-args", "--include lib",
    "--check-dependents", "--only-rule", "mach-cmp-boundary/v1", "Policy.fst"
], cwd=dep_dir, capture_output=True, text=True)
assert res_intf.returncode == 2, res_intf.stderr
d_intf = json.loads(res_intf.stdout)
assert d_intf["summary"]["specGap"] == 1 and d_intf["summary"]["proofKilled"] == 0, d_intf
assert "dependent" in d_intf["results"][0]["detail"], d_intf

print("PASS: v0.4.0 dogfood CLI tests")
' "$BIN" "$SCRATCH"

echo "=== CLI Test 6: v0.5.0 cross-language dogfood fixes (unknown config key, @col/:repl ignore, --baseline-timeout, --report-only, SIGTERM partial JSON, graceEscalated, infraError) ==="
python3 -c '
import json, os, signal, stat, subprocess, sys, time

bin_path = os.path.abspath(sys.argv[1])
scratch = os.path.abspath(sys.argv[2])

# 1. Unknown config key stops the run and names the tool version, also with --quiet
cfg_dir = os.path.join(scratch, "cfg_unknown_case")
os.makedirs(cfg_dir, exist_ok=True)
with open(os.path.join(cfg_dir, "targeted-mutation-fstar.json"), "w") as f:
    json.dump({"z3rlimit": 20, "bogusOptionKey": True}, f)
with open(os.path.join(cfg_dir, "M.fst"), "w") as f:
    f.write("module M\nlet f (x: int) : bool = x >= 10\n")
res = subprocess.run([bin_path, "list", "--quiet", "--format", "json", "M.fst"], cwd=cfg_dir, capture_output=True, text=True)
assert res.returncode == 1 and not res.stdout, (res.returncode, res.stdout)
assert "unknown config key \"bogusOptionKey\"" in res.stderr, res.stderr
assert "targeted-mutation-fstar " in res.stderr, res.stderr

# 2. Candidate-scoped tmt:ignore[rule:repl] and tmt:ignore[rule@col] + unknown rule warning
ig_fst = os.path.join(scratch, "IgnoreQual.fst")
with open(ig_fst, "w") as f:
    f.write(
        "module IgnoreQual\n"
        "module U32 = FStar.UInt32\n"
        "let f (x: U32.t) : bool = U32.gte x 18ul // tmt:ignore[int-literal-threshold:17ul]\n"
        "let g (a b: int) : bool = a < 10 && b < 20 // tmt:ignore[infix-cmp-boundary@29]\n"
        "let h (x: int) : bool = x >= 5 // tmt:ignore[typo-rule]\n"
    )
res = subprocess.run([bin_path, "list", "--format", "json", ig_fst], capture_output=True, text=True)
assert res.returncode == 0, res.stderr
assert "unknown rule \x27typo-rule\x27" in res.stderr, res.stderr
cands = json.loads(res.stdout)["candidates"]
f_17 = [c for c in cands if c["line"] == 3 and c["replacement"] == "17ul"]
f_19 = [c for c in cands if c["line"] == 3 and c["replacement"] == "19ul"]
assert len(f_17) == 1 and f_17[0]["ignored"] is True, f_17
assert len(f_19) == 1 and f_19[0]["ignored"] is False, f_19
g_cmps = sorted([c for c in cands if c["line"] == 4 and c["rule"] == "infix-cmp-boundary/v1"], key=lambda x: x["column"])
assert len(g_cmps) == 2 and g_cmps[0]["ignored"] is True and g_cmps[1]["ignored"] is False, g_cmps

# 3. --report-only validation & partial checkpoint report generation (no F* execution)
res_no_cp = subprocess.run([bin_path, "analyze", "--report-only", ig_fst], capture_output=True, text=True)
assert res_no_cp.returncode == 1 and "--report-only requires --checkpoint" in res_no_cp.stderr, res_no_cp.stderr

# Generate a full checkpoint on fixtures/ThresholdDemo.fst, then truncate to partial and run --report-only
cp_full = os.path.join(scratch, "cp_v050.jsonl")
res_run = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fn", "is_adult_weak",
    "--checkpoint", cp_full, "-j", "1", "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_run.returncode == 2, res_run.stderr
cp_lines = [l for l in open(cp_full).read().splitlines() if l.strip()]
assert len(cp_lines) == 3, cp_lines

cp_partial = os.path.join(scratch, "cp_partial.jsonl")
with open(cp_partial, "w") as f:
    f.write(cp_lines[0] + "\n")

res_ro = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fn", "is_adult_weak",
    "--checkpoint", cp_partial, "--report-only", "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_ro.returncode == 3, res_ro.stderr
d_ro = json.loads(res_ro.stdout)
assert d_ro.get("incomplete") is True, d_ro
assert d_ro.get("unevaluated") == 2, d_ro
assert d_ro["summary"]["total"] == 1 and len(d_ro["results"]) == 1, d_ro

# 3b. --report-only with --min-completion-rate 95 must fail (exit 3) when 2/3 are unevaluated
res_ro_gate = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fn", "is_adult_weak",
    "--checkpoint", cp_partial, "--report-only", "--min-completion-rate", "95",
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_ro_gate.returncode == 3, (res_ro_gate.returncode, res_ro_gate.stderr)

# 3c. --report-only --write-baseline must preserve unevaluated entries in existing baseline
ro_base = os.path.join(scratch, "ro_base.json")
with open(os.path.join(scratch, "base.json")) as src, open(ro_base, "w") as dst:
    dst.write(src.read())
before_cnt = len(json.load(open(ro_base))["findings"])
res_ro_bl = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fn", "is_adult_weak",
    "--checkpoint", cp_partial, "--report-only",
    "--baseline", ro_base, "--write-baseline", ro_base,
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_ro_bl.returncode == 3, res_ro_bl.stderr
after_cnt = len(json.load(open(ro_base))["findings"])
assert after_cnt == before_cnt, (before_cnt, after_cnt)

# 4. --baseline-timeout error message names --baseline-timeout SEC
fake_slow_base = os.path.join(scratch, "fake_slow_base.sh")
with open(fake_slow_base, "w") as f:
    f.write("#!/bin/sh\nsleep 5\n")
os.chmod(fake_slow_base, 0o755)
res_bt = subprocess.run([
    bin_path, "analyze", "--quiet", "--fstar", fake_slow_base,
    "--baseline-timeout", "1", "--kill-grace", "0", "--fn", "is_adult_weak",
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_bt.returncode == 1, (res_bt.returncode, res_bt.stderr)
assert "--baseline-timeout" in res_bt.stderr and "1s" in res_bt.stderr, res_bt.stderr

# 5. Fake fstar that passes baseline, then ignores SIGTERM on mutant -> graceEscalated: true
fake_esc = os.path.join(scratch, "fake_esc.sh")
with open(fake_esc, "w") as f:
    f.write(
        "#!/bin/sh\n"
        "for a in \"$@\"; do\n"
        "  if [ \"$a\" = \"--cache_checked_modules\" ] || [ \"$a\" = \"--dep\" ]; then exit 0; fi\n"
        "done\n"
        "trap \"\" TERM\n"
        "sleep 10\n"
    )
os.chmod(fake_esc, 0o755)
res_esc = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_esc,
    "--timeout", "1", "--kill-grace", "0", "-j", "1",
    "--fn", "is_adult_weak", "--only-rule", "mach-cmp-boundary/v1",
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_esc.returncode == 0, res_esc.stderr
d_esc = json.loads(res_esc.stdout)
assert d_esc["summary"].get("graceEscalated") == 1, d_esc
assert d_esc["results"][0].get("graceEscalated") is True, d_esc["results"][0]
assert "SIGKILL after --kill-grace" in d_esc["results"][0].get("detail", ""), d_esc["results"][0]

# 6. SIGTERM during -j 2 and -j 1 emits partial valid JSON and cleans up grandchild processes
pid_log = os.path.join(scratch, "grandchild_pids.txt")
fake_sigterm = os.path.join(scratch, "fake_sigterm.sh")
with open(fake_sigterm, "w") as f:
    f.write(
        "#!/bin/sh\n"
        "for a in \"$@\"; do\n"
        "  if [ \"$a\" = \"--cache_checked_modules\" ] || [ \"$a\" = \"--dep\" ]; then exit 0; fi\n"
        "done\n"
        f"echo $$ >> \"{pid_log}\"\n"
        "sleep 30\n"
        "exit 1\n"
    )
os.chmod(fake_sigterm, 0o755)
for jobs in ["2", "1"]:
    if os.path.exists(pid_log):
        os.remove(pid_log)
    t0 = time.time()
    proc = subprocess.Popen([
        bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_sigterm,
        "--timeout", "30", "--kill-grace", "1", "-j", jobs,
        "--fn", "is_adult_weak", "fixtures/ThresholdDemo.fst"
    ], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    # Wait until at least one grandchild fstar process starts
    for _ in range(40):
        if os.path.exists(pid_log) and os.path.getsize(pid_log) > 0:
            break
        time.sleep(0.05)
    proc.send_signal(signal.SIGTERM)
    out_sig, err_sig = proc.communicate(timeout=10)
    elapsed = time.time() - t0
    assert proc.returncode == 143, (jobs, proc.returncode, err_sig)
    assert elapsed < 8.0, f"jobs={jobs} took too long to stop on SIGTERM: {elapsed:.2f}s"
    d_sig = json.loads(out_sig)
    assert d_sig.get("incomplete") is True and d_sig.get("unevaluated", 0) > 0, (jobs, d_sig)
    if os.path.exists(pid_log):
        for line in open(pid_log).read().splitlines():
            if not line.strip():
                continue
            gpid = int(line.strip())
            try:
                os.kill(gpid, 0)
                raise AssertionError(f"grandchild PID {gpid} still alive after SIGTERM (jobs={jobs})")
            except ProcessLookupError:
                pass

# 7. Infrastructure failure (fstar killed by signal) reports mutant id + file:line on stderr and infraError:true in JSON
fake_crash = os.path.join(scratch, "fake_crash.sh")
with open(fake_crash, "w") as f:
    f.write(
        "#!/bin/sh\n"
        "for a in \"$@\"; do\n"
        "  if [ \"$a\" = \"--cache_checked_modules\" ] || [ \"$a\" = \"--dep\" ]; then exit 0; fi\n"
        "done\n"
        "kill -9 $$\n"
    )
os.chmod(fake_crash, 0o755)
res_cr = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_crash,
    "-j", "1", "--fn", "is_adult_weak", "--only-rule", "mach-cmp-boundary/v1",
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_cr.returncode == 3, (res_cr.returncode, res_cr.stderr)
assert "infrastructure failure on tmt-" in res_cr.stderr, res_cr.stderr
assert "fixtures/ThresholdDemo.fst:" in res_cr.stderr, res_cr.stderr
d_cr = json.loads(res_cr.stdout)
assert d_cr["results"][0].get("infraError") is True, d_cr["results"][0]
assert "killed by signal 9" in d_cr["results"][0].get("detail", ""), d_cr["results"][0]

print("PASS: v0.5.0 cross-language dogfood CLI tests")
' "$BIN" "$SCRATCH"

echo "=== CLI Test 7: v0.6.0 dogfood fixes (unconditional graceExited/graceEscalated, --after-abnormal-exit, baseline-failed JSON + timings, unused tmt:ignore) ==="
python3 -c '
import json, os, subprocess, sys

bin_path = os.path.abspath(sys.argv[1])
scratch = os.path.abspath(sys.argv[2])

# 1. Clean SIGTERM timeout reports graceExited:1, graceEscalated:0 and invokes --after-abnormal-exit hook
hook_log = os.path.join(scratch, "hook_v060.log")
fake_grace_exit = os.path.join(scratch, "fake_grace_exit.sh")
with open(fake_grace_exit, "w") as f:
    f.write(
        "#!/bin/sh\n"
        "for a in \"$@\"; do\n"
        "  if [ \"$a\" = \"--cache_checked_modules\" ] || [ \"$a\" = \"--dep\" ]; then exit 0; fi\n"
        "done\n"
        "trap \"exit 0\" TERM\n"
        "sleep 10\n"
    )
os.chmod(fake_grace_exit, 0o755)
res_ge = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_grace_exit,
    "--timeout", "1", "--kill-grace", "2", "-j", "1",
    "--after-abnormal-exit", f"echo \"$TMT_MUTANT_ID:$TMT_ABNORMAL_REASON\" >> \"{hook_log}\"",
    "--fn", "is_adult_weak", "--only-rule", "mach-cmp-boundary/v1",
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_ge.returncode == 0, res_ge.stderr
d_ge = json.loads(res_ge.stdout)
assert d_ge.get("evaluation") == "complete", d_ge
assert d_ge["summary"].get("graceExited") == 1, d_ge["summary"]
assert d_ge["summary"].get("graceEscalated") == 0, d_ge["summary"]
assert d_ge["results"][0].get("graceExited") is True, d_ge["results"][0]
hook_lines = open(hook_log).read().strip().splitlines()
assert len(hook_lines) == 1 and hook_lines[0].startswith("tmt-") and hook_lines[0].endswith(":timeout"), hook_lines

# 2. --after-abnormal-exit hook via project config key "afterAbnormalExit" + failing hook warns without crashing
cfg_dir = os.path.join(scratch, "cfg_v060")
os.makedirs(cfg_dir, exist_ok=True)
with open(os.path.join(cfg_dir, "targeted-mutation-fstar.json"), "w") as f:
    json.dump({"afterAbnormalExit": "echo hook-fail >&2; exit 3"}, f)
res_hf = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_grace_exit,
    "--timeout", "1", "--kill-grace", "2", "-j", "1",
    "--fn", "is_adult_weak", "--only-rule", "mach-cmp-boundary/v1",
    os.path.abspath("fixtures/ThresholdDemo.fst")
], cwd=cfg_dir, capture_output=True, text=True)
assert res_hf.returncode == 0, res_hf.stderr
assert "unknown config key" not in res_hf.stderr, res_hf.stderr
assert "--after-abnormal-exit hook exited 3" in res_hf.stderr, res_hf.stderr

# 3. Baseline F* timeout across 2 files emits valid JSON evaluation=baseline-failed + per-module baselineTimings
multi_dir = os.path.join(scratch, "multi_base")
os.makedirs(multi_dir, exist_ok=True)
with open(os.path.join(multi_dir, "A_fast.fst"), "w") as f:
    f.write("module A_fast\nlet f (x:int) : bool = x < 10\n")
with open(os.path.join(multi_dir, "B_slow.fst"), "w") as f:
    f.write("module B_slow\nlet g (x:int) : bool = x > 10\n")
fake_multi_base = os.path.join(scratch, "fake_multi_base.sh")
with open(fake_multi_base, "w") as f:
    f.write(
        "#!/bin/sh\n"
        "for a in \"$@\"; do\n"
        "  if [ \"$a\" = \"--dep\" ]; then exit 0; fi\n"
        "done\n"
        "for a in \"$@\"; do\n"
        "  case \"$a\" in\n"
        "    *B_slow.fst) sleep 5 ;;\n"
        "  esac\n"
        "done\n"
        "exit 0\n"
    )
os.chmod(fake_multi_base, 0o755)
res_mb = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_multi_base,
    "--baseline-timeout", "1", "--kill-grace", "0", multi_dir
], capture_output=True, text=True)
assert res_mb.returncode == 1, (res_mb.returncode, res_mb.stderr)
assert "Baseline timings:" in res_mb.stderr and "B_slow.fst" in res_mb.stderr, res_mb.stderr
d_mb = json.loads(res_mb.stdout)
assert d_mb.get("evaluation") == "baseline-failed", d_mb
assert d_mb.get("baselineStage") == "fstar", d_mb
assert d_mb.get("incomplete") is True, d_mb
timings = d_mb.get("baselineTimings", [])
assert len(timings) == 2, timings
assert timings[0]["status"] == "ok" and "A_fast.fst" in timings[0]["file"], timings
assert timings[1]["status"] == "timeout" and "B_slow.fst" in timings[1]["file"], timings

# 4. Baseline --test-cmd failure emits baseline-failed JSON with UTF-8-safe stderr excerpt
fake_ok_fstar = os.path.join(scratch, "fake_ok_fstar.sh")
with open(fake_ok_fstar, "w") as f:
    f.write("#!/bin/sh\nexit 0\n")
os.chmod(fake_ok_fstar, 0o755)
jp_msg = "あ" * 80 + "test-suite-boom-42"
res_tcf = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "--test-cmd", f"printf \"%s\\n\" \"{jp_msg}\" >&2; exit 1",
    "--fn", "is_adult_weak", "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_tcf.returncode == 1, (res_tcf.returncode, res_tcf.stderr)
d_tcf = json.loads(res_tcf.stdout)
assert d_tcf.get("evaluation") == "baseline-failed", d_tcf
assert d_tcf.get("baselineStage") == "test-cmd", d_tcf
assert "あああ" in d_tcf.get("baselineError", ""), d_tcf
assert len(d_tcf.get("baselineTimings", [])) >= 1, d_tcf

# 4b. Layer 2 --test-cmd child dying by signal (inner sh killed by SIGABRT -> outer sh exits 134) triggers --after-abnormal-exit with signal
sig_hook_log = os.path.join(scratch, "sig_hook_v060.log")
res_sig_l2 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "--test-cmd", "if grep -q \"U32.gt \" \"$TMT_MUTANT_FILE\"; then sh -c \x27kill -ABRT $$\x27; exit $?; fi; exit 0",
    "--after-abnormal-exit", f"echo \"$TMT_MUTANT_ID:$TMT_ABNORMAL_REASON\" >> \"{sig_hook_log}\"",
    "-j", "1", "--fn", "is_adult_weak", "--only-rule", "mach-cmp-boundary/v1",
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_sig_l2.returncode == 2, res_sig_l2.stderr
assert json.loads(res_sig_l2.stdout)["summary"]["specGapKilledByTest"] == 1, res_sig_l2.stdout
sig_lines = open(sig_hook_log).read().strip().splitlines()
assert len(sig_lines) == 1 and sig_lines[0].endswith(":signal"), sig_lines

# 4c. Direct execvp F* returning normal exit 134 must NOT trigger --after-abnormal-exit (not a signal)
no_hook_log = os.path.join(scratch, "no_hook_v060.log")
fake_exit134 = os.path.join(scratch, "fake_exit134.sh")
with open(fake_exit134, "w") as f:
    f.write(
        "#!/bin/sh\n"
        "for a in \"$@\"; do\n"
        "  if [ \"$a\" = \"--cache_checked_modules\" ] || [ \"$a\" = \"--dep\" ]; then exit 0; fi\n"
        "done\n"
        "exit 134\n"
    )
os.chmod(fake_exit134, 0o755)
res_e134 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_exit134,
    "--after-abnormal-exit", f"echo triggered >> \"{no_hook_log}\"",
    "-j", "1", "--fn", "is_adult_weak", "--only-rule", "mach-cmp-boundary/v1",
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_e134.returncode == 3, res_e134.stderr
assert not os.path.exists(no_hook_log), "direct exit 134 must not trigger signal hook"

# 5. Unused tmt:ignore warning without false positives on scoped --lines runs
unused_fst = os.path.join(scratch, "UnusedTest.fst")
with open(unused_fst, "w") as f:
    f.write(
        "module UnusedTest\n"
        "let ok_fn (x: int) : bool = x >= 18 // tmt:ignore[infix-cmp-boundary:>]\n"
        "let unused_qual (x: int) : bool = x >= 18 // tmt:ignore[infix-cmp-boundary@99]\n"
        "let unused_plain (x: int) : int = x // tmt:ignore\n"
    )
res_un = subprocess.run([bin_path, "list", "--format", "json", unused_fst], capture_output=True, text=True)
assert res_un.returncode == 0, res_un.stderr
assert f"{unused_fst}:2:" not in res_un.stderr, res_un.stderr
assert f"{unused_fst}:3: unused tmt:ignore directive" in res_un.stderr, res_un.stderr
assert f"{unused_fst}:4: unused tmt:ignore directive" in res_un.stderr, res_un.stderr

# Scoped --lines on line 2 must NOT false-positive on valid directive at line 2
valid_only_fst = os.path.join(scratch, "ValidOnly.fst")
with open(valid_only_fst, "w") as f:
    f.write(
        "module ValidOnly\n"
        "let a (x: int) : bool = x >= 18 // tmt:ignore[infix-cmp-boundary:>]\n"
        "let b (x: int) : bool = x < 5\n"
    )
res_sc = subprocess.run([bin_path, "list", "--lines", f"{valid_only_fst}:3", valid_only_fst], capture_output=True, text=True)
assert res_sc.returncode == 0, res_sc.stderr
assert "unused tmt:ignore" not in res_sc.stderr, res_sc.stderr

print("PASS: v0.6.0 cross-language dogfood CLI tests")
' "$BIN" "$SCRATCH"

echo "=== CLI Test 8: v0.7.0 dogfood fixes (--audit-ignores, --after-failed-trial, stage timeout detail, --no-config, dep-graph timeout/stderr) ==="
python3 -c '
import json, os, subprocess, sys

bin_path = os.path.abspath(sys.argv[1])
scratch = os.path.abspath(sys.argv[2])

# 1. --audit-ignores catches tmt:ignore hiding a mutation killed by F* proof (and does not collide with normal checkpoint)
fake_kill_fstar = os.path.join(scratch, "fake_kill_fstar_v070.sh")
with open(fake_kill_fstar, "w") as f:
    f.write(
        "#!/bin/sh\n"
        "for a in \"$@\"; do\n"
        "  if [ \"$a\" = \"--cache_checked_modules\" ] || [ \"$a\" = \"--dep\" ]; then exit 0; fi\n"
        "done\n"
        "echo \"proof rejected\" >&2\n"
        "exit 1\n"
    )
os.chmod(fake_kill_fstar, 0o755)

ign_fst = os.path.join(scratch, "IgnAudit.fst")
with open(ign_fst, "w") as f:
    f.write(
        "module IgnAudit\n"
        "let f (x: int) : bool = x >= 18 // tmt:ignore[infix-cmp-boundary:>]\n"
    )

cp_v070 = os.path.join(scratch, "cp_v070.jsonl")
res_norm = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_kill_fstar,
    "--checkpoint", cp_v070, "--only-rule", "infix-cmp-boundary/v1", "-j", "1", ign_fst
], capture_output=True, text=True)
assert res_norm.returncode == 0, res_norm.stderr
d_norm = json.loads(res_norm.stdout)
assert d_norm["summary"]["ignored"] == 1, d_norm
assert "ignoredKillable" not in d_norm["summary"], d_norm

res_aud = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_kill_fstar,
    "--audit-ignores", "--checkpoint", cp_v070, "--only-rule", "infix-cmp-boundary/v1", "-j", "1", ign_fst
], capture_output=True, text=True)
assert res_aud.returncode == 0, res_aud.stderr
d_aud = json.loads(res_aud.stdout)
assert d_aud["summary"]["ignored"] == 1, d_aud
assert d_aud["summary"]["ignoredKillable"] == 1, d_aud
assert d_aud["results"][0].get("ignoredKillable") is True, d_aud
assert "hides a killable mutation" in res_aud.stderr and "killed by F* proof" in res_aud.stderr, res_aud.stderr

# 2. --audit-ignores + Layer 2 --test-cmd catches tmt:ignore hiding a mutation killed by Layer 2 test
fake_ok_fstar = os.path.join(scratch, "fake_ok_fstar_v070.sh")
with open(fake_ok_fstar, "w") as f:
    f.write("#!/bin/sh\nexit 0\n")
os.chmod(fake_ok_fstar, 0o755)

aft_log = os.path.join(scratch, "aft_v070.log")
res_aud_l2 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "--audit-ignores", "--only-rule", "infix-cmp-boundary/v1", "-j", "1",
    "--test-cmd", "if grep -q \"x > 18\" \"$TMT_MUTANT_FILE\"; then exit 1; fi; exit 0",
    "--after-failed-trial", f"echo \"$TMT_MUTANT_ID:$TMT_TRIAL_OUTCOME\" >> \"{aft_log}\"",
    ign_fst
], capture_output=True, text=True)
assert res_aud_l2.returncode == 0, res_aud_l2.stderr
d_aud_l2 = json.loads(res_aud_l2.stdout)
assert d_aud_l2["summary"]["ignoredKillable"] == 1, d_aud_l2
assert "killed by Layer 2 test" in res_aud_l2.stderr, res_aud_l2.stderr
aft_lines = open(aft_log).read().strip().splitlines()
assert len(aft_lines) == 1 and aft_lines[0].endswith(":failed"), aft_lines

# 3. Layer 1 stage 1 timeout detail includes stage breakdown
fake_slow_fstar = os.path.join(scratch, "fake_slow_fstar_v070.sh")
with open(fake_slow_fstar, "w") as f:
    f.write(
        "#!/bin/sh\n"
        "for a in \"$@\"; do\n"
        "  if [ \"$a\" = \"--cache_checked_modules\" ] || [ \"$a\" = \"--dep\" ]; then exit 0; fi\n"
        "done\n"
        "sleep 5\n"
    )
os.chmod(fake_slow_fstar, 0o755)
res_st1 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_slow_fstar,
    "--timeout", "1", "--kill-grace", "1", "-j", "1",
    "--fn", "is_adult_weak", "--only-rule", "mach-cmp-boundary/v1",
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_st1.returncode == 0, res_st1.stderr
d_st1 = json.loads(res_st1.stdout)
assert d_st1["summary"]["timeout"] == 1, d_st1
assert "stage 1: --admit_except" in d_st1["results"][0].get("detail", ""), d_st1

# 3b. --audit-ignores timeout reports verdict=timeout, triggers --fail-on-timeout (exit 2), and preserves detail in --report-only
cp_aud_to = os.path.join(scratch, "cp_aud_to_v070.jsonl")
res_aud_to = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_slow_fstar,
    "--audit-ignores", "--timeout", "1", "--kill-grace", "1", "--fail-on-timeout",
    "--checkpoint", cp_aud_to, "--only-rule", "infix-cmp-boundary/v1", "-j", "1", ign_fst
], capture_output=True, text=True)
assert res_aud_to.returncode == 3, (res_aud_to.returncode, res_aud_to.stderr)
d_aud_to = json.loads(res_aud_to.stdout)
assert d_aud_to["summary"]["timeout"] == 1 and d_aud_to["summary"]["ignored"] == 0, d_aud_to
assert "stage 1: --admit_except" in d_aud_to["results"][0].get("detail", ""), d_aud_to

res_aud_ro = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--audit-ignores",
    "--fstar", fake_slow_fstar, "--timeout", "1", "--checkpoint", cp_aud_to, "--report-only",
    "--only-rule", "infix-cmp-boundary/v1", ign_fst
], capture_output=True, text=True)
assert res_aud_ro.returncode == 0, res_aud_ro.stderr
d_aud_ro = json.loads(res_aud_ro.stdout)
assert d_aud_ro["summary"]["timeout"] == 1, d_aud_ro
assert "stage 1: --admit_except" in d_aud_ro["results"][0].get("detail", ""), d_aud_ro

# 4. --no-config bypasses targeted-mutation-fstar.json in cwd
cfg_dir = os.path.join(scratch, "noconfig_dir")
os.makedirs(cfg_dir, exist_ok=True)
with open(os.path.join(cfg_dir, "targeted-mutation-fstar.json"), "w") as f:
    json.dump({"unknownKeyForNoConfigTest": True, "exclude": ["*.fst"]}, f)
sub_fst = os.path.join(cfg_dir, "Sub.fst")
with open(sub_fst, "w") as f:
    f.write("module Sub\nlet g (x: int) : bool = x >= 10\n")

res_with_cfg = subprocess.run([bin_path, "list", "--format", "json", "Sub.fst"], cwd=cfg_dir, capture_output=True, text=True)
assert res_with_cfg.returncode == 1, res_with_cfg.stderr
assert "unknownKeyForNoConfigTest" in res_with_cfg.stderr, res_with_cfg.stderr

res_no_cfg = subprocess.run([bin_path, "list", "--no-config", "--format", "json", "Sub.fst"], cwd=cfg_dir, capture_output=True, text=True)
assert res_no_cfg.returncode == 0, res_no_cfg.stderr
assert "unknownKeyForNoConfigTest" not in res_no_cfg.stderr, res_no_cfg.stderr
assert json.loads(res_no_cfg.stdout)["count"] >= 1

# --exclude --no-config must treat --no-config as a pattern value, NOT disable config loading
res_val_cfg = subprocess.run([bin_path, "list", "--exclude", "--no-config", "--format", "json", "Sub.fst"], cwd=cfg_dir, capture_output=True, text=True)
assert res_val_cfg.returncode == 1, res_val_cfg.stderr
assert "unknownKeyForNoConfigTest" in res_val_cfg.stderr, res_val_cfg.stderr

# 5. --check-dependents dep-graph failure surfaces stderr excerpt and timeout honors --baseline-timeout + --after-abnormal-exit
fake_dep_fail = os.path.join(scratch, "fake_dep_fail_v070.sh")
with open(fake_dep_fail, "w") as f:
    f.write(
        "#!/bin/sh\n"
        "for a in \"$@\"; do\n"
        "  if [ \"$a\" = \"--dep\" ]; then echo \"dep-parse-boom-99\" >&2; exit 2; fi\n"
        "done\n"
        "exit 0\n"
    )
os.chmod(fake_dep_fail, 0o755)
res_df = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_dep_fail,
    "--check-dependents", "--fn", "is_adult_weak", "--only-rule", "mach-cmp-boundary/v1",
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_df.returncode == 1, res_df.stderr
d_df = json.loads(res_df.stdout)
assert d_df.get("evaluation") == "baseline-failed" and d_df.get("baselineStage") == "dep-graph", d_df
assert "dep-parse-boom-99" in d_df.get("baselineError", ""), d_df

fake_dep_slow = os.path.join(scratch, "fake_dep_slow_v070.sh")
with open(fake_dep_slow, "w") as f:
    f.write(
        "#!/bin/sh\n"
        "for a in \"$@\"; do\n"
        "  if [ \"$a\" = \"--dep\" ]; then sleep 5; exit 0; fi\n"
        "done\n"
        "exit 0\n"
    )
os.chmod(fake_dep_slow, 0o755)
dep_hook_log = os.path.join(scratch, "dep_hook_v070.log")
res_dt = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_dep_slow,
    "--check-dependents", "--baseline-timeout", "1", "--kill-grace", "1",
    "--after-abnormal-exit", f"echo \"$TMT_MUTANT_ID:$TMT_ABNORMAL_REASON\" >> \"{dep_hook_log}\"",
    "--fn", "is_adult_weak", "--only-rule", "mach-cmp-boundary/v1",
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_dt.returncode == 1, res_dt.stderr
d_dt = json.loads(res_dt.stdout)
assert d_dt.get("evaluation") == "baseline-failed" and d_dt.get("baselineStage") == "fstar", d_dt
assert "--baseline-timeout" in d_dt.get("baselineError", ""), d_dt
dep_hook_lines = open(dep_hook_log).read().strip().splitlines()
assert "baseline:timeout" in dep_hook_lines, dep_hook_lines

# 5b. With --cache-dir (skipping baseline cache build), dep-graph timeout reports baselineStage=dep-graph and baseline-dep-graph:timeout
cache_dir_v070 = os.path.join(scratch, "prebuilt_cache_v070")
os.makedirs(cache_dir_v070, exist_ok=True)
with open(os.path.join(cache_dir_v070, "Dep.fst.checked"), "wb") as checked:
    checked.write(b"fixture")
dep_hook_log2 = os.path.join(scratch, "dep_hook2_v070.log")
res_dt2 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_dep_slow,
    "--cache-dir", cache_dir_v070, "--check-dependents", "--baseline-timeout", "1", "--kill-grace", "1",
    "--after-abnormal-exit", f"echo \"$TMT_MUTANT_ID:$TMT_ABNORMAL_REASON\" >> \"{dep_hook_log2}\"",
    "--fn", "is_adult_weak", "--only-rule", "mach-cmp-boundary/v1",
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_dt2.returncode == 1, res_dt2.stderr
d_dt2 = json.loads(res_dt2.stdout)
assert d_dt2.get("evaluation") == "baseline-failed" and d_dt2.get("baselineStage") == "dep-graph", d_dt2
assert "--baseline-timeout" in d_dt2.get("baselineError", ""), d_dt2
dep_hook_lines2 = open(dep_hook_log2).read().strip().splitlines()
assert "baseline-dep-graph:timeout" in dep_hook_lines2, dep_hook_lines2

print("PASS: v0.7.0 cross-language dogfood CLI tests")
' "$BIN" "$SCRATCH"

echo "=== CLI Test 9: v0.8.0 dogfood fixes (--skip-killed-from, explicit Layer 2 timeout, Layer 2 & baseline SIGTERM + per-trial checkpoint) ==="
python3 -c '
import json, os, signal, subprocess, sys, time

bin_path = os.path.abspath(sys.argv[1])
scratch = os.path.abspath(sys.argv[2])

fake_ok_fstar = os.path.join(scratch, "fake_ok_fstar_v080.sh")
with open(fake_ok_fstar, "w") as f:
    f.write("#!/bin/sh\nexit 0\n")
os.chmod(fake_ok_fstar, 0o755)

# 1. --skip-killed-from two-stage workflow (unit -> e2e, -j 1 and -j 2)
unit_json = os.path.join(scratch, "unit_v080.json")
res_unit = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "-j", "1", "--lines", "fixtures/ThresholdDemo.fst:9-10",
    "--test-cmd", "sed -n \"10p\" \"$TMT_MUTANT_FILE\" | grep -q \"18ul\"",
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_unit.returncode == 2, res_unit.stderr
with open(unit_json, "w") as f:
    f.write(res_unit.stdout)
d_unit = json.loads(res_unit.stdout)
assert d_unit["summary"]["specGap"] == 2 and d_unit["summary"]["survived"] == 1, d_unit

for jobs in ["1", "2"]:
    e2e_log = os.path.join(scratch, f"e2e_v080_j{jobs}.log")
    if os.path.exists(e2e_log):
        os.remove(e2e_log)
    res_e2e = subprocess.run([
        bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
        "-j", jobs, "--lines", "fixtures/ThresholdDemo.fst:9-10",
        "--skip-killed-from", unit_json,
        "--test-cmd", f"echo run >> \"{e2e_log}\"; sed -n \"10p\" \"$TMT_MUTANT_FILE\" | grep -q \"U32.gte\"",
        "fixtures/ThresholdDemo.fst"
    ], capture_output=True, text=True)
    assert res_e2e.returncode == 2, (jobs, res_e2e.stderr)
    d_e2e = json.loads(res_e2e.stdout)
    assert d_e2e["summary"].get("skippedFromPriorReport") == 2, (jobs, d_e2e)
    assert d_e2e["summary"]["specGap"] == 3 and d_e2e["summary"]["survived"] == 0, (jobs, d_e2e)
    prior_items = [r for r in d_e2e["results"] if r.get("evidence") == "prior-report"]
    assert len(prior_items) == 2, (jobs, prior_items)
    # 1 baseline run + 1 surviving mutant run = 2 invocations (the 2 killed in unit_json were skipped!)
    log_lines = open(e2e_log).read().strip().splitlines()
    assert len(log_lines) == 2, (jobs, log_lines)
    if jobs == "1":
        e2e_json = os.path.join(scratch, "e2e_v080.json")
        with open(e2e_json, "w") as f:
            f.write(res_e2e.stdout)

# 1b. When all mutants are already killed in prior report, both F* and --test-cmd baselines are skipped!
res_all_skip = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json",
    "--fstar", "/nonexistent/fstar.exe", "--test-cmd", "exit 1",
    "--lines", "fixtures/ThresholdDemo.fst:9-10",
    "--skip-killed-from", e2e_json,
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_all_skip.returncode == 2, res_all_skip.stderr
d_all_skip = json.loads(res_all_skip.stdout)
assert d_all_skip["summary"].get("skippedFromPriorReport") == 3, d_all_skip

# 1c. Proof-only spec_gap (testRan: false) is NOT skipped when running Layer 2
po_json = os.path.join(scratch, "po_v080.json")
res_po = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "--proof-only", "-j", "1", "--lines", "fixtures/ThresholdDemo.fst:9-10",
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_po.returncode == 2, res_po.stderr
with open(po_json, "w") as f:
    f.write(res_po.stdout)
res_po_next = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "-j", "1", "--lines", "fixtures/ThresholdDemo.fst:9-10",
    "--skip-killed-from", po_json, "--test-cmd", "true",
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_po_next.returncode == 2, res_po_next.stderr
d_po_next = json.loads(res_po_next.stdout)
assert d_po_next["summary"].get("skippedFromPriorReport") == 0, d_po_next
assert d_po_next["summary"]["survived"] == 3, d_po_next

# 1d. Missing or malformed --skip-killed-from file exits 1 WITHOUT resetting existing checkpoint
keep_cp = os.path.join(scratch, "keep_cp_v080.jsonl")
with open(keep_cp, "w") as f:
    f.write("{\"ctx\":\"stale\",\"id\":\"tmt-old\",\"verdictCode\":1}\n")
res_missing_pk = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "--checkpoint", keep_cp, "--checkpoint-reset-on-mismatch",
    "--skip-killed-from", os.path.join(scratch, "no_such_report.json"),
    "--lines", "fixtures/ThresholdDemo.fst:9-10", "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_missing_pk.returncode == 1, res_missing_pk.stderr
assert "cannot read --skip-killed-from" in res_missing_pk.stderr, res_missing_pk.stderr
assert "tmt-old" in open(keep_cp).read(), "checkpoint must not be mutated when --skip-killed-from fails"

# 1e. Current tmt:ignore takes precedence over prior report killed status (even with --fail-on-spec-gaps)
ign_override_fst = os.path.join(scratch, "IgnOverride.fst")
with open(ign_override_fst, "w") as f:
    f.write("module IgnOverride\nlet f (x: int) : bool = x >= 18\n")
res_pre_ign = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--test-cmd", "grep -q \"x >= 18\" \"$TMT_MUTANT_FILE\"",
    ign_override_fst
], capture_output=True, text=True)
assert res_pre_ign.returncode == 2, res_pre_ign.stderr
pre_ign_json = os.path.join(scratch, "pre_ign_v080.json")
with open(pre_ign_json, "w") as f:
    f.write(res_pre_ign.stdout)
with open(ign_override_fst, "w") as f:
    f.write("module IgnOverride\nlet f (x: int) : bool = x >= 18 // tmt:ignore equivalent\n")
for jobs in ["1", "2"]:
    res_post_ign = subprocess.run([
        bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
        "-j", jobs, "--only-rule", "infix-cmp-boundary/v1",
        "--skip-killed-from", pre_ign_json, "--fail-on-spec-gaps",
        ign_override_fst
    ], capture_output=True, text=True)
    assert res_post_ign.returncode == 0, (jobs, res_post_ign.returncode, res_post_ign.stderr)
    d_post_ign = json.loads(res_post_ign.stdout)
    assert d_post_ign["summary"]["ignored"] == 1 and d_post_ign["summary"]["specGap"] == 0, (jobs, d_post_ign)
    assert d_post_ign["summary"].get("skippedFromPriorReport") == 0, (jobs, d_post_ign)

# 1f. Modifying another line of the source file invalidates prior report reuse even when finding_id is unchanged
stale_src_fst = os.path.join(scratch, "StaleSrc.fst")
with open(stale_src_fst, "w") as f:
    f.write("module StaleSrc\nlet f (x: int) : bool = x >= 18\nlet helper = 1\n")
res_stale1 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--test-cmd", "grep -q \"x >= 18\" \"$TMT_MUTANT_FILE\"",
    stale_src_fst
], capture_output=True, text=True)
assert res_stale1.returncode == 2, res_stale1.stderr
stale1_json = os.path.join(scratch, "stale1_v080.json")
with open(stale1_json, "w") as f:
    f.write(res_stale1.stdout)
# Change line 3 while keeping line 2 (and its finding_id) identical
with open(stale_src_fst, "w") as f:
    f.write("module StaleSrc\nlet f (x: int) : bool = x >= 18\nlet helper = 2\n")
res_stale2 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--skip-killed-from", stale1_json, "--test-cmd", "test -f \"$TMT_MUTANT_FILE\"",
    stale_src_fst
], capture_output=True, text=True)
assert res_stale2.returncode == 2, res_stale2.stderr
d_stale2 = json.loads(res_stale2.stdout)
assert d_stale2["summary"].get("skippedFromPriorReport") == 0, d_stale2
assert d_stale2["summary"]["survived"] == 1, d_stale2

# 2. Explicit --timeout is honored directly by Layer 2 --test-cmd (not doubled to 2x)
res_l2_to = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "-j", "1", "--timeout", "1", "--kill-grace", "0",
    "--only-rule", "mach-cmp-boundary/v1", "--fn", "is_adult_weak",
    "--test-cmd", "if grep -q \"U32.gt \" \"$TMT_MUTANT_FILE\"; then sleep 5; fi; exit 0",
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_l2_to.returncode == 0, res_l2_to.stderr
d_l2_to = json.loads(res_l2_to.stdout)
assert d_l2_to["summary"]["timeout"] == 1, d_l2_to
assert "timed out after 1s" in d_l2_to["results"][0].get("detail", ""), d_l2_to["results"][0]

# 3. Layer 2 SIGTERM after 1st trial completes: valid partial JSON + per-trial checkpoint + resume
cp_l2_sig = os.path.join(scratch, "cp_l2_sig_v080.jsonl")
l2_run_log = os.path.join(scratch, "l2_sig_runs_v080.log")
l2_started_flag = os.path.join(scratch, "l2_trial2_started_v080.flag")
l2_sig_script = os.path.join(scratch, "l2_sig_test_v080.sh")
with open(l2_sig_script, "w") as f:
    f.write(
        "#!/bin/sh\n"
        f"echo trial >> \"{l2_run_log}\"\n"
        # Mutants on line 10: 1st is gte->gt (fast), 2nd is 18ul->17ul (sleeps unless FAST_RESUME=1)
        "if [ \"${FAST_RESUME:-0}\" != \"1\" ] && sed -n \"10p\" \"$1\" | grep -q \"17ul\"; then\n"
        f"  touch \"{l2_started_flag}\"\n"
        "  sleep 20\n"
        "fi\n"
        "exit 0\n"
    )
os.chmod(l2_sig_script, 0o755)

proc_l2 = subprocess.Popen([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "-j", "1", "--timeout", "30", "--kill-grace", "1",
    "--checkpoint", cp_l2_sig,
    "--lines", "fixtures/ThresholdDemo.fst:9-10",
    "--test-cmd", f"sh \"{l2_sig_script}\" \"$TMT_MUTANT_FILE\"",
    "fixtures/ThresholdDemo.fst"
], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
for _ in range(100):
    if os.path.exists(l2_started_flag) and os.path.exists(cp_l2_sig) and os.path.getsize(cp_l2_sig) > 0:
        break
    time.sleep(0.05)
assert os.path.exists(l2_started_flag), "trial 2 did not start in time"
# Verify per-trial checkpoint persistence BEFORE sending SIGTERM!
cp_lines_mid = [l for l in open(cp_l2_sig).read().splitlines() if l.strip()]
assert len(cp_lines_mid) == 1, f"expected 1 checkpoint entry mid-run, got {len(cp_lines_mid)}"

proc_l2.send_signal(signal.SIGTERM)
out_l2_sig, err_l2_sig = proc_l2.communicate(timeout=10)
assert proc_l2.returncode == 143, (proc_l2.returncode, err_l2_sig)
d_l2_sig = json.loads(out_l2_sig)
assert d_l2_sig.get("evaluation") == "incomplete", d_l2_sig
assert d_l2_sig.get("incomplete") is True, d_l2_sig
assert d_l2_sig.get("unevaluated") == 2, d_l2_sig
assert len(d_l2_sig.get("results", [])) == 1, d_l2_sig

# Resume from checkpoint: skips the 1 completed trial and evaluates only the remaining 2 (plus 1 baseline)
if os.path.exists(l2_run_log):
    os.remove(l2_run_log)
env_resume = dict(os.environ, FAST_RESUME="1")
res_resume = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "-j", "1", "--timeout", "30",
    "--checkpoint", cp_l2_sig,
    "--lines", "fixtures/ThresholdDemo.fst:9-10",
    "--test-cmd", f"sh \"{l2_sig_script}\" \"$TMT_MUTANT_FILE\"",
    "fixtures/ThresholdDemo.fst"
], env=env_resume, capture_output=True, text=True, timeout=15)
assert res_resume.returncode == 2, res_resume.stderr
d_resume = json.loads(res_resume.stdout)
assert d_resume.get("evaluation") == "complete" and d_resume["summary"]["total"] == 3, d_resume
resume_runs = open(l2_run_log).read().strip().splitlines()
assert len(resume_runs) == 3, f"expected 1 baseline + 2 remaining trials, got {len(resume_runs)}"

# 4. SIGTERM during F* baseline with --check-dependents emits valid partial JSON without running dep-graph
base_started = os.path.join(scratch, "base_started_v080.flag")
fake_slow_base = os.path.join(scratch, "fake_slow_base_v080.sh")
with open(fake_slow_base, "w") as f:
    f.write(
        "#!/bin/sh\n"
        "for a in \"$@\"; do\n"
        "  if [ \"$a\" = \"--dep\" ]; then exit 0; fi\n"
        "done\n"
        f"touch \"{base_started}\"\n"
        "sleep 20\n"
    )
os.chmod(fake_slow_base, 0o755)
proc_base = subprocess.Popen([
    bin_path, "analyze", "--format", "json", "--fstar", fake_slow_base,
    "--check-dependents", "--kill-grace", "1",
    "--lines", "fixtures/ThresholdDemo.fst:9-10", "fixtures/ThresholdDemo.fst"
], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
for _ in range(100):
    if os.path.exists(base_started):
        break
    time.sleep(0.05)
proc_base.send_signal(signal.SIGTERM)
out_bs, err_bs = proc_base.communicate(timeout=10)
assert proc_base.returncode == 143, (proc_base.returncode, err_bs)
assert "Dependents scope" not in err_bs, err_bs
d_bs = json.loads(out_bs)
assert d_bs.get("evaluation") == "incomplete" and d_bs.get("incomplete") is True, d_bs
assert d_bs.get("unevaluated") == 3, d_bs

# 5. SIGTERM during baseline preserves already-resolved prior-report results in partial JSON
if os.path.exists(base_started):
    os.remove(base_started)
proc_base_pk = subprocess.Popen([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_slow_base,
    "--kill-grace", "1", "--skip-killed-from", unit_json,
    "--lines", "fixtures/ThresholdDemo.fst:9-10", "fixtures/ThresholdDemo.fst"
], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
for _ in range(100):
    if os.path.exists(base_started):
        break
    time.sleep(0.05)
proc_base_pk.send_signal(signal.SIGTERM)
out_bs_pk, err_bs_pk = proc_base_pk.communicate(timeout=10)
assert proc_base_pk.returncode == 143, (proc_base_pk.returncode, err_bs_pk)
d_bs_pk = json.loads(out_bs_pk)
assert d_bs_pk.get("evaluation") == "incomplete" and d_bs_pk.get("incomplete") is True, d_bs_pk
assert d_bs_pk.get("unevaluated") == 1, d_bs_pk
assert d_bs_pk["summary"].get("skippedFromPriorReport") == 2, d_bs_pk
assert len(d_bs_pk.get("results", [])) == 2, d_bs_pk

print("PASS: v0.8.0 cross-language dogfood CLI tests")
' "$BIN" "$SCRATCH"

echo "=== CLI Test 10: v0.9.0 dogfood fixes (working-tree drift warning, --clean-created / cleanCreated, SIGTERM & baseline-fail cleanup, tool output exclusion) ==="
python3 -c '
import json, os, shutil, signal, subprocess, sys, time

bin_path = os.path.abspath(sys.argv[1])
scratch = os.path.abspath(sys.argv[2])

fake_ok_fstar = os.path.join(scratch, "fake_ok_fstar_v090.sh")
with open(fake_ok_fstar, "w") as f:
    f.write("#!/bin/sh\nexit 0\n")
os.chmod(fake_ok_fstar, 0o755)

def make_ws(name):
    ws = os.path.join(scratch, name)
    if os.path.exists(ws):
        shutil.rmtree(ws)
    os.makedirs(ws)
    with open(os.path.join(ws, "Demo.fst"), "w") as f:
        f.write("module Demo\nlet check (x: int) : bool = x >= 10\n")
    with open(os.path.join(ws, "keep.txt"), "w") as f:
        f.write("original\n")
    return ws

# 1. Default mode warns and records workingTreeChanged when --test-cmd ($TMT_MUTANT_FILE) leaves testdata/rapid/*.fail
ws1 = make_ws("ws_v090_warn")
res1 = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", fake_ok_fstar, "-j", "1",
    "--test-cmd", "mkdir -p testdata/rapid && echo fail > testdata/rapid/case.fail && grep -q \">=\" \"$TMT_MUTANT_FILE\"",
    "Demo.fst"
], cwd=ws1, capture_output=True, text=True)
assert res1.returncode == 2, res1.stderr
assert "warning: tests (or another process) created 1 working-tree file(s) during campaign: testdata/rapid/case.fail" in res1.stderr, res1.stderr
assert "--clean-created" in res1.stderr, res1.stderr
d1 = json.loads(res1.stdout)
assert d1.get("workingTreeChanged") == 1, d1
assert d1.get("workingTreeFiles") == ["testdata/rapid/case.fail"], d1
assert os.path.exists(os.path.join(ws1, "testdata/rapid/case.fail"))

# 2. --clean-created removes newly created files & newly created empty parent dirs, while preserving tool own outputs
ws2 = make_ws("ws_v090_clean")
out_json_path = os.path.join(ws2, "report.json")
with open(out_json_path, "w") as out_f:
    res2 = subprocess.run([
        bin_path, "analyze", "--format", "json", "--fstar", fake_ok_fstar, "-j", "1",
        "--clean-created", "--checkpoint", ".tmt-cp.jsonl", "--write-baseline", "base.json",
        "--test-cmd", "mkdir -p testdata/rapid && echo fail > testdata/rapid/case.fail && grep -q \">=\" \"$TMT_MUTANT_FILE\"",
        "Demo.fst"
    ], cwd=ws2, stdout=out_f, stderr=subprocess.PIPE, text=True)
assert res2.returncode == 2, res2.stderr
assert "cleaned 1 newly created working-tree file(s) and 2 empty directory(ies) (--clean-created)" in res2.stderr, res2.stderr
assert not os.path.exists(os.path.join(ws2, "testdata")), "testdata dir should have been removed"
assert os.path.exists(os.path.join(ws2, ".tmt-cp.jsonl")), "checkpoint must not be deleted"
assert os.path.exists(os.path.join(ws2, "base.json")), "baseline must not be deleted"
assert os.path.exists(out_json_path), "redirected stdout report must not be deleted"
d2 = json.loads(open(out_json_path).read())
assert d2.get("workingTreeCleaned") == 1, d2
assert "workingTreeChanged" not in d2, d2

# 3. Config cleanCreated: true works, and modified existing files are NEVER deleted
ws3 = make_ws("ws_v090_cfg_mod")
with open(os.path.join(ws3, "targeted-mutation-fstar.json"), "w") as f:
    json.dump({"cleanCreated": True}, f)
res3 = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", fake_ok_fstar, "-j", "1",
    "--test-cmd", "echo extra > extra.fail && echo modified-content > keep.txt && grep -q \">=\" \"$TMT_MUTANT_FILE\"",
    "Demo.fst"
], cwd=ws3, capture_output=True, text=True)
assert res3.returncode == 2, res3.stderr
assert not os.path.exists(os.path.join(ws3, "extra.fail"))
assert os.path.exists(os.path.join(ws3, "keep.txt"))
assert open(os.path.join(ws3, "keep.txt")).read().strip() == "modified-content"
assert "warning: tests (or another process) modified 1 working-tree file(s) during campaign: keep.txt" in res3.stderr, res3.stderr
d3 = json.loads(res3.stdout)
assert d3.get("workingTreeCleaned") == 1, d3
assert d3.get("workingTreeChanged") == 1, d3
assert d3.get("workingTreeFiles") == ["keep.txt"], d3

# 4. SIGTERM during trial with --clean-created cleans created files and emits partial JSON
ws4 = make_ws("ws_v090_sig")
sig_flag = os.path.join(scratch, "sig_flag_v090")
if os.path.exists(sig_flag):
    os.remove(sig_flag)
sig_test = os.path.join(scratch, "sig_test_v090.sh")
with open(sig_test, "w") as f:
    f.write(
        "#!/bin/sh\n"
        "mkdir -p testdata/rapid\n"
        "echo fail > testdata/rapid/interrupted.fail\n"
        "if echo \"$1\" | grep -q baseline_unmutated; then exit 0; fi\n"
        f"touch \"{sig_flag}\"\n"
        "sleep 20\n"
    )
os.chmod(sig_test, 0o755)
proc4 = subprocess.Popen([
    bin_path, "analyze", "--format", "json", "--fstar", fake_ok_fstar, "-j", "1",
    "--clean-created", "--kill-grace", "1",
    "--test-cmd", f"sh \"{sig_test}\" \"$TMT_MUTANT_FILE\"",
    "Demo.fst"
], cwd=ws4, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
for _ in range(100):
    if os.path.exists(sig_flag):
        break
    time.sleep(0.05)
assert os.path.exists(sig_flag), "trial did not start in time"
proc4.send_signal(signal.SIGTERM)
out4, err4 = proc4.communicate(timeout=10)
assert proc4.returncode == 143, (proc4.returncode, err4)
assert not os.path.exists(os.path.join(ws4, "testdata")), f"testdata should be cleaned on SIGTERM: {err4}"
d4 = json.loads(out4)
assert d4.get("evaluation") == "incomplete" and d4.get("workingTreeCleaned") == 1, d4

# 5. Baseline --test-cmd failure also cleans newly created files under --clean-created
ws5 = make_ws("ws_v090_basefail")
res5 = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", fake_ok_fstar, "-j", "1",
    "--clean-created",
    "--test-cmd", "mkdir -p testdata/rapid && echo fail > testdata/rapid/base.fail && exit 1; : \"$TMT_MUTANT_FILE\"",
    "Demo.fst"
], cwd=ws5, capture_output=True, text=True)
assert res5.returncode == 1, res5.stderr
assert not os.path.exists(os.path.join(ws5, "testdata")), "testdata should be cleaned on baseline failure"
d5 = json.loads(res5.stdout)
assert d5.get("evaluation") == "baseline-failed" and d5.get("workingTreeCleaned") == 1, d5

print("PASS: v0.9.0 cross-language dogfood CLI tests")
' "$BIN" "$SCRATCH"

echo "=== CLI Test 11: v0.10.0 dogfood fixes (unused ignore hints, option typo, --format markdown, per-file/--verbose, explain, list --skip-killed-from) ==="
python3 -c '
import json, os, subprocess, sys

bin_path = os.path.abspath(sys.argv[1])
scratch = os.path.abspath(sys.argv[2])

fake_ok_fstar = os.path.join(scratch, "fake_ok_fstar_v100.sh")
with open(fake_ok_fstar, "w") as f:
    f.write("#!/bin/sh\nexit 0\n")
os.chmod(fake_ok_fstar, 0o755)

# 1. Unused tmt:ignore directive suggests available @col:repl selectors
hint_fst = os.path.join(scratch, "HintV100.fst")
with open(hint_fst, "w") as f:
    f.write("module HintV100\nlet f (x: int) : bool =\n  x >= 10 // tmt:ignore[boolean-op-swap] typo\n")
res_hint = subprocess.run([bin_path, "list", "--format", "text", hint_fst], capture_output=True, text=True)
assert res_hint.returncode == 0, res_hint.stderr
assert "available on line 3:" in res_hint.stderr and "infix-cmp-boundary@5:>" in res_hint.stderr, res_hint.stderr

# 2. CLI option typo Did you mean & missing value
res_typo = subprocess.run([bin_path, "analyze", "--fail-on-gap", hint_fst], capture_output=True, text=True)
assert res_typo.returncode == 1
assert "Did you mean \x27--fail-on-gaps\x27?" in res_typo.stderr, res_typo.stderr
res_miss = subprocess.run([bin_path, "list", "--format"], capture_output=True, text=True)
assert res_miss.returncode == 1
assert "requires a value" in res_miss.stderr, res_miss.stderr

# 3. --format markdown for analyze (normal, incomplete, baseline-failed) + count consistency + copy-pastable ignore
mf_a = os.path.join(scratch, "MultiA.fst")
mf_b = os.path.join(scratch, "MultiB.fst")
with open(mf_a, "w") as f:
    f.write("module MultiA\nlet a (x: int) : bool = x >= 10\n")
with open(mf_b, "w") as f:
    f.write("module MultiB\nlet b (x: int) : bool = x <= 20\n")

res_json = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", mf_a, mf_b
], capture_output=True, text=True)
assert res_json.returncode == 2, res_json.stderr
d_json = json.loads(res_json.stdout)
assert d_json["summary"]["total"] == 2 and d_json["summary"]["specGap"] == 2, d_json

res_md = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "markdown", "--fstar", fake_ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", mf_a, mf_b
], capture_output=True, text=True)
assert res_md.returncode == 2, res_md.stderr
assert "| Total evaluated | 2 |" in res_md.stdout, res_md.stdout
assert "| Spec gap | 2 |" in res_md.stdout, res_md.stdout
assert "## Per-File Summary" in res_md.stdout, res_md.stdout
assert "// tmt:ignore[infix-cmp-boundary@" in res_md.stdout, res_md.stdout

# Multi-file text output includes Per-file summary and copy-pastable ignore
res_txt = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "text", "--fstar", fake_ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", mf_a, mf_b
], capture_output=True, text=True)
assert res_txt.returncode == 2, res_txt.stderr
assert "Per-file summary:" in res_txt.stdout, res_txt.stdout
assert "// tmt:ignore[infix-cmp-boundary@" in res_txt.stdout, res_txt.stdout

# --verbose shows baseline-suppressed findings in text/markdown
base_v100 = os.path.join(scratch, "base_v100.json")
res_wb = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", "--write-baseline", base_v100, mf_a
], capture_output=True, text=True)
assert res_wb.returncode == 2, res_wb.stderr
res_v = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "text", "--verbose", "--fstar", fake_ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", "--baseline", base_v100, mf_a
], capture_output=True, text=True)
assert res_v.returncode == 0, res_v.stderr
assert "SUPPRESSED" in res_v.stdout and "1 baselined" in res_v.stdout, res_v.stdout

# Baseline failure emits Markdown when --format markdown
res_bf_md = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "markdown", "--fstar", "/nonexistent/fstar.exe",
    "--only-rule", "infix-cmp-boundary/v1", mf_a
], capture_output=True, text=True)
assert res_bf_md.returncode == 1
assert "# Targeted Mutation Report (Baseline Failed)" in res_bf_md.stdout, res_bf_md.stdout

# 4. explain subcommand (--from FILE and piped stdin, text/json/markdown, prefix, site, error)
rep_v100 = os.path.join(scratch, "report_v100.json")
with open(rep_v100, "w") as f:
    f.write(res_json.stdout)
first_id = d_json["results"][0]["id"]
first_file = d_json["results"][0]["file"]
first_line = d_json["results"][0]["line"]
first_col = d_json["results"][0]["column"]

res_exp_file = subprocess.run([
    bin_path, "explain", first_id, "--from", rep_v100
], capture_output=True, text=True)
assert res_exp_file.returncode == 0, res_exp_file.stderr
assert first_id in res_exp_file.stdout and "// tmt:ignore[infix-cmp-boundary@" in res_exp_file.stdout, res_exp_file.stdout

res_exp_pipe = subprocess.run([
    bin_path, "explain", f"{first_file}:{first_line}:{first_col}", "--format", "json"
], input=res_json.stdout, capture_output=True, text=True)
assert res_exp_pipe.returncode == 0, res_exp_pipe.stderr
d_exp = json.loads(res_exp_pipe.stdout)
assert d_exp["id"] == first_id and "tmt:ignore[infix-cmp-boundary@" in d_exp["ignoreDirective"], d_exp

res_exp_md = subprocess.run([
    bin_path, "explain", first_id[:10], "--format", "markdown"
], input=res_json.stdout, capture_output=True, text=True)
assert res_exp_md.returncode == 0, res_exp_md.stderr
assert f"# Finding `{first_id}`" in res_exp_md.stdout, res_exp_md.stdout

res_exp_404 = subprocess.run([
    bin_path, "explain", "tmt-0000000000000000", "--from", rep_v100
], capture_output=True, text=True)
assert res_exp_404.returncode == 1 and "no finding matching" in res_exp_404.stderr, res_exp_404.stderr

# 5. list --skip-killed-from FILE across json, jsonl, text, markdown (preserving shard order)
prior_l2_json = os.path.join(scratch, "prior_l2_v100.json")
res_pk_gen = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "-j", "1", "--lines", "fixtures/ThresholdDemo.fst:9-10",
    "--test-cmd", "sed -n \"10p\" \"$TMT_MUTANT_FILE\" | grep -q \"18ul\"",
    "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_pk_gen.returncode == 2, res_pk_gen.stderr
with open(prior_l2_json, "w") as f:
    f.write(res_pk_gen.stdout)

res_list_json = subprocess.run([
    bin_path, "list", "--format", "json", "--lines", "fixtures/ThresholdDemo.fst:9-10",
    "--skip-killed-from", prior_l2_json, "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_list_json.returncode == 0, res_list_json.stderr
d_lj = json.loads(res_list_json.stdout)
assert d_lj["count"] == 3 and d_lj["priorKilledCount"] == 2 and d_lj["remainingCount"] == 1, d_lj
assert sum(1 for c in d_lj["candidates"] if c.get("priorKilled")) == 2, d_lj

res_list_md = subprocess.run([
    bin_path, "list", "--format", "markdown", "--lines", "fixtures/ThresholdDemo.fst:9-10",
    "--skip-killed-from", prior_l2_json, "fixtures/ThresholdDemo.fst"
], capture_output=True, text=True)
assert res_list_md.returncode == 0, res_list_md.stderr
assert "# Mutation Candidates" in res_list_md.stdout and "prior-killed" in res_list_md.stdout, res_list_md.stdout
assert "(2 prior-killed, 1 remaining)" in res_list_md.stdout, res_list_md.stdout

# 6. list --format markdown escapes || (boolean-op-swap) so GFM table preserves 6 columns, and keeps >= literal in code span
bool_fst = os.path.join(scratch, "BoolMd.fst")
with open(bool_fst, "w") as f:
    f.write("module BoolMd\nlet both (a b: bool) (x: int) : bool = (a && b || a) && x >= 10\n")
res_bmd = subprocess.run([bin_path, "list", "--format", "markdown", bool_fst], capture_output=True, text=True)
assert res_bmd.returncode == 0, res_bmd.stderr
assert "\\|\\|" in res_bmd.stdout, res_bmd.stdout
assert "`>=` -> `>`" in res_bmd.stdout and "&gt;=" not in res_bmd.stdout, res_bmd.stdout
for row in res_bmd.stdout.splitlines():
    if row.startswith("|"):
        # Count unescaped pipes: 6 columns -> 7 unescaped pipes
        unescaped = row.replace("\\|", "")
        assert unescaped.count("|") == 7, f"broken GFM row: {row}"

print("PASS: v0.10.0 cross-language dogfood CLI tests")
' "$BIN" "$SCRATCH"

echo "=== CLI Test 12: v0.11.0 dogfood fixes (SARIF URI encoding, text Finding ID, prior hash merge, checkpoint/baseline summary, -I ctx, --markdown-summary, --sample-prior-killed) ==="
python3 -c '
import json, os, re, subprocess, sys

bin_path = os.path.abspath(sys.argv[1])
scratch = os.path.abspath(sys.argv[2])

fake_ok_fstar = os.path.join(scratch, "fake_ok_fstar_v110.sh")
with open(fake_ok_fstar, "w") as f:
    f.write("#!/bin/sh\nexit 0\n")
os.chmod(fake_ok_fstar, 0o755)

# 1. SARIF URI percent-encodes space and # in relative filenames
ws_uri = os.path.join(scratch, "ws_v110_uri")
os.makedirs(os.path.join(ws_uri, "src"), exist_ok=True)
special_rel = "src/transfer #1.fst"
with open(os.path.join(ws_uri, special_rel), "w") as f:
    f.write("module Transfer\nlet ok (x: int) : bool = x >= 10\n")

res_sarif = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "sarif", "--fstar", fake_ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", special_rel
], cwd=ws_uri, capture_output=True, text=True)
assert res_sarif.returncode == 2, res_sarif.stderr
d_sarif = json.loads(res_sarif.stdout)
sarif_uri = d_sarif["runs"][0]["results"][0]["locations"][0]["physicalLocation"]["artifactLocation"]["uri"]
assert sarif_uri == "src/transfer%20%231.fst", sarif_uri

# 2. Text report emits full 20-char [tmt-<16hex>] finding ID usable directly in explain
res_json_u = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", special_rel
], cwd=ws_uri, capture_output=True, text=True)
assert res_json_u.returncode == 2, res_json_u.stderr
res_txt_u = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "text", "--fstar", fake_ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", special_rel
], cwd=ws_uri, capture_output=True, text=True)
assert res_txt_u.returncode == 2, res_txt_u.stderr
m_id = re.search(r"\[(tmt-[0-9a-f]{16})\]", res_txt_u.stdout)
assert m_id, f"missing full finding ID in text output: {res_txt_u.stdout}"
res_exp = subprocess.run([
    bin_path, "explain", m_id.group(1), "--format", "json"
], input=res_json_u.stdout, capture_output=True, text=True)
assert res_exp.returncode == 0, res_exp.stderr
assert json.loads(res_exp.stdout)["id"] == m_id.group(1)

# 3. Multiple --skip-killed-from merge: stale/missing-hash report before fresh report does not shadow fresh kill
ws_pk = os.path.join(scratch, "ws_v110_pk")
os.makedirs(ws_pk, exist_ok=True)
with open(os.path.join(ws_pk, "Demo.fst"), "w") as f:
    f.write("module Demo\nlet f (x: int) : bool = x >= 10\nlet g (y: int) : bool = y <= 20\n")
res_base_pk = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", "Demo.fst"
], cwd=ws_pk, capture_output=True, text=True)
assert res_base_pk.returncode == 2, res_base_pk.stderr
d_base_pk = json.loads(res_base_pk.stdout)
assert len(d_base_pk["results"]) == 2
fresh_id = d_base_pk["results"][0]["id"]
fresh_hash = d_base_pk["results"][0]["fileHash"]
stale_rep = os.path.join(ws_pk, "stale.json")
fresh_rep = os.path.join(ws_pk, "fresh.json")
with open(stale_rep, "w") as f:
    json.dump({"results": [{"id": fresh_id, "verdict": "proof_killed"}]}, f)
with open(fresh_rep, "w") as f:
    json.dump({"results": [
        {"id": d_base_pk["results"][0]["id"], "verdict": "proof_killed", "fileHash": fresh_hash},
        {"id": d_base_pk["results"][1]["id"], "verdict": "proof_killed", "fileHash": fresh_hash},
    ]}, f)
res_merged = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", "/nonexistent/fstar.exe",
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--skip-killed-from", stale_rep, "--skip-killed-from", fresh_rep, "Demo.fst"
], cwd=ws_pk, capture_output=True, text=True)
assert res_merged.returncode == 0, res_merged.stderr
d_merged = json.loads(res_merged.stdout)
assert d_merged["summary"]["skippedFromPriorReport"] == 2, d_merged
assert d_merged.get("baselineSkipped") is True and d_merged.get("baselineSkipReason") == "prior-report", d_merged

# 4. Checkpoint reuse reports reusedFromCheckpoint, baselineSkipped, progress breakdown, and invalidates on -I change
cp_v110 = os.path.join(ws_pk, "cp_v110.jsonl")
res_cp1 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", "--checkpoint", cp_v110, "Demo.fst"
], cwd=ws_pk, capture_output=True, text=True)
assert res_cp1.returncode == 2, res_cp1.stderr
res_cp2 = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", fake_ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", "--checkpoint", cp_v110, "Demo.fst"
], cwd=ws_pk, capture_output=True, text=True)
assert res_cp2.returncode == 2, res_cp2.stderr
d_cp2 = json.loads(res_cp2.stdout)
assert d_cp2["summary"]["reusedFromCheckpoint"] == 2, d_cp2
assert d_cp2.get("baselineSkipped") is True and d_cp2.get("baselineSkipReason") == "checkpoint", d_cp2
assert "2 checkpoint" in res_cp2.stderr and "baseline skipped: checkpoint" in res_cp2.stderr, res_cp2.stderr

res_cp2_txt = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "text", "--fstar", fake_ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", "--checkpoint", cp_v110, "Demo.fst"
], cwd=ws_pk, capture_output=True, text=True)
assert res_cp2_txt.returncode == 2, res_cp2_txt.stderr
assert "reused 2 from checkpoint" in res_cp2_txt.stdout and "baseline skipped (checkpoint)" in res_cp2_txt.stdout, res_cp2_txt.stdout

# Adding -I changes checkpoint fingerprint so stale entries are NOT reused, and -I a -I b != -I aI:b
inc_a = os.path.join(ws_pk, "a")
inc_b = os.path.join(ws_pk, "b")
inc_ab = os.path.join(ws_pk, "aI:b")
os.makedirs(inc_a, exist_ok=True)
os.makedirs(inc_b, exist_ok=True)
os.makedirs(inc_ab, exist_ok=True)
cp_inc_ab = os.path.join(ws_pk, "cp_inc_ab.jsonl")
res_cp_inc = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", fake_ok_fstar,
    "-I", inc_a, "-I", inc_b, "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--checkpoint", cp_inc_ab, "Demo.fst"
], cwd=ws_pk, capture_output=True, text=True)
assert res_cp_inc.returncode == 2, res_cp_inc.stderr
res_cp_inc_collide = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", fake_ok_fstar,
    "-I", inc_ab, "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--checkpoint", cp_inc_ab, "Demo.fst"
], cwd=ws_pk, capture_output=True, text=True)
assert res_cp_inc_collide.returncode == 2, res_cp_inc_collide.stderr
d_cp_inc = json.loads(res_cp_inc_collide.stdout)
assert d_cp_inc["summary"]["reusedFromCheckpoint"] == 0, d_cp_inc
assert "baselineSkipped" not in d_cp_inc, d_cp_inc

# 5. --markdown-summary defaults to Markdown with collapsible <details> sections
res_mds = subprocess.run([
    bin_path, "analyze", "--quiet", "--markdown-summary", "--fstar", fake_ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", "Demo.fst"
], cwd=ws_pk, capture_output=True, text=True)
assert res_mds.returncode == 2, res_mds.stderr
assert "<details>" in res_mds.stdout and "<summary>Findings (2)</summary>" in res_mds.stdout, res_mds.stdout
assert "</details>" in res_mds.stdout, res_mds.stdout

# 6. --sample-prior-killed N deterministically samples from prior-killed and bypasses both prior & checkpoint
res_ls1 = subprocess.run([
    bin_path, "list", "--format", "json", "--only-rule", "infix-cmp-boundary/v1",
    "--skip-killed-from", fresh_rep, "--sample-prior-killed", "1", "Demo.fst"
], cwd=ws_pk, capture_output=True, text=True)
res_ls2 = subprocess.run([
    bin_path, "list", "--format", "json", "--only-rule", "infix-cmp-boundary/v1",
    "--skip-killed-from", fresh_rep, "--sample-prior-killed", "1", "Demo.fst"
], cwd=ws_pk, capture_output=True, text=True)
assert res_ls1.returncode == 0 and res_ls2.returncode == 0
d_ls1, d_ls2 = json.loads(res_ls1.stdout), json.loads(res_ls2.stdout)
assert d_ls1 == d_ls2, "sampling must be deterministic"
assert d_ls1["priorKilledCount"] == 1 and d_ls1["sampledPriorKilledCount"] == 1 and d_ls1["remainingCount"] == 1, d_ls1

# Use a logging fake fstar to prove the sampled mutant is actually re-executed despite matching cp_v110 & fresh_rep
fstar_log = os.path.join(ws_pk, "fstar_sample_calls.log")
log_fstar = os.path.join(scratch, "log_fstar_v110.sh")
with open(log_fstar, "w") as f:
    f.write(f"#!/bin/sh\necho \"$*\" >> \"{fstar_log}\"\nexit 0\n")
os.chmod(log_fstar, 0o755)
if os.path.exists(fstar_log):
    os.remove(fstar_log)

# A new verifier invalidates the old checkpoint. Its next run must make no calls.
res_new = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", log_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", "--checkpoint", cp_v110, "Demo.fst"
], cwd=ws_pk, capture_output=True, text=True)
assert res_new.returncode == 2, res_new.stderr
assert json.loads(res_new.stdout)["summary"]["reusedFromCheckpoint"] == 0
os.remove(fstar_log)

res_cp_check = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", log_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", "--checkpoint", cp_v110, "Demo.fst"
], cwd=ws_pk, capture_output=True, text=True)
assert res_cp_check.returncode == 2, res_cp_check.stderr
assert json.loads(res_cp_check.stdout)["summary"]["reusedFromCheckpoint"] == 2
assert not os.path.exists(fstar_log), "checkpoint-only run must not invoke fstar"

# Now run with --skip-killed-from + --checkpoint + --sample-prior-killed 1 and verify fstar IS invoked
res_samp = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", log_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--skip-killed-from", fresh_rep, "--checkpoint", cp_v110, "--sample-prior-killed", "1", "Demo.fst"
], cwd=ws_pk, capture_output=True, text=True)
assert res_samp.returncode == 2, res_samp.stderr
d_samp = json.loads(res_samp.stdout)
assert d_samp["summary"]["skippedFromPriorReport"] == 1, d_samp
assert d_samp["summary"]["sampledPriorKilled"] == 1, d_samp
assert d_samp["summary"]["reusedFromCheckpoint"] == 0, d_samp
sampled_items = [r for r in d_samp["results"] if r.get("sampledPriorKilled")]
assert len(sampled_items) == 1 and "evidence" not in sampled_items[0], sampled_items
assert "1 sampled-prior" in res_samp.stderr, res_samp.stderr
assert os.path.exists(fstar_log) and len(open(fstar_log).read().splitlines()) >= 2, "sampled mutant must actually invoke fstar"

print("PASS: v0.11.0 cross-language dogfood CLI tests")
' "$BIN" "$SCRATCH"

echo "=== CLI Test 13: v0.12.0 dogfood fixes (zero-.fst/.fsti diagnostics, testTimedOut, --test-timeout-as-killed, SURVIVED ignore hint) ==="
python3 -c '
import json, os, subprocess, sys

bin_path, scratch = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])

# 1. Zero-.fst diagnostics: .fsti file, .fsti-only dir, non-.fst file, empty dir, spec-only .fst
d_fsti = os.path.join(scratch, "fsti_only_dir")
os.makedirs(d_fsti, exist_ok=True)
fsti_file = os.path.join(d_fsti, "Interface.fsti")
with open(fsti_file, "w") as f:
    f.write("module Interface\nval f : int -> int\n")

res_fsti_file = subprocess.run([bin_path, "list", fsti_file], capture_output=True, text=True)
assert res_fsti_file.returncode == 1
assert ".fsti interface files are not mutated" in res_fsti_file.stderr, res_fsti_file.stderr

res_fsti_dir = subprocess.run([bin_path, "list", d_fsti], capture_output=True, text=True)
assert res_fsti_dir.returncode == 1
assert "found 1 .fsti interface file" in res_fsti_dir.stderr, res_fsti_dir.stderr

c_only = os.path.join(scratch, "only.c")
with open(c_only, "w") as f:
    f.write("int x = 1;\n")
res_c = subprocess.run([bin_path, "list", c_only], capture_output=True, text=True)
assert res_c.returncode == 1
assert "only .fst implementation files are mutated" in res_c.stderr, res_c.stderr

c_only2 = os.path.join(scratch, "other.h")
with open(c_only2, "w") as f:
    f.write("extern int x;\n")
res_multi_nonfst = subprocess.run([bin_path, "list", c_only, c_only2], capture_output=True, text=True)
assert res_multi_nonfst.returncode == 1
assert "only.c" in res_multi_nonfst.stderr and "other.h" in res_multi_nonfst.stderr, res_multi_nonfst.stderr

d_empty = os.path.join(scratch, "empty_dir_v120")
os.makedirs(d_empty, exist_ok=True)
res_empty = subprocess.run([bin_path, "list", d_empty], capture_output=True, text=True)
assert res_empty.returncode == 1
assert d_empty in res_empty.stderr, res_empty.stderr

spec_fst = os.path.join(scratch, "SpecOnly.fst")
with open(spec_fst, "w") as f:
    f.write("module SpecOnly\nval f (x: int) : Tot bool\n")
res_spec = subprocess.run([bin_path, "list", "--format", "text", spec_fst], capture_output=True, text=True)
assert res_spec.returncode == 0
assert "--include-specs" in res_spec.stderr, res_spec.stderr

# 2. Layer 2 timeout: default vs --test-timeout-as-killed (and Layer 1 timeout must remain timeout!)
ws_to = os.path.join(scratch, "ws_v120_to")
os.makedirs(ws_to, exist_ok=True)
demo_fst = os.path.join(ws_to, "Loop.fst")
with open(demo_fst, "w") as f:
    f.write("module Loop\nlet check (x: int) : bool = x < 10\n")

ok_fstar = os.path.join(scratch, "ok_fstar_v120.sh")
with open(ok_fstar, "w") as f:
    f.write("#!/bin/sh\nexit 0\n")
os.chmod(ok_fstar, 0o755)

slow_fstar = os.path.join(scratch, "slow_fstar_v120.sh")
with open(slow_fstar, "w") as f:
    f.write("#!/bin/sh\nfor a in \"$@\"; do case \"$a\" in *cache*) ;; esac; done\nsleep 5\n")
os.chmod(slow_fstar, 0o755)

# Baseline succeeds fast, mutated file (containing "<=") sleeps 5s
l2_test = os.path.join(scratch, "l2_timeout_v120.sh")
with open(l2_test, "w") as f:
    f.write("#!/bin/sh\nif grep -q \"<=\" \"$TMT_MUTANT_FILE\"; then sleep 5; fi\nexit 0\n")
os.chmod(l2_test, 0o755)

cp_to = os.path.join(ws_to, "cp_v120.jsonl")

# 2a. Default mode: Layer 2 timeout -> verdict=timeout, testTimedOut=true, summary.testTimeout=1, --fail-on-timeout exit 3
res_def = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", ok_fstar,
    "-j", "1", "--timeout", "1", "--kill-grace", "0",
    "--only-rule", "infix-cmp-boundary/v1",
    "--test-cmd", f"sh {l2_test} \"$TMT_MUTANT_FILE\"",
    "--checkpoint", cp_to, "--fail-on-timeout", "Loop.fst"
], cwd=ws_to, capture_output=True, text=True)
assert res_def.returncode == 3, (res_def.returncode, res_def.stderr)
d_def = json.loads(res_def.stdout)
assert d_def["summary"]["timeout"] == 1 and d_def["summary"]["testTimeout"] == 1, d_def
assert d_def["results"][0]["verdict"] == "timeout" and d_def["results"][0].get("testTimedOut") is True, d_def["results"][0]

# 2b. --test-timeout-as-killed: checkpoint ctx differs, Layer 2 timeout -> spec_gap, testFailed=true, testTimedOut=true,
#     --fail-on-timeout + --min-completion-rate 100 PASS (exit 0), --fail-on-spec-gaps FAILS (exit 2)
res_k = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", ok_fstar,
    "-j", "1", "--timeout", "1", "--kill-grace", "0",
    "--only-rule", "infix-cmp-boundary/v1",
    "--test-cmd", f"sh {l2_test} \"$TMT_MUTANT_FILE\"",
    "--test-timeout-as-killed", "--checkpoint", cp_to,
    "--fail-on-timeout", "--min-completion-rate", "100", "Loop.fst"
], cwd=ws_to, capture_output=True, text=True)
assert res_k.returncode == 2, (res_k.returncode, res_k.stderr)
d_k = json.loads(res_k.stdout)
assert d_k["summary"]["timeout"] == 0 and d_k["summary"]["specGap"] == 1 and d_k["summary"]["testTimeout"] == 1, d_k
assert d_k["results"][0]["verdict"] == "spec_gap" and d_k["results"][0]["testFailed"] is True and d_k["results"][0].get("testTimedOut") is True, d_k["results"][0]

# 2c. --fail-on-spec-gaps catches it with exit 2 (reusing checkpoint!)
res_sg = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "text", "--fstar", ok_fstar,
    "-j", "1", "--timeout", "1", "--kill-grace", "0",
    "--only-rule", "infix-cmp-boundary/v1",
    "--test-cmd", f"sh {l2_test} \"$TMT_MUTANT_FILE\"",
    "--test-timeout-as-killed", "--checkpoint", cp_to,
    "--fail-on-spec-gaps", "Loop.fst"
], cwd=ws_to, capture_output=True, text=True)
assert res_sg.returncode == 2, (res_sg.returncode, res_sg.stderr)
assert "caught by Layer 2 test timeout" in res_sg.stdout and "1 test_timeout" in res_sg.stdout, res_sg.stdout

# 2d. explain on default timeout report suggests --test-timeout-as-killed
fid = d_def["results"][0]["id"]
res_exp = subprocess.run([bin_path, "explain", fid], input=res_def.stdout, capture_output=True, text=True)
assert res_exp.returncode == 0, res_exp.stderr
assert "testTimedOut=true" in res_exp.stdout and "--test-timeout-as-killed" in res_exp.stdout, res_exp.stdout

# 2e. Layer 1 F* timeout MUST remain verdict=timeout even when --test-timeout-as-killed is enabled
slow_l1_fstar = os.path.join(scratch, "slow_l1_fstar_v120.sh")
with open(slow_l1_fstar, "w") as f:
    f.write("#!/bin/sh\nfor a in \"$@\"; do case \"$a\" in --admit_except) sleep 5 ;; esac; done\nexit 0\n")
os.chmod(slow_l1_fstar, 0o755)
res_l1 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", slow_l1_fstar,
    "-j", "1", "--timeout", "1", "--kill-grace", "0",
    "--only-rule", "infix-cmp-boundary/v1",
    "--test-cmd", "true", "--test-timeout-as-killed", "--fail-on-timeout", "Loop.fst"
], cwd=ws_to, capture_output=True, text=True)
assert res_l1.returncode == 3, (res_l1.returncode, res_l1.stderr)
d_l1 = json.loads(res_l1.stdout)
assert d_l1["summary"]["timeout"] == 1 and "testTimeout" not in d_l1["summary"], d_l1
assert d_l1["results"][0]["verdict"] == "timeout" and not d_l1["results"][0].get("testTimedOut"), d_l1["results"][0]

# 2f. --audit-ignores alone vs --audit-ignores --test-timeout-as-killed on a Layer 2 timeout
ign_fst = os.path.join(ws_to, "IgnLoop.fst")
with open(ign_fst, "w") as f:
    f.write("module IgnLoop\nlet check (x: int) : bool = x < 10 // tmt:ignore[infix-cmp-boundary] test\n")

res_aud_def = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", ok_fstar,
    "-j", "1", "--timeout", "1", "--kill-grace", "0",
    "--only-rule", "infix-cmp-boundary/v1", "--audit-ignores",
    "--test-cmd", f"sh {l2_test} \"$TMT_MUTANT_FILE\"", "IgnLoop.fst"
], cwd=ws_to, capture_output=True, text=True)
assert res_aud_def.returncode == 0, res_aud_def.stderr
d_aud_def = json.loads(res_aud_def.stdout)
assert d_aud_def["summary"]["timeout"] == 1 and d_aud_def["summary"]["testTimeout"] == 1, d_aud_def
assert d_aud_def["results"][0]["verdict"] == "timeout" and not d_aud_def["results"][0].get("ignoredKillable"), d_aud_def["results"][0]

res_aud_k = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", ok_fstar,
    "-j", "1", "--timeout", "1", "--kill-grace", "0",
    "--only-rule", "infix-cmp-boundary/v1", "--audit-ignores", "--test-timeout-as-killed",
    "--test-cmd", f"sh {l2_test} \"$TMT_MUTANT_FILE\"", "IgnLoop.fst"
], cwd=ws_to, capture_output=True, text=True)
assert res_aud_k.returncode == 0, res_aud_k.stderr
d_aud_k = json.loads(res_aud_k.stdout)
assert d_aud_k["summary"]["ignored"] == 1 and d_aud_k["summary"]["ignoredKillable"] == 1 and d_aud_k["summary"]["testTimeout"] == 1, d_aud_k
assert d_aud_k["results"][0]["verdict"] == "ignored" and d_aud_k["results"][0].get("ignoredKillable") is True and d_aud_k["results"][0].get("testTimedOut") is True, d_aud_k["results"][0]
assert "killed by Layer 2 test timeout" in res_aud_k.stderr, res_aud_k.stderr

# 3. SURVIVED finding shows copy-pastable tmt:ignore hint in text and markdown
res_surv = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "text", "--fstar", ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--test-cmd", "true", "Loop.fst"
], cwd=ws_to, capture_output=True, text=True)
assert res_surv.returncode == 2, res_surv.stderr
assert "SURVIVED" in res_surv.stdout and "// tmt:ignore[infix-cmp-boundary@" in res_surv.stdout, res_surv.stdout

print("PASS: v0.12.0 cross-language dogfood CLI tests")
' "$BIN" "$SCRATCH"

echo "=== CLI Test 14: v0.13.0 dogfood fixes (baseline guard, sampled priorKilled/disagreed, SARIF properties/startColumn, infraError incomplete, capabilities) ==="
python3 -c '
import json, os, subprocess, sys

bin_path, scratch = os.path.abspath(sys.argv[1]), sys.argv[2]
ws = os.path.join(scratch, "v130_ws")
os.makedirs(ws, exist_ok=True)
fst_path = os.path.join(ws, "GuardDemo.fst")
with open(fst_path, "w") as f:
    f.write("module GuardDemo\nlet check (x: int) : bool = x >= 18\n")

ok_fstar = os.path.join(scratch, "ok_fstar_v130.sh")
with open(ok_fstar, "w") as f:
    f.write("#!/bin/sh\nexit 0\n")
os.chmod(ok_fstar, 0o755)

# 1. JSON capabilities + SARIF enriched message/properties/partialFingerprints
res_j = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", "GuardDemo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_j.returncode == 2, res_j.stderr
dj = json.loads(res_j.stdout)
assert dj["capabilities"]["runner"] == "fstar-proof-only", dj["capabilities"]
assert dj["capabilities"]["operandRecording"] is False
assert dj["capabilities"]["dependentsCheck"] is False
assert len(dj["results"]) == 1
fid = dj["results"][0]["id"]
fhash = dj["results"][0]["fileHash"]

res_s = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "sarif", "--fstar", ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", "GuardDemo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_s.returncode == 2, res_s.stderr
ds = json.loads(res_s.stdout)
sr = ds["runs"][0]["results"][0]
assert sr["partialFingerprints"]["tmt/findingId/v1"] == fid, sr
assert sr["properties"]["findingId"] == fid, sr["properties"]
assert sr["properties"]["enclosingFn"] == "check", sr["properties"]
assert "x >= 18" in sr["message"]["text"], sr["message"]
assert "ignoreSelector" in sr["properties"], sr["properties"]

# 2. Baseline metadata guard: mismatched sourceLine/enclosingFn must NOT suppress (exit 2 with --fail-on-gaps)
bl_file = os.path.join(ws, "mismatched-baseline.json")
with open(bl_file, "w") as f:
    json.dump({
        "schemaVersion": 1,
        "findings": [{
            "id": fid,
            "file": "GuardDemo.fst",
            "line": 2,
            "rule": "infix-cmp-boundary/v1",
            "original": ">=",
            "replacement": ">",
            "enclosingFn": "other_fn",
            "sourceLine": "let other (y: int) : bool = y >= 999",
            "reason": "stale entry"
        }]
    }, f)

res_bl = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--baseline", bl_file, "--fail-on-gaps", "GuardDemo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_bl.returncode == 2, (res_bl.returncode, res_bl.stderr)
assert "not suppressing" in res_bl.stderr, res_bl.stderr
dbl = json.loads(res_bl.stdout)
assert dbl["summary"]["baselineMismatched"] == 1, dbl["summary"]
assert dbl["results"][0]["suppressed"] is False, dbl["results"][0]

# Matching baseline with whitespace-only formatting diff outside string literal MUST suppress (exit 0)
bl_ok = os.path.join(ws, "matched-baseline.json")
with open(bl_ok, "w") as f:
    json.dump({
        "schemaVersion": 1,
        "findings": [{
            "id": fid,
            "file": "GuardDemo.fst",
            "line": 2,
            "rule": "infix-cmp-boundary/v1",
            "original": ">=",
            "replacement": ">",
            "enclosingFn": "check",
            "sourceLine": "  let   check  (x: int) : bool =  x  >=  18 ",
            "reason": "accepted"
        }]
    }, f)
res_bl_ok = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--baseline", bl_ok, "--fail-on-gaps", "GuardDemo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_bl_ok.returncode == 0, (res_bl_ok.returncode, res_bl_ok.stderr)
assert json.loads(res_bl_ok.stdout)["results"][0]["suppressed"] is True

# 3. --sample-prior-killed disagreement preserves priorKilled and reports disagreement in JSON, text, markdown, explain
prior_file = os.path.join(ws, "prior-killed.json")
with open(prior_file, "w") as f:
    json.dump({
        "schemaVersion": 1,
        "results": [{
            "id": fid,
            "file": "GuardDemo.fst",
            "line": 2,
            "column": 31,
            "rule": "infix-cmp-boundary/v1",
            "original": ">=",
            "replacement": ">",
            "fileHash": fhash,
            "verdict": "proof_killed",
            "proofPassed": False,
            "testRan": False,
            "testFailed": False
        }]
    }, f)

res_sp_json = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--skip-killed-from", prior_file, "--sample-prior-killed", "1", "GuardDemo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_sp_json.returncode == 2, res_sp_json.stderr
dsp = json.loads(res_sp_json.stdout)
assert dsp["summary"]["sampledPriorKilled"] == 1, dsp["summary"]
assert dsp["summary"]["sampledPriorDisagreed"] == 1, dsp["summary"]
item0 = dsp["results"][0]
assert item0["verdict"] == "spec_gap", item0
assert item0.get("evidence") != "prior-report", item0
assert item0["sampledPriorKilled"] is True, item0
assert item0["priorKilled"]["verdict"] == "proof_killed", item0
assert item0["priorDisagreed"] is True, item0

res_sp_txt = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "text", "--fstar", ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--skip-killed-from", prior_file, "--sample-prior-killed", "1", "GuardDemo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_sp_txt.returncode == 2, res_sp_txt.stderr
assert "prior report: killed (proof_killed) (disagreed with current runner)" in res_sp_txt.stdout, res_sp_txt.stdout
assert "1 sampled_prior_disagreed" in res_sp_txt.stdout, res_sp_txt.stdout

res_exp = subprocess.run([bin_path, "explain", fid], input=res_sp_json.stdout, capture_output=True, text=True)
assert res_exp.returncode == 0, res_exp.stderr
assert "Prior:     killed (proof_killed) (disagreed with current runner)" in res_exp.stdout, res_exp.stdout

# 4. Infrastructure error sets evaluation=incomplete in JSON (including with --audit-ignores)
crash_fstar = os.path.join(scratch, "crash_fstar_v130.sh")
with open(crash_fstar, "w") as f:
    f.write("#!/bin/sh\nfor a in \"$@\"; do case \"$a\" in --admit_except) kill -9 $$ ;; esac; done\nexit 0\n")
os.chmod(crash_fstar, 0o755)
ign_fst = os.path.join(ws, "GuardIgn.fst")
with open(ign_fst, "w") as f:
    f.write("module GuardIgn\nlet check (x: int) : bool = x >= 18 // tmt:ignore[infix-cmp-boundary] ok\n")
res_inf = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", crash_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", "--audit-ignores", "GuardIgn.fst"
], cwd=ws, capture_output=True, text=True)
assert res_inf.returncode == 3, (res_inf.returncode, res_inf.stderr)
dinf = json.loads(res_inf.stdout)
assert dinf["evaluation"] == "incomplete" and dinf.get("incomplete") is True, dinf
assert dinf["results"][0].get("infraError") is True, dinf["results"][0]

# 5. Sampled prior-killed timeout/infra_error MUST NOT count as priorDisagreed
res_sp_inf = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", crash_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--skip-killed-from", prior_file, "--sample-prior-killed", "1", "GuardDemo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_sp_inf.returncode == 3, (res_sp_inf.returncode, res_sp_inf.stderr)
dsp_inf = json.loads(res_sp_inf.stdout)
assert dsp_inf["evaluation"] == "incomplete"
assert dsp_inf["results"][0].get("priorKilled", {}).get("verdict") == "proof_killed", dsp_inf["results"][0]
assert not dsp_inf["results"][0].get("priorDisagreed"), dsp_inf["results"][0]
assert "sampledPriorDisagreed" not in dsp_inf["summary"], dsp_inf["summary"]

# 6. SARIF invocations.executionSuccessful is false on infraError
res_s_inf = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "sarif", "--fstar", crash_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1", "GuardDemo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_s_inf.returncode == 3, res_s_inf.stderr
ds_inf = json.loads(res_s_inf.stdout)
assert ds_inf["runs"][0]["invocations"][0]["executionSuccessful"] is False, ds_inf["runs"][0]["invocations"]

print("PASS: v0.13.0 cross-language dogfood CLI tests")
' "$BIN" "$SCRATCH"

echo "=== CLI Test 15: v0.14.0 dogfood fixes (fixture/env checkpoint, git binary attr --since, baseline narrowing, explain JSONL/slash, SARIF notif, MD empty, JSON gate, mixed target warn, stdout I/O) ==="
python3 -c '
import json, os, subprocess, sys

bin_path, scratch = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
ws = os.path.join(scratch, "ws_v140")
os.makedirs(ws, exist_ok=True)

ok_fstar = os.path.join(scratch, "ok_fstar_v140.sh")
with open(ok_fstar, "w") as f:
    f.write("#!/bin/sh\nexit 0\n")
os.chmod(ok_fstar, 0o755)

demo_fst = os.path.join(ws, "Demo.fst")
with open(demo_fst, "w") as f:
    f.write("module Demo\nlet check (x: int) : bool = x >= 18\n")

# 1. Checkpoint invalidation on .txt fixture edit (prevents false-green CI gate)
os.makedirs(os.path.join(ws, "testdata"), exist_ok=True)
ages_txt = os.path.join(ws, "testdata", "ages.txt")
with open(ages_txt, "w") as f:
    f.write("17\n18\n21\n")

# Test command kills mutant (`>`) only when "18" is in testdata/ages.txt
l2_fix_cmd = "python3 -c \"import sys; s=open(\x27Demo.fst\x27).read(); ages=open(\x27testdata/ages.txt\x27).read().split(); sys.exit(1 if (\x27>=\x27 not in s and \x2718\x27 in ages) else 0)\""
cp_fix = os.path.join(scratch, "cp_v140_fix.jsonl")
if os.path.exists(cp_fix):
    os.remove(cp_fix)

res_f1 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--test-cmd", l2_fix_cmd, "--checkpoint", cp_fix, "--fail-on-spec-gaps", "Demo.fst"
], cwd=ws, capture_output=True, text=True)
# Mutant is caught by Layer 2 test (spec_gap with testFailed=True)
assert res_f1.returncode == 2, (res_f1.returncode, res_f1.stderr)
d_f1 = json.loads(res_f1.stdout)
assert d_f1["results"][0]["verdict"] == "spec_gap" and d_f1["results"][0]["testFailed"] is True, d_f1
assert d_f1["gate"]["passed"] is False and d_f1["gate"]["exitCode"] == 2, d_f1["gate"]
assert "unsuppressed_spec_gaps" in d_f1["gate"]["reasons"], d_f1["gate"]

# Now remove "18" from ages.txt -> fresh run sees survived (testFailed=False); resumed checkpoint MUST invalidate!
with open(ages_txt, "w") as f:
    f.write("21\n")
res_f2 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--test-cmd", l2_fix_cmd, "--checkpoint", cp_fix, "--fail-on-gaps", "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_f2.returncode == 2, (res_f2.returncode, res_f2.stderr)
d_f2 = json.loads(res_f2.stdout)
assert d_f2["summary"]["reusedFromCheckpoint"] == 0, d_f2["summary"]
assert d_f2["results"][0]["verdict"] == "survived" and d_f2["results"][0]["testFailed"] is False, d_f2

# 2. --checkpoint-env invalidates checkpoint on env change and never stores env value in plaintext
cp_env = os.path.join(scratch, "cp_v140_env.jsonl")
if os.path.exists(cp_env):
    os.remove(cp_env)
env_secret = "SUPER_SECRET_ENV_VALUE_999"
env1 = dict(os.environ, TMT_TEST_STRICT=env_secret)
res_e1 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--test-cmd", "true", "--checkpoint", cp_env, "--checkpoint-env", "TMT_TEST_STRICT", "Demo.fst"
], cwd=ws, env=env1, capture_output=True, text=True)
assert res_e1.returncode == 2, res_e1.stderr
assert env_secret not in open(cp_env).read(), "env value must not be stored in plaintext in checkpoint"

# Same env -> reused
res_e2 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--test-cmd", "true", "--checkpoint", cp_env, "--checkpoint-env", "TMT_TEST_STRICT", "Demo.fst"
], cwd=ws, env=env1, capture_output=True, text=True)
assert res_e2.returncode == 2
assert json.loads(res_e2.stdout)["summary"]["reusedFromCheckpoint"] == 1

# Changed env -> invalidated
env2 = dict(os.environ, TMT_TEST_STRICT="DIFFERENT_VALUE")
res_e3 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", ok_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--test-cmd", "true", "--checkpoint", cp_env, "--checkpoint-env", "TMT_TEST_STRICT", "Demo.fst"
], cwd=ws, env=env2, capture_output=True, text=True)
assert res_e3.returncode == 2
assert json.loads(res_e3.stdout)["summary"]["reusedFromCheckpoint"] == 0

# 3. Git --since with .gitattributes marking *.fst binary still extracts changed lines
git_ws = os.path.join(scratch, "git_binary_v140")
os.makedirs(git_ws, exist_ok=True)
subprocess.run(["git", "init", "-q"], cwd=git_ws, check=True)
subprocess.run(["git", "config", "user.email", "test@example.com"], cwd=git_ws, check=True)
subprocess.run(["git", "config", "user.name", "Test"], cwd=git_ws, check=True)
subprocess.run(["git", "config", "commit.gpgsign", "false"], cwd=git_ws, check=True)
with open(os.path.join(git_ws, ".gitattributes"), "w") as f:
    f.write("*.fst binary\n")
with open(os.path.join(git_ws, "Gate.fst"), "w") as f:
    f.write("module Gate\nlet ok (x: int) : bool = x >= 10\n")
subprocess.run(["git", "add", ".gitattributes", "Gate.fst"], cwd=git_ws, check=True)
subprocess.run(["git", "commit", "-q", "-m", "init"], cwd=git_ws, check=True)
with open(os.path.join(git_ws, "Gate.fst"), "w") as f:
    f.write("module Gate\nlet ok (x: int) : bool = x >= 20\n")
res_git = subprocess.run([
    bin_path, "list", "--format", "json", "--since", "HEAD", "Gate.fst"
], cwd=git_ws, capture_output=True, text=True)
assert res_git.returncode == 0, res_git.stderr
d_git = json.loads(res_git.stdout)
assert d_git["count"] >= 1, f"expected candidates despite *.fst binary .gitattributes, got {d_git}"

# 4. Baseline narrowing: --mutators full -> --mutators targeted preserves full-only rules unless --replace-baseline
bl_narrow = os.path.join(scratch, "bl_v140_narrow.json")
if os.path.exists(bl_narrow):
    os.remove(bl_narrow)
res_bl_full = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", ok_fstar,
    "-j", "1", "--mutators", "full", "--write-baseline", bl_narrow
], cwd=ws, capture_output=True, text=True)
assert res_bl_full.returncode == 2, res_bl_full.stderr
bl1 = json.load(open(bl_narrow))
full_only_before = [f for f in bl1["findings"] if f["rule"] in ("cmp-negation/v1", "int-literal-zero/v1")]
assert len(full_only_before) >= 1, bl1

res_bl_tgt = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", ok_fstar,
    "-j", "1", "--mutators", "targeted", "--baseline", bl_narrow, "--write-baseline", bl_narrow
], cwd=ws, capture_output=True, text=True)
assert res_bl_tgt.returncode == 0, res_bl_tgt.stderr
bl2 = json.load(open(bl_narrow))
full_only_after = [f for f in bl2["findings"] if f["rule"] in ("cmp-negation/v1", "int-literal-zero/v1")]
assert len(full_only_after) == len(full_only_before), (full_only_before, full_only_after)

res_bl_rep = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", ok_fstar,
    "-j", "1", "--mutators", "targeted", "--replace-baseline", "--baseline", bl_narrow, "--write-baseline", bl_narrow
], cwd=ws, capture_output=True, text=True)
assert res_bl_rep.returncode == 0, res_bl_rep.stderr
bl3 = json.load(open(bl_narrow))
full_only_rep = [f for f in bl3["findings"] if f["rule"] in ("cmp-negation/v1", "int-literal-zero/v1")]
assert len(full_only_rep) == 0, bl3

# 5. explain on JSONL (multi-line & single-line) and Windows backslash path query
res_jsonl = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "jsonl", "--fstar", ok_fstar,
    "-j", "1", "--mutators", "full", "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_jsonl.returncode == 2, res_jsonl.stderr
jlines = [l for l in res_jsonl.stdout.splitlines() if l.strip()]
assert len(jlines) >= 2, jlines
first_rec = json.loads(jlines[0])
res_exp_multi = subprocess.run([bin_path, "explain", first_rec["id"]], input=res_jsonl.stdout, capture_output=True, text=True)
assert res_exp_multi.returncode == 0 and first_rec["id"] in res_exp_multi.stdout, res_exp_multi.stderr
res_exp_single = subprocess.run([bin_path, "explain", first_rec["id"]], input=jlines[0] + "\n", capture_output=True, text=True)
assert res_exp_single.returncode == 0 and first_rec["id"] in res_exp_single.stdout, res_exp_single.stderr

# 6. SARIF baseline-failed toolExecutionNotifications + Markdown empty evaluation message
bad_fstar = os.path.join(scratch, "bad_fstar_v140.sh")
with open(bad_fstar, "w") as f:
    f.write("#!/bin/sh\necho \"\" >&2\necho \"FStar baseline error line\" >&2\nexit 1\n")
os.chmod(bad_fstar, 0o755)
res_sarif_bf = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "sarif", "--fstar", bad_fstar, "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_sarif_bf.returncode == 1
ds_bf = json.loads(res_sarif_bf.stdout)
inv0 = ds_bf["runs"][0]["invocations"][0]
assert inv0["executionSuccessful"] is False
assert inv0["toolExecutionNotifications"][0]["descriptor"]["id"] == "tmt/baseline-failed", inv0

spec_only = os.path.join(ws, "EmptySpec.fst")
with open(spec_only, "w") as f:
    f.write("module EmptySpec\nval g (x: int) : Tot bool\n")
res_md_empty = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "markdown", "--fstar", ok_fstar, "EmptySpec.fst"
], cwd=ws, capture_output=True, text=True)
assert res_md_empty.returncode == 0
assert "No mutation candidates were evaluated." in res_md_empty.stdout, res_md_empty.stdout
assert "No surviving mutation gaps." not in res_md_empty.stdout, res_md_empty.stdout

# 7. Mixed explicit .fst + .fsti target warns on stderr
dummy_fsti = os.path.join(ws, "Dummy.fsti")
with open(dummy_fsti, "w") as f:
    f.write("module Dummy\nval f : int -> int\n")
res_mix = subprocess.run([bin_path, "list", "Demo.fst", "Dummy.fsti"], cwd=ws, capture_output=True, text=True)
assert res_mix.returncode == 0, res_mix.stderr
assert "warning: target \x27Dummy.fsti\x27 skipped" in res_mix.stderr, res_mix.stderr

# 8. Broken stdout pipe returns exit code 1 with diagnostic on stderr (never exit 0), including --version
for cmd in ([bin_path, "list", "--format", "json", "Demo.fst"], [bin_path, "--version"]):
    p = subprocess.Popen(cmd, cwd=ws, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    p.stdout.close()
    _, err_bytes = p.communicate(timeout=10)
    err_text = err_bytes.decode("utf-8", errors="replace")
    assert p.returncode == 1, (cmd, p.returncode, err_text)
    assert "failed to write output to stdout" in err_text, (cmd, err_text)

# 9. --retest + --checkpoint-env invalidates Layer 1 proof when monitored env var changes
cp_retest_env = os.path.join(scratch, "cp_v140_retest_env.jsonl")
if os.path.exists(cp_retest_env):
    os.remove(cp_retest_env)
env_fstar = os.path.join(scratch, "env_fstar_v140.sh")
with open(env_fstar, "w") as f:
    f.write("#!/bin/sh\nfor a in \"$@\"; do case \"$a\" in --admit_except) if [ \"$TMT_PROOF_STRICT\" = \"1\" ]; then exit 1; else exit 0; fi ;; esac; done\nexit 0\n")
os.chmod(env_fstar, 0o755)

res_re1 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", env_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--test-cmd", "true", "--checkpoint", cp_retest_env, "--checkpoint-env", "TMT_PROOF_STRICT",
    "--fail-on-gaps", "Demo.fst"
], cwd=ws, env=dict(os.environ, TMT_PROOF_STRICT="1"), capture_output=True, text=True)
assert res_re1.returncode == 0, res_re1.stderr
assert json.loads(res_re1.stdout)["results"][0]["verdict"] == "proof_killed"

res_re2 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", env_fstar,
    "-j", "1", "--only-rule", "infix-cmp-boundary/v1",
    "--test-cmd", "true", "--checkpoint", cp_retest_env, "--checkpoint-env", "TMT_PROOF_STRICT",
    "--retest", "--fail-on-gaps", "Demo.fst"
], cwd=ws, env=dict(os.environ, TMT_PROOF_STRICT="0"), capture_output=True, text=True)
assert res_re2.returncode == 2, (res_re2.returncode, res_re2.stderr)
d_re2 = json.loads(res_re2.stdout)
assert d_re2["results"][0]["verdict"] == "survived" and d_re2["summary"]["reusedFromCheckpoint"] == 0, d_re2

# 10. --checkpoint-env KEY=SECRET and --checkpoint-env=KEY=SECRET do not leak value; --checkpoint-input directory fails closed
res_bad_env = subprocess.run([bin_path, "list", "--checkpoint-env", "K=TOPSECRET99", "Demo.fst"], cwd=ws, capture_output=True, text=True)
assert res_bad_env.returncode == 1 and "TOPSECRET99" not in res_bad_env.stderr, res_bad_env.stderr
res_eq_env = subprocess.run([bin_path, "list", "--checkpoint-env=K=TOPSECRET88", "Demo.fst"], cwd=ws, capture_output=True, text=True)
assert res_eq_env.returncode == 1 and "TOPSECRET88" not in res_eq_env.stderr, res_eq_env.stderr

res_dir_in = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", ok_fstar,
    "--checkpoint-input", os.path.join(ws, "testdata"), "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_dir_in.returncode == 1 and "must be a readable regular file" in res_dir_in.stderr, res_dir_in.stderr

# 11. --since with diff.noprefix=true, diff.mnemonicPrefix=true, space-in-filename, and diff.external stub
ext_marker = os.path.join(scratch, "ext_diff_called.txt")
if os.path.exists(ext_marker):
    os.remove(ext_marker)
ext_stub = os.path.join(scratch, "ext_diff_stub.sh")
with open(ext_stub, "w") as f:
    f.write(f"#!/bin/sh\necho called > \"{ext_marker}\"\nexit 0\n")
os.chmod(ext_stub, 0o755)
space_fst = os.path.join(git_ws, "My Gate.fst")
with open(space_fst, "w") as f:
    f.write("module MyGate\nlet ok2 (x: int) : bool = x >= 5\n")
subprocess.run(["git", "add", "My Gate.fst"], cwd=git_ws, check=True)
subprocess.run(["git", "commit", "-q", "-m", "add spaced"], cwd=git_ws, check=True)
with open(space_fst, "w") as f:
    f.write("module MyGate\nlet ok2 (x: int) : bool = x >= 15\n")
subprocess.run(["git", "config", "diff.noprefix", "true"], cwd=git_ws, check=True)
subprocess.run(["git", "config", "diff.mnemonicPrefix", "true"], cwd=git_ws, check=True)
subprocess.run(["git", "config", "diff.external", ext_stub], cwd=git_ws, check=True)
res_git2 = subprocess.run([
    bin_path, "list", "--format", "json", "--since", "HEAD", "Gate.fst", "My Gate.fst"
], cwd=git_ws, capture_output=True, text=True)
assert res_git2.returncode == 0, res_git2.stderr
d_git2 = json.loads(res_git2.stdout)
matched_files = {(c["file"], c["line"]) for c in d_git2["candidates"]}
assert ("Gate.fst", 2) in matched_files and ("My Gate.fst", 2) in matched_files, matched_files
assert not os.path.exists(ext_marker), "git external diff must be suppressed by --no-ext-diff"

print("PASS: v0.14.0 cross-language dogfood CLI tests")
' "$BIN" "$SCRATCH"

echo "=== CLI Test 16: Initial ETA display & unmatched scope diagnostics ==="
python3 -c '
import json, os, re, shutil, subprocess, sys

bin_path = os.path.abspath(sys.argv[1])
scratch = os.path.abspath(sys.argv[2])
ws = os.path.join(scratch, "v141_ws")
if os.path.exists(ws):
    shutil.rmtree(ws)
os.makedirs(ws, exist_ok=True)

demo_fst = os.path.join(ws, "Demo.fst")
with open(demo_fst, "w") as f:
    f.write("module Demo\nlet ok (x: int) : bool = x >= 10 && x <= 20\n")

slow_fstar = os.path.join(scratch, "slow_fstar_v141.sh")
with open(slow_fstar, "w") as f:
    f.write("#!/bin/sh\nsleep 0.25\nexit 0\n")
os.chmod(slow_fstar, 0o755)

fast_fstar = os.path.join(scratch, "fast_fstar_v141.sh")
with open(fast_fstar, "w") as f:
    f.write("#!/bin/sh\nexit 0\n")
os.chmod(fast_fstar, 0o755)

# 1. Non-quiet analyze prints initial ETA on stderr and scales with concurrency (-j 1 vs -j 2)
res_j1 = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", slow_fstar, "-j", "1", "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_j1.returncode == 2, res_j1.stderr
m1 = re.search(r"with 1 worker\(s\) \(est\. ~([0-9]+\.[0-9]+)s\)\.\.\.", res_j1.stderr)
assert m1, f"expected initial ETA in stderr, got: {res_j1.stderr}"
eta1 = float(m1.group(1))
assert eta1 >= 0.5, (eta1, res_j1.stderr)

res_j2 = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", slow_fstar, "-j", "2", "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_j2.returncode == 2, res_j2.stderr
m2 = re.search(r"with 2 worker\(s\) \(est\. ~([0-9]+\.[0-9]+)s\)\.\.\.", res_j2.stderr)
assert m2, f"expected initial ETA with 2 workers in stderr, got: {res_j2.stderr}"
eta2 = float(m2.group(1))
assert eta2 < eta1 * 0.75, (eta1, eta2, res_j1.stderr, res_j2.stderr)

# 2. -q / --quiet suppresses initial ETA and progress output
res_q = subprocess.run([
    bin_path, "analyze", "-q", "--format", "json", "--fstar", fast_fstar, "-j", "1", "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_q.returncode == 2, res_q.stderr
assert "est. ~" not in res_q.stderr and "Evaluating " not in res_q.stderr, res_q.stderr

# 3. --cache-dir skips F* baseline, so no fabricated ETA is printed
cache_dir = os.path.join(ws, "prebuilt_cache")
os.makedirs(cache_dir, exist_ok=True)
with open(os.path.join(cache_dir, "Dep.fst.checked"), "wb") as checked:
    checked.write(b"fixture")
res_cd = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", fast_fstar, "--cache-dir", cache_dir, "-j", "1", "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_cd.returncode == 2, res_cd.stderr
assert "Evaluating " in res_cd.stderr and "est. ~" not in res_cd.stderr, res_cd.stderr

# 4. Full checkpoint reuse (0 to run) omits ETA; --retest with Layer 2 --test-cmd shows L2-based ETA
cp_path = os.path.join(scratch, "cp_v141.jsonl")
if os.path.exists(cp_path):
    os.remove(cp_path)
res_cp1 = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", fast_fstar, "-j", "1",
    "--checkpoint", cp_path, "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_cp1.returncode == 2, res_cp1.stderr
assert "est. ~" in res_cp1.stderr, res_cp1.stderr

res_cp2 = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", fast_fstar, "-j", "1",
    "--checkpoint", cp_path, "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_cp2.returncode == 2, res_cp2.stderr
assert "0 to run" in res_cp2.stderr and "est. ~" not in res_cp2.stderr, res_cp2.stderr

res_retest = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", fast_fstar, "-j", "1",
    "--checkpoint", cp_path, "--retest", "--test-cmd", "sleep 0.1", "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_retest.returncode == 2, res_retest.stderr
assert re.search(r"with 1 worker\(s\) \(est\. ~[0-9]+\.[0-9]+s\)\.\.\.", res_retest.stderr), res_retest.stderr

# 4b. Normal proof + --test-cmd run displays min..max ETA range reflecting Layer 2 cost
res_l2_range = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", fast_fstar, "-j", "1",
    "--test-cmd", "sleep 0.2", "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_l2_range.returncode == 2, res_l2_range.stderr
m_rng = re.search(r"with 1 worker\(s\) \(est\. ~([0-9]+\.[0-9]+)s\.\.([0-9]+\.[0-9]+)s\)\.\.\.", res_l2_range.stderr)
assert m_rng, f"expected min..max ETA range with --test-cmd, got: {res_l2_range.stderr}"
assert float(m_rng.group(2)) > float(m_rng.group(1)), (m_rng.groups(), res_l2_range.stderr)

# 5. Unmatched target path / empty directory / --lines diagnostics (including end_line overflow and POSIX backslash distinction)
res_missing = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", fast_fstar, "NoSuchFile.fst"
], cwd=ws, capture_output=True, text=True)
assert res_missing.returncode == 1 and "cannot access target" in res_missing.stderr, (res_missing.returncode, res_missing.stderr)

empty_dir = os.path.join(ws, "empty_sub")
os.makedirs(empty_dir, exist_ok=True)
res_empty = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", fast_fstar, "empty_sub"
], cwd=ws, capture_output=True, text=True)
assert res_empty.returncode == 1 and "no .fst files found" in res_empty.stderr, (res_empty.returncode, res_empty.stderr)

fsti_only_dir = os.path.join(ws, "fsti_sub")
os.makedirs(fsti_only_dir, exist_ok=True)
with open(os.path.join(fsti_only_dir, "Spec.fsti"), "w") as f:
    f.write("module Spec\nval f : int -> int\n")
res_mix_dir = subprocess.run([
    bin_path, "list", "Demo.fst", "empty_sub", "fsti_sub"
], cwd=ws, capture_output=True, text=True)
assert res_mix_dir.returncode == 0, res_mix_dir.stderr
assert "warning: target \x27empty_sub\x27 skipped (no .fst files found)" in res_mix_dir.stderr, res_mix_dir.stderr
assert "warning: target \x27fsti_sub\x27 skipped (found 1 .fsti interface file" in res_mix_dir.stderr, res_mix_dir.stderr

res_bad_lines = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", fast_fstar, "--lines", "Typo.fst:1-5", "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_bad_lines.returncode == 1 and "did not match any target .fst file" in res_bad_lines.stderr, (res_bad_lines.returncode, res_bad_lines.stderr)

res_end_ovf = subprocess.run([
    bin_path, "list", "--lines", "Demo.fst:1-999", "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_end_ovf.returncode == 1 and "exceeds file length" in res_end_ovf.stderr, (res_end_ovf.returncode, res_end_ovf.stderr)

res_exact_end = subprocess.run([
    bin_path, "list", "--format", "json", "--lines", "Demo.fst:1-2", "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_exact_end.returncode == 0 and json.loads(res_exact_end.stdout)["count"] > 0, (res_exact_end.returncode, res_exact_end.stderr)

# Trailing newline must NOT create a phantom line 3; empty file has 0 lines
res_phantom_line = subprocess.run([
    bin_path, "list", "--lines", "Demo.fst:3", "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_phantom_line.returncode == 1 and "exceeds file length (2 lines)" in res_phantom_line.stderr, (res_phantom_line.returncode, res_phantom_line.stderr)
res_phantom_end = subprocess.run([
    bin_path, "list", "--lines", "Demo.fst:1-3", "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_phantom_end.returncode == 1 and "exceeds file length (2 lines)" in res_phantom_end.stderr, (res_phantom_end.returncode, res_phantom_end.stderr)

empty_fst = os.path.join(ws, "Empty.fst")
with open(empty_fst, "w") as f:
    f.write("")
res_empty_line = subprocess.run([
    bin_path, "list", "--lines", "Empty.fst:1", "Empty.fst"
], cwd=ws, capture_output=True, text=True)
assert res_empty_line.returncode == 1 and "exceeds file length (0 lines)" in res_empty_line.stderr, (res_empty_line.returncode, res_empty_line.stderr)

# Overlong --lines file path (>= 1024 bytes) must be rejected instead of truncated
overlong_lines = ("./" * 510) + "Demo.fst.extra:2"
res_overlong = subprocess.run([
    bin_path, "list", "--lines", overlong_lines, "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_overlong.returncode == 1 and "invalid --lines" in res_overlong.stderr, (res_overlong.returncode, res_overlong.stderr)

# Same basename in two dirs with different line counts: range exceeding the shorter file must fail
dir_short = os.path.join(ws, "d_short")
dir_long = os.path.join(ws, "d_long")
os.makedirs(dir_short, exist_ok=True)
os.makedirs(dir_long, exist_ok=True)
with open(os.path.join(dir_short, "Same.fst"), "w") as f:
    f.write("module Same\nlet f (x: int) : bool = x >= 1\n")
with open(os.path.join(dir_long, "Same.fst"), "w") as f:
    f.write("module Same\nlet f (x: int) : bool = x >= 1\nlet g (x: int) : bool = x <= 2\nlet h (x: int) : bool = x > 0\n")
res_dup_ovf = subprocess.run([
    bin_path, "list", "--lines", "Same.fst:1-4", "d_short/Same.fst", "d_long/Same.fst"
], cwd=ws, capture_output=True, text=True)
assert res_dup_ovf.returncode == 1 and "exceeds file length (2 lines)" in res_dup_ovf.stderr, (res_dup_ovf.returncode, res_dup_ovf.stderr)

res_dot_lines = subprocess.run([
    bin_path, "list", "--format", "json", "--lines", "./Demo.fst:2", "Demo.fst"
], cwd=ws, capture_output=True, text=True)
assert res_dot_lines.returncode == 0, res_dot_lines.stderr
assert json.loads(res_dot_lines.stdout)["count"] > 0, res_dot_lines.stdout

# Leading ./ anchors to cwd: ./Same.fst must NOT match d_short/Same.fst
res_dot_anchored = subprocess.run([
    bin_path, "list", "--lines", "./Same.fst:2", "d_short/Same.fst"
], cwd=ws, capture_output=True, text=True)
assert res_dot_anchored.returncode == 1 and "did not match any target .fst file" in res_dot_anchored.stderr, (res_dot_anchored.returncode, res_dot_anchored.stderr)

# POSIX: literal backslash filename "sub\\File.fst" must not collide with "sub/File.fst"
if os.name != "nt":
    sub_dir = os.path.join(ws, "sub")
    os.makedirs(sub_dir, exist_ok=True)
    with open(os.path.join(sub_dir, "File.fst"), "w") as f:
        f.write("module SubFile\nlet a (x: int) : bool = x >= 1\n")
    with open(os.path.join(ws, "sub\\File.fst"), "w") as f:
        f.write("module BackslashFile\nlet b (x: int) : bool = x <= 2\n")
    res_bs = subprocess.run([
        bin_path, "list", "--format", "json", "--lines", "sub/File.fst:2", "sub/File.fst", "sub\\File.fst"
    ], cwd=ws, capture_output=True, text=True)
    assert res_bs.returncode == 0, res_bs.stderr
    bs_files = {c["file"] for c in json.loads(res_bs.stdout)["candidates"]}
    assert bs_files == {"sub/File.fst"}, bs_files

print("PASS: Initial ETA display & unmatched scope diagnostics CLI tests")
' "$BIN" "$SCRATCH"

echo "=== CLI Test 17: v0.15.1 cross-check fixes (A, B, E, F, I, K, L) ==="
python3 -c '
import json, os, signal, subprocess, sys, time

bin_path = os.path.abspath(sys.argv[1])
scratch = os.path.abspath(sys.argv[2])
repo_root = os.getcwd()
ws = os.path.join(scratch, "v151_ws")
os.makedirs(os.path.join(ws, "src", "build"), exist_ok=True)
os.makedirs(os.path.join(ws, "build"), exist_ok=True)
os.makedirs(os.path.join(ws, ".fixtures"), exist_ok=True)

fake_ok_fstar = os.path.join(ws, "fake_ok_fstar.sh")
with open(fake_ok_fstar, "w") as f:
    f.write("#!/bin/sh\nexit 0\n")
os.chmod(fake_ok_fstar, 0o755)

# A: nested src/build/Logic.fst must be discovered and copied to Layer 2 isolated workspace,
# while root build/RootSkip.fst is still skipped.
with open(os.path.join(ws, "src", "Empty.fst"), "w") as f:
    f.write("module Empty\nlet id (x: int) : int = x\n")
with open(os.path.join(ws, "src", "build", "Logic.fst"), "w") as f:
    f.write("module Logic\nlet check (x: int) : bool = x >= 10\n")
with open(os.path.join(ws, "src", "build", "helper.txt"), "w") as f:
    f.write("ok\n")
with open(os.path.join(ws, "build", "RootSkip.fst"), "w") as f:
    f.write("module RootSkip\nlet bad (x: int) : bool = x >= 99\n")

res_a_list = subprocess.run([bin_path, "list", "--format", "json", "src"], cwd=ws, capture_output=True, text=True)
assert res_a_list.returncode == 0, res_a_list.stderr
a_files = {c["file"] for c in json.loads(res_a_list.stdout)["candidates"]}
assert any("src/build/Logic.fst" in f for f in a_files), a_files

res_a_root = subprocess.run([bin_path, "list", "--format", "json", "."], cwd=ws, capture_output=True, text=True)
assert res_a_root.returncode == 0, res_a_root.stderr
a_root_files = {c["file"] for c in json.loads(res_a_root.stdout)["candidates"]}
assert any("src/build/Logic.fst" in f for f in a_root_files), a_root_files
assert not any("RootSkip.fst" in f for f in a_root_files), a_root_files

# Layer 2 isolated workspace copy must include src/build/helper.txt even when mutating src/build/Logic.fst or another file
with open(os.path.join(ws, "src", "Other.fst"), "w") as f:
    f.write("module Other\nlet chk (x: int) : bool = x >= 5\n")
res_a_l2 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "--test-cmd", "test -f src/build/helper.txt",
    "-j", "1", "src/Other.fst"
], cwd=ws, capture_output=True, text=True)
assert res_a_l2.returncode == 2, (res_a_l2.returncode, res_a_l2.stderr, res_a_l2.stdout)
d_a_l2 = json.loads(res_a_l2.stdout)
assert d_a_l2["evaluation"] == "complete" and d_a_l2["summary"]["survived"] >= 1, d_a_l2

# B: editing .fixtures/expected.txt must invalidate checkpoint even with identical --test-cmd
cp_file = os.path.join(ws, "v151.ckpt.jsonl")
with open(os.path.join(ws, ".fixtures", "expected.txt"), "w") as f:
    f.write("pass-v1\n")
res_b1 = subprocess.run([
    bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
    "--test-cmd", "grep -q pass .fixtures/expected.txt",
    "--checkpoint", cp_file, "-j", "1", "src/Other.fst"
], cwd=ws, capture_output=True, text=True)
assert res_b1.returncode == 2, res_b1.stderr
d_b1 = json.loads(res_b1.stdout)
assert d_b1["summary"]["survived"] >= 1, d_b1

with open(os.path.join(ws, ".fixtures", "expected.txt"), "w") as f:
    f.write("pass-v2\n")
res_b2 = subprocess.run([
    bin_path, "analyze", "--format", "json", "--fstar", fake_ok_fstar,
    "--test-cmd", "grep -q pass .fixtures/expected.txt",
    "--checkpoint", cp_file, "-j", "1", "src/Other.fst"
], cwd=ws, capture_output=True, text=True)
assert res_b2.returncode == 2, res_b2.stderr
assert "from a different context" in res_b2.stderr, res_b2.stderr

# E: POSIX literal --exclude with ? or backslash must not exclude distinct files
if os.name != "nt":
    ex_dir = os.path.join(ws, "ex_src")
    os.makedirs(os.path.join(ex_dir, "a"), exist_ok=True)
    with open(os.path.join(ex_dir, "Case?.fst"), "w") as f:
        f.write("module CaseQ\nlet f (x: int) : bool = x >= 1\n")
    with open(os.path.join(ex_dir, "Case1.fst"), "w") as f:
        f.write("module Case1\nlet g (x: int) : bool = x >= 2\n")
    with open(os.path.join(ex_dir, "a", "b.fst"), "w") as f:
        f.write("module SlashB\nlet h (x: int) : bool = x >= 3\n")
    with open(os.path.join(ex_dir, "a\\b.fst"), "w") as f:
        f.write("module BackslashB\nlet k (x: int) : bool = x >= 4\n")
    res_e = subprocess.run([
        bin_path, "list", "--format", "json",
        "--exclude", "ex_src/Case?.fst",
        "--exclude", "ex_src/a\\b.fst",
        "ex_src"
    ], cwd=ws, capture_output=True, text=True)
    assert res_e.returncode == 0, res_e.stderr
    e_files = {c["file"] for c in json.loads(res_e.stdout)["candidates"]}
    assert any("Case1.fst" in f for f in e_files) and not any("Case?.fst" in f for f in e_files), e_files
    assert any("a/b.fst" in f for f in e_files) and not any("a\\b.fst" in f for f in e_files), e_files

# I: POSIX C probe flushes observations across multiple TUs on SIGABRT;
# partial trace recovers confirmed assertion_gap (diverged) without misclassifying unreached/input_gap
if os.name != "nt":
    probe_tu1 = os.path.join(ws, "sig_probe_tu1.c")
    probe_tu2 = os.path.join(ws, "sig_probe_tu2.c")
    probe_bin = os.path.join(ws, "sig_probe")
    with open(probe_tu1, "w") as f:
        f.write(
            "#define _POSIX_C_SOURCE 200809L\n"
            "#include \"tmt_c_probe.h\"\n"
            "void record_tu1(void) {\n"
            "  /* Boundary value 5 == 5 observed -> divergence confirmed */\n"
            "  (void)tmt_probe_cmp_loc(0, \"src/Other.fst\", 2, 4, 5, 5);\n"
            "}\n"
        )
    with open(probe_tu2, "w") as f:
        f.write(
            "#define _POSIX_C_SOURCE 200809L\n"
            "#include <signal.h>\n"
            "#include \"tmt_c_probe.h\"\n"
            "extern void record_tu1(void);\n"
            "int main(void) {\n"
            "  record_tu1();\n"
            "  /* Non-boundary value 20 > 10 observed -> must NOT become input_gap on partial trace */\n"
            "  (void)tmt_probe_cmp_loc(1, \"src/build/Logic.fst\", 2, 4, 20, 10);\n"
            "  raise(SIGABRT);\n"
            "  return 0;\n"
            "}\n"
        )
    cc = os.environ.get("CC", "cc")
    res_cc = subprocess.run([
        cc, "-std=c11", "-Wall", "-Wextra", "-Werror",
        "-I", os.path.join(repo_root, "src", "runtime"),
        probe_tu1, probe_tu2, "-o", probe_bin
    ], capture_output=True, text=True)
    assert res_cc.returncode == 0, res_cc.stderr
    res_i = subprocess.run([
        bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
        "--only-rule", "infix-cmp-boundary/v1",
        "--test-cmd", "true",
        "--c-file", probe_tu2, "--c-test-cmd", probe_bin,
        "-j", "1", "src/Other.fst", "src/build/Logic.fst"
    ], cwd=ws, capture_output=True, text=True)
    assert res_i.returncode == 2, res_i.stderr
    d_i = json.loads(res_i.stdout)
    assert d_i.get("traceBaselineFailed") is True, d_i
    assert "recovered 2 trace site(s)" in d_i.get("traceWarning", ""), d_i
    assert d_i["summary"]["survived"] == 2, d_i
    assert d_i["summary"]["assertionGap"] == 0, d_i
    assert d_i["summary"]["inputGap"] == 0, d_i
    assert d_i["summary"]["unreached"] == 0, d_i

    # I2: even when --c-test-cmd masks child SIGABRT with `|| true` (exit 0),
    # #PARTIAL marker keeps trace partial, sets traceBaselineFailed, and suppresses checkpoint save
    cp_partial = os.path.join(ws, "partial_trace.ckpt.jsonl")
    res_i2 = subprocess.run([
        bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
        "--only-rule", "infix-cmp-boundary/v1",
        "--test-cmd", "true",
        "--c-file", probe_tu2, "--c-test-cmd", f"{probe_bin} || true",
        "--checkpoint", cp_partial,
        "-j", "1", "src/Other.fst", "src/build/Logic.fst"
    ], cwd=ws, capture_output=True, text=True)
    assert res_i2.returncode == 2, res_i2.stderr
    d_i2 = json.loads(res_i2.stdout)
    assert d_i2.get("traceBaselineFailed") is True, d_i2
    assert "incomplete trace" in d_i2.get("traceWarning", ""), d_i2
    assert d_i2["summary"]["survived"] == 2, d_i2
    assert d_i2["summary"]["assertionGap"] == 0 and d_i2["summary"]["inputGap"] == 0, d_i2
    assert not os.path.exists(cp_partial) or os.path.getsize(cp_partial) == 0, "partial trace must not persist checkpoint"

# K: --since resolves merge-base so a PR line also changed identically on main is still included
git_ws = os.path.join(ws, "git_mb")
os.makedirs(git_ws, exist_ok=True)
def git_run(*args):
    r = subprocess.run(["git", *args], cwd=git_ws, capture_output=True, text=True)
    assert r.returncode == 0, (args, r.stderr)
    return r.stdout.strip()
git_run("init", "-b", "main")
git_run("config", "user.email", "test@example.com")
git_run("config", "user.name", "Test")
git_run("config", "commit.gpgsign", "false")
with open(os.path.join(git_ws, "M.fst"), "w") as f:
    f.write("module M\nlet f (x: int) : bool = x >= 10\n")
git_run("add", "M.fst")
git_run("commit", "-m", "base")
git_run("checkout", "-b", "pr")
with open(os.path.join(git_ws, "M.fst"), "w") as f:
    f.write("module M\nlet f (x: int) : bool = x >= 20\n")
git_run("add", "M.fst")
git_run("commit", "-m", "pr change")
git_run("checkout", "main")
with open(os.path.join(git_ws, "M.fst"), "w") as f:
    f.write("module M\nlet f (x: int) : bool = x >= 20\n")
git_run("add", "M.fst")
git_run("commit", "-m", "same change on main")
git_run("checkout", "pr")
res_k = subprocess.run([
    bin_path, "list", "--format", "json", "--since", "main", "M.fst"
], cwd=git_ws, capture_output=True, text=True)
assert res_k.returncode == 0, res_k.stderr
d_k = json.loads(res_k.stdout)
assert d_k["count"] > 0, d_k

# K2: unrelated history (no merge-base) for single-revision --since must fail explicitly, not silently diff
git_run("checkout", "--orphan", "unrelated")
with open(os.path.join(git_ws, "M.fst"), "w") as f:
    f.write("module M\nlet f (x: int) : bool = x >= 20\n")
git_run("add", "M.fst")
git_run("commit", "-m", "orphan")
res_k_fail = subprocess.run([
    bin_path, "list", "--format", "json", "--since", "main", "M.fst"
], cwd=git_ws, capture_output=True, text=True)
assert res_k_fail.returncode == 1 and "merge-base" in res_k_fail.stderr, (res_k_fail.returncode, res_k_fail.stderr)

# L: interrupting during a long --kill-grace timeout cleanup must emit partial report promptly (<10s, not 60s)
if os.name != "nt":
    stubborn_cmd = "trap \"\" TERM; if [ -f \"$TMT_MUTANT_FILE\" ]; then sleep 60; fi; exit 0"
    t0 = time.monotonic()
    proc = subprocess.Popen([
        bin_path, "analyze", "--quiet", "--format", "json", "--fstar", fake_ok_fstar,
        "--test-cmd", stubborn_cmd,
        "--timeout", "1", "--kill-grace", "60",
        "-j", "1", "--only-rule", "infix-cmp-boundary/v1", "src/Other.fst"
    ], cwd=ws, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    # Wait until baseline passes and the mutant enters its 1s timeout + 60s kill-grace window
    time.sleep(2.2)
    proc.send_signal(signal.SIGTERM)
    out_l, err_l = proc.communicate(timeout=15)
    elapsed_l = time.monotonic() - t0
    assert elapsed_l < 12.0, f"expected prompt interrupt during long kill-grace, took {elapsed_l:.1f}s"
    d_l = json.loads(out_l)
    assert d_l.get("evaluation") == "incomplete" and "interrupted" in d_l.get("gate", {}).get("reasons", []), (d_l, err_l)

# F: parallel -j 2 interrupt cleanly emits interrupted report
if os.name != "nt":
    slow_fstar = os.path.join(ws, "slow_fstar.sh")
    with open(slow_fstar, "w") as f:
        f.write(
            "#!/bin/sh\n"
            "for a in \"$@\"; do\n"
            "  if [ \"$a\" = \"--cache_checked_modules\" ] || [ \"$a\" = \"--dep\" ]; then exit 0; fi\n"
            "done\n"
            "sleep 0.3\n"
            "exit 0\n"
        )
    os.chmod(slow_fstar, 0o755)
    proc_f = subprocess.Popen([
        bin_path, "analyze", "--quiet", "--format", "json", "--fstar", slow_fstar,
        "-j", "2", "src/Other.fst", "src/build/Logic.fst"
    ], cwd=ws, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    time.sleep(0.35)
    proc_f.send_signal(signal.SIGTERM)
    out_f, err_f = proc_f.communicate(timeout=15)
    d_f = json.loads(out_f)
    assert d_f.get("evaluation") == "incomplete" and "interrupted" in d_f.get("gate", {}).get("reasons", []), (d_f, err_f)

print("PASS: v0.15.1 cross-check fixes (A, B, E, F, I, K, L)")
' "$BIN" "$SCRATCH"

echo "ALL CLI INTEGRATION TESTS PASSED"
