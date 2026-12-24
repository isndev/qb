#!/usr/bin/env python3
"""check-sanitizer-lines.py -- every compile and link line of a configured tree carries the sanitizers its lane names.

    check-sanitizer-lines.py <build directory> <the lane's list, as QB_SANITIZE spells it>

A sanitizer lane that stopped instrumenting stays green: its suite passes, testing nothing. So the lane reads, before
it builds, the command each unit is compiled with (compile_commands.json) and the command each program and library is
linked with (the build graph, `ninja -t commands`, which prints every command and runs none), and requires of EVERY
one:

  * each check of the lane's list named by a `-fsanitize=` of the line -- clang 21 took `vptr` out of `undefined`, so a
    list that only spells the group is not the list;
  * no option of the sanitizers' family but that one and `-fno-sanitize-recover`: `-fno-sanitize=` takes a check, or a
    member of a group, away from the unit; `-fsanitize-ignorelist=` takes sources and types; `-fsanitize-trap=` leaves
    no report; `-fsanitize-recover=` lets a program that reported one end well; `-mllvm` reaches the passes themselves
    (the inliner's threshold, which one test unit raises, is the one such option let through). A unit that needs another
    is a decision: it is written here, by name, never found out later;
  * where the lane names `vptr`, no `-fno-rtti`, beside which clang refuses that check.

What it does not see: an attribute in the source (`no_sanitize`), and what the running program is told
(`ASAN_OPTIONS`, a suppression file).

A compiler launcher (`ccache clang++ ...`) is read past. Fewer than FLOOR lines of a kind is a failure whatever they
hold: an empty tree, or a handful of lines, proves nothing. The reading carries its controls: this run's own lines, one
thing changed at a time, each of which must be answered as planted, or the run fails.

Exit status: 0 every line as required, 1 one is not, or too few, or a control answered otherwise, 2 usage.
"""

from __future__ import annotations

import json
import os
import re
import shlex
import subprocess
import sys

FLOOR = 100
FAMILY = re.compile(r"-f(?:no-)?sanitize|-mllvm")
KNOWN = re.compile(r"-fsanitize=|-fno-sanitize-recover(?:=|$)|-mllvm -inline-threshold=")


def split(line: str) -> list[str]:
    try:
        return shlex.split(line)
    except ValueError:  # a custom command's quoting, no compiler's
        return line.split()


def programs(words: list[str]) -> list[str]:
    """What stands before a command's first option: the compiler, and the launcher before it if there is one."""
    n = next((i for i, w in enumerate(words) if w.startswith("-")), len(words))
    return words[:n]


def wrong_with(words: list[str], lane: set[str]) -> str:
    """What is wrong with a line, "" for nothing."""
    named = {check for w in words if w.startswith("-fsanitize=") for check in w.split("=", 1)[1].split(",")}
    if not lane <= named:
        return "does not name " + ",".join(sorted(lane - named))
    # -mllvm with the word it hands on
    options = [f"{w} {after}" if w == "-mllvm" else w for w, after in zip(words, words[1:] + [""])]
    stray = [o for o in options if FAMILY.match(o) and not KNOWN.match(o)]
    if stray:
        return "carries " + " ".join(stray)
    if "vptr" in lane and "-fno-rtti" in words:
        return "carries -fno-rtti, beside which clang refuses vptr"
    return ""


def judged(lines: list[list[str]], kind: str, lane: set[str]) -> list[str]:
    """The errors of one kind of line."""
    errors = []
    for words in lines:
        why = wrong_with(words, lane)
        if why:
            errors.append(f"a {kind} line {why}: " + " ".join(words))
    if len(lines) < FLOOR:
        errors.append(f"{len(lines)} {kind} line(s) read, {FLOOR} at least are expected: this is not the tree the lane "
                      "builds")
    return errors


def controls(lines: list[list[str]], kind: str, lane: set[str]) -> list[str]:
    """The plants on this run's own lines that are not answered as planted."""
    rest, last = lines[:-1], lines[-1]
    one = sorted(lane)[-1]

    def without(words: list[str], check: str) -> list[str]:
        out = []
        for w in words:
            if w.startswith("-fsanitize="):
                w = "-fsanitize=" + ",".join(c for c in w.split("=", 1)[1].split(",") if c != check)
            out.append(w)
        return out

    plants = [(f"{one} not named on one line", rest + [without(last, one)], True),
              ("no sanitizer on one line", rest + [[w for w in last if not w.startswith("-fsanitize=")]], True),
              (f"{one} taken back on one line", rest + [last + ["-fno-sanitize=" + one]], True),
              ("a member of a group taken back on one line", rest + [last + ["-fno-sanitize=alignment"]], True),
              ("a list of sources left out", rest + [last + ["-fsanitize-ignorelist=ignore.txt"]], True),
              ("a trap in place of a report", rest + [last + ["-fsanitize-trap=undefined"]], True),
              ("a report that ends nothing", rest + [last + ["-fsanitize-recover=all"]], True),
              ("an option of the passes", rest + [last + ["-mllvm", "-tsan-instrument-memory-accesses=0"]], True),
              ("the inliner's threshold", rest + [last + ["-mllvm", "-inline-threshold=100000"]], False),
              ("the same list named twice", rest + [last + [w for w in last if w.startswith("-fsanitize=")]], False),
              ("no line at all", [], True)]
    if "vptr" in lane:
        plants.append(("-fno-rtti on one line", rest + [last + ["-fno-rtti"]], True))
    return [label for label, planted, fails in plants if bool(judged(planted, kind, lane)) != fails]


def main(argv: list[str]) -> int:
    lane = {check for check in argv[2].split(",") if check} if len(argv) == 3 else set()
    if not lane:
        print(__doc__, file=sys.stderr)
        return 2
    build = argv[1]
    path = os.path.join(build, "compile_commands.json")
    with open(path, encoding="utf-8") as fh:
        db = json.load(fh)
    compiles = [split(e["command"]) if "command" in e else list(e["arguments"]) for e in db]
    compilers = {programs(words)[-1] for words in compiles if programs(words)}
    # CMake writes a link as `: && <driver> .. && :`: a command of one of the compilers above that compiles no unit.
    graph = subprocess.run(["ninja", "-C", build, "-t", "commands"], check=True, capture_output=True, text=True)
    links = []
    for line in graph.stdout.splitlines():
        part: list[str] = []
        for word in split(line) + ["&&"]:
            if word != "&&":
                part.append(word)
                continue
            if compilers & set(programs(part)) and "-c" not in part:
                links.append(part)
            part = []
    print(f"{path}: {len(compiles)} compile lines, {len(links)} link lines; each must name {','.join(sorted(lane))} "
          "and take nothing back")
    failed = False
    for kind, lines in (("compile", compiles), ("link", links)):
        errors = judged(lines, kind, lane)
        for error in errors[:5]:
            print(f"::error::{error[:700]}")
        if len(errors) > 5:
            print(f"::error::and {len(errors) - 5} more {kind} line(s)")
        failed |= bool(errors)
        if errors:
            continue
        print(f"{kind} lines: {len(lines)}, each as required; the first, verbatim:\n  " + " ".join(lines[0]))
        wrong = controls(lines, kind, lane)
        if wrong:
            print(f"::error::{kind} lines: planted on this run's own and not answered as planted: {'; '.join(wrong)}")
            failed = True
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
