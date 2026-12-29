# Changelog

All notable changes to `targeted-mutation-fstar` are documented in this file.

## [0.23.0] - 2026-12-29

### Changed

- **Checkpoint soundness, speed & output collision protection**:
  - Indexed checkpoint/prior-report lookups and removed redundant per-append input re-stats (10,000 appends over 1,000 inputs: 310.10s → 0.75s).
  - Recursive input fingerprinting across `--include` directories and `fstar.include` (ignoring `ENOENT`/`ENOTDIR` entries like F* while recording missing entries so later creation invalidates checkpoints). Refuses `--checkpoint-reset-on-mismatch` if F* cannot be resolved. Detects mid-run input changes (including on interrupt), rolls back tainted records, and blocks baseline publish.
  - F*-proved output collision policy (`TmtPulseTypes.fst`) protecting target `.fst` files, `--checkpoint-input`, `--skip-killed-from`, `--baseline`, `<baseline>.lock`, `stdout`, and `stderr` (exiting silently without writing diagnostics when `stderr` aliases a protected file).
  - Serialized concurrent `--write-baseline` read-merge-rename updates via per-target lock files.
- **Dependency graph & Stage 3 (`--check-dependents`) soundness**:
  - Shared `--fstar-args` include directories and unified execution context (cwd, `.fsti` staging, cache inheritance) between baseline and mutant trials; rejects incomplete `--dep full` graphs and resolves symlink aliases to real module names.
- **SIGKILL / Z3 OOM & worker process-group cleanup**:
  - Classifies Layer 2 `SIGKILL` / exit `137` / `126` / `127` / `9009`, dependency-scan exit `137`, and F* child Z3 OOM/SIGKILL diagnostics as `infraError` (never `proof_killed`, never cached). Extracts F*'s actual `* Error` line for `detail` instead of Z3 startup logs.
  - Added `FD_CLOEXEC` to worker result pipes and parent PGID tracking so orphaned F*/test process groups are cleaned up even if a worker is `SIGKILL`ed.

### Verification

- Added F*-proved output-collision & diagnostic kernels, TLA+ models (`BaselinePublish`, `WorkerInterrupt`, `CheckpointDrift`, `IncludeFingerprint`; 23 configs including negative), PICT suites (28 tables), and `scripts/check-toolchain-lock.sh`.

## [0.22.0] - 2026-12-24

### Changed

- **Breaking:** `analyze` exits with code 2 when unsuppressed gaps remain, without `--fail-on-gaps`. Pass the new `--no-fail-on-gaps` or set `"failOnGaps": false` to keep exit code 0, for example when recording a first baseline.
- **Breaking:** Incomplete runs exit with code 3. This covers verifier crashes and other trials that could not be evaluated (previously 1), `--fail-on-timeout` and `--min-completion-rate` failures (previously 2), and `--report-only` with missing checkpoint entries (previously 0). Precedence is 128+signal, 1, 3, 2, 0.
- **Breaking:** The project configuration is validated strictly. Malformed JSON, unknown or repeated keys, wrong types, out-of-range numbers, empty list entries, and values or lists that exceed their limits stop the run with exit code 1. Previously they were ignored, truncated, or replaced with defaults.
- **Breaking:** `--timeout`, `--z3rlimit`, `-j`, `--concurrency`, and `--shard` reject anything but a decimal integer in range with exit code 1. Previously `--timeout abc` meant 0 and disabled the timeout. More than 32 include directories are also an error instead of being dropped.
- **Breaking:** A checkpoint that cannot be read, reset, or written makes the run exit with code 1 after it finishes. Previously failures were only printed or ignored. Only an absent file starts a new checkpoint. A directory, FIFO, device, dangling link, or inaccessible path is an error and is never opened.
- **Breaking:** A `--baseline` path that exists but is not a readable regular file stops the run with exit code 1 and `baseline_read_failed`. Previously a directory, FIFO, dangling link, or inaccessible path was silently treated as an absent baseline. An absent file is still accepted.
- **Breaking:** More than 1024 target arguments are an error instead of being dropped.
- Trials that failed because of an infrastructure error are no longer counted as timeouts. They appear as `summary.infraError` in JSON and as `infra_error` in text and Markdown summaries.
- `gate.reasons` lists every failing condition and adds `unevaluated`, `baseline_read_failed`, `baseline_write_failed`, `checkpoint_read_failed`, and `checkpoint_write_failed`.
- Runs that fail `--fail-on-timeout` or `--min-completion-rate` report `"evaluation": "incomplete"`.

### Removed

- `--undo-changes` never had an effect. It is now rejected with exit code 1.

### Fixed

- JSON escapes in configuration strings are decoded, including surrogate pairs. Unpaired surrogates and invalid UTF-8 are rejected, and a leading byte order mark is skipped.
- A configuration path that is a directory, a dangling link, or unreadable is an error and no longer falls back to `targeted-mutation-pulse.json`.
- Damaged checkpoint records (cut off, malformed numbers or strings, repeated keys, missing context, wrong types, unknown `verdictCode`) are reported and evaluated again instead of being accepted. Records with spaces between JSON tokens keep their values. `--checkpoint-reset-on-mismatch` applies the same checks to whole lines. A record appended after a cut-off line starts on its own line.
- On Windows, a Ctrl-Z byte in a checkpoint no longer hides the records after it.
- `--checkpoint-reset-on-mismatch` creates its temporary file exclusively under an unused name and does not widen the permissions of the checkpoint. Previously it overwrote `<checkpoint>.tmp`, or waited forever if that was a FIFO.
- SARIF sets `executionSuccessful` to `false` and names each cause when a baseline or checkpoint file cannot be read or written, or when a completion gate fails.
- An unreadable `--baseline` file produces a JSON, Markdown, or SARIF report instead of empty output.
- A signal during a failed baseline, its hook, or any cleanup is reflected in the exit code (128+N) instead of 1.
- `scripts/verify-fstar.sh` and `scripts/verify-tla.sh` stop the tools they started and remove their scratch directory when they are interrupted.
- `--help`, `--version`, and `--list-rules` work when the project configuration is broken.
- CI runs the CLI and Layer 2 suites with real F* and re-verifies the F* and Pulse core on Linux and macOS. It also checks the TLA+ models (`make verify-tla`).

