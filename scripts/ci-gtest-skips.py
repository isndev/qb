#!/usr/bin/env python3
"""ci-gtest-skips.py -- a CI row shows every skip and every reading of its suite, and holds the skips.

WHY THIS EXISTS
---------------
`ctest --output-on-failure` runs one entry per test binary: a `GTEST_SKIP()` inside an entry whose other cases pass
is "Passed" and prints nothing, and so is a line a case prints as its reading. This script shows both, and holds the
skips against a list committed per row: a new skip, or a listed one that no longer skips, is a change somebody reads.

WHAT IT HOLDS
-------------
What GoogleTest and CTest write where no case writes, read from the JUnit document ctest writes (`--output-junit`; an
entry's output kept whole only with `--test-output-size-passed` and `--test-output-size-failed` raised), at the place
they write it and nowhere else:
- a case: a name of GoogleTest's closing summary, which follows the binary's own end line -- `[  PASSED  ]` on the next
  line; on the line after it, when a case skipped, `[  SKIPPED ] K tests, listed below:`, then K lines, each
  `[  SKIPPED ] ` and a name, the whole rest of the line;
- `disabled:<entry>:<n>`: GoogleTest's count of the cases it disables by their name, every one of them, where it prints
  it -- after the PASSED line and the skipped block, its spacer line, then `  YOU HAVE n DISABLED TESTS`;
- `ctest:<entry>`: an entry CTest gives the status `notrun` by its own property -- the message `SKIP_RETURN_CODE=<n>`
  (the binary ran and exited with that code: "not run" is CTest's word), or `SKIP_REGULAR_EXPRESSION_MATCHED` of an
  entry whose output is no GoogleTest's --, or the status `disabled` (its DISABLED property: never started). Its output
  is read as any other's.
Of an entry ctest failed nothing is read: one line names it, the row is red by its Test step, and the step adds no
error for it. A GoogleTest entry is one whose output holds gtest's rule, `[==========] `. Its start and end lines are
read wherever they start in their line (a TearDown() or stderr can leave a partial line before them) and end as gtest
ends them; its own end line is the last one, counting the cases and the suites its first start line counted. What a
case prints is shown, never held: the reason on the `[skip]` line (the message before its own skip line, or its
suite's, for a case a SetUpTestSuite() skipped), and the `[read]` lines -- those that open with a marker of the case's
own, never one of GoogleTest's (its printer's, its death tests' `[  DEATH   ]`, its log's `[  INFO ]`, `[WARNING]`,
`[ ERROR ]`, `[ FATAL ]`).

WHAT FAILS THE ROW
------------------
Each an `::error::` line that says why and what to change; the step exits 1:
- an entry whose skips cannot be read: an output ctest cut (its own line, `[This part of the test output was removed
  since it exceeds the threshold of N bytes.]` or `The rest of the test output was removed since it exceeds the
  threshold of N bytes.`, measured under CTest 4.5.1 and 3.22.1, in every truncation mode -- the flag to raise
  named); no end line in
  gtest's form (the binary ended before it; colours); an end line and no start line (gtest's brief form); a second
  start line counting what the first counts (GoogleTest ran twice in one output: one run's summary would hide the
  other's skips); a last end line counting otherwise than the first start line; cases counted and none started (a
  global environment's SetUp() that skips); no `[  PASSED  ]` right after the end line (a line printed between them
  fails a sound row: the safe side); fewer names than the skip count; after the end line, a line that holds
  GoogleTest's skip marker `[  SKIPPED ] ` and is neither the count line at its place nor one of the names under it,
  or that holds `YOU HAVE n DISABLED TEST(S)` anywhere but as the whole line at its place -- another writer's line
  inside the summary, or a quote of its words: GoogleTest writes the skip marker and the count's words in two calls
  to one stdout, so another thread's line can land between them, and the disabled count in one, so its words stay
  whole; a GoogleTest entry CTest skipped by its SKIP_REGULAR_EXPRESSION (CTest ranks the expression above the exit
  code: a case of it may have failed); a `notrun` entry of any other message (an executable not found, a fixture
  that failed, CTest 4.5's SKIP_INSUFFICIENT_RESOURCES), which no list holds; a status ctest does not write. While
  one is unread, or an entry ctest failed, a listed name not seen skipped is not judged: it may be one of its skips;
- a skip not listed, whether an entry is unread or not; a listed name the row did not skip -- it ran, or the row no
  longer registers it: remove it; on a tree that did not change, the designed signal that the RUNNER changed (a list
  holds facts about runners); a disabled count that moved: the count read, the count listed, the line to write;
- a list that is not the row's names: its first line `# <row>: ...` naming the row it is read for, then one name a
  line, once, nothing else -- no blank, no reason (a reason is the run's, on its `[skip]` line), no byte-order mark,
  UTF-8; each message about a list names its path and what to do;
- a row with no list (its folder absent too): the list to commit, this run's skips, is printed under its path;
- a workflow with a single suite and no matrix uses `--single-row DIR`, where GoogleTest wrote its XML
  reports. For each binary announcing disabled cases, the report must give exactly that many distinct
  suppressed case names. Each name is held in the single list, including its binary and parameters. A module suite with no readable GoogleTest output cannot establish that it skipped no cases.
- a list no row reads: `--workflow` names the workflow, whose rows are the `- name:` items under the build-test job's
  `include:`, read as text; the step's own row must be among them, and every `<name>.txt` beside its list must be a
  row's. The form the matrix keeps: each row's name its first key, nothing after the name on its line, a comment on
  a line of its own at any indentation; where the reading does not fit, the words name both causes -- a list that is
  no row's, a matrix in another form -- and say to check the matrix first. Not read: anchors, flow style,
  `exclude:`, a matrix given by an expression; a step's `include:` input would be read as rows. The workflow has none;
- a workflow that cannot be read, no JUnit document, or one that is no XML: one line.

WHAT A LIST CANNOT SAY, WHAT THE READING CANNOT TELL
---------------------------------------------------
- The entries of a row are merged: a name is skipped on the row when one of its entries skipped it, and a list cannot
  say "skips under io_uring, runs under epoll" (QB_IO_EV_TEST_BACKENDS registers a binary once per backend).
- A listed case is held by its name, never by its reason or its site: a second skip inside it holds as the first did.
- `disabled:<entry>:<n>` is a count: a case disabled while another is enabled again holds, the count unchanged.
- A binary that exits 0 inside a case after a line it printed that ends as its own end line would, counting what it
  counts, and a PASSED line after it, reads as whole: GoogleTest marks no such exit unless TEST_PREMATURE_EXIT_FILE is
  set. A run of the binary nested in a case counts otherwise or is refused: its end line is never taken for the
  binary's.
- A writer after the binary's summary -- a static destructor, an atexit handler, a child holding the pipe -- whose
  lines in the summary's count form land where GoogleTest prints them, after a summary that holds no such line, reads
  as GoogleTest's: what would tell it, the PASSED line's count or a case's own skip line, is not read. No qb entry
  prints them.
- A GoogleTest binary that prints no rule -- its main() takes the default printer out, or returns before
  RUN_ALL_TESTS() -- reads as no GoogleTest entry: its skips are neither held nor refused. Nothing in the JUnit
  document tells it from an entry that runs no GoogleTest binary: those carry the same `tier:` and `module:` labels.
  No qb entry does it: no listener, no main() but qb's test main.
- The none-started refusal takes a `[ RUN      ] ` printed anywhere in the output for a start: one printed before the
  start line or after the summary defeats it.

`--self-test` is the step's negative control: this script's command line on planted documents -- a JUnit document as
ctest writes one, a list, a workflow --, every rule above a plant that must exit 1 with its words, or exit 0.
"""

