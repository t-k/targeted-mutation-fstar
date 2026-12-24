#!/usr/bin/env python3
"""The verify scripts stop their tools and remove their scratch directory however they end."""
import os
import shutil
import signal
import subprocess
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
# Blocks in the phase named by BLOCK with a child process, like F* with Z3 or a TLC wrapper with Java.
STUB = """#!/bin/sh
case "$0 $*" in
  *krml-stub*) phase=krml ;;
  *--codegen*) phase=extract ;;
  *) phase=verify ;;
esac
[ "$phase" = "$BLOCK" ] || exit "${RESULT:-0}"
[ "$STUBBORN" = 0 ] || trap '' TERM
sleep 300 &
echo "$$ $!" > "$PIDS/$$.tmp"
mv "$PIDS/$$.tmp" "$PIDS/$$"
wait
sleep 300
"""


def alive(pid):
    stat = subprocess.run(["ps", "-o", "stat=", "-p", pid], capture_output=True, text=True).stdout.strip()
    return bool(stat) and not stat.startswith("Z")


def start(root, script, **env):
    for name in ("pids", "tmp", "scripts", "src/fstar", "verification/tla"):
        (root / name).mkdir(parents=True)
    for name in (script, "cleanup-on-exit.sh"):
        shutil.copy(ROOT / "scripts" / name, root / "scripts")
    for name in ("A.cfg", "B.cfg"):
        (root / "verification/tla" / name).write_text("")
    (root / "scripts/check-proved-c.py").write_text("")
    for name in ("fstar-stub", "krml-stub"):
        (root / name).write_text(STUB)
        (root / name).chmod(0o755)
    return subprocess.Popen(["sh", str(root / "scripts" / script)], stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL, start_new_session=True,
                            env={**os.environ, "FSTAR_EXE": str(root / "fstar-stub"), "KARAMEL_EXE": str(root / "krml-stub"),
                                 "TLA2TOOLS": str(root / "fstar-stub"), "TMPDIR": str(root / "tmp"),
                                 "PIDS": str(root / "pids"), "STUBBORN": "0", "BLOCK": "", **env})


def scratch_dirs(root):
    return [*root.glob("build/fstar/.verify-*"), *root.glob("tmp/tmt-tla-*")]


def check(script, sig, phase, stubborn):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        proc = start(root, script, BLOCK=phase, STUBBORN=stubborn)
        pids = []
        try:
            deadline = time.monotonic() + 60
            while not (pids := [p for f in (root / "pids").glob("*[0-9]") for p in f.read_text().split()]):
                assert proc.poll() is None and time.monotonic() < deadline, (phase, proc.returncode)
                time.sleep(0.05)
            assert all(map(alive, pids)) and len(scratch_dirs(root)) == 1, pids
            proc.send_signal(sig)
            try:
                rc = proc.wait(timeout=60)
            except subprocess.TimeoutExpired:
                tree = subprocess.run(["ps", "-axo", "pid,ppid,pgid,stat,args"], capture_output=True, text=True).stdout
                raise AssertionError((script, sig, phase, stubborn, [t for t in tree.splitlines() if str(proc.pid) in t]))
            assert rc == 128 + sig, (script, sig, phase, stubborn, rc)
            left = [p for p in pids if alive(p)]
            assert not left and not scratch_dirs(root), (script, sig, phase, stubborn, left, scratch_dirs(root))
        finally:
            if proc.poll() is None:
                proc.kill()
            for pid in filter(alive, pids):
                os.kill(int(pid), signal.SIGKILL)


# A test started as a background job inherits an ignored SIGINT, and a shell cannot trap a signal
# that was ignored when it started. A handler here becomes the default action in the children.
signal.signal(signal.SIGINT, signal.default_int_handler)
FSTAR, TLA = "verify-fstar.sh", "verify-tla.sh"
CASES = [(FSTAR, signal.SIGINT, "verify", "0"), (FSTAR, signal.SIGTERM, "verify", "1"),
         (FSTAR, signal.SIGHUP, "verify", "0"), (FSTAR, signal.SIGTERM, "extract", "0"),
         (FSTAR, signal.SIGINT, "extract", "1"), (FSTAR, signal.SIGINT, "krml", "0"),
         (FSTAR, signal.SIGTERM, "krml", "1"), (TLA, signal.SIGINT, "verify", "0"),
         (TLA, signal.SIGTERM, "verify", "1"), (TLA, signal.SIGHUP, "verify", "0")]
with ThreadPoolExecutor(len(CASES)) as pool:
    list(pool.map(lambda case: check(*case), CASES))
for name in (FSTAR, TLA):
    with tempfile.TemporaryDirectory() as tmp:
        failing = start(Path(tmp), name, RESULT="7")
        assert failing.wait(timeout=60) == 1 and not scratch_dirs(Path(tmp)), name
print("PASS: verify-fstar.sh and verify-tla.sh clean up after signals and failures")
