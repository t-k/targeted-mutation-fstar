#!/bin/sh
set -eu

BIN="$1"
SCRATCH=$(mktemp -d /tmp/tmt-pulse-l2-XXXXXX)
trap 'rm -rf "$SCRATCH"' EXIT

# expect CODE COMMAND...: run the command and require exactly this exit code.
expect() {
  want=$1
  shift
  rc=0
  "$@" || rc=$?
  if [ "$rc" -ne "$want" ]; then
    echo "FAIL: expected exit $want, got $rc: $*" >&2
    exit 1
  fi
}

echo "=== Layer 2 Test 1: --test-cmd separating SPEC GAP (test killed) vs SURVIVED ==="
# A test command that checks whether `18ul` is still present in the mutated file:
# - When `18ul` is mutated to `17ul` or `19ul`, test fails -> SPEC GAP (testFailed: true)
# - When `gte` is mutated to `gt`, test passes -> SURVIVED (testFailed: false)
expect 2 "$BIN" analyze --quiet --format json --z3rlimit 20 -j 2 \
  --lines fixtures/ThresholdDemo.fst:9-10 \
  --test-cmd 'sed -n "10p" "$TMT_MUTANT_FILE" | grep -q "18ul"' \
  fixtures/ThresholdDemo.fst > "$SCRATCH/l2_cmd.json"

python3 -c '
import json, sys
d = json.load(open(sys.argv[1]))
by_orig = {(r["original"], r["replacement"]): r for r in d["results"]}
print("Layer 2 --test-cmd results:", [(k, v["verdict"], v["testRan"], v["testFailed"]) for k, v in by_orig.items()])
assert by_orig[("18ul", "17ul")]["verdict"] == "spec_gap"
assert by_orig[("18ul", "17ul")]["testRan"] is True
assert by_orig[("18ul", "17ul")]["testFailed"] is True
assert by_orig[("gte", "gt")]["verdict"] == "survived"
assert by_orig[("gte", "gt")]["testRan"] is True
assert by_orig[("gte", "gt")]["testFailed"] is False
# spec_gap results killed by --test-cmd are counted and say so in detail
s = d["summary"]
assert s["specGap"] == 2, s
assert s["specGapKilledByTest"] == 2, s
for k in [("18ul", "17ul"), ("18ul", "19ul")]:
    assert by_orig[k]["detail"].endswith("; --test-cmd failed (killed)"), by_orig[k]["detail"]
assert by_orig[("gte", "gt")]["detail"].endswith("; --test-cmd passed"), by_orig[("gte", "gt")]["detail"]
' "$SCRATCH/l2_cmd.json"

echo "=== Layer 2 Test 1b: text and Markdown summaries show spec_gap killed by --test-cmd ==="
expect 2 "$BIN" analyze --quiet --format text --z3rlimit 20 -j 2 \
  --lines fixtures/ThresholdDemo.fst:9-10 \
  --test-cmd 'sed -n "10p" "$TMT_MUTANT_FILE" | grep -q "18ul"' \
  fixtures/ThresholdDemo.fst > "$SCRATCH/l2_cmd.txt"
grep -q "| 2 spec_gap | 2 spec_gap_killed_by_test |" "$SCRATCH/l2_cmd.txt" || {
  echo "FAIL: text summary lacks spec_gap_killed_by_test" >&2; cat "$SCRATCH/l2_cmd.txt" >&2; exit 1; }
expect 2 "$BIN" analyze --quiet --format markdown --z3rlimit 20 -j 2 \
  --lines fixtures/ThresholdDemo.fst:9-10 \
  --test-cmd 'sed -n "10p" "$TMT_MUTANT_FILE" | grep -q "18ul"' \
  fixtures/ThresholdDemo.fst > "$SCRATCH/l2_cmd.md"
grep -q "^| Spec gap (killed by --test-cmd) | 2 |$" "$SCRATCH/l2_cmd.md" || {
  echo "FAIL: Markdown summary lacks Spec gap (killed by --test-cmd)" >&2; cat "$SCRATCH/l2_cmd.md" >&2; exit 1; }

echo "=== Layer 2 Test 2: --c-file + --c-test-cmd operand trace (INPUT GAP + witness) ==="
cat > "$SCRATCH/harness.c" <<'EOF'
#include <stdbool.h>
#include <stdint.h>
#include "tmt_c_probe.h"

static bool is_adult(uint32_t age) {
  /* Explicitly attributed to fixtures/ThresholdDemo.fst line 10 */
  return tmt_probe_cmp_loc(0, "fixtures/ThresholdDemo.fst", 10, 4, (int64_t)age, 18);
}

