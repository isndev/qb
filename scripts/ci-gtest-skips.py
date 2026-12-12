#!/usr/bin/env python3
"""ci-gtest-skips.py -- a CI row shows every skip and every reading of its suite, and holds the skips.

WHY THIS EXISTS
---------------
`ctest --output-on-failure` runs one entry per test binary: a `GTEST_SKIP()` inside an entry whose other cases pass
is "Passed" and prints nothing, and so is every line a case prints as its reading (`[  WRITE   ] ...`, the version
it ran on, what OpenSSL answered). A case that skips on a row for good -- its premise broken there -- stays green and
silent, and a reading a case was written to give is never seen. This script makes both visible, and holds the skips
against a list committed per row, so that a new skip, or a listed one that runs again, is a change somebody reads.

WHAT IT READS
-------------
* gtest's XML (`GTEST_OUTPUT=xml:<dir>/`, one file per binary run; a binary run twice -- the per-backend matrix --
  writes `<name>_1.xml` and so on): every `<testcase>` with a `<skipped>` child is a skipped case, its message the
  skip's. A case that ran has none.
* ctest's JUnit (`ctest --output-junit`): an entry ctest itself skipped, and each entry's output (`<system-out>`),
  kept whole for a passed entry only with `--test-output-size-passed` raised (CTest cuts it at 1024 bytes otherwise).
  Its readings are the lines that open with a bracketed marker of the case's own -- `[  NAME    ] ` -- never one of
  GoogleTest's (`RUN`, `OK`, `FAILED`, `SKIPPED`, `PASSED`, `DISABLED`, `DEATH`, `WARNING`, the rules).

WHAT IT HOLDS
-------------
`--list <file>`: one name a line -- `Suite.Case` for a gtest case (parameterised names as gtest writes them),
`ctest:<entry>` for an entry ctest skipped --, `#` lines and blank lines ignored (a `#` reason above each group). A
skip not listed fails the row; so does a listed name that ran, or that the row never registered. A row whose list
does not exist is MEASURED: the script prints the list it would hold, in that file's format, and fails nothing -- the
lists are measured from a run, never typed.

`--self-test` is the step's negative control: a planted skip not listed must fail the comparison, a listed case that
ran must fail it, a list that matches must pass it, and a reading must be found and a gtest marker must not.
"""

import argparse
import glob
import os
import re
import sys
import tempfile
import xml.etree.ElementTree as ET

GTEST_MARKERS = {"RUN", "OK", "FAILED", "SKIPPED", "PASSED", "DISABLED", "DEATH", "WARNING"}
MARKER = re.compile(r"^\[ *([^\]]*?) *\] ")


def gtest_skips(gtest_dir):
    """{name: message} of every skipped gtest case, and the set of every case that ran or skipped, by name."""
    skipped, seen = {}, set()
    for path in sorted(glob.glob(os.path.join(gtest_dir, "*.xml"))):
        try:
            root = ET.parse(path).getroot()
        except ET.ParseError as error:
            print(f"::warning::{os.path.basename(path)}: not read ({error})")
            continue
        for case in root.iter("testcase"):
            name = f"{case.get('classname')}.{case.get('name')}"
            seen.add(name)
            skip = case.find("skipped")
            if skip is not None:
                skipped.setdefault(name, one_line(skip.get("message") or skip.text or ""))
    return skipped, seen


def one_line(message):
    """A skip's message on one line: gtest writes `file:line` on the first, the message after it."""
    lines = [line.strip() for line in message.strip().splitlines() if line.strip()]
    if len(lines) > 1 and re.search(r":\d+$", lines[0]):
        lines = lines[1:] + [f"({os.path.basename(lines[0])})"]
    return " ".join(lines)


def junit_entries(junit_path):
    """[(entry, skipped, output)] of every ctest entry."""
    entries = []
    if not junit_path or not os.path.exists(junit_path):
        return entries
    for case in ET.parse(junit_path).getroot().iter("testcase"):
        out = case.find("system-out")
        entries.append((case.get("name"), case.find("skipped") is not None, (out.text or "") if out is not None else ""))
    return entries


