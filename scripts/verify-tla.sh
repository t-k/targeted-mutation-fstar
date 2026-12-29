#!/bin/sh
# Checks every TLA+ model. Module.cfg must pass. Module.negative-*.cfg breaks the design on
# purpose and must violate an invariant. TLA2TOOLS is a command that runs TLC (default: tla2tools).
set -eu
cd "$(dirname "$0")/../verification/tla"
tlc=${TLA2TOOLS:-tla2tools}
scratch=$(mktemp -d "${TMPDIR:-/tmp}/tmt-tla-XXXXXX")
# shellcheck source=scripts/cleanup-on-exit.sh
. ../../scripts/cleanup-on-exit.sh

# The models are small and independent, so they run at the same time.
jobs=
for cfg in *.cfg; do
  mkdir -p "$scratch/$cfg.tmp"
  # shellcheck disable=SC2086 # the command may contain arguments
  JAVA_TOOL_OPTIONS="${JAVA_TOOL_OPTIONS:-} -Djava.io.tmpdir=$scratch/$cfg.tmp" \
    $tlc -workers 1 -metadir "$scratch/$cfg.states" -config "$cfg" "${cfg%%.*}.tla" > "$scratch/$cfg.log" 2>&1 &
  jobs="$jobs $cfg:$!"
done

failed=0
for job in $jobs; do
  cfg=${job%%:*}
  rc=0
  wait "${job##*:}" || rc=$?
  ok=0
  case $cfg in
    *.negative-*) if grep -q 'Error: Invariant .* is violated' "$scratch/$cfg.log"; then ok=1; fi ;;
    *) if [ "$rc" -eq 0 ]; then ok=1; fi ;;
  esac
  if [ "$ok" -eq 1 ]; then
    echo "PASS: $cfg"
  else
    cat "$scratch/$cfg.log" >&2
    echo "FAIL: $cfg (TLC exit $rc)" >&2
    failed=1
  fi
done
exit "$failed"
