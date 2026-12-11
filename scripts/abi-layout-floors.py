#!/usr/bin/env python3
"""Measure the floors of qb's layout oracle (`qb-core-test-unit-abi-layout-modes`, Huly QB-1284) on the current tree.

The oracle's floors are MEASURES, never figures typed by hand: the records of the project namespaces the compare reaches
in every mode, keyed by the C++ standard AND by whether SSL and compression are built (a feature's records are the
ones a floor must keep from vanishing unseen); and the template bodies the census lays out, keyed by the standard. This
command configures qb in each of the eight configurations -- QB_CXX_STANDARD 20 or 23, QB_WITH_SSL ON or OFF,
QB_WITH_COMPRESSION ON or OFF, the features REQUIRED (a configuration that cannot have what it asks fails, never
measures another) --, reads the entry each registers (`ctest --show-only=json-v1`: its compiler, flags, exclusions and
instantiation header, as the build runs it), runs it with its floors lowered to 1, reads what it printed, and prints
`tests/core/unit/build-contracts/abi-layout/floors.txt` -- the block to paste, nothing to retype. It checks that the
bodies of one standard are the same in its four configurations (the body floor is keyed by the standard only); if they
are not, it says which and fails.

    python3 scripts/abi-layout-floors.py --work <empty directory> [--jobs N] [-- <more cmake -D...>]

The configurations are configured, never built: the oracle compiles the headers itself. It takes the cmake, the
generator and the compiler of the environment (CMAKE_GENERATOR, CC/CXX), as a configure would; anything a configure of
this host needs (an OpenSSL root, a system GoogleTest) goes after `--`. Wall time, measured on a 14-core Apple M4 Pro
Mac: 781 s for the eight with other work on the host (load 5 to 33), 34 to 73 s a configuration when it ran alone (a
configure, then the entry at seven compilers at once).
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
OK_RE = re.compile(r"OK -- \d+ records compared in \d+ modes, (\d+) of a project namespace \(floor \d+\), "
                   r"(\d+) bodies of the tree's templates laid out")
VERSION_RE = re.compile(r"^check-abi-layout-modes: \S+ \((.*)\), \d+ flag\(s\)", re.M)
FLOOR_OPTIONS = ("--floor", "--body-floor", "--floors")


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
                yield std, ssl, compression


def asked(std: str, ssl: str, compression: str) -> str:
    """The configuration asked of the configure, spelled as the compiler's key is: what the key must come out as."""
    return "c++%s ssl=%s compression=%s" % (std, ssl, compression)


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
        out.append(arg)
    cut = out.index("--") if "--" in out else len(out)
    return out[:cut] + ["--floor", "1", "--body-floor", "1"] + out[cut:]


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description="Measure the floors of qb's layout oracle in its eight configurations")
    ap.add_argument("--work", required=True, help="an empty directory: one build tree per configuration")
    ap.add_argument("--source", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                    help="qb's source tree (default: this script's)")
    ap.add_argument("--jobs", type=int, default=0, help="the entry's compilers at once (default: its own)")
    ap.add_argument("--wait-ctest", action="store_true",
                    help="on a shared host: before each entry, wait while another ctest runs (`pgrep -x ctest`)")
    ap.add_argument("cmake_args", nargs="*", help="more configure arguments, after --")
    args = ap.parse_args(argv)
    os.makedirs(args.work, exist_ok=True)
    rows, bodies, version, start = {}, {}, None, time.monotonic()
    o = oracle(args.source)
    for std, ssl, compression in configurations():
        k = asked(std, ssl, compression)
        build = os.path.join(args.work, "cxx%s-ssl%s-compression%s" % (std, ssl.lower(), compression.lower()))
        configure = ["cmake", "-S", args.source, "-B", build, "-DCMAKE_BUILD_TYPE=Release",
                     "-DQB_CXX_STANDARD=" + std, "-DQB_WITH_SSL=" + ssl, "-DQB_WITH_COMPRESSION=" + compression,
                     "-DQB_WITH_QUIC=" + ("AUTO" if ssl == "ON" else "OFF"), "-DQB_REQUIRE_FEATURES=ON",
                     "-DQB_BUILD_TESTS=ON", "-DQB_BUILD_EXAMPLES=OFF", "-DQB_BUILD_BENCHMARKS=OFF", "-DQB_INSTALL=OFF",
                     *args.cmake_args]
        t0 = time.monotonic()
        proc = subprocess.run(configure, capture_output=True, text=True)
        if proc.returncode != 0:
            sys.stderr.write(proc.stdout[-4000:] + proc.stderr[-4000:])
            raise SystemExit("%s: the configure failed (exit %d): %s" % (k, proc.returncode, shlex.join(configure)))
        command = unfloored(registered(build))
        # the row's key is the compiler's word, read as the entry reads it: never the configure's arguments
        compiler = command[command.index("--compiler") + 1]
        flags = o.read_flags_file(command[command.index("--flags-file") + 1])
        said = o.floors_key(compiler, o.split_architectures(flags)[0])
        if said != k:
            raise SystemExit("%s: the compiler says `%s` with this configuration's flags: a configuration that is not "
                             "the one asked measures another row" % (k, said))
        if args.jobs:
            i = command.index("--jobs") if "--jobs" in command else -1
            if i >= 0:
                command[i + 1] = str(args.jobs)
        while args.wait_ctest and subprocess.run(["pgrep", "-x", "ctest"], capture_output=True).returncode == 0:
            time.sleep(2)
        run = subprocess.run(command, capture_output=True, text=True, cwd=build)
        m = OK_RE.search(run.stdout)
        if run.returncode != 0 or not m:
            sys.stderr.write(run.stdout[-6000:] + run.stderr[-2000:])
            raise SystemExit("%s: the entry did not pass with its floors at 1 (exit %d): no measure" % (k, run.returncode))
        v = VERSION_RE.search(run.stdout)
        version = version or (v.group(1) if v else "?")
        rows[k] = int(m.group(1))
        bodies.setdefault(std, {})[k] = int(m.group(2))
        sys.stderr.write("%s: %d records, %d bodies laid out (%.0f s)\n" % (k, rows[k], int(m.group(2)),
                                                                          time.monotonic() - t0))
    wrong = ["c++%s: %s" % (std, ", ".join("%s %d" % (k, n) for k, n in sorted(b.items())))
             for std, b in bodies.items() if len(set(b.values())) != 1]
    if wrong:
        raise SystemExit("the bodies laid out move with the features (the body floor is keyed by the standard only): "
                         + "; ".join(wrong))
    print("# The floors of qb-core-test-unit-abi-layout-modes (Huly QB-1284), MEASURED on this tree by")
    print("# `python3 scripts/abi-layout-floors.py --work <dir>`, never typed: paste its output whole.")
    print("# Measured with %s, %.0f s." % (version, time.monotonic() - start))
    print("# records <standard> ssl=<ON|OFF> compression=<ON|OFF> <n>: the records of the project namespaces compared in")
    print("# every mode; bodies <standard> <n>: the template bodies laid out (the same in the standard's four). The key is")
    print("# the compiler's word (check-abi-layout-modes.py's floors_key), never the configure's.")
    for k in (asked(*c) for c in configurations()):
        print("records %s %d" % (k, rows[k]))
    for std in sorted(bodies):
        print("bodies c++%s %d" % (std, next(iter(bodies[std].values()))))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
