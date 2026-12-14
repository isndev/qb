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
One document: ctest's JUnit (`ctest --output-junit`), each entry's output (`<system-out>`) kept whole for a passed
entry only with `--test-output-size-passed` raised (CTest cuts it at 1024 bytes otherwise). From a GoogleTest entry's
output: every case it ran (`[ RUN      ] Suite.Case`), every case it skipped with the message gtest printed before it
(after `file:line: Skipped`), and its readings -- the lines that open with a bracketed marker of the case's own,
`[  NAME    ] `, never one of GoogleTest's (`RUN`, `OK`, `FAILED`, `SKIPPED`, `PASSED`, `DISABLED`, `DEATH`, `WARNING`,
the rules). A case's skip is its own line, `[  SKIPPED ] Suite.Case (N ms)`, read wherever it starts in a line
(another writer can leave a partial line before it: stdout and stderr share CTest's pipe) and with or without its
elapsed time (GTEST_PRINT_TIME=0 prints none). gtest's closing summary repeats every skipped name with no time either
(`[  SKIPPED ] N tests, listed below:`, then one name a line); it follows the binary's own end line, and nothing after
that line is read as a case's skip. A disabled case -- `DISABLED_` opens its suite's name or its own -- is a skip by
another door, read and held as one: gtest names each disabled case of a suite that runs (`[ DISABLED ]
Suite.DISABLED_Case`, no time) and only counts the others, at its end (`YOU HAVE N DISABLED TESTS`, after the binary's
own end line): a suite whose every case is disabled never starts, and no line of the output names its cases. An entry
ctest did not run is one too: one it skipped (a <skipped> element), and one with the DISABLED property
(status="disabled", no <skipped> element, "Disabled" for its output). The output of an entry ctest skipped is read as
any other's: a qb test binary of which no case ran exits with the no-case-ran code, which ctest reports Skipped
(cmake/qbTestMain.cmake), and its cases' skips and their messages are still the row's. A GoogleTest entry -- one whose
output holds a case's start or gtest's start line -- that passed and whose output holds no end line of the binary's own
was cut: its skips are unread, and the row fails. The binary's own end line (`[==========] N tests from M test suites
ran.`) is the LAST end line of the output, counting what its FIRST start line counted (`[==========] Running N tests
from M test suites.`), with no case started after it: a run nested in a case -- the binary run again from inside one,
a child printing its own run -- has end lines of its own, and an output cut after one of them is cut all the same.
gtest's XML (GTEST_OUTPUT) is not read: one document per entry, where a binary two entries run at once would write one
file over the other.

WHAT IT HOLDS
-------------
`--list <file>`: one header line naming the row it is read for (`# <row>: ...`, the `--row` given; a list with no
header, or with another row's, is refused), then one name a line, each once -- `Suite.Case` for a gtest case
(parameterised names as gtest writes them; a disabled case gtest names, `Suite.DISABLED_Case`, the same),
`disabled:<entry>:<n>` for the n disabled cases of an entry that gtest counts and names nowhere, `ctest:<entry>` for an
entry ctest skipped or disabled. Names only: a reason or a `file:line` an edit of the case can make false is printed by
the run (`[skip]`), never committed -- a list holding another `#` line, or a blank one, is refused. A skip not listed
fails the row; so does a listed name that ran, or that the row never registered. A listed case that ran on a tree that
did not change is the designed signal that the RUNNER changed: a list holds facts about runners -- the cores a case
needs, the OpenSSL the package manager installs --, and its message says so, and says what to do: remove the name
from the row's list. A row whose list does not exist is MEASURED: the script prints the list it would hold, in that
file's format, and fails nothing -- the lists are measured from a run, never typed.

WHAT A LIST CANNOT SAY
----------------------
A list is one set of names per row, and two things follow, by design:
- The entries of a row are merged: a name is skipped on the row when one of its entries skipped it. A binary
  registered once per event-loop backend (QB_IO_EV_TEST_BACKENDS, tests/io/system/CMakeLists.txt) is several entries
  of one row, and a list cannot say "skips under io_uring, runs under epoll": a listed case that skipped under one of
  them and now skips under every one holds as before, and so does the reverse.
- A listed case is held by its name, never by its reason or its site: a second, new skip inside a listed case --
  another premise, another line -- holds as the first did. Its `[skip]` line prints the message the run gave, and
  nothing compares that message with an earlier run's.

`--self-test` is the step's negative control: a planted skip not listed must fail the comparison, a listed case that
ran must fail it and be told as a runner's change with what to do, a list that matches must pass it, a list holding a
reason line, no header or another row's, or a name twice must be refused and a names-only one read (the one the
measuring mode prints among them), an output cut before its end line or after a nested run's must fail and a whole
one holding a nested run must not, a skip line after a partial line or without its time must be read and a name of
the closing summary must not, a disabled case gtest names, the disabled cases it only counts (an entry of nothing else
among them) and an entry ctest disabled must each be held, what a list cannot say must hold as this doc says and be
said here, and a reading must be found and a gtest marker must not.
"""

import argparse
import os
import re
import sys
import tempfile
import xml.etree.ElementTree as ET

GTEST_MARKERS = {"RUN", "OK", "FAILED", "SKIPPED", "PASSED", "DISABLED", "DEATH", "WARNING"}
MARKER = re.compile(r"^\[ *([^\]]*?) *\] ")


RUN = re.compile(r"^\[ RUN      \] (\S+)$", re.M)
SKIPPED = re.compile(r"\[  SKIPPED \] (\S+)(?: \(\d+ ms\))?$")
SKIP_AT = re.compile(r"^(.*):(\d+): Skipped$")
START = re.compile(r"^\[==========\] Running (\d+) tests? from (\d+) test suites?\.$")
END = re.compile(r"^\[==========\] (\d+) tests? from (\d+) test suites? ran")
DISABLED = re.compile(r"\[ DISABLED \] (\S+)$")
DISABLED_COUNT = re.compile(r"YOU HAVE (\d+) DISABLED TESTS?$")
HEADER = re.compile(r"^# (\S+):")


def one_line(lines):
    """A skip's message on one line, gtest's `file:line` at its end."""
    lines = [line.strip() for line in lines if line.strip()]
    if lines and SKIP_AT.match(lines[0]):
        where = SKIP_AT.match(lines[0])
        lines = lines[1:] + [f"({os.path.basename(where.group(1))}:{where.group(2)})"]
    return " ".join(lines)


def entry_skips(lines):
    """{name: message} of the cases an entry's output lines say they skipped: a case's own `[  SKIPPED ]` line, read
    wherever it starts in a line -- another writer can leave a partial line before it -- and with or without its
    elapsed time. Given the lines BEFORE the binary's own end line: gtest's closing summary after it repeats the skipped
    names, with no time either, and is no case's own line."""
    skipped, pending = {}, None
    for line in lines:
        if SKIP_AT.match(line):
            pending = [line]
            continue
        match = SKIPPED.search(line)
        if match:
            skipped.setdefault(match.group(1), one_line(pending or []))
            pending = None
            continue
        if pending is not None:
            if RUN.match(line):
                pending = None
            else:
                pending.append(line)
    return skipped


