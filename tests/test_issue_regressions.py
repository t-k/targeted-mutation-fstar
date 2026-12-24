"""Exercise CLI regressions with a deterministic test oracle."""
import csv
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


ENDPOINT_HINT = "equal endpoints give the same value in both branches"


def check_infix_candidates(binary):
    operators = {"ge": ">=", "gt": ">", "le": "<=", "lt": "<"}
    arms = {"direct": "wide else narrow", "reversed": "narrow else wide",
            "other": "wide else narrower", "repeated": "wide else wide",
            "expression": "wide else narrow + 1", "call": "f wide else narrow"}
    endings = {"eof": "", "next": "\nlet next x = x\n", "comment": " // min or max\r\n",
               "private": "\nprivate let next x = x\n", "lookalike": "\nprivate_value x\n",
               "continuation": " // still part of the else arm\n  + 1\n"}
    with tempfile.TemporaryDirectory() as tmp, open("verification/pict/infix-endpoints.tsv") as table:
        source = Path(tmp, "Select.fst")
        args = [str(Path(binary).resolve()), "list", "--no-config", "--fn", "choose", "Select.fst"]
        for row in csv.DictReader(table, delimiter="\t"):
            op = operators[row["Op"]]
            condition = f"wide {op} narrow"
            if row["Layout"] == "parens":
                condition = f"(wide{op}narrow)"
            sep = "\n  " if row["Layout"] == "split" else " "
            prefix = "private " if row["Layout"] == "private" else ""
            source.write_bytes(("module Select\nlet f (n:nat) = n + 1\nlet narrower = 42\n"
                                f"{prefix}let choose (wide narrow:nat) : nat ={sep}if {condition} then {arms[row['Arms']]}"
                                + endings[row["End"]]).encode())
            expected = row["Arms"] in ("direct", "reversed") and row["End"] not in ("continuation", "lookalike")
            data = subprocess.check_output(args + ["--format", "json", "--mutators", row["Profile"]],
                                           cwd=tmp, text=True)
            comparisons = [c for c in json.loads(data)["candidates"] if c["original"] == op]
            assert len(comparisons) == (2 if row["Profile"] == "full" else 1), (row, data)
            for c in comparisons:
                if expected and c["rule"] == "infix-cmp-boundary/v1":
                    assert c.get("equivalenceHint") == ENDPOINT_HINT, (row, c)
                else:
                    assert "equivalenceHint" not in c, (row, c)
        source.write_text("""module Select
let choose (a b:nat) = if a + b >= b then a else b
let call a b = if f a >= b then a else b
let both a b = if a >= b && b >= a then a else b
let qualified a b = if M.a >= b then M.a else b
let literal a = if a >= 0 then a else 0
let composed a b = if a >= b then a else b + 1
let custom a b = if a >=^ b then a else b
let wrong a b = if a >= b then b else b
let same a = if a >= a then a else a
let bare a b = a >= b
let constrained (a:nat{a >= 1}) = a
let field a b = if a.x >= b then a.x else b
let combined a b = if (a >= b && true) then a else b
let nested a b flag = if a >= b then (if flag then a else b) else (if flag then b else a)
let indented a b = if a >= b then a else b
  let tail = 0 in tail
let applied a b = if a >= b then a else b
fn argument
""")
        data = subprocess.check_output([args[0], "list", "--no-config", "--format", "jsonl",
                                        "--only-rule", "infix-cmp-boundary/v1", "Select.fst"], cwd=tmp, text=True)
        rows = list(map(json.loads, data.splitlines()))
        # The comparison in the refinement is outside the executable region.
        assert len(rows) == 16 and all(r["enclosingFn"] != "constrained" for r in rows), rows
        assert all("equivalenceHint" not in r for r in rows), rows


check_infix_candidates(sys.argv[1])


