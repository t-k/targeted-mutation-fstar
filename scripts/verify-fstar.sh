#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
python3 scripts/check-proved-c.py

fstar=${FSTAR_EXE:-docs.local/toolchains/fstar/bin/fstar.exe}
krml=${KARAMEL_EXE:-docs.local/toolchains/fstar/bin/krml}
build=build/fstar
mkdir -p "$build"
scratch=$(mktemp -d "$build/.verify-XXXXXX")
trap 'rm -rf "$scratch"' EXIT

for module in TmtPulseTypes TmtPulseInterval TmtPulseLexer TmtPulseExtractor TmtPulseCProbe TmtPulseCore; do
  echo "Verifying src/fstar/$module.fst ..."
  "$fstar" --report_assumes error --warn_error -288 --include src/fstar \
    --cache_checked_modules --cache_dir "$scratch" "src/fstar/$module.fst"
done

echo "Extracting to KaRaMeL C..."
"$fstar" --include src/fstar --cache_dir "$scratch" --codegen KrmlC \
  --custard_entry TmtPulseTypes.flip_kind \
  --custard_entry TmtPulseTypes.boolean_edit_length \
  --custard_entry TmtPulseTypes.classify_verdict \
  --custard_entry TmtPulseInterval.synthesize_thresholds \
  --custard_entry TmtPulseInterval.infix_endpoint_flip \
  --custard_entry TmtPulseExtractor.extract_fst \
  --custard_entry TmtPulseCProbe.scan_c_comparisons \
  -o "$scratch/core.krml" src/fstar/TmtPulseCore.fst

"$krml" -minimal -drop Prims -ftail-calls -add-early-include '"tmt_krml_runtime.h"' \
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