def entry_disabled(entry, lines, end):
    """{name: message} of the cases an entry's output says are disabled (`DISABLED_` opens the suite's or the case's
    name): each case gtest names, `[ DISABLED ] Suite.DISABLED_Case`, read before the binary's own end line as a skip
    line is; and, as `disabled:<entry>:<n>`, the n more that its closing count after that line holds (`YOU HAVE N
    DISABLED TESTS`) -- the cases of a suite whose every case is disabled: that suite never starts, and gtest names
    none of them."""
    disabled = {}
    for line in lines[:end]:
        match = DISABLED.search(line)
        if match:
            disabled.setdefault(match.group(1), "disabled by its name (DISABLED_): gtest does not run it")
    counts = [int(match.group(1)) for match in map(DISABLED_COUNT.search, lines[end + 1:] if end is not None else [])
              if match]
    more = counts[-1] - len(disabled) if counts else 0
    if more > 0:
        disabled[f"disabled:{entry}:{more}"] = (f"{more} case(s) gtest counts as disabled ({counts[-1]} in all) and "
                                                "names nowhere: a suite whose every case is disabled never starts")
    return disabled


def is_gtest(lines):
    """Whether an entry's output is a GoogleTest binary's: a case's start or gtest's own start line (a binary whose
    every case is disabled starts none)."""
    return any(RUN.match(line) or START.match(line) for line in lines)