import argparse
import io
import os
import re
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

# GoogleTest's own markers: its printer's (gtest.cc), its death tests' (gtest-death-test.cc), its log's (gtest-port.cc,
# GTestLog).
GTEST_MARKERS = {"RUN", "OK", "FAILED", "SKIPPED", "PASSED", "DISABLED", "DEATH", "INFO", "WARNING", "ERROR", "FATAL"}
MARKER = re.compile(r"^\[ *([^\]]*?) *\] ")


STARTED = "[ RUN      ] "
SKIPPED = re.compile(r"\[  SKIPPED \] (.+?)(?: \(\d+ ms\))?$")
SKIP_AT = re.compile(r"^(.*):(\d+): Skipped$")
# GoogleTest's own lines (gtest.cc, PrettyUnitTestResultPrinter -- OnTestIterationEnd the same in 1.14.0, 1.15.2, 1.17.0
# and 1.18.0): its end line, then `[  PASSED  ]`, then the skipped block when a case skipped, then, for a run that
# passed with cases disabled by their name, a spacer line and the disabled count.
RULE = "[==========] "
START = re.compile(r"\[==========\] Running (\d+) tests? from (\d+) test suites?\.$")
END = re.compile(r"\[==========\] (\d+) tests? from (\d+) test suites? ran\.(?: \(\d+ ms total\))?$")
PASSED = re.compile(r"^\[  PASSED  \] \d+ tests?\.$")
SKIP_COUNT = re.compile(r"^\[  SKIPPED \] (\d+) tests?, listed below:$")
SKIP_NAME = re.compile(r"^\[  SKIPPED \] (.+)$")
DISABLED_COUNT = re.compile(r"^  YOU HAVE (\d+) DISABLED TESTS?$")
# GoogleTest's skip marker and its disabled count's words wherever they stand in a line: after the end line, refused but
# at their place.
SKIP_MARK = "[  SKIPPED ] "
DISABLED_WORDS = re.compile(r"YOU HAVE \d+ DISABLED TESTS?")
HEADER = re.compile(r"^# (\S+):")
# CTest's own words (Source/CTest, cmCTestRunTest.cxx and cmCTestTestHandler.cxx at 3.24.0, 3.28.3, 3.31.10, 4.0.0,
# 4.2.0, 4.4.5 and 4.5.1 read): the line it writes where it cut an entry's output, in every truncation mode, the same in
# all -- and the one CTest 3.22.1 writes instead, measured; the <skipped> message of an entry its own SKIP_RETURN_CODE
# or SKIP_REGULAR_EXPRESSION skipped, the same in all. 4.5 adds one more, SKIP_INSUFFICIENT_RESOURCES
# (cmCTestMultiProcessHandler.cxx), which no list holds.
CTEST_CUT = re.compile(r"^(?:\[This part of the test output was removed since it exceeds the threshold of (\d+) "
                       r"bytes\.\]|The rest of the test output was removed since it exceeds the threshold of (\d+) "
                       r"bytes\.)$", re.M)
CTEST_SKIP = re.compile(r"SKIP_RETURN_CODE=\d+|SKIP_REGULAR_EXPRESSION_MATCHED")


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
    """(names, disabled, problem) -- GoogleTest's closing summary, read where its printer writes it: `[  PASSED  ]` on
    the line right after the binary's own end line; on the line after it, when a case skipped,
    `[  SKIPPED ] K tests, listed below:` and K lines, each `[  SKIPPED ] ` and a name, the whole rest of the line; then,
    when cases are disabled by their name, a spacer line and `  YOU HAVE n DISABLED TESTS` -- 0 when there is none. A
    problem when the summary cannot be read: no PASSED line right after the end line, fewer names than the count, a
    line after the end line that holds the skip marker and is neither the count nor a name under it, or that holds the
    disabled count's words anywhere but as the whole line at its place."""
    after = lines[end + 1:]
    if not after or not PASSED.match(after[0]):
        return [], 0, ("no `[  PASSED  ]` line after its end line: the output ends there, or a line was printed "
                       "between them -- look for how the binary ended, and for what it prints while GoogleTest prints "
                       "its summary (a thread still writing, stderr)")
    # The skip count's place is the line after PASSED; `place`, the line after the skipped block, where the disabled
    # count's spacer line is.
    names, place = [], 1
    count = SKIP_COUNT.match(after[1]) if len(after) > 1 else None
    if count is not None:
        announced = int(count.group(1))
        for line in after[2:2 + announced]:
            match = SKIP_NAME.match(line)
            if match is None:
                break
            names.append(match.group(1))
        if len(names) != announced:
            return names, 0, (f"GoogleTest counts {announced} skipped case(s) and {len(names)} name(s) follow its "
                              "count -- a line inside its skipped block: look for what the binary prints while "
                              "GoogleTest prints its summary (a thread still writing to stdout)")
        place = 2 + announced
    disabled = 0
    if place + 1 < len(after) and after[place] == "" and DISABLED_COUNT.match(after[place + 1]):
        disabled = int(DISABLED_COUNT.match(after[place + 1]).group(1))
    for index, line in enumerate(after):
        if 1 <= index < place or index == place + 1 and disabled:
            continue  # the skip count and its names, the disabled count, at their place
        if SKIP_MARK in line or DISABLED_WORDS.search(line):
            return names, 0, (f"a line holding GoogleTest's skip marker or its disabled count's words, {index} line(s) "
                              f"after its end line, neither a count nor a name at its place: {line!r} -- another "
                              "writer's line inside GoogleTest's summary, or a quote of its words: look for what the "
                              "binary prints while GoogleTest prints its summary (a thread still writing to stdout)")
    return names, disabled, None


def is_gtest(output):
    """Whether an entry's output is a GoogleTest binary's: it holds gtest's rule, `[==========] `, wherever in a line --
    in every form gtest prints (its brief form has no start line, its colours put escapes around the rule)."""
    return RULE in output


