"""Exit codes, gates, and strict project configuration, without requiring F*."""
from concurrent.futures import ThreadPoolExecutor
import csv
import json
import os
import re
import signal
import stat
from pathlib import Path
import subprocess
import sys
import tempfile

BIN = str(Path(sys.argv[1]).resolve())
# The same program, built from tests/signal_at_exit.c.
SIGNAL_BIN = str(Path(sys.argv[2]).resolve()) if len(sys.argv) > 2 else None
PICT = Path("verification/pict")
# Seconds. Only the binding `slow` may exceed it, even on a busy machine.
TIMEOUT = "8"

# The stub F* picks each mutant's fate from the binding named by --admit_except.
STUB = """#!/bin/sh
case " $* " in
  *Demo.killed*) echo "(Error 19) assertion failed" >&2; exit 1 ;;
  *Demo.slow*) sleep 90 ;;
  *Demo.crash*) kill -SEGV $$ ;;
esac
exit 0
"""


def run(cwd, *args):
    return subprocess.run([BIN, *args], cwd=cwd, capture_output=True, text=True, timeout=120)


def write(path, text):
    path.write_text(text)
    return path


def make_unusable(path, kind):
    """Puts something at `path` that exists but is not a regular file."""
    if kind == "Directory":
        path.mkdir()
    elif kind == "Fifo":
        os.mkfifo(path)
    else:
        path.symlink_to(path.parent / "no-such-target")


def sarif_failures(res):
    invocation = json.loads(res.stdout)["runs"][0]["invocations"][0]
    assert not invocation["executionSuccessful"], invocation
    return {n["descriptor"]["id"] for n in invocation["toolExecutionNotifications"]}