def own_end(lines):
    """The index of the binary's own end line among an entry's output lines, None when there is none (cut, a crash):
    the LAST end line, counting the cases and suites the FIRST start line counted, no case started after it. An end
    line followed by a case's start, or counting what another start line counted, closes a nested run -- the binary
    run again from inside a case, a child printing its own run -- and an output cut after it is cut all the same."""
    start = next((match for match in map(START.match, lines) if match), None)
    for index in range(len(lines) - 1, -1, -1):
        if RUN.match(lines[index]):
            return None
        end = END.match(lines[index])
        if end:
            return index if start is not None and end.groups() == start.groups() else None
    return None


def junit_entries(junit_path):
    """[(entry, why ctest did not run it or None, it failed, output)] of every ctest entry: ctest writes an entry it
    skipped with a <skipped> element, and one with the DISABLED property as status="disabled", with none."""
    entries = []
    for case in ET.parse(junit_path).getroot().iter("testcase"):
        out = case.find("system-out")
        failed = case.find("failure") is not None or case.find("error") is not None
        if case.get("status") == "disabled":
            not_run = "disabled (its DISABLED property): ctest did not run it"
        else:
            not_run = "skipped by ctest" if case.find("skipped") is not None else None
        entries.append((case.get("name"), not_run, failed, (out.text or "") if out is not None else ""))
    return entries


def read_suite(entries):
    """What the entries say: {name: message} skipped, every name that ran or was skipped, the problems of reading."""
    skipped, seen, problems = {}, set(), []
    for entry, not_run, failed, output in entries:
        seen.add(f"ctest:{entry}")
        if not_run:
            skipped.setdefault(f"ctest:{entry}", not_run)  # and its cases are read below, as any entry's
        lines = output.splitlines()
        if not is_gtest(lines):
            continue  # no GoogleTest entry
        seen.update(RUN.findall(output))
        end = own_end(lines)
        for name, message in entry_skips(lines[:end]).items():  # the whole output when it holds no end line of its own
            skipped.setdefault(name, message)
        for name, message in entry_disabled(entry, lines, end).items():
            skipped.setdefault(name, message)
        if end is None and not failed:
            problems.append(f"{entry}: its output holds no end line of the binary's own -- cut, its skips unread")
    return skipped, seen, problems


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


def list_header(row):
    """The first line of a row's list, as the measuring mode prints it."""
    return f"# {row}: the cases this row skips, measured from a run (each reason: the run's [skip] lines)"


def read_list(path, row):
    """The names a list holds, and its problems: a first line that is not the header of the row it is read for
    (`# <row>: ...`), and anything but names after it -- a reason, a blank line, a name listed twice."""
    names, problems = set(), []
    base = os.path.basename(path)
    with open(path, encoding="utf-8") as handle:
        lines = [line.rstrip("\n") for line in handle]
    header = HEADER.match(lines[0]) if lines else None
    if header is None:
        problems.append(f"{base}:1: no header line -- a list opens with `# {row}: ...`, the row it is read for")
    elif header.group(1) != row:
        problems.append(f"{base}:1: the header of another row, {header.group(1)} -- this list is read for {row}")
    for number, line in enumerate(lines, 1):
        if number == 1 and (header is not None or line.startswith("#")):
            continue  # the header, or the line that stands in its place (refused above)
        if not line or line.startswith("#") or line != line.strip():
            problems.append(f"{base}:{number}: a list holds names only, one a line: {line!r}")
        elif line in names:
            problems.append(f"{base}:{number}: {line} is listed twice")
        else:
            names.add(line)
    return names, problems