def own_end(lines):
    """(index, problem) -- the binary's own end line among an entry's output lines: the LAST end line, counting the
    cases and suites the FIRST start line counted, both read wherever they start in their line. An end line counting
    what another start line counted closes a run nested in a case -- the binary run again from inside one, a child
    printing its own run --, or was printed after the summary. A problem when there is none, in words that say what is
    known, and when a second start line counts what the first counts: GoogleTest ran twice in one output."""
    starts = [match.groups() for match in map(START.search, lines) if match]
    if starts.count(starts[0] if starts else None) > 1:
        return None, (f"{starts.count(starts[0])} start lines count {starts[0][0]} test(s) from {starts[0][1]} "
                      "suite(s): GoogleTest ran more than once in this output, and one run's summary would hide the "
                      "other's skips -- run the binary once in an entry: no second RUN_ALL_TESTS() in its main(), no "
                      "--gtest_repeat, no run of the binary inside one of its cases")
    start = next((match for match in map(START.search, lines) if match), None)
    for index in range(len(lines) - 1, -1, -1):
        end = END.search(lines[index])
        if end is None:
            continue
        if start is None:
            return None, ("an end line and no start line (`[==========] Running N tests from M test suites.`) in the "
                          "form read -- what the end line closes cannot be told: GoogleTest's brief form prints no "
                          "start line (GTEST_BRIEF is to be 0 in the Test step's environment)")
        if end.groups() != start.groups():
            return None, (f"its last end line counts {end.group(1)} test(s) from {end.group(2)} suite(s), its first "
                          f"start line {start.group(1)} from {start.group(2)} -- the last end line is not the binary's "
                          "own: a run nested in a case ended there, or a line was printed after the binary's summary "
                          "-- look for how the binary ended, and what it prints after its summary")
        if int(start.group(1)) > 0 and not any(STARTED in line for line in lines):
            return None, (f"GoogleTest counted {start.group(1)} case(s) to run and started none -- a global "
                          "environment's SetUp() that skips stops every case before it starts, and the summary counts "
                          "them passed: skip in the cases, or in their suite's SetUpTestSuite()")
        return index, None
    return None, ("no end line of GoogleTest (`[==========] N tests from M test suites ran.`) in the form read -- the "
                  "binary ended before it, or its words are not as gtest prints them: look for how it ended, and "
                  "for GTEST_COLOR (to be no in the Test step's environment)")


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


def disabled_cases(directory, entry, count):
    """Match the binary's disabled count to its GoogleTest XML. CTest only prints the count."""
    if os.path.basename(entry) != entry:
        return {}, [f"{entry}: expected a binary name for its GoogleTest report"]
    path = os.path.join(directory, entry + ".xml")
    try:
        cases = ET.parse(path).iterfind("./testsuite/testcase[@result='suppressed']")
        names = {f"disabled-case:{entry}:{case.attrib['classname']}.{case.attrib['name']}"
                 for case in cases if case.get("status") == "notrun"}
    except (OSError, ET.ParseError, KeyError) as error:
        return {}, [f"{entry}: cannot read disabled case names from {path} ({error})"]
    if len(names) != int(count):
        return {}, [f"{entry}: {len(names)} disabled names in {path}, expected {count}"]
    return {name: "disabled by name" for name in names}, []


