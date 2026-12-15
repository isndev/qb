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
`file:line: Skipped`) give the `[skip]` line its reason -- the suite's, printed once before its first case, for a case
its suite's SetUpTestSuite() skipped --, and a line a case prints that looks like gtest's -- a child's
output logged with a prefix -- is nobody's skip. An output that does not have GoogleTest's form fails the row, by name:
an end line with no start line (gtest's brief form, GTEST_BRIEF, prints no start line and names no skipped case), a
skip count announced with no names or with fewer names than it counts, cases counted and none started (a global
environment's SetUp() that skips stops every case before it starts, and the summary counts them passed). Its readings
-- the lines that open with a bracketed marker of the case's own, `[  NAME    ] `, never one of GoogleTest's (`RUN`,
`OK`, `FAILED`, `SKIPPED`, `PASSED`, `DISABLED`, `DEATH`, `WARNING`, the rules) -- are shown. The cases GoogleTest
disables by their name (DISABLED_) are a skip by another door, held by GoogleTest's own count of them, after the
binary's own end line (`  YOU HAVE N DISABLED TESTS`), every one of them in it; the `[ DISABLED ] Suite.Case` line it
prints among the cases' output, for a disabled case of a suite that runs only, is not read. An entry ctest did not run
is a skip by another door too when its own property made it so: status="notrun" with the <skipped> message ctest
writes for its SKIP_RETURN_CODE (`SKIP_RETURN_CODE=<n>`) or its SKIP_REGULAR_EXPRESSION
(`SKIP_REGULAR_EXPRESSION_MATCHED`), and status="disabled" (its DISABLED property; no <skipped> element, "Disabled"
for its output). Any other entry ctest did not run -- an executable it could not find, a fixture that failed, a
required file missing -- is a failure of the Test step and fails the row by its words, never a skip a list holds. The
output of an entry ctest skipped is read as any other's: a qb test binary of which no case ran exits with the
no-case-ran code, which ctest reports Skipped (cmake/qbTestMain.cmake), and its cases' skips and their messages are
still the row's. An entry whose output ctest cut fails the row, whatever the truncation mode and whatever the entry:
ctest writes its own line where it cut, `[This part of the test output was removed since it exceeds the threshold of
N bytes.]`, and the message names the flag to raise (`--test-output-size-passed` for an entry that passed,
`--test-output-size-failed` for any other). The binary's own end line (`[==========] N tests from M test suites
ran.`) is the LAST end line of the output, counting what its FIRST start line counted (`[==========] Running N tests
from M test suites.`): a run nested in a case -- the binary run again from inside one, a child printing its own run --
has end lines of its own, and a last end line that counts otherwise means the binary ended before its own. What that
cannot tell: a binary that exits 0 inside a case, after a run nested in that case that counts what the binary counts,
reads as whole, its later skips unread -- GoogleTest marks no such exit (only with TEST_PREMATURE_EXIT_FILE set), and
no qb entry nests a run. An entry ctest failed is read as any other: its summary, when it is there, is held; when it is
not (a crash, a timeout), the row fails by its words. No JUnit document -- the Test step did not run -- is one line,
and a failure.
gtest's XML (GTEST_OUTPUT) is not read: one document per entry, where a binary two entries run at once would write one
file over the other.

WHAT IT HOLDS
-------------
`--list <file>`: one header line naming the row it is read for (`# <row>: ...`, the `--row` given; a list with no
header, or with another row's, or saved with a byte-order mark, is refused, the message naming the list's path and
what to do), then one name a line, each once -- `Suite.Case` for a gtest case
(parameterised names as gtest writes them), `disabled:<entry>:<n>` for GoogleTest's count of an entry's disabled
cases, `ctest:<entry>` for an
entry ctest skipped or disabled. Names only: a reason or a `file:line` an edit of the case can make false is printed by
the run (`[skip]`), never committed -- a list holding another `#` line, or a blank one, is refused. A skip not listed
fails the row; so does a listed name the row did not skip -- it ran, or the row no longer registers it: one finding,
whose action is to remove the name; on a tree that did not change, it is the designed signal that the RUNNER changed: a
list holds facts about runners -- the cores a case needs, the OpenSSL the package manager installs. That one is judged
only when every entry's skips were read: with one unread (a failure of the row, by its words), a listed name not seen
skipped may be one of them, and is not judged. A row whose list does not exist fails: the script prints the list to
commit, this run's skips, and the path to commit it at -- the lists are measured from a run, never typed. A list no row
reads is refused too: `--workflow` names the workflow whose build-test matrix the rows are, every `<name>.txt` beside
the row's list must be a row's, and the row the step runs for must be among the rows read, or the reading of the
matrix is refused (it reads the `- name:` items under the job's `include:`, as text; anchors, flow style, `exclude:`
and a matrix given by an expression are not read -- the workflow has none).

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

`--self-test` is the step's negative control, run on the step itself: this script's command line on planted
documents (a JUnit document as ctest writes one, a list, a workflow), each way the step can go green wrongly a plant
that must exit 1 with its words, each way it can go red wrongly one that must exit 0. A planted skip not listed must
fail the row, a listed name the row did not skip must fail it in one sentence true whether it ran or is no longer registered, with what to do and the
runner named, a list that matches must pass it, a list holding a reason line, no header or another row's, or a name
twice must be refused and a names-only one read (the one printed to commit among them), the matrix's rows must be read
as the workflow names them and a list no row reads and a row not among them refused, a row with no list must fail
with the list to commit and its path, an output ctest cut must fail naming the flag to raise -- in the tail or the
middle, of an entry that passed, failed or was skipped, of no GoogleTest --, an entry ctest could not run must fail and
never be held, one its SKIP_REGULAR_EXPRESSION skipped must be held, a status ctest does not write, no document and
one that is no XML must each fail by their words, an output that ends before its end line or after a nested run of
other counts must fail and a whole one holding a nested run must not, the closing summary's names must be held -- after an end or a start line that
follows a partial line, untimed, a name with a space -- and a skip line a case prints must not, an end line with no
start line, a count with no names or fewer, cases counted and none started, colours around gtest's words and an end
line with no summary must each fail by their words, an entry ctest failed whose skips are unread must be told, and a
listed name not seen skipped must not be judged while one is, GoogleTest's count of the disabled cases must be held
whole (one named, three with one named, an entry of nothing else) and a disabled line or count a case prints must not,
an entry ctest disabled must be held, what a list cannot say must hold as this doc says and be said here, and a
reading must be found and a gtest marker must not.
"""

import argparse
import os
import re
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

GTEST_MARKERS = {"RUN", "OK", "FAILED", "SKIPPED", "PASSED", "DISABLED", "DEATH", "WARNING"}
MARKER = re.compile(r"^\[ *([^\]]*?) *\] ")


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
DISABLED_COUNT = re.compile(r"^  YOU HAVE (\d+) DISABLED TESTS?$")
HEADER = re.compile(r"^# (\S+):")
# CTest's own words (Source/CTest, cmCTestRunTest.cxx and cmCTestTestHandler.cxx: 3.24.0 to 4.5.1 read, the same): the
# line it writes where it cut an entry's output, in every truncation mode, and the <skipped> message of an entry its own
# SKIP_RETURN_CODE or SKIP_REGULAR_EXPRESSION skipped.
CTEST_CUT = re.compile(r"^\[This part of the test output was removed since it exceeds the threshold of (\d+) bytes\.\]$",
                       re.M)
CTEST_SKIP = re.compile(r"SKIP_RETURN_CODE=-?\d+|SKIP_REGULAR_EXPRESSION_MATCHED")


def one_line(lines):
    """(message, `file:line`) of a skip, as gtest printed it: `file:line: Skipped`, then the message."""
    lines = [line.strip() for line in lines if line.strip()]
    where = SKIP_AT.match(lines[0]) if lines else None
    if where is None:
        return " ".join(lines), ""
    return " ".join(lines[1:]), f"{os.path.basename(where.group(1))}:{where.group(2)}"


def case_reasons(lines):
    """{name: message} -- shown, never held: the message gtest printed before a case's own `[  SKIPPED ]` line, read
    among the lines before the binary's own end line, wherever the skip line starts and with or without its time. A
    case whose own message is empty shows its suite's: a SetUpTestSuite() that skips prints its message once, before
    the suite's first case starts, and each case of the suite then skips with its `file:line` alone."""
    reasons, pending, suite = {}, None, None
    for line in lines:
        if line.startswith("[----------] "):
            pending, suite = None, None  # a suite starts or ends
        elif SKIP_AT.match(line):
            pending = [line]
        elif SKIPPED.search(line):
            message, where = one_line(pending or [])
            if message:
                reason = f"{message} ({where})" if where else message
            elif suite is not None:
                reason = f"{suite[0]} ({suite[1]}) -- its suite's SetUpTestSuite(); the case: {where}"
            else:
                reason = f"({where})" if where else ""
            reasons.setdefault(SKIPPED.search(line).group(1), reason)
            pending = None
        elif STARTED in line:
            if pending is not None and suite is None:
                suite = one_line(pending)  # printed before the suite's first case: its SetUpTestSuite()
            pending = None
        elif pending is not None:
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


def disabled_count(lines, end):
    """GoogleTest's own count of the cases it disabled by their name (DISABLED_), every one of them: the first
    `  YOU HAVE N DISABLED TESTS` line after the binary's own end line, 0 when there is none."""
    return next((int(match.group(1)) for match in map(DISABLED_COUNT.match, lines[end + 1:]) if match), 0)


def is_gtest(output):
    """Whether an entry's output is a GoogleTest binary's: it holds gtest's rule, `[==========] `, wherever in a line --
    in every form gtest prints (its brief form has no start line, its colours put escapes around the rule)."""
    return RULE in output


def own_end(lines):
    """(index, problem) -- the binary's own end line among an entry's output lines: the LAST end line, counting the
    cases and suites the FIRST start line counted, both read wherever they start in their line. An end line counting
    what another start line counted closes a run nested in a case -- the binary run again from inside one, a child
    printing its own run --: the binary ended before its own. A problem when there is none, in words that say why."""
    start = next((match for match in map(START.search, lines) if match), None)
    for index in range(len(lines) - 1, -1, -1):
        end = END.search(lines[index])
        if end is None:
            continue
        if start is None:
            return None, ("an end line and no start line (`[==========] Running N tests from M test suites.`) -- "
                          "GoogleTest's brief form (GTEST_BRIEF) prints none, and names no skipped case")
        if end.groups() != start.groups():
            return None, (f"its last end line counts {end.group(1)} test(s) from {end.group(2)} suite(s), its start "
                          f"line {start.group(1)} from {start.group(2)}: the binary's own end line is not in its "
                          "output -- it ended after a run nested in a case")
        if int(start.group(1)) > 0 and not any(STARTED in line for line in lines):
            return None, (f"GoogleTest counted {start.group(1)} case(s) to run and started none -- a global "
                          "environment's SetUp() that skips stops every case before it starts, and the summary counts "
                          "them passed")
        return index, None
    return None, ("no end line of GoogleTest (`[==========] N tests from M test suites ran.`) in the form read -- the "
                  "binary ended before it, or colours (GTEST_COLOR) are around its words")


def junit_entries(junit_path):
    """[(entry, status, message, output)] of every ctest entry, as ctest writes them (cmCTestTestHandler.cxx): status
    run, fail with a <failure message>, notrun with a <skipped message>, disabled (its DISABLED property) with none."""
    entries = []
    for case in ET.parse(junit_path).getroot().iter("testcase"):
        out = case.find("system-out")
        note = next((element for element in (case.find("skipped"), case.find("failure")) if element is not None), None)
        entries.append((case.get("name"), case.get("status"), note.get("message", "") if note is not None else "",
                        (out.text or "") if out is not None else ""))
    return entries


def read_suite(entries):
    """What the entries say: {name: message} skipped, and the problems of reading."""
    skipped, problems = {}, []
    for entry, status, message, output in entries:
        if status == "disabled":
            skipped.setdefault(f"ctest:{entry}", "disabled (its DISABLED property): ctest did not run it")
        elif status == "notrun" and CTEST_SKIP.fullmatch(message):
            skipped.setdefault(f"ctest:{entry}", f"skipped by ctest ({message})")  # and its cases are read below
        elif status == "notrun":
            problems.append(f"{entry}: ctest did not run it ({message or 'no reason written'}) -- a failure of the Test "
                            "step, never a skip a list holds")
            continue
        elif status not in ("run", "fail"):
            problems.append(f"{entry}: ctest wrote status={status!r}, which this step does not read -- its skips are "
                            "unread")
            continue
        cut = CTEST_CUT.search(output)
        if cut:
            flag = "--test-output-size-passed" if status == "run" else "--test-output-size-failed"
            problems.append(f"{entry}: ctest cut its output at {cut.group(1)} bytes -- its skips are unread: raise "
                            f"{flag} in the Test step")
            continue
        if not is_gtest(output):
            continue  # no GoogleTest entry
        lines = output.splitlines()
        end, problem = own_end(lines)
        if problem is None:
            names, problem = closing_summary(lines, end)
        if problem is not None:
            failed = f" (ctest failed it: {message})" if status == "fail" else ""
            problems.append(f"{entry}: {problem} -- its skips are unread{failed}")
            continue
        reasons = case_reasons(lines[:end])
        for name in names:
            skipped.setdefault(name, reasons.get(name, "(no message of the case's own before its skip line)"))
        disabled = disabled_count(lines, end)
        if disabled:
            skipped[f"disabled:{entry}:{disabled}"] = (f"GoogleTest counts {disabled} case(s) of it disabled by their "
                                                       "name (DISABLED_), which it does not run")
    return skipped, problems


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
    """The first line of a row's list, as the script prints the list to commit for a row that has none."""
    return f"# {row}: the cases this row skips, measured from a run (each reason: the run's [skip] lines)"


def read_list(path, row):
    """The names a list holds, and its problems: a first line that is not the header of the row it is read for
    (`# <row>: ...`), and anything but names after it -- a reason, a blank line, a name listed twice."""
    names, problems = set(), []
    with open(path, encoding="utf-8") as handle:
        lines = [line.rstrip("\n") for line in handle]
    if lines and lines[0].startswith("\ufeff"):
        problems.append(f"{path}:1: saved with a byte-order mark -- save it as UTF-8 without one")
        lines[0] = lines[0][1:]
    header = HEADER.match(lines[0]) if lines else None
    if header is None:
        problems.append(f"{path}:1: no header line -- open it with `{list_header(row)}`, the row it is read for")
    elif header.group(1) != row:
        problems.append(f"{path}:1: the header of another row, {header.group(1)} -- this list is read for {row}: "
                        "copied from another row's? give it this row's header and names")
    for number, line in enumerate(lines, 1):
        if number == 1 and (header is not None or line.startswith("#")):
            continue  # the header, or the line that stands in its place (refused above)
        if not line or line.startswith("#") or line != line.strip():
            problems.append(f"{path}:{number}: a list holds names only, one a line: {line!r} -- remove the line, or "
                            "the blanks around the name (a reason is the run's, on its [skip] line)")
        elif line in names:
            problems.append(f"{path}:{number}: {line} is listed twice -- remove one")
        else:
            names.add(line)
    return names, problems


def matrix_rows(workflow):
    """The names of the rows of the build-test job's matrix in the workflow at that path, read as text: the `- name:`
    items under its `include:`, a commented one left out."""
    rows, job, include = [], None, None
    with open(workflow, encoding="utf-8") as handle:
        for line in handle.read().splitlines():
            text, indent = line.strip(), len(line) - len(line.lstrip(" "))
            if not text or text.startswith("#"):
                continue
            if indent == 2 and text.endswith(":"):
                job, include = text[:-1], None
            elif job == "build-test" and text == "include:":
                include = indent
            elif include is not None and indent <= include:
                include = None
            elif include is not None and text.startswith("- name:"):
                rows.append(text[len("- name:"):].strip().strip("'\""))
    return rows


def unread_lists(workflow, row, where):
    """The problems of the lists against the rows of the workflow's matrix: the row this step runs for not among them
    (the reading of the matrix is wrong), a `<name>.txt` beside the row's list that no row reads."""
    rows = matrix_rows(workflow)
    if row not in rows:
        return [f"{row} is not among the {len(rows)} row(s) read from the build-test matrix of {workflow} -- the "
                "reading of the matrix no longer fits the workflow (scripts/ci-gtest-skips.py, matrix_rows)"]
    folder = os.path.dirname(where) or "."
    return [f"{os.path.join(folder, name)}: a list no row reads -- no row of the build-test matrix of {workflow} is "
            f"named {name[:-len('.txt')]}: remove the list, or name it after its row"
            for name in sorted(os.listdir(folder)) if name.endswith(".txt") and name[:-len(".txt")] not in rows]


def compare(skipped, listed, where="the row's list", judged=True):
    """The problems: a skip not listed, and, when every entry's skips were read (judged), a listed name the row did not
    skip: with an entry's skips unread, a listed name not seen skipped may be one of them."""
    problems = []
    for name in sorted(set(skipped) - listed):
        problems.append(f"skipped and not listed: {name} -- a new skip of this row: add the name to {where} if its "
                        "reason (its [skip] line) is the row's for good, else fix what made it skip")
    if not judged:
        return problems
    for name in sorted(listed - set(skipped)):
        problems.append(f"listed and not skipped: {name} -- it ran on this row, or the row no longer registers it: "
                        f"remove the name from {where}; with no change of the tree, this is the designed signal that "
                        "the RUNNER changed (its cores, the OpenSSL its package manager installs)")
    return problems


def run(args):
    try:
        entries = junit_entries(args.junit)
    except FileNotFoundError:
        print(f"::error::{args.row}: no JUnit document at {args.junit} -- the Test step wrote none (it did not run: a "
              "step before it failed), and no skip of this row is read")
        return 1
    except ET.ParseError as error:
        print(f"::error::{args.row}: {args.junit} is no JUnit document ctest wrote ({error}) -- no skip of this row is "
              "read")
        return 1
    skipped, problems = read_suite(entries)
    gtest_entries = sum(1 for _, _, _, output in entries if is_gtest(output))
    print(f"== {args.row}: {len(entries)} ctest entries ({gtest_entries} GoogleTest), {len(skipped)} skipped")
    for name in sorted(skipped):
        print(f"[skip] {name}: {skipped[name]}")
    shown = 0
    for entry, _, _, output in entries:
        for line in readings(output):
            print(f"[read] {entry}: {line}")
            shown += 1
    print(f"== {args.row}: {shown} reading line(s)")
    unread = bool(problems)  # an entry's skips unread: a listed name not seen skipped may be one of them
    problems += unread_lists(args.workflow, args.row, args.list)
    if not os.path.exists(args.list):
        problems.append(f"no list at {args.list} -- a row's skips are held against its own list: commit the one "
                        "printed below, this run's skips, at that path")
        for problem in problems:
            print(f"::error::{args.row}: {problem}")
        print(f"----- {args.list}")
        print(list_header(args.row))
        for name in sorted(skipped):
            print(name)
        print("-----")
        return 1
    listed, malformed = read_list(args.list, args.row)
    problems += malformed + compare(skipped, listed, args.list, judged=not unread)
    if unread and listed - set(skipped):
        print(f"== {args.row}: {len(listed - set(skipped))} listed name(s) not seen skipped, not judged -- an entry's "
              "skips are unread")
    for problem in problems:
        print(f"::error::{args.row}: {problem}")
    return 1 if problems else 0


def self_test(script=__file__):
    """The step's negative control, run on the step itself: this script's command line on planted documents -- a JUnit
    document as ctest writes one, a list, a workflow --, its exit status and its words. Each way the step can go green
    wrongly is a plant that must exit 1 with the words that say why, each way it can go red wrongly a plant that must
    exit 0."""
    failures = []
    # A GoogleTest output, whole: a case that runs and prints a reading of its own, a case that skips, lines of gtest's
    # own markers that are no reading, the closing summary.
    ran_lines = "[ RUN      ] Planted.Ran\n[  WRITE   ] a reading\n[       OK ] Planted.Ran (1 ms)\n"
    skips = "[ RUN      ] Planted.Skips\ndir/f.cpp:12: Skipped\na premise\n\n[  SKIPPED ] Planted.Skips (0 ms)\n"
    start = "[==========] Running 2 tests from 1 test suite.\n"
    ran = "[==========] 2 tests from 1 test suite ran. (1 ms total)\n[  PASSED  ] 1 test.\n"
    listed = "[  SKIPPED ] 1 test, listed below:\n[  SKIPPED ] Planted.Skips\n"
    output = ("Running main() from gtest_main.cc\n" + start + ran_lines + skips
              + "[  DEATH   ] a child's line\n[WARNING] gtest's own\n" + ran + listed)
    all_skipped = output.replace(ran_lines, "")
    typed = "Typed/unsigned int.Case"
    # A run nested in a case -- the binary run again from inside one, a child printing its own run -- has start and end
    # lines of its own.
    three = "[==========] Running 3 tests from 1 test suite.\n[----------] Global test environment set-up.\n"
    child = ("[==========] Running 1 test from 1 test suite.\n[ RUN      ] Planted.Child\n"
             "[       OK ] Planted.Child (0 ms)\n[==========] 1 test from 1 test suite ran. (0 ms total)\n"
             "[  PASSED  ] 1 test.\n")
    again = (three + "".join(f"[ RUN      ] Planted.{c}\n[       OK ] Planted.{c} (0 ms)\n" for c in "ABC")
             + "[==========] 3 tests from 1 test suite ran. (1 ms total)\n[  PASSED  ] 3 tests.\n")
    nested = (three + "[ RUN      ] Planted.Parent\n" + child + "[       OK ] Planted.Parent (1 ms)\n"
              + "".join(f"[ RUN      ] Planted.{c}\n[       OK ] Planted.{c} (0 ms)\n" for c in "BC")
              + "[==========] 3 tests from 1 test suite ran. (2 ms total)\n[  PASSED  ] 3 tests.\n")
    cut = "\n[This part of the test output was removed since it exceeds the threshold of {} bytes.]\n"
    colour = "".join(f"[NON-XML-CHAR-0x1B][0;32m{line[:13]}[NON-XML-CHAR-0x1B][m{line[13:]}\n"
                     for line in output.splitlines() if line.startswith("[=") or line.startswith("[ "))
    off = (start.replace("2 tests", "1 test") + ran_lines + "[ DISABLED ] Planted.DISABLED_Off\n"
           + ran.replace("2 tests", "1 test") + "\n  YOU HAVE {} DISABLED TESTS\n\n")
    # What a list cannot say, by design: the entries of a row are merged -- a case skipped under one backend's entry
    # and run under another's holds as one skipped under every entry -- and a listed case is held by its name -- a
    # second skip inside it, another message at another line, holds as the first did.
    runs = output.replace(skips, "[ RUN      ] Planted.Skips\n[       OK ] Planted.Skips (1 ms)\n").replace(
        "[  PASSED  ] 1 test.\n" + listed, "[  PASSED  ] 2 tests.\n")
    elsewhere = output.replace("dir/f.cpp:12: Skipped\na premise\n", "dir/f.cpp:99: Skipped\nanother premise\n")
    if "[  SKIPPED ]" in runs or elsewhere == output or ran_lines not in output:
        failures.append("a plant did not land")

    # A suite whose SetUpTestSuite() skips: its message printed once, before its first case starts; each case then
    # skips with its file:line alone. A later suite's case that skips with no message of its own shows none.
    suite_skip = (
        "[==========] Running 4 tests from 3 test suites.\n[----------] 1 test from Other\n[ RUN      ] Other.Runs\n"
        "[       OK ] Other.Runs (0 ms)\n[----------] 1 test from Other (0 ms total)\n\n[----------] 2 tests from "
        "Suite\ndir/f.cpp:4: Skipped\nthe suite's premise\n\n[ RUN      ] Suite.One\ndir/f.cpp:6: Skipped\n\n"
        "[  SKIPPED ] Suite.One (0 ms)\n[ RUN      ] Suite.Two\ndir/f.cpp:7: Skipped\n\n[  SKIPPED ] Suite.Two (0 ms)\n"
        "[----------] 2 tests from Suite (0 ms total)\n\n[----------] 1 test from Late\n[ RUN      ] Late.Skips\n"
        "dir/f.cpp:9: Skipped\n\n[  SKIPPED ] Late.Skips (0 ms)\n[----------] 1 test from Late (0 ms total)\n\n"
        "[==========] 4 tests from 3 test suites ran. (0 ms total)\n[  PASSED  ] 1 test.\n[  SKIPPED ] 3 tests, "
        "listed below:\n[  SKIPPED ] Suite.One\n[  SKIPPED ] Suite.Two\n[  SKIPPED ] Late.Skips\n")

    def gtest(text, name="planted", status="run", message=None):
        return [(name, status, message, text)]

    good = ["Planted.Skips"]
    plants = [
        # (what, entries, the list (names; a str is the file's whole text; None, no list), row, exit, words said, not)
        # -- green wrongly: each must fail the row, by its words
        ("a skip not listed", gtest(output), [], "row", 1,
         ["skipped and not listed: Planted.Skips -- a new skip of this row: add the name to {lists}/row.txt"], []),
        ("a listed name that ran", gtest(output), good + ["Planted.Ran"], "row", 1,
         ["listed and not skipped: Planted.Ran -- it ran on this row, or the row no longer registers it",
          "remove the name", "RUNNER"], []),
        ("a listed name the row does not register", gtest(output), good + ["Planted.Gone"], "row", 1,
         ["listed and not skipped: Planted.Gone -- it ran on this row, or the row no longer registers it"], []),
        ("an entry ctest skipped, its case's skip not listed",
         gtest(all_skipped, "planted-no-case-ran", "notrun", "SKIP_RETURN_CODE=75"), ["ctest:planted-no-case-ran"],
         "row", 1, ["skipped and not listed: Planted.Skips"], []),
        ("an entry ctest skipped, not listed",
         gtest(all_skipped, "planted-no-case-ran", "notrun", "SKIP_RETURN_CODE=75"), good, "row", 1,
         ["skipped and not listed: ctest:planted-no-case-ran"], []),
        ("an entry ctest disabled, not listed", gtest("Disabled", "planted-off", "disabled"), [], "row", 1,
         ["skipped and not listed: ctest:planted-off"], []),
        ("GoogleTest's count of disabled cases, not listed", gtest(off.format(3)), [], "row", 1,
         ["skipped and not listed: disabled:planted:3"], []),
        ("GoogleTest's count of disabled cases moved", gtest(off.format(3)), ["disabled:planted:2"], "row", 1,
         ["skipped and not listed: disabled:planted:3", "listed and not skipped: disabled:planted:2"], []),
        ("an output cut before its end line", gtest(output.split("[==========] 2 tests")[0]), good, "row", 1,
         ["planted: no end line of GoogleTest"], []),
        ("an output ctest cut after a nested run's end line of the same counts",
         gtest(three + "[ RUN      ] Planted.Parent\n" + again + "..." + cut.format(348)), [], "row", 1,
         ["planted: ctest cut its output at 348 bytes", "raise --test-output-size-passed in the Test step"], []),
        ("an output ctest cut in the middle, its start, end and summary kept",
         gtest(start + ran_lines[:20] + "..." + cut.format(300) + "..." + ran + listed), good, "row", 1,
         ["planted: ctest cut its output at 300 bytes"], []),
        ("an output ctest cut, of an entry it failed",
         gtest(output.split("[==========] 2 tests")[0] + "..." + cut.format(200), status="fail", message="Failed"),
         good, "row", 1, ["raise --test-output-size-failed"], []),
        ("an output ctest cut, of an entry it skipped",
         gtest(all_skipped[:90] + "..." + cut.format(90), "planted-no-case-ran", "notrun", "SKIP_RETURN_CODE=75"),
         good + ["ctest:planted-no-case-ran"], "row", 1, ["raise --test-output-size-failed"], []),
        ("an output ctest cut, of an entry of no GoogleTest", gtest("-- a contract: ..." + cut.format(20)), [], "row",
         1, ["planted: ctest cut its output at 20 bytes"], []),
        ("an end line of other counts than the start line's (the binary ended after a nested run)",
         gtest(three + "[ RUN      ] Planted.Parent\n" + child), [], "row", 1,
         ["its last end line counts 1 test(s) from 1 suite(s), its start line 3 from 1"], []),
        ("an end line and no start line (the brief form)",
         gtest("dir/f.cpp:12: Skipped\na premise\n\n" + ran + "[  SKIPPED ] 1 test.\n"), [], "row", 1,
         ["an end line and no start line"], []),
        ("a count announced with no names", gtest(start + ran_lines + skips + ran + "[  SKIPPED ] 1 test.\n"), [],
         "row", 1, ["counts 1 skipped case(s) and names none"], []),
        ("fewer names than the count",
         gtest(start + ran_lines + skips + ran + listed.replace("1 test,", "2 tests,") + "a line\n"), good, "row", 1,
         ["counts 2 skipped case(s) and 1 name(s) follow"], []),
        ("cases counted and none started (a global environment's SetUp() that skips)",
         gtest(start + "dir/f.cpp:3: Skipped\nno daemon\n\n" + ran.replace("1 test.", "2 tests.")), [], "row", 1,
         ["counted 2 case(s) to run and started none"], []),
        ("colours around gtest's words (GTEST_COLOR)", gtest(colour), good, "row", 1, ["no end line of GoogleTest"],
         []),
        ("an end line with no summary after it", gtest(start + ran_lines + skips + ran.split("\n")[0] + "\n"), [],
         "row", 1, ["no closing summary"], []),
        ("an entry ctest failed, its skips unread: a listed name not seen skipped is not judged",
         gtest(start + ran_lines + skips + "[ RUN      ] Planted.Crash\n", status="fail", message="SEGFAULT"),
         good + ["Planted.Gone"], "row", 1, ["(ctest failed it: SEGFAULT)", "not judged"], ["listed and not skipped"]),
        ("an entry ctest could not run (an executable it could not find), listed as a skip",
         gtest("Unable to find executable: /planted", "planted-missing", "notrun", "Unable to find executable"),
         ["ctest:planted-missing"], "row", 1,
         ["planted-missing: ctest did not run it (Unable to find executable) -- a failure of the Test step, never a "
          "skip a list holds", "not judged"], ["[skip] ctest:planted-missing", "listed and not skipped"]),
        ("an entry ctest did not run as its fixture failed",
         gtest("", "planted-fixture", "notrun", "Fixture dependency failed"), [], "row", 1,
         ["planted-fixture: ctest did not run it (Fixture dependency failed)"], ["skipped and not listed"]),
        ("an entry of a status ctest does not write", gtest(output, status="weird"), good, "row", 1,
         ["ctest wrote status='weird'"], []),
        ("no JUnit document (the Test step did not run)", None, good, "row", 1,
         ["no JUnit document at"], ["Traceback"]),
        ("a JUnit document that is no XML", "<testsuite", good, "row", 1, ["is no JUnit document ctest wrote"],
         ["Traceback"]),
        ("a list with no header", gtest(output), "Planted.Skips\n", "row", 1,
         ["{lists}/row.txt:1: no header line -- open it with `" + list_header("row") + "`"], []),
        ("a list saved with a byte-order mark", gtest(output), "\ufeff" + list_header("row") + "\nPlanted.Skips\n", "row",
         1, ["{lists}/row.txt:1: saved with a byte-order mark -- save it as UTF-8 without one"],
         ["no header line", "listed and not skipped"]),
        ("an empty list", gtest(output), "", "row", 1, ["no header line"], []),
        ("a list headed for another row", gtest(output), "# another-row: measured\nPlanted.Skips\n", "row", 1,
         ["the header of another row, another-row"], []),
        ("a list holding a reason line", gtest(output), "# row: measured\n# a premise (f.cpp:12)\nPlanted.Skips\n",
         "row", 1, ["{lists}/row.txt:2: a list holds names only, one a line: '# a premise (f.cpp:12)' -- remove the line"],
         []),
        ("a list holding a blank line", gtest(output), "# row: measured\n\nPlanted.Skips\n", "row", 1,
         ["a list holds names only"], []),
        ("a list holding a name with a blank after it", gtest(output), "# row: measured\nPlanted.Skips \n", "row", 1,
         ["a list holds names only"], []),
        ("a list naming a case twice", gtest(output), "# row: measured\nPlanted.Skips\nPlanted.Skips\n", "row", 1,
         ["{lists}/row.txt:3: Planted.Skips is listed twice -- remove one"], []),
        ("a row with no list", gtest(output), None, "row", 1,
         ["no list at", "----- {lists}/row.txt\n" + list_header("row") + "\nPlanted.Skips\n-----\n"], []),
        ("a list no row reads", gtest(output), good, "row", 1, ["gone.txt: a list no row reads"], []),
        ("a row not among the matrix's rows", gtest(output), good, "renamed", 1, ["renamed is not among the 2 row(s)"],
         []),
        ("a commented row of the matrix", gtest(output), good, "commented", 1, ["commented is not among"], []),
        ("another job's row", gtest(output), good, "not-a-row", 1, ["not-a-row is not among"], []),
        # -- red wrongly: each must pass
        ("a list that matches, the skip's message and the case's reading shown", gtest(output), good, "row", 0,
         ["[skip] Planted.Skips: a premise (f.cpp:12)", "[read] planted: [  WRITE   ] a reading",
          "== row: 1 reading line(s)"], []),
        ("the list printed to commit, committed", gtest(output), list_header("row") + "\nPlanted.Skips\n", "row", 0,
         [], []),
        ("a row named with quotes in the matrix", gtest(output), good, "quoted", 0, [], []),
        ("an end line after a partial line", gtest(start + ran_lines + skips + "teardown note: done " + ran + listed),
         good, "row", 0, [], []),
        ("a start line after a partial line", gtest("static init... " + start + ran_lines + skips + ran + listed), good,
         "row", 0, [], []),
        ("a case's skip line after a partial line, its message shown",
         gtest(start + ran_lines + skips.replace("[  SKIPPED ]", "progress 3/7...[  SKIPPED ]") + ran + listed),
         good, "row", 0, ["[skip] Planted.Skips: a premise (f.cpp:12)"], []),
        ("an untimed output (GTEST_PRINT_TIME=0)",
         gtest(start + ran_lines.replace(" (1 ms)", "") + skips.replace(" (0 ms)", "")
               + ran.replace(" (1 ms total)", "") + listed), good, "row", 0, [], []),
        ("a name with a space (a typed suite's name generator)",
         gtest(start + ran_lines + skips.replace("Planted.Skips", typed) + ran + listed.replace("Planted.Skips", typed)),
         [typed], "row", 0, [], []),
        ("lines a case prints holding gtest's skip and disabled markers and count, nothing skipped",
         gtest(start + ran_lines + "[ RUN      ] Planted.Logs\nchild said: [  SKIPPED ] Child.Case (3 ms)\n"
               "child said: [ DISABLED ] Child.DISABLED_Case\n  YOU HAVE 9 DISABLED TESTS\n"
               "[       OK ] Planted.Logs (0 ms)\n" + ran.replace("1 test.", "2 tests.")), [], "row", 0, [], []),
        ("a single case started after a partial line",
         gtest("[==========] Running 1 test from 1 test suite.\nwarming up... [ RUN      ] Planted.Ran\n"
               "[       OK ] Planted.Ran (0 ms)\n[==========] 1 test from 1 test suite ran. (0 ms total)\n"
               "[  PASSED  ] 1 test.\n"), [], "row", 0, [], []),
        ("a whole output holding a nested run", gtest(nested), [], "row", 0, [], []),
        ("an entry of no GoogleTest", gtest("-- a contract: ok\n"), [], "row", 0, [], []),
        ("an entry ctest skipped and its case's skip, listed",
         gtest(all_skipped, "planted-no-case-ran", "notrun", "SKIP_RETURN_CODE=75"),
         good + ["ctest:planted-no-case-ran"], "row", 0, [], []),
        ("an entry ctest disabled, listed", gtest("Disabled", "planted-off", "disabled"), ["ctest:planted-off"], "row",
         0, [], []),
        ("an entry its SKIP_REGULAR_EXPRESSION skipped, listed",
         gtest("planted-regex: SKIPPED -- no clang here\n", "planted-regex", "notrun", "SKIP_REGULAR_EXPRESSION_MATCHED"),
         ["ctest:planted-regex"], "row", 0, ["[skip] ctest:planted-regex: skipped by ctest (SKIP_REGULAR_EXPRESSION_MATCHED)"],
         []),
        ("one disabled case, named and counted", gtest(off.format(1).replace("TESTS", "TEST")), ["disabled:planted:1"],
         "row", 0, [], []),
        ("three disabled cases, one named", gtest(off.format(3)), ["disabled:planted:3"], "row", 0, [], []),
        ("an entry whose every case is disabled",
         gtest("[==========] Running 0 tests from 0 test suites.\n[==========] 0 tests from 0 test suites ran. (0 ms "
               "total)\n[  PASSED  ] 0 tests.\n\n  YOU HAVE 2 DISABLED TESTS\n\n"), ["disabled:planted:2"], "row", 0,
         [], []),
        ("GoogleTest's count, then a line printed at exit that looks like it",
         gtest(off.format(2) + "  YOU HAVE 9 DISABLED TESTS\n"), ["disabled:planted:2"], "row", 0, [], []),
        ("no count of GoogleTest's, then a line printed at exit holding its words",
         gtest(off.split("\n  YOU HAVE")[0] + "\na destructor says:  YOU HAVE 9 DISABLED TESTS\n"), [], "row", 0, [],
         []),
        ("an entry ctest failed whose summary reads, its skip listed",
         gtest(output.replace("[  PASSED  ] 1 test.\n", "[  PASSED  ] 0 tests.\n") + "[  FAILED  ] 1 test, listed "
               "below:\n[  FAILED  ] Planted.Ran\n\n 1 FAILED TEST\n", status="fail", message="Failed"), good, "row", 0,
         [], []),
        ("a listed case skipped under one entry of two", gtest(runs) + gtest(output, "planted-ev-b"), good, "row", 0,
         [], []),
        ("a listed case skipped under every entry", gtest(output) + gtest(output, "planted-ev-b"), good, "row", 0, [],
         []),
        ("a listed case skipped at another line, for another reason", gtest(elsewhere), good, "row", 0, [], []),
        ("a suite whose SetUpTestSuite() skips, its message shown on each case's [skip] line", gtest(suite_skip),
         ["Suite.One", "Suite.Two", "Late.Skips"], "row", 0,
         ["[skip] Suite.One: the suite's premise (f.cpp:4) -- its suite's SetUpTestSuite(); the case: f.cpp:6",
          "[skip] Suite.Two: the suite's premise (f.cpp:4) -- its suite's SetUpTestSuite(); the case: f.cpp:7",
          "[skip] Late.Skips: (f.cpp:9)"], []),
    ]
    flow = ("jobs:\n  other:\n    strategy:\n      matrix:\n        include:\n          - name: not-a-row\n"
            "  build-test:\n    strategy:\n      matrix:\n        include:\n          - name: row\n            os: x\n\n"
            "          # - name: commented\n          - name: 'quoted'\n    steps:\n      - name: a step\n")
    with tempfile.TemporaryDirectory() as work:
        for number, (what, entries, names, row, code, says, never) in enumerate(plants):
            here = os.path.join(work, str(number))
            lists = os.path.join(here, "lists")
            os.makedirs(lists)
            root = ET.Element("testsuite", name="(empty)")
            for name, status, message, text in entries if isinstance(entries, list) else []:
                case = ET.SubElement(root, "testcase", name=name, classname=name, time="0", status=status)
                if status == "notrun":
                    ET.SubElement(case, "skipped", message=message)
                elif status == "fail":
                    ET.SubElement(case, "failure", message=message)
                ET.SubElement(case, "properties")
                ET.SubElement(case, "system-out").text = text
            junit = os.path.join(here, "junit.xml")
            if isinstance(entries, str):
                with open(junit, "w", encoding="utf-8") as handle:
                    handle.write(entries)
            elif entries is not None:
                ET.ElementTree(root).write(junit, encoding="UTF-8", xml_declaration=True)
            with open(os.path.join(here, "cmake.yml"), "w", encoding="utf-8") as handle:
                handle.write(flow)
            for each in ("row", "quoted") if row in ("row", "quoted") else (row,):
                if names is None and each == row:
                    continue
                text = names if isinstance(names, str) else "".join(f"{line}\n" for line in [list_header(each)] + (
                    names if each == row else []))
                with open(os.path.join(lists, f"{each}.txt"), "w", encoding="utf-8") as handle:
                    handle.write(text if each == row else list_header(each) + "\n")
            if what == "a list no row reads":
                with open(os.path.join(lists, "gone.txt"), "w", encoding="utf-8") as handle:
                    handle.write(list_header("gone") + "\n")
            result = subprocess.run([sys.executable, "-I", os.path.abspath(script), "--junit", junit, "--row", row,
                                     "--list", os.path.join(lists, f"{row}.txt"), "--workflow",
                                     os.path.join(here, "cmake.yml")], capture_output=True, text=True)
            said = result.stdout + result.stderr
            errors = "\n".join(line for line in said.splitlines() if line.startswith("::error::"))
            missing = [words for words in says if words.replace("{lists}", lists) not in said]
            wrong = [words for words in never if words in said]
            if result.returncode != code or missing or wrong or (code and not errors) or (not code and errors):
                failures.append(f"{what}: exit {result.returncode}, expected {code}; words missing {missing}, words "
                                f"said that must not be {wrong}: {errors or said[-300:]!r}")
    said = " ".join(__doc__.split()).lower()
    missing = [words for words in ("what a list cannot say", "the entries of a row are merged",
                                   "held by its name, never by its reason or its site") if words not in said]
    if missing:
        failures.append(f"the doc does not say what a list cannot say: {missing}")
    for failure in failures:
        print(f"::error::ci-gtest-skips self-test: {failure}")
    print(f"ci-gtest-skips self-test: {'FAILED' if failures else f'{len(plants)} planted documents, each verdict as planted'}")
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--junit")
    parser.add_argument("--row")
    parser.add_argument("--list")
    parser.add_argument("--workflow")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    if not (args.junit and args.row and args.list and args.workflow):
        parser.error("--junit, --row, --list and --workflow are needed")
    return run(args)


if __name__ == "__main__":
    sys.exit(main())