def compare(skipped, seen, listed, where="the row's list"):
    """The problems: a skip not listed, a listed name that ran, a listed name never registered."""
    problems = []
    for name in sorted(set(skipped) - listed):
        problems.append(f"skipped and not listed: {name}")
    for name in sorted(listed - set(skipped)):
        if name in seen:
            problems.append(f"listed and ran: {name} -- it no longer skips on this row: a change of the tree, or, with "
                            f"none, the designed signal that the RUNNER changed (its cores, the OpenSSL its package "
                            f"manager installs); remove the name from {where}")
        else:
            problems.append(f"listed and never registered on this row: {name}")
    return problems


def run(args):
    entries = junit_entries(args.junit)
    skipped, seen, problems = read_suite(entries)
    gtest_entries = sum(1 for _, _, _, output in entries if is_gtest(output.splitlines()))
    print(f"== {args.row}: {len(entries)} ctest entries ({gtest_entries} GoogleTest), {len(seen) - len(entries)} distinct cases "
          f"run, {len(skipped)} skipped")
    for name in sorted(skipped):
        print(f"[skip] {name}: {skipped[name]}")
    shown = 0
    for entry, _, _, output in entries:
        for line in readings(output):
            print(f"[read] {entry}: {line}")
            shown += 1
    print(f"== {args.row}: {shown} reading line(s)")
    for problem in problems:
        print(f"::error::{args.row}: {problem}")

    if not os.path.exists(args.list):
        print(f"::warning::{args.row}: no list at {args.list} -- MEASURED, nothing held. The list this row would hold:")
        print(list_header(args.row))
        for name in sorted(skipped):
            print(name)
        return 1 if problems else 0
    listed, malformed = read_list(args.list, args.row)
    held = malformed + compare(skipped, seen, listed, args.list)
    for problem in held:
        print(f"::error::{args.row}: {problem}")
    return 1 if problems or held else 0