def read_suite(entries, reports=None):
    """What the entries say: {name: message} skipped, the problems of reading, the entries ctest failed (not read)."""
    skipped, problems, failed = {}, [], []
    for entry, status, message, output in entries:
        if status == "disabled":
            skipped.setdefault(f"ctest:{entry}", "disabled (its DISABLED property): ctest did not start it")
        elif status == "notrun" and message == "SKIP_REGULAR_EXPRESSION_MATCHED" and is_gtest(output):
            problems.append(f"{entry}: ctest skipped it by its SKIP_REGULAR_EXPRESSION and its output is GoogleTest's "
                            "-- CTest ranks the expression above the exit code, so a case of it may have failed: "
                            "remove the expression from the entry")
            continue
        elif status == "notrun" and CTEST_SKIP.fullmatch(message):
            skipped.setdefault(f"ctest:{entry}", f"skipped by ctest ({message})")  # and its cases are read below
        elif status == "notrun":
            problems.append(f"{entry}: ctest's status notrun, {message or 'with no message'} -- not a skip a list "
                            "holds, and the row cannot be judged: what CTest's message names is to be set right (the "
                            "build, the entry's properties or fixture, the resources it asks)")
            continue
        elif status == "fail":
            failed.append(entry)
            continue
        elif status != "run":
            problems.append(f"{entry}: ctest wrote status={status!r}, which this step does not read -- its skips are "
                            "unread: the step reads the four CTest writes (run, fail, notrun, disabled), and a new one "
                            "is to be read in read_suite()")
            continue
        cut = CTEST_CUT.search(output)
        if cut:
            flag = "--test-output-size-passed" if status == "run" else "--test-output-size-failed"
            size = cut.group(1) or cut.group(2)
            problems.append(f"{entry}: ctest cut its output at {size} bytes -- its skips are unread: raise "
                            f"{flag} in the Test step")
            continue
        if not is_gtest(output):
            continue  # no GoogleTest entry
        lines = output.splitlines()
        end, problem = own_end(lines)
        if problem is None:
            names, disabled, problem = closing_summary(lines, end)
        if problem is not None:
            problems.append(f"{entry}: {problem} -- its skips are unread")
            continue
        reasons = case_reasons(lines[:end])
        for name in names:
            skipped.setdefault(name, reasons.get(name, "(no message of the case's own before its skip line)"))
        if disabled and reports:
            named, errors = disabled_cases(reports, entry, disabled)
            skipped.update(named)
            problems.extend(errors)
        elif disabled:
            skipped[f"disabled:{entry}:{disabled}"] = (f"GoogleTest counts {disabled} case(s) of it disabled by their "
                                                       "name (DISABLED_), which it does not run")
    return skipped, problems, failed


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
    """The names a list holds, and its problems: a list that is not UTF-8 (no names: None), a first line that is not
    the header of the row it is read for (`# <row>: ...`), and anything but names after it -- a reason, a blank line, a
    name listed twice."""
    names, problems = set(), []
    with open(path, "rb") as handle:
        data = handle.read()
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError as error:
        number = data[:error.start].count(b"\n") + 1
        return None, [f"{path}:{number}: not UTF-8 -- save the list as UTF-8, without a byte-order mark"]
    lines = [line.rstrip("\n") for line in io.StringIO(text, newline=None)]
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
    items under its `include:`; a comment, on a line of its own, is no line of the matrix."""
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


MATRIX_FORM = ("a matrix written in a form this reading does not follow (a comment after a row's name, a `name:` that "
               "is not its row's first key)")


def unread_lists(workflow, row, where):
    """The problems of the lists against the rows of the workflow's matrix: the workflow that cannot be read, the row
    this step runs for not among the rows read, a `<name>.txt` beside the row's list that no row read is named after.
    Where the reading does not fit, the words name both causes and say to check the matrix first."""
    try:
        rows = matrix_rows(workflow)
    except (OSError, UnicodeDecodeError) as error:
        return [f"the workflow {workflow} cannot be read ({error}) -- --workflow names the workflow whose build-test "
                "matrix holds the rows"]
    if row not in rows:
        return [f"{row} is not among the {len(rows)} row(s) read from the build-test matrix of {workflow} -- the step "
                f"was given a row that is not the matrix's, or {MATRIX_FORM}: check the matrix first"]
    folder = os.path.dirname(where) or "."
    return [f"{os.path.join(folder, name)}: a list no row reads, or {MATRIX_FORM} -- no row read from the build-test "
            f"matrix of {workflow} is named {name[:-len('.txt')]}: check the matrix first; if it is as read, the list is "
            "no row's: remove it, or name it after its row"
            for name in (sorted(os.listdir(folder)) if os.path.isdir(folder) else [])
            if name.endswith(".txt") and name[:-len(".txt")] not in rows]


def compare(skipped, listed, where, judged):
    """The problems: a skip not listed, whatever is unread; a disabled count that moved, read and listed; and, when
    every entry was read (judged), a listed name the row did not skip -- with an entry unread or failed, a listed name
    not seen skipped may be one of its skips."""
    problems = []
    new, gone = sorted(set(skipped) - listed), sorted(listed - set(skipped))
    counts = [{name.rpartition(":")[0]: name for name in names if name.startswith("disabled:")} for names in (new, gone)]
    for entry in sorted(set(counts[0]) & set(counts[1])):
        read, held = counts[0][entry], counts[1][entry]
        problems.append(f"{entry}: GoogleTest counts {read.rpartition(':')[2]} case(s) of it disabled by their name, "
                        f"{where} holds {held.rpartition(':')[2]} -- a case was disabled, or enabled again: write "
                        f"`{read}` in place of `{held}`")
        new.remove(read)
        gone.remove(held)
    for name in new:
        problems.append(f"skipped and not listed: {name} -- a new skip of this row: add the name to {where} if its "
                        "reason (its [skip] line) is the row's for good, else fix what made it skip")
    for name in gone if judged else []:
        problems.append(f"listed and not skipped: {name} -- it ran on this row, or the row no longer registers it: "
                        f"remove the name from {where}; with no change of the tree, this is the designed signal that "
                        "the RUNNER changed (its cores, the OpenSSL its package manager installs)")
    return problems


def run(args):
    try:
        entries = junit_entries(args.junit)
    except FileNotFoundError:
        print(f"::error::{args.row}: no JUnit document at {args.junit} -- no skip of this row is read")
        return 1
    except ET.ParseError as error:
        print(f"::error::{args.row}: {args.junit} is no JUnit document ctest wrote ({error}) -- no skip of this row is "
              "read")
        return 1
    skipped, problems, failed = read_suite(entries, args.single_row)
    gtest_entries = sum(1 for _, _, _, output in entries if is_gtest(output))
    # The count is of the entries read: a failed entry's skips are in no count, and the line says so.
    unread_failed = f"; {len(failed)} failed entr{'y' if len(failed) == 1 else 'ies'} not read" if failed else ""
    print(f"== {args.row}: {len(entries)} ctest entries ({gtest_entries} GoogleTest), {len(skipped)} skipped"
          f"{unread_failed}")
    for name in sorted(skipped):
        print(f"[skip] {name}: {skipped[name]}")
    shown = 0
    for entry, status, _, output in entries:
        for line in readings(output) if status != "fail" else []:
            print(f"[read] {entry}: {line}")
            shown += 1
    print(f"== {args.row}: {shown} reading line(s)")
    for entry in failed:
        print(f"== {args.row}: {entry}: failed: not read")
    unread = bool(problems or failed)  # a listed name not seen skipped may be one of an unread entry's skips
    if args.single_row:
        folder = os.path.dirname(args.list) or "."
        if os.path.basename(args.list) != args.row + ".txt":
            problems.append(f"expected the single list {args.row}.txt in {folder}")
        if os.path.isdir(folder):
            for name in sorted(os.listdir(folder)):
                if name.endswith(".txt") and name != args.row + ".txt":
                    problems.append(f"{os.path.join(folder, name)}: no other row reads this list")
        if not gtest_entries:
            problems.append("no GoogleTest entry in this suite")
    else:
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
    problems += malformed
    if listed is not None:
        problems += compare(skipped, listed, args.list, not unread)
        if unread and listed - set(skipped):
            print(f"== {args.row}: {len(listed - set(skipped))} listed name(s) not seen skipped, not judged -- an "
                  "entry is unread or failed")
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
    gtest_own = ("[  DEATH   ] a child's line\n[  FAILED  ] a child's case\n[WARNING] gtest's own\n"
                 "[  INFO ] gtest-port.cc:1:: its log\n"
                 "[ ERROR ] gtest-port.cc:2:: its log\n[ FATAL ] gtest-port.cc:3:: its log\n")
    output = ("Running main() from gtest_main.cc\n" + start + "[----------] 2 tests from Planted\n" + ran_lines + skips
              + gtest_own + ran + listed)
    all_skipped = output.replace(ran_lines, "")
    typed = "Typed/unsigned int.Case"
    # One case that runs, and the summary of that run alone: no skipped block, no disabled count.
    one_ran = ("[==========] Running 1 test from 1 test suite.\n" + ran_lines
               + "[==========] 1 test from 1 test suite ran. (1 ms total)\n[  PASSED  ] 1 test.\n")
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
    twin = ("[==========] Running 3 tests from 2 test suites.\n"
            + "".join(f"[ RUN      ] {c}\n[       OK ] {c} (0 ms)\n" for c in ("Child.A", "Child.B", "Other.C"))
            + "[==========] 3 tests from 2 test suites ran. (0 ms total)\n[  PASSED  ] 3 tests.\n")
    nested_twin = nested.replace(child, twin)
    cut = "\n[This part of the test output was removed since it exceeds the threshold of {} bytes.]\n"
    cut_old = "\nThe rest of the test output was removed since it exceeds the threshold of {} bytes.\n"
    colour = "".join(f"[NON-XML-CHAR-0x1B][0;32m{line[:13]}[NON-XML-CHAR-0x1B][m{line[13:]}\n"
                     for line in output.splitlines() if line.startswith("[=") or line.startswith("[ "))
    off = (start.replace("2 tests", "1 test") + ran_lines + "[ DISABLED ] Planted.DISABLED_Off\n"
           + ran.replace("2 tests", "1 test") + "\n  YOU HAVE {} DISABLED TESTS\n\n")
    failed = (output.replace("[  PASSED  ] 1 test.\n", "[  PASSED  ] 0 tests.\n") + "[  FAILED  ] 1 test, listed "
              "below:\n[  FAILED  ] Planted.Ran\n\n 1 FAILED TEST\n")
    # What a list cannot say, by design: the entries of a row are merged -- a case skipped under one backend's entry
    # and run under another's holds as one skipped under every entry -- and a listed case is held by its name -- a
    # second skip inside it, another message at another line, holds as the first did.
    runs = output.replace(skips, "[ RUN      ] Planted.Skips\n[       OK ] Planted.Skips (1 ms)\n").replace(
        "[  PASSED  ] 1 test.\n" + listed, "[  PASSED  ] 2 tests.\n")
    elsewhere = output.replace("dir/f.cpp:12: Skipped\na premise\n", "dir/f.cpp:99: Skipped\nanother premise\n")
    if "[  SKIPPED ]" in runs or elsewhere == output or ran_lines not in output or "[  PASSED  ] 0 tests." not in failed:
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
    report = ('<testsuites><testsuite><testcase classname="Suite" name="DISABLED_One/RESP2" '
              'result="suppressed" status="notrun"/></testsuite></testsuites>')
    marked = "a line holding GoogleTest's skip marker or its disabled count's words"
    flow = ("jobs:\n  other:\n    strategy:\n      matrix:\n        include:\n          - name: not-a-row\n"
            "  build-test:\n    strategy:\n      matrix:\n        include:\n          - name: row\n            os: x\n\n"
            "          # - name: commented\n          - name: 'quoted'\n    steps:\n      - name: a step\n")
    plants = [
        # (what, entries, the list (names; a str is the file's whole text, bytes its bytes; None, no list), row, exit,
        #  words said, words never said[, what else the plant lays: files beside the list, no lists folder, a workflow
        #  of its own -- None, none])
        ("single suite with a named disabled case", gtest(off.format(1).replace("TESTS", "TEST")),
         ["disabled-case:planted:Suite.DISABLED_One/RESP2"], "module", 0, ["disabled by name"], [],
         {"single": True, "report": report}),
        ("single suite disabled another case instead", gtest(off.format(1).replace("TESTS", "TEST")),
         ["disabled-case:planted:Suite.DISABLED_Two/RESP2"], "module", 1,
         ["skipped and not listed", "listed and not skipped"], [], {"single": True, "report": report}),
        ("single suite missing a disabled name", gtest(off.format(2)), [], "module", 1, ["expected 2"], [],
         {"single": True, "report": report}),
        ("single suite missing a report", gtest(off.format(2)), [], "module", 1,
         ["cannot read disabled case names"], [], {"single": True}),
        ("single suite with listed skips", gtest(output), good, "module", 0, ["[skip] Planted.Skips"], [],
         {"single": True}),
        ("single suite with no skips", gtest(runs), [], "module", 0, ["0 skipped"], [], {"single": True}),
        ("single suite skipped before an assertion", gtest(output), [], "module", 1,
         ["skipped and not listed: Planted.Skips"], [], {"single": True}),
        ("single suite ran a listed case", gtest(runs), good, "module", 1,
         ["listed and not skipped: Planted.Skips"], [], {"single": True}),
        ("single suite with a stale list", gtest(runs), [], "module", 1, ["no other row reads this list"], [],
         {"single": True, "files": {"gone.txt": "# gone: stale\n"}}),
        ("single suite without GoogleTest output", gtest("empty"), [], "module", 1,
         ["no GoogleTest entry"], [], {"single": True}),
        # -- green wrongly: each must fail the row, by its words
        ("a skip not listed", gtest(output), [], "row", 1,
         ["skipped and not listed: Planted.Skips -- a new skip of this row: add the name to {list}"], []),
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
         ["disabled:planted: GoogleTest counts 3 case(s) of it disabled by their name, {list} holds 2 -- a case was "
          "disabled, or enabled again: write `disabled:planted:3` in place of `disabled:planted:2`"],
         ["skipped and not listed", "listed and not skipped"]),
        ("a name line past the names the count announced", gtest(output + "[  SKIPPED ] Planted.Ran\n"),
         good + ["Planted.Ran"], "row", 1, [marked + ", 3 line(s) after its end line", "not judged"], []),
        ("another thread's line between GoogleTest's skip marker and its count's words, its skip not listed",
         gtest(start + ran_lines + skips + ran + "[  SKIPPED ] worker: tick\n1 test, listed below:\n"
               "[  SKIPPED ] Planted.Skips\n"), [], "row", 1,
         ["planted: " + marked + ", 1 line(s) after its end line, neither a count nor a name at its place: "
          "'[  SKIPPED ] worker: tick' -- another writer's line inside GoogleTest's summary"], []),
        ("an output cut before its end line", gtest(output.split("[==========] 2 tests")[0]), good, "row", 1,
         ["planted: no end line of GoogleTest"], []),
        ("an output ctest cut after a nested run's end line of the same counts",
         gtest(three + "[ RUN      ] Planted.Parent\n" + again + "..." + cut.format(348)), [], "row", 1,
         ["planted: ctest cut its output at 348 bytes", "raise --test-output-size-passed in the Test step"], []),
        ("an output ctest cut in the middle, its start, end and summary kept",
         gtest(start + ran_lines[:20] + "..." + cut.format(300) + "..." + ran + listed), good, "row", 1,
         ["planted: ctest cut its output at 300 bytes"], []),
        ("an output CTest 3.22.1 cut, in its own words",
         gtest(start + ran_lines[:20] + "..." + cut_old.format(120)), good, "row", 1,
         ["planted: ctest cut its output at 120 bytes", "raise --test-output-size-passed in the Test step"],
         ["no end line"]),
        ("an output ctest cut, of an entry it skipped",
         gtest(all_skipped[:90] + "..." + cut.format(90), "planted-no-case-ran", "notrun", "SKIP_RETURN_CODE=75"),
         good + ["ctest:planted-no-case-ran"], "row", 1, ["raise --test-output-size-failed"], []),
        ("an output ctest cut, of an entry of no GoogleTest", gtest("-- a contract: ..." + cut.format(20)), [], "row",
         1, ["planted: ctest cut its output at 20 bytes"], []),
        ("an end line of other counts than the start line's (the binary ended after a nested run)",
         gtest(three + "[ RUN      ] Planted.Parent\n" + child), [], "row", 1,
         ["its last end line counts 1 test(s) from 1 suite(s), its first start line 3 from 1"], []),
        ("an end line of the start line's cases and other suites",
         gtest(start + ran_lines + skips + ran.replace("from 1 test suite ran", "from 2 test suites ran") + listed), good,
         "row", 1, ["its last end line counts 2 test(s) from 2 suite(s), its first start line 2 from 1"], []),
        ("an end line and no start line (the brief form)",
         gtest("dir/f.cpp:12: Skipped\na premise\n\n" + ran + "[  SKIPPED ] 1 test.\n"), [], "row", 1,
         ["an end line and no start line"], []),
        ("a count announced with no names", gtest(start + ran_lines + skips + ran + "[  SKIPPED ] 1 test.\n"), [],
         "row", 1, [marked + ", 1 line(s) after its end line"], []),
        ("fewer names than the count",
         gtest(start + ran_lines + skips + ran + listed.replace("1 test,", "2 tests,") + "a line\n"), good, "row", 1,
         ["counts 2 skipped case(s) and 1 name(s) follow"], []),
        ("cases counted and none started (a global environment's SetUp() that skips)",
         gtest(start + "dir/f.cpp:3: Skipped\nno daemon\n\n" + ran.replace("1 test.", "2 tests.")), [], "row", 1,
         ["counted 2 case(s) to run and started none"], []),
        ("colours around gtest's words (GTEST_COLOR)", gtest(colour), good, "row", 1, ["no end line of GoogleTest"],
         []),
        ("an end line with no summary after it", gtest(start + ran_lines + skips + ran.split("\n")[0] + "\n"), [],
         "row", 1, ["planted: no `[  PASSED  ]` line after its end line: the output ends there"], []),
        ("a line between gtest's end line and its PASSED line (the safe side)",
         gtest(start + ran_lines + skips + ran.replace("[  PASSED  ]", "worker: still draining\n[  PASSED  ]")
               + listed), good, "row", 1, ["planted: no `[  PASSED  ]` line after its end line: the output ends "
                                             "there, or a line was printed between them"], []),
        ("a skipped block printed after GoogleTest's summary, at exit",
         gtest(one_ran + "a static destructor says goodbye\n[  SKIPPED ] 1 test, listed below:\n"
               "[  SKIPPED ] Planted.Ran\n"), ["Planted.Ran"], "row", 1,
         ["planted: " + marked + ", 2 line(s) after its end line, neither a count nor a name at its place: "
          "'[  SKIPPED ] 1 test, listed below:'", "not judged"], ["[skip] Planted.Ran", "listed and not skipped"]),
        ("a skipped block printed after GoogleTest's skipped block",
         gtest(output + "[  SKIPPED ] 1 test, listed below:\n[  SKIPPED ] Planted.Ran\n"), good, "row", 1,
         [marked + ", 3 line(s) after its end line"], []),
        ("GoogleTest's disabled count, then a line printed at exit in its form",
         gtest(off.format(2) + "  YOU HAVE 9 DISABLED TESTS\n"), ["disabled:planted:2"], "row", 1,
         [marked + ", 4 line(s) after its end line, neither a count nor a name at its place: "
          "'  YOU HAVE 9 DISABLED TESTS'"], ["disabled:planted:9"]),
        ("a disabled count with no spacer line before it",
         gtest(off.replace("\n\n  YOU HAVE", "\n  YOU HAVE").format(2)), ["disabled:planted:2"], "row", 1,
         [marked + ", 1 line(s) after its end line"], []),
        ("a disabled count after a line that is not the spacer",
         gtest(off.replace("\n\n  YOU HAVE", "\nat exit\n  YOU HAVE").format(2)), ["disabled:planted:2"], "row", 1,
         [marked + ", 2 line(s) after its end line"], []),
        ("GoogleTest's own skip count after another writer's partial line, its skip not listed",
         gtest(start + ran_lines + skips + ran + "worker: " + listed), [], "row", 1,
         ["planted: " + marked + ", 1 line(s) after its end line, neither a count "
          "nor a name at its place: 'worker: [  SKIPPED ] 1 test, listed below:'"], []),
        ("GoogleTest's own disabled count after another writer's partial line, not listed",
         gtest(off.replace("\n\n  YOU HAVE", "\n\nworker:   YOU HAVE").format(3)), [], "row", 1,
         [marked + ", 2 line(s) after its end line, neither a count nor a name "
          "at its place: 'worker:   YOU HAVE 3 DISABLED TESTS'"], []),
        ("GoogleTest's own disabled count of one case after another writer's partial line, not listed",
         gtest(off.replace("\n\n  YOU HAVE", "\n\nworker:   YOU HAVE").format(1).replace("TESTS", "TEST")), [], "row",
         1, [marked + ", 2 line(s) after its end line, neither a count nor a name at its place: "
             "'worker:   YOU HAVE 1 DISABLED TEST'"], []),
        ("a partial line before a name of GoogleTest's skipped block, the name listed",
         gtest(start + ran_lines + skips + ran + listed.replace("[  SKIPPED ] Planted", "worker: [  SKIPPED ] Planted")),
         good, "row", 1, ["planted: GoogleTest counts 1 skipped case(s) and 0 name(s) follow its count"], []),
        ("a line right after the PASSED line holding the count's words after others",
         gtest(one_ran + "note: [  SKIPPED ] 1 test, listed below:\n[  SKIPPED ] Planted.Ran\n"), [], "row", 1,
         [marked + ", 1 line(s) after its end line"], ["[skip] Planted.Ran"]),
        ("no count of GoogleTest's, then a line printed at exit holding its words",
         gtest(off.split("\n  YOU HAVE")[0] + "\na destructor says:  YOU HAVE 9 DISABLED TESTS\n"), [], "row", 1,
         [marked + ", 2 line(s) after its end line"], ["disabled:planted:9"]),
        ("a binary that exits 0 inside a case after a nested run of its counts",
         gtest(three + "[ RUN      ] Planted.Parent\n" + again), [], "row", 1,
         ["planted: 2 start lines count 3 test(s) from 1 suite(s): GoogleTest ran more than once in this output"], []),
        ("the same, the exit inside a later case, a case's skip line between",
         gtest(three + "[ RUN      ] Planted.Parent\n" + again + "[       OK ] Planted.Parent (1 ms)\n"
               + "[ RUN      ] Planted.Q\ndir/f.cpp:9: Skipped\n\n[  SKIPPED ] Planted.Q (0 ms)\n"
               + "[ RUN      ] Planted.R\n"), [], "row", 1, ["2 start lines count 3 test(s)"], []),
        ("--gtest_repeat, a case skipped in the first iteration only",
         gtest("\nRepeating all tests (iteration 1) . . .\n\n" + start + ran_lines + skips + ran + listed
               + "\nRepeating all tests (iteration 2) . . .\n\n" + start + ran_lines
               + "[ RUN      ] Planted.Skips\n[       OK ] Planted.Skips (0 ms)\n" + ran.replace("1 test.", "2 tests.")),
         [], "row", 1, ["2 start lines count 2 test(s) from 1 suite(s)"], []),
        ("a main() that runs RUN_ALL_TESTS() twice, a case skipped in the first run only",
         gtest(start + ran_lines + skips + ran + listed + start + ran_lines
               + "[ RUN      ] Planted.Skips\n[       OK ] Planted.Skips (0 ms)\n" + ran.replace("1 test.", "2 tests.")),
         [], "row", 1, ["2 start lines count 2 test(s) from 1 suite(s)"], []),
        ("an entry ctest failed, another entry's skip not listed",
         gtest(start + ran_lines + "[ RUN      ] Planted.Crash\n", "planted-crash", "fail", "SEGFAULT")
         + gtest(output), [], "row", 1, ["planted-crash: failed: not read", "skipped and not listed: Planted.Skips"],
         []),
        ("an entry ctest could not run (an executable it could not find), listed as a skip",
         gtest("Unable to find executable: /planted", "planted-missing", "notrun", "Unable to find executable"),
         ["ctest:planted-missing"], "row", 1,
         ["planted-missing: ctest's status notrun, Unable to find executable -- not a skip a list holds, and the row "
          "cannot be judged", "not judged"], ["[skip] ctest:planted-missing", "listed and not skipped"]),
        ("an entry ctest could not run, its message naming SKIP_RETURN_CODE=75 inside other words, listed as a skip",
         gtest("", "planted-words", "notrun", "Unable to find executable: planted SKIP_RETURN_CODE=75 (in build)"),
         ["ctest:planted-words"], "row", 1,
         ["planted-words: ctest's status notrun, Unable to find executable: planted SKIP_RETURN_CODE=75 (in build) -- "
          "not a skip a list holds"], ["[skip] ctest:planted-words", "listed and not skipped"]),
        ("an entry ctest did not run as its fixture failed",
         gtest("", "planted-fixture", "notrun", "Fixture dependency failed"), [], "row", 1,
         ["planted-fixture: ctest's status notrun, Fixture dependency failed"], ["skipped and not listed"]),
        ("an entry CTest 4.5 skipped for its resources",
         gtest("", "planted-res", "notrun", "SKIP_INSUFFICIENT_RESOURCES"), ["ctest:planted-res"], "row", 1,
         ["planted-res: ctest's status notrun, SKIP_INSUFFICIENT_RESOURCES -- not a skip a list holds, and the row "
          "cannot be judged"], ["[skip] ctest:planted-res", "failure of the Test step"]),
        ("a GoogleTest entry its SKIP_REGULAR_EXPRESSION skipped",
         gtest(failed, "planted-regex", "notrun", "SKIP_REGULAR_EXPRESSION_MATCHED"),
         good + ["ctest:planted-regex"], "row", 1,
         ["planted-regex: ctest skipped it by its SKIP_REGULAR_EXPRESSION and its output is GoogleTest's",
          "remove the expression from the entry", "not judged"], ["[skip] ctest:planted-regex", "[skip] Planted"]),
        ("an entry of a status ctest does not write", gtest(output, status="weird"), good, "row", 1,
         ["ctest wrote status='weird'"], []),
        ("no JUnit document (the Test step did not run)", None, good, "row", 1,
         ["no JUnit document at"], ["Traceback", "did not run"]),
        ("a JUnit document that is no XML", "<testsuite", good, "row", 1, ["is no JUnit document ctest wrote"],
         ["Traceback"]),
        ("a list with no header", gtest(output), "Planted.Skips\n", "row", 1,
         ["{list}:1: no header line -- open it with `" + list_header("row") + "`"], []),
        ("a list saved with a byte-order mark", gtest(output), "\ufeff" + list_header("row") + "\nPlanted.Skips\n", "row",
         1, ["{list}:1: saved with a byte-order mark -- save it as UTF-8 without one"],
         ["no header line", "listed and not skipped"]),
        ("a list that is not UTF-8", gtest(output), (list_header("row") + "\nPlanted.Skips\nCaf").encode() + b"\xe9.Case\n",
         "row", 1, ["{list}:3: not UTF-8 -- save the list as UTF-8"], ["Traceback", "skipped and not listed"]),
        ("an empty list", gtest(output), "", "row", 1, ["no header line"], []),
        ("a list headed for another row", gtest(output), "# another-row: measured\nPlanted.Skips\n", "row", 1,
         ["the header of another row, another-row"], []),
        ("a list holding a reason line", gtest(output), "# row: measured\n# a premise (f.cpp:12)\nPlanted.Skips\n",
         "row", 1, ["{list}:2: a list holds names only, one a line: '# a premise (f.cpp:12)' -- remove the line"], []),
        ("a list holding a blank line", gtest(output), "# row: measured\n\nPlanted.Skips\n", "row", 1,
         ["a list holds names only"], []),
        ("a list holding a name with a blank after it", gtest(output), "# row: measured\nPlanted.Skips \n", "row", 1,
         ["a list holds names only"], []),
        ("a list naming a case twice", gtest(output), "# row: measured\nPlanted.Skips\nPlanted.Skips\n", "row", 1,
         ["{list}:3: Planted.Skips is listed twice -- remove one"], []),
        ("a row with no list", gtest(output), None, "row", 1,
         ["no list at", "----- {list}\n" + list_header("row") + "\nPlanted.Skips\n-----\n"], []),
        ("a row with no list, its folder absent", gtest(output), None, "row", 1,
         ["no list at {list}", "----- {list}\n"], ["Traceback"], {"lists": False}),
        ("a list no row reads", gtest(output), good, "row", 1,
         ["{gone}: a list no row reads, or a matrix written in a form this reading does not follow",
          "is named gone: check the matrix first; if it is as read, the list is no row's: remove it"], [],
         {"files": {"gone.txt": list_header("gone") + "\n"}}),
        ("a row's name followed by a comment in the matrix", gtest(output), good, "row", 1,
         ["{quoted}: a list no row reads, or a matrix written in a form this reading does not follow (a comment after "
          "a row's name", "check the matrix first"], ["remove the list, or name it after its row"],
         {"workflow": flow.replace("- name: 'quoted'", "- name: 'quoted' # a note")}),
        ("a row not among the matrix's rows", gtest(output), good, "renamed", 1,
         ["renamed is not among the 2 row(s)", "check the matrix first"], []),
        ("a commented row of the matrix", gtest(output), good, "commented", 1, ["commented is not among"], []),
        ("another job's row", gtest(output), good, "not-a-row", 1, ["not-a-row is not among"], []),
        ("a workflow that cannot be read", gtest(output), good, "row", 1,
         ["the workflow {workflow} cannot be read"], ["Traceback"], {"workflow": None}),
        # -- red wrongly: each must pass
        ("a list that matches, the skip's message and the case's reading shown", gtest(output), good, "row", 0,
         ["[skip] Planted.Skips: a premise (f.cpp:12)", "[read] planted: [  WRITE   ] a reading",
          "== row: 1 reading line(s)"], ["not read"]),
        ("the list printed to commit, committed", gtest(output), list_header("row") + "\nPlanted.Skips\n", "row", 0,
         [], []),
        ("a row named with quotes in the matrix", gtest(output), good, "quoted", 0, [], []),
        ("a row after a comment at another indentation", gtest(output), good, "quoted", 0, [], [],
         {"workflow": flow.replace("          - name: 'quoted'", "    # a comment\n          - name: 'quoted'")}),
        ("a file beside the lists that is no list", gtest(output), good, "row", 0, [], [],
         {"files": {"README.md": "the lists of the rows\n"}}),
        ("an end line after a partial line", gtest(start + ran_lines + skips + "teardown note: done " + ran + listed),
         good, "row", 0, [], []),
        ("a start line after a partial line", gtest("static init... " + start + ran_lines + skips + ran + listed), good,
         "row", 0, [], []),
        ("a line before the start line holding gtest's start line, and more words after it",
         gtest("static init: [==========] Running 9 tests from 9 test suites. (quoted)\n" + output), good, "row", 0, [],
         []),
        ("a line printed at exit holding gtest's end line, and more words after it",
         gtest(output + "at exit: [==========] 2 tests from 1 test suite ran. (1 ms total), it said\n"), good, "row", 0,
         [], []),
        ("lines holding CTest's cut lines, and more words before, after or around them",
         gtest(output.replace("[  WRITE   ] a reading", "[  WRITE   ] quoting [This part of the test output was removed "
                              "since it exceeds the threshold of 5 bytes.] in a reading, and The rest of the test "
                              "output was removed since it exceeds the threshold of 5 bytes.\n[This part of the test "
                              "output was removed since it exceeds the threshold of 5 bytes.] was quoted\nThe rest of "
                              "the test output was removed since it exceeds the threshold of 5 bytes. was quoted")),
         good, "row", 0, [], []),
        ("a case's skip line after a partial line, its message shown",
         gtest(start + ran_lines + skips.replace("[  SKIPPED ]", "progress 3/7...[  SKIPPED ]") + ran + listed),
         good, "row", 0, ["[skip] Planted.Skips: a premise (f.cpp:12)"], []),
        ("an untimed output (GTEST_PRINT_TIME=0)",
         gtest(start + ran_lines.replace(" (1 ms)", "") + skips.replace(" (0 ms)", "")
               + ran.replace(" (1 ms total)", "") + listed), good, "row", 0,
         ["[skip] Planted.Skips: a premise (f.cpp:12)"], []),
        ("a name with a space (a typed suite's name generator)",
         gtest(start + ran_lines + skips.replace("Planted.Skips", typed) + ran + listed.replace("Planted.Skips", typed)),
         [typed], "row", 0, [], []),
        ("lines a case prints holding gtest's skip and disabled markers and count, nothing skipped",
         gtest(start + ran_lines + "[ RUN      ] Planted.Logs\nchild said: [  SKIPPED ] Child.Case (3 ms)\n"
               "child said: [ DISABLED ] Child.DISABLED_Case\n  YOU HAVE 9 DISABLED TESTS\n"
               "[  SKIPPED ] 1 test, listed below:\n[       OK ] Planted.Logs (0 ms)\n" + ran.replace("1 test.", "2 tests.")),
         [], "row", 0, [], []),
        ("a single case started after a partial line",
         gtest("[==========] Running 1 test from 1 test suite.\nwarming up... [ RUN      ] Planted.Ran\n"
               "[       OK ] Planted.Ran (0 ms)\n[==========] 1 test from 1 test suite ran. (0 ms total)\n"
               "[  PASSED  ] 1 test.\n"), [], "row", 0, [], []),
        ("a whole output holding a nested run", gtest(nested), [], "row", 0, [], []),
        ("a whole output holding a nested run of the same test count, other suites", gtest(nested_twin), [], "row", 0,
         [], []),
        ("an entry of no GoogleTest", gtest("-- a contract: ok\n"), [], "row", 0, [], []),
        ("an entry ctest skipped and its case's skip, listed",
         gtest(all_skipped, "planted-no-case-ran", "notrun", "SKIP_RETURN_CODE=75"),
         good + ["ctest:planted-no-case-ran"], "row", 0, [], []),
        ("an entry ctest disabled, listed", gtest("Disabled", "planted-off", "disabled"), ["ctest:planted-off"], "row",
         0, [], []),
        ("an entry of no GoogleTest its SKIP_REGULAR_EXPRESSION skipped, listed",
         gtest("planted-regex: SKIPPED -- no clang here\n", "planted-regex", "notrun", "SKIP_REGULAR_EXPRESSION_MATCHED"),
         ["ctest:planted-regex"], "row", 0, ["[skip] ctest:planted-regex: skipped by ctest (SKIP_REGULAR_EXPRESSION_MATCHED)"],
         []),
        ("one disabled case, named and counted, gtest's disabled line no reading",
         gtest(off.format(1).replace("TESTS", "TEST")), ["disabled:planted:1"], "row", 0, ["== row: 1 reading line(s)"],
         []),
        ("three disabled cases, one named", gtest(off.format(3)), ["disabled:planted:3"], "row", 0, [], []),
        ("a skipped block, then the disabled count after its spacer line",
         gtest(output + "\n  YOU HAVE 2 DISABLED TESTS\n\n"), good + ["disabled:planted:2"], "row", 0, [], []),
        ("an entry whose every case is disabled",
         gtest("[==========] Running 0 tests from 0 test suites.\n[==========] 0 tests from 0 test suites ran. (0 ms "
               "total)\n[  PASSED  ] 0 tests.\n\n  YOU HAVE 2 DISABLED TESTS\n\n"), ["disabled:planted:2"], "row", 0,
         [], []),
        ("an entry ctest failed, not read: its listed names not judged, no error of the step's",
         gtest(failed + "  YOU HAVE 2 DISABLED TESTS\n\n", status="fail", message="Failed"),
         good + ["disabled:planted:2", "Planted.Gone"], "row", 0,
         ["== row: 1 ctest entries (1 GoogleTest), 0 skipped; 1 failed entry not read",
          "== row: planted: failed: not read", "== row: 3 listed name(s) not seen skipped, not judged",
          "== row: 0 reading line(s)"], ["[skip]", "listed and not skipped"]),
        ("an entry ctest failed, its output cut: not read", gtest(output.split("[==========] 2 tests")[0] + "..."
         + cut.format(200), status="fail", message="Failed"), good, "row", 0, ["planted: failed: not read"], ["cut"]),
        ("a listed case skipped under one entry of two", gtest(runs) + gtest(output, "planted-ev-b"), good, "row", 0,
         [], []),
        ("a listed case skipped under every entry", gtest(output) + gtest(output, "planted-ev-b"), good, "row", 0, [],
         []),
        ("a listed case skipped at another line, for another reason", gtest(elsewhere), good, "row", 0, [], []),
        ("what the reading cannot tell: a skipped block printed at exit where GoogleTest prints its own",
         gtest(one_ran + "[  SKIPPED ] 1 test, listed below:\n[  SKIPPED ] Planted.Ran\n"), ["Planted.Ran"], "row", 0,
         [], []),
        ("a suite whose SetUpTestSuite() skips, its message shown on each case's [skip] line", gtest(suite_skip),
         ["Suite.One", "Suite.Two", "Late.Skips"], "row", 0,
         ["[skip] Suite.One: the suite's premise (f.cpp:4) -- its suite's SetUpTestSuite(); the case: f.cpp:6",
          "[skip] Suite.Two: the suite's premise (f.cpp:4) -- its suite's SetUpTestSuite(); the case: f.cpp:7",
          "[skip] Late.Skips: (f.cpp:9)"], []),
    ]
    with tempfile.TemporaryDirectory() as work:
        for number, (what, entries, names, row, code, says, never, *rest) in enumerate(plants):
            lays = rest[0] if rest else {}
            here = os.path.join(work, str(number))
            lists = os.path.join(here, "lists") if lays.get("lists", True) else os.path.join(here, "absent")
            os.makedirs(lists if lays.get("lists", True) else here)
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
            workflow = os.path.join(here, "cmake.yml")
            if lays.get("workflow", flow) is not None:
                with open(workflow, "w", encoding="utf-8") as handle:
                    handle.write(lays.get("workflow", flow))
            for each in (("row", "quoted") if row in ("row", "quoted") else (row,)) if lays.get("lists", True) else ():
                if names is None and each == row:
                    continue
                if each == row and isinstance(names, bytes):
                    data = names
                elif each == row and isinstance(names, str):
                    data = names.encode("utf-8")
                else:
                    data = "".join(f"{line}\n" for line in [list_header(each)] + (names if each == row else [])).encode()
                with open(os.path.join(lists, f"{each}.txt"), "wb") as handle:
                    handle.write(data)
            for name, text in lays.get("files", {}).items():
                with open(os.path.join(lists, name), "w", encoding="utf-8") as handle:
                    handle.write(text)
            # The paths the words name, built as the step builds them.
            paths = {"{list}": os.path.join(lists, f"{row}.txt"), "{gone}": os.path.join(lists, "gone.txt"),
                     "{quoted}": os.path.join(lists, "quoted.txt"), "{workflow}": workflow}
            if "report" in lays:
                with open(os.path.join(here, "planted.xml"), "w", encoding="utf-8") as handle:
                    handle.write(lays["report"])
            source = ["--single-row", here] if lays.get("single") else ["--workflow", workflow]
            result = subprocess.run([sys.executable, "-I", os.path.abspath(script), "--junit", junit, "--row", row,
                                     "--list", paths["{list}"], *source], capture_output=True, text=True)
            said = result.stdout + result.stderr
            errors = "\n".join(line for line in said.splitlines() if line.startswith("::error::"))

            def filled(words):
                for key, value in paths.items():
                    words = words.replace(key, value)
                return words

            missing = [words for words in says if filled(words) not in said]
            wrong = [words for words in never if words in said]
            if result.returncode != code or missing or wrong or (code and not errors) or (not code and errors):
                failures.append(f"{what}: exit {result.returncode}, expected {code}; words missing {missing}, words "
                                f"said that must not be {wrong}: {errors or said[-300:]!r}")
    said = " ".join(__doc__.split()).lower()
    missing = [words for words in ("what a list cannot say, what the reading cannot tell", "the entries of a row are "
                                   "merged", "held by its name, never by its reason or its site", "is a count: a case "
                                   "disabled while another is enabled again holds", "exits 0 inside a case after a "
                                   "line it printed", "the passed line's count", "prints no rule",
                                   "printed anywhere in the output for a start",
                                   "the form the matrix keeps") if words not in said]
    if missing:
        failures.append(f"the doc does not say what a list cannot say, what the reading cannot tell: {missing}")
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
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--workflow")
    source.add_argument("--single-row", metavar="DIR", help="directory of GoogleTest XML reports for a single suite")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    if not (args.junit and args.row and args.list and (args.workflow or args.single_row)):
        parser.error("--junit, --row, --list and either --workflow or --single-row are needed")
    return run(args)


if __name__ == "__main__":
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # not there under -I, as the self-test runs it
    from bounded import bounded
    sys.exit(bounded(main, 300))
