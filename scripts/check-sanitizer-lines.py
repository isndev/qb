#!/usr/bin/env python3
"""check-sanitizer-lines.py -- a report of the sanitizers its lane names can only fail a test of the configured tree.

    check-sanitizer-lines.py <build directory> <the lane's list, as QB_SANITIZE spells it>

A sanitizer lane that stopped checking stays green: its suite passes, testing nothing. So the lane reads, before it
builds, the command each unit is compiled with (compile_commands.json), every command of the build graph (`ninja -t
commands`, which prints them and runs none), the tests CTest would run (`ctest --show-only`), and what the sanitizers'
runtime is told.

Of EVERY compile and link line it requires:

  * each check of the lane's list named by a `-fsanitize=` of the line -- clang 21 took `vptr` out of `undefined`, so a
    list that only spells the group is not the list;
  * on a compile line, `-fno-sanitize-recover=all`, in these words: without it UBSan prints its report, the program goes
    on, exits 0, and the test passes. `-fno-sanitize-recover=address` beside `undefined` is as good as nothing;
  * no option of the sanitizers' family but those two: `-fno-sanitize=` takes a check, or a member of a group, away from
    the unit; `-fsanitize-ignorelist=` takes sources and types; `-fsanitize-trap=` leaves no report;
    `-fsanitize-recover=` lets a program that reported one end well; `-mllvm` and `-Xclang` reach past the driver (the
    inliner's threshold, which one test unit raises, is the one such option let through);
  * no option that makes defined what a check reports, which then puts no call in the code: `-fwrapv`, `-fwrapv-pointer`
    and `-fno-strict-overflow` for the overflows, `-fmax-type-align=` and `-fpack-struct` for the alignment,
    `-mexecute-only` for the calls through a function pointer. The list was measured, clang 22 on arm64 and x86-64: one
    file with a place for every check, compiled once with each -f and -m option the driver has. `-ftrapv` is not in it:
    beside `signed-integer-overflow` the check's own call stays, every one. Nor is a level of optimization, which drops
    the checks it proves pass and those of code it removes;
  * where the lane names `vptr`, no `-fno-rtti`, beside which clang refuses that check;
  * no option out of this reading's sight, in a file (`@file`, `--config`).

An option a unit needs all the same is a decision: it is written here, by name, never found out later.

Of the build graph: each command that compiles a unit has its object in the database, so that no unit is built on a line
nobody read (EXPORT_COMPILE_COMMANDS off, a custom command). Of the tests: at least one is registered, and none is
passed by CTest whatever its exit code (WILL_FAIL, PASS_REGULAR_EXPRESSION).

Of what the runtime is told -- the `ASAN_OPTIONS`, `UBSAN_OPTIONS`, `TSAN_OPTIONS` and their like in this step's
environment, in a test's, and wherever qb's workflows, presets, CMake files, scripts, sources and tests write one --:
only the settings of HARMLESS. `exitcode=0`, `halt_on_error=0`, `report_bugs=0`, `detect_leaks=0`, a suppression file
each turn a report into a pass, and there are more; so a setting that is not listed is refused, and so is a mention
this reading cannot read to its end, and a program's own `__asan_default_options()` or `__asan_default_suppressions()`.
A comment is no mention.

What it does not see: an attribute in the source (`no_sanitize`), a command that names its compiler otherwise than the
tree does, what a test gives a child of its own in pieces, and what changes clang's command line from outside it
(`CCC_OVERRIDE_OPTIONS`, a configuration file beside the compiler).

A compiler launcher (`ccache clang++ ...`) is read past. The reading carries its controls: this run's own lines, tests
and texts, one thing changed at a time, each of which must be answered as planted, or the run fails.

Exit status: 0 everything as required, 1 something is not, or a control answered otherwise, 2 usage.
"""

from __future__ import annotations

import json
import os
import re
import shlex
import subprocess
import sys
from collections.abc import Callable