def self_test():
    """The negative control: each planted defect must be refused, the clean case accepted."""
    failures = []
    output = ("Running main() from gtest_main.cc\n[==========] Running 2 tests from 1 test suite.\n"
              "[ RUN      ] Planted.Ran\n[  WRITE   ] a reading\n[       OK ] Planted.Ran (1 ms)\n"
              "[ RUN      ] Planted.Skips\ndir/f.cpp:12: Skipped\na premise\n\n[  SKIPPED ] Planted.Skips (0 ms)\n"
              "[  DEATH   ] a child's line\n[WARNING] gtest's own\n"
              "[==========] 2 tests from 1 test suite ran. (1 ms total)\n[  PASSED  ] 1 test.\n"
              "[  SKIPPED ] 1 test, listed below:\n[  SKIPPED ] Planted.Skips\n")
    with tempfile.TemporaryDirectory() as work:
        junit = os.path.join(work, "junit.xml")
        root = ET.Element("testsuite")
        all_skipped = output.replace("[ RUN      ] Planted.Ran\n[  WRITE   ] a reading\n[       OK ] Planted.Ran (1 ms)\n", "")
        for name, text in (("planted", output), ("planted-cut", output.split("[==========] 2 tests")[0]),
                           ("planted-no-case-ran", all_skipped)):
            case = ET.SubElement(root, "testcase", name=name)
            ET.SubElement(case, "system-out").text = text
            if name == "planted-no-case-ran":
                ET.SubElement(case, "skipped")  # ctest skipped it: its binary exited with the no-case-ran code
        ET.ElementTree(root).write(junit)
        entries = junit_entries(junit)
    no_case_ran = read_suite(entries[2:])
    if set(no_case_ran[0]) != {"ctest:planted-no-case-ran", "Planted.Skips"}:
        failures.append(f"an entry ctest skipped hid its cases' skips: {no_case_ran[0]}")
    skipped, seen, problems = read_suite(entries[:1])
    if skipped != {"Planted.Skips": "a premise (f.cpp:12)"}:
        failures.append(f"the planted skip was not read: {skipped}")
    if problems:
        failures.append(f"a whole output was taken for a cut one: {problems}")
    if not read_suite(entries[1:])[2]:
        failures.append("an output cut before gtest's end line passed")
    # A run nested in a case -- the binary run again from inside one, a child printing its own run -- has start and end
    # lines of its own: an output cut after such an end line is cut all the same.
    def cut(text):
        return read_suite([("planted-nested", False, False, text)])[2]
    start = "[==========] Running 3 tests from 1 test suite.\n[----------] Global test environment set-up.\n"
    child = ("[==========] Running 1 test from 1 test suite.\n[ RUN      ] Planted.Child\n"
             "[       OK ] Planted.Child (0 ms)\n[==========] 1 test from 1 test suite ran. (0 ms total)\n"
             "[  PASSED  ] 1 test.\n")
    again = (start + "".join(f"[ RUN      ] Planted.{c}\n[       OK ] Planted.{c} (0 ms)\n" for c in "ABC")
             + "[==========] 3 tests from 1 test suite ran. (1 ms total)\n[  PASSED  ] 3 tests.\n")
    if not cut(start + "[ RUN      ] Planted.Parent\n" + again + "[       OK ] Planted.Parent (1 ms)\n"
               "[ RUN      ] Planted.Next\n"):
        failures.append("an output cut after a nested run's end line, a case started after it, passed")
    if not cut(start + "[ RUN      ] Planted.Parent\n" + child):
        failures.append("an output cut after a nested end line counting other cases than its start line passed")
    whole = (start + "[ RUN      ] Planted.Parent\n" + child + "[       OK ] Planted.Parent (1 ms)\n"
             + "".join(f"[ RUN      ] Planted.{c}\n[       OK ] Planted.{c} (0 ms)\n" for c in "BC")
             + "[==========] 3 tests from 1 test suite ran. (2 ms total)\n[  PASSED  ] 3 tests.\n")
    if cut(whole):
        failures.append(f"a whole output holding a nested run was taken for a cut one: {cut(whole)}")
    # A case's own skip line after a partial line another writer left (stdout and stderr share CTest's pipe), and one
    # without its elapsed time (GTEST_PRINT_TIME=0); gtest's closing summary, after the binary's own end line, repeats
    # the skipped names with no time either and is no case's own line.
    def read(text):
        return read_suite([("planted-lines", False, False, text)])
    two = "[==========] Running 2 tests from 1 test suite.\n[ RUN      ] Planted.Ran\n"
    glued = read(two + "[       OK ] Planted.Ran (1 ms)\n[ RUN      ] Planted.Glued\ndir/f.cpp:12: Skipped\na premise\n\n"
                 "progress 3/7...[  SKIPPED ] Planted.Glued (0 ms)\n"
                 "[==========] 2 tests from 1 test suite ran. (1 ms total)\n[  PASSED  ] 1 test.\n")
    if glued[0] != {"Planted.Glued": "a premise (f.cpp:12)"} or glued[2]:
        failures.append(f"a skip line that follows a partial line was not read: {glued[0]} {glued[2]}")
    untimed = read(two + "[       OK ] Planted.Ran\n[ RUN      ] Planted.Untimed\ndir/f.cpp:12: Skipped\na premise\n\n"
                   "[  SKIPPED ] Planted.Untimed\n[==========] 2 tests from 1 test suite ran.\n[  PASSED  ] 1 test.\n"
                   "[  SKIPPED ] 1 test, listed below:\n[  SKIPPED ] Planted.Untimed\n")
    if untimed[0] != {"Planted.Untimed": "a premise (f.cpp:12)"} or untimed[2]:
        failures.append(f"a skip line printed without its elapsed time was not read: {untimed[0]} {untimed[2]}")
    summary = read(two + "[       OK ] Planted.Ran (1 ms)\n[ RUN      ] Planted.Skips\n[  SKIPPED ] Planted.Skips (0 ms)\n"
                   "[==========] 2 tests from 1 test suite ran. (1 ms total)\n[  PASSED  ] 1 test.\n"
                   "[  SKIPPED ] 2 tests, listed below:\n[  SKIPPED ] Planted.Skips\n[  SKIPPED ] Planted.OnlyListed\n")
    if set(summary[0]) != {"Planted.Skips"}:
        failures.append(f"a name of gtest's closing summary was read as a case's own skip: {sorted(summary[0])}")
    # Skips by another door. gtest names a disabled case of a suite that runs (`[ DISABLED ] ...`) and only counts, at
    # its end, the cases of a suite whose every case is disabled (that suite never starts); ctest writes an entry with
    # the DISABLED property as status="disabled", no <skipped> element, "Disabled" as its output.
    def disabled(text):
        return read_suite([("planted-disabled-cases", False, False, text)])[0]
    off = ("[==========] Running 1 test from 1 test suite.\n[ RUN      ] Planted.Ran\n[       OK ] Planted.Ran (1 ms)\n"
           "[ DISABLED ] Planted.DISABLED_Off\n[==========] 1 test from 1 test suite ran. (1 ms total)\n"
           "[  PASSED  ] 1 test.\n\n  YOU HAVE {} DISABLED TESTS\n\n")
    named = disabled(off.format(1).replace("TESTS", "TEST"))
    if set(named) != {"Planted.DISABLED_Off"}:
        failures.append(f"a case disabled by its name was not held: {named}")
    counted = disabled(off.format(3))
    if set(counted) != {"Planted.DISABLED_Off", "disabled:planted-disabled-cases:2"}:
        failures.append(f"disabled cases gtest counts and does not name were not held: {counted}")
    nothing_ran = disabled("[==========] Running 0 tests from 0 test suites.\n"
                           "[==========] 0 tests from 0 test suites ran. (0 ms total)\n[  PASSED  ] 0 tests.\n\n"
                           "  YOU HAVE 2 DISABLED TESTS\n\n")
    if set(nothing_ran) != {"disabled:planted-disabled-cases:2"}:
        failures.append(f"an entry whose every case is disabled was not read: {nothing_ran}")
    with tempfile.TemporaryDirectory() as work:
        junit = os.path.join(work, "disabled.xml")
        root = ET.Element("testsuite")
        case = ET.SubElement(root, "testcase", name="planted-disabled-entry", status="disabled")
        ET.SubElement(case, "system-out").text = "Disabled"
        ET.ElementTree(root).write(junit)
        disabled_entry = read_suite(junit_entries(junit))[0]
    if set(disabled_entry) != {"ctest:planted-disabled-entry"}:
        failures.append(f"an entry ctest disabled (its DISABLED property) was not held: {disabled_entry}")
    if compare(skipped, seen, set()) == []:
        failures.append("a skip not listed passed")
    if compare(skipped, seen, {"Planted.Skips", "Planted.Ran"}) == []:
        failures.append("a listed case that ran passed")
    # A listed case that ran on a tree that did not change is a fact of the runner: the message says so, and what to do.
    told = [problem for problem in compare(skipped, seen, {"Planted.Skips", "Planted.Ran"}) if "Planted.Ran" in problem]
    if not told or "RUNNER" not in told[0] or "remove the name" not in told[0]:
        failures.append(f"a listed case that ran is not told as the designed signal of a runner's change, with what to do: "
                        f"{told}")
    if compare(skipped, seen, {"Planted.Skips", "Planted.Gone"}) == []:
        failures.append("a listed case never registered passed")
    if compare(skipped, seen, {"Planted.Skips"}) != []:
        failures.append("a list that matches was refused")
    with tempfile.TemporaryDirectory() as work:
        def written(name, text):
            path = os.path.join(work, name)
            with open(path, "w", encoding="utf-8") as handle:
                handle.write(text)
            return path
        reasoned = written("reasoned.txt", "# row: measured\n# a premise (f.cpp:12)\nPlanted.Skips\n")
        plain = written("plain.txt", "# row: measured\nPlanted.Skips\n")
        if not read_list(reasoned, "row")[1]:
            failures.append("a list holding a reason line was read")
        if read_list(plain, "row") != ({"Planted.Skips"}, []):
            failures.append(f"a names-only list was not read: {read_list(plain, 'row')}")
        # The list is the row's: its header names the row it is read for, and a name is held once.
        for name, text, what in (("headless.txt", "Planted.Skips\n", "a list with no header line"),
                                 ("empty.txt", "", "an empty list"),
                                 ("another.txt", "# another-row: measured\nPlanted.Skips\n", "a list headed for another row"),
                                 ("twice.txt", "# row: measured\nPlanted.Skips\nPlanted.Skips\n", "a name listed twice")):
            if not read_list(written(name, text), "row")[1]:
                failures.append(f"{what} was read: {read_list(written(name, text), 'row')}")
        measured = read_list(written("measured.txt", list_header("row") + "\nPlanted.Skips\n"), "row")
        if measured != ({"Planted.Skips"}, []):
            failures.append(f"the list the measuring mode prints was refused: {measured}")
    # What a list cannot say, by design: the entries of a row are merged -- a case skipped under one backend's entry
    # and run under another's holds as one skipped under every entry -- and a listed case is held by its name -- a
    # second skip inside it, another message at another line, holds as the first did. The doc must say both, and the
    # code must do what the doc says.
    runs = output.replace("dir/f.cpp:12: Skipped\na premise\n\n[  SKIPPED ] Planted.Skips (0 ms)\n",
                          "[       OK ] Planted.Skips (1 ms)\n").replace(
        "[  PASSED  ] 1 test.\n[  SKIPPED ] 1 test, listed below:\n[  SKIPPED ] Planted.Skips\n", "[  PASSED  ] 2 tests.\n")
    elsewhere = output.replace("dir/f.cpp:12: Skipped\na premise\n", "dir/f.cpp:99: Skipped\nanother premise\n")
    if "[  SKIPPED ]" in runs or elsewhere == output:
        failures.append("a plant of what a list cannot say did not land")
    for what, merged in (("under one entry of two", [("planted", None, False, runs), ("planted-ev-b", None, False, output)]),
                         ("under every entry", [("planted", None, False, output), ("planted-ev-b", None, False, output)]),
                         ("at another line, for another reason", [("planted", None, False, elsewhere)])):
        held = read_suite(merged)
        if compare(held[0], held[1], {"Planted.Skips"}):
            failures.append(f"a listed case that skips {what} no longer holds as the doc says a list does (one set of "
                            f"names per row, names only): {compare(held[0], held[1], {'Planted.Skips'})}")
    said = " ".join(__doc__.split()).lower()
    missing = [words for words in ("what a list cannot say", "the entries of a row are merged",
                                   "held by its name, never by its reason or its site") if words not in said]
    if missing:
        failures.append(f"the doc does not say what a list cannot say: {missing}")
    if readings(output) != ["[  WRITE   ] a reading"]:
        failures.append(f"the readings are not the case's own lines: {readings(output)}")
    for failure in failures:
        print(f"::error::ci-gtest-skips self-test: {failure}")
    print(f"ci-gtest-skips self-test: {'FAILED' if failures else 'every planted defect refused, the clean case accepted'}")
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--junit")
    parser.add_argument("--row")
    parser.add_argument("--list")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    if not (args.junit and args.row and args.list):
        parser.error("--junit, --row and --list are needed")
    return run(args)


if __name__ == "__main__":
    sys.exit(main())
