#!/usr/bin/env python3
"""Reject unregistered handwritten C functions in src/."""

from collections import Counter
import csv
from pathlib import Path
import re
import sys


ROOT = Path(__file__).resolve().parents[1]
LEGACY = ROOT / "verification/unproved-c-legacy.txt"
# verify-fstar.sh checks these two files against a fresh extraction.
EXTRACTED = {"src/generated/Custard.c", "src/generated/Custard.h"}


def definitions(source):
    """Scan function declarators in all preprocessor branches, including inline definitions."""
    source = re.sub(r"\\\r?\n", "", source)
    source = re.sub(r"""//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'""", " ", source, flags=re.S)
    source = re.sub(r"^\s*#.*", "", source, flags=re.M)
    level = 0
    header = []
    for token in re.findall(r"[A-Za-z_]\w*|\S", source):
        if token == "{":
            if not level and "(" in header and "=" not in header:
                yield header[header.index("(") - 1]
            level += 1
            header.clear()
        elif token == "}":
            if not level:
                raise ValueError("unmatched closing brace")
            level -= 1
        elif not level:
            if token == ";":
                header.clear()
            else:
                header.append(token)
    if level:
        raise ValueError("unmatched opening brace")


def inventory():
    for path in (ROOT / "src").rglob("*"):
        relative = path.relative_to(ROOT).as_posix()
        if path.suffix in {".c", ".h", ".inc"} and relative not in EXTRACTED:
            for name in definitions(path.read_text(encoding="utf-8")):
                yield f"{relative}\t{name}"


if __name__ == "__main__":
    legacy = Counter(LEGACY.read_text(encoding="utf-8").splitlines())
    additions = Counter(inventory()) - legacy
    with (ROOT / "verification/unproved-c.tsv").open(encoding="utf-8") as stream:
        for row in csv.DictReader(stream, delimiter="\t"):
            entry = f"{row['source']}\t{row['function']}"
            path, test = row["alternative"].split("::")
            if (additions[entry] != 1 or not row["reason"].strip() or
                    f"def {test}(" not in (ROOT / path).read_text(encoding="utf-8")):
                sys.exit(f"Invalid or stale host exception: {entry}")
            del additions[entry]
    for entry in sorted(additions.elements()):
        print(f"Unregistered C definition: {entry}", file=sys.stderr)
    if additions:
        sys.exit("Extract new functions from F*/Pulse or register their proof in the verification gate.")