HERE = os.path.dirname(os.path.abspath(__file__))
ENDS = "-fno-sanitize-recover=all"
FAMILY = re.compile(r"-f(?:no-)?sanitize|-mllvm|-Xclang")
KNOWN = re.compile(r"-fsanitize=|-fno-sanitize-recover(?:=|$)|-mllvm -inline-threshold=")
DEFINES = re.compile(r"-fwrapv(?:-pointer)?$|-fno-strict-overflow$|-fmax-type-align=|-fpack-struct(?:=|$)"
                     r"|-mexecute-only$")
HIDES = re.compile(r"@(?!rpath|loader_path|executable_path)|--config")  # Apple's linker has @names of its own
SOURCE = re.compile(r"\.(?:c|cc|cpp|cxx|C|m|mm|S)$")
HARMLESS = {"detect_leaks=1", "strict_init_order=1", "check_initialization_order=1", "print_stacktrace=1",
            "second_deadlock_stack=1"}
RUNTIME = re.compile(r"\b[A-Z]+SAN_OPTIONS\b|\b__[a-z]+san_default_(?:options|suppressions)\b")
COMMENT = re.compile(r"\s*(?:#(?!\s*define\b)|//|/?\*(?!.*\*/\s*\S))")  # a line that is one, nothing behind its end
PASSED = {"WILL_FAIL", "PASS_REGULAR_EXPRESSION"}  # the properties by which CTest passes a test that exits otherwise


def split(line: str) -> list[str]:
    try:
        return shlex.split(line)
    except ValueError:  # a custom command's quoting, no compiler's
        return line.split()


def programs(words: list[str]) -> list[str]:
    """What stands before a command's first option: the compiler, and the launcher before it if there is one."""
    n = next((i for i, w in enumerate(words) if w.startswith("-")), len(words))
    return words[:n]


def wrong_with(words: list[str], kind: str, lane: set[str]) -> str:
    """What is wrong with a line, "" for nothing."""
    named = {check for w in words if w.startswith("-fsanitize=") for check in w.split("=", 1)[1].split(",")}
    if not lane <= named:
        return "does not name " + ",".join(sorted(lane - named))
    if kind == "compile" and ENDS not in words:
        return f"does not carry {ENDS}, without which a report ends no program and fails no test"
    # -mllvm and -Xclang with the word they hand on
    options = [f"{w} {after}" if w in ("-mllvm", "-Xclang") else w for w, after in zip(words, words[1:] + [""])]
    stray = [o for o in options if FAMILY.match(o) and not KNOWN.match(o)]
    if stray:
        return "carries " + " ".join(stray)
    defines = [w for w in words if DEFINES.match(w)]
    if defines:
        return "carries " + " ".join(defines) + ", which makes defined what a check of the lane reports"
    hides = [w for w in words if HIDES.match(w)]
    if hides:
        return "has options out of sight, in " + " ".join(hides)
    if "vptr" in lane and "-fno-rtti" in words:
        return "carries -fno-rtti, beside which clang refuses vptr"
    return ""


def judged_lines(lines: list[list[str]], kind: str, lane: set[str]) -> list[str]:
    """The errors of one kind of line."""
    errors = []
    for words in lines:
        why = wrong_with(words, kind, lane)
        if why:
            errors.append(f"a {kind} line {why}: " + " ".join(words))
    return errors or ([] if lines else [f"no {kind} line read: this is not the tree the lane builds"])


def built(words: list[str], build: str) -> str:
    """The file a command writes, "" where it names none."""
    at = words.index("-o") + 1 if "-o" in words else len(words)
    return os.path.normpath(os.path.join(build, words[at])) if at < len(words) else ""


def judged_units(units: list[tuple[str, str]], database: set[str]) -> list[str]:
    """The units of the build graph, (object, command), whose line is not among those read."""
    return ([f"a unit of the build graph is not in the compile database, so nobody read its line: {command}"
             for unit, command in units if unit not in database]
            or ([] if units else ["no unit in the build graph: this is not the tree the lane builds"]))


