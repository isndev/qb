#!/usr/bin/env python3
"""check-reference-capture.py — a closure keeps its own copy of what the function holds by reference.

WHY THIS EXISTS
---------------
`[key]`, where `key` is a `std::string const &`, copies the string into the closure. MSVC 19.51 gives such a
closure a constructor it takes for one that cannot throw: a copy that throws -- a `std::bad_alloc` -- then ends
the program instead of reaching the caller, where every other compiler, and MSVC itself for `[key = key]`, lets
it go on (Huly QB-1284). The member is besides of a const type when the reference is to a const: moving the
closure copies it. `[key = key]` is right everywhere and says what is kept, so the form is the rule; no test of
one closure can stand for the next.

WHAT IT CHECKS
--------------
For every `.h`/`.cpp` under each subject root, every lambda introducer:

  C1  a capture by copy written as a bare name -- `[key]`, `[this, key]`, `[args...]` -- does not name an entity
      the enclosing function declares as a reference: a parameter or a variable whose declarator is `T &key`,
      `T const &key`, `T &&key` or `auto &&key`. The nearest declaration before the closure is the one that counts.

ESCAPE HATCH: `// reference-capture: <reason>` on the introducer's line or the line above it. The reason is
MANDATORY.

WHAT IT DELIBERATELY DOES NOT CATCH
-----------------------------------
It is textual. A reference hidden behind an alias (`using ref = T &;`), one taken by a default capture (`[=]`),
and one a macro declares are invisible to it; the elements of a structured binding are no references to the
language and are not reported.

ANTI-VACUOUS FLOORS
-------------------
Each subject root is `NAME:MIN_FILES:MIN_NAMES` -- the files visited and the bare-name captures whose declaration
was found, per root, never shared: one tree collapsing cannot hide behind another growing.

USAGE
-----
    ./scripts/check-reference-capture.py                    # qb alone, from the qb root: src and tests
    ./scripts/check-reference-capture.py qb/src:200:90 qb/tests:480:900 examples:160:100

Exit status: 0 clean, 1 findings, 2 usage/IO error or a vacuous run.
"""

from __future__ import annotations

import bisect
import importlib.util
import os
import re
import sys

sys.dont_write_bytecode = True  # importing the sibling must not leave a __pycache__ beside it
_spec = importlib.util.spec_from_file_location(
    "check_awaiter_tracking", os.path.join(os.path.dirname(os.path.abspath(__file__)), "check-awaiter-tracking.py")
)
_trk = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_trk)

ANNOTATION_RE = re.compile(r"reference-capture:[ \t]*(\S.*)")
# An introducer: a bracket followed by what may follow one, `[[attributes]]` aside. No expression stands before it: that is
# read apart, one character back over the blanks -- as part of the pattern it is tried from each blank of each line.
INTRODUCER_RE = re.compile(
    r"\[(?!\[)([^\[\]]*(?:\[[^\[\]]*\][^\[\]]*)*)\]\s*(?=[({<]|mutable\b|noexcept\b|constexpr\b|static\b|->)"
)
BARE_NAME_RE = re.compile(r"(\w+)\s*(?:\.\.\.)?")
WINDOW = 9000  # characters read back for a declaration: longer than any function of the corpus
# Words that stand before a name in an expression, never as the type of a declaration.
NOT_A_TYPE = frozenset(
    "return co_return co_await co_yield throw else new delete case goto not and or in if while for switch do sizeof typename".split()
)
LAST_WORD_RE = re.compile(r"(\w+)\s*$")


def split_captures(text: str) -> list[str]:
    """The captures of an introducer, split at its top-level commas."""
    parts, depth, begin = [], 0, 0
    for i, c in enumerate(text):
        if c in "([{<":
            depth += 1
        elif c in ")]}>":
            depth -= 1
        elif c == "," and depth <= 0:
            parts.append(text[begin:i])
            begin = i + 1
    parts.append(text[begin:])
    return [part.strip() for part in parts]


def last_word(text: str) -> str:
    m = LAST_WORD_RE.search(text)
    return m.group(1) if m else ""


