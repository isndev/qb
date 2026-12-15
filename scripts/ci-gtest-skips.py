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
entry only with `--test-output-size-passed` raised (CTest cuts it at 1024 bytes otherwise). A GoogleTest entry -- one
whose output holds gtest's rule, `[==========] ` -- is held by what GoogleTest itself says, where no case writes: the
skipped cases are the ones its closing summary lists after the binary's own end line, `[  SKIPPED ] K tests, listed
below:` then K lines, each `[  SKIPPED ] ` and a name, the whole rest of the line the name. The end line and the start
line are read wherever they start in their line: another writer can leave a partial line before them (an
environment's TearDown() printing with no newline; stdout and stderr share CTest's pipe). What a case prints is shown,
never held: its own skip line, `[  SKIPPED ] Suite.Case (N ms)`, and the message gtest printed before it (after
`file:line: Skipped`) give the `[skip]` line its reason, and a line a case prints that looks like gtest's -- a child's
output logged with a prefix -- is nobody's skip. An output that does not have GoogleTest's form fails the row, by name:
an end line with no start line (gtest's brief form, GTEST_BRIEF, prints no start line and names no skipped case), a
skip count announced with no names or with fewer names than it counts, cases counted and none started (a global
environment's SetUp() that skips stops every case before it starts, and the summary counts them passed). Its readings
-- the lines that open with a bracketed marker of the case's own, `[  NAME    ] `, never one of GoogleTest's (`RUN`,
`OK`, `FAILED`, `SKIPPED`, `PASSED`, `DISABLED`, `DEATH`, `WARNING`, the rules) -- are shown. A disabled case --
`DISABLED_` opens its suite's name or its own -- is a skip by another door, read and held as one: gtest names each
disabled case of a suite that runs (`[ DISABLED ] Suite.DISABLED_Case`, no time) and only counts the others, at its end
(`YOU HAVE N DISABLED TESTS`, after the binary's own end line): a suite whose every case is disabled never starts, and
no line of the output names its cases. An entry ctest did not run is one too: one it skipped (a <skipped> element), and
one with the DISABLED property (status="disabled", no <skipped> element, "Disabled" for its output). The output of an
entry ctest skipped is read as any other's: a qb test binary of which no case ran exits with the no-case-ran code,
which ctest reports Skipped (cmake/qbTestMain.cmake), and its cases' skips and their messages are still the row's. A
GoogleTest entry that passed and whose output holds no end line of the binary's own was cut: its skips are unread, and
the row fails. The binary's own end line (`[==========] N tests from M test suites ran.`) is the LAST end line of the
output, counting what its FIRST start line counted (`[==========] Running N tests from M test suites.`), with no case
started after it: a run nested in a case -- the binary run again from inside one, a child printing its own run -- has
end lines of its own, and an output cut after one of them is cut all the same.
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
fails the row; so does a listed name that ran, or that the row never registered -- judged only when every entry's
skips were read: with one unread (a failure of the row, by its words), a listed name not seen skipped may be one of
them, and is not judged. A listed case that ran on a tree that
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
one holding a nested run must not, the closing summary's names must be held -- after an end or a start line that
follows a partial line, untimed, a name with a space -- and a skip line a case prints must not, an end line with no
start line, a count with no names or fewer, cases counted and none started, colours around gtest's words and an end
line with no summary must each fail by their words, an entry ctest failed whose skips are unread must be told, and a
listed name not seen skipped must not be judged while one is, a disabled case gtest names, the disabled cases it only
counts (an entry of nothing else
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
STARTED = "[ RUN      ] "
SKIPPED = re.compile(r"\[  SKIPPED \] (.+?)(?: \(\d+ ms\))?$")
SKIP_AT = re.compile(r"^(.*):(\d+): Skipped$")
# GoogleTest's own lines (gtest.cc, PrettyUnitTestResultPrinter: 1.14.0, 1.15.2, 1.17.0 and 1.18.0 read, the same).
RULE = "[==========] "
START = re.compile(r"\[==========\] Running (\d+) tests? from (\d+) test suites?\.$")
END = re.compile(r"\[==========\] (\d+) tests? from (\d+) test suites? ran\.")
PASSED = re.compile(r"^\[  PASSED  \] \d+ tests?\.$")
SKIP_COUNT = re.compile(r"^\[  SKIPPED \] (\d+) tests?(, listed below:|\.)$")
SKIP_NAME = re.compile(r"^\[  SKIPPED \] (.+)$")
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


def case_reasons(lines):
    """{name: message} -- shown, never held: the message gtest printed before a case's own `[  SKIPPED ]` line, read
    among the lines before the binary's own end line, wherever the skip line starts and with or without its time."""
    reasons, pending = {}, None
    for line in lines:
        if SKIP_AT.match(line):
            pending = [line]
            continue
        match = SKIPPED.search(line)
        if match:
            reasons.setdefault(match.group(1), one_line(pending or []))
            pending = None
            continue
        if pending is not None:
            if RUN.match(line):
                pending = None
            else:
                pending.append(line)
    return reasons


def closing_summary(lines, end):
    """([name], problem) -- the skipped cases GoogleTest lists after the binary's own end line: its `[  PASSED  ]` line
    right after it, then, when a case skipped, `[  SKIPPED ] K tests, listed below:` and K lines, each `[  SKIPPED ] `
    and a name, the whole rest of the line. A problem when they cannot be read: no summary, a count announced with no
    names (the brief form, GTEST_BRIEF), fewer names than the count."""
    after = lines[end + 1:]
    if not after or not PASSED.match(after[0]):
        return [], "no closing summary of GoogleTest right after its end line"
    at = next((index for index in range(1, len(after)) if SKIP_COUNT.match(after[index])), None)
    if at is None:
        return [], None
    count = SKIP_COUNT.match(after[at])
    announced = int(count.group(1))
    if count.group(2) == ".":
        return [], (f"GoogleTest counts {announced} skipped case(s) and names none -- its brief form (GTEST_BRIEF), "
                    "which no list can be held against")
    names = []
    for line in after[at + 1:at + 1 + announced]:
        match = SKIP_NAME.match(line)
        if match is None:
            break
        names.append(match.group(1))
    if len(names) != announced:
        return names, f"GoogleTest counts {announced} skipped case(s) and {len(names)} name(s) follow its count"
    return names, None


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


def is_gtest(output):
    """Whether an entry's output is a GoogleTest binary's: it holds gtest's rule, `[==========] `, wherever in a line --
    in every form gtest prints (its brief form has no start line, its colours put escapes around the rule)."""
    return RULE in output


def own_end(lines):
    """(index, problem) -- the binary's own end line among an entry's output lines: the LAST end line, counting the
    cases and suites the FIRST start line counted, no case started after it; both read wherever they start in their
    line. An end line followed by a case's start, or counting what another start line counted, closes a nested run --
    the binary run again from inside a case, a child printing its own run -- and an output cut after it is cut all the
    same. A problem when there is none, in words that say why."""
    start = next((match for match in map(START.search, lines) if match), None)
    for index in range(len(lines) - 1, -1, -1):
        if RUN.match(lines[index]):
            return None, "a case started after its last end line: the binary's own end line is not in its output (cut)"
        end = END.search(lines[index])
        if end is None:
            continue
        if start is None:
            return None, ("an end line and no start line (`[==========] Running N tests from M test suites.`) -- "
                          "GoogleTest's brief form (GTEST_BRIEF) prints none, and names no skipped case")
        if end.groups() != start.groups():
            return None, (f"its last end line counts {end.group(1)} test(s) from {end.group(2)} suite(s), its start "
                          f"line {start.group(1)} from {start.group(2)}: the binary's own end line is not in its "
                          "output (cut after a nested run's)")
        if int(start.group(1)) > 0 and not any(STARTED in line for line in lines):
            return None, (f"GoogleTest counted {start.group(1)} case(s) to run and started none -- a global "
                          "environment's SetUp() that skips stops every case before it starts, and the summary counts "
                          "them passed")
        return index, None
    return None, ("no end line of GoogleTest (`[==========] N tests from M test suites ran.`) in the form read -- cut, "
                  "a crash, or colours (GTEST_COLOR) around its words")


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
        if not is_gtest(output):
            continue  # no GoogleTest entry
        seen.update(RUN.findall(output))
        lines = output.splitlines()
        end, problem = own_end(lines)
        if problem is None:
            names, problem = closing_summary(lines, end)
        if problem is not None:
            problems.append(f"{entry}: {problem} -- its skips are unread{' (ctest failed it)' if failed else ''}")
            continue
        reasons = case_reasons(lines[:end])
        for name in names:
            skipped.setdefault(name, reasons.get(name, "(no message of the case's own before its skip line)"))
        for name, message in entry_disabled(entry, lines, end).items():
            skipped.setdefault(name, message)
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


def compare(skipped, seen, listed, where="the row's list", judged=True):
    """The problems: a skip not listed, and, when every entry's skips were read (judged), a listed name that ran or
    that the row never registered: with an entry's skips unread, a listed name not seen skipped may be one of them."""
    problems = []
    for name in sorted(set(skipped) - listed):
        problems.append(f"skipped and not listed: {name}")
    if not judged:
        return problems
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
    gtest_entries = sum(1 for _, _, _, output in entries if is_gtest(output))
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
    held = malformed + compare(skipped, seen, listed, args.list, judged=not problems)
    unjudged = len(listed - set(skipped)) if problems else 0
    if unjudged:
        print(f"== {args.row}: {unjudged} listed name(s) not seen skipped, not judged -- an entry's skips are unread")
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
    # The skips held are the ones GoogleTest lists in its closing summary, after the binary's own end line, a name the
    # whole rest of its line; what a case prints is shown, never held. The end and start lines are read after a partial
    # line another writer left (stdout and stderr share CTest's pipe), an untimed output (GTEST_PRINT_TIME=0) as a timed
    # one; an output not in that form fails, by name.
    def read(text):
        return read_suite([("planted-lines", False, False, text)])
    two = "[==========] Running 2 tests from 1 test suite.\n[ RUN      ] Planted.Ran\n[       OK ] Planted.Ran (1 ms)\n"
    ran = "[==========] 2 tests from 1 test suite ran. (1 ms total)\n[  PASSED  ] 1 test.\n"
    listed = "[  SKIPPED ] 1 test, listed below:\n[  SKIPPED ] Planted.Skips\n"
    skips = "[ RUN      ] Planted.Skips\ndir/f.cpp:12: Skipped\na premise\n\n[  SKIPPED ] Planted.Skips (0 ms)\n"
    premise, typed = {"Planted.Skips": "a premise (f.cpp:12)"}, "Typed/unsigned int.Case"
    for what, text, held in (
            ("an end line after a partial line", two + skips + "teardown note: done " + ran + listed, premise),
            ("a start line after a partial line", "static init... " + two + skips + ran + listed, premise),
            ("a case's skip line after a partial line (its message shown)",
             two + skips.replace("[  SKIPPED ]", "progress 3/7...[  SKIPPED ]") + ran + listed, premise),
            ("an untimed output (GTEST_PRINT_TIME=0)",
             two.replace(" (1 ms)", "") + skips.replace(" (0 ms)", "") + ran.replace(" (1 ms total)", "") + listed,
             premise),
            ("a name with a space (a typed suite's name generator)",
             two + skips.replace("Planted.Skips", typed) + ran + listed.replace("Planted.Skips", typed),
             {typed: "a premise (f.cpp:12)"}),
            ("a case's line holding gtest's skip marker (a child's output logged), no case skipped",
             two + "[ RUN      ] Planted.Logs\nchild said: [  SKIPPED ] Child.Case (3 ms)\n"
             "[       OK ] Planted.Logs (0 ms)\n" + ran.replace("1 test.", "2 tests."), {}),
            ("a case's start after a partial line, its only case",
             "[==========] Running 1 test from 1 test suite.\nwarming up... [ RUN      ] Planted.Ran\n"
             "[       OK ] Planted.Ran (0 ms)\n[==========] 1 test from 1 test suite ran. (0 ms total)\n"
             "[  PASSED  ] 1 test.\n", {})):
        found = read(text)
        if found[0] != held or found[2]:
            failures.append(f"{what}: held {found[0]}, problems {found[2]} -- expected {held} and none")
    brief = "dir/f.cpp:12: Skipped\na premise\n\n" + ran + "[  SKIPPED ] 1 test.\n"
    colour = "".join(f"[NON-XML-CHAR-0x1B][0;32m{line[:13]}[NON-XML-CHAR-0x1B][m{line[13:]}\n"
                     for line in (two + skips + ran + listed).splitlines() if line.startswith("["))
    for what, text, words in (
            ("an end line with no start line (the brief form)", brief, "no start line"),
            ("a count announced with no names", two + skips + ran + "[  SKIPPED ] 1 test.\n", "names none"),
            ("fewer names than the count", two + skips + ran + listed.replace("1 test,", "2 tests,") + "a line\n",
             "1 name(s) follow"),
            ("cases counted and none started (a global environment's SetUp() that skips)",
             "[==========] Running 2 tests from 1 test suite.\ndir/f.cpp:3: Skipped\nno daemon\n\n"
             + ran.replace("1 test.", "2 tests."), "started none"),
            ("colours around gtest's words (GTEST_COLOR)", colour, "no end line"),
            ("an end line with no summary after it", two + skips + ran.split("\n")[0] + "\n", "no closing summary")):
        problems = read(text)[2]
        if not any(words in problem for problem in problems):
            failures.append(f"{what} was not refused by its words ({words!r}): {problems}")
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
    # An entry whose skips are unread fails the row by its own words -- one ctest failed too (a crash, a timeout) -- and
    # a listed name not seen skipped may be one of its skips: not judged, while a skip not listed still is.
    crashed = read_suite([("planted-crash", None, True, two + "[ RUN      ] Planted.Crash\n")])[2]
    if not any("(ctest failed it)" in problem for problem in crashed):
        failures.append(f"an entry ctest failed, its skips unread, was not told: {crashed}")
    if compare(skipped, seen, {"Planted.Skips", "Planted.Gone"}, judged=False) != []:
        failures.append("a listed name not seen skipped was judged while an entry's skips were unread")
    if compare(skipped, seen, set(), judged=False) == []:
        failures.append("a skip not listed passed while an entry's skips were unread")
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