def settings(text: str) -> list[str]:
    """What is wrong with the settings of one variable."""
    return [s for s in re.split(r"[\s:,]+", text) if s and s not in HARMLESS]


def judged_told(told: list[tuple[str, str]]) -> list[str]:
    """What is wrong with what the runtime is told: (where, one line's text)."""
    errors = []
    for where, line in told:
        if COMMENT.match(line):
            continue
        for m in RUNTIME.finditer(line):
            # NAME=value, NAME: value, "NAME": "value"; the value goes to its quote, to a list's `;` or to a comment.
            value = re.match(r"[\"']?\s*[:=]\s*[\"']?([^\"';#]*)", line[m.end():]) if m.group().isupper() else None
            if value is None or not value.group(1).strip():
                errors.append(f"{where}: {m.group()} in words this reading cannot follow: {line.strip()}")
                continue
            stray = settings(value.group(1))
            if stray:
                errors.append(f"{where}: {m.group()} is told {' '.join(stray)}, no setting known to leave a report a "
                              f"failure: {line.strip()}")
    return errors


def judged_tests(tests: list[dict]) -> list[str]:
    """What is wrong with the tests CTest would run."""
    errors = [] if tests else ["no test is registered: the suite would pass, testing nothing"]
    for test in tests:
        for prop in test.get("properties", []):
            name, value = prop["name"], prop["value"]
            if name in PASSED and value:
                errors.append(f"{test['name']}: CTest passes it whatever its exit code ({name})")
            if name in ("ENVIRONMENT", "ENVIRONMENT_MODIFICATION"):
                errors += judged_told([(f"{test['name']}, {name}", v) for v in value])
    return errors


def texts(top: str) -> list[tuple[str, str]]:
    """(where, line) of each line that names what the runtime reads, in the files that make a run; not this one."""
    out = []
    files = [os.path.join(top, name) for name in ("CMakeLists.txt", "CMakePresets.json")]
    for part in (".github", "cmake", "scripts", "src", "tests"):
        for at, dirs, names in os.walk(os.path.join(top, part)):
            dirs.sort()
            files += [os.path.join(at, name) for name in sorted(names)]
    for path in files:
        if not os.path.isfile(path) or os.path.samefile(path, __file__):
            continue
        with open(path, encoding="utf-8", errors="replace") as fh:
            text = fh.read()
        if RUNTIME.search(text):
            out += [(f"{os.path.relpath(path, top)}:{n}", line) for n, line in enumerate(text.splitlines(), 1)
                    if RUNTIME.search(line)]
    return out


def line_plants(lines: list[list[str]], kind: str, lane: set[str]) -> list[tuple[str, object, bool]]:
    """One thing changed on this run's own lines: (what, the lines, whether they must be refused)."""
    rest, last = lines[:-1], lines[-1]
    one = sorted(lane)[-1]
    named = [w for w in last if w.startswith("-fsanitize=")]

    def less(check: str) -> list[str]:
        return ["-fsanitize=" + ",".join(c for c in w.split("=", 1)[1].split(",") if c != check) if w in named else w
                for w in last]

    refused = [(f"{one} not named", less(one)), ("no sanitizer", [w for w in last if w not in named])]
    if kind == "compile":
        refused += [("nothing that ends a program at a report", [w for w in last if w != ENDS]),
                    ("that for one sanitizer alone", [ENDS.replace("all", "address") if w == ENDS else w
                                                      for w in last])]
    refused += [(option, last + option.split()) for option in (
        "-fno-sanitize=" + one, "-fno-sanitize=alignment", "-fsanitize-ignorelist=ignore.txt",
        "-fsanitize-trap=undefined", "-fsanitize-recover=all", "-mllvm -tsan-instrument-memory-accesses=0",
        "-Xclang -fsanitize-trap=undefined", "-Xclang -disable-llvm-passes", "-fwrapv", "-fwrapv-pointer",
        "-fno-strict-overflow", "-fmax-type-align=1", "-fpack-struct", "-fpack-struct=1", "-mexecute-only",
        "@options.txt", "--config=options.cfg")]
    if "vptr" in lane:
        refused.append(("-fno-rtti", last + ["-fno-rtti"]))
    taken = [("the inliner's threshold", last + ["-mllvm", "-inline-threshold=100000"]),
             ("the same list named twice", last + named), ("-ftrapv", last + ["-ftrapv"]),
             ("a level of optimization", last + ["-O2"]), ("a compiler launcher", ["/usr/bin/ccache"] + last)]
    return ([("no line at all", [], True)] + [(f"one line: {what}", rest + [line], True) for what, line in refused]
            + [(f"one line: {what}", rest + [line], False) for what, line in taken])


