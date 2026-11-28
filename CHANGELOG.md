# Changelog

All notable changes to `targeted-mutation-fstar` are documented in this file.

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
