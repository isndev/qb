#!/usr/bin/env python3
"""check-sanitizer-lines.py -- every unit of a sanitizer lane's tree was compiled with the lane's checks.

    check-sanitizer-lines.py <build directory> <the lane's list, as QB_SANITIZE spells it>

A sanitizer lane whose units are not instrumented stays green: its suite passes, testing nothing. The lane runs this
once the tree is built (Ninja, clang), and what is judged is what was built: a dry run of Ninja has no compile and no
link left to do, so that the commands of the build graph (`ninja -t compdb`) are those the objects come from.

A command is not read, it is resolved: the compiler itself says what it makes of it (`-###`, which prints the job of
each input and runs none), so that a response file, an option for another architecture, a configuration file, a word
handed on by `-Xclang` and an option taken back further on are what they are for the compiler. The measure is what the
same compiler makes of `-fsanitize=<the lane's list> -fno-sanitize-recover=all` on an empty unit. Of every compile job:

  * it checks all that the measure checks -- clang 21 took `vptr` out of `undefined`, so the list names it;
  * its other words on the sanitizers are the measure's: none to go on after a report (without
    -fno-sanitize-recover=all UBSan prints, the program goes on, exits 0 and the test passes), to trap in place of a
    report, or to leave sources and types out (an ignore list);
  * none of its words makes defined what a check reports, which then puts no call in the code: DEFINES, measured with
    clang 22 on arm64 and x86-64, one file with a place for every check compiled once with each -f and -m option the
    driver has. `-ftrapv` is not in it: beside `signed-integer-overflow` the check's own call stays;
  * none is handed to LLVM (`-mllvm`, `-disable-llvm-passes`) but the inliner's threshold, which one test unit raises;
  * and the object it wrote calls the runtime of `address`, or of `thread`, as every unit compiled so does, tells it
    nothing (`__asan_default_options()`, `__asan_default_suppressions()`), and holds the name of no variable by which it
    is told (`ASAN_OPTIONS`), which it could hand to a child: CTest gives the tests what they run with, and
    check-sanitizer-run.py judges that.

Of every link job: the runtimes the compiler links for the lane's list are among its inputs. The graph also holds
programs no build makes but a test's (a contract that something does not compile): they are judged like the others.

UNREADABLE, and red like the rest, is a command that names a compiler in a way not covered here: with a shell operator
other than `&&`, an expansion, inside another word (`sh -c`), or a compiler that is no clang. A launcher
(`ccache clang++ ..`, `cmake -E env A=1 clang++ ..`) is read past; an assembly file has nothing to check. A tree that
holds none of its objects is refused: its commands say what would be built.

What it does not see: an attribute in the source (`no_sanitize`), and a program no command of the graph compiled.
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
from concurrent.futures import ThreadPoolExecutor

from bounded import bounded
from ninja_build import Unreadable, jobs, left_to_build

DEFINES = re.compile(r"-fwrapv(?:-pointer)?$|-fmax-type-align=|-fpack-struct(?:=|$)|\+execute-only$")
MARK = {"address": "__asan_init", "thread": "__tsan_init"}  # called by every unit compiled with it
TOLD = re.compile(rb"\b[A-Z]{1,3}SAN_OPTIONS\b")
TELLS = re.compile(r" [A-TWX] _*([a-z]+san_default_(?:options|suppressions))$", re.M)


def resolved(words: list[str], where: str) -> list[list[str]]:
    """The jobs the compiler makes of a command."""
    done = subprocess.run([*words, "-###"], cwd=where, capture_output=True, text=True, errors="replace")
    said = [shlex.split(line) for line in done.stderr.splitlines() if line.startswith(' "')]
    if done.returncode or not said or "clang version " not in done.stderr:
        raise Unreadable(f"the compiler does not say what it makes of it (exit {done.returncode}): "
                         + (done.stderr.strip().splitlines() or ["nothing"])[0])
    return said


def checks(job: list[str]) -> set[str]:
    return {name for word in job if word.startswith("-fsanitize=") for name in word.split("=", 1)[1].split(",")}


def others(job: list[str]) -> set[str]:
    """A job's words on the sanitizers but the checks, and how their calls are merged, which changes no verdict. What
    an option is given is no word on them: `-fdebug-prefix-map=build/sanitize=.`."""
    return {w for w in job if "sanitize" in w.split("=", 1)[0] and w.startswith("-f")
            and not w.startswith(("-fsanitize=", "-fsanitize-merge=", "-fno-sanitize-merge="))}


def runtimes(job: list[str]) -> set[str]:
    return {os.path.basename(word) for word in job if "clang_rt." in word}


def wrong_with(job: list[str], measure: list[str]) -> str:
    """What is wrong with one compile job, "" for nothing."""
    if checks(measure) - checks(job):
        return "does not check " + ",".join(sorted(checks(measure) - checks(job)))
    if others(job) - others(measure):
        return "carries " + " ".join(sorted(others(job) - others(measure)))
    if others(measure) - others(job):
        return "does not carry " + " ".join(sorted(others(measure) - others(job)))
    defines = [w for w in job if DEFINES.search(w) and w not in measure]
    if defines:
        return "carries " + " ".join(defines) + ", which makes defined what a check of the lane reports"
    handed = [after for w, after in zip(job, job[1:]) if w == "-mllvm" and not after.startswith("-inline-threshold=")]
    handed += [w for w in job if w == "-disable-llvm-passes"]
    return "hands LLVM " + " ".join(handed) if handed else ""


def read_object(path: str, mark: str) -> str:
    """What is wrong with an object that was written, "" for nothing."""
    symbols = subprocess.run(["nm", path], capture_output=True, text=True, errors="replace")
    if symbols.returncode:
        return "nm does not read its object: " + symbols.stderr.strip()
    if not re.search(rf" U _*{mark.lstrip('_')}$", symbols.stdout, re.M):
        return f"its object does not call {mark}()"
    tells = TELLS.search(symbols.stdout)
    if tells:
        return f"defines __{tells.group(1)}(), by which a program tells the runtime what to let pass"
    with open(path, "rb") as fh:
        told = TOLD.search(fh.read())
    return (f"its object holds the name {told.group().decode()}: what the runtime is told is CTest's to give "
            "(ENVIRONMENT), where check-sanitizer-run.py reads it" if told else "")


def main(argv: list[str]) -> int:
    lane = argv[2] if len(argv) == 3 else ""
    if not lane:
        print(__doc__, file=sys.stderr)
        return 2
    build = os.path.abspath(argv[1])

    def ninja(*words: str) -> str:
        return subprocess.run(["ninja", "-C", build, *words], check=True, stdout=subprocess.PIPE, text=True).stdout

    errors = []
    left = left_to_build(build)
    if left:
        errors.append(f"the tree is not built, so its commands are not those of its objects: left to run is {left}")
    graph = ninja("-t", "compdb")
    edges = json.loads(graph[graph.index("["):])
    writes = {edge["output"] for edge in edges}
    compiles, links = [], []  # (what the edge writes, a command)
    for edge in edges:
        try:
            for words in jobs(edge["command"]):
                (compiles if "-c" in words else links).append((edge["output"], words, edge["directory"]))
        except Unreadable as why:
            errors.append(f"{edge['output']}: UNREADABLE, {why}: {edge['command']}")
    if not compiles or not links:
        errors.append(f"{len(compiles)} compiles and {len(links)} links in the build graph: this is not the tree the "
                      "lane builds")

    asked = [f"-fsanitize={lane}", "-fno-sanitize-recover=all"]
    empty = os.path.join(build, "CMakeFiles", "qb-sanitizer-measure.cpp")
    with open(empty, "w", encoding="utf-8"):
        pass
    measures: dict[tuple, list[str]] = {}

    def measure(compiler: str, *more: str) -> list[str]:
        """What a compiler makes of the lane's list: its one compile job, or, given an object, its link."""
        key = (compiler, *more)
        if key not in measures:
            measures[key] = resolved([compiler, *asked, *(more or ("-c", empty))], build)[-1]
        return measures[key]

    written = next((o for o, _, where in compiles if os.path.isfile(os.path.join(where, o))), "")
    if compiles and not written:
        errors.append(f"none of the objects of {len(compiles)} compiles is there: nothing was built")
    marks = [MARK[name] for name in lane.split(",") if name in MARK]
    counted = {"compile": 0, "assembly": 0, "link": 0, "object": 0}
    print(f"the lane's list, as {compiles[0][1][0] if compiles else 'no compiler'} resolves it: "
          + (",".join(sorted(checks(measure(compiles[0][1][0])))) if compiles else ""))

    def judged(entry: tuple[str, list[str], str]) -> list[tuple[str, str]]:
        """(kind, what is wrong or "") for each job of one command, and for the object it wrote."""
        output, words, where = entry
        out = []
        if "-c" not in words:  # a link may be made of what no build made, a test's: any object stands for it
            words = [os.path.join(build, written) if w in writes else w for w in words]
            words += ["-o", empty + ".out"]  # -### or not, the driver removes the archive an --emit-static-lib is to write
        for job in resolved(words, where):
            if job[1:2] == ["-cc1as"] or ("-x", "assembler-with-cpp") in zip(job, job[1:]):
                out.append(("assembly", ""))
            elif job[1:2] == ["-cc1"]:
                out.append(("compile", wrong_with(job, measure(words[0]))))
            elif re.search(r"(?:^|/)(?:ld|ld64|ld\.\w+|lld|ld64\.lld)$", job[0]):
                shared = [w for w in words if w in ("-shared", "-dynamiclib", "-bundle")][:1]
                lacks = runtimes(measure(words[0], os.path.join(build, written), *shared)) - runtimes(job)
                out.append(("link", "does not link " + ",".join(sorted(lacks)) if lacks else ""))
        path = os.path.join(where, output)
        if ("compile", "") in out and "-c" in words and os.path.isfile(path):
            out += [("object", read_object(path, mark)) for mark in marks]
        return out or [("compile", "UNREADABLE, it has no job this script knows")]

    def answer(entry: tuple[str, list[str], str]) -> list[tuple[str, str]]:
        try:
            return judged(entry)
        except Unreadable as why:
            return [("command", f"UNREADABLE, {why}")]

    with ThreadPoolExecutor(os.cpu_count() or 4) as pool:
        for entry, answers in zip(compiles + links, pool.map(answer, compiles + links)):
            for kind, wrong in answers:
                counted[kind] = counted.get(kind, 0) + 1
                if wrong:
                    errors.append(f"{entry[0]}: {wrong}: {shlex.join(entry[1])}")
    for error in errors[:8]:
        print(f"::error::{error[:900]}")
    if errors:
        print(f"::error::{len(errors)} in all")
        return 1
    print(f"{counted['compile']} compile jobs, {counted['object']} objects, {counted['link']} links, each with the "
          f"checks of {lane}; {counted['assembly']} assembly files, nothing to check")
    return 0


if __name__ == "__main__":
    sys.exit(bounded(lambda: main(sys.argv), 600))