int main(void) {
  /* Tests only pass 10 and 20 — never 17 or 18! */
  if (is_adult(10) != false) return 1;
  if (is_adult(20) != true) return 1;
  return 0;
}
EOF

"${CC:-cc}" -std=c11 -O2 -Isrc/runtime "$SCRATCH/harness.c" -o "$SCRATCH/harness"

expect 2 "$BIN" analyze --quiet --format json --z3rlimit 20 -j 2 \
  --lines fixtures/ThresholdDemo.fst:9-10 \
  --test-cmd 'true' \
  --c-file "$SCRATCH/harness.c" \
  --c-test-cmd "$SCRATCH/harness" \
  fixtures/ThresholdDemo.fst > "$SCRATCH/l2_trace.json"

python3 -c '
import json, sys
d = json.load(open(sys.argv[1]))
gte = [r for r in d["results"] if r["original"] == "gte"][0]
print("Layer 2 trace result for gte->gt:", gte)
assert gte["verdict"] == "input_gap", f"expected input_gap, got {gte}"
assert gte["witness"] == 18, f"expected witness 18, got {gte}"
' "$SCRATCH/l2_trace.json"

echo "=== Layer 2 Test 3: ASSERTION GAP when trace diverges (age=18 observed) yet test passes ==="
cat > "$SCRATCH/harness_assert.c" <<'EOF'
#include <stdbool.h>
#include <stdint.h>
#include "tmt_c_probe.h"

static bool is_adult(uint32_t age) {
  return tmt_probe_cmp_loc(0, "fixtures/ThresholdDemo.fst", 10, 4, (int64_t)age, 18);
}

int main(void) {
  /* Calls is_adult(18) so gte->gt diverges, but forgets to assert the return value! */
  (void)is_adult(18);
  return 0;
}
EOF

"${CC:-cc}" -std=c11 -O2 -Isrc/runtime "$SCRATCH/harness_assert.c" -o "$SCRATCH/harness_assert"

expect 2 "$BIN" analyze --quiet --format json --z3rlimit 20 -j 2 \
  --lines fixtures/ThresholdDemo.fst:9-10 \
  --test-cmd 'true' \
  --c-file "$SCRATCH/harness_assert.c" \
  --c-test-cmd "$SCRATCH/harness_assert" \
  fixtures/ThresholdDemo.fst > "$SCRATCH/l2_assert.json"

python3 -c '
import json, sys
d = json.load(open(sys.argv[1]))
gte = [r for r in d["results"] if r["original"] == "gte"][0]
print("Layer 2 assertion-gap result:", gte)
assert gte["verdict"] == "assertion_gap", f"expected assertion_gap, got {gte}"
' "$SCRATCH/l2_assert.json"

echo "=== Layer 2 Test 4: Security & robustness regressions (--since injection, empty diff, missing fstar) ==="
if "$BIN" list --since 'HEAD; touch /tmp/tmt-pwned' fixtures/ThresholdDemo.fst 2>/dev/null; then
  echo "FAIL: --since accepted shell metacharacters" >&2
  exit 1
fi
test ! -f /tmp/tmt-pwned

# Empty diff against HEAD must yield 0 candidates (not all candidates!)
"$BIN" list --format json --since HEAD fixtures/ThresholdDemo.fst > "$SCRATCH/empty_diff.json"
python3 -c 'import json, sys; d = json.load(open(sys.argv[1])); assert d["count"] == 0, d' "$SCRATCH/empty_diff.json"

# Missing fstar executable with pre-existing cache-dir must fail (exit 1), NOT report proof_killed!
mkdir -p "$SCRATCH/fake_cache"
printf fixture > "$SCRATCH/fake_cache/Dep.fst.checked"
expect 1 "$BIN" analyze --quiet --fstar /nonexistent/fstar.exe --cache-dir "$SCRATCH/fake_cache" \
  --lines fixtures/ThresholdDemo.fst:10-10 fixtures/ThresholdDemo.fst > "$SCRATCH/no_fstar.txt" 2>&1

# Unknown --only-rule must fail with exit 1
expect 1 "$BIN" list --only-rule nonexistent-rule fixtures/ThresholdDemo.fst > "$SCRATCH/bad_rule.txt" 2>&1

# Broken --test-cmd must fail baseline pre-check with exit 1
expect 1 "$BIN" analyze --quiet --z3rlimit 20 --lines fixtures/ThresholdDemo.fst:10-10 \
  --test-cmd 'exit 1' fixtures/ThresholdDemo.fst > "$SCRATCH/bad_test_cmd.txt" 2>&1

