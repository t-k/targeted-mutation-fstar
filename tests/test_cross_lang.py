"""Host regressions for checkpoint identity, dependent proofs and Layer 2."""
import csv
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
import unittest

BIN = str(Path(sys.argv.pop(1)).resolve())
SOURCE = "module Demo\nlet f (x: int) : bool = x >= 10\n"
STUB = """#!/bin/sh
root=$(dirname "$0")
echo "$*" >> "$root/calls"
if [ "$1" = --dep ]; then
    case " $* " in
      *"Caller.fst "*) cat graph ;;
      *) grep -v -E "^(Broken|Caller|lib/)" graph ;;
    esac
    exit 0
fi
for last do :; done
case "$last" in
  */Broken.fst) exit 1 ;;
esac
exit 0
"""


class CrossLang(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.source = self.root / "Demo.fst"
        self.source.write_text(SOURCE)
        self.graph = self.root / "graph"
        self.graph.write_text("Demo.fst.checked:\n")
        self.exe = self.root / "fstar"
        self.exe.write_text(STUB)
        self.exe.chmod(0o755)
        self.cp = self.root / "cp.jsonl"
        self.calls = self.root / "calls"
        self.args = [BIN, "analyze", "--no-config", "--format", "json", "--fstar", str(self.exe),
                     "--only-rule", "infix-cmp-boundary/v1", "--no-fail-on-gaps", "Demo.fst"]

    def invoke(self, *args, code=0, timeout=15):
        p = subprocess.run([*self.args, *args], cwd=self.root, capture_output=True, text=True, timeout=timeout)
        self.assertEqual(p.returncode, code, (p.stderr, p.stdout[:500]))
        return p

    def test_layer2(self):
        self.source.write_text(SOURCE + "let g (x: int) = x >= 10\n")
        with open("verification/pict/cross-lang.tsv") as table:
            for row in csv.DictReader(table, delimiter="\t"):
                with self.subTest(row=row):
                    outcome = row["Outcome"]
                    action = {"Pass": "exit 0", "Fail": "exit 1", "Abort": "kill -ABRT $$",
                              "Timeout": "exec sleep 8", "Kill": "kill -KILL $$"}.get(outcome, "exit " + outcome[4:])
                    infra = outcome in ("Kill", "Exit137", "Exit126", "Exit127")
                    failed = outcome in ("Fail", "Abort")
                    cmd = 'if grep -q "x > 10" "$TMT_MUTANT_FILE"; then ulimit -c 0; ' + action + '; fi; exit 0'
                    self.cp.unlink(missing_ok=True)
                    args = ["--test-cmd", cmd, "-j", row["Workers"], "--test-mode", row["Mode"]]
                    if outcome == "Timeout":
                        args += ["--timeout", "1", "--kill-grace", "0"]
                    if row["Checkpoint"] == "Yes":
                        args += ["--checkpoint", self.cp]
                    before = b""
                    if row["Retest"] == "Yes":
                        self.invoke("--checkpoint", self.cp, "--proof-only", *(["--timeout", "1"] if outcome == "Timeout" else []))
                        before = self.cp.read_bytes()
                        self.calls.unlink(missing_ok=True)
                        args.append("--retest")
                    report = json.loads(self.invoke(*args, code=3 if infra else 0).stdout)
                    if before:
                        self.assertFalse(self.calls.exists())
                    self.assertEqual(len(report["results"]), 2)
                    for result in report["results"]:
                        self.assertEqual(result.get("infraError", False), infra)
                        self.assertEqual(result["testFailed"], failed)
                        self.assertEqual(result.get("testTimedOut", False), outcome == "Timeout")
                    self.assertEqual(report["summary"]["specGapKilledByTest"], 2 if failed else 0)
                    if infra:
                        self.assertIn("infra_error", report["gate"]["reasons"])
                        self.assertEqual(self.cp.read_bytes() if self.cp.exists() else b"", before)
                    elif row["Checkpoint"] == "Yes":
                        self.assertEqual(len(self.cp.read_text().splitlines()), 4 if before else 2)

    def test_interrupted_layer2(self):
        cmd = 'if grep -q "x > 10" "$TMT_MUTANT_FILE"; then kill -TERM "$PPID"; fi'
        p = self.invoke("--test-cmd", cmd, "-j1", "--checkpoint", self.cp,
                        "--after-failed-trial", "touch hook", code=143)
        self.assertEqual(json.loads(p.stdout)["summary"]["unevaluated"], 1)
        self.assertNotIn("--after-failed-trial hook", p.stderr)
        self.assertFalse((self.root / "hook").exists())
        self.assertFalse(self.cp.exists())

    def test_proof_search_paths(self):
        for name in ("cache", "other", "extra", "more"):
            (self.root / name).mkdir()
        checked = self.root / "cache/Dep.fst.checked"
        checked.write_text("a")
        (self.root / "other/Dep.fst.checked").write_text("a")
        args = ["--checkpoint", self.cp, "--fstar-args", "--include extra --include=more",
                "--test-cmd", "true", "--cache-dir"]
        self.invoke(*args, "cache")
        self.calls.unlink()
        (self.root / ".#Demo.fst").symlink_to("missing")
        (self.root / "._Demo.fst").write_text("ignored")
        (self.root / "cache/.old.checked").write_text("ignored")
        p = self.invoke(*args, "cache")
        self.assertEqual(json.loads(p.stdout)["summary"]["reusedFromCheckpoint"], 1)
        self.assertFalse(self.calls.exists())
        for cache, changed in (("other", None), ("cache", checked), ("cache", self.root / "extra/Dep.fst"),
                               ("cache", self.root / "more/Dep.fsti")):
            with self.subTest(cache=cache, changed=changed):
                if changed:
                    changed.write_text("b")
                self.calls.unlink(missing_ok=True)
                self.invoke(*args, cache, "--retest")
                self.assertTrue(self.calls.exists())
                contexts = [json.loads(line)["proofCtx"] for line in self.cp.read_text().splitlines()]
                self.assertEqual(len(set(contexts)), len(contexts))

    def test_proof_context(self):
        inc = self.root / "lib"
        inc.mkdir()
        dep = inc / "Dep.fst"
        interface = inc / "Dep.fsti"
        caller = self.root / "Caller.fst"
        for path in (dep, interface, caller):
            path.write_text("module " + path.stem + "\n")
        self.graph.write_text("Demo.fst.checked: lib/Dep.fst.checked\nlib/Dep.fst.checked:\nCaller.fst.checked: Demo.fst.checked\n")
        args = ["--checkpoint", self.cp, "-I", inc, "--check-dependents", "--test-cmd", "true"]
        self.invoke(*args)
        self.calls.unlink()
        for mode in ([], ["--report-only"]):
            self.assertEqual(json.loads(self.invoke(*args, *mode).stdout)["summary"]["reusedFromCheckpoint"], 1)
            self.assertFalse(self.calls.exists())
        for path in (dep, interface, caller, self.exe):
            with self.subTest(path=path.name):
                before = json.loads(self.cp.read_text().splitlines()[-1])["proofCtx"]
                path.write_text(path.read_text() + "\n")
                self.calls.unlink(missing_ok=True)
                self.invoke(*args, "--retest")
                self.assertTrue(self.calls.exists())
                self.assertNotEqual(json.loads(self.cp.read_text().splitlines()[-1])["proofCtx"], before)

    def test_checkpoint_executable_alias_and_drift(self):
        args = ["--checkpoint", self.cp]
        self.invoke(*args)
        self.calls.unlink()
        self.args[self.args.index(str(self.exe))] = "./fstar"
        self.assertEqual(json.loads(self.invoke(*args).stdout)["summary"]["reusedFromCheckpoint"], 1)
        self.assertFalse(self.calls.exists())
        sibling = self.root / "Sibling.fst"
        sibling.write_text("module Sibling\n")
        cmd = 'if grep -q "x > 10" "$TMT_MUTANT_FILE"; then echo changed >> Sibling.fst; fi'
        p = self.invoke(*args, "--test-cmd", cmd, code=1)
        self.assertIn("inputs changed", p.stderr)

    def test_reset_missing_executable(self):
        self.invoke("--checkpoint", self.cp)
        before = self.cp.read_bytes()
        for mode in ("unexecutable", "absent"):
            if mode == "absent":
                self.exe.unlink()
            else:
                self.exe.chmod(0o600)
            with self.subTest(mode=mode):
                self.invoke("--checkpoint", self.cp, "--checkpoint-reset-on-mismatch", code=1)
                self.assertEqual(self.cp.read_bytes(), before)

    def test_recursive_inputs(self):
        lib = self.root / "lib"
        nested = lib / "Foo/Bar.fst"
        nested.parent.mkdir(parents=True)
        nested.write_text("module Foo.Bar")
        args = ["--checkpoint", self.cp, "-I", "lib"]
        self.invoke(*args)
        for path, data in [(nested, "module Foo.Bar\n"), (lib / "fstar.include", "# roots\n Foo \n"),
                           (nested, "module Foo.Bar\n\n")]:
            path.write_text(data)
            with self.subTest(path=path):
                self.assertEqual(json.loads(self.invoke(*args).stdout)["summary"]["reusedFromCheckpoint"], 0)
        (lib / "fstar.include").unlink()
        self.assertIn("nested", self.invoke(*args, "--check-dependents", code=1).stderr)

    def test_missing_include(self):
        lib = self.root / "lib"
        lib.mkdir()
        (lib / "file").touch()
        (lib / "fstar.include").write_text("legacy\nfile/subdir\nactive\n")
        active = lib / "active"
        active.mkdir()
        args = ["--checkpoint", self.cp, "-I", "lib"]

        def reused():
            return json.loads(self.invoke(*args).stdout)["summary"]["reusedFromCheckpoint"]

        self.assertEqual(reused(), 0)
        self.assertEqual(reused(), 1)
        (lib / "legacy").mkdir()
        self.assertEqual(reused(), 0)
        self.assertEqual(reused(), 1)
        (active / "New.fst").write_text("module New\n")
        self.assertEqual(reused(), 0)

    def test_include_io_error(self):
        manifest = self.root / "fstar.include"
        (self.root / "loop").symlink_to("loop")
        manifest.write_bytes(b"# roots\r\n\r\n  loop/sub  \r\n")
        p = self.invoke(code=1)
        self.assertIn(str(manifest.resolve()) + ":3", p.stderr)
        self.assertIn("loop/sub", p.stderr)
        self.assertFalse(self.calls.exists())
        if hasattr(os, "geteuid") and os.geteuid() != 0:
            closed = self.root / "closed"
            closed.mkdir()
            self.addCleanup(closed.chmod, 0o700)
            closed.chmod(0)
            for entry in ("closed", "closed/sub"):
                manifest.write_text(f"# roots\n{entry}\n")
                p = self.invoke(code=1)
                self.assertIn(str(manifest.resolve()) + ":2", p.stderr)
                self.assertIn(f"'{entry}'", p.stderr)
                self.assertFalse(self.calls.exists())

    def test_move_workspace(self):
        import shutil
        self.invoke("--checkpoint", self.cp)
        with tempfile.TemporaryDirectory() as dest:
            for path in (self.cp, self.source, self.exe, self.graph):
                shutil.copy2(path, dest)
            args = [a if a != str(self.exe) else "./fstar" for a in self.args]
            report = subprocess.check_output([*args, "--quiet", "--checkpoint", self.cp.name], cwd=dest)
            self.assertEqual(json.loads(report)["summary"]["reusedFromCheckpoint"], 1)

    def test_drift_resume(self):
        self.source.write_text(SOURCE + "let g (x: int) = x >= 12\n")
        dep = self.root / "Dep.fst"
        dest = self.root / "known.json"
        for interrupt in (False, True):
            with self.subTest(interrupt=interrupt):
                previous = b'{"ctx":"other","id":"previous","verdictCode":1}\n'
                self.cp.write_bytes(previous)
                dep.write_text("module Dep\n")
                cmd = 'if grep -q "x > 10" "$TMT_MUTANT_FILE"; then echo changed >> Dep.fst; fi'
                if interrupt:
                    cmd += '; if grep -q "x > 12" "$TMT_MUTANT_FILE"; then kill -TERM "$PPID"; fi'
                args = ["-j1", "--checkpoint", self.cp, "--write-baseline", dest, "--test-cmd", cmd]
                p = self.invoke(*args, code=143 if interrupt else 1)
                self.assertIn("inputs changed", p.stderr)
                self.assertFalse(dest.exists())
                self.assertEqual(self.cp.read_bytes(), previous)
                dep.write_text("module Dep\n")
                p = self.invoke(*args, code=143 if interrupt else 1)
                self.assertIn("inputs changed", p.stderr)
                self.assertEqual(json.loads(p.stdout)["summary"]["reusedFromCheckpoint"], 0)
                self.assertEqual(self.cp.read_bytes(), previous)

    def test_missing_caller_rule(self):
        (self.root / "Caller.fst").touch()
        for rhs in ("", " Caller.fst.checked"):
            self.graph.write_text("Demo.fst.checked:" + rhs + "\n")
            with self.subTest(rhs=rhs):
                p = self.invoke("--check-dependents", "--checkpoint", self.cp, code=1)
                self.assertIn("Caller.fst", json.loads(p.stdout)["baselineError"])
                self.assertFalse(self.cp.exists())

    def test_dep_kill_status(self):
        self.exe.write_text(STUB.replace('if [ "$1" = --dep ]; then', 'if [ "$1" = --dep ]; then exit 137;'))
        p = self.invoke(code=1)
        self.assertIn("137", json.loads(p.stdout)["baselineError"])

    def test_target_cwd(self):
        (self.root / "tool").touch()
        self.exe.write_text(STUB.replace("for last", '''test -f tool || exit 1
for arg do
    if [ "$previous" = --z3exe ]; then test -f "$arg" || exit 1; fi
    previous=$arg
done
for last'''))
        p = self.invoke("--check-dependents", "--fstar-args", "--z3exe ./tool")
        self.assertEqual(json.loads(p.stdout)["summary"]["specGap"], 1)

    def test_implicit_caller(self):
        (self.root / "sub").mkdir()
        self.source.rename(self.root / "sub/Demo.fst")
        self.args[-1] = "sub/Demo.fst"
        (self.root / "Caller.fst").touch()
        self.graph.write_text("sub/Demo.fst.checked:\nCaller.fst.checked: sub/Demo.fst.checked\n")
        report = json.loads(self.invoke("--check-dependents").stdout)
        self.assertIn("1 dependent", report["results"][0]["detail"])

    def test_solver_startup(self):
        failure = '  - Unexpected output from Z3:\n      "Killed"\n  - Could not run Z3 from solver'
        for diagnostic, code in [(failure, 3), ("Z3 could not prove the query", 0)]:
            self.exe.write_text(STUB.replace('for last', f"""case "$*" in *worker-*) echo '{diagnostic}' >&2; exit 1;; esac\nfor last"""))
            p = self.invoke(code=code)
            self.assertEqual(json.loads(p.stdout)["summary"]["proofKilled"], int(code == 0))

    def test_fstar_diagnostics(self):
        (self.root / "Caller.fst").touch()
        self.graph.write_text("Demo.fst.checked:\nCaller.fst.checked: Demo.fst.checked\n")
        triggers = {"Baseline": "*", "Fast": "*--admit_except*", "Full": "*worker-*/Demo.fst",
                    "Dependent": "*worker-*/Caller.fst"}
        with open("verification/pict/fstar-diagnostics.tsv") as table:
            for row in csv.DictReader(table, delimiter="\t"):
                with self.subTest(row=row):
                    stage, prelude, diag = row["Stage"], row["Prelude"], row["Diagnostic"]
                    output = ""
                    if prelude != "None":
                        output += "printf '  Creating new z3proc /private/home/z3\\r\\n'\n"
                    if prelude == "Long":
                        output += "printf 'Creating new z3proc %09000d\\n' 0\n"
                    if diag == "Error":
                        output += "printf 'warning\\n* Error 19 at Demo.fst(2,1)\\r\\n* Error 20' >&2\n"
                    elif diag == "Plain":
                        output += "printf 'type mismatch' >&2\n"
                    elif diag == "OOM":
                        output += "printf '* Error 19\\n' >&2\nprintf 'Z3 out of memory\\n'\n"
                    self.exe.write_text(STUB.replace("for last", f'case "$*" in {triggers[stage]})\n'
                                                     f'{output}exit 1;; esac\nfor last'))
                    opts = {"Dependent": ["--check-dependents"], "Full": ["--no-fast-stage"]}.get(stage, [])
                    p = self.invoke(*opts, code=3 if diag == "OOM" else int(stage == "Baseline"))
                    self.assertNotIn("Creating new z3proc", p.stdout + p.stderr)
                    self.assertNotIn("/private/home", p.stdout + p.stderr)
                    data = json.loads(p.stdout)
                    if diag == "OOM":
                        self.assertTrue(data["results"][0]["infraError"])
                        continue
                    detail = data["baselineError"] if stage == "Baseline" else data["results"][0]["detail"]
                    if diag == "Error":
                        self.assertTrue(detail.endswith("* Error 19 at Demo.fst(2,1)"), detail)
                    elif diag == "Plain":
                        self.assertTrue(detail.endswith("type mismatch"), detail)
                    elif diag == "Empty":
                        self.assertIn("verif", detail)

    def test_solver_crash(self):
        for stage, trigger, channel in [(1, '*--admit_except*', '>&2'), (2, '*worker-*/Demo.fst', ''),
                                        (3, '*worker-*/Caller.fst', '>&2')]:
            with self.subTest(stage=stage):
                if stage == 3:
                    (self.root / "Caller.fst").touch()
                    self.graph.write_text("Demo.fst.checked:\nCaller.fst.checked: Demo.fst.checked\n")
                diagnostic = "failed {reason-unknown=killed}" if stage == 2 else "Z3 process killed by signal 9"
                self.exe.write_text(STUB.replace('for last', f'case "$*" in {trigger}) '
                    f'printf "%09000d\\n{diagnostic}\\n" 0 {channel}; exit 1;; esac\nfor last'))
                opts = ["--check-dependents"] if stage == 3 else ["--no-fast-stage"] if stage == 2 else []
                p = self.invoke(*opts, "--checkpoint", self.cp, code=3)
                self.assertTrue(json.loads(p.stdout)["results"][0]["infraError"])
                self.assertFalse(self.cp.exists())

    def test_invalid_args_stderr(self):
        with self.source.open("ab") as err:
            p = subprocess.run([*self.args, "--bad-option"], cwd=self.root, stderr=err)
        self.assertEqual(p.returncode, 1)
        self.assertEqual(self.source.read_text(), SOURCE)

    def test_reverse_baseline(self):
        for name in ("Caller", "Broken"):
            (self.root / (name + ".fst")).write_text("module " + name + "\n")
        (self.root / "cache").mkdir()
        (self.root / "cache/Demo.fst.checked").write_text("checked")
        for cache in ([], ["--cache-dir", "cache"]):
            with self.subTest(cache=cache):
                self.graph.write_text("Demo.fst.checked:\nCaller.fst.checked: Demo.fst.checked\nBroken.fst.checked: Caller.fst.checked\n")
                report = json.loads(self.invoke("--check-dependents", *cache, code=1).stdout)
                self.assertEqual(report["evaluation"], "baseline-failed")
                self.assertIn("Broken.fst", report["baselineError"])
                self.assertNotIn("--admit_except", self.calls.read_text())
                self.graph.write_text("Demo.fst.checked:\nCaller.fst.checked:\nBroken.fst.checked:\n")
                self.invoke("--check-dependents", *cache)
                self.calls.unlink()
        self.assertEqual(len(list((self.root / "cache").iterdir())), 1)

    def test_missing_target(self):
        (self.root / "Caller.fst").write_text("module Caller\n")
        self.graph.write_text("Caller.fst.checked:\n")
        for flags in ([], ["--quiet"]):
            with self.subTest(flags=flags):
                p = self.invoke("--check-dependents", *flags, code=1)
                self.assertIn("Demo.fst", json.loads(p.stdout)["baselineError"])
                self.assertNotIn("--admit_except", self.calls.read_text())

    def test_downstream_timeout(self):
        (self.root / "Caller.fst").write_text("module Caller\n")
        self.graph.write_text("Demo.fst.checked:\nCaller.fst.checked: Demo.fst.checked\n")
        self.exe.write_text(STUB.replace('case "$last" in', 'case "$last" in\n  */Caller.fst) '
                                         'case "$*" in *dependent-cache*) sleep 10.6 ;; esac ;;'))
        p = self.invoke("--check-dependents", timeout=60)
        self.assertIn("auto-scaling per-trial timeout", p.stderr)
        self.assertGreater(int(re.search(r"auto-scaling per-trial timeout to (\d+)s", p.stderr)[1]), 30)

    def test_many_target_directories(self):
        files = []
        for i in range(49):
            path = self.root / f"dir{i}" / f"M{i}.fst"
            path.parent.mkdir()
            path.touch()
            files.append(path)
        self.invoke(*files)
        calls = [line for line in self.calls.read_text().splitlines() if "baseline-cache" in line]
        self.assertEqual(len(calls), 50)
        self.assertTrue(all(line.count("--include ") == 50 for line in calls))
        trials = [line for line in self.calls.read_text().splitlines() if "--admit_except" in line]
        self.assertTrue(trials)
        self.assertTrue(all(line.count("--include ") == 51 for line in trials))

    def test_cycle_is_not_a_capacity_failure(self):
        (self.root / "Dep.fst").touch()
        self.graph.write_text("Demo.fst.checked: Dep.fst.checked\nDep.fst.checked: Demo.fst.checked\n")
        p = self.invoke(code=1)
        self.assertIn("cycle", json.loads(p.stdout)["baselineError"])
        self.assertNotIn("baseline-cache", self.calls.read_text())

    def test_limits(self):
        names = [f"M{i}.fst" for i in range(1024)]
        for name in names[:65]:
            (self.root / name).touch()
        edges = ["Demo.fst.checked:"] + [n + ".checked" for n in names[:64]]
        self.graph.write_text(" ".join(edges + [edges[-1]]) + "\n" + "".join(n + ".checked:\n" for n in names[:65]))
        self.invoke("--check-dependents")
        self.graph.write_text(" ".join(edges + [names[64] + ".checked"]) + "\n")
        self.assertIn("limit", self.invoke("--check-dependents", code=1).stderr)
        self.calls.unlink()
        p = self.invoke(names[2], names[1])
        self.assertIn("warning:", p.stderr)
        self.assertIn("edge limit", p.stderr)
        order = [Path(line.split()[-1]).name for line in self.calls.read_text().splitlines()
                 if "baseline-cache" in line]
        self.assertEqual(order, ["Demo.fst", names[2], names[1]])
        for name in names[65:512]:
            (self.root / name).touch()
        self.graph.write_text("Demo.fst.checked:\n" + "".join(n + ".checked:\n" for n in names[:512]))
        self.assertIn("node limit", self.invoke().stderr)
        self.graph.write_text("Demo.fst.checked:\n")
        self.assertIn("M", self.invoke("--check-dependents", code=1).stderr)
        self.assertIn("M511.fst", self.calls.read_text())
        for name in names[512:]:
            (self.root / name).touch()
        self.assertIn("sibling", self.invoke("--check-dependents", code=1).stderr)

    def test_paths(self):
        (self.root / "dir").mkdir()
        self.invoke("--checkpoint", "cp.jsonl", "--write-baseline", "dir/../cp.jsonl", code=1)
        self.assertFalse(self.cp.exists())
        self.cp.write_text("unchanged")
        os.link(self.cp, self.root / "alias")
        for opt in ("--baseline", "--write-baseline"):
            self.assertIn("colli", self.invoke("--checkpoint", self.cp, opt, "alias", code=1).stderr)
        for fmt in ("json", "jsonl", "sarif", "markdown", "text"):
            with self.cp.open("a") as out:
                p = subprocess.run([*self.args, "--format", fmt, "--checkpoint", "alias"],
                                   cwd=self.root, stdout=out, stderr=subprocess.PIPE)
                self.assertEqual(p.returncode, 1, p.stderr)
        self.assertEqual(self.cp.read_text(), "unchanged")
        self.assertFalse(self.calls.exists())
        sentinel = self.root / "known.json.tmp"
        sentinel.write_text("untouched")
        args = ["--baseline", "known.json", "--write-baseline", "known.json"]
        self.invoke(*args)
        self.assertEqual(sentinel.read_text(), "untouched")
        jobs = [subprocess.Popen([*self.args, *args], cwd=self.root, stdout=subprocess.DEVNULL,
                                 stderr=subprocess.PIPE) for _ in range(4)]
        for job in jobs:
            _, err = job.communicate(timeout=15)
            self.assertEqual(job.returncode, 0, err)
        self.assertIn("findings", json.loads((self.root / "known.json").read_text()))

    def test_redirected_stderr(self):
        self.invoke("--checkpoint", self.cp)
        original = self.cp.read_bytes().rstrip(b"\n")
        self.calls.unlink()
        for opt in ("--checkpoint", "--write-baseline", "--baseline", "--baseline-in"):
            self.cp.write_bytes(original)
            with self.subTest(opt=opt), self.cp.open("ab") as err:
                p = subprocess.run([*self.args, opt, self.cp], cwd=self.root, stderr=err,
                                   stdout=subprocess.PIPE, timeout=15)
                self.assertEqual(p.returncode, 1)
                self.assertEqual(self.cp.read_bytes(), original)
                self.assertFalse(self.calls.exists())

    def test_input_aliases(self):
        with open("verification/pict/output-alias.tsv") as table:
            for row in csv.DictReader(table, delimiter="\t"):
                with self.subTest(row=row):
                    kind, output, alias = row.values()
                    path = self.root / {"Target": "Demo.fst", "Interface": "Demo.fsti", "Lock": "out.lock",
                                        "Verifier": "fstar", "Config": "targeted-mutation-fstar.json"}.get(kind, "in.json")
                    original = SOURCE.encode() if kind == "Target" else b'{"results":[],"findings":[]}'
                    if kind == "Verifier":
                        original = STUB.encode()
                    if kind == "Config":
                        original = b"{}"
                    path.write_bytes(original)
                    dest = self.root / "alias"
                    dest.unlink(missing_ok=True)
                    if alias == "Direct":
                        dest = path
                    elif alias == "Hard":
                        os.link(path, dest)
                    else:
                        dest.symlink_to(path)
                    args = list(self.args)
                    if kind == "Lock" and output != "BaselineOut":
                        args += ["--write-baseline", "out"]
                    if kind == "Config":
                        args.remove("--no-config")
                    flag = {"CFile": "--c-file", "CheckpointInput": "--checkpoint-input", "Prior": "--skip-killed-from",
                            "Baseline": "--baseline-in"}.get(kind)
                    if flag:
                        args += [flag, path]
                    if output in ("Checkpoint", "BaselineOut"):
                        args += ["--checkpoint" if output == "Checkpoint" else "--write-baseline", dest]
                    with dest.open("ab") as fd:
                        r = subprocess.run(args, cwd=self.root, timeout=15,
                                           stdout=fd if output == "Stdout" else subprocess.PIPE,
                                           stderr=fd if output == "Stderr" else subprocess.PIPE)
                    self.assertEqual(path.read_bytes(), original)
                    self.assertEqual(dest.read_bytes(), original)
                    self.assertEqual(r.returncode, 1)
                    if r.stderr is not None:
                        self.assertIn(b"collision", r.stderr)
                    self.assertFalse(self.calls.exists())

    def test_partial_graph(self):
        (self.root / "Broken.fst").write_text(SOURCE.replace("Demo", "Broken"))
        self.exe.write_text(STUB.replace("*/Broken.fst)", "*Broken.fst)"))
        p = self.invoke("Broken.fst", code=1)
        self.assertIn("Broken.fst", json.loads(p.stdout)["baselineError"])
        self.assertNotIn("--admit_except", self.calls.read_text())

    def test_include_overlay(self):
        lib = self.root / "lib"
        lib.mkdir()
        for name in ("Caller.fst", "Caller.fsti", "Mid.fsti"):
            (lib / name).touch()
        self.graph.write_text("Demo.fst.checked:\nlib/Mid.fsti.checked: Demo.fst.checked\n"
                              "lib/Caller.fst.checked: lib/Mid.fsti.checked\n")
        self.exe.write_text(STUB.replace('case "$last" in', '''case "$last" in
  */Caller.fst)
    test -f Demo.fst && test -f Caller.fsti && test -f Mid.fsti || exit 1
    test "$PWD" != "$root" || exit 1
    grep -q "x > 10" Demo.fst && exit 1
    exit 0 ;;'''))
        self.args[self.args.index(str(self.exe))] = "./fstar"
        (self.root / "A.fst").symlink_to(self.source)
        self.args.append("A.fst")
        for extra in ("--include lib", "--include=lib"):
            with self.subTest(extra=extra):
                self.calls.unlink(missing_ok=True)
                report = json.loads(self.invoke("--check-dependents", "--fstar-args", extra).stdout)
                self.assertEqual(report["summary"]["proofKilled"], 1)
                calls = self.calls.read_text().splitlines()
                self.assertTrue(all(f"--include {lib.resolve()}" in line for line in calls))
                self.assertEqual(sum(line.endswith("/Caller.fst") and not line.startswith("--dep") for line in calls), 2)

    def test_alias_filters(self):
        alias = self.root / "Z.fst"
        alias.symlink_to(self.source)
        self.source.write_text(SOURCE + "let g (x: int) = x >= 12\n")
        for name in (self.source, alias):
            with self.subTest(name=name):
                args = ["./Demo.fst", name]
                r = self.invoke(*args, "--lines", f"{name}:2")
                self.assertEqual(json.loads(r.stdout)["summary"]["total"], 1)
                other = self.root / "Other.fst"
                other.write_text(SOURCE.replace("Demo", "Other"))
                r = self.invoke(*args, other, "--exclude", name.name if name == alias else name)
                self.assertEqual(json.loads(r.stdout)["summary"]["total"], 1)

    def test_duplicate_directory_limit(self):
        for i in range(520):
            (self.root / f"M{i}.fst").touch()
        subprocess.run([BIN, "list", ".", str(self.root)], cwd=self.root, check=True, capture_output=True)

    def test_worker_death(self):
        self.source.write_text(SOURCE + "let g (x: int) = x >= 10\n")
        # The command and a grandchild ignore TERM and have no release protocol.
        # Check the descriptors as well as the parent's independent read guard.
        (self.root / "probe.py").write_text("""import os, signal, stat, time
from pathlib import Path
pipes = []
for fd in range(3, 64):
    try:
        if stat.S_ISFIFO(os.fstat(fd).st_mode):
            pipes.append(fd)
    except OSError:
        pass
pid = os.getpid()
Path(f"pipes-{pid}").write_text(str(pipes))
worker = os.getppid()
signal.signal(signal.SIGTERM, signal.SIG_IGN)
child = os.fork()
if child:
    Path(f"group-{pid}").write_text(str(child))
    if worker > 1:
        os.kill(worker, signal.SIGKILL)
time.sleep(10)
""")
        cmd = 'if grep -q "x > 10" "$TMT_MUTANT_FILE"; then exec python3 probe.py; fi'
        p = self.invoke("--test-cmd", cmd, "-j2", code=3, timeout=8)
        groups = list(self.root.glob("group-*"))
        self.assertEqual(len(groups), 2)
        for group in groups:
            for pid in (int(group.name.split("-")[1]), int(group.read_text())):
                with self.assertRaises(ProcessLookupError, msg=f"orphan {pid}"):
                    os.kill(pid, 0)
        self.assertEqual([f.read_text() for f in self.root.glob("pipes-*")], ["[]", "[]"])
        self.assertIn("infra_error", json.loads(p.stdout)["gate"]["reasons"])

    def test_checkpoint_replaced(self):
        self.source.write_text(SOURCE + "let g (x: int) = x >= 12\n")
        cmd = 'if grep -q "x > 12" "$TMT_MUTANT_FILE"; then mv cp.jsonl saved; echo sentinel > cp.jsonl; fi'
        p = self.invoke("-j1", "--checkpoint", self.cp, "--test-cmd", cmd, code=1)
        self.assertIn("checkpoint_write_failed", json.loads(p.stdout)["gate"]["reasons"])
        self.assertEqual(self.cp.read_bytes(), b"sentinel\n")
        self.assertEqual(len((self.root / "saved").read_text().splitlines()), 1)

    def test_lock_replacement(self):
        import fcntl
        self.source.write_text(SOURCE + "let g (x: int) = x >= 12\n")
        dest = self.root / "merged.json"
        lock = self.root / "merged.json.lock"
        lock.write_bytes(b'{"ctx":"stale","id":"old","verdictCode":1}\n')
        before = lock.read_bytes()
        with lock.open("rb") as handle:
            fcntl.flock(handle, fcntl.LOCK_EX)
            jobs = [subprocess.Popen([*self.args, "--lines", f"Demo.fst:{line}", "--write-baseline", dest],
                                     cwd=self.root, stdout=subprocess.PIPE, stderr=subprocess.PIPE) for line in (2, 3)]
            try:
                deadline = time.monotonic() + 10
                while time.monotonic() < deadline:
                    if self.calls.exists() and self.calls.read_text().count("--admit_except") >= 2:
                        break
                    time.sleep(0.02)
                self.assertTrue(all(job.poll() is None for job in jobs))
                self.invoke("--checkpoint", lock, "--checkpoint-reset-on-mismatch", code=1)
                self.invoke("--write-baseline", lock, code=1)
                self.assertEqual(lock.read_bytes(), before)
                self.assertEqual(os.fstat(handle.fileno()).st_ino, lock.stat().st_ino)
            finally:
                fcntl.flock(handle, fcntl.LOCK_UN)
                for job in jobs:
                    _, err = job.communicate(timeout=15)
                    self.assertEqual(job.returncode, 0, err)
        self.assertEqual(len(json.loads(dest.read_text())["findings"]), 2)

    def test_concurrent_scopes(self):
        n = 8
        self.source.write_text("module Demo\n" + "".join(f"let f{i} (x: int) = x >= {i}\n" for i in range(n)))
        dest = self.root / "merged.json"
        jobs = [subprocess.Popen([*self.args, "--lines", f"Demo.fst:{i+2}", "--baseline", dest,
                                  "--write-baseline", dest], cwd=self.root, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                for i in range(n)]
        for job in jobs:
            _, err = job.communicate(timeout=30)
            self.assertEqual(job.returncode, 0, err)
        self.assertEqual(len(json.loads(dest.read_text())["findings"]), n)

    @unittest.skipUnless(sys.platform == "darwin", "macOS output path comparison")
    def test_case_collision(self):
        if not (self.root / "demo.fst").exists():
            self.skipTest("case-sensitive volume")
        p = self.invoke("--checkpoint", "cp.jsonl", "--write-baseline", "CP.jsonl", code=1)
        self.assertIn("collision", p.stderr)
        self.assertFalse(self.cp.exists())

    def test_late_collision(self):
        baseline = self.root / "known.json"
        self.invoke("--write-baseline", baseline)
        before = baseline.read_bytes()
        cmd = 'if grep -q "x > 10" "$TMT_MUTANT_FILE"; then ln known.json cp.jsonl; fi'
        p = self.invoke("--checkpoint", self.cp, "--write-baseline", baseline, "--test-cmd", cmd, code=1)
        self.assertIn("collision", p.stderr)
        self.assertTrue(self.cp.samefile(baseline))
        self.assertEqual(baseline.read_bytes(), before)

    def test_baseline_mode(self):
        path = self.root / "known.json"
        for initial in (None, 0o604):
            with self.subTest(initial=initial):
                if initial is not None:
                    path.chmod(initial)
                subprocess.run([*self.args, "--write-baseline", path], cwd=self.root, capture_output=True,
                               check=True, umask=0o027, timeout=15)
                self.assertEqual(path.stat().st_mode & 0o777, initial or 0o640)

    def test_index_growth(self):
        self.source.write_text("module Demo\n" + "".join(f"let f{i} (x: int) = x >= {i}\n" for i in range(150)))
        args = [BIN, "list", "--format", "json", "--only-rule", "infix-cmp-boundary/v1", "Demo.fst"]
        candidates = json.loads(subprocess.check_output(args, cwd=self.root))["candidates"]
        self.assertEqual(len(candidates), 150)
        prior = self.root / "prior.json"
        rows = [dict(id=m["id"], fileHash=h, verdict="proof_killed")
                for m in candidates for h in ("0000000000000000", m["fileHash"])]
        prior.write_text(json.dumps({"results": rows + rows[::-1]}))
        p = self.invoke("--skip-killed-from", prior)
        self.assertEqual(json.loads(p.stdout)["summary"]["skippedFromPriorReport"], 150)
        self.assertFalse(self.calls.exists())

    def test_duplicate_and_eta(self):
        self.source.write_text(SOURCE + "let g (x: int) = x >= 11\nlet h (x: int) = x >= 12\n")
        args = ["--checkpoint", self.cp, "--test-cmd", "sleep 0.23", "-j1"]
        report = json.loads(self.invoke(*args, ".", "./Demo.fst").stdout)
        self.assertEqual(report["summary"]["total"], 3)
        first = json.loads(self.cp.read_text().splitlines()[0])
        self.cp.write_text(json.dumps(first) + "\n" + json.dumps(dict(first, detail="latest")) + "\n")
        p = self.invoke(*args)
        self.assertEqual(json.loads(p.stdout)["results"][0]["detail"], "latest")
        elapsed, left = re.search(r"([0-9.]+)s elapsed, ~([0-9.]+)s left", p.stderr).groups()
        self.assertEqual(elapsed, left, p.stderr)
        self.source.write_text(self.source.read_text() + "let ignored (x: int) = x >= 13 // tmt:ignore reason\n")
        listing = subprocess.check_output([BIN, "list", "--format", "json", "Demo.fst"], cwd=self.root)
        prior = self.root / "prior.json"
        m = json.loads(listing)["candidates"][0]
        prior.write_text(json.dumps({"results": [dict(id=m["id"], fileHash=m["fileHash"], verdict="proof_killed")]}))
        p = self.invoke("--skip-killed-from", prior, "--test-cmd", "sleep 0.23", "-j2")
        self.assertIn("2 to run, 1 prior-report, 1 ignored", p.stderr)
        elapsed, left = re.search(r"([0-9.]+)s elapsed, ~([0-9.]+)s left", p.stderr).groups()
        self.assertEqual(elapsed, left, p.stderr)


if __name__ == "__main__":
    unittest.main()
