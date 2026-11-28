#!/bin/sh
set -eu

BIN="$1"
SCRATCH=$(mktemp -d /tmp/tmt-pulse-l2-XXXXXX)
trap 'rm -rf "$SCRATCH"' EXIT

echo "=== Layer 2 Test 1: --test-cmd separating SPEC GAP (test killed) vs SURVIVED ==="
# A test command that checks whether `18ul` is still present in the mutated file:
# - When `18ul` is mutated to `17ul` or `19ul`, test fails -> SPEC GAP (testFailed: true)
# - When `gte` is mutated to `gt`, test passes -> SURVIVED (testFailed: false)
"$BIN" analyze --quiet --format json --z3rlimit 20 -j 2 \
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
' "$SCRATCH/l2_cmd.json"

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

"$BIN" analyze --quiet --format json --z3rlimit 20 -j 2 \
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

"$BIN" analyze --quiet --format json --z3rlimit 20 -j 2 \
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
if "$BIN" analyze --quiet --fstar /nonexistent/fstar.exe --cache-dir "$SCRATCH/fake_cache" \
     --lines fixtures/ThresholdDemo.fst:10-10 fixtures/ThresholdDemo.fst >/dev/null 2>&1; then
  echo "FAIL: missing fstar.exe returned exit 0" >&2
  exit 1
fi

# Unknown --only-rule must fail with exit 1
if "$BIN" list --only-rule nonexistent-rule fixtures/ThresholdDemo.fst >/dev/null 2>&1; then
  echo "FAIL: unknown --only-rule succeeded" >&2
  exit 1
fi

# Broken --test-cmd must fail baseline pre-check with exit 1
if "$BIN" analyze --quiet --z3rlimit 20 --lines fixtures/ThresholdDemo.fst:10-10 \
     --test-cmd 'exit 1' fixtures/ThresholdDemo.fst >/dev/null 2>&1; then
  echo "FAIL: broken --test-cmd succeeded" >&2
  exit 1
fi

# Relative vs absolute path must produce identical finding IDs
ID_REL=$("$BIN" list --format json --fn is_adult_weak fixtures/ThresholdDemo.fst | python3 -c 'import json,sys; d=json.load(sys.stdin); assert d["count"]==3; print(d["candidates"][0]["id"])')
ID_ABS=$("$BIN" list --format json --fn is_adult_weak "$(pwd)/fixtures/ThresholdDemo.fst" | python3 -c 'import json,sys; d=json.load(sys.stdin); assert d["count"]==3; print(d["candidates"][0]["id"])')
test "$ID_REL" = "$ID_ABS"

echo "ALL LAYER 2 TESTS PASSED"