## [0.21.0] - 2026-12-20

### Fixed

- In full mode, `boolean-rhs-negate/v1` now produces `b && not (U.gte x 1ul)` and `b || not (x >= 1)`. Previously, applying `not` to just the function or the first operand could cause a type error that counted as a proof kill.

### Changed

- Compound right operands now appear in the edit text. Re-list candidates and refresh affected baseline IDs and replacement selectors. The CLI warns and skips ambiguous or oversized edits. Parenthesize the right operand to make its scope explicit.

## [0.20.0] - 2026-12-20

### Added

- Infix min and max selectors such as `if wide >= narrow then wide else narrow` now carry an `equivalenceHint` for strictness changes. Both branches must return the compared identifiers in either order. The separate comparison negation stays visible without the hint. Verdicts, counts, and exit gates are unchanged.
- `make verify-simd` optionally checks the newline search and line index against a scalar reference for a single 16-byte block using PulseEquiv.
- `make check-proved-c` detects additions to the handwritten C function inventory under `src/`. The core test build and F* verification run the check.

### Fixed

- Linux builds with musl now expose the declaration of `realpath` under strict C11.
- The Nix package version matches the CLI version again.

## [0.19.0] - 2026-12-13

### Added

- Use `-j2` as shorthand for `-j 2`.
- Recognized F* UInt64 endpoint selectors now explain why a strictness change can be equivalent. PAL hints also cover constant one times one changed to division and matching SizeT subtraction clamps. Verdicts and exit gates are unchanged.
- JSON and JSONL candidate lists include file hashes and available hints for matching against existing reports without repeating verification.

## [0.18.0] - 2026-12-13

### Added

- Full mutation mode now generates threshold and zero replacements for unsuffixed decimal literals in executable expressions and integer match patterns. Use `--profile logic` to exclude literal mutations.
- Layer 2 supports `--test-mode auto|isolated|mutant-file` (`testMode` in JSON config). Both modes expose `TMT_MUTANT_FILE` and `TMT_MUTANT_REL` to the baseline and mutant tests. The optional `--sanity-check-test-cmd` verifies that the command rejects deliberately malformed source before running trials.
- `--pal-equivalence` reports runtime-equivalence candidates for recognized PAL ghost calls, multiplication by an unchanged zero stride, and UInt64 min/max or clamped-add boundaries. JSON and JSONL expose `palEquivalenceHint`. Text, Markdown, and JSON report an aggregate count. These advisories leave proof and test verdicts and gap gates intact.
- `--verbose` reports each F* baseline module before verification and prints its duration and status afterward, including dependencies.

### Fixed

- F* baseline cache construction honors `z3rlimit` from config or CLI, with an explicit `--z3rlimit` in `fstarArgs` taking precedence.
- `--fast-fn` selects the declared name in Pulse `fn rec` functions, so the proof checks the mutated function.

## [0.17.0] - 2026-12-12

### Changed

- When F* proof trials remain, `--cache-dir` now exits with code 1 if the directory has no readable, nonempty `.checked` file at its top level. Previously an empty directory silently skipped baseline verification and timing. Remove `--cache-dir` to build and measure the baseline, or provide a populated cache.
- Cache reuse now reports the skipped F* baseline and timeout auto-scaling on stderr along with the effective timeout (30 seconds by default). Use `--timeout` to adjust it or `--quiet` to hide the notice.

## [0.16.0] - 2026-12-10

### Added

- **`SPEC GAP` results killed by `--test-cmd` are visible in summaries and `detail`**: A `spec_gap` whose Layer 2 test failed (`testRan: true`, `testFailed: true`) was killed by the tests, but the summaries only showed the `specGap` total, so a run could read as "N specification holes" when every one of them was test-killed. The JSON `summary` now always includes `specGapKilledByTest`; the text summary adds `N spec_gap_killed_by_test` right after `spec_gap`, and the Markdown summary adds a `Spec gap (killed by --test-cmd)` row after `Spec gap`, both whenever Layer 2 ran (or the count is non-zero). Each counts over the same results as that format's `spec_gap` total. When Layer 2 runs, the trial `detail` now ends with `; --test-cmd failed (killed)`, `; --test-cmd timed out (killed)` (under `--test-timeout-as-killed`), or `; --test-cmd passed`. The verdict name `spec_gap` and the `testRan` / `testFailed` fields are unchanged, so `--skip-killed-from`, checkpoints, baselines, `--fail-on-spec-gaps`, and existing JSON consumers keep working; scripts that matched the exact text summary line `N spec_gap | N input_gap` need to allow the new field in between.

## [0.15.1] - 2026-12-05

### Fixed

