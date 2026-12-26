#!/usr/bin/env python3
"""check-sanitizer-run.py -- a sanitizer lane's tests ran, and a report could only fail them.

    check-sanitizer-run.py <build directory> <CTest's result file> <the fewest tests that ran> <report>[,<report>..]
                           [<option of the lane's ctest that selects tests>...]

A sanitizer lane is green when no test failed, so it is green when no test ran, and when the runtime was told to let a
report pass. The lane runs this behind its tests, over the result file its own ctest wrote (`--output-junit`), and reads
no workflow, preset or source: what counts is the run.

Of the run:
  * the result file is there, was written after the last build, and holds every test the tree registers (`ctest
    --show-only`) and no other: neither a listing (`ctest -N`) nor a selection is the run. No two have one name: the
    file tells them apart by nothing else. A lane that runs a part of the tree on purpose, in another environment, gives
    the options that select it (`-L`, `-LE`, `-R`, `-E`) here too: the tests are then those ctest lists with them, and a
    run made with others is refused;
  * no test is disabled, none failed, and as many ran, skipped ones aside, as the third argument says at least;
  * no test printed a sanitizer's report in the output CTest kept, one it took as a pass or as a skip included.

Of the reports: for each one named, the test qb-core-test-unit-sanitizer-report-<report> ran in that run. It starts a
program that breaks the rule, in the environment ctest was given, and says how the program ended. Wanted is: by a
SIGNAL. CTest fails a test that ends so whatever its properties are, where an exit code can be told to pass
(`exitcode=0`, WILL_FAIL) or to skip (SKIP_RETURN_CODE, SKIP_REGULAR_EXPRESSION). So the lane gives each runtime
`abort_on_error=1`, and, by naming here a report its runtime makes only when it is told to (`leak`, `init-order`,
`strict-init-order`), holds the settings that ask for it.

Of the tests that do not run in that environment: one with variables of its own for a sanitizer's runtime (ENVIRONMENT,
ENVIRONMENT_MODIFICATION) is held by the same programs, started here with what CTest would give it: a report has to end
them, and by a signal too where the test has a property that reads an exit code or a text (JUDGED). One whose
command, or a script its command names (.cmake, .sh, .py, from the directory the test runs in), writes such a variable
is UNREADABLE: this script follows no script, so the variable is ENVIRONMENT's to give. A comment that names one is no
matter; a line that begins with `#` is one.

What it does not see: a report the lane's own ctest turned into a pass by trying again (`--repeat until-pass`), and what
a script starts by another script. A step taken out of the workflow is not seen by the steps left in it: this one gone,
the lane has CTest's exit code alone.
Its controls are check-sanitizer-selftest.py's.

Exit status: 0 everything as required, 1 something is not, 2 usage, 3 the run did not end.
"""

from __future__ import annotations

import json
import os
import re
import shlex
import subprocess
import sys
import xml.etree.ElementTree as ET
from collections import Counter

from bounded import bounded

TEST = "qb-core-test-unit-sanitizer-report-"
JUDGED = {"WILL_FAIL", "SKIP_RETURN_CODE", "SKIP_REGULAR_EXPRESSION", "PASS_REGULAR_EXPRESSION"}
RUNTIME = re.compile(r"\b[A-Z]+SAN_OPTIONS\b")
REPORT = re.compile(r"\b(?:runtime error|(?:HWAddress|Address|Leak|Thread|Memory|UndefinedBehavior|DataFlow)Sanitizer):[^\r\n]*")


class Unreadable(Exception):
    pass


def environment(test: dict) -> dict[str, str]:
    """The sanitizers' variables a test gives itself, with the values its program finds."""
    properties = {p["name"]: p["value"] for p in test.get("properties", [])}
    found: dict[str, str] = {}
    for entry in properties.get("ENVIRONMENT", []):
        name, _, value = entry.partition("=")
        if RUNTIME.fullmatch(name):
            found[name] = value
    given = dict(found)
    for entry in properties.get("ENVIRONMENT_MODIFICATION", []):  # NAME=operation:value, onto the above
        name, _, rest = entry.partition("=")
        if not RUNTIME.fullmatch(name):
            continue
        operation, _, value = rest.partition(":")  # with no colon CTest itself fails the test
        now = found.get(name, os.environ.get(name, ""))
        if operation == "set":
            found[name] = value
        elif operation == "unset":
            found[name] = ""
        elif operation == "reset":  # to what ENVIRONMENT gives, or this run's own where it gives none
            found.pop(name, None)
            found.update({name: given[name]} if name in given else {})
        elif operation == "string_append":
            found[name] = now + value
        elif operation == "string_prepend":
            found[name] = value + now
        else:
            raise Unreadable(f"the operation of ENVIRONMENT_MODIFICATION {entry}")
    return found