def told_plants(told: list[tuple[str, str]]) -> list[tuple[str, object, bool]]:
    """One line more among those this run read."""
    refused = ["  ASAN_OPTIONS: exitcode=0", "  UBSAN_OPTIONS: halt_on_error=0", "  TSAN_OPTIONS: report_bugs=0",
               "  ASAN_OPTIONS: detect_leaks=0", "  UBSAN_OPTIONS: suppressions=all.txt",
               "  ASAN_OPTIONS: detect_leaks=1:strict_init_order=1:exitcode=0", "  LSAN_OPTIONS: 'exitcode=0'",
               "  ASAN_OPTIONS: detect_leaks=1 exitcode=0", '  "environment": { "UBSAN_OPTIONS": "halt_on_error=0" },',
               "  run: ASAN_OPTIONS=exitcode=0 ctest --preset sanitize", "  export TSAN_OPTIONS=$OPTIONS",
               '  echo "ASAN_OPTIONS=${ASAN_OPTIONS}:exitcode=0" >> "${GITHUB_ENV}"', "  ASAN_OPTIONS: >-",
               '  ENVIRONMENT "QB_A=1;UBSAN_OPTIONS=include=options.txt"', "  set(ENV{ASAN_OPTIONS} exitcode=0)",
               'extern "C" const char *__asan_default_options() { return "exitcode=0"; }',
               '/* c */ const char *__ubsan_default_suppressions() { return "all:*"; }',
               '#define QB_OPTIONS "ASAN_OPTIONS=exitcode=0"']
    taken = ["  UBSAN_OPTIONS: print_stacktrace=1", "  ASAN_OPTIONS: check_initialization_order=1:detect_leaks=1 # why",
             '  "ASAN_OPTIONS": "detect_leaks=1",', '  ENVIRONMENT "ASAN_OPTIONS=detect_leaks=1;QB_A=1"',
             "  # ASAN_OPTIONS: exitcode=0 would pass every test", " * ASAN_OPTIONS=exitcode=0"]
    return [(f"one line more: {line.strip()}", told + [("planted", line)], fails)
            for lines, fails in ((refused, True), (taken, False)) for line in lines]


def test_plants(tests: list[dict]) -> list[tuple[str, object, bool]]:
    """One property more on the last test CTest would run."""
    def given(name: str, value: object) -> list[dict]:
        last = dict(tests[-1])
        last["properties"] = last.get("properties", []) + [{"name": name, "value": value}]
        return tests[:-1] + [last]

    return [("no test", [], True),
            ("a test's ASAN_OPTIONS=exitcode=0", given("ENVIRONMENT", ["QB_A=1", "ASAN_OPTIONS=exitcode=0"]), True),
            ("the same, by a modification",
             given("ENVIRONMENT_MODIFICATION", ["ASAN_OPTIONS=string_append::exitcode=0"]), True),
            ("a test CTest passes when it fails", given("WILL_FAIL", True), True),
            ("a test CTest passes by its words", given("PASS_REGULAR_EXPRESSION", ["done"]), True),
            ("a test's print_stacktrace=1", given("ENVIRONMENT", ["UBSAN_OPTIONS=print_stacktrace=1"]), False),
            ("a test's own variable", given("ENVIRONMENT", ["QB_A=exitcode=0"]), False),
            ("a test that is not to fail", given("WILL_FAIL", False), False)]