def check_gate(row):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        names = ["killed", "killed2"]
        names += ["gap"] if row["Gap"] != "None" else []
        names += ["slow"] if row["Timeout"] == "Yes" else []
        names += ["crash"] if row["Crash"] == "Yes" else []
        write(root / "Demo.fst", "module Demo\n" + "".join(
            f"let {n} (x: int) : bool = x >= 10\n" for n in names))
        write(root / "fstar", STUB).chmod(0o755)
        common = ["analyze", "--no-config", "--proof-only", "--fstar", str(root / "fstar"),
                  "--only-rule", "infix-cmp-boundary/v1", "--timeout", TIMEOUT, "--kill-grace", "0",
                  "-j", row["Workers"]]
        if row["Gap"] == "Suppressed":
            res = run(root, *common, "--fn", "gap", "--no-fail-on-gaps", "--write-baseline", "known.json", "Demo.fst")
            assert res.returncode == 0, res.stderr
            common += ["--baseline", "known.json"]
        baseline_fails = row["BaselineIn"] not in ("None", "Missing")
        if row["BaselineIn"] == "Damaged":
            (root / "bad.json").write_bytes(b'{"findings": [\0]}')
        elif baseline_fails:
            make_unusable(root / "bad.json", row["BaselineIn"])
        # With the longest file name there is no room for a temporary file next to it.
        checkpoint = root / ("c" * 249 + ".jsonl" if row["Checkpoint"] == "ResetFailed" else "cp.jsonl")
        unusable = row["Checkpoint"] in ("Directory", "Fifo", "Dangling")
        if row["Checkpoint"] == "Unwritable":
            common += ["--checkpoint", "missing/dir/cp.jsonl"]
        elif row["Checkpoint"] != "None":
            common += ["--checkpoint", checkpoint.name]
        if unusable:
            make_unusable(checkpoint, row["Checkpoint"])
        elif row["Mode"] != "Run" or row["Checkpoint"] in ("Unreadable", "Damaged", "ResetFailed"):
            res = run(root, *common, "--no-fail-on-gaps", "Demo.fst")
            assert res.returncode == (3 if row["Crash"] == "Yes" else 0), res.stderr
            lines = checkpoint.read_text().splitlines(True)
            killed = [i for i, line in enumerate(lines) if "proof_killed" in line]
            if row["Checkpoint"] == "Damaged":
                lines[killed[1]] = lines[killed[1]].replace('"verdictCode":1,', '"verdictCode":9,')
            if row["Mode"] == "ReportPartial":
                del lines[killed[0]]
            write(checkpoint, "".join(lines))
            if row["Checkpoint"] == "Unreadable":
                checkpoint.chmod(0o200)
            if row["Checkpoint"] == "ResetFailed":
                write(checkpoint, '{"ctx":"stale","id":"tmt-1","verdictCode":1}\n' + "".join(lines))
                common += ["--checkpoint-reset-on-mismatch"]
        if row["BaselineIn"] != "None":
            common += ["--baseline", "bad.json" if baseline_fails else "absent.json"]
        if row["Mode"] != "Run":
            common += ["--report-only"]
        flags = {"Default": [], "FailOnGaps": ["--fail-on-gaps"], "NoFailOnGaps": ["--no-fail-on-gaps"]}[row["GapFlag"]]
        flags += ["--fail-on-spec-gaps"] if row["SpecFlag"] == "On" else []
        flags += ["--fail-on-timeout"] if row["TimeoutFlag"] == "On" else []
        flags += {"None": [], "Met": ["--min-completion-rate", "1"],
                  "Missed": ["--min-completion-rate", "100"]}[row["MinRate"]]
        flags += {"None": [], "Ok": ["--write-baseline", "out.json"],
                  "Unwritable": ["--write-baseline", "missing/dir/out.json"]}[row["BaselineOut"]]
        res = run(root, *common, *flags, "--format", row["Format"].lower(), "Demo.fst")
        report = json.loads(res.stdout)

        reasons = set()
        if row["BaselineOut"] == "Unwritable":
            reasons.add("baseline_write_failed")
        if row["Crash"] == "Yes" and row["Mode"] == "Run":
            reasons.add("infra_error")
        if row["Checkpoint"] == "Unreadable" or unusable:
            reasons.add("checkpoint_read_failed")
        if row["Checkpoint"] in ("Unwritable", "ResetFailed") or (unusable and row["Mode"] == "Run"):
            reasons.add("checkpoint_write_failed")
        lost = row["Mode"] != "Run" and (row["Checkpoint"] == "Unreadable" or unusable)  # nothing is left to report
        if row["Mode"] != "Run" and (row["Mode"] == "ReportPartial" or row["Crash"] == "Yes" or
                                     row["Checkpoint"] != "Ok"):
            reasons.add("unevaluated")
        if row["Timeout"] == "Yes" and row["TimeoutFlag"] == "On" and not lost:
            reasons.add("timeout")
        if row["MinRate"] == "Missed" or (lost and row["MinRate"] == "Met"):
            reasons.add("min_completion_rate")
        if row["Gap"] == "Open" and not lost and row["GapFlag"] != "NoFailOnGaps":
            reasons.add("unsuppressed_gaps")
        if row["Gap"] == "Open" and not lost and row["SpecFlag"] == "On":
            reasons.add("unsuppressed_spec_gaps")
        if baseline_fails:  # stops before the first trial
            failed = {"checkpoint_read_failed"} | ({"checkpoint_write_failed"} if row["Checkpoint"] == "ResetFailed" else set())
            reasons = reasons & failed | {"baseline_read_failed", "unevaluated"}
            assert "failed to load baseline file 'bad.json'" in res.stderr, res.stderr
            assert not (root / "out.json").exists()
        incomplete = reasons & {"infra_error", "unevaluated", "timeout", "min_completion_rate"}
        if reasons & {"baseline_read_failed", "baseline_write_failed", "checkpoint_read_failed", "checkpoint_write_failed"}:
            want = 1
        elif incomplete:
            want = 3
        else:
            want = 2 if reasons else 0
        assert res.returncode == want, (want, res.returncode, report, res.stderr)
        if unusable:  # neither replaced nor written through
            assert not checkpoint.is_file() and not (root / "no-such-target").exists()
        if row["Format"] == "Sarif":
            invocation = report["runs"][0]["invocations"][0]
            ids = {n["descriptor"]["id"] for n in invocation.get("toolExecutionNotifications", [])}
            expected = {"tmt/" + r.replace("_", "-") for r in reasons
                        if r not in ("infra_error", "unevaluated", "unsuppressed_gaps", "unsuppressed_spec_gaps")}
            if reasons & {"infra_error", "unevaluated"}:
                expected.add("tmt/incomplete")
            assert ids == expected, (expected, invocation)
            assert invocation["executionSuccessful"] == (want in (0, 2)) == (not ids), (want, invocation)
            return
        gate = report["gate"]
        assert set(gate["reasons"]) == reasons and len(gate["reasons"]) == len(reasons), (reasons, gate)
        assert gate["exitCode"] == want and gate["passed"] == (want == 0), gate
        assert gate["failOnGaps"] == (row["GapFlag"] != "NoFailOnGaps"), gate
        assert report["evaluation"] == ("incomplete" if incomplete else "complete"), report["evaluation"]
        summary = report["summary"]
        if row["Mode"] == "Run" and not baseline_fails:
            assert summary["timeout"] == (row["Timeout"] == "Yes"), summary
            assert summary.get("infraError", 0) == (row["Crash"] == "Yes"), summary
        if row["Checkpoint"] == "Damaged" and not baseline_fails:
            assert "damaged record" in res.stderr, res.stderr
            evaluated = len(names) - (row["Crash"] == "Yes")
            reused = evaluated - 1 - (row["Mode"] == "ReportPartial")
            assert report["summary"]["reusedFromCheckpoint"] == reused, report["summary"]


