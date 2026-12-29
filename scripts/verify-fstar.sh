#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
python3 scripts/check-proved-c.py

fstar=${FSTAR_EXE:-docs.local/toolchains/fstar/bin/fstar.exe}
krml=${KARAMEL_EXE:-docs.local/toolchains/fstar/bin/krml}
build=build/fstar
mkdir -p "$build"
scratch=$(mktemp -d "$build/.verify-XXXXXX")

. scripts/cleanup-on-exit.sh

# Runs one command in the background so that a trapped signal is handled at once.
run() {
  "$@" &
  wait "$!"
}

# Modules in one group depend only on earlier groups, so each group verifies in parallel.
for group in \
  'TmtPulseTypes' \
  'TmtPulseInterval TmtPulseLexer' \
  'TmtPulseExtractor TmtPulseCProbe TmtPulseConfig TmtPulseText' \
  'TmtPulseRecord' \
  'TmtPulseCore'; do
  jobs=
  for module in $group; do
    "$fstar" --report_assumes error --warn_error -288 --include src/fstar \
      --cache_checked_modules --cache_dir "$scratch" "src/fstar/$module.fst" \
      > "$scratch/$module.log" 2>&1 &
    jobs="$jobs $module:$!"
  done
  failed=0
  for job in $jobs; do
    module=${job%%:*}
    echo "Verifying src/fstar/$module.fst ..."
    wait "${job##*:}" || failed=1
    cat "$scratch/$module.log"
  done
  [ "$failed" -eq 0 ] || exit 1
done

echo "Extracting to KaRaMeL C..."
run "$fstar" --include src/fstar --cache_dir "$scratch" --codegen KrmlC \
  --custard_entry TmtPulseTypes.flip_kind \
  --custard_entry TmtPulseTypes.boolean_edit_length \
  --custard_entry TmtPulseTypes.classify_verdict \
  --custard_entry TmtPulseTypes.gap_fails_gate \
  --custard_entry TmtPulseTypes.exit_code \
  --custard_entry TmtPulseTypes.solver_failure \
  --custard_entry TmtPulseTypes.missing_include \
  --custard_entry TmtPulseTypes.prefer_diagnostic \
  --custard_entry TmtPulseTypes.output_collision \
  --custard_entry TmtPulseInterval.synthesize_thresholds \
  --custard_entry TmtPulseInterval.infix_endpoint_flip \
  --custard_entry TmtPulseExtractor.extract_fst \
  --custard_entry TmtPulseCProbe.scan_c_comparisons \
  --custard_entry TmtPulseConfig.next_token \
  --custard_entry TmtPulseConfig.grammar_step \
  --custard_entry TmtPulseConfig.value_has_type \
  --custard_entry TmtPulseConfig.read_uint \
  --custard_entry TmtPulseConfig.read_arg \
  --custard_entry TmtPulseText.next_character \
  --custard_entry TmtPulseText.utf8_encode \
  --custard_entry TmtPulseText.document_start \
  --custard_entry TmtPulseText.is_unprintable \
  --custard_entry TmtPulseRecord.record_step \
  --custard_entry TmtPulseRecord.is_number \
  -o "$scratch/core.krml" src/fstar/TmtPulseCore.fst

run "$krml" -minimal -drop Prims -ftail-calls -add-early-include '"tmt_krml_runtime.h"' \
  -skip-compilation -tmpdir "$scratch" "$scratch/core.krml"

if grep -q 'custard_init_globals' "$scratch/Custard.h"; then
  echo 'The verified core must not require shared mutable initialization' >&2
  exit 1
fi

mkdir "$scratch/stable"
for file in Custard.c Custard.h; do
  sed 's/[[:blank:]]*$//; /KaRaMeL invocation:/d; ${/^$/d;}' "$scratch/$file" > "$scratch/stable/$file"
done

if [ "${1:-}" = '--update' ]; then
  mkdir -p src/generated
  cp "$scratch/stable/Custard.c" "$scratch/stable/Custard.h" src/generated/
  echo "Updated src/generated/Custard.{c,h}"
else
  diff -u src/generated/Custard.c "$scratch/stable/Custard.c"
  diff -u src/generated/Custard.h "$scratch/stable/Custard.h"
  echo "Verified reproducible extraction matches src/generated/Custard.{c,h}"
fi
