# Sourced by the verification scripts after they set $scratch. However the script ends, its
# background jobs are stopped and $scratch is removed.
# shellcheck shell=sh disable=SC2154 # the caller sets scratch

# Prints every descendant of a process, parents first, so that a parent is stopped before it can
# replace a child.
descendants() {
  for child in $(pgrep -P "$1" || true); do
    echo "$child"
    descendants "$child"
  done
}

# Background jobs of a non-interactive shell ignore SIGINT, so stop them and their children
# explicitly before the scratch directory is removed.
cleanup() {
  trap '' HUP INT TERM
  stopping=$(descendants "$$")
  for pid in $stopping; do kill -TERM "$pid" 2>/dev/null || true; done
  for attempt in 1 2 3 4 5 6 7 8 9 10; do
    alive=
    for pid in $stopping; do
      case $(ps -o stat= -p "$pid" 2>/dev/null || true) in
        '' | Z*) ;;
        *) alive="$alive $pid" ;;
      esac
    done
    [ -n "$alive" ] || break
    sleep 0.2
  done
  for pid in $alive; do kill -KILL "$pid" 2>/dev/null || true; done
  wait
  rm -rf "$scratch"
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