DEFECTS = {
    "None": ('"z3rlimit": 20', None),
    "UnknownKey": ('"bogusOption": "SECRET42"', "unknown config key \"bogusOption\""),
    "DuplicateKey": ('"retest": false, "retest": false', "duplicate config key \"retest\""),
    "WrongType": ('"timeout": "SECRET42"', "invalid timeout"),
    "Negative": ('"timeout": -5', "invalid timeout"),
    "TooLarge": ('"baselineTimeout": 4294967297', "invalid baselineTimeout"),
    "Null": ('"concurrency": null', "invalid concurrency"),
    "Nested": ('"include": {"a": "SECRET42"}', "invalid include"),
    "BadEnum": ('"testMode": "SECRET42"', "invalid testMode"),
    "TrailingComma": ('"retest": false,', "invalid JSON"),
    "TrailingData": ('"retest": false', "invalid JSON"),
    "Truncated": ('"retest": false', "invalid JSON"),
    "Empty": ("", "invalid JSON"),
    "ShortEscape": (r'"fstarArgs": "\u12"', "invalid string escape or UTF-8"),
    "LoneSurrogate": (r'"cFile": "\uDE00\uD83D"', "invalid string escape or UTF-8"),
    "InvalidUtf8": ('"cFile": "\udcff"', "invalid string escape or UTF-8"),
    "Surrogates": (r'"cFile": "\uD83D\uDE00.c"', None),
    "Bom": ('"z3rlimit": 20', None),
    "Directory": ("", "is not a regular file"),
}


def check_config(row):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        write(root / "M.fst", "module M\nlet f (x: int) : bool = x >= 10\n")
        defect, message = DEFECTS[row["Defect"]]
        neighbor = {"None": [], "String": ['"fstarArgs": "--x bogusOption"'],
                    "List": ['"exclude": ["timeout", "retest"]']}[row["Neighbor"]]
        # A trailing comma is only a defect at the end of the object.
        first = row["Place"] == "First" and row["Defect"] != "TrailingComma"
        text = "{" + ", ".join([defect] + neighbor if first else neighbor + [defect]) + "}"
        text = {"TrailingData": text + " {}", "Truncated": text[:-1], "Empty": ""}.get(row["Defect"], text)
        config = root / f"targeted-mutation-{row['File']}.json"
        if row["Defect"] == "Directory":
            config.mkdir()
        else:
            text = ("\ufeff" if row["Defect"] == "Bom" else "") + text
            config.write_bytes(text.encode("utf-8", "surrogateescape"))
        flags = (["--quiet"] if row["Quiet"] == "On" else []) + (["--no-config"] if row["Bypass"] == "NoConfig" else [])
        good = 0
        if row["Command"] == "list":
            args = ["list", "--format", "json", *flags, "M.fst"]
        elif row["Command"] == "analyze":
            good = 2
            args = ["analyze", "--format", "json", "--fstar", "true", *flags, "M.fst"]
        else:
            res = run(root, "analyze", "--no-config", "--proof-only", "--fstar", "true", "--format", "json", "M.fst")
            write(root / "report.json", res.stdout)
            args = ["explain", json.loads(res.stdout)["results"][0]["id"], "--from", "report.json", *flags]
        res = run(root, *args)
        if message is None or row["Bypass"] == "NoConfig":
            assert res.returncode == good, (res.returncode, res.stderr)
            return
        assert res.returncode == 1 and res.stdout == "", (res.returncode, res.stdout, res.stderr)
        assert message in res.stderr and "SECRET42" not in res.stderr, res.stderr