def check_windows_test_mode(binary):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "proof space").mkdir()
        for module in ("One", "Two"):
            (root / "proof space" / f"{module}.fst").write_text(
                f"module {module}\nlet f (x:FStar.UInt32.t) = FStar.UInt32.lt x 3ul\n")
        (root / "fstar.c").write_text("int main(void) { return 0; }\n")
        subprocess.run(["gcc", "fstar.c", "-o", "fstar.exe"], cwd=root, check=True)
        (root / "check.py").write_text(
            'import os, sys\n'
            'from pathlib import Path\n'
            'path = Path(os.environ["TMT_MUTANT_FILE"])\n'
            'rel = Path(os.environ["TMT_MUTANT_REL"])\n'
            'if not path.is_absolute() or rel.parent != Path("proof space"):\n'
            '    sys.exit(126)\n'
            'if os.environ["CHECK_MODE"] == "isolated" and not path.samefile(rel):\n'
            '    sys.exit(126)\n'
            'if not path.read_text().startswith("module " + rel.stem + "\\n"):\n'
            '    sys.exit(126)\n'
            'sys.exit(0 if "UInt32.lt x" in path.read_text() else 17)\n')
        for mode in ("isolated", "mutant-file"):
            args = [str(Path(binary).resolve()), "analyze", "--no-config", "--format", "json",
                    "--fstar", str(root / "fstar.exe"), "--test-mode", mode, "-j", "2",
                    "--test-cmd", "python check.py", "--only-rule", "mach-cmp-boundary/v1",
                    "proof space"]
            res = subprocess.run(args, cwd=root, capture_output=True, text=True,
                                 env=dict(os.environ, CHECK_MODE=mode))
            assert res.returncode == 2, (mode, hex(res.returncode & 0xffffffff), res.stderr, res.stdout)
            report = json.loads(res.stdout)
            assert report["summary"]["specGapKilledByTest"] == 2, report


if sys.platform == "win32":
    check_windows_test_mode(sys.argv[1])
    sys.exit(0)


def check_max_stride(binary):
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp, "MaxStrideDemo.fst")
        source.write_text(Path("fixtures", source.name).read_text())
        oracle = Path(tmp, "fstar")
        oracle.write_text('#!/bin/sh\nfor file do :; done\n! grep -q "if wide < narrow" "$file"\n')
        oracle.chmod(0o755)
        common = ["--no-config", "--fn", "largest_stride", "--mutators", "full", source.name]
        exe = str(Path(binary).resolve())
        listed = subprocess.check_output([exe, "list", "--format", "jsonl"] + common, cwd=tmp, text=True)
        candidates = {r["replacement"]: r for r in map(json.loads, listed.splitlines())}
        assert candidates[">"]["equivalenceHint"] == ENDPOINT_HINT and "equivalenceHint" not in candidates["<"]
        args = [exe, "analyze", "--fstar", str(oracle), "-j1", "--fail-on-gaps", "--require-candidates"] + common
        for fmt in ("json", "jsonl", "text", "markdown"):
            res = subprocess.run(args + ["--proof-only", "--format", fmt], cwd=tmp, capture_output=True, text=True)
            assert res.returncode == 2 and res.stdout.count(ENDPOINT_HINT) == 1, (res.stderr, res.stdout)
            if fmt == "json":
                report = json.loads(res.stdout)
                summary = report["summary"]
                assert (summary["total"], summary["proofKilled"], summary["specGap"], summary["ignored"]) == (2, 1, 1, 0)
                assert report["gate"]["reasons"] == ["unsuppressed_gaps"]
                rows = report["results"]
            elif fmt == "jsonl":
                rows = list(map(json.loads, res.stdout.splitlines()))
            else:
                continue
            assert len(rows) == 2
            by_edit = {r["replacement"]: r for r in rows}
            assert by_edit[">"]["verdict"] == "spec_gap" and by_edit[">"]["equivalenceHint"] == ENDPOINT_HINT
            assert by_edit["<"]["verdict"] == "proof_killed" and "equivalenceHint" not in by_edit["<"]
            for edit, r in by_edit.items():
                assert not r["suppressed"] and all(r[k] == candidates[edit][k] for k in ("id", "fileHash"))
        for cmd, killed in [("true", False), ('grep -q "wide >= narrow" "$TMT_MUTANT_FILE"', True)]:
            res = subprocess.run(args + ["--format", "json", "--test-cmd", cmd], cwd=tmp, capture_output=True, text=True)
            assert res.returncode == 2, res.stderr
            report = json.loads(res.stdout)
            boundary = next(r for r in report["results"] if r["replacement"] == ">")
            assert boundary["testRan"] and boundary["testFailed"] == killed
            assert ("equivalenceHint" in boundary) == (not killed), boundary
        source.write_text(source.read_text().replace("else narrow", "else narrow // tmt:ignore[infix-cmp-boundary] equivalent"))
        ignored = json.loads(subprocess.check_output(args + ["--proof-only", "--format", "json"],
                                                     cwd=tmp, text=True, stderr=subprocess.PIPE))
        assert ignored["summary"]["ignored"] == 1 and all("equivalenceHint" not in r for r in ignored["results"])