def declared_as(before: str, name: str) -> str | None:
    """How the nearest declaration of @p name in @p before declares it: "&", "&&", "" (a value or a pointer), or None."""
    found: str | None = None
    for d in re.finditer(
        r"(?:(&&?)|[\w>\]*])\s*(?:\bconst\s+)?(?:\.\.\.)?\s*\b" + re.escape(name) + r"\s*(?=[,)=;:{(\[])", before
    ):
        # what stands before the reference sign, or the type itself
        if d.group(1):
            head = before[: d.start(1)]
            word = last_word(head)
            if not re.search(r"[\w>\]]\s*$", head) or word in NOT_A_TYPE:
                continue  # an address, or the right side of a logical and
            # `a && b`: a name in lower case, a space, `&&`; `Func &&func`, `auto &&x`: a type
            if d.group(1) == "&&" and head[-1:].isspace() and not re.search(r"(?:\bauto|\b[A-Z]\w*|>)\s$", head):
                continue
        else:
            between = before[d.start() : d.end()]
            head = before[: d.start() + 1]
            if head[-1] not in "*>]" and not re.match(r"\w\s", between):
                continue
            if last_word(head) in NOT_A_TYPE:
                continue
        found = d.group(1) or ""
    return found


def scan_file(path: str) -> tuple[list[str], int]:
    """(findings, bare-name captures whose declaration was found)."""
    try:
        with open(path, encoding="utf-8", errors="replace") as stream:
            raw = stream.read()
    except OSError:
        return ([f"{path}: unreadable"], 0)
    src = _trk.strip_comments(raw)
    lines = [m.start() for m in re.finditer("\n", src)]
    raw_lines = raw.split("\n")
    findings: list[str] = []
    resolved = 0
    for m in INTRODUCER_RE.finditer(src):
        before = src[max(0, m.start() - WINDOW) : m.start()]
        stands = before.rstrip()
        if stands and (stands[-1] in "])>" or last_word(stands[-40:]) not in NOT_A_TYPE and stands[-1].isalnum() or stands[-1] == "_"):
            continue  # a subscript
        for capture in split_captures(m.group(1)):
            bare = BARE_NAME_RE.fullmatch(capture)
            if not bare or bare.group(1) == "this":
                continue
            name = bare.group(1)
            how = declared_as(before, name)
            if how is None:
                continue
            resolved += 1
            if not how:
                continue
            line = bisect.bisect_left(lines, m.start(1)) + 1
            if any((note := ANNOTATION_RE.search(text)) and note.group(1).strip() for text in raw_lines[max(0, line - 2) : line]):
                continue
            pack = "..." if capture.endswith("...") else ""
            findings.append(
                f"{path}:{line}: [C1] the closure captures `{capture}`, which the function holds by reference (`{how}{name}`): MSVC ends "
                f"the program when that copy throws. Write `[{pack}{name} = {name}{pack}]`, or annotate "
                f"`// reference-capture: <reason>`."
            )
    return findings, resolved


def main() -> int:
    qb_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    argv = sys.argv[1:] or [f"{os.path.join(qb_root, 'src')}:200:90", f"{os.path.join(qb_root, 'tests')}:480:900"]
    specs: list[tuple[str, int, int]] = []
    for a in argv:
        parts = a.rsplit(":", 2)
        if a.startswith("--") or len(parts) != 3 or not (parts[1].isdigit() and parts[2].isdigit()):
            print(f"usage error: '{a}' must be NAME:MIN_FILES:MIN_NAMES", file=sys.stderr)
            return 2
        if not os.path.isdir(parts[0]):
            print(f"::error::no such root: {parts[0]}", file=sys.stderr)
            return 2
        specs.append((parts[0], int(parts[1]), int(parts[2])))
    findings: list[str] = []
    files = read = 0
    for root, min_files, min_names in specs:
        visited = names = 0
        for path in _trk.walk(root):
            visited += 1
            f, n = scan_file(path)
            findings.extend(f)
            names += n
        print(f"  {root}: {visited} sources+headers visited (floor {min_files}), {names} bare-name captures resolved (floor {min_names})")
        if visited < min_files or visited == 0:
            print(f"::error::{root} visited {visited} sources, below its floor of {max(min_files, 1)}", file=sys.stderr)
            return 2
        if names < min_names:
            print(f"::error::{root} resolved {names} bare-name captures, below its floor of {min_names}: the scanner no longer sees "
                  f"them", file=sys.stderr)
            return 2
        files, read = files + visited, read + names
    if findings:
        for finding in findings:
            print(f"::error::{finding}", file=sys.stderr)
        print(f"\n{len(findings)} closure capture(s) of a reference by its bare name.", file=sys.stderr)
        return 1
    print(f"OK: {files} files, {read} bare-name captures resolved, none of a reference.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