def check_table(name, check):
    with open(PICT / f"{name}.tsv") as table:
        rows = list(csv.DictReader(table, delimiter="\t"))

    def one(row):
        if row.get("Checkpoint") == "Unreadable" and hasattr(os, "geteuid") and os.geteuid() == 0:
            return  # root can read everything
        try:
            check(row)
        except Exception:
            print(name, row, file=sys.stderr)
            raise

    with ThreadPoolExecutor(max_workers=8) as pool:
        list(pool.map(one, rows))
    print(f"PASS: {name} ({len(rows)} rows)")


def check_flags():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        write(root / "M.fst", "module M\nlet f (x: int) : bool = x >= 10\n")
        for args in (["analyze", "--undo-changes", "M.fst"], ["list", "--quiet", "--undo-changes", "M.fst"]):
            res = run(root, *args)
            assert res.returncode == 1 and res.stdout == "", res
            assert "--undo-changes is not implemented" in res.stderr, res.stderr
        res = run(root, "--help")
        assert res.returncode == 0 and "--no-fail-on-gaps" in res.stdout and "undo-changes" not in res.stdout

        for args, message in ((["--timeout", "abc"], "invalid --timeout 'abc'"), (["-j", "x"], "invalid -j 'x'"),
                              (["--shard", "a/2"], "invalid --shard"), (["-I", "d"] * 33, "too many -I"),
                              (["M.fst"] * 1024, "too many targets (max 1024)")):
            res = run(root, "list", *args, "M.fst")
            assert res.returncode == 1 and message in res.stderr, (args, res)

        # The config key sets the default and the command line overrides it in both directions.
        base = ["analyze", "--proof-only", "--fstar", "true", "M.fst"]
        for value, flags, want in (("false", [], 0), ("false", ["--fail-on-gaps"], 2),
                                   ("true", [], 2), ("true", ["--no-fail-on-gaps"], 0)):
            write(root / "targeted-mutation-fstar.json", '{"failOnGaps": %s}' % value)
            res = run(root, *base, *flags)
            assert res.returncode == want, (value, flags, res.returncode, res.stderr)

        # Informational commands work with a broken config. Everything else stops.
        config = write(root / "targeted-mutation-fstar.json", "{")
        for args, want in ((["--help"], 0), (["--version"], 0), (["--list-rules"], 0), (["list", "M.fst"], 1)):
            assert run(root, *args).returncode == want, args
        if hasattr(os, "geteuid") and os.geteuid() != 0:
            write(config, "{}")
            config.chmod(0)
            res = run(root, "list", "M.fst")
            assert res.returncode == 1 and "cannot read config file" in res.stderr, res.stderr
            config.chmod(0o600)
        # An unusable preferred file does not fall back to the old name.
        write(root / "targeted-mutation-pulse.json", "{}")
        config.unlink()
        assert run(root, "list", "M.fst").returncode == 0
        config.mkdir()
        res = run(root, "list", "M.fst")
        assert res.returncode == 1 and "is not a regular file" in res.stderr, res.stderr
        config.rmdir()
        config.symlink_to("no-such-target.json")
        res = run(root, "list", "M.fst")
        assert res.returncode == 1 and "cannot read config file" in res.stderr, res.stderr
        config.unlink()
        # A sparse 4 GiB file is rejected after reading 1 MiB.
        with open(config, "wb") as sparse:
            sparse.truncate(4 << 30)
        res = run(root, "list", "M.fst")
        assert res.returncode == 1 and "exceeds 1 MiB" in res.stderr, res.stderr
        config.write_bytes(b"{" + b" " * 1048576 + b"}")
        res = run(root, "list", "M.fst")
        assert res.returncode == 1 and "exceeds 1 MiB" in res.stderr, res.stderr
    print("PASS: --undo-changes, failOnGaps override, unreadable config")