# Relative vs absolute path must produce identical finding IDs
ID_REL=$("$BIN" list --format json --fn is_adult_weak fixtures/ThresholdDemo.fst | python3 -c 'import json,sys; d=json.load(sys.stdin); assert d["count"]==3; print(d["candidates"][0]["id"])')
ID_ABS=$("$BIN" list --format json --fn is_adult_weak "$(pwd)/fixtures/ThresholdDemo.fst" | python3 -c 'import json,sys; d=json.load(sys.stdin); assert d["count"]==3; print(d["candidates"][0]["id"])')
test "$ID_REL" = "$ID_ABS"

echo "=== Layer 2 Test 5: v0.4.0 fixes (checkpoint test-edit invalidation, --retest, --fail-on-timeout, --c-test-cmd failure warning) ==="
# 5a. ISSUE-005: Editing a C test script in workspace invalidates checkpoint; --retest reuses Layer 1 proof
REPO_ROOT="$PWD"
FSTAR_ABS="${FSTAR_EXE:-$REPO_ROOT/docs.local/toolchains/fstar/bin/fstar.exe}"
CP_DIR="$SCRATCH/cp_case"
mkdir -p "$CP_DIR"
cp fixtures/ThresholdDemo.fst "$CP_DIR/ThresholdDemo.fst"
cat > "$CP_DIR/check.sh" <<'EOF'
#!/bin/sh
exit 0
EOF
chmod +x "$CP_DIR/check.sh"

(cd "$CP_DIR" && expect 2 "$REPO_ROOT/$BIN" analyze --quiet --format json --z3rlimit 20 -j 1 \
  --fstar "$FSTAR_ABS" \
  --only-rule mach-cmp-boundary/v1 --fn is_adult_weak \
  --test-cmd 'sh check.sh' --checkpoint run.jsonl \
  ThresholdDemo.fst > "$SCRATCH/cp_first.json")
python3 -c '
import json, sys
d = json.load(open(sys.argv[1]))
assert d["summary"]["survived"] == 1, d
' "$SCRATCH/cp_first.json"

# Strengthen test script so gte->gt on line 10 is caught (exits 1 when mutated line 10 has "gt ")
cat > "$CP_DIR/check.sh" <<'EOF'
#!/bin/sh
sed -n '10p' ThresholdDemo.fst | grep -q "U32.gte"
EOF

# Re-running with same checkpoint must invalidate stale survived and report spec_gap!
(cd "$CP_DIR" && expect 2 "$REPO_ROOT/$BIN" analyze --quiet --format json --z3rlimit 20 -j 1 \
  --fstar "$FSTAR_ABS" \
  --only-rule mach-cmp-boundary/v1 --fn is_adult_weak \
  --test-cmd 'sh check.sh' --checkpoint run.jsonl \
  ThresholdDemo.fst > "$SCRATCH/cp_after_edit.json")
python3 -c '
import json, sys
d = json.load(open(sys.argv[1]))
assert d["summary"]["specGap"] == 1 and d["summary"]["survived"] == 0, d
' "$SCRATCH/cp_after_edit.json"

# --retest reuses the proof with the same verifier.
(cd "$CP_DIR" && expect 2 "$REPO_ROOT/$BIN" analyze --quiet --format json --z3rlimit 20 -j 1 \
  --fstar "$FSTAR_ABS" \
  --only-rule mach-cmp-boundary/v1 --fn is_adult_weak \
  --test-cmd 'sh check.sh' --checkpoint run.jsonl --retest \
  ThresholdDemo.fst > "$SCRATCH/cp_retest.json")
python3 -c '
import json, sys
d = json.load(open(sys.argv[1]))
assert d["summary"]["specGap"] == 1, d
assert "reused Layer 1 proof verdict" in d["results"][0]["detail"], d
' "$SCRATCH/cp_retest.json"

# 5b. ISSUE-007: --fail-on-timeout and --min-completion-rate exit 3 when a mutant times out.
# A stub F* accepts every proof at once, so the short timeout can only hit Layer 2.
cat > "$SCRATCH/fast_ok_fstar.sh" <<'EOF'
#!/bin/sh
exit 0
EOF
chmod +x "$SCRATCH/fast_ok_fstar.sh"
cat > "$SCRATCH/slow_test.sh" <<'EOF'
#!/bin/sh
if sed -n '10p' fixtures/ThresholdDemo.fst | grep -q "U32.gt "; then
  sleep 30
fi
exit 0
EOF
chmod +x "$SCRATCH/slow_test.sh"