def written(test: dict, build: str) -> None:
    """Refuses a test whose command, or a script it names, writes a sanitizer's variable."""
    where = next((p["value"] for p in test.get("properties", []) if p["name"] == "WORKING_DIRECTORY"), build)
    for word in test.get("command", []):
        if RUNTIME.search(word):
            raise Unreadable(f"its command names {RUNTIME.search(word).group()}")
        script = os.path.join(where, word)
        if word.endswith((".cmake", ".sh", ".py")) and os.path.isfile(script):
            with open(script, encoding="utf-8", errors="replace") as fh:
                for number, line in enumerate(fh, 1):
                    if RUNTIME.search(line) and not line.lstrip().startswith("#"):
                        raise Unreadable(f"{word}:{number} names {RUNTIME.search(line).group()}")


def judged_run(results: dict[str, str], registered: set[str], fewest: int) -> list[str]:
    """What is wrong with a run: each test's status, against the tests the tree registers."""
    errors = []
    missing, more = sorted(registered - set(results)), sorted(set(results) - registered)
    if missing:
        errors.append(f"{len(missing)} registered tests are not in the result file: {', '.join(missing[:5])}")
    if more:
        errors.append(f"{len(more)} tests of the result file are not registered: {', '.join(more[:5])}")
    for status, what in (("disabled", "disabled"), ("fail", "failed")):
        those = sorted(name for name, was in results.items() if was == status)
        if those:
            errors.append(f"{len(those)} tests {what}: {', '.join(those[:5])}")
    ran = sum(was == "run" for was in results.values())
    if ran < fewest:
        errors.append(f"{ran} tests ran, and the lane runs {fewest} at least")
    return errors


def ended(said: str, signal: bool) -> bool:
    return "reported, and ended the program " + ("by a signal" if signal else "") in said


def main(argv: list[str]) -> int:
    selection = argv[5:]
    if (len(argv) < 5 or not argv[3].isdigit() or not argv[4] or len(selection) % 2
            or not set(selection[::2]) <= {"-L", "-LE", "-R", "-E"}):
        print(__doc__, file=sys.stderr)
        return 2
    build, path, fewest, wanted = argv[1], argv[2], int(argv[3]), argv[4].split(",")
    if not os.path.isfile(path):
        print(f"::error::{path}: no result file: the lane's ctest did not run")
        return 1
    if os.path.getmtime(path) < os.path.getmtime(os.path.join(build, ".ninja_log")):
        print(f"::error::{path}: older than the last build: the result of another run")
        return 1
    results, said, reports = {}, {}, []
    for case in ET.parse(path).getroot().iter("testcase"):
        name = case.get("name", "")
        results[name] = case.get("status", "")
        said[name] = case.findtext("system-out", "")
        told = next(filter(None, (REPORT.search(part.text or "") for part in case
                                  if part.tag in ("system-out", "system-err", "failure", "error"))), None)
        if told:
            reports.append(f"{name}: a sanitizer's report in its output: {told.group()}")
    listed = subprocess.run(["ctest", "--test-dir", build, "--show-only=json-v1", *selection], check=True,
                            stdout=subprocess.PIPE, text=True)
    listing = json.loads(listed.stdout)["tests"]
    tests = {test["name"]: test for test in listing}
    errors = [f"{times} tests are named {name}: the result file does not tell them apart"
              for name, times in Counter(test["name"] for test in listing).items() if times > 1]
    errors += judged_run(results, set(tests), fewest) + reports
    for report in wanted:
        name = TEST + report
        if results.get(name) != "run" or not ended(said.get(name, ""), signal=True):
            errors.append(f"{name}: {results.get(name, 'not there')}; a report has to end the program by a signal, and "
                          f"it said: {' '.join(said.get(name, 'nothing').split())[:300]}")

    held: dict[tuple, list[str]] = {}  # an environment -> the reports that do not end the program there
    for name, test in tests.items():
        try:
            written(test, build)
            own = environment(test)
        except Unreadable as why:
            errors.append(f"{name}: UNREADABLE, {why}: give the variable by ENVIRONMENT")
            continue
        if not own:
            continue
        if name.startswith(TEST):
            errors.append(f"{name}: has an environment of its own, so it says nothing of the lane's")
            continue
        signal = bool(JUDGED & {p["name"] for p in test.get("properties", [])})
        key = (signal, *sorted(own.items()))
        if key not in held:
            said_there = {report: subprocess.run(tests[TEST + report]["command"], env={**os.environ, **own}, text=True,
                                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT, errors="replace").stdout
                          for report in wanted if TEST + report in tests}
            held[key] = [report for report, text in said_there.items() if not ended(text, signal)]
        if held[key]:
            errors.append(f"{name}: with its own {shlex.join('='.join(pair) for pair in key[1:])} a report does not end "
                          f"the program{' by a signal' if signal else ''}: {', '.join(held[key])}")
    for error in errors[:12]:
        print(f"::error::{error[:900]}")
    if errors:
        print(f"::error::{len(errors)} in all")
        return 1
    skipped = sum(was == "notrun" for was in results.values())
    print(f"{len(tests)} {'selected' if selection else 'registered'} / {len(results) - skipped} executed / {skipped} "
          f"skipped, {fewest} at least; ended by a signal: {', '.join(wanted)}; {len(held)} environments of a test's own")
    return 0


if __name__ == "__main__":
    sys.exit(bounded(lambda: main(sys.argv), 600))