def check_completion_rate():
    # Crashed and timed-out trials lower the rate; ignored candidates do not count.
    cases = [
        (["killed", "crash"], 50, {"infra_error"}, None),
        (["killed", "crash"], 51, {"infra_error", "min_completion_rate"}, "completion rate 1/2 (50.0%)"),
        (["crash", "killed", "killed2"], 67, {"infra_error", "min_completion_rate"}, "completion rate 2/3 (66.7%)"),
        (["killed", "slow"], 50, set(), None),
        (["slow"], 1, {"min_completion_rate"}, "completion rate 0/1 (0.0%)"),
        (["killed", "slow", "ignored"], 51, {"min_completion_rate"}, "completion rate 1/2 (50.0%)"),
        (["ignored"], 100, set(), None),
    ]
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        write(root / "fstar", STUB).chmod(0o755)
        for names, rate, reasons, message in cases:
            write(root / "Demo.fst", "module Demo\n" + "".join(
                f"let {n} (x: int) : bool = x >= 10{' // tmt:ignore equivalent' if n == 'ignored' else ''}\n"
                for n in names))
            res = run(root, "analyze", "--no-config", "--proof-only", "--fstar", str(root / "fstar"),
                      "--format", "json", "--only-rule", "infix-cmp-boundary/v1", "--timeout", TIMEOUT,
                      "--kill-grace", "0", "--min-completion-rate", str(rate), "Demo.fst")
            gate = json.loads(res.stdout)["gate"]
            assert set(gate["reasons"]) == reasons, (names, rate, gate, res.stderr)
            assert res.returncode == (3 if reasons else 0), (names, rate, res.returncode)
            assert message is None or message in res.stderr, res.stderr
        # Text and Markdown name the cause when every mutant was evaluated.
        write(root / "Demo.fst", "module Demo\nlet slow (x: int) : bool = x >= 10\n")
        for fmt, message in (("text", " | incomplete (timeout)"), ("markdown", "> **Incomplete run:** `timeout`\n")):
            res = run(root, "analyze", "--no-config", "--proof-only", "--fstar", str(root / "fstar"), "--format", fmt,
                      "--only-rule", "infix-cmp-boundary/v1", "--timeout", "2", "--kill-grace", "0",
                      "--fail-on-timeout", "Demo.fst")
            assert res.returncode == 3 and message in res.stdout, (fmt, res)
        # A crash is not a timeout in any format.
        write(root / "Demo.fst", "module Demo\nlet crash (x: int) : bool = x >= 10\n")
        for fmt, messages in (("text", ("INFRA ERROR ", " | 0 timeout | 0 ignored | 1 infra_error")),
                              ("markdown", ("**INFRA ERROR**", "| Timeout | 0 |", "| Infrastructure error | 1 |"))):
            res = run(root, "analyze", "--no-config", "--proof-only", "--fstar", str(root / "fstar"), "--format", fmt,
                      "--only-rule", "infix-cmp-boundary/v1", "Demo.fst")
            assert res.returncode == 3 and all(m in res.stdout for m in messages), (fmt, res)
        # Without candidates, a huge worker count allocates nothing.
        res = run(root, "analyze", "--no-config", "--proof-only", "--fstar", str(root / "fstar"),
                  "-j", "4294967295", "--only-rule", "bitwise-op-swap/v1", "Demo.fst")
        assert res.returncode == 0 and "4294967295" not in res.stderr, res
    print("PASS: --min-completion-rate boundaries")