expect 3 "$BIN" analyze --quiet --format json --fstar "$SCRATCH/fast_ok_fstar.sh" -j 1 --timeout 2 --kill-grace 1 \
  --only-rule mach-cmp-boundary/v1 --fn is_adult_weak \
  --test-cmd "sh $SCRATCH/slow_test.sh" --fail-on-timeout \
  fixtures/ThresholdDemo.fst > "$SCRATCH/to_out.json"

expect 3 "$BIN" analyze --quiet --format json --fstar "$SCRATCH/fast_ok_fstar.sh" -j 1 --timeout 2 --kill-grace 1 \
  --only-rule mach-cmp-boundary/v1 --fn is_adult_weak \
  --test-cmd "sh $SCRATCH/slow_test.sh" --min-completion-rate 100 \
  fixtures/ThresholdDemo.fst > "$SCRATCH/mcr_out.json" 2>"$SCRATCH/mcr_err.txt"
grep -q "completion rate" "$SCRATCH/mcr_err.txt"

# 5c. ISSUE-008: Failing --c-test-cmd surfaces exit code, stderr excerpt, and JSON traceBaselineFailed
cat > "$SCRATCH/fail_trace.sh" <<'EOF'
#!/bin/sh
echo "synthetic trace error boom" >&2
exit 17
EOF
chmod +x "$SCRATCH/fail_trace.sh"

expect 2 "$BIN" analyze --format json --z3rlimit 20 -j 1 \
  --only-rule mach-cmp-boundary/v1 --fn is_adult_weak \
  --test-cmd 'true' --c-file "$SCRATCH/harness.c" --c-test-cmd "sh $SCRATCH/fail_trace.sh" \
  fixtures/ThresholdDemo.fst > "$SCRATCH/trace_fail.json" 2>"$SCRATCH/trace_fail.stderr"
grep -q "exit 17" "$SCRATCH/trace_fail.stderr"
grep -q "synthetic trace error boom" "$SCRATCH/trace_fail.stderr"
python3 -c '
import json, sys
d = json.load(open(sys.argv[1]))
assert d.get("traceBaselineFailed") is True, d
assert "exit 17" in d.get("traceWarning", ""), d
assert "synthetic trace error boom" in d.get("traceWarning", ""), d
' "$SCRATCH/trace_fail.json"

echo "=== Layer 2 Test 6: v0.7.0 fixes (Layer 2 timeout breakdown, --c-test-cmd --baseline-timeout + abnormal hook) ==="
# 6a. Verify Layer 2 --test-cmd timeout detail from Test 5b includes setup/exec breakdown
python3 -c '
import json, sys
d = json.load(open(sys.argv[1]))
assert d["summary"]["timeout"] >= 1, d
assert d["summary"].get("testTimeout", 0) >= 1, d
assert d["results"][0].get("testTimedOut") is True, d["results"][0]
det = d["results"][0].get("detail", "")
assert "Layer 2 --test-cmd timed out" in det and "setup " in det and "exec " in det, det
' "$SCRATCH/to_out.json"

# 6b. --c-test-cmd respects --baseline-timeout and invokes --after-abnormal-exit
cat > "$SCRATCH/slow_trace.sh" <<'EOF'
#!/bin/sh
sleep 5
EOF
chmod +x "$SCRATCH/slow_trace.sh"
TRACE_HOOK_LOG="$SCRATCH/trace_hook.log"
expect 2 "$BIN" analyze --quiet --format json --fstar "$SCRATCH/fast_ok_fstar.sh" -j 1 \
  --only-rule mach-cmp-boundary/v1 --fn is_adult_weak \
  --baseline-timeout 1 --kill-grace 1 \
  --after-abnormal-exit "echo \"\$TMT_MUTANT_ID:\$TMT_ABNORMAL_REASON\" >> \"$TRACE_HOOK_LOG\"" \
  --test-cmd 'true' --c-file "$SCRATCH/harness.c" --c-test-cmd "sh $SCRATCH/slow_trace.sh" \
  fixtures/ThresholdDemo.fst > "$SCRATCH/trace_to.json" 2>"$SCRATCH/trace_to.stderr"
python3 -c '
import json, sys
d = json.load(open(sys.argv[1]))
assert d.get("traceBaselineFailed") is True, d
assert "--baseline-timeout" in d.get("traceWarning", ""), d
lines = open(sys.argv[2]).read().strip().splitlines()
assert "baseline-c-trace:timeout" in lines, lines
' "$SCRATCH/trace_to.json" "$TRACE_HOOK_LOG"

echo "ALL LAYER 2 TESTS PASSED"
