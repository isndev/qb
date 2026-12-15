#!/usr/bin/env python3
"""Measure the floors of qb's layout oracle (`qb-core-test-unit-abi-layout-modes`, Huly QB-1284) on the current tree.

The oracle's floors are MEASURES, never figures typed by hand: the records of the project namespaces the compare reaches
in every mode and the template bodies the census lays out, in each configuration, keyed by the facts that move them
-- the standard, SSL, compression, logging, the jthread and the `expected` qb uses (the oracle's `floors_key`, asked of
the compiler and its standard library). This command configures qb in each configuration it can make -- QB_CXX_STANDARD
20 or 23, QB_WITH_SSL, QB_WITH_COMPRESSION and QB_WITH_LOGGING ON or OFF: sixteen, the features REQUIRED (a
configuration that cannot have what it asks fails, never measures another); the jthread and the `expected` are the
standard library's word, read, not asked --, reads the entry each registers (`ctest --show-only=json-v1`: its
compiler, flags, exclusions and instantiation header, as the build runs it), runs it with its floors lowered to 1,
reads what it printed, and prints `tests/core/unit/build-contracts/abi-layout/floors.txt` whole: the `# tree` line of
the tree measured (the oracle's tree_digest of the entry's trees and instantiation header), then one row a configuration
keyed by the oracle's own function on the entry's own compiler and flags -- the file to commit, nothing to retype. A
configuration whose compiler names another standard, SSL, compression or logging than the one
asked is refused. A line of the entry's default-arguments list that ends with facts of the key is judged where they
hold: one no configuration measured judges fails the measure, named after the rows -- it holds nothing.

    python3 scripts/abi-layout-floors.py --work <an empty directory> [--jobs N] [-- <more cmake -D...>]
    python3 scripts/abi-layout-floors.py --compare <committed floors.txt> <its output>
    python3 scripts/abi-layout-floors.py --self-test

`--compare` holds the committed file to a measure, row by row: a figure that differs, a row missing and a committed row
of a key the measure does not make fail it, each said -- a floor nobody measures holds nothing, so the file holds the
rows the cmake workflow's job makes and no other --; a measure of fewer rows than the configurations this command makes
is refused; comments are comments. A red comparison prints the file to commit -- the measured file itself -- between
two marker lines (the cmake workflow's abi-layout-floors job runs both, and keeps that same file as its artifact).
A change that adds or removes a record of the tree moves every row: it re-measures, and a merge re-measures on
its own tree.

The configurations are configured, never built: the oracle compiles the headers itself. It takes the cmake, the
generator and the compiler of the environment (CMAKE_GENERATOR, CC/CXX), as a configure would; anything a configure of
this host needs (an OpenSSL root, a system GoogleTest) goes after `--`. `--work` must be empty or absent: a cache left
there would keep a compiler and options this command does not set. Measured: 1017 s for the sixteen on a 14-core
Apple M4 Pro Mac (other work on the host), 1811 s on a GitHub-hosted ubuntu runner -- a configure, then the entry at
the compilers the host has, each configuration.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
import re
import shlex
import subprocess
import sys
import time

ENTRY = "qb-core-test-unit-abi-layout-modes"
FLOORS = "tests/core/unit/build-contracts/abi-layout/floors.txt"
OK_RE = re.compile(r"OK -- \d+ records compared in \d+ modes, (\d+) of a project namespace \(floor \d+[^)]*\), "
                   r"(\d+) bodies of the tree's templates laid out")
VERSION_RE = re.compile(r"^check-abi-layout-modes: \S+ \((.*)\), \d+ flag\(s\)", re.M)
# The entry's word on the lines of its default-arguments list it did not judge, each with the facts that kept it out
UNJUDGED_RE = re.compile(r"^  default arguments: .*?; (?:\d+ line\(s\) not judged in this configuration, `[^`]*`, "
                         r"their facts not its own: (?P<lines>.*)|every line judged here)$", re.M)
UNJUDGED_ITEM_RE = re.compile(r"line (\d+) \(([^)]*)\)")


def unjudged(stdout: str) -> dict[int, str] | None:
    """The lines of the default-arguments list an entry's run did not judge -> {line: the facts that kept it out}; None
    where the run read no list."""
    m = UNJUDGED_RE.search(stdout)
    if not m:
        return None
    return {int(n): facts for n, facts in UNJUDGED_ITEM_RE.findall(m.group("lines") or "")}


def never_judged(runs: list[dict[int, str] | None]) -> dict[int, str]:
    """The lines no run judged: kept out of every configuration measured, each with its facts."""
    read = [r for r in runs if r is not None]
    if not read:
        return {}
    out = dict(read[0])
    for r in read[1:]:
        out = {n: f for n, f in out.items() if n in r}
    return out


def judged_nowhere(runs: list[dict[int, str] | None], listed: str | None, configurations: int) -> list[str]:
    """What the measure says of the lines no run judged: each fails it."""
    return ["%s:%d: judged in none of the %d configurations measured -- its facts `%s` hold in none of them, and a "
            "line no configuration judges holds nothing: correct its facts" % (
                listed or "the default-arguments list", n, configurations, facts)
            for n, facts in sorted(never_judged(runs).items())]
FLOOR_OPTIONS = ("--floor", "--body-floor", "--floors")  # each with its value
FLOOR_FLAGS = ("--require-floors",)  # without one


def oracle(source: str):
    """The oracle script of the tree measured: its floors_key is the one reader of a configuration's key."""
    path = os.path.join(source, "scripts", "check-abi-layout-modes.py")
    spec = importlib.util.spec_from_file_location("check_abi_layout_modes", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def configurations():
    for std in ("20", "23"):
        for ssl in ("ON", "OFF"):
            for compression in ("ON", "OFF"):
                for logging in ("ON", "OFF"):
                    yield std, ssl, compression, logging


def asked(std: str, ssl: str, compression: str, logging: str) -> str:
    """The facts asked of the configure, spelled as the key spells them: what the compiler must name."""
    return "c++%s ssl=%s compression=%s logging=%s" % (std, ssl, compression, logging)


def registered(build: str) -> list[str]:
    out = subprocess.run(["ctest", "--test-dir", build, "--show-only=json-v1", "-R", "^%s$" % ENTRY],
                         capture_output=True, text=True, check=True).stdout
    tests = json.loads(out).get("tests", [])
    if len(tests) != 1:
        raise SystemExit("%s: %d entries named %s registered (one expected)" % (build, len(tests), ENTRY))
    return tests[0]["command"]


def tree_of(command: list[str]) -> tuple[str, list[str], str | None]:
    """What the registered command reads, for the digest of the tree measured: its include root, its trees and its
    instantiation header."""
    trees = [command[i + 1] for i, arg in enumerate(command[:-1]) if arg == "--tree"]
    inst = command[command.index("--instantiations") + 1] if "--instantiations" in command else None
    return command[command.index("--include-root") + 1], trees, inst


def unfloored(command: list[str]) -> list[str]:
    """The registered command, its floors out and lowered to 1: the run prints its measures and passes."""
    out, skip = [], False
    for arg in command:
        if skip:
            skip = False
            continue
        if arg in FLOOR_OPTIONS:
            skip = True
            continue
        if arg in FLOOR_FLAGS:
            continue
        out.append(arg)
    cut = out.index("--") if "--" in out else len(out)
    return out[:cut] + ["--floor", "1", "--body-floor", "1"] + out[cut:]


def check_said(k: str, said: str) -> str:
    """The key the compiler names, refused unless it is the configuration asked (its standard, SSL, compression and
    logging; the jthread and the `expected` are the library's word, read)."""
    if not said.startswith(k + " "):
        raise SystemExit("%s: the compiler says `%s` with this configuration's flags: a configuration that is not "
                         "the one asked measures another row" % (k, said))
    return said


def self_test() -> int:
    """The command's own refusals and its compare, on files it writes: no configure, no compile."""
    import contextlib
    import io
    import tempfile
    cases = 0
    wrong = []

    def run(argv):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            try:
                rc = main(argv)
            except SystemExit as exc:
                rc = exc.code if isinstance(exc.code, int) else 1
                out.write(str(exc.code) if not isinstance(exc.code, int) else "")
        return rc, out.getvalue()

    with tempfile.TemporaryDirectory(prefix="abi-layout-floors-self-test-") as d:
        def put(name, text):
            path = os.path.join(d, name)
            with open(path, "w", encoding="utf-8") as f:
                f.write(text)
            return path
        row = "row c++20 ssl=ON compression=ON logging=ON jthread=std expected=qb records %d bodies %d\n"
        other = "row c++23 ssl=ON compression=ON logging=ON jthread=std expected=std records %d bodies %d\n"
        fallback = "row c++20 ssl=ON compression=ON logging=ON jthread=fallback expected=qb records %d bodies %d\n"
        # a measure: a row for each configuration this command makes (each its own key, the figures planted)
        keys = ["%s ssl=%s compression=%s logging=%s jthread=std expected=%s" % (
            "c++" + std, ssl, comp, log, "qb" if std == "20" else "std") for std, ssl, comp, log in configurations()]
        rows16 = "".join("row %s records %d bodies %d\n" % (k, 100 + i, 9) for i, k in enumerate(keys))
        committed = put("committed.txt", "# a comment\n" + rows16)
        measured = put("measured.txt", "# Measured with x.\n" + "".join(reversed(rows16.splitlines(True))))
        nonempty = os.path.join(d, "work")
        os.makedirs(nonempty)
        put("work/left", "")
        for name, argv, want_rc, needles in (
                ("a --work directory that is not empty is refused", ["--work", nonempty], 2,
                 ("is not an empty directory",)),
                ("the committed file equal to the measure, comments and order aside, passes",
                 ["--compare", committed, measured], 0, ("OK -- ", "holds the %d row(s)" % len(keys))),
                ("a figure that differs fails, both said, the file to commit -- the measured file itself -- printed "
                 "between the markers",
                 ["--compare", put("changed.txt", rows16.replace("records 100 ", "records 99 ")), measured], 1,
                 ("committed records 99, bodies 9; measured records 100, bodies 9",
                  MARK_BEGIN + "\n" + open(measured, encoding="utf-8").read().rstrip("\n") + "\n" + MARK_END)),
                ("a committed row of a key the measure does not make is refused, by name",
                 ["--compare", put("other.txt", rows16 + fallback % (5, 1)), measured], 1,
                 ("jthread=fallback expected=qb`: committed (records 5, bodies 1), and no configuration this command "
                  "makes has that key",)),
                ("a measure of fewer rows than the configurations made is no measure",
                 ["--compare", committed, put("half.txt", "".join(rows16.splitlines(True)[:8]))], 1,
                 ("holds 8 row(s), and a measure makes %d" % len(keys),)),
                ("a row measured and not committed fails",
                 ["--compare", put("short.txt", "".join(rows16.splitlines(True)[1:])), measured], 1,
                 ("the committed file has no row",)),
                ("a line that is no row fails", ["--compare", put("bad.txt", "records 1\n"), measured], 1,
                 ("no row: records 1",)),
                ("a second row of one configuration fails",
                 ["--compare", put("twice.txt", rows16 + rows16.splitlines(True)[0]), measured], 1,
                 ("a second row",))):
            cases += 1
            rc, text = run(argv)
            if rc != want_rc or not all(n in text for n in needles):
                wrong.append("%s: exit %s, said %r" % (name, rc, text[-300:]))
        cases += 1
        try:
            check_said("c++20 ssl=ON compression=ON logging=ON", "c++23 ssl=ON compression=ON logging=ON jthread=std "
                                                                 "expected=std")
            wrong.append("a configuration whose compiler names another key is refused: it passed")
        except SystemExit as exc:
            if "measures another row" not in str(exc):
                wrong.append("a configuration whose compiler names another key is refused: %s" % exc)
        cases += 1
        seen = [unjudged("  default arguments: 1 class template(s) ...; 1 line(s) not judged in this configuration, `c++20 "
                         "ssl=OFF`, their facts not its own: line 4 (ssl=ON)\n"),
                unjudged("  default arguments: 1 class template(s) ...; every line judged here\n"),
                unjudged("  default arguments: 1 ...; 2 line(s) not judged in this configuration, `c++23 ssl=ON`, their "
                         "facts not its own: line 4 (c++20), line 9 (jthread=fallback)\n"), unjudged("no list\n")]
        if seen != [{4: "ssl=ON"}, {}, {4: "c++20", 9: "jthread=fallback"}, None]:
            wrong.append("the lines an entry did not judge are read from its words: %r" % seen)
        cases += 1
        if never_judged([seen[0], seen[2]]) != {4: "ssl=ON"} or never_judged(seen) != {} \
                or never_judged([seen[2], None]) != {4: "c++20", 9: "jthread=fallback"}:
            wrong.append("a line judged in none of the configurations is named, one judged in one is not: %r, %r" % (
                never_judged([seen[0], seen[2]]), never_judged(seen)))
        cases += 1
        said = judged_nowhere([seen[0], seen[2], None], "list.txt", 16)
        if said != ["list.txt:4: judged in none of the 16 configurations measured -- its facts `ssl=ON` hold in none "
                    "of them, and a line no configuration judges holds nothing: correct its facts"] \
                or judged_nowhere(seen, "list.txt", 16):
            wrong.append("the measure fails naming a line no configuration judged, and only then: %r" % said)
        cases += 1
        cut = unfloored(["python3", "oracle", "--floors", "f.txt", "--require-floors", "--compiler", "c", "--", "-x"])
        if cut != ["python3", "oracle", "--compiler", "c", "--floor", "1", "--body-floor", "1", "--", "-x"]:
            wrong.append("the registered command's floors come out and go to 1: %r" % cut)
        cases += 1
        read = tree_of(["python3", "oracle", "--include-root", "src", "--tree", "qb", "--tree", "more",
                        "--instantiations", "inst.h", "--exclude", "x"])
        if read != ("src", ["qb", "more"], "inst.h"):
            wrong.append("what the registered command reads, for the tree's digest: %r" % (read,))
    for w in wrong:
        print("abi-layout-floors: self-test: WRONG -- " + w)
    print("abi-layout-floors: self-test: %s -- %d case(s), %d wrong" % ("OK" if not wrong else "FAIL", cases,
                                                                       len(wrong)))
    return 1 if wrong else 0


ROW_RE = re.compile(r"row (?P<key>.+?) records (?P<records>\d+) bodies (?P<bodies>\d+)")


def rows_of(path: str) -> dict[str, tuple[int, int]]:
    rows: dict[str, tuple[int, int]] = {}
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            m = ROW_RE.fullmatch(line)
            if not m:
                raise SystemExit("%s:%d: no row: %s" % (path, n, line))
            if m.group("key") in rows:
                raise SystemExit("%s:%d: a second row for `%s`" % (path, n, m.group("key")))
            rows[m.group("key")] = (int(m.group("records")), int(m.group("bodies")))
    return rows


MARK_BEGIN = "----- 8< ----- floors.txt, as measured here: commit it whole -----"
MARK_END = "----- >8 -----"


def compare(committed: str, measured: str) -> int:
    """The committed file against a measure of its tree: 0 when it holds the measured rows and no other, figure for
    figure, else 1, each difference said and the file to commit -- the measured file itself, which the job also keeps
    as its artifact -- printed between two marker lines. A committed row of a key the measure does not make is
    refused by name: a floor nobody measures holds nothing. A measure of fewer rows than the configurations this
    command makes is no measure."""
    want, got = rows_of(committed), rows_of(measured)
    made = len(list(configurations()))
    if len(got) < made:
        print("abi-layout-floors: FAIL -- %s holds %d row(s), and a measure makes %d (one a configuration): it is no "
              "measure of this tree" % (measured, len(got), made))
        return 1
    wrong = []
    for key in sorted(got):
        if key not in want:
            wrong.append("`%s`: measured here (records %d, bodies %d), and the committed file has no row" % (
                (key,) + got[key]))
        elif want[key] != got[key]:
            wrong.append("`%s`: committed records %d, bodies %d; measured records %d, bodies %d" % (
                (key,) + want[key] + got[key]))
    for key in sorted(k for k in want if k not in got):
        wrong.append("`%s`: committed (records %d, bodies %d), and no configuration this command makes has that key "
                     "-- a floor nobody measures holds nothing: the file holds the measured rows alone" % (
                         (key,) + want[key]))
    if wrong:
        print("abi-layout-floors: FAIL -- %s is not the measure of this tree (%d row(s)):" % (committed, len(wrong)))
        for w in wrong:
            print("  " + w)
        print("  a change that adds or removes a record of the tree moves every row: re-measure, and a merge "
              "re-measures on its own tree")
        with open(measured, encoding="utf-8") as f:
            text = f.read()
        print(MARK_BEGIN)
        print(text.rstrip("\n"))  # the measured file itself: what the job keeps as its artifact
        print(MARK_END)
        return 1
    print("abi-layout-floors: OK -- %s holds the %d row(s) measured here, figure for figure" % (committed, len(got)))
    return 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description="Measure the floors of qb's layout oracle in each configuration")
    ap.add_argument("--work", help="an empty directory (or none yet): one build tree per configuration")
    ap.add_argument("--self-test", action="store_true", help="the command's own refusals and its compare, measuring "
                    "nothing")
    ap.add_argument("--compare", nargs=2, metavar=("COMMITTED", "MEASURED"),
                    help="hold the committed floors file to a measure of its tree, measuring nothing")
    ap.add_argument("--source", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                    help="qb's source tree (default: this script's)")
    ap.add_argument("--jobs", type=int, default=0, help="the entry's compilers at once (default: its own)")
    ap.add_argument("--wait-ctest", action="store_true",
                    help="before each entry, wait while a `ctest` runs on the host (`pgrep -x ctest`)")
    ap.add_argument("cmake_args", nargs="*", help="more configure arguments, after --")
    args = ap.parse_args(argv)
    if args.self_test:
        return self_test()
    if args.compare:
        return compare(*args.compare)
    if not args.work:
        ap.error("--work is required to measure")
    if os.path.exists(args.work) and (not os.path.isdir(args.work) or os.listdir(args.work)):
        ap.error("--work %s is not an empty directory: a build tree left there keeps a compiler and options this "
                 "command does not set" % args.work)
    os.makedirs(args.work, exist_ok=True)
    rows: dict[str, tuple[int, int]] = {}
    trees: set[str] = set()
    version = None
    lists: list[dict[int, str] | None] = []
    listed = None
    o = oracle(args.source)
    for std, ssl, compression, logging in configurations():
        k = asked(std, ssl, compression, logging)
        build = os.path.join(args.work, "cxx%s-ssl%s-compression%s-logging%s" % (std, ssl.lower(), compression.lower(),
                                                                               logging.lower()))
        configure = ["cmake", "-S", args.source, "-B", build, "-DCMAKE_BUILD_TYPE=Release",
                     "-DQB_CXX_STANDARD=" + std, "-DQB_WITH_SSL=" + ssl, "-DQB_WITH_COMPRESSION=" + compression,
                     "-DQB_WITH_LOGGING=" + logging, "-DQB_WITH_QUIC=" + ("AUTO" if ssl == "ON" else "OFF"),
                     "-DQB_REQUIRE_FEATURES=ON", "-DQB_BUILD_TESTS=ON", "-DQB_BUILD_EXAMPLES=OFF",
                     "-DQB_BUILD_BENCHMARKS=OFF", "-DQB_INSTALL=OFF", *args.cmake_args]
        t0 = time.monotonic()
        proc = subprocess.run(configure, capture_output=True, text=True)
        if proc.returncode != 0:
            sys.stderr.write(proc.stdout[-4000:] + proc.stderr[-4000:])
            raise SystemExit("%s: the configure failed (exit %d): %s" % (k, proc.returncode, shlex.join(configure)))
        command = unfloored(registered(build))
        if args.jobs and "--jobs" in command:
            command[command.index("--jobs") + 1] = str(args.jobs)
        # the row's key is the compiler's and its library's word, read as the entry reads it: never the configure's
        compiler = command[command.index("--compiler") + 1]
        flags = o.read_flags_file(command[command.index("--flags-file") + 1])
        trees.add(o.tree_digest(*tree_of(command)))
        said = check_said(k, o.floors_key(compiler, o.split_architectures(flags)[0]))
        while args.wait_ctest and subprocess.run(["pgrep", "-x", "ctest"], capture_output=True).returncode == 0:
            time.sleep(2)
        run = subprocess.run(command, capture_output=True, text=True, cwd=build)
        m = OK_RE.search(run.stdout)
        if run.returncode != 0 or not m:
            sys.stderr.write(run.stdout[-6000:] + run.stderr[-2000:])
            raise SystemExit("%s: the entry did not pass with its floors at 1 (exit %d): no measure"
                             % (said, run.returncode))
        v = VERSION_RE.search(run.stdout)
        version = version or (v.group(1) if v else "?")
        lists.append(unjudged(run.stdout))
        listed = listed or (command[command.index("--default-arguments") + 1]
                            if "--default-arguments" in command else None)
        rows[said] = (int(m.group(1)), int(m.group(2)))
        sys.stderr.write("%s: %d records, %d bodies laid out (%.0f s)\n" % (said, rows[said][0], rows[said][1],
                                                                          time.monotonic() - t0))
    if len(trees) != 1:
        raise SystemExit("the configurations measured read %d trees (%s): one measure is of one tree"
                         % (len(trees), ", ".join(sorted(trees))))
    print("# The floors of qb-core-test-unit-abi-layout-modes (Huly QB-1284), MEASURED by")
    print("# `python3 scripts/abi-layout-floors.py --work <dir>`, never typed: the rows it makes, no other.")
    print("# Measured with %s." % version)
    print("# tree %s -- the digest of the tree measured: every header of the entry's trees and its instantiation"
          % trees.pop())
    print("# header. The entry says when the tree it reads has another: the headers changed since, and a row may have")
    print("# moved -- re-measure, and commit the file this command prints (the cmake workflow's floors job measures")
    print("# every push and fails where a row moved).")
    print("# row <key> records <n> bodies <n>: the records of the project namespaces compared in every mode and the")
    print("# template bodies laid out, in the configuration the key names -- the compiler's and its library's word")
    print("# (check-abi-layout-modes.py's floors_key), never the configure's. A configuration with no row is not checked")
    print("# (it fails where QB_ABI_LAYOUT_REQUIRE_FLOORS is ON). A floor is a lower bound: a sanitizer's build lays out")
    print("# one record more (qb/io/async/listener.h under QB_LISTENER_ASAN) and reads the plain build's row.")
    for key in sorted(rows):
        print("row %s records %d bodies %d" % (key, rows[key][0], rows[key][1]))
    nowhere = judged_nowhere(lists, listed, len(rows))
    for line in nowhere:
        sys.stderr.write("abi-layout-floors: FAIL -- %s\n" % line)
    return 1 if nowhere else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