def check_checkpoint_paths():
    """Only an absent checkpoint is new, even when no trial would write to it."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        write(root / "Demo.fst", "module Demo\nlet gap (x: int) : bool = x >= 10\n")
        base = ["analyze", "--no-config", "--proof-only", "--fstar", "true", "--format", "sarif", "Demo.fst"]
        empty = ["--only-rule", "bitwise-op-swap/v1"]
        for kind in ("Directory", "Fifo", "Dangling"):
            make_unusable(root / kind, kind)
        write(root / "file", "")
        paths = ["Directory", "Fifo", "Dangling", "file/cp.jsonl"]
        if hasattr(os, "geteuid") and os.geteuid() != 0:
            (root / "closed").mkdir()
            write(root / "closed/cp.jsonl", "")
            (root / "closed").chmod(0)
            paths.append("closed/cp.jsonl")
            stale = '{"ctx":"stale","id":"previous","verdictCode":1}\n'
            cp = write(root / "existing.jsonl", stale)
            res = run(root, *base, *empty, "--checkpoint", cp.name, "--checkpoint-reset-on-mismatch")
            assert res.returncode == 1 and "cannot open F* input directory" in res.stderr, res
            assert cp.read_text() == stale
        # Limit the verifier search to this directory so the unreadable subtree
        # exercises checkpoint I/O independently of recursive input discovery.
        write(root / "fstar.include", "# direct modules only\n")
        for path in paths:
            for mode in ([], ["--report-only"]):
                res = run(root, *base, *empty, *mode, "--checkpoint", path)
                assert res.returncode == 1 and f"failed to read checkpoint '{path}'" in res.stderr, (path, mode, res)
                assert sarif_failures(res) == {"tmt/checkpoint-read-failed"}, (path, mode, res.stdout)
        if "closed/cp.jsonl" in paths:
            (root / "closed").chmod(0o700)
        assert stat.S_ISFIFO((root / "Fifo").stat().st_mode) and not (root / "no-such-target").exists()
        assert run(root, *base, *empty, "--checkpoint", "new.jsonl").returncode == 0
        res = run(root, *base, "--report-only", "--checkpoint", "new.jsonl")
        assert res.returncode == 1 and "does not exist for --report-only" in res.stderr, res
        # Both causes are named when the baseline file is damaged too.
        (root / "bad.json").write_bytes(b'{"findings": [\0]}')
        res = run(root, *base, "--checkpoint", "Directory", "--baseline", "bad.json")
        assert res.returncode == 1, res
        assert sarif_failures(res) == {"tmt/checkpoint-read-failed", "tmt/baseline-read-failed", "tmt/incomplete"}, res.stdout
    print("PASS: checkpoint paths that are not regular files")


def check_baseline_paths():
    """Only an absent --baseline file is new. Anything else that cannot be read stops the run."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        write(root / "Demo.fst", "module Demo\nlet killed (x: int) : bool = x >= 10\n")
        write(root / "fstar", STUB).chmod(0o755)
        base = ["analyze", "--no-config", "--proof-only", "--fstar", str(root / "fstar"),
                "--only-rule", "infix-cmp-boundary/v1", "Demo.fst"]
        for kind in ("Directory", "Fifo", "Dangling"):
            make_unusable(root / kind, kind)
        write(root / "file", "")
        paths = ["Directory", "Fifo", "Dangling", "file/known.json"]
        if hasattr(os, "geteuid") and os.geteuid() != 0:
            (root / "closed").mkdir()
            write(root / "closed/known.json", '{"findings": []}')
            (root / "closed").chmod(0)
            paths.append("closed/known.json")
        # Keep the unreadable baseline directory out of the verifier search.
        write(root / "fstar.include", "# direct modules only\n")
        try:
            for path in paths:
                for extra in ([], ["--quiet"], ["--write-baseline", path]):
                    res = run(root, *base, *extra, "--format", "json", "--baseline", path)
                    report = json.loads(res.stdout)
                    assert res.returncode == 1 and f"failed to load baseline file '{path}'" in res.stderr, (path, res)
                    assert set(report["gate"]["reasons"]) == {"baseline_read_failed", "unevaluated"}, (path, report)
                    assert report["gate"]["exitCode"] == 1 and report["evaluation"] == "incomplete", (path, report)
                res = run(root, *base, "--format", "sarif", "--baseline", path)
                assert res.returncode == 1, (path, res)
                assert sarif_failures(res) == {"tmt/baseline-read-failed", "tmt/incomplete"}, (path, res.stdout)
        finally:
            if "closed/known.json" in paths:
                (root / "closed").chmod(0o700)
        assert (root / "Directory").is_dir() and (root / "Dangling").is_symlink()
        assert stat.S_ISFIFO((root / "Fifo").stat().st_mode) and not (root / "no-such-target").exists()
        # A first run names the file that it is about to create.
        res = run(root, *base, "--baseline", "new.json", "--write-baseline", "new.json")
        assert res.returncode == 0 and (root / "new.json").is_file(), res
        # A link to a regular file is read.
        (root / "link.json").symlink_to("new.json")
        assert run(root, *base, "--baseline", "link.json").returncode == 0
    print("PASS: baseline paths that are not regular files")