check_max_stride(sys.argv[1])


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
            assert res.returncode == 2 and report["results"], res.stderr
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
            "let spec (n:nat{n < 55}) = n\n"
            "let large = 99999999999999999999\n"
            "let zeroes = 0_001\n")
        args = [binary, "list", "--no-config", "--format", "json", str(source)]
        by_profile = {}
        pattern_mutants = set()
        for profile in ("targeted", "full"):
            report = json.loads(subprocess.check_output(args + ["--mutators", profile], text=True))
            by_profile[profile] = {(r["original"], r["replacement"]) for r in report["candidates"]
                                   if r["rule"].startswith("int-literal-")}
            if profile == "full":
                pattern_mutants = {(r["line"], r["column"], r["original"], r["replacement"])
                                   for r in report["candidates"] if r["rule"].startswith("int-literal-")}
        assert {(3, 5, "0", "1"), (4, 5, "1", "0"), (4, 5, "1", "2")} <= pattern_mutants
        assert by_profile["targeted"] == {("10uy", "9uy"), ("10uy", "11uy")}
        assert by_profile["full"] == {
            ("0", "1"), ("1", "0"), ("1", "2"), ("3", "2"), ("3", "4"), ("3", "0"),
            ("10uy", "9uy"), ("10uy", "11uy"), ("10uy", "0uy"),
            ("99999999999999999999", "99999999999999999998"),
            ("99999999999999999999", "100000000000000000000"), ("99999999999999999999", "0"),
            ("0_001", "0"), ("0_001", "2"),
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
        assert res.returncode == 2, res.stderr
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
  let unit = (1sz `SizeT.mul` 1sz);
  let other = (1sz `SizeT.mul` 2sz);
  if ((run `SizeT.lt` 3sz)) { run } else {
    if ((5sz `SizeT.lt` run)) { 2sz } else {
      (run `Pulse.Lib.C.SizeT.sub_wrap` 3sz)
    }
  }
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
  if (((end `Pulse.Lib.C.UInt64.sub_wrap` start) `UInt64.lt` amount)) {
    end
  } else {
    (start `Pulse.Lib.C.UInt64.add_wrap` amount)
  }
}
"""
        if style == "other":
            body = body.replace("Generated by pal.", "Written by hand.")
        if style == "near":
            body = body.replace("mul` 1sz", "mul` n").replace("{ 2sz }", "{ 1sz }")
            body = body.replace("array_offset_fits ", "array_offset_other ")
            body = body.replace("add_wrap` amount", "add_wrap` different")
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
            assert counts.get("palEquivalenceHints", 0) == (10 if expect else 0), hints
            if expect:
                assert sorted(hints) == sorted([
                    ("1sz", "0sz", "ghost-call"), ("1sz", "2sz", "ghost-call"),
                    ("0sz", "1sz", "ghost-call"), ("1sz", "0sz", "zero-product"),
                    ("1sz", "2sz", "zero-product"), ("lt", "lte", "min-max-boundary"),
                    ("lt", "lte", "clamped-add-boundary"),
                    ("mul", "div", "unit-product"),
                    ("lt", "lte", "clamped-subtract-boundary"),
                    ("5sz", "4sz", "clamped-subtract-boundary"),
                ]), hints
        else:
            assert ("unit-product" in res.stdout) == expect
            assert ("clamped-subtract-boundary" in res.stdout) == expect
            assert ("min-max-boundary" in res.stdout) == expect, res.stdout
            assert ("clamped-add-boundary" in res.stdout) == expect, res.stdout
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
        (root / "Aaa.fst").write_text("module Aaa\nlet irrelevant = 0\n")
        hook_log = root / "hook.log"
        args = [str(Path(binary).resolve()), "analyze", "--no-config", "--format", "json",
                "--fstar", "true", "--test-mode", "isolated", "--sanity-check-test-cmd",
                "--after-failed-trial", 'printf "%s:%s\\n" "$TMT_MUTANT_ID" "$TMT_TRIAL_OUTCOME" > hook.log',
                "--test-cmd"]
        for cmd, passed in [("true", False),
                            ('[ "$TMT_MUTANT_REL" = Sanity.fst ] && ! grep -q "^let =$" "$TMT_MUTANT_FILE"', True)]:
            res = subprocess.run(args + [cmd, "Aaa.fst", "Sanity.fst"], cwd=root, capture_output=True, text=True)
            assert res.returncode == (2 if passed else 1), res.stderr
            report = json.loads(res.stdout)
            if passed:
                assert hook_log.read_text() == "sanity-check-test-cmd:failed\n"
            else:
                assert not hook_log.exists()
                assert report["evaluation"] == "baseline-failed"
                assert "accepted deliberately invalid source" in report["baselineError"]


check_test_sanity(sys.argv[1])

with tempfile.TemporaryDirectory() as tmp:
    Path(tmp, "Endpoints.fst").write_text("""module Endpoints
