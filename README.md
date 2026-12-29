# targeted-mutation-fstar

[![CI](https://github.com/t-k/targeted-mutation-fstar/actions/workflows/ci.yml/badge.svg)](https://github.com/t-k/targeted-mutation-fstar/actions/workflows/ci.yml)
[![License: Apache-2.0](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)

**Targeted mutation testing for F\* and Pulse** — with its own core lexer, candidate extractor, interval threshold synthesizer, verdict classifier, and C probe scanner **written and formally verified in F\* and Pulse**, extracted to standalone C11 via KaRaMeL, and cross-verified in Lean 4.

> Other languages: [Rust](https://github.com/t-k/targeted-mutation) · [JavaScript and TypeScript](https://github.com/t-k/targeted-mutation-ts) · [Go](https://github.com/t-k/targeted-mutation-go) · [Kotlin](https://github.com/t-k/targeted-mutation-kotlin) · [Python](https://github.com/t-k/targeted-mutation-python) · [Swift](https://github.com/t-k/targeted-mutation-swift) · [C](https://github.com/t-k/targeted-mutation-c)

## Why Targeted Mutation Testing for F\* and Pulse?

In proof-carrying code, *"F\* verified it"* only proves that the implementation satisfies what you wrote in `requires` / `ensures` / refinement types — not that your specification is strong enough. `targeted-mutation-fstar` (`tmfstar`) combines two complementary oracles:

1. **Layer 1 — Incremental F\* Proof Oracle (`SPEC GAP` detection):**
   - Mutates executable code inside Pulse `fn` bodies and pure F\* `let`/`let rec` bodies while automatically skipping specification/proof regions (`requires`, `ensures`, `invariant`, `decreases`, `Lemma`, `Ghost`, `GTot`, `prop`, `slprop`, `type`, `val`, Pulse `fold`/`unfold`/`rewrite`/`assert`, comments, strings).
   - Resolves local `.fst` dependencies in topological order (`fstar.exe --dep full`), builds a baseline `.checked` cache once in an isolated temporary directory, and uses a **sound 2-stage `--admit_except` oracle** (proved equivalent in Lean 4) with process-group timeout cleanup.
   - When F\* rejects a mutant, the tool reports **`PROOF KILLED`**. If F\* accepts a mutant, check whether it changes the result before strengthening the contract. Equivalent mutants can satisfy even a precise specification.
2. **Layer 2 — Extracted-C Test & Operand Trace Oracle (`INPUT GAP` / `ASSERTION GAP`):**
   - For mutants that survive F\*'s proof, runs `--test-cmd` in an isolated workspace copy (with baseline pre-check, never modifying your checkout) and optionally records runtime comparison operands via `tmt_c_probe.h`.
   - Feeds recorded extrema into `TmtPulseInterval.synthesize_thresholds` (proved sound in both F\* and Lean 4) to distinguish **`INPUT GAP`** (naming the exact missing boundary witness) from **`ASSERTION GAP`** (a test diverged at runtime without failing).

| Verdict | Meaning |
|---|---|
| `PROOF KILLED` | F\* rejected the mutant. Check the diagnostic to distinguish a failed proof from a type error. |
| `SPEC GAP` | F\* accepted the mutant and either no Layer 2 test ran or Layer 2 caught it. Review any [equivalence hint](#endpoint-hints) before strengthening `ensures` or refinement types. The ones Layer 2 caught (`testRan: true`, `testFailed: true`) are counted separately as `specGapKilledByTest` in the JSON `summary`, `spec_gap_killed_by_test` in the text summary, and `Spec gap (killed by --test-cmd)` in the Markdown summary |
| `INPUT GAP` | Both F\* and Layer 2 tests accepted the mutant; no test passed the separating witness input |
| `ASSERTION GAP` | Both F\* and Layer 2 tests accepted the mutant even though a test's operand trace diverged |
| `SURVIVED` | Both F\* and Layer 2 tests accepted the mutant (non-traced site) |
| `UNREACHED` | No test executed the site during baseline tracing |
| `TIMEOUT` | F\* SMT or Layer 2 test exceeded `--timeout` |
| `IGNORED` | Suppressed via `// tmt:ignore <reason>`, `// tmt:ignore[rule1,rule2] <reason>`, `// tmt:ignore[rule@col]`, `// tmt:ignore[rule:replacement]`, or `(* tmt:ignore[...] <reason> *)` |

### Exit Codes

The codes follow the TMT family convention. When several apply, the first row wins.

| Code | Meaning |
|---:|---|
| `128+N` | Interrupted by signal `N` (`130` for SIGINT, `143` for SIGTERM) |
| `1` | Usage, configuration, file I/O (including baseline, checkpoint, and report writes), baseline, or tool error (including a missing `fstar.exe`) |
| `3` | Incomplete: a trial could not be evaluated (verifier crash or OOM, worker failure, missing checkpoint entries with `--report-only`), a trial timed out with `--fail-on-timeout`, or the result is below `--min-completion-rate` |
| `2` | Unsuppressed gaps remain (`SPEC GAP`, `INPUT GAP`, `ASSERTION GAP`, or `SURVIVED`) |
| `0` | No failing gate |

Gaps fail the run by default (`--fail-on-gaps`). Pass `--no-fail-on-gaps` or set `"failOnGaps": false` to report them with exit code `0`. Add `--fail-on-spec-gaps` to that to fail on `SPEC GAP` only. `UNREACHED` is not a gap. Without `--fail-on-timeout` or `--min-completion-rate`, timeouts appear in the report but do not change the exit code. The JSON report lists every failing condition in `gate.reasons`: `interrupted`, `baseline_failed`, `baseline_read_failed`, `baseline_write_failed`, `checkpoint_read_failed`, `checkpoint_write_failed`, `infra_error`, `unevaluated`, `unsuppressed_gaps`, `unsuppressed_spec_gaps`, `timeout`, and `min_completion_rate`.

A run that would exit with `3` has `"evaluation": "incomplete"` in JSON. SARIF sets `executionSuccessful` to `false` for codes `1`, `3`, and `128+N`, with one tool notification per cause, and keeps it `true` when only gaps remain. If a signal arrives after the report has been generated, only the process exit code shows it.

## Install

### Prebuilt binaries (GitHub Releases)

Download the matching archive for `darwin-arm64`, `darwin-x64`, `linux-arm64`, `linux-x64`, or `win32-x64` from [GitHub Releases](https://github.com/t-k/targeted-mutation-fstar/releases).

### Nix Flake

```sh
nix run github:t-k/targeted-mutation-fstar -- --help
# or install to your profile:
nix profile install github:t-k/targeted-mutation-fstar
```

### Build from source (requires only a C11 compiler)

```sh
make build
make install PREFIX=/usr/local
```

## Verified F\* / Pulse Core & Lean 4 Cross-Proofs

Every core algorithm lives in `src/fstar/`, verifies with `fstar.exe --report_assumes error` (zero `admit`, zero `assume`), and extracts via KaRaMeL (`krml -minimal`) to zero-dependency C11 in `src/generated/Custard.{c,h}` with no shared mutable globals:

- `src/fstar/TmtPulseTypes.fst` — 18 mutation rules, verdict taxonomy, exit code precedence, involution & soundness lemmas.
- `src/fstar/TmtPulseInterval.fst` — $O(1)$ overflow-safe threshold synthesis and a proof that changing comparison strictness preserves an integer endpoint selection.
- `src/fstar/TmtPulseLexer.fst` — Pulse (`#lang-pulse`) bounds-proved, terminating byte scanner.
- `src/fstar/TmtPulseExtractor.fst` — Pulse (`#lang-pulse`) single-pass candidate extractor for `--mutators targeted` (12 rules) and `--mutators full` (18 rules).
- `src/fstar/TmtPulseCProbe.fst` — Pulse (`#lang-pulse`) C comparison scanner for Layer 2 KaRaMeL-extracted C instrumentation.
- `src/fstar/TmtPulseConfig.fst` — Pulse (`#lang-pulse`) tokenizer, exact grammar, and overflow-safe integer reader for the project configuration.
- `src/fstar/TmtPulseText.fst` — Pulse (`#lang-pulse`) JSON string decoder and UTF-8 codec, proved to accept exactly well-formed UTF-8 and to round-trip every scalar value except NUL.
- `src/fstar/TmtPulseRecord.fst` — Pulse (`#lang-pulse`) flat-object grammar and number check for checkpoint records.
- `proof/lean/TmtPulseProof.lean` — Lean 4 (`v4.36.0`, zero `sorry`) cross-prover verification of 2-stage `--admit_except` soundness, interval threshold synthesis, and chunked SIMD newline indexing.

## Usage

```sh
# Preview extracted mutation candidates without running F* (auto-formats text on TTY, json on pipe; also supports jsonl and markdown)
targeted-mutation-fstar list --format text fixtures/ThresholdDemo.fst
targeted-mutation-fstar list --format markdown fixtures/ThresholdDemo.fst
targeted-mutation-fstar list --format jsonl --skip-killed-from unit-report.json fixtures/ThresholdDemo.fst

# Emit a compact PR-ready Markdown report with collapsible <details> sections
targeted-mutation-fstar analyze --markdown-summary fixtures/ThresholdDemo.fst

# Inspect a single finding from a JSON or JSONL report (or pipe on stdin)
targeted-mutation-fstar explain tmt-ad3aea81ac00795a --from report.json
targeted-mutation-fstar analyze --format json fixtures/ThresholdDemo.fst | targeted-mutation-fstar explain fixtures/ThresholdDemo.fst:10:7

# List all 18 supported mutation rules
targeted-mutation-fstar --list-rules

# Layer 1: Compare weak (`is_adult_weak`) vs strong (`is_adult_strong`) specs in the bundled fixture
targeted-mutation-fstar analyze --z3rlimit 20 fixtures/ThresholdDemo.fst

# Focus on a specific function and skip literal-threshold noise (`--profile logic`)
targeted-mutation-fstar analyze --fn is_adult_weak --profile logic fixtures/ThresholdDemo.fst

# Re-verify reverse-dependent local modules when a mutant survives its own module
targeted-mutation-fstar analyze --check-dependents -I src/fstar src/fstar

# Run full mutation set (12 targeted + 6 conventional rules = 18 rules)
targeted-mutation-fstar analyze --mutators full -I src/fstar src/fstar/TmtPulseInterval.fst

# Diff-scoped PR analysis with baseline (preserving out-of-scope entries & reasons), file excludes, and CI gates
targeted-mutation-fstar analyze --since origin/main \
  --exclude 'fixtures/**' --exclude '*_Sample.fst' \
  --baseline tmt-baseline.json --write-baseline tmt-baseline.json \
  --checkpoint .tmt-checkpoint.jsonl --checkpoint-reset-on-mismatch \
  --fail-on-timeout --min-completion-rate 95 \
  --baseline-timeout 180 --kill-grace 5 --shard 0/4 src/fstar

# Resume an interrupted run from its checkpoint (only unevaluated mutants run), or emit a report without re-running F*
targeted-mutation-fstar analyze --checkpoint .tmt-checkpoint.jsonl --format json src/fstar
targeted-mutation-fstar analyze --checkpoint .tmt-checkpoint.jsonl --report-only --format json src/fstar
```

### Boolean right operands in full mode

`boolean-rhs-negate/v1` negates a simple application or comparison as a unit. For example, `b && U.gte x 1ul || c` becomes `b && not (U.gte x 1ul) || c` for the first candidate of this rule. The edit stops before the next top-level boolean connective. A single identifier or parenthesized operand separated by whitespace keeps the short operator edit.

The scanner recognizes a subset of F* syntax. The CLI prints a warning and skips this edit for unsupported syntax or when either edit string would exceed 63 bytes. Try enclosing the right operand in parentheses. When updating from 0.20.0, use `list --mutators full` to refresh affected IDs and exact replacement selectors.

### Choosing what to check

| Task | Options |
|---|---|
| Inspect the installation or preview candidates | `--version`, `--help`, `list` or its alias `--list` |
| Select tools and modules | `--fstar PATH` selects the verifier. Repeat `--include DIR` or `-I DIR` for module search paths. The CLI accepts `--krml PATH` for the KaRaMeL path. Use `KARAMEL_EXE` for `make verify-fstar`. |
| Limit the source and rules | Repeat `--fn NAME`, `--lines FILE:START-END`, `--only-rule RULE`, or `--exclude-rule RULE`. Use `--include-specs` to include proof regions. |
| Select the proof scope | `--proof-only` skips Layer 2. `--fast-fn` can skip the full module check after the enclosing binding passes when no dependents need checking. Omit it to check later lemmas in the same module. |
| Keep stored results current | Repeat `--checkpoint-input PATH` and `--checkpoint-env KEY` to include extra inputs in the checkpoint fingerprint. `--replace-baseline` replaces the entire baseline on `--write-baseline`, even for a filtered run. |

### Minimal CI Setup

Start by recording existing gaps in a baseline file once, then enforce zero new gaps on pull requests with a compact Markdown summary:

```sh
# 1. One-time baseline creation (commit tmt-baseline.json to your repo)
targeted-mutation-fstar analyze --no-fail-on-gaps --write-baseline tmt-baseline.json -I src/fstar src/fstar

# 2. Pull-request CI gate: compact Markdown summary + strict failure on new gaps
# (--since resolves merge-base with HEAD automatically for single revisions such as origin/main)
targeted-mutation-fstar analyze \
  --since origin/main \
  --baseline tmt-baseline.json \
  --markdown-summary \
  -I src/fstar src/fstar

# Optional: add --require-candidates on dedicated verification jobs where 0 candidates should fail CI.
# Structured baselines guard against stale IDs by verifying file, line, rule, original, replacement,
# enclosingFn, and normalized full-line sourceLineHash (preserving whitespace inside string literals).
```

### Suppressing Equivalent Mutants (`tmt:ignore`)

Place `// tmt:ignore` or `(* tmt:ignore ... *)` at the end of the target line or on the immediately preceding line. When multiple mutants share one line, narrow the directive by rule, 1-based column (`@col`), or replacement text (`:replacement`):

```fstar
let clamp (x: U32.t) : bool =
  // Suppress only the `18ul -> 17ul` mutation while keeping `18ul -> 19ul` and `gte -> gt` active:
  U32.gte x 18ul // tmt:ignore[int-literal-threshold:17ul] boundary 17 equivalent

let both (a b: int) : bool =
  a < 10 && b < 20 // tmt:ignore[infix-cmp-boundary@3] only the first `<` is equivalent
```

Unknown rule names, malformed brackets, or unused `tmt:ignore` directives (matching 0 candidates) emit a warning on `stderr` rather than silently leaving mutants unsuppressed. Pass `--audit-ignores` (config `auditIgnores`) to evaluate ignored candidates and warn when a `tmt:ignore` hides a mutation that F\* proofs or Layer 2 tests already kill (`ignoredKillable` in JSON/text output).

> **Tip for code formatters:** If an auto-formatter moves trailing `// tmt:ignore` comments onto an adjacent line, prefer an inline block comment `(* tmt:ignore[...] ... *)` on the same line or a preceding-line comment directly above the target expression.

### Timeouts, Graceful Shutdown, and Checkpoints

- **`--checkpoint FILE`** fingerprints the selected F* executable, local `.fst` and `.fsti` sources, `fstar.include` files and the external cache directory and its direct `.checked` files. The working directory is a flat search root. Target directories and includes from `-I` or `--fstar-args` are recursive. A root containing `fstar.include` contributes its direct modules and the listed subdirectories. Scans skip dot-prefixed entries. Local paths are relative to the working directory. Editing an unrelated sibling can invalidate reuse. Use the same verifier for `--retest` and `--report-only`. A checkpoint hit does not invoke it. A missing or unusable verifier prevents a mismatch reset. For wrappers, track the underlying binary and any extra inputs with `--checkpoint-input`.
- **Checkpoint writes** are flushed after each trial. One writer holds the file lock from the first append through the final input check. The writer checks the open file against the destination on every append. If the final scan detects changes, including during graceful interruption, it rolls back this run's suffix, skips baseline publication and exits with code 1 or the interrupt status. Avoid concurrent edits. A change undone before the final scan or a process killed before cleanup can escape detection.
- **Output paths** must be separate from inputs, including when redirecting stdout and stderr. If stderr aliases a protected file the command exits silently. Shell redirection with `>` can truncate files before the program starts. Baseline input and output may share a path. Each baseline save holds a lock from the destination read through atomic replacement. The `.lock` suffix is reserved for baseline locks on checkpoint and baseline output paths. Leave these files in place while writers may be active. An external rename or link change after the final check can still change which directory entry is replaced. On POSIX baseline replacement preserves existing permissions and applies the process umask to 0666 for new files.
- **`--check-dependents`** verifies downstream modules without mutations before the trials, including when a prebuilt cache is supplied. All requested local modules must have dependency rules. A missing rule, a graph limit or a nested module whose parent is not a search root stops this check. Pass the module directory with `-I` for flat module names. The target baseline and trials inherit the invocation directory. Downstream comparisons run from isolated copies of the modules and interfaces with private writable caches. Without `--check-dependents`, a graph limit triggers a warning and verification in input order.
- **Verifier failures** include solver termination reported by F* diagnostics or query statistics. An affected trial reports `infraError`, exits with status 3 and is excluded from checkpoint reuse. On POSIX the parent tracks the command group of each worker and stops surviving members before reusing the slot if the worker dies.
- **Layer 2 failures** from SIGKILL (including shell status 137) or launch errors (126, 127 or Windows status 9009) produce `infraError` and exit 3 during trials. These results are excluded from checkpoint and prior-report reuse. Assertion aborts still count as test failures. This includes `timeout -s KILL` returning 137. An interrupt observed before the hook is forked suppresses `--after-failed-trial`.
- **`--cache-dir DIR`** reuses a prebuilt F* baseline. When proof trials remain, the directory must contain at least one readable, nonempty regular file ending in `.checked` directly inside it. Dot-prefixed entries are ignored. This check does not verify freshness or module coverage. If the cache is empty, analysis stops with exit code 1. Omit `--cache-dir` to build and time the baseline, or supply a populated cache. Reuse skips the target baseline build and its timing. With `--check-dependents`, downstream baseline timings still contribute to automatic timeout scaling. Unless you pass `--quiet`, stderr shows the effective timeout for each F* invocation (default 30 seconds). For slow modules, set it explicitly, for example `--timeout 120`.
- **`--timeout SEC`** (config `timeout`): Per-trial timeout in seconds (default: auto `>= 30s` / `2x` baseline for Layer 1, `2x` for Layer 2). When `--timeout` or config `timeout` is explicitly specified, both Layer 1 and Layer 2 `--test-cmd` honor that exact limit directly without doubling. Layer 2 `--test-cmd` timeouts are tagged with `testTimedOut: true` (summarized as `testTimeout` in JSON, `test_timeout` in text, and `Test timeout` in Markdown) to distinguish them from Layer 1 F\* SMT timeouts; pass **`--test-timeout-as-killed`** (config `testTimeoutAsKilled`) to classify Layer 2 timeouts (where F\* already accepted the mutant) as test-killed `SPEC GAP` rather than `TIMEOUT` while keeping Layer 1 F\* timeouts as `TIMEOUT`.
- **`--z3rlimit N`** (config `z3rlimit`): Z3 resource limit for baseline verification and mutant trials (default 20). An explicit `--z3rlimit` in `--fstar-args` takes precedence.
- **`--verbose`**: Reports the name, position, and elapsed time of each module verified while building the baseline, including dependencies. Progress goes to stderr. `--quiet` suppresses it.
- **`--baseline-timeout SEC`** (config `baselineTimeout`): Controls the timeout for baseline `.checked` builds and `--check-dependents` dependency graph construction (default `6x --timeout`), as well as baseline `--test-cmd` and `--c-test-cmd` operand-trace pre-checks (default `2x --timeout`). When baseline verification fails or times out, per-module timings are printed on `stderr` and `--format json` emits a valid JSON report with `"evaluation": "baseline-failed"`, `"baselineStage"`, `"baselineError"`, and `"baselineTimings"` instead of 0-byte output (still exiting `1`).
- **`--kill-grace SEC`** (config `killGrace`, POSIX): Sends `SIGTERM` to the child process group on timeout and waits up to `SEC` seconds before escalating to `SIGKILL`. JSON `summary` always includes `"graceExited"` (exited cleanly during `--kill-grace`) and `"graceEscalated"` (required `SIGKILL`), even when `0`, alongside `grace_exited` / `forced_kill` in text summaries. Timeout `detail` messages include the stage breakdown (`stage 1: --admit_except`, `stage 2: full module`, `stage 3: --check-dependents`, or Layer 2 `setup` vs `exec` timing).
- **`--after-abnormal-exit CMD`** (config `afterAbnormalExit`): Optional cleanup hook invoked whenever a trial or baseline times out or terminates by signal/crash, with `TMT_MUTANT_ID` and `TMT_ABNORMAL_REASON` (`timeout` or `signal`) set in the environment. Note that this hook runs *during* the `targeted-mutation-fstar` session while the parent process is still alive, so container/session labels derived from the parent process (such as testcontainers' `org.testcontainers.sessionId`) will still appear active mid-run — label or clean up resources per trial/child PID instead.
- **`--after-failed-trial CMD`** (config `afterFailedTrial`): Optional reset hook invoked after a Layer 2 `--test-cmd` trial (or baseline pre-check) exits non-zero, times out, or crashes, with `TMT_MUTANT_ID` and `TMT_TRIAL_OUTCOME` (`failed`, `timeout`, or `signal`) set in the environment. Automatically serializes execution to 1 worker so reset hooks never race with concurrent Layer 2 trials. Useful for resetting external state (databases, temp fixtures) left behind by a failed mutation trial.
- **`--skip-killed-from FILE`** (repeatable, config `skipKilledFrom`): Skips re-evaluating mutants that were already killed in a prior JSON report (`proof_killed`, or `spec_gap` with `testRan: true` and `testFailed: true`) when the prior report's `fileHash` matches the current file content, carrying them forward with `"evidence": "prior-report"` and counting them in `summary.skippedFromPriorReport`. Ideal for two-stage workflows where fast unit/proof checks kill most mutants before running slower integration or E2E suites. Note that skipping unit-killed mutants answers *"is this mutant caught by at least one layer?"*, not *"does the slower layer catch it independently?"* — pass **`--sample-prior-killed N`** (config `samplePriorKilled`) to deterministically re-run `N` prior-killed mutants (bypassing both prior-report skipping and checkpoint reuse) for independent sampling. Current `tmt:ignore` directives always take precedence over prior reports, and if all selected mutants are resolved via prior reports or checkpoints, baseline builds/pre-checks are skipped (`baselineSkipped: true`, `baselineSkipReason`) and reported clearly in text, Markdown, and JSON summaries.
- **Interrupted runs (`SIGINT` / `SIGTERM`)**: On POSIX, interrupting `analyze` during baseline or trial execution stops active workers, cleans up temporary scratch directories, preserves any already-completed/prior-report/checkpointed verdicts, and emits a valid partial report (`"evaluation": "incomplete"`, `"incomplete": true`, `"unevaluated": N` in JSON). Checkpoints (`--checkpoint`) are flushed to disk after every single trial, so re-running with the same `--checkpoint` file evaluates only the remaining mutants, or pass `--checkpoint FILE --report-only` to regenerate a report from completed entries without invoking F\*. A damaged checkpoint record, such as a line cut off by a crash, a repeated key, or a value of the wrong type, is reported and its mutant counts as unevaluated. If the checkpoint cannot be read, reset, or written, the run finishes and exits with code `1`. This includes a checkpoint path that exists but is not a regular file. A `--baseline` path that exists but is not a readable regular file stops the run before the trials with exit code `1`; an absent file counts as an empty baseline. Note: if you invoke `targeted-mutation-fstar` through a wrapper or shim (such as `nix run` or a shell launcher) under `timeout -s TERM`, the wrapper may exit before the underlying binary finishes flushing its partial report — invoke the binary directly or wait for the output file to close.
- **Working-tree drift detection & `--clean-created`** (config `cleanCreated`): `analyze` snapshots the working tree before running baselines/trials (skipping `.git`, `.worktree`, `.claude`, `build`, `docs.local`, `node_modules`, `target`, the active scratch directory, `--checkpoint`, `--write-baseline`, and redirected `stdout`/`stderr` files) and reconciles it on exit (normal completion, baseline failures, and POSIX `SIGINT`/`SIGTERM` interrupts). If tests or external tools create or modify working-tree files (such as property-based test `.fail` artifacts from `--test-cmd` using `$TMT_MUTANT_FILE` or `--c-test-cmd`), `targeted-mutation-fstar` emits a warning on `stderr` and records `workingTreeChanged` (remaining count after any cleanup) and `workingTreeFiles` (up to 20 sample paths) in JSON reports. Pass `--clean-created` (or `"cleanCreated": true` in config) to automatically remove newly created files and empty newly created parent directories on exit (`workingTreeCleaned` in JSON) whenever both snapshots are complete, while never deleting modified or renamed pre-existing files. (Detection tracks newly created files, file/directory type replacements, and size/mtime changes; deletions of pre-existing files or same-size/same-mtime edits are not reported.)

#### Common Baseline Failure Causes

- **Missing include paths (`-I DIR`)**: F\* cannot locate sibling `.fst` modules or Pulse/KaRaMeL headers during baseline `.checked` builds or `--dep full`. Pass `-I` (or `include` in `targeted-mutation-fstar.json`).
- **Insufficient baseline timeout (`--baseline-timeout SEC`)**: Large modules, first-time `.checked` builds, or slow `--test-cmd` / `--c-test-cmd` pre-checks may exceed the default baseline timeout. Increase `--baseline-timeout` (or pass `--cache-dir` to reuse prebuilt `.checked` files).
- **Non-idempotent or pre-failing Layer 2 tests**: `--test-cmd` must exit `0` on unmodified source. Ensure tests do not depend on dirty external state (or configure `--after-failed-trial CMD`) and verify that `--test-cmd` works inside an isolated workspace copy when not using `$TMT_MUTANT_FILE`.

### Layer 2 Quick Start (Extracted C + Operand Trace + CI Gate)

For mutants that survive F\*'s proof (`SPEC GAP`), attach a Layer 2 test command (`--test-cmd`) and optional C operand tracing (`--c-file` + `--c-test-cmd`) to pinpoint missing boundary inputs (`INPUT GAP`) or missing assertions (`ASSERTION GAP`).

A `SPEC GAP` whose `--test-cmd` failed was still killed — by the tests rather than by the proof — so the specification is weak but the mutant does not survive. Such results carry `testRan: true` and `testFailed: true`, their `detail` ends with `; --test-cmd failed (killed)` (or `; --test-cmd timed out (killed)` under `--test-timeout-as-killed`), and the summaries break them out of the `SPEC GAP` total: `specGapKilledByTest` in JSON (always present), `spec_gap_killed_by_test` in text and `Spec gap (killed by --test-cmd)` in Markdown (shown whenever Layer 2 ran). Mutants the tests let through get `; --test-cmd passed` appended to `detail`. The remaining `specGap - specGapKilledByTest` results are the ones no layer killed.

Example:

```sh
# 1. Create a minimal C test harness instrumented with tmt_c_probe.h
cat > /tmp/test_threshold.c <<'EOF'
#include <stdbool.h>
#include <stdint.h>
#include "tmt_c_probe.h"

static bool is_adult(uint32_t age) {
  return tmt_probe_cmp_loc(0, "fixtures/ThresholdDemo.fst", 10, 4, (int64_t)age, 18);
}

int main(void) {
  if (is_adult(10) != false) return 1;
  if (is_adult(20) != true) return 1;
  return 0;
}
EOF
# On POSIX, define -D_POSIX_C_SOURCE=200809L (or -std=gnu11) to also flush traces on terminating signals:
cc -std=c11 -D_POSIX_C_SOURCE=200809L -O2 -Isrc/runtime /tmp/test_threshold.c -o /tmp/test_threshold

# 2. Run Layer 1 + Layer 2 with SARIF output and CI gate
#    - --test-cmd runs in an isolated copy of the workspace (or receives $TMT_MUTANT_FILE)
#    - --c-file / --c-test-cmd runs the instrumented binary with $TMT_TRACE_OUT to collect operand extrema
targeted-mutation-fstar analyze --fn is_adult_weak \
  --test-cmd 'true' \
  --c-file /tmp/test_threshold.c \
  --c-test-cmd '/tmp/test_threshold' \
  --checkpoint /tmp/.tmt-checkpoint.jsonl \
  --format sarif fixtures/ThresholdDemo.fst

# 3. After strengthening your C test (e.g. adding is_adult(18) == true), re-run only Layer 2 while reusing Layer 1 proof verdicts:
targeted-mutation-fstar analyze --fn is_adult_weak \
  --test-cmd 'true' \
  --c-file /tmp/test_threshold.c \
  --c-test-cmd '/tmp/test_threshold' \
  --checkpoint /tmp/.tmt-checkpoint.jsonl --retest \
  fixtures/ThresholdDemo.fst
```

> **Note on output formats:** `analyze` supports `text`, `json`, `jsonl`, `sarif`, and `markdown`. `list` supports `text`, `json`, `jsonl`, and `markdown` (passing `--format sarif` to `list` exits with code `1`). `explain` supports `text`, `json`, and `markdown`. Pass `--verbose` to show baseline-suppressed findings and individual `UNREACHED` entries in text/markdown output.

Project defaults can be stored in `targeted-mutation-fstar.json` at the repository root (`fstar`, `krml`, `include`, `exclude`, `fstarArgs`, `z3rlimit`, `timeout`, `baselineTimeout`, `killGrace`, `concurrency`, `testCmd`, `testMode`, `testTimeoutAsKilled`, `afterAbnormalExit`, `afterFailedTrial`, `cFile`, `cTestCmd`, `baseline`, `proofOnly`, `auditIgnores`, `cleanCreated`, `markdownSummary`, `samplePriorKilled`, `checkDependents`, `failOnGaps`, `failOnSpecGaps`, `failOnTimeout`, `minCompletionRate`, `requireCandidates`, `retest`, `replaceBaseline`, `checkpointInputs`, `checkpointEnv`, `checkpointResetOnMismatch`, `skipKilledFrom`). Pass `--no-config` to ignore the project config file for a single invocation. If `targeted-mutation-fstar.json` does not exist, `targeted-mutation-pulse.json` is read. If it exists but is a directory, a dangling link, or unreadable, the run stops with exit code `1`.

The file must be one JSON object of at most 1 MiB. Malformed JSON, an unknown or repeated key, a wrong type, an out-of-range number, an empty list entry, or a value that is too long stops the run with exit code `1`, also with `--quiet`. The message names the key and line but not the value. Strings must be valid UTF-8, and `\uD83D\uDE00` style surrogate pairs are decoded. Unpaired surrogates and `\u0000` are rejected. A leading byte order mark is skipped. Keys that take a list also accept one string. `fstarArgs` is a single string. Integer ranges: `z3rlimit` 0..4294967295, `timeout` 0..86400 (0 disables it), `baselineTimeout` 1..86400, `killGrace` 0..3600, `concurrency` 1..4294967295, `samplePriorKilled` 0..1000000, `minCompletionRate` 0..100. On the command line, `--timeout`, `--z3rlimit`, `-j`/`--concurrency`, and `--shard I/N` accept only decimal integers in the same ranges (`-j 0` means 1). At most 32 include directories can be given, counting the project configuration.

**Layer 2 workspace selection.** `--test-mode auto` (default) selects `mutant-file` if the command text mentions `TMT_MUTANT_FILE` and `isolated` otherwise. Use `--test-mode isolated` to run the command in a workspace copy with the mutation at its original relative path. Use `--test-mode mutant-file` to run from the original workspace and supply a scratch copy of the source. Both modes provide `TMT_MUTANT_FILE` (absolute path to the prepared source) and `TMT_MUTANT_REL` (source path relative to the original workspace, or absolute for out-of-workspace files in `mutant-file` mode). The unmodified baseline receives the same variables. The selected mode is printed to stderr unless `--quiet` is set. `--c-test-cmd` runs from the original workspace.

Use `--sanity-check-test-cmd` when the Layer 2 command should reject syntactically invalid input. After the unmodified baseline succeeds, it receives an invalid copy of the source of the first scheduled Layer 2 trial and must exit nonzero normally. A command that accepts that copy, crashes, or times out stops the analysis before trials. A configured `--after-failed-trial` runs after the expected rejection with `TMT_MUTANT_ID=sanity-check-test-cmd`. Run Layer 2 tests against isolated or local services and make repeated runs safe when tests update persistent state.

**Parallel workers.** Use `-j2`, `-j 2`, or `--concurrency 2` for two workers.

### Endpoint hints

In [MaxStrideDemo.fst](fixtures/MaxStrideDemo.fst), the expression `if wide >= narrow then wide else narrow` returns the same value after replacing `>=` with `>`. The branch changes only when the two inputs are equal. Try it from the source checkout with F\* installed.

```sh
tmfstar analyze --no-config --proof-only --mutators full --fn largest_stride --format json fixtures/MaxStrideDemo.fst
```

The boundary mutant carries `"equivalenceHint":"equal endpoints give the same value in both branches"`. The `<` mutant fails the lemma and receives `proof_killed`. The hint leaves the boundary mutant visible as `spec_gap`, so the run still exits with code 2. After checking equivalence, use a [rule-scoped ignore](#suppressing-equivalent-mutants-tmtignore) to suppress only the boundary change.

The matcher recognizes plain `<`, `<=`, `>`, and `>=` when the two branches return the two compared identifiers in either order. The `if` starts a line or the body of a `let` binding on the same line. After the final identifier and optional line comments, the matcher expects the end of the file or a new `let` declaration starting in column one, including forms such as `private let`. A call, a third identifier, or an expression such as `else narrow + 1` falls outside this pattern. The F\* proof assumes standard integer comparisons. The source matcher checks tokens and cannot resolve redefined operators. No flag is required.

Standalone `if U.lt a b then a else b` with `module U = FStar.UInt64` and nested Boolean selectors returning either endpoint also qualify. JSON and JSONL candidate lists include hints before verification. Analysis reports show them in text, Markdown, JSON, and JSONL only for unsuppressed surviving candidates.

### PAL runtime-equivalence hints

Pass `--pal-equivalence` when analyzing unmodified PAL-generated Pulse. Surviving mutants can carry a `palEquivalenceHint` of `ghost-call` (known Palow `array_offset_fits` call), `zero-product` (a size literal multiplied by an unchanged zero), `min-max-boundary` (recognized UInt64 comparison whose equal-value branches use the same cleanup and local value), `clamped-add-boundary` (the equal-value boundary of UInt64 clamping), `unit-product` (changing `1sz` times `1sz` to division), or `clamped-subtract-boundary` (a SizeT clamp whose upper limit minus the offset equals the constant arm). The JSON summary field `palEquivalenceHints` reports the count when positive. Hints are for triage and preserve normal verdicts and gap gates.

### Reviewing an existing report without running F\* again

Run `tmfstar list --no-config --pal-equivalence --format json FILE > candidates.json` on the original sources with the same paths and selection options. JSON and JSONL lists include candidate hints before proof filtering. Match both the finding ID and the file hash to avoid applying a hint to changed source. For example, to display annotated gaps from a JSON report with jq, run

```sh
jq --slurpfile current candidates.json '
  INDEX($current[0].candidates[]; .id) as $index
  | .results[] | select(.verdict == "spec_gap" and .suppressed != true)
  | .fileHash as $hash | $index[.id] | select(.fileHash == $hash and (.palEquivalenceHint or .equivalenceHint))
' results.json
```

### Integer literals

Full mode also covers unsuffixed nonnegative decimal literals in executable expressions and match patterns with `int-literal-threshold/v1` (neighboring values within the 63-byte source and replacement limits) and `int-literal-zero/v1`. The `logic` profile excludes literal rules.

## Development & Verification

```sh
make build && make test
FSTAR_EXE=/path/to/fstar.exe KARAMEL_EXE=/path/to/krml make verify-fstar
make verify-lean
make verify-tla
```

`make verify-tla` checks the TLA+ models in `verification/tla` with TLC. Each `*.negative-*.cfg` breaks the design on purpose and must be caught. Set `TLA2TOOLS` to the command that runs TLC if `tla2tools` is not on `PATH`, for example `TLA2TOOLS="java -jar /path/to/tla2tools.jar"`.

Run `make check-proved-c` to check handwritten C definitions under `src/` against the pre-0.20 inventory in `verification/unproved-c-legacy.txt`. The core test build and `make verify-fstar` run this check. Host exceptions in `verification/unproved-c.tsv` must name a reason and an alternative test. The inventory tracks names by file. It does not verify function bodies. The core test build and `make verify-fstar` also run `scripts/check-toolchain-lock.sh` to compare the pinned CI release, KaRaMeL revision and recorded SHA-256 hashes in `verification/toolchain.lock`. Review and update these hashes after a deliberate change to the extraction. The verification script separately checks `src/generated/Custard.c` and `Custard.h` against a fresh extraction.

With a built [PulseEquiv](https://github.com/t-k/pulse-equiv) checkout, run `make verify-simd PULSE_EQUIV=../pulse-equiv`. Checked mode compares the host target’s newline search and two-entry line index against a scalar reference for every 16-byte block, including simultaneous matches. This optional check covers offset zero and one block only. Keep running `make test` for longer inputs and token scanning.

## License

[Apache-2.0](LICENSE).