def check_checkpoint_reset():
    """A reset neither waits on nor changes files that already have the name of a temporary file."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        write(root / "Demo.fst", "module Demo\nlet killed (x: int) : bool = x >= 10\n")
        write(root / "fstar", STUB).chmod(0o755)
        write(root / "victim", "keep")
        checkpoint = root / "cp.jsonl"
        stale = '{"ctx":"stale","id":"tmt-1","verdictCode":1}\n'
        os.mkfifo(root / "cp.jsonl.tmp")
        os.mkfifo(root / "cp.jsonl.0.tmp")
        write(root / "cp.jsonl.1.tmp", "keep")
        (root / "cp.jsonl.2.tmp").symlink_to("victim")
        before = {p.name for p in root.iterdir()} | {checkpoint.name}
        write(checkpoint, stale).chmod(0o600)
        res = run(root, "analyze", "--no-config", "--proof-only", "--fstar", str(root / "fstar"), "--format", "json",
                  "--only-rule", "infix-cmp-boundary/v1", "--checkpoint", "cp.jsonl",
                  "--checkpoint-reset-on-mismatch", "Demo.fst")
        assert res.returncode == 0 and "resetting" in res.stderr, res
        assert '"stale"' not in checkpoint.read_text() and "proof_killed" in checkpoint.read_text()
        assert stat.S_IMODE(checkpoint.stat().st_mode) == 0o600, oct(checkpoint.stat().st_mode)
        assert {p.name for p in root.iterdir()} == before, sorted(p.name for p in root.iterdir())
        assert (root / "victim").read_text() == (root / "cp.jsonl.1.tmp").read_text() == "keep"
        assert (root / "cp.jsonl.2.tmp").is_symlink() and stat.S_ISFIFO((root / "cp.jsonl.0.tmp").stat().st_mode)
    print("PASS: checkpoint reset next to existing temporary files")


def check_checkpoint_spacing():
    """A checkpoint rewritten by another JSON tool keeps its values, so --retest runs the tests."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "work"
        root.mkdir()
        write(root / "Demo.fst", "module Demo\nlet gap (x: int) : bool = x >= 10\n")
        base = ["analyze", "--no-config", "--fstar", "true", "--only-rule", "infix-cmp-boundary/v1", "--format", "json",
                "--no-fail-on-gaps", "--checkpoint", "cp.jsonl", "--test-cmd", f"echo >> '{root.parent}/calls'", "Demo.fst"]
        assert run(root, *base).returncode == 0
        checkpoint = root / "cp.jsonl"
        records = [json.loads(line) for line in checkpoint.read_text().splitlines()]
        assert len(records) == 1 and records[0]["proofPassed"] and records[0]["testRan"], records
        for text, detail in ((json.dumps(records[0]), "reused Layer 1 proof verdict"),
                             (json.dumps({**records[0], "proofPassed": "true"}), "")):
            write(checkpoint, text + "\n")
            write(root.parent / "calls", "")
            res = run(root, *base, "--retest")
            result = json.loads(res.stdout)["results"][0]
            assert res.returncode == 0 and result["testRan"] and result["proofPassed"], res
            assert (root.parent / "calls").read_text() == "\n\n", res.stderr  # the baseline and the mutant
            assert (detail in result.get("detail", "")) and ("damaged record" in res.stderr) == (not detail), (result, res.stderr)
            assert detail or "reused" not in result.get("detail", ""), result
    print("PASS: checkpoint values with JSON spacing")