def held(what: str, real: list, judge: Callable, plants: Callable, say: Callable) -> bool:
    """Whether `real` is as required and each plant on it is answered as planted; says which is not."""
    errors = judge(real)
    for error in errors[:5]:
        say(f"::error::{error[:700]}")
    if len(errors) > 5:
        say(f"::error::and {len(errors) - 5} more of the {what}")
    if errors:
        return False
    wrong = [f"{label} ({'did not land' if planted == real else 'refused' if judge(planted) else 'let through'})"
             for label, planted, fails in plants(real) if planted == real or bool(judge(planted)) != fails]
    if wrong:
        say(f"::error::{what}: planted on this run's own and not answered as planted: {'; '.join(wrong)}")
        return False
    say(f"{what}: {len(real)}, each as required; {len(plants(real))} plants answered as planted")
    return True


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
    database = {built(words, build) for words in compiles}
    # The compilers: those of the lines, and the tree's own, so that a language with no line at all is seen.
    compilers = {programs(words)[-1] for words in compiles if programs(words)}
    with open(os.path.join(build, "CMakeCache.txt"), encoding="utf-8") as fh:
        compilers |= set(re.findall(r"^CMAKE_[A-Z]+_COMPILER:\w+=(.+)$", fh.read(), re.M))
    # CMake writes a link as `: && <driver> .. && :`: a command of a compiler that compiles no unit.
    graph = subprocess.run(["ninja", "-C", build, "-t", "commands"], check=True, capture_output=True, text=True)
    units, links = [], []
    for line in graph.stdout.splitlines():
        part: list[str] = []
        for word in split(line) + ["&&"]:
            if word != "&&":
                part.append(word)
                continue
            if compilers & set(part):
                if "-c" in part or any(SOURCE.search(w) for w in part if not w.startswith("-")):
                    units.append((built(part, build), " ".join(part)))
                else:
                    links.append(part)
            part = []
    listed = subprocess.run(["ctest", "--test-dir", build, "--show-only=json-v1"], check=True, capture_output=True,
                            text=True)
    tests = json.loads(listed.stdout)["tests"]
    told = [("this step's environment", f"{k}={v}") for k, v in sorted(os.environ.items()) if RUNTIME.fullmatch(k)]
    told += texts(os.path.dirname(HERE))
    print(f"{path}: {len(compiles)} compile lines, {len(links)} link lines; each must name {','.join(sorted(lane))} "
          f"and take nothing back. {len(units)} units in the build graph, {len(tests)} tests, {len(told)} lines on "
          "what the runtime is told")

    kinds = (("compile lines", compiles, lambda x: judged_lines(x, "compile", lane),
              lambda x: line_plants(x, "compile", lane)),
             ("link lines", links, lambda x: judged_lines(x, "link", lane), lambda x: line_plants(x, "link", lane)),
             ("units of the build graph", units, lambda x: judged_units(x, database),
              lambda x: [("a unit more, not in the database", x + [("", "c++ -c more.cpp")], True),
                         ("a unit of the database alone", x[:-1], False)]),
             ("tests", tests, judged_tests, test_plants),
             ("lines on what the runtime is told", told, judged_told, told_plants))
    failed = [what for what, real, judge, plants in kinds if not held(what, real, judge, plants, print)]
    if failed:
        return 1
    # The controls' own: a plant in the place of the run's own, an answer expected the other way, or a plant that
    # changed nothing, is not held.
    for what, real, judge, plants in kinds:
        planted = next(p for _, p, fails in plants(real) if fails)
        if (held(what, planted, judge, lambda _: [], lambda _: None)
                or held(what, real, judge, lambda x: [(n, p, not fails) for n, p, fails in plants(x)], lambda _: None)
                or held(what, real, judge, lambda x: [("nothing changed", x, False)], lambda _: None)):
            print(f"::error::{what}: this script's own answer does not tell a plant from the run's own")
            return 1
    print("the first compile line, verbatim:\n  " + " ".join(compiles[0]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