- **Root-only output directory exclusion across discovery, Layer 2 copies, checkpoint hashing, and drift detection**: `build`, `docs.local`, and `target` are now skipped only directly under the workspace root (with case-insensitive matching on Windows), rather than by directory name at arbitrary depth. Nested source or data directories such as `src/build/Logic.fst` are no longer silently omitted from analysis, isolated Layer 2 copies, checkpoint input hashing, or working-tree drift checks.
- **Checkpoint fingerprinting for dot fixture directories and tool versions**: Workspace test-input hashing now skips only known VCS/editor/tool-state directories (`.git`, `.worktree`, `.claude`, `.vscode`, `.idea`, `.cache`, `.lake`, `.tmt`, `node_modules`, etc.) so edits under fixture directories like `.fixtures/expected.txt` invalidate checkpoints. Checkpoint context fingerprints now also incorporate `TMT_VERSION` (`v7p`), invalidating stale checkpoints across tool upgrades.
- **Literal existing-path handling for `--exclude`**: When an `--exclude` argument containing path separators or glob metacharacters (`*`, `?`) resolves to an existing file or directory on disk, it is matched literally using OS-appropriate path semantics (preserving `\` in POSIX filenames and case-insensitive matching on Windows) rather than expanding wildcards into neighboring files such as `Case1.fst`. Bare filenames without separators or globs preserve basename matching.
- **Safe worker slot retirement and prompt interrupt handling during long `--kill-grace` waits**: In parallel POSIX runs, a worker reaped by `waitpid` is now always retired before interrupt cleanup can signal its process group, and cleanup re-checks `waitpid(..., WNOHANG)` before sending `SIGTERM`. Additionally, `terminate_pgroup_graceful` now monitors `g_tmt_interrupted` during timeout grace loops and clamps remaining grace to at most 2 seconds on `SIGINT`/`SIGTERM`, emitting partial reports promptly even with large `--kill-grace` values.
- **POSIX signal-safe C probe flushing and sound partial-trace handling**: `tmt_c_probe.h` now installs non-destructive `sigaction` handlers (when `TMT_TRACE_OUT` is set and compiled with POSIX feature macros such as `-D_POSIX_C_SOURCE=200809L` or `-std=gnu11`) using non-blocking `atomic_flag` try-lock snapshots across all linked translation units, emitting an explicit `#PARTIAL` marker before re-raising the original terminating signal. The collector discards truncated lines, checks `ferror`, marks incomplete/partial traces consistently, suppresses checkpoint persistence, and records confirmed reachability without misclassifying incomplete runs as `UNREACHED`, `INPUT GAP`, or `ASSERTION GAP`.
- **Automatic `merge-base` resolution for single-revision `--since`**: `--since <rev>` now resolves `git merge-base <rev> HEAD` for single revisions (such as `--since origin/main` in PR CI) so changes also made on the base branch are not dropped, while failing explicitly with an actionable diagnostic when no merge-base exists (e.g. shallow clones or unrelated histories). Explicit revision ranges (`A..B`, `A...B`) continue to pass through directly.
- **Lean 4 proof verification gate in Release workflow**: `.github/workflows/release.yml` now runs the `verify-lean` job alongside packaging and requires both `package` and `verify-lean` before publishing a GitHub Release.

## [0.15.0] - 2026-12-05

### Added

- **Initial ETA display at evaluation start**: When `-q`/`--quiet` is not set and at least one trial is scheduled with measured baseline timings, `targeted-mutation-fstar` now prints an initial estimated duration on `stderr` (`(est. ~<ETA>)` for F\*-only or `--retest` Layer 2-only runs, and `(est. ~<min>..<max>)` when Layer 2 `--test-cmd` is combined with F\* proof trials). The estimate uses per-file F\* baseline durations, worker concurrency clamping, batch ceiling rounding, and single-trial makespan lower bounds, and is omitted when baselines are skipped (`--cache-dir`) or 0 trials remain.

### Fixed

- **Stricter unmatched target and `--lines` range diagnostics**: Mixed target lists containing empty directories or `.fsti`-only directories now emit a `warning: target '...' skipped` diagnostic instead of silently skipping them. Explicit `--lines` validation now checks `end_line` as well as `start_line`, corrects line counts for trailing newlines and empty files (0 lines), validates against the shortest matched file when multiple files share a basename, rejects overlong paths (`>= TMT_MAX_PATH`) without silent truncation, anchors leading `./` filters to the current working directory, and preserves literal `\` characters in POSIX filenames.

## [0.14.0] - 2026-12-02

### Added

- **Expanded checkpoint fixture hashing & `--checkpoint-env KEY` (config `checkpointEnv`)**: Layer 2 workspace checkpoint fingerprints now hash common external test fixture/data extensions (`.txt`, `.csv`, `.tsv`, `.yaml`, `.yml`, `.toml`, `.xml`, `.sql`, `.dat`, `.in`, `.out`, `.expected`, `.golden`) using fixed-width length-prefixed per-file digests (preventing NUL-byte framing collisions and RSS spikes). `--checkpoint-env KEY` (repeatable; config `checkpointEnv` with full JSON string/Unicode unescaping) hashes behavior-relevant environment variables into both Layer 1 (`proofCtx`) and Layer 2 (`ctx`) fingerprints without storing plaintext values, while rejecting invalid `KEY=VALUE` inputs without leaking secret values to `stderr`. `--checkpoint-input PATH` now distinguishes missing, empty, and unreadable/non-regular paths (failing closed on directories or I/O errors using `O_NONBLOCK` + `fstat` on POSIX).
- **Structured CI `gate` summary in JSON reports**: Top-level JSON reports now include `"gate": {"passed", "exitCode", "failOnGaps", "failOnSpecGaps", "failOnTimeout", "reasons", ...}` (plus `"minCompletionRate"` when configured) so CI decisions can be reconstructed directly from saved JSON artifacts.
- **JSONL and cross-platform path support in `explain`**: `targeted-mutation-fstar explain` now accepts single-record or multi-line JSONL reports from `--format jsonl` (requiring newline separation between records) in addition to standard JSON reports, and resolves Windows/POSIX `\`/`/` path queries while prioritizing exact raw path matches.

### Fixed

- **`--since` resilience against `.gitattributes` and Git diff config**: `git diff` is now invoked with `-c diff.noprefix=false -c diff.mnemonicPrefix=false -c core.quotepath=false --text --no-ext-diff --no-textconv`, strips trailing tabs on spaced paths, decodes C-quoted paths, fails closed on binary/unparseable headers, and launches `git.exe` via `SearchPathA(PATH)` + `CreateProcessA` on Windows instead of invoking a shell.
- **Narrowed & incomplete `--write-baseline` safety and 4096-entry boundary handling**: Narrowed runs (`--mutators targeted` without `--include-specs`, legacy `ids`, or incomplete/infra-error runs) now preserve out-of-scope baseline entries unless `--replace-baseline` is explicitly specified. Fixed an off-by-one boundary where a 4096-entry baseline could be marked malformed, and fail closed without overwriting existing baseline files on load failure, truncated arrays, or >4096 combined entries.
- **Consistent `stdout` I/O error detection across all commands & formats**: `analyze`, `list`, `explain`, `--help`, `--list-rules`, and `--version` now ignore `SIGPIPE` during final output emission and verify `fflush(stdout)` / `ferror(stdout)`, returning exit code `1` with a diagnostic on `stderr` rather than silently succeeding on broken pipes or `/dev/full`.
- **Diagnostic SARIF notifications, accurate empty/incomplete Markdown, mixed-target warnings, and multi-line baseline stderr excerpts**: SARIF `invocations[0]` now emits `toolExecutionNotifications` on `baseline-failed` (`tmt/baseline-failed`) and `incomplete` (`tmt/incomplete`) runs; Markdown no longer prints `No surviving mutation gaps.` when 0 candidates were evaluated or the run was incomplete; explicit `.fsti`/non-`.fst` targets mixed with `.fst` targets emit a `stderr` warning; and baseline failure stderr excerpts skip leading blank lines and preserve multi-line error context.

## [0.13.0] - 2026-12-02

### Added

- **Baseline metadata guard & full-line normalized context hashing**: Structured baseline entries now record `enclosingFn`, normalized `sourceLine`, and full-line normalized `sourceLineHash` (preserving whitespace inside string/character literals, tracking multi-line string state, and normalizing only outside whitespace). Applying a baseline verifies all recorded metadata (`file`, `line`, `rule`, `original`, `replacement`, `enclosingFn`, `sourceLineHash`/`sourceLine`) and fails closed on mismatches or malformed/truncated baseline JSON rather than silently suppressing a different expression (`summary.baselineMismatched` in JSON, `N baseline_mismatched` in text, `Baseline mismatched` in Markdown, plus sanitized `stderr` warnings). Legacy ID-only entries and `"line": 0` entries remain fully backward compatible, and `--write-baseline` only inherits `reason` when metadata matches.
- **Preserved `priorKilled` evidence and disagreement reporting for `--sample-prior-killed`**: Re-evaluated sampled mutants now preserve the original prior-report verdict (`priorKilled: { verdict, proofPassed, testRan, testFailed }`) independently of the current runner verdict. When the current runner reaches a conclusive non-kill verdict on the same verification layer, reports flag `"priorDisagreed": true` (`summary.sampledPriorDisagreed`, plus `prior report: killed (<verdict>) (disagreed with current runner)` in text, Markdown, SARIF, and `explain`). Inconclusive outcomes (timeouts, infrastructure errors, or unexecuted layers) never count as disagreements.
- **Machine-readable `capabilities` in JSON reports**: Top-level JSON reports now include a unified `"capabilities"` object (`toolVersion`, `runner`, `operandRecording`, `thresholdSynthesis`, `reachability`, `dependentsCheck`) reflecting the active run configuration and trace availability.
- **Minimal CI setup guide**: Added a copy-pastable Minimal CI Setup section to `README.md` covering `--markdown-summary`, `--baseline` / `--write-baseline`, `--require-candidates`, and `--fail-on-gaps`.

### Improved

- **Richer SARIF 2.1.0 output & schema compliance**: SARIF `message.text` now includes the enclosing function, normalized source line, verdict-specific details (including `INPUT GAP` witness input and synthesized threshold), and prior-report disagreement notes. Results now include `partialFingerprints` (`tmt/findingId/v1`), structured `properties`, and run-level `invocations` (`executionSuccessful`, emitted even on baseline failures). `startColumn` is omitted when column information is unavailable (`0`), and text/Markdown/`explain` fall back to `file:line` instead of printing `:0`.
- **Consistent `incomplete` reporting on infrastructure errors and `--audit-ignores`**: Infrastructure failures now set `evaluation: "incomplete"` (`incomplete: true`) in JSON reports and `executionSuccessful: false` in SARIF, and unstarted worker slots remain marked `unevaluated`. Interrupted `--audit-ignores` runs also count unevaluated ignored candidates toward `incomplete_trials`.

## [0.12.0] - 2026-12-01

### Added

- **Layer 2 timeout visibility (`testTimedOut` / `testTimeout`) and `--test-timeout-as-killed` (config `testTimeoutAsKilled`)**: Distinguishes Layer 2 `--test-cmd` timeouts from Layer 1 F\* SMT timeouts across JSON/JSONL (`testTimedOut: true`, `summary.testTimeout`), text (`N test_timeout`), Markdown (`Test timeout`), JSONL checkpoints, and `explain` guidance. When `--test-timeout-as-killed` is enabled, Layer 2 `--test-cmd` timeouts (after F\* proof already accepted the mutant) are classified as test-killed `SPEC GAP` (`testFailed: true`, `testTimedOut: true`) so infinite-loop kills are not penalized by `--min-completion-rate` or `--fail-on-timeout` while still failing `--fail-on-spec-gaps` / `--fail-on-gaps` and flagging killable ignores under `--audit-ignores`. Layer 1 F\* SMT timeouts always remain `TIMEOUT`. Checkpoint fingerprints include `:t2k=1` when enabled so cached verdicts never collide across modes.

### Improved

- **Actionable zero-`.fst` / `.fsti` discovery diagnostics**: When no `.fst` files are found, `targeted-mutation-fstar` now names the searched target path(s) and explains when `.fsti` interface files or non-`.fst` files were encountered (only `.fst` implementation files are mutated). When `.fst` files exist but yield 0 executable candidates with no active filters, prints a stderr note pointing to `--include-specs`.
- **Consistent `tmt:ignore` hints on `SURVIVED` findings**: Text and Markdown reports now emit copy-pastable `// tmt:ignore[<rule>@<col>:<replacement>] equivalent` hints on `SURVIVED` findings just like `SPEC GAP`, `INPUT GAP`, and `ASSERTION GAP`.

## [0.11.0] - 2026-12-01

### Added

- **Compact PR-ready Markdown output (`--markdown-summary`, config `markdownSummary`)**: Emits a compact Markdown report using collapsible `<details>` sections for Per-File Summary, Findings, and Unreached Files while keeping the top-level Summary table visible. Defaults output format to `markdown` when `--format` is omitted.
- **Deterministic prior-killed sampling (`--sample-prior-killed N`, config `samplePriorKilled`)**: Deterministically selects up to `N` prior-killed candidates from `--skip-killed-from` and re-runs them (bypassing both prior-report skipping and checkpoint reuse) so two-stage workflows can spot-check independent layer coverage. Supported in both `analyze` (`sampledPriorKilled` in JSON items/summary and progress logs) and `list` (`sampledPriorKilledCount` / `[sample-prior-killed]`), and rejected when combined with `--report-only`.
- **Full finding IDs in human text reports**: Text reports now display the full 20-character `[tmt-<16hex>]` finding ID on every finding line (and `--verbose` `SUPPRESSED` lines) so IDs can be copied directly into `targeted-mutation-fstar explain <ID>`.
- **Checkpoint reuse count, baseline-skip reporting, and start-of-run progress breakdown**: Tracks the exact number of checkpoint entries applied in the current run (`reusedFromCheckpoint` in JSON, `reused N from checkpoint` in text, `Reused (checkpoint)` in Markdown), records when baselines are skipped (`baselineSkipped` / `baselineSkipReason` in JSON, `baseline skipped (<reason>)` in text/Markdown), and prints the breakdown of remaining, prior-report, sampled-prior, checkpoint, and ignored counts at evaluation start.

### Fixed

- **SARIF 2.1.0 `artifactLocation.uri` percent-encoding and path safety**: Percent-encodes each path segment per RFC 3986 (handling spaces, `#`, `?`, `%`, non-ASCII UTF-8, and POSIX `\` as `%5C`), rejects absolute paths, Windows drive letters, UNC paths, Windows root-relative paths, control characters, and `..` traversal from relative URIs (using `file:///` URIs for valid out-of-workspace absolute paths and omitting `locations` rather than emitting raw invalid paths on encoding failure).
- **Multi-report `--skip-killed-from` merging with stale/missing `fileHash`**: Deduplicates prior-killed entries by `(finding_id, file_hash)` so stale or `fileHash`-missing entries in an earlier report never shadow or overwrite fresh entries in a later report.
- **Checkpoint context isolation for `-I` and `--include-specs`**: Incorporates raw `-I`/`--include` paths (length-prefixed to prevent boundary collisions) and `--include-specs` into the checkpoint fingerprint while preserving backward compatibility with `v5p`/`v6p` checkpoints when neither flag is used.

## [0.10.0] - 2026-12-01

### Added

- **Markdown report format (`--format markdown`)**: Supported across both `analyze` (normal runs, `incomplete` partial runs, `baseline-failed` with timings table, `traceBaselineFailed`, working-tree drift, per-file summary table, and copy-pastable `tmt:ignore[rule@col:replacement]` hints) and `list` (GFM-safe table with `|` escaping and code-span fencing).
- **Finding deep-dive command (`explain <ID|FILE:LINE[:COL]> [--from FILE] [--format text|json|markdown]`)**: Inspects any finding from a JSON report file or piped `stdin` (capped at 64 MiB, binary-safe on Windows), resolving by exact `id` > exact `file:line:col` > exact `file:line` > unique `id` prefix, with actionable verdict guidance and a copy-pastable `@col:replacement` `tmt:ignore` directive. Uses only data from the JSON report without reading local files from disk.
- **`list --skip-killed-from FILE` pre-flight reduction preview**: Annotates already-killed candidates (`"priorKilled": true` in JSON/JSONL, `[prior-killed]` in text, `prior-killed` in Markdown) while preserving exact shard order, and reports `priorKilledCount` and `remainingCount`.
- **Per-file summary, unreached-only file aggregation, and `--verbose`**: Multi-file text reports now include a per-file summary; files where all evaluated mutants (2+) are `UNREACHED` collapse into a single summary line (with `consider --exclude` on unfiltered runs) unless `--verbose` is passed; `--verbose` also shows baseline-suppressed findings and individual `UNREACHED` items.
- **CLI option typo suggestions (`Did you mean`) and missing-value diagnostics**: Unknown flags suggest the closest valid CLI option via edit distance, and value-taking options passed without a value report `option '<opt>' requires a value`.

### Improved

- **Actionable unused `tmt:ignore` warnings & copy-pastable suppression hints**: Unused `tmt:ignore` warnings now list available `<rule>@<col>:<replacement>` selectors on the target line(s) (respecting same-line precedence), and text/Markdown/`explain` guidance suggests exact `// tmt:ignore[<rule>@<col>:<replacement>] equivalent` directives instead of unscoped ignores.
- **Progress indicator**: Pads verdict labels to prevent leftover characters on `\r` updates and displays elapsed time and ETA.

## [0.9.0] - 2026-11-30

### Added

- **Working-tree drift detection and `--clean-created` (config `cleanCreated`)**: Snapshots the working tree before running baselines/trials and reconciles it on exit (normal completion, baseline failures, and POSIX `SIGINT`/`SIGTERM` interrupts), automatically excluding standard build/VCS directories, the active scratch directory, `--checkpoint`, `--write-baseline`, and redirected `stdout`/`stderr` files. Emits a `stderr` warning and records `workingTreeChanged` (remaining count) and `workingTreeFiles` (up to 20 sample paths) in JSON reports whenever tests or external tools create, rename, type-replace, or modify working-tree files (such as property-based test `.fail` artifacts). When `--clean-created` is enabled and both snapshots complete without scan errors or truncation, safely removes newly created files and empty newly created parent directories (without following symlinks or deleting modified/renamed pre-existing files) and records `workingTreeCleaned` in JSON.
- **Documentation**: Documented working-tree drift detection / `--clean-created`, wrapper/shim caveats under `timeout -s TERM`, and common baseline failure causes in `README.md`.

## [0.8.0] - 2026-11-30

### Added

- **Prior-report kill reuse (`--skip-killed-from FILE`, repeatable, config `skipKilledFrom`)**: Loads previously killed mutants (`proof_killed`, or Layer 2 test-killed `spec_gap` with `testRan: true` and `testFailed: true`) from prior JSON reports and skips re-evaluating them in slower follow-up suites, annotating carried-forward items with `"evidence": "prior-report"` and reporting `"skippedFromPriorReport"` in JSON `summary` (and `prior_report` in text summaries). Skips F\* and Layer 2 baselines automatically when all selected mutants are already killed, validates prior reports strictly before mutating checkpoints, and always gives current `tmt:ignore` directives precedence.

### Fixed

- **Explicit `--timeout` / config `timeout` honored directly in Layer 2 `--test-cmd`**: Explicitly configured `--timeout SEC` (or project config `timeout`) is now applied directly to Layer 2 `--test-cmd` trials instead of silently doubling to `2x`, while auto-scaled timeouts retain their `2x` Layer 2 allowance. Bumped the full checkpoint fingerprint to `v5` so cached trials under the previous timeout rule are cleanly invalidated without breaking `--retest` Layer 1 proof reuse.
- **Graceful `SIGINT`/`SIGTERM` partial reporting across all baseline & Layer 2 phases**: Interrupting during F\* baseline cache construction, `--check-dependents` dependency graph discovery, `--test-cmd` baseline, or `--c-test-cmd` operand-trace baseline now stops immediately without running subsequent baseline phases or emitting spurious warnings, and preserves already-resolved (`tmt:ignore`, prior-report, or checkpointed) verdicts in the emitted `"evaluation": "incomplete"` JSON report. Verified per-trial checkpoint persistence and resume on mid-run Layer 2 `SIGTERM`.

## [0.7.0] - 2026-11-30

### Added

- **Killable `tmt:ignore` auditing (`--audit-ignores`, config `auditIgnores`)**: Evaluates `tmt:ignore`-annotated candidates instead of skipping them, warns on `stderr` whenever a `tmt:ignore` hides a mutation that F\* proofs or Layer 2 tests already kill, and reports `"ignoredKillable"` in JSON/text output and JSONL checkpoints (included in the `v6p` checkpoint fingerprint so normal and audited runs never collide).
- **Failed-trial reset hook (`--after-failed-trial CMD`, config `afterFailedTrial`)**: Runs a user-configured reset hook whenever a Layer 2 `--test-cmd` trial (or baseline pre-check) exits non-zero, times out, or crashes, passing `TMT_MUTANT_ID` and `TMT_TRIAL_OUTCOME` (`failed`, `timeout`, or `signal`) in the child environment on both POSIX and Windows.
- **Stage-aware timeout diagnostics**: Timeout `detail` messages now identify which phase timed out — Layer 1 `stage 1: --admit_except`, `stage 2: full module`, `stage 3: --check-dependents`, or Layer 2 `--test-cmd` with separate `setup` and `exec` durations.
- **Project config bypass (`--no-config`)**: Allows ignoring `targeted-mutation-fstar.json` / `targeted-mutation-pulse.json` for a single CLI run without editing or removing the file.

### Fixed

- **Baseline timeout & diagnostics for C trace and dependency graph**: Honors `--baseline-timeout` in both `--c-test-cmd` operand-trace baseline and `fstar.exe --dep full` dependency-graph construction, captures stderr excerpts from failed `--dep full` runs into `baselineError`, names `--baseline-timeout SEC` on timeouts, and invokes `--after-abnormal-exit` on timeouts or signal crashes.
- **Documentation**: Documented mid-run parent-session caveats for `--after-abnormal-exit`, Layer 2 external-state idempotency / `--after-failed-trial`, `--audit-ignores`, `--no-config`, and formatter-safe `(* tmt:ignore[...] ... *)` placement in `README.md`.

## [0.6.0] - 2026-11-29

### Added

- **Unconditional `graceExited` / `graceEscalated` visibility in JSON `summary`**: Tracks both clean `SIGTERM` exits within `--kill-grace` (`graceExited`) and forced `SIGKILL` escalations (`graceEscalated`), persists `graceExited` in JSONL checkpoints, and always emits `"graceExited"` and `"graceEscalated"` in JSON `summary` (even when `0`) so consumers can distinguish zero escalations from older tool versions.
- **Abnormal-exit cleanup hook (`--after-abnormal-exit CMD`, config `afterAbnormalExit`)**: Runs a user-configured cleanup command whenever a Layer 1/Layer 2 trial or baseline times out or terminates via signal/crash, passing `TMT_MUTANT_ID` and `TMT_ABNORMAL_REASON` (`timeout` or `signal`) in the child environment (including isolated child environment blocks on Windows).
- **Structured `baseline-failed` JSON & per-module baseline timings**: Always emits `"evaluation"` (`"complete"`, `"incomplete"`, or `"baseline-failed"`) in JSON reports. When F\* baseline cache building, dependency graph construction, or Layer 2 `--test-cmd` baseline fails or times out, prints per-module baseline timings on `stderr` and emits a valid non-empty JSON report (`"evaluation": "baseline-failed"`, `"baselineStage"`, `"baselineError"`, `"baselineTimings"`) under `--format json` while still exiting `1`.
- **Unused `tmt:ignore` directive warnings**: Warns on `stderr` when a syntactically valid `tmt:ignore` or `tmt:ignore[...]` directive matches zero extracted mutation candidates (evaluated before `--lines`/`--fn`/`--only-rule`/`--shard` scope filters to prevent false positives).

### Fixed

- **UTF-8-safe JSON escaping and stderr excerpts**: `tmt_json_escape` now validates UTF-8 sequences per RFC 3629 (replacing invalid/truncated bytes with `\ufffd`), and baseline/trial stderr excerpts truncate on UTF-8 codepoint boundaries while capturing `--test-cmd` baseline stderr.
- **Inline `tmt:ignore` scoping**: Prevents inline trailing `// tmt:ignore` comments on code lines without candidates from bleeding into the following line.

## [0.5.0] - 2026-11-29

### Added

- **Candidate-scoped `tmt:ignore` qualifiers & directive validation**: Supports `tmt:ignore[rule@col]`, `tmt:ignore[rule:replacement]`, and `tmt:ignore[rule@col:replacement]` to suppress a single equivalent mutant without hiding killable mutations on the same line, and warns on `stderr` for unknown rule names (with suggestions) or malformed brackets.
- **Graceful `SIGINT`/`SIGTERM` partial reporting & `--report-only`**: Interrupting `analyze` on POSIX stops active workers, cleans up temporary scratch directories, and emits a valid partial report with `"incomplete": true` and `"unevaluated": N` (instead of 0-byte output). `--checkpoint FILE --report-only` regenerates reports from completed checkpoint entries without invoking F\* or Layer 2 tests.
- **`--baseline-timeout SEC` (`baselineTimeout`) & `--check-dependents` scope summary**: Exposes explicit baseline timeout control for both F\* `.checked` builds and Layer 2 `--test-cmd` pre-checks, names `--baseline-timeout SEC` in timeout error messages, and reports reverse-dependent module counts and baseline cost on `stderr` when `--check-dependents` is active.
- **`--kill-grace` escalation visibility (`graceEscalated`)**: Tracks when timed-out trials exceed `--kill-grace` and escalate from `SIGTERM` to `SIGKILL`, reporting `graceEscalated` per item and in JSON `summary.graceEscalated` (and `forced_kill` in text summaries).
- **Unknown project config key warnings**: Warns on `stderr` with the active `targeted-mutation-fstar` version when `targeted-mutation-fstar.json` contains unrecognized top-level keys.

### Fixed

- **Infrastructure failure diagnostics**: Surfaces the triggering mutant `id`, `file:line`, and exit code / signal detail on `stderr` and marks `"infraError": true` in JSON when a worker or verifier process crashes or is killed by a signal.
- **`TMPDIR`-aware scratch directories**: Honors `TMPDIR` on POSIX when creating temporary scratch directories instead of hardcoding `/tmp`.

## [0.4.0] - 2026-11-29

### Added

- **Full F\* machine-integer syntax coverage in verified Pulse core (`TmtPulseExtractor.fst`)**: Extracts comparisons and operators across fully qualified modules (`FStar.UInt32.gte`, `FStar.SizeT.lte`, etc.), custom module aliases (`module Money = FStar.UInt32` and chained aliases), and opened modules (`open FStar.UInt32` followed by unqualified `gte`), in addition to conventional aliases (`U32.gte`).
- **Reverse-dependent module re-verification (`--check-dependents`, config `checkDependents`)**: Reuses the `fstar.exe --dep full` dependency graph to re-verify downstream local modules in topological order inside an isolated overlay when a mutant survives its own module, surfacing downstream proof breakage as `PROOF KILLED` and reporting `verificationScope` (`module` vs `module+dependents`) in text and JSON output.
- **Layer 2 checkpoint invalidation & `--retest` (`--checkpoint-input`, `--retest`)**: Automatically hashes workspace test/build inputs (excluding the tool's own checkpoint and baseline outputs) and explicit `--checkpoint-input` files into the `v4` checkpoint fingerprint so editing C tests invalidates stale `survived` verdicts. `--retest` reuses Layer 1 `proofPassed` verdicts (`proofCtx`) while re-running Layer 2 tests.
- **Timeout & completion-rate CI gates (`--fail-on-timeout`, `--min-completion-rate PCT`)**: Allows CI to exit `2` when any trial times out or when non-ignored completion rate drops below a configured percentage.
- **Strict selector validation & `--require-candidates`**: Rejects unknown `--fn` names, unmatched `--lines` files, and out-of-range `--lines` start lines with exit code `1`; suggests closest valid rule names on unknown `--only-rule` / `--exclude-rule`; supports `--require-candidates` to fail with exit code `1` on zero selected candidates.
- **`list --format jsonl` & explicit `list --format sarif` rejection**: `list` now emits valid JSONL per candidate and rejects `--format sarif` with exit code `1`.
- **Partial-scope baseline protection (`--replace-baseline`)**: Filtered or empty-scope `--write-baseline` runs now merge and preserve out-of-scope baseline entries and their human-written `reason` strings by default (pass `--replace-baseline` to force full replacement).

### Fixed

- **Layer 2 C trace failure visibility**: Captures stderr and exit code from `--c-test-cmd` (and missing `$TMT_TRACE_OUT`), emits a clear warning on stderr and text output, and records `traceBaselineFailed` and `traceWarning` in JSON reports instead of silently falling back to `survived`.
- **`fstar.exe --dep full` continuation-line parsing**: Properly handles Makefile backslash-continued dependency lines so topological build order and reverse-dependent resolution work across multi-line dependency lists.
- **Runnable README examples & Layer 2 Quick Start**: Replaced stale paths in `README.md` with runnable `fixtures/ThresholdDemo.fst` commands and a complete Layer 2 quick start.

## [0.3.0] - 2026-11-28

### Added

- **Graceful timeout termination (`--kill-grace SEC`, config `killGrace`)**: On POSIX, sends `SIGTERM` to the child process group and polls until both the leader and all descendants exit (while draining stderr), escalating to `SIGKILL` only after the grace period (default: `2` seconds).
- **Rich baseline JSON with `reason` preservation**: `--write-baseline` now emits structured entries (`id`, `file`, `line`, `rule`, `original`, `replacement`, `reason`) and preserves human-written `reason` strings across rewrites (including full UTF-8 / `\uXXXX` surrogate-pair decoding and arbitrary length). `--baseline` remains backward-compatible with legacy string ID arrays.
- **Rule-scoped `tmt:ignore[rule1,rule2]`**: Supports scoping inline and preceding-line `// tmt:ignore[...]` and `(* tmt:ignore[...] *)` (including multiline nested block comments) to specific rules (full name or versionless prefix), while malformed unclosed brackets never widen to unscoped ignores.
- **File exclusion globs (`--exclude PATTERN`, config `exclude`)**: Repeatable `*`/`?`/`**` glob patterns exclude matching `.fst` files from mutation while keeping their directories in F\* include paths for dependency resolution.
- **Checkpoint mismatch handling (`--checkpoint-reset-on-mismatch`, config `checkpointResetOnMismatch`)**: Warns when stale checkpoint entries from a different context fingerprint are skipped, and atomically resets stale entries while preserving matching records verbatim when enabled.

### Fixed

- **Layer 2 isolated workspace copy hygiene**: Skips `.worktree` and `.claude` directories (in addition to `.git`, `build`, `docs.local`, `node_modules`) only for non-ancestor directories so nested target sources and regular files are never dropped.
- **Checkpoint fidelity & validation**: Bumped checkpoint context tag (`v3:`) so v0.2.0 runs cannot silently reuse stale `IGNORED` entries under rule-scoped ignore; restored `durationMs` on checkpoint load; validated `--kill-grace` input range (`0..3600`); surfaced `--write-baseline` I/O errors as exit code `1`.

## [0.2.0] - 2026-11-28

### Added

- **Native Windows (`win32-x64`) support**: Win32 `CreateProcessA` + Job Object timeout termination, `CreateThread` parallel worker pool, `FindFirstFileA` filesystem traversal, and `windows-2025` CI + Release (`win32-x64.zip`) builds.
- **Unsigned 64-bit & unreached-site probe APIs (`tmt_c_probe.h`)**: Added `tmt_probe_cmp_u64_loc` (preserves exact unsigned comparison semantics), `tmt_probe_register_loc` (enables `UNREACHED` detection), C11 atomic spinlock thread safety, and append-mode multi-TU trace dumping.

### Fixed

- **Soundness & crash handling**: Distinguish signal/crash exits (`WIFSIGNALED` / OOM kill) from normal F\* proof rejections so crashed verifiers are reported as infrastructure errors (exit 1) instead of `proof_killed`.
- **Unambiguous Layer 2 trace attribution**: Match literal values for `int-literal-threshold/v1` and skip trace enrichment when multiple comparisons on the same line are ambiguous.
- **Checkpoint round-trip fidelity**: Include `--timeout`, `--mutators`, `--no-fast-stage`, and `--c-file` contents in the checkpoint context hash and persist/restore full witness and trace fields.
- **Cache, limits, permissions, and determinism**: Resolve relative `--cache-dir` to absolute paths and validate existence; fail explicitly instead of silently truncating `--since` hunks, collected files, or dependency nodes; check all `calloc`/`realloc` allocations; preserve executable file permissions in isolated workspaces; sort collected files lexicographically for deterministic sharding; track embedded newlines in multiline F\* strings and C block comments; enforce upper-bound checks across all typed integer literal suffixes (`uy`/`us`/`ul`/`y`/`s`/`l`); properly JSON-escape `list --format json`; track `tmt_simd_scan.h` and `tmt_c_probe.h` in `Makefile` dependencies.

## [0.1.0] - 2026-11-28

### Added

- **Verified F\* / Pulse core (`src/fstar/` → KaRaMeL `src/generated/Custard.{c,h}`):**
  - Zero-`admit`, zero-`assume` F\* and Pulse (`#lang-pulse`) core covering rule/verdict algebra (`TmtPulseTypes.fst`), overflow-safe $O(1)$ interval threshold synthesis (`TmtPulseInterval.fst`), bounds-proved byte lexing (`TmtPulseLexer.fst`), single-pass F\*/Pulse candidate extraction (`TmtPulseExtractor.fst`), and C comparison scanning (`TmtPulseCProbe.fst`).
- **18 mutation rules (`--mutators targeted` 12 rules, `--mutators full` 18 rules):**
  - Machine-integer and infix comparison boundaries, equality negation, boolean operator/literal flips, machine-integer arithmetic & bitwise swaps, integer literal threshold shifts, `not` drop, `Some` constructor drop, `min`/`max` swap, `List`/`Seq` boundary swaps, plus full-mode relational complements, second arithmetic alternatives, pure infix arithmetic swaps, zero-constant replacement, `if` condition negation, and boolean RHS negation.
- **Dual-layer oracle & production CLI (`targeted-mutation-fstar` / `tmfstar`):**
  - Layer 1 incremental F\* proof oracle with automatic topological dependency `.checked` caching, sound 2-stage `--admit_except` verification, worker cache reuse, auto-scaled per-trial timeouts, and process-group timeout cleanup.
  - Layer 2 isolated workspace `--test-cmd` execution (with baseline pre-check) and `(file, line)`-attributed C operand tracing (`tmt_c_probe.h`) classifying `SPEC GAP`, `INPUT GAP` (with witness), and `ASSERTION GAP`.
  - ARM64 NEON and x86_64 SSE2 SIMD line/token scanning (`tmt_simd_scan.h`) with $O(L)$ line/enclosing-function indexing.
  - `--fn`, `--profile logic`, `--fast-fn`, `--lines`, `--since`, `--shard`, `--baseline`/`--write-baseline`, context-fingerprinted JSONL `--checkpoint`, and `text`/`json`/`jsonl`/`sarif` (SARIF 2.1.0) reporters.
- **Cross-prover Lean 4 verification (`proof/lean/`):**
  - Zero-`sorry` Lean 4 (`v4.36.0`) proofs for 2-stage `--admit_except` soundness, interval threshold synthesis, and chunked SIMD newline indexing (`tmt-pulse-decide`).
- **Distribution:**
  - `make install` target, `flake.nix`, and GitHub Actions CI/Release workflows locked via `gh actions-lock`.
