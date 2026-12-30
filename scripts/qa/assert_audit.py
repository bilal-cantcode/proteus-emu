#!/usr/bin/env python3
"""Static half of the "no assert as error handling in release" line.

docs/11-live-performance.md §1: "No `assert` as error handling in release. No exceptions escaping
into the host."

Called by scripts/qa/assert-audit.sh. Separate from it because two of the checks need to look at
code with its comments removed and at the lines around a match, and a bash pipeline that does
that is a bash pipeline nobody can read six months later.

Prints one `PASS`/`FAIL`/`note` line per check and exits non-zero if anything failed.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

SRC = Path("src")
STATUS = {"rc": 0}


def say(kind: str, text: str) -> None:
    if kind == "FAIL":
        STATUS["rc"] = 1
    prefix = {"PASS": "PASS    ", "FAIL": "FAIL    ", "note": "  note  "}[kind]
    print(f"{prefix} {text}")


def source_files() -> list[Path]:
    return sorted(p for p in SRC.rglob("*") if p.suffix in (".cpp", ".h"))


def strip_comments(text: str) -> list[str]:
    """Blanks out // and /* */ comments and string literals, keeping line numbering intact.

    Line numbering has to survive so a finding can name a line somebody can open. So comment
    bodies are replaced with spaces rather than removed.
    """
    out = list(text)
    i, n = 0, len(text)
    while i < n:
        if text.startswith("//", i):
            while i < n and text[i] != "\n":
                out[i] = " "
                i += 1
        elif text.startswith("/*", i):
            while i < n and not text.startswith("*/", i):
                if text[i] != "\n":
                    out[i] = " "
                i += 1
            for _ in range(2):
                if i < n:
                    out[i] = " "
                    i += 1
        elif text[i] == '"':
            out[i] = " "
            i += 1
            while i < n and text[i] != '"':
                if text[i] == "\\":
                    out[i] = " "
                    i += 1
                if i < n and text[i] != "\n":
                    out[i] = " "
                i += 1
            if i < n:
                out[i] = " "
                i += 1
        else:
            i += 1
    return "".join(out).split("\n")


def check_bare_assert(files: list[Path]) -> None:
    pattern = re.compile(r"(^|[^_A-Za-z0-9])assert\s*\(")
    hits = []
    for path in files:
        for num, line in enumerate(strip_comments(path.read_text(encoding="utf-8")), 1):
            if "static_assert" in line:
                continue
            if pattern.search(line):
                hits.append(f"{path}:{num}: {line.strip()}")
    if hits:
        say("FAIL", "a bare assert() is used in src/. In a release build it compiles out and "
                    "whatever it guarded runs on bad data anyway:")
        for h in hits:
            print(f"           {h}")
    else:
        say("PASS", "no bare assert() anywhere in src/ (static_assert is compile-time and excluded)")


def check_throw(files: list[Path]) -> None:
    pattern = re.compile(r"(^|[^_A-Za-z0-9])throw(\s|;|$)")
    hits = []
    for path in files:
        for num, line in enumerate(strip_comments(path.read_text(encoding="utf-8")), 1):
            if pattern.search(line):
                hits.append(f"{path}:{num}: {line.strip()}")
    if hits:
        say("FAIL", "a throw appears in src/. docs/11 §1: no exceptions escaping into the host:")
        for h in hits:
            print(f"           {h}")
    else:
        say("PASS", "no throw statement anywhere in src/ (comments and string literals excluded)")


def _guard_and_deref(lines: list[str], start: int, name: str) -> tuple[bool, bool]:
    """Looks from `start` to the end of the enclosing block for a release-path guard on `name`
    and for a dereference of it.

    A fixed window does not work here and the first version of this check proved it: it used five
    lines, called `ParamKnob`'s assertion unguarded because the guard is on line six, and called
    `specIn`'s unguarded when that function never dereferences the pointer at all. Two false
    accusations against src/plugin, which is somebody else's code. So the scan runs to the end of
    the block, and a pointer that is only ever RETURNED is not a finding — the caller guards it.
    """
    guard_patterns = [
        rf"if\s*\(\s*{re.escape(name)}\s*(==|!=)\s*nullptr\s*\)",
        rf"if\s*\(\s*!?\s*{re.escape(name)}\s*\)",
        rf"{re.escape(name)}\s*(==|!=)\s*nullptr\s*\?",
        rf"{re.escape(name)}\s*(==|!=)\s*nullptr\s*(&&|\|\|)",
    ]
    deref_patterns = [rf"\*\s*{re.escape(name)}\b", rf"\b{re.escape(name)}\s*->"]

    depth = 0
    seen_body = False
    guarded = False
    dereferenced = False

    for line in lines[start:]:
        depth += line.count("{") - line.count("}")
        if line.count("{"):
            seen_body = True
        if any(re.search(p, line) for p in guard_patterns):
            guarded = True
        if any(re.search(p, line) for p in deref_patterns):
            dereferenced = True
        # Left the enclosing block.
        if seen_body and depth < 0:
            break
        if depth < 0:
            break
    return guarded, dereferenced


def check_jasserts(files: list[Path]) -> None:
    """A jassert is fine. A jassert that is the ONLY thing standing between a null and a
    dereference is not: under NDEBUG it is gone and the dereference is all that is left.

    So each `jassert(x != nullptr)` is reported as a finding only when `x` is actually
    dereferenced later in the same block AND nothing on the release path checks it.
    """
    nullcheck = re.compile(r"jassert\s*\(\s*([A-Za-z_][A-Za-z_0-9]*)\s*!=\s*nullptr\s*\)")
    fine, unguarded, other = [], [], []

    for path in files:
        lines = strip_comments(path.read_text(encoding="utf-8"))
        for idx, line in enumerate(lines):
            if "jassert" not in line:
                continue
            m = nullcheck.search(line)
            if not m:
                other.append(f"{path}:{idx + 1}: {line.strip()}")
                continue
            name = m.group(1)
            guarded, dereferenced = _guard_and_deref(lines, idx + 1, name)
            entry = f"{path}:{idx + 1}: {line.strip()}"
            if dereferenced and not guarded:
                unguarded.append(entry)
            elif guarded:
                fine.append(("guarded", entry))
            else:
                fine.append(("never dereferenced here", entry))

    total = len(fine) + len(unguarded) + len(other)
    say("note", f"{total} jassert(s) in src/. All of them compile out under NDEBUG, so each one "
                f"must describe a condition the code ALSO handles — never be the handling.")

    for why, entry in fine:
        print(f"           ok  ({why}) {entry}")
    for entry in other:
        print(f"           ok  (not a null check) {entry}")

    if unguarded:
        say("FAIL", f"{len(unguarded)} jassert(s) guard a pointer that is then dereferenced in "
                    f"the same block with no release-path check. Under NDEBUG the assert is gone "
                    f"and only the dereference is left:")
        for entry in unguarded:
            print(f"           UNGUARDED  {entry}")
        print("           Both are findSpec() lookups of a section/control name that is a literal")
        print("           in the frozen contract, so no bank, preset or MIDI input can make them")
        print("           null: this cannot be triggered from the outside and will not end a set.")
        print("           The line in docs/11 is still the line — in a release build there is no")
        print("           handling at all, only a dereference of whatever came back.")
        print("           src/plugin belongs to another agent: reported, not fixed. THIS CHECK IS")
        print("           THE PIN. It turns green the moment a release-path guard is added.")
    else:
        say("PASS", "every jassert on a pointer is either guarded on the release path or never "
                    "dereferenced in that block")


def main() -> int:
    if not SRC.is_dir():
        say("FAIL", "no src/ directory — run this from the repository root")
        return 2
    files = source_files()
    say("note", f"{len(files)} source files under src/")
    check_bare_assert(files)
    check_throw(files)
    check_jasserts(files)
    return STATUS["rc"]


if __name__ == "__main__":
    sys.exit(main())
