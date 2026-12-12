"""Exercise CLI regressions with a deterministic test oracle."""
import csv
import json
from pathlib import Path
import subprocess
import sys
import tempfile


def check_baseline_and_rec(binary):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "Rec.fst").write_text(
            "module Rec\nopen FStar.UInt32\n"
            "fn rec walk (x:U32.t) { U32.lt x 3ul }\n")
        (root / "targeted-mutation-fstar.json").write_text('{"z3rlimit": 37}')
        log = root / "args"
        fstar = root / "fstar"
        fstar.write_text(f'#!/bin/sh\nprintf "%s\\n" "$*" >> "{log}"\n')
        fstar.chmod(0o755)
        args = [str(Path(binary).resolve()), "analyze", "--proof-only",
                "--verbose", "--format", "json", "--fast-fn", "--fn", "walk",
                "--fstar", str(fstar), "--only-rule", "mach-cmp-boundary/v1", "Rec.fst"]
        for flags, limit in [([], 37), (["--z3rlimit", "41"], 41),
                             (["--fstar-args", "--z3rlimit 43"], 43)]:
            log.unlink(missing_ok=True)
            res = subprocess.run(args + flags, cwd=root, capture_output=True, text=True)
            report = json.loads(res.stdout)
            assert res.returncode == 0 and report["results"], res.stderr
            assert "Baseline F* [1/1] Rec.fst" in res.stderr
            calls = log.read_text().splitlines()
            baseline = next(line for line in calls if "--cache_checked_modules" in line)
            assert baseline.split().count("--z3rlimit") == 1, baseline
            assert f"--z3rlimit {limit} " in baseline, baseline
            assert any("--admit_except Rec.walk " in line for line in calls), calls


check_baseline_and_rec(sys.argv[1])


def check_decimal_literals(binary):
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / "PatTag.fst"
        source.write_text(
            "module PatTag\n"
            "let tag (n:nat) = match n with\n"
            "  | 0 -> 3\n  | 1 -> 0\n  | _ -> 0x20\n"
            "let frac = 12.5\nlet mach = 10uy\n"
            "let spec (n:nat{n < 55}) = n\n")
        args = [binary, "list", "--no-config", "--format", "json", str(source)]
        by_profile = {}
        for profile in ("targeted", "full"):
            report = json.loads(subprocess.check_output(args + ["--mutators", profile], text=True))
            by_profile[profile] = {(r["original"], r["replacement"]) for r in report["candidates"]
                                   if r["rule"].startswith("int-literal-")}
        assert by_profile["targeted"] == {("10uy", "9uy"), ("10uy", "11uy")}
        assert by_profile["full"] == {
            ("0", "1"), ("1", "0"), ("1", "2"), ("3", "2"), ("3", "4"), ("3", "0"),
            ("10uy", "9uy"), ("10uy", "11uy"), ("10uy", "0uy"),
        }, by_profile["full"]


check_decimal_literals(sys.argv[1])


def check_test_mode(binary, mode, source, via, mention):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        rel = "proof space/Mode.fst" if source == "nested" else "Mode.fst"
        target = root / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        text = "module Mode\nlet check (x:FStar.UInt32.t) = FStar.UInt32.lt x 3ul\n"
        target.write_text(text)
        fstar = root / "fstar"
        fstar.write_text("#!/bin/sh\nexit 0\n")
        fstar.chmod(0o755)
        script = root / "test.sh"
        script.write_text(
            '#!/bin/sh\nset -eu\n'
            'case "$TMT_MUTANT_FILE" in /*) ;; *) exit 9 ;; esac\n'
            f'[ "$TMT_MUTANT_REL" = "{rel}" ]\n'
            + ('[ "$TMT_MUTANT_FILE" -ef "$TMT_MUTANT_REL" ]\n' if
               mode == "isolated" or (mode == "auto" and mention == "no") else
               f'[ "$PWD" -ef "{root}" ]\n')
            + 'grep -q "UInt32.lt x" "$TMT_MUTANT_FILE"\n')
        script.chmod(0o755)
        cmd = './test.sh' + (' # TMT_MUTANT_FILE' if mention == "yes" else '')
        flags = []
        if via == "cli":
            flags = ["--test-mode", mode]
        else:
            (root / "targeted-mutation-fstar.json").write_text(json.dumps({"testMode": mode}))
        args = [str(Path(binary).resolve()), "analyze", "--format", "json", "--fstar",
                str(fstar), "--test-cmd", cmd, "-j", "2", "--only-rule",
                "mach-cmp-boundary/v1", rel]
        res = subprocess.run(args + flags, cwd=root, capture_output=True, text=True)
        assert res.returncode == 0, res.stderr
        report = json.loads(res.stdout)
        assert report["summary"]["specGapKilledByTest"] == 1, report
        expected = ("mutant-file" if mention == "yes" else "isolated") if mode == "auto" else mode
        assert f"Layer 2 --test-cmd mode: {expected}" in res.stderr
        assert target.read_text() == text