def readings(output):
    """The lines of an entry's output that open with a marker of the case's own."""
    lines = []
    for line in output.splitlines():
        match = MARKER.match(line)
        if not match:
            continue
        word = match.group(1).strip()
        if not word or word in GTEST_MARKERS or set(word) <= set("-="):
            continue
        lines.append(line)
    return lines


def read_list(path):
    names = set()
    with open(path, encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if line and not line.startswith("#"):
                names.add(line)
    return names


def compare(skipped, seen, listed):
    """The problems: a skip not listed, a listed name that ran, a listed name never registered."""
    problems = []
    for name in sorted(set(skipped) - listed):
        problems.append(f"skipped and not listed: {name}")
    for name in sorted(listed - set(skipped)):
        problems.append(f"listed and ran: {name}" if name in seen else f"listed and never registered on this row: {name}")
    return problems


def run(args):
    skipped, seen = gtest_skips(args.gtest_dir)
    entries = junit_entries(args.junit)
    for entry, was_skipped, _ in entries:
        if was_skipped:
            skipped.setdefault(f"ctest:{entry}", "skipped by ctest")
        seen.add(f"ctest:{entry}")

    print(f"== {args.row}: {len(seen)} gtest case(s) and ctest entries read, {len(skipped)} skipped")
    for name in sorted(skipped):
        print(f"[skip] {name}: {skipped[name]}")
    shown = 0
    for entry, _, output in entries:
        for line in readings(output):
            print(f"[read] {entry}: {line}")
            shown += 1
    print(f"== {args.row}: {shown} reading line(s)")

    if not os.path.exists(args.list):
        print(f"::warning::{args.row}: no list at {args.list} -- MEASURED, nothing held. The list this row would hold:")
        print(f"# {args.row}: measured from a run")
        for name in sorted(skipped):
            print(f"# {skipped[name]}".rstrip())
            print(name)
        return 0
    problems = compare(skipped, seen, read_list(args.list))
    for problem in problems:
        print(f"::error::{args.row}: {problem}")
    return 1 if problems else 0


def self_test():
    """The negative control: each planted defect must be refused, the clean case accepted."""
    failures = []
    with tempfile.TemporaryDirectory() as work:
        gtest_dir = os.path.join(work, "gtest")
        os.mkdir(gtest_dir)
        with open(os.path.join(gtest_dir, "planted.xml"), "w", encoding="utf-8") as handle:
            handle.write('<testsuites><testsuite name="Planted">'
                         '<testcase name="Ran" classname="Planted" result="completed"/>'
                         '<testcase name="Skips" classname="Planted" result="skipped"><skipped message="dir/f.cpp:12&#x0A;a premise"/></testcase>'
                         '</testsuite></testsuites>')
        skipped, seen = gtest_skips(gtest_dir)
        if skipped != {"Planted.Skips": "a premise (f.cpp:12)"}:
            failures.append(f"the planted skip was not read: {skipped}")
        if compare(skipped, seen, set()) == []:
            failures.append("a skip not listed passed")
        if compare(skipped, seen, {"Planted.Skips", "Planted.Ran"}) == []:
            failures.append("a listed case that ran passed")
        if compare(skipped, seen, {"Planted.Skips", "Planted.Gone"}) == []:
            failures.append("a listed case never registered passed")
        if compare(skipped, seen, {"Planted.Skips"}) != []:
            failures.append("a list that matches was refused")
        found = readings("[ RUN      ] A.B\n[  WRITE   ] a reading\n[       OK ] A.B (1 ms)\n[----------] 1 test\n[  DEATH   ] x\n"
                         "[WARNING] gtest's own\n")
        if found != ["[  WRITE   ] a reading"]:
            failures.append(f"the readings are not the case's own lines: {found}")
    for failure in failures:
        print(f"::error::ci-gtest-skips self-test: {failure}")
    print(f"ci-gtest-skips self-test: {'FAILED' if failures else 'every planted defect refused, the clean case accepted'}")
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--gtest-dir")
    parser.add_argument("--junit")
    parser.add_argument("--row")
    parser.add_argument("--list")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    if not (args.gtest_dir and args.row and args.list):
        parser.error("--gtest-dir, --row and --list are needed")
    return run(args)


if __name__ == "__main__":
    sys.exit(main())
