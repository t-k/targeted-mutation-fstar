# targeted-mutation-fstar

[![CI](https://github.com/t-k/targeted-mutation-fstar/actions/workflows/ci.yml/badge.svg)](https://github.com/t-k/targeted-mutation-fstar/actions/workflows/ci.yml)
[![License: Apache-2.0](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)

**Targeted mutation testing for F\* and Pulse** — with its own core lexer, candidate extractor, interval threshold synthesizer, verdict classifier, and C probe scanner **written and formally verified in F\* and Pulse**, extracted to standalone C11 via KaRaMeL, and cross-verified in Lean 4.

> Other languages: [Rust](https://github.com/t-k/targeted-mutation) · [JavaScript and TypeScript](https://github.com/t-k/targeted-mutation-ts) · [Go](https://github.com/t-k/targeted-mutation-go) · [Swift](https://github.com/t-k/targeted-mutation-swift) · [Python](https://github.com/t-k/targeted-mutation-python)

## Why Targeted Mutation Testing for F\* and Pulse?

In proof-carrying code, *"F\* verified it"* only proves that the implementation satisfies what you wrote in `requires` / `ensures` / refinement types — not that your specification is strong enough. `targeted-mutation-fstar` (`tmfstar`) combines two complementary oracles:

1. **Layer 1 — Incremental F\* Proof Oracle (`SPEC GAP` detection):**
   - Mutates executable code inside Pulse `fn` bodies and pure F\* `let`/`let rec` bodies while automatically skipping specification/proof regions (`requires`, `ensures`, `invariant`, `decreases`, `Lemma`, `Ghost`, `GTot`, `prop`, `slprop`, `type`, `val`, Pulse `fold`/`unfold`/`rewrite`/`assert`, comments, strings).
   - Resolves local `.fst` dependencies in topological order (`fstar.exe --dep full`), builds a baseline `.checked` cache once in an isolated temporary directory, and uses a **sound 2-stage `--admit_except` oracle** (proved equivalent in Lean 4) with process-group timeout cleanup.
   - Mutants rejected by F\* are **`PROOF KILLED`**; mutants accepted by F\* reveal a **`SPEC GAP`** where the contract is too weak to reject the wrong implementation.
2. **Layer 2 — Extracted-C Test & Operand Trace Oracle (`INPUT GAP` / `ASSERTION GAP`):**
   - For mutants that survive F\*'s proof, runs `--test-cmd` in an isolated workspace copy (with baseline pre-check, never modifying your checkout) and optionally records runtime comparison operands via `tmt_c_probe.h`.
   - Feeds recorded extrema into `TmtPulseInterval.synthesize_thresholds` (proved sound in both F\* and Lean 4) to distinguish **`INPUT GAP`** (naming the exact missing boundary witness) from **`ASSERTION GAP`** (a test diverged at runtime without failing).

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

- `src/fstar/TmtPulseTypes.fst` — 18 mutation rules, verdict taxonomy, involution & soundness lemmas.
- `src/fstar/TmtPulseInterval.fst` — $O(1)$ overflow-safe threshold synthesizer with F\* soundness proofs.
- `src/fstar/TmtPulseLexer.fst` — Pulse (`#lang-pulse`) bounds-proved, terminating byte scanner.
- `src/fstar/TmtPulseExtractor.fst` — Pulse (`#lang-pulse`) single-pass candidate extractor for `--mutators targeted` (12 rules) and `--mutators full` (18 rules).
- `src/fstar/TmtPulseCProbe.fst` — Pulse (`#lang-pulse`) C comparison scanner for Layer 2 KaRaMeL-extracted C instrumentation.
- `proof/lean/TmtPulseProof.lean` — Lean 4 (`v4.36.0`, zero `sorry`) cross-prover verification of 2-stage `--admit_except` soundness, interval threshold synthesis, and chunked SIMD newline indexing.

## Usage

```sh
# Preview extracted mutation candidates without running F* (auto-formats text on TTY, json on pipe)
targeted-mutation-fstar list --format text src/fstar

# List all 18 supported mutation rules
targeted-mutation-fstar --list-rules

# Layer 1: F* proof oracle (auto-builds topological dependency .checked cache)
targeted-mutation-fstar analyze -I src/fstar --z3rlimit 20 src/fstar/TmtPulseInterval.fst

# Run full mutation set (12 targeted + 6 conventional rules = 18 rules)
targeted-mutation-fstar analyze --mutators full -I src/fstar src/fstar/TmtPulseInterval.fst

# Focus on a specific function and skip literal-threshold noise (`--profile logic`)
targeted-mutation-fstar analyze -I proof/fstar --fn unicode_line_separator --profile logic proof/fstar/TmtPulseScan.fst

# Layer 1 + Layer 2: test PROOF_SURVIVED mutants and emit SARIF 2.1.0 for CI
targeted-mutation-fstar analyze -I proof/fstar \
  --test-cmd 'sh scripts/verify-fstar.sh' \
  --format sarif --fail-on-gaps proof/fstar/TmtPulseScan.fst

# Diff-scoped PR analysis with baseline and crash-safe checkpoint resume
targeted-mutation-fstar analyze --since origin/main \
  --baseline tmt-baseline.json --checkpoint .tmt-checkpoint.jsonl \
  --shard 0/4 src/fstar
```

Project defaults can be stored in `targeted-mutation-fstar.json` at the repository root (`fstar`, `krml`, `include`, `fstarArgs`, `z3rlimit`, `timeout`, `concurrency`, `testCmd`, `cFile`, `cTestCmd`, `baseline`, `proofOnly`, `failOnGaps`, `failOnSpecGaps`).

## Development & Verification

```sh
make build && make test
FSTAR_EXE=/path/to/fstar.exe KARAMEL_EXE=/path/to/krml make verify-fstar
make verify-lean
```

## License

[Apache-2.0](LICENSE).
