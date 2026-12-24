#!/usr/bin/env python3
"""check-sanitizer-gtest-provenance.py -- the GoogleTest a sanitizer lane built is the pinned one, file by file.

    check-sanitizer-gtest-provenance.py <build directory>

A sanitized suite over a GoogleTest that is not instrumented, or is not the one qb pins, reports what is not qb's
(cmake/qbFetchGoogleDeps.cmake). check-sanitizer-lines.py holds that every unit of the tree is instrumented,
GoogleTest's two among them; this holds what those units are. The lane runs it once the tree is built (Ninja), and reads
what the compiler read (`ninja -t deps`):

  * gtest-all.cc and gmock-all.cc were each compiled, once, and from the checkout FetchContent made;
  * every file any unit read from that checkout is, byte for byte, the one the pinned tag holds
    (QB_GOOGLETEST_GIT_TAG). Neither the checkout's HEAD nor `git status` is asked: a commit says nothing of the files
    beside it, and an index can be told to look away;
  * no unit read a GoogleTest or GoogleMock header from anywhere else;
  * and the build is up to date, so that the files are still those that were read.

Its controls are check-sanitizer-selftest.py's.

Exit status: 0 everything as required, 1 something is not, 2 usage, 3 the run did not end.
"""

from __future__ import annotations

import hashlib
import os
import re
import subprocess
import sys

from bounded import bounded
from ninja_build import left_to_build

SOURCES = ("gtest-all.cc", "gmock-all.cc")
HEADER = re.compile(r"/g(?:test|mock)/(?:internal/)?g(?:test|mock)[-\w]*\.h$")


def read_by(build: str) -> dict[str, list[str]]:
    """What each object was compiled from: the files the compiler named, by their real paths."""
    out = subprocess.run(["ninja", "-C", build, "-t", "deps"], check=True, stdout=subprocess.PIPE, text=True).stdout
    units: dict[str, list[str]] = {}
    files: list[str] = []
    for line in out.splitlines():
        if line.startswith("    "):
            files.append(os.path.realpath(os.path.join(build, line[4:])))
        elif line:
            files = units.setdefault(line.split(": #deps ")[0], [])
    return units


def pinned(checkout: str, tag: str) -> dict[str, str]:
    """The files of the tag, path -> blob."""
    env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
    out = subprocess.run(["git", "-C", checkout, "ls-tree", "-r", "-z", f"{tag}^{{commit}}"], check=True, env=env,
                         capture_output=True, text=True).stdout
    return {entry.split("\t", 1)[1]: entry.split("\t", 1)[0].split()[2] for entry in out.split("\0") if entry}


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    build = os.path.abspath(argv[1])
    with open(os.path.join(build, "CMakeCache.txt"), encoding="utf-8") as fh:
        cache = dict(re.findall(r"^(\w+):\w+=(.*)$", fh.read(), re.M))
    tag, checkout = cache.get("QB_GOOGLETEST_GIT_TAG", ""), os.path.realpath(os.path.join(build, "_deps/googletest-src"))
    try:
        tree = pinned(checkout, tag)
    except subprocess.CalledProcessError as why:
        print(f"::error::no pinned GoogleTest to compare with: tag '{tag}', checkout {checkout}: {why.stderr.strip()}")
        return 1
    errors = []
    left = left_to_build(build)
    if left:
        errors.append(f"the tree is not built, so its files are not those the compiler read: left to run is {left}")
    units = read_by(build)
    compared = set()
    for name in SOURCES:
        those = [path for files in units.values() for path in files if os.path.basename(path) == name]
        if len(those) != 1 or not those[0].startswith(checkout + os.sep):
            errors.append(f"{name}: wanted one unit compiled from it, in {checkout}, and there are {those}")
    for unit, files in units.items():
        for path in files:
            if not path.startswith(checkout + os.sep):
                if HEADER.search(path):
                    errors.append(f"{unit}: read {path}, a header of another GoogleTest")
                continue
            if path in compared:
                continue
            compared.add(path)
            name = os.path.relpath(path, checkout)
            with open(path, "rb") as fh:
                data = fh.read()
            if tree.get(name) != hashlib.sha1(b"blob %d\0" % len(data) + data).hexdigest():
                errors.append(f"{name}: {'not the file' if name in tree else 'no file'} of {tag}; {unit} was compiled "
                              "from it")
    for error in errors[:8]:
        print(f"::error::{error[:900]}")
    if errors:
        print(f"::error::{len(errors)} in all")
        return 1
    print(f"GoogleTest is {tag}'s: {len(compared)} files read from {checkout} by {len(units)} units, each the tag's")
    return 0


if __name__ == "__main__":
    sys.exit(bounded(lambda: main(sys.argv), 300))
