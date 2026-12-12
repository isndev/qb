#!/usr/bin/env python3
"""Measure the floors of qb's layout oracle (`qb-core-test-unit-abi-layout-modes`, Huly QB-1284) on the current tree.

The oracle's floors are MEASURES, never figures typed by hand: the records of the project namespaces the compare reaches
in every mode and the template bodies the census lays out, in each configuration, keyed by every fact that moves them
-- the standard, SSL, compression, logging, the jthread and the `expected` qb uses (the oracle's `floors_key`, asked of
the compiler and its standard library). This command configures qb in each configuration it can make -- QB_CXX_STANDARD
20 or 23, QB_WITH_SSL, QB_WITH_COMPRESSION and QB_WITH_LOGGING ON or OFF: sixteen, the features REQUIRED (a
configuration that cannot have what it asks fails, never measures another); the jthread and the `expected` are the
standard library's word, read, not asked --, reads the entry each registers (`ctest --show-only=json-v1`: its
compiler, flags, exclusions and instantiation header, as the build runs it), runs it with its floors lowered to 1,
reads what it printed, and prints `tests/core/unit/build-contracts/abi-layout/floors.txt`: one row a configuration,
keyed by the oracle's own function on the entry's own compiler and flags -- the rows to paste over those of the same
keys, nothing to retype. A configuration whose compiler names another standard, SSL, compression or logging than the one
asked is refused.

    python3 scripts/abi-layout-floors.py --work <an empty directory> [--jobs N] [-- <more cmake -D...>]
    python3 scripts/abi-layout-floors.py --compare <committed floors.txt> <its output>
    python3 scripts/abi-layout-floors.py --self-test

`--compare` holds the committed file to a measure, row by row for the rows the measure MAKES: a figure that differs and
a row missing fail it, each said; a committed row of a key the measure does not make is another platform's (a library
without `__cpp_lib_jthread`, another standard) -- left as it is, and said in one line; comments are comments. A red
comparison prints the file to commit -- the measured rows and the other keys' rows kept -- between two marker lines (the
cmake workflow's abi-layout-floors job runs both, and keeps that file as an artifact). A lot that adds or removes a
record of the tree moves every row: it re-measures, and the composition of lots re-measures on its own tree.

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
        committed = put("committed.txt", "# a comment\n" + row % (10, 3) + other % (9, 2))
        measured = put("measured.txt", "# Measured with x.\n" + other % (9, 2) + row % (10, 3))
        nonempty = os.path.join(d, "work")
        os.makedirs(nonempty)
        put("work/left", "")
        for name, argv, want_rc, needles in (
                ("a --work directory that is not empty is refused", ["--work", nonempty], 2,
                 ("is not an empty directory",)),
                ("the committed file equal to the measure, comments and order aside, passes",
                 ["--compare", committed, measured], 0, ("OK -- ", "holds the 2 row(s)")),
                ("a figure that differs fails, both said, the file to commit printed between the markers",
                 ["--compare", put("changed.txt", row % (11, 3) + other % (9, 2) + fallback % (5, 1)), measured], 1,
                 ("committed records 11, bodies 3; measured records 10, bodies 3",
                  MARK_BEGIN + "\n# Measured with x.\n" + (fallback % (5, 1)) + (row % (10, 3)) + (other % (9, 2))
                  + MARK_END)),
                ("a committed row of a key the measure does not make is another platform's: left, and said",
                 ["--compare", put("other.txt", row % (10, 3) + other % (9, 2) + fallback % (5, 1)), measured], 0,
                 ("1 committed row(s) of a key this measure does not make -- another platform's",
                  "OK -- ", "holds the 2 row(s)")),
                ("a row measured and not committed fails",
                 ["--compare", put("short.txt", row % (10, 3)), measured], 1,
                 ("the committed file has no row",)),
                ("a line that is no row fails", ["--compare", put("bad.txt", "records 1\n"), measured], 1,
                 ("no row: records 1",)),
                ("a second row of one configuration fails",
                 ["--compare", put("twice.txt", row % (10, 3) + row % (10, 3)), measured], 1, ("a second row",))):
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
        cut = unfloored(["python3", "oracle", "--floors", "f.txt", "--require-floors", "--compiler", "c", "--", "-x"])
        if cut != ["python3", "oracle", "--compiler", "c", "--floor", "1", "--body-floor", "1", "--", "-x"]:
            wrong.append("the registered command's floors come out and go to 1: %r" % cut)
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
    """The committed file against a measure of its tree, for the rows the measure makes: 0 when each is the same, else
    1, each difference said and the file to commit printed between two marker lines. A committed row of a key the
    measure does not make is another platform's: left, said in one line."""
    want, got = rows_of(committed), rows_of(measured)
    wrong = []
    for key in sorted(got):
        if key not in want:
            wrong.append("`%s`: measured here (records %d, bodies %d), and the committed file has no row" % (
                (key,) + got[key]))
        elif want[key] != got[key]:
            wrong.append("`%s`: committed records %d, bodies %d; measured records %d, bodies %d" % (
                (key,) + want[key] + got[key]))
    others = sorted(k for k in want if k not in got)
    if others:
        print("abi-layout-floors: %d committed row(s) of a key this measure does not make -- another platform's, left "
              "as they are: %s" % (len(others), "; ".join("`%s`" % k for k in others)))
    if wrong:
        print("abi-layout-floors: FAIL -- %s is not the measure of this tree (%d row(s)):" % (committed, len(wrong)))
        for w in wrong:
            print("  " + w)
        print("  a lot that adds or removes a record of the tree moves every row: re-measure, and the composition of "
              "lots re-measures on its own tree")
        with open(measured, encoding="utf-8") as f:
            head = [line.rstrip("\n") for line in f if line.startswith("#")]
        merged = {**{k: want[k] for k in others}, **got}
        print(MARK_BEGIN)
        for line in head:
            print(line)
        for key in sorted(merged):
            print("row %s records %d bodies %d" % ((key,) + merged[key]))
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
    version = None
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
        rows[said] = (int(m.group(1)), int(m.group(2)))
        sys.stderr.write("%s: %d records, %d bodies laid out (%.0f s)\n" % (said, rows[said][0], rows[said][1],
                                                                          time.monotonic() - t0))
    print("# The floors of qb-core-test-unit-abi-layout-modes (Huly QB-1284), MEASURED on this tree by")
    print("# `python3 scripts/abi-layout-floors.py --work <dir>`, never typed: its rows replace those of the same keys.")
    print("# Measured with %s." % version)
    print("# row <key> records <n> bodies <n>: the records of the project namespaces compared in every mode and the")
    print("# template bodies laid out, in the configuration the key names -- the compiler's and its library's word")
    print("# (check-abi-layout-modes.py's floors_key), never the configure's. A configuration with no row is not checked")
    print("# (it fails where QB_ABI_LAYOUT_REQUIRE_FLOORS is ON). A floor is a lower bound: a sanitizer's build lays out")
    print("# one record more (qb/io/async/listener.h under QB_LISTENER_ASAN) and reads the plain build's row.")
    for key in sorted(rows):
        print("row %s records %d bodies %d" % (key, rows[key][0], rows[key][1]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