def check_signals():
    """A signal decides the exit code wherever it arrives, and the JSON gate agrees."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        write(root / "fstar", STUB).chmod(0o755)
        write(root / "Demo.fst", "module Demo\n" + "".join(
            f"let {n} (x: int) : bool = x >= 10\n" for n in ("gap", "slow", "killed")))
        base = ["analyze", "--no-config", "--format", "json", "--only-rule", "infix-cmp-boundary/v1",
                "--timeout", TIMEOUT, "--kill-grace", "0", "-j", "1"]
        stub = ["--fstar", str(root / "fstar")]
        write(root / "late", STUB.replace("Demo", "Quick")).chmod(0o755)
        if not SIGNAL_BIN:
            print("SKIP: signals during the last cleanup (pass the signal_at_exit binary)")
        for name in ("INT", "TERM"):
            want = 128 + getattr(signal, "SIG" + name)
            # During the hook that follows a failed Layer 2 baseline.
            res = run(root, *base, *stub, "--test-cmd", "exit 7", "--after-failed-trial", f"kill -{name} $PPID", "Demo.fst")
            report = json.loads(res.stdout)
            assert res.returncode == want == report["gate"]["exitCode"], (want, res.returncode, report["gate"], res.stderr)
            assert report["evaluation"] == "baseline-failed" and not report["gate"]["passed"], report
            assert set(report["gate"]["reasons"]) == {"interrupted", "baseline_failed"}, report["gate"]
            # During a trial hook, after a gap was found. All conditions are listed.
            res = run(root, *base, *stub, "--proof-only", "--after-abnormal-exit", f"kill -{name} $PPID",
                      "--min-completion-rate", "100", "--write-baseline", "unused.json", "Demo.fst")
            report = json.loads(res.stdout)
            assert res.returncode == want == report["gate"]["exitCode"], (want, res.returncode, report["gate"], res.stderr)
            assert set(report["gate"]["reasons"]) == {"interrupted", "unevaluated", "unsuppressed_gaps",
                                                      "min_completion_rate"}, report["gate"]
            assert report["evaluation"] == "incomplete" and report["summary"]["unevaluated"] == 2, report
            assert not (root / "unused.json").exists()
            # During the F* baseline, followed by an unreadable --baseline file.
            write(root / "interrupting", f"#!/bin/sh\nkill -{name} $PPID\nsleep 30\n").chmod(0o755)
            (root / "bad.json").write_bytes(b'{"findings": [\0]}')
            res = run(root, *base, "--fstar", str(root / "interrupting"), "--proof-only", "--baseline", "bad.json", "Demo.fst")
            report = json.loads(res.stdout)
            assert res.returncode == want and "failed to load baseline file" in res.stderr, (want, res)
            assert report["gate"]["exitCode"] == want and report["evaluation"] == "incomplete", report
            assert set(report["gate"]["reasons"]) == {"interrupted", "baseline_read_failed", "unevaluated"}, report["gate"]
            # While the last memory is released, after a clean run, a gap, and a failed baseline file.
            write(root / "Quick.fst", "module Quick\n" + "".join(
                f"let {n} (x: int) : bool = x >= 10\n" for n in ("gap", "killed")))
            for args, code in ((["--fn", "killed"], 0), ([], 2), (["--baseline", "bad.json"], 1)):
                if not SIGNAL_BIN:
                    break
                res = subprocess.run([SIGNAL_BIN, *base, "--fstar", "true" if code == 1 else str(root / "late"),
                                      "--proof-only", *args, "Quick.fst"], cwd=root, capture_output=True, text=True,
                                     timeout=120, env={**os.environ, "TMT_TEST_SIGNAL": str(want - 128)})
                assert json.loads(res.stdout)["gate"]["exitCode"] == code, (code, res)
                assert res.returncode == want, (code, want, res)
    print("PASS: SIGINT and SIGTERM precedence")


def check_version():
    """The proved core and the command line report the same version."""
    core = Path("src/fstar/TmtPulseCore.fst").read_text()
    proved = [re.search(rf"let version_{part} : FStar.UInt32.t = (\d+)ul", core).group(1)
              for part in ("major", "minor")]
    shown = subprocess.run([BIN, "--version"], capture_output=True, text=True, check=True).stdout
    assert shown.split()[-1].split(".")[:2] == proved, (shown, proved)
    nix = re.search(r'version = "([^"]+)";', Path("flake.nix").read_text()).group(1)
    assert shown.split()[-1] == nix, (shown, nix)
    print("PASS: versions of the proved core, CLI and flake")


# Mostly waiting for timeouts, so the checks run at the same time.
with ThreadPoolExecutor() as checks:
    for done in [checks.submit(check, *args) for check, *args in (
            (check_version,), (check_flags,), (check_signals,), (check_completion_rate,),
            (check_checkpoint_paths,), (check_baseline_paths,), (check_checkpoint_reset,),
            (check_checkpoint_spacing,),
            (check_table, "config-strict", check_config), (check_table, "exit-gate", check_gate))]:
        done.result()