with open("verification/pict/layer2-mode.tsv") as table:
    for row in csv.DictReader(table, delimiter="\t"):
        check_test_mode(sys.argv[1], row["Mode"], row["Source"], row["Via"], row["Mention"])


def check_pal_hints(binary, enabled, style, format_name):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        source = root / "Hints.fst"
        body = """module Hints
(* Generated by pal. *)
#lang-pulse
open Pulse.Lib.C.Palow.Array
module SizeT = FStar.SizeT
module UInt64 = FStar.UInt64

fn inspect () {
  array_offset_fits repr ptr 1sz align 0sz;
  size_t_write loc_idx (var_idx `SizeT.sub` 1sz);
  let b = uint8_t_read (ptr +! (1sz `SizeT.mul` 0sz));
  let tmp1 = uint64_t_read loc;
  if ((x `UInt64.lt` tmp1)) {
    let tmp2 = uint64_t_read loc;
    uint64_t_forget loc;
    uint64_t_stack_free loc;
    tmp2
  } else {
    uint64_t_forget loc;
    uint64_t_stack_free loc;
    x
  }
}
"""
        if style == "other":
            body = body.replace("Generated by pal.", "Written by hand.")
        if style == "near":
            body = body.replace("array_offset_fits ", "array_offset_other ")
            body = body.replace("`SizeT.mul` 0sz", "`SizeT.mul` 3sz")
            body = body.replace("uint64_t_read loc;\n    uint64_t_forget",
                                "uint64_t_read different;\n    uint64_t_forget")
        source.write_text(body)
        args = [str(Path(binary).resolve()), "analyze", "--no-config", "--proof-only",
                "--fstar", "true", "--format", format_name, "--fail-on-gaps", "Hints.fst"]
        if enabled == "yes":
            args.append("--pal-equivalence")
        res = subprocess.run(args, cwd=root, capture_output=True, text=True)
        assert res.returncode == 2, res.stderr
        expect = enabled == "yes" and style == "pal"
        if format_name == "json":
            report = json.loads(res.stdout)
            counts = report["summary"]
            hints = [(r["original"], r["replacement"], r["palEquivalenceHint"])
                     for r in report["results"] if "palEquivalenceHint" in r]
            assert counts.get("palEquivalenceHints", 0) == (6 if expect else 0), hints
            if expect:
                assert sorted(hints) == sorted([
                    ("1sz", "0sz", "ghost-call"), ("1sz", "2sz", "ghost-call"),
                    ("0sz", "1sz", "ghost-call"), ("1sz", "0sz", "zero-product"),
                    ("1sz", "2sz", "zero-product"), ("lt", "lte", "min-max-boundary"),
                ]), hints
        else:
            assert ("min-max-boundary" in res.stdout) == expect, res.stdout
            assert ("ghost-call" in res.stdout) == expect, res.stdout
            assert ("zero-product" in res.stdout) == expect, res.stdout


with open("verification/pict/pal-hints.tsv") as table:
    for row in csv.DictReader(table, delimiter="\t"):
        check_pal_hints(sys.argv[1], row["Enabled"], row["Style"], row["Format"])


def check_test_sanity(binary):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        source = root / "Sanity.fst"
        source.write_text("module Sanity\nlet f (x:FStar.UInt32.t) = FStar.UInt32.lt x 3ul\n")
        args = [str(Path(binary).resolve()), "analyze", "--no-config", "--format", "json",
                "--fstar", "true", "--test-mode", "isolated", "--sanity-check-test-cmd",
                "--test-cmd"]
        for cmd, passed in [("true", False),
                            ('! grep -q "^let =$" "$TMT_MUTANT_FILE"', True)]:
            res = subprocess.run(args + [cmd, "Sanity.fst"], cwd=root, capture_output=True, text=True)
            assert res.returncode == (0 if passed else 1), res.stderr
            report = json.loads(res.stdout)
            if not passed:
                assert report["evaluation"] == "baseline-failed"
                assert "accepted deliberately invalid source" in report["baselineError"]


check_test_sanity(sys.argv[1])