module U = FStar.UInt64
let choose upper a b =
  if U.lt a b then (if upper then b else a)
  else (if upper then a else b)
let small a b =
  if U.lt a b then a else b // min
let more a b =
  if U.lt a b then a else b + 1
let different a b c =
  if U.lt a b then a else c
let compound upper a b =
  if U.lt a b then (if upper then b else a + 1)
  else (if upper then a else b)
let inline_case a b = if U.lt a b then b else a
let before_private a b =
  if U.lt a b then a else b
private let next x = x
""")
    args = [str(Path(sys.argv[1]).resolve()), "analyze", "--no-config", "--proof-only",
            "--fstar", "true", "--fail-on-gaps", "Endpoints.fst"]
    listing = subprocess.check_output([args[0], "list", "--no-config", "--mutators", "full",
                                       "--format", "json", "Endpoints.fst"], cwd=tmp, text=True)
    edits = [r for r in json.loads(listing)["candidates"] if r["original"] == "lt"]
    assert len(edits) == 14
    assert [(r["enclosingFn"], r["rule"]) for r in edits if "equivalenceHint" in r] == [
        ("choose", "mach-cmp-boundary/v1"), ("small", "mach-cmp-boundary/v1")]
    for fmt in ("text", "json", "markdown"):
        result = subprocess.run(args + ["-j2", "--format", fmt], cwd=tmp, capture_output=True, text=True)
        assert result.returncode == 2, result.stderr
        assert result.stdout.count("equal endpoints") == 2, result.stdout
    assert subprocess.run(args + ["-j2x"], cwd=tmp, capture_output=True).returncode == 1

with tempfile.TemporaryDirectory() as tmp:
    Path(tmp, "Zero.fst").write_text("""module Zero
