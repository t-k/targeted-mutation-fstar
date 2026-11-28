# targeted-mutation-pulse

[![License: Apache-2.0](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)

**Targeted mutation testing for F\* and Pulse** — with its own core lexer, candidate extractor, interval threshold synthesizer, verdict classifier, and C probe scanner **written and formally verified in F\* and Pulse**, extracted to standalone C11 via KaRaMeL.

> Other languages: [Rust](https://github.com/t-k/targeted-mutation) · [JavaScript and TypeScript](https://github.com/t-k/targeted-mutation-ts) · [Go](https://github.com/t-k/targeted-mutation-go) · [Swift](https://github.com/t-k/targeted-mutation-swift) · [Python](https://github.com/t-k/targeted-mutation-python)

## Why Targeted Mutation Testing for F\* and Pulse?

In proof-carrying code, *"F\* verified it"* only proves that the implementation satisfies what you wrote in `requires` / `ensures` / refinement types — not that your specification is strong enough. `targeted-mutation-pulse` combines two complementary oracles:

1. **Layer 1 — Incremental F\* Proof Oracle (`SPEC GAP` detection):**
   - Mutates executable code inside Pulse `fn` bodies and pure F\* `let` bodies while automatically skipping specification/proof regions (`requires`, `ensures`, `invariant`, `decreases`, `Lemma`, `Ghost`, `GTot`, `prop`, `slprop`, `type`, `val`, comments, strings).
   - Builds a baseline `.checked` cache once in an isolated temporary directory and re-verifies only the single mutated module per worker (`--z3rlimit` + process-group timeout kills both `fstar.exe` and child `z3`).
   - Mutants rejected by F\* are **`PROOF KILLED`**; mutants accepted by F\* reveal a **`SPEC GAP`** where the contract is too weak to reject the wrong implementation.
2. **Layer 2 — Extracted-C Test & Operand Trace Oracle (`INPUT GAP` / `ASSERTION GAP`):**
   - For mutants that survive F\*'s proof, runs `--test-cmd` in an isolated workspace copy (never modifying your checkout) and optionally records runtime comparison operands via `src/runtime/tmt_c_probe.h`.
   - Feeds recorded extrema into `TmtPulseInterval.synthesize_thresholds` (proved sound in F\*) to distinguish **`INPUT GAP`** (naming the exact missing boundary witness) from **`ASSERTION GAP`** (a test diverged at runtime without failing).

| Verdict | Meaning |
|---|---|
| `PROOF KILLED` | F\* typechecker / SMT rejected the mutant — your specification protects this site |
| `SPEC GAP` | F\* accepted the mutant (and either no Layer 2 test ran, or Layer 2 caught it) — strengthen `ensures` / refinement types |
| `INPUT GAP` | Both F\* and Layer 2 tests accepted the mutant; no test passed the separating witness input |
| `ASSERTION GAP` | Both F\* and Layer 2 tests accepted the mutant even though a test's operand trace diverged |
| `SURVIVED` | Both F\* and Layer 2 tests accepted the mutant (non-traced site) |
| `UNREACHED` | No test executed the site during baseline tracing |
| `TIMEOUT` | F\* SMT or Layer 2 test exceeded `--timeout` |
| `IGNORED` | Suppressed via `// tmt:ignore <reason>` or `(* tmt:ignore <reason> *)` |

## Verified F\* / Pulse Core Architecture

Every core algorithm lives in `src/fstar/`, verifies with `fstar.exe --report_assumes error` (zero `admit`, zero `assume`), and extracts via KaRaMeL (`krml -minimal`) to zero-dependency C11 in `src/generated/Custard.{c,h}` with no shared mutable globals:

- `src/fstar/TmtPulseTypes.fst` — Rule/verdict taxonomy, `flip_kind` involution lemma, and `classify_verdict` soundness lemmas.
- `src/fstar/TmtPulseInterval.fst` — $O(1)$ overflow-safe threshold synthesizer with F\* proofs (`boundary_flip_diverges_iff_eq`, `lower_threshold_sound`, `upper_threshold_sound`).
- `src/fstar/TmtPulseLexer.fst` — Pulse (`#lang-pulse`) bounds-proved, terminating byte scanner handling line comments, nested `(* ... *)` block comments, strings, char literals vs. `'a` type variables, and `tmt:ignore` markers.
- `src/fstar/TmtPulseExtractor.fst` — Pulse (`#lang-pulse`) single-pass candidate extractor separating executable code from specification clauses.
- `src/fstar/TmtPulseCProbe.fst` — Pulse (`#lang-pulse`) C comparison scanner for Layer 2 KaRaMeL-extracted C instrumentation.

## Build & Verify

```sh
# Build the native binary (uses checked-in KaRaMeL-extracted src/generated/Custard.{c,h})
make build

# Run PICT-driven unit tests, CLI matrix tests, and Layer 2 trace tests
make test

# Re-verify all F*/Pulse proofs and check bit-for-bit reproducible KaRaMeL extraction
FSTAR_EXE=/path/to/fstar.exe KARAMEL_EXE=/path/to/krml make verify-fstar

# Re-verify Lean 4 cross-prover proofs (2-stage oracle soundness, interval synthesis, SIMD newline equivalence)
make verify-lean
```

## Usage

```sh
# Preview extracted mutation candidates without running F* (auto-formats text on TTY, json on pipe)
./build/targeted-mutation-pulse list --format text src/fstar

# Run full mutation set (12 targeted + 6 conventional rules = 18 rules)
./build/targeted-mutation-pulse analyze --mutators full -I src/fstar src/fstar/TmtPulseInterval.fst

# List all supported mutation rule names
./build/targeted-mutation-pulse --list-rules

# Layer 1: F* proof oracle with 4 parallel workers (auto-builds topological dependency .checked cache)
./build/targeted-mutation-pulse analyze -I src/fstar --z3rlimit 20 -j 4 src/fstar/TmtPulseInterval.fst

# Focus on a specific function and skip literal-threshold noise (`--profile logic`), with fast per-fn verification
./build/targeted-mutation-pulse analyze -I proof/fstar --fn unicode_line_separator --profile logic --fast-fn proof/fstar/TmtPulseScan.fst

# Layer 1 + Layer 2: test PROOF_SURVIVED mutants and emit SARIF 2.1.0 for CI
./build/targeted-mutation-pulse analyze -I proof/fstar \
  --test-cmd 'sh scripts/verify-fstar.sh' \
  --format sarif --fail-on-gaps proof/fstar/TmtPulseScan.fst

# Diff-scoped PR analysis with baseline and crash-safe checkpoint resume
./build/targeted-mutation-pulse analyze --since origin/main \
  --baseline tmt-baseline.json --checkpoint .tmt-checkpoint.jsonl \
  --shard 0/4 src/fstar
```

Project defaults can be stored in `targeted-mutation-pulse.json` at the repository root (`fstar`, `krml`, `include`, `fstarArgs`, `z3rlimit`, `timeout`, `concurrency`, `testCmd`, `cFile`, `cTestCmd`, `baseline`, `proofOnly`, `failOnGaps`, `failOnSpecGaps`).

## License

[Apache-2.0](LICENSE).