(* Generated by pal. *)
module SizeT = FStar.SizeT
fn zero (run:SizeT.t) {
  if ((3sz `SizeT.lt` run)) { 0sz } else { (run `Pulse.Lib.C.SizeT.sub_wrap` 3sz) }
}
""")
    for fmt in ("json", "jsonl"):
        data = subprocess.check_output([str(Path(sys.argv[1]).resolve()), "list", "--no-config",
                                        "--pal-equivalence", "--format", fmt, "Zero.fst"], cwd=tmp, text=True)
        rows = json.loads(data)["candidates"] if fmt == "json" else list(map(json.loads, data.splitlines()))
        assert sum(r.get("palEquivalenceHint") == "clamped-subtract-boundary" for r in rows) == 2
        assert all(r["id"] and len(r["fileHash"]) == 16 for r in rows)

with tempfile.TemporaryDirectory() as tmp, open("verification/pict/boolean-rhs.tsv") as table:
    source = Path(tmp, "BoolRhs.fst")
    args = [str(Path(sys.argv[1]).resolve()), "list", "--no-config", "--mutators", "full",
            "--only-rule", "boolean-rhs-negate/v1", "--format", "json", source.name]
    expressions = {"call": "U.gte x 1ul", "cmp": "x >= 1ul", "nested": "f (g x || b)",
                   "atom": "flag", "grouped": "(U.gte x 1ul)"}
    endings = {"eof": "", "chain": " && c", "then": " then b else c",
               "comment": " // || c\r\n", "close": ")", "next": "\nlet next = true\n"}
    for row in csv.DictReader(table, delimiter="\t"):
        op = "&&" if row["Op"] == "and" else "||"
        expr = expressions[row["Expr"]]
        prefix = {"then": "if ", "close": "("}.get(row["End"], "")
        source.write_text(f"module BoolRhs\nlet check = {prefix}b {op} {expr}" + endings[row["End"]])
        first = json.loads(subprocess.check_output(args, cwd=tmp))["candidates"][0]
        expected = (op, op + " not") if row["Expr"] in ("atom", "grouped") else (
            op + " " + expr, op + " not (" + expr + ")")
        assert (first["original"], first["replacement"]) == expected, (row, first)

    for rhs in ("if a then b else c", "f (* comment *) x", "f (x", "f " + "x" * 53):
        source.write_text("module BoolRhs\nlet check = b && " + rhs)
        result = subprocess.run(args, cwd=tmp, text=True, capture_output=True, check=True)
        assert not json.loads(result.stdout)["candidates"], rhs
        assert "boolean-rhs-negate/v1" in result.stderr, result.stderr

    for tail in ("\nopen M\nlet next = true", " ==> c", " <==> c", " -> true",
                 "\nassume val k : bool", "\nprivate type t = int", "\nand g x = x"):
        source.write_text("module BoolRhs\nlet check = b && f x" + tail)
        first = json.loads(subprocess.check_output(args, cwd=tmp))["candidates"][0]
        assert first["replacement"] == "&& not (f x)", (tail, first)
    rhs = "f " + "x" * 52
    source.write_text("module BoolRhs\nlet check = b || " + rhs)
    first = json.loads(subprocess.check_output(args, cwd=tmp))["candidates"][0]
    assert first["replacement"] == f"|| not ({rhs})"

    oracle = Path(tmp, "fstar")
    oracle.write_text("""#!/bin/sh
for file do :; done
grep -Fxq 'let check = b && f (x,y)' "$file" || grep -Fxq 'let check = b && not (f (x,y))' "$file"
""")
    oracle.chmod(0o755)
    source.write_text("module BoolRhs\nlet check = b && f (x,y)\n")
    analyze = [args[0], "analyze", "--no-fail-on-gaps", "--proof-only", "--fstar", str(oracle), "-j1", *args[2:]]
    result = json.loads(subprocess.check_output(analyze, cwd=tmp))["results"][0]
    assert result["verdict"] == "spec_gap", result
    sarif = json.loads(subprocess.check_output(analyze[:-2] + ["sarif", source.name], cwd=tmp))
    selector = sarif["runs"][0]["results"][0]["properties"]["ignoreSelector"]
    source.write_text("module BoolRhs\n" + selector + "\nlet check = b && f (x,y)\n")
    assert json.loads(subprocess.check_output(args, cwd=tmp))["candidates"][0]["ignored"]
