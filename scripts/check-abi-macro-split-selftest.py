#!/usr/bin/env python3
"""check-abi-macro-split-selftest.py -- NEGATIVE CONTROLS for check-abi-macro-split.py.

The guard's own run reads `src`, and `src` is clean: a guard that reads less -- a macro dropped from its list, a rule
that no longer fires, a directory it stopped walking -- prints the same OK. Each case below writes a scratch tree,
plants ONE thing, runs the real guard over it the way CI runs it (a child process, a root named `src`) and requires its
verdict: the exit status, the place of every finding and its words, and that nothing else is found.

  * every rule the guard's head states, each with a planted form it must REFUSE and, beside it, the nearest text it
    must ACCEPT -- the plant and its neighbour differ by the one thing the rule reads: the conditionals that govern
    and every directive that opens one, each build-mode macro by name and the three library prefixes, the governed
    lines, the derived macros to their fixpoint, a line governed on its own, `qb::debug`, an `assert` whose argument
    writes, what no reason answers, each rule that refuses a file whole, each way an annotation is not one;
  * a refusal ANSWERED as the guard prints it -- its comment written where it says, a reason in the placeholder's
    place -- and the second run required clean, the unit pinned;
  * the digest, computed here from the recipe the head states and required equal to the guard's, then every change
    the head says moves it (the annotation stale) and every change it says does not (the unit still pinned);
  * the script's own table over qb's two files it pins: answered, stale, two files at its path, pinned twice;
  * roots, contexts and usage: what is judged, what is only read, the vacuous runs refused (exit 2);
  * the texts beside what the reading looks for, ordinary and not, and what a run tells its reader to do;
  * of every run above, the numbers it closes with -- its findings, its pinned units, their governed lines -- against
    the lines it printed;
  * the script's table again, with rows of this file's own in a copy of the guard;
  * every compiler this host has, asked what it defines otherwise by a build mode's options: each such macro governs;
  * the tree's own run, last: the headers the guard says it scanned under this repository's `src` counted again here
    by another reader -- shown first, over trees with links, to count as the guard does --, and its annotations counted
    again as comments -- the two must agree, so a guard that walks less of the tree fails here on the day it does, and
    no number in this file moves when a header is added.

Each plant is asserted LANDED -- the file is read back, byte for byte -- before the guard is allowed an opinion.

USAGE
-----
    ./scripts/check-abi-macro-split-selftest.py                 # the guard beside this file, this repository's `src`
    ./scripts/check-abi-macro-split-selftest.py --guard PATH    # another copy of it (a mutant, to see this fail)
    ./scripts/check-abi-macro-split-selftest.py --tree DIR      # another root for the last case
    ./scripts/check-abi-macro-split-selftest.py --verbose       # every case, not the MISSED alone

Exit status: 0 every case came out as required, 1 one did not (MISSED), 2 the control could not run, 3 a run of the
guard, or this one, did not end in its limit: the control stops at the first such run, names it, and what it started
ends with it (scripts/bounded.py).
"""

from __future__ import annotations

import argparse
import errno
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile

from bounded import bounded, child

HERE = os.path.dirname(os.path.abspath(__file__))
PROG = os.path.basename(__file__)
GUARD_NAME = "check-abi-macro-split.py"
SUMMARY = "check-abi-macro-split: "
LIMIT = 60  # seconds: the end of any one run of the guard here, of which the longest, over `src`, takes one
# This file's own copies -- never read from the guard: a name the guard drops is a case MISSED here.
BUILD_MODE = ("NDEBUG", "_DEBUG", "DEBUG", "__OPTIMIZE__", "__NO_INLINE__", "__OPTIMIZE_SIZE__", "__SSP__",
              "__SSP_STRONG__", "__FAST_MATH__", "__FINITE_MATH_ONLY__", "__NO_MATH_ERRNO__", "__NO_SIGNED_ZEROS__",
              "__NO_TRAPPING_MATH__", "__RECIPROCAL_MATH__", "__ASSOCIATIVE_MATH__", "__GCC_IEC_559",
              "__GCC_IEC_559_COMPLEX", "__MSVC_RUNTIME_CHECKS", "_ITERATOR_DEBUG_LEVEL", "_CONTAINER_DEBUG_LEVEL",
              "_FORTIFY_SOURCE", "EV_FEATURE_CODE", "EV_FEATURE_DATA", "__ARM_FP_FAST", "_M_FP_FAST", "_M_FP_PRECISE",
              "_M_FP_CONTRACT", "_HAS_ITERATOR_DEBUGGING", "_SECURE_SCL", "__SSP_ALL__", "__SSP_EXPLICIT__",
              "__STDC_IEC_559__", "__STDC_IEC_559_COMPLEX__", "__STDC_IEC_60559_BFP__", "__STDC_IEC_60559_COMPLEX__",
              "__USE_EXTERN_INLINES", "__USE_FORTIFY_LEVEL", "__fortified_attr_access", "__wur", "__glibcxx_assert")
UNDER_PREFIX = ("__glibc_fortify", "__glibc_objsize", "_LIBCPP_HARDENING_MODE", "_LIBCPP_ABI_X", "_GLIBCXX_ASSERTIONS", "_GLIBCXX_DEBUG",
                "_MSVC_STL_HARDENING", "_MSVC_STL_DESTRUCTOR_TOMBSTONES")
NEAR_NAMES = ("NDEBUG_", "XNDEBUG", "ndebug", "NDEBUGGING", "_DEBUG_", "DEBUG_LEVEL", "__OPTIMIZE", "OPTIMIZE__",
              "__OPTIMIZE_SPEED__", "__SSP_ALL", "FAST_MATH", "_FORTIFY", "EV_FEATURES", "EV_FEATURE_API",
              "_M_FP_STRICT", "LIBCPP_HARDENING_MODE", "_LIBCPPX", "_GLIBCXX", "GLIBCXX_ASSERTIONS", "_MSVC_STLX",
              "_MSVC_LANG")
SUFFIXES = (".h", ".hh", ".hpp", ".hxx", ".tpp", ".ipp", ".inl")
TEMPLATES = (".cmakein", ".in", ".cmake")
LEFT_OUT = ("vendor", "modules", "build", "tests", "third_party")
# The options a build mode adds, or a project adds to one: each compiler found here is asked what it defines under each,
# and a macro it defines otherwise than under none is one of the guard's. What the list is bounded by, with the names
# READ for a compiler this file does not start.
MODES = ("-O0", "-O1", "-O2", "-O3", "-Os", "-Oz", "-Og", "-Ofast", "-g", "-O2 -g", "-O3 -DNDEBUG", "-O2 -g -DNDEBUG",
         "-Os -DNDEBUG", "-fno-inline", "-O2 -fno-inline", "-fno-stack-protector", "-fstack-protector",
         "-fstack-protector-strong", "-fstack-protector-all", "-fstack-protector-explicit", "-ffast-math",
         "-O2 -ffast-math", "-ffinite-math-only", "-fno-math-errno", "-fno-signed-zeros", "-fno-trapping-math",
         "-freciprocal-math", "-fassociative-math -fno-signed-zeros -fno-trapping-math", "-funsafe-math-optimizations",
         "-ffp-contract=fast", "-fno-omit-frame-pointer", "-ftrapv", "-fwrapv")
COMPILERS = re.compile(r"(?:clang\+\+|g\+\+|c\+\+)(?:-[0-9]+)?$")
REASON = "a member only a debug check reads: no layout a release build shares"
QUESTION = "<why nothing these lines do changes a layout, a value or a definition used elsewhere>"
WHOLE = "refused whole, not read"
NO_ANSWER = {"returns": "returns a value", "pragma": "is a pragma", "include": "includes a file",
             "line": "is a `#line` or a line marker", "counter": "names `__COUNTER__`",
             "cmake": "holds a template's `#cmakedefine` or `@VAR@`"}

FINDING = re.compile(r"^(?P<path>\S.*?)(?::(?P<line>\d+))?: error: (?P<words>.*)$")
NOTE = re.compile(r"^(?P<path>\S.*?):(?P<line>\d+): note: pinned(?P<script> in the script)? (?P<digest>[0-9a-f]{12}), "
                  r"(?P<governed>\d+) governed line\(s\)")
COUNTED = re.compile(r"^check-abi-macro-split: (\d+) finding\(s\) in ", re.M)
TOTALS = re.compile(r"(?P<headers>\d+) header\(s\) scanned \((?P<roots>.*?)\), (?P<context>no context read|\d+ read "
                    r"as context \(.*?\)); (?P<pinned>\d+) unit\(s\) pinned \((?P<script>\d+) in the script\), "
                    r"(?P<governed>\d+) governed line\(s\); (?P<derived>\d+) derived macro\(s\)(?:: (?P<names>.*))?\.$")
END_WITH = re.compile(r"^\s+to keep it, end line (\d+) with: (// abi-lint: allow [0-9a-f]{12}) ")
REPLACE = re.compile(r"^\s+to keep it, replace the `//` comment that ends line (\d+) with: "
                     r"(// abi-lint: allow [0-9a-f]{12}) ")
class CannotRun(Exception):
    """The control cannot run: exit 2, never a pass and never a MISSED."""


CONTINUED = re.compile(r"^\s+to keep it, remove the `//` comment that a backslash continues from line (\d+) onto line "
                       r"(\d+), then end line \d+ with: (// abi-lint: allow [0-9a-f]{12}) ")


def rec(*lines: str) -> str:
    """A record whose body is `lines`: the first stands on line 3."""
    return "struct S {\n    int a;\n" + "".join(line + "\n" for line in lines) + "};\n"


def fn(*lines: str) -> str:
    """A function whose body is `lines`: the first stands on line 2."""
    return "inline int f(int n, int m) {\n" + "".join(line + "\n" for line in lines) + "    return n + m;\n}\n"


def member(directive: str, close: str = "#endif") -> str:
    """A member under `directive`, which stands on line 3."""
    return rec(directive, "    int dbg;", close)


def under(line: int, *selectors: str, lines: int = 1) -> tuple[int, str]:
    """The refusal of a branch: its place, and its words."""
    return line, "%d line(s) compiled only where %s selects them; no reason is pinned to it" % (
        lines, " / ".join("`%s`" % s for s in selectors))


def own(line: int, *named: str) -> tuple[int, str]:
    """The refusal of a line governed on its own, by what it names."""
    return line, "a line that names %s: it expands, or selects, differently by build mode; no reason is pinned" % (
        ", ".join("`debug` (read as `qb::debug`)" if n == "debug" else "`%s`" % n for n in named))


def writes(line: int) -> tuple[int, str]:
    return line, "a line whose `assert` argument writes (`++`, `--`, an assignment)"


def closed(place: int, line: int, how: str, what: str) -> tuple[int, str]:
    """A line no reason answers: the unit's place, the line that does it, and what it does."""
    return place, "line %d, %s, %s" % (line, how, NO_ANSWER[what])


def whole(words: str) -> tuple[int, tuple[str, str]]:
    """A file refused whole: no line, the rule's words and the refusal's."""
    return 0, (words, WHOLE)


def digest(*lines: str) -> str:
    """The head's recipe: the first 12 hex digits of the SHA-256 of the lines, joined by line feeds."""
    return hashlib.sha256("\n".join(lines).encode("utf-8")).hexdigest()[:12]


def allow(*lines: str, reason: str = REASON) -> str:
    return "// abi-lint: allow %s %s" % (digest(*lines), reason)


class Case:
    """One file of a tree and what the guard must say of it: `expect`, its findings as (line, words) -- line 0 for a
    file refused whole --, none for a file it must accept; `pinned`, the units it must list as answered."""

    def __init__(self, label: str, text: str | bytes, *expect: tuple[int, str], name: str = "",
                 pinned: int = 0) -> None:
        self.label, self.text, self.expect, self.name, self.pinned = label, text, list(expect), name, pinned


class Result:
    def __init__(self, rc: int, out: str) -> None:
        self.rc, self.out = rc, out
        self.findings: list[tuple[str, int, str]] = []
        self.notes: list[tuple[str, int, bool, str, int]] = []
        self.totals: dict[str, str] = {}
        self.last = ""
        for line in out.split("\n"):
            m = FINDING.match(line)
            if m:
                self.findings.append((m.group("path"), int(m.group("line") or 0), m.group("words")))
            m = NOTE.match(line)
            if m:
                self.notes.append((m.group("path"), int(m.group("line")), bool(m.group("script")), m.group("digest"),
                                   int(m.group("governed"))))
            if line.startswith(SUMMARY) and "header(s) scanned" in line:
                self.last = line
                m = TOTALS.search(line)
                self.totals = m.groupdict() if m else {}

    def adds_up(self) -> bool:
        """Whether the numbers a run closes with are those of the lines it printed: its findings', its pinned units' and
        their governed lines'. A run that prints no such numbers -- a usage error, a vacuous one -- prints no
        finding."""
        m = COUNTED.search(self.out)
        if int(m.group(1) if m else 0) != len(self.findings) or (self.rc == 1) != bool(m):
            return False
        return not self.totals or (self.number("pinned") == len(self.notes)
                                   and self.number("governed") == sum(n[4] for n in self.notes))

    def number(self, key: str) -> int:
        return int(self.totals.get(key) or -1)

    def derived(self) -> list[str]:
        return [n for n in (self.totals.get("names") or "").split(", ") if n]

    def brief(self) -> str:
        said = ["%s:%d: %s" % (p, n, w[:70]) if n else "%s: %s" % (p, w[:70]) for p, n, w in self.findings]
        return "exit %d, %d finding(s)%s" % (self.rc, len(said), (": " + " | ".join(said[:4])) if said else (
            "" if self.rc in (0, 1) else ": " + " ".join(self.out.split())[:200]))


class Control:
    def __init__(self, guard: str, work: str, verbose: bool) -> None:
        self.guard, self.work, self.verbose = guard, work, verbose
        self.caught = self.confirmed = self.skipped = 0
        self.missed: list[str] = []
        self.trees = self.runs = 0
        self.miscounted: list[str] = []
        # a copy of the guard in a scratch directory imports what stands beside this one
        self.env = dict(os.environ, PYTHONIOENCODING="utf-8", PYTHONUTF8="1", PYTHONPATH=HERE)

    # ---- the scratch trees and the runs

    def tree(self, files: dict[str, str | bytes]) -> str:
        """A new directory holding `files` (a path under it -> its text, written as bytes, no line end translated);
        each is read back: a plant that did not land ends the control."""
        self.trees += 1
        top = os.path.join(self.work, "t%04d" % self.trees)
        for rel, text in files.items():
            data = text if isinstance(text, bytes) else text.encode("utf-8")
            path = os.path.join(top, *rel.split("/"))
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "wb") as fh:
                fh.write(data)
            with open(path, "rb") as fh:
                if fh.read() != data:
                    raise CannotRun("the plant %s did not land" % rel)
        return top

    def ended(self, command: list[str], top: str, **streams: object) -> subprocess.CompletedProcess:
        """Runs the guard: every run of it goes through here, so none is without a limit. The first that reaches it ends
        the control: a guard whose scan does not end would hold every case after this one as long."""
        return child(command, LIMIT, cwd=top, env=self.env, **streams)

    def run(self, top: str, *args: str) -> Result:
        res = self.ended([sys.executable, self.guard] + list(args or ("src",)), top, capture_output=True)
        got = Result(res.returncode, (res.stdout + res.stderr).decode("utf-8", "replace").replace("\r\n", "\n"))
        self.runs += 1
        if not got.adds_up():
            self.miscounted.append(got.brief() + " | " + got.out.strip().split("\n")[-1])
        return got

    def verdict(self, ok: bool, kind: str, label: str, detail: str = "") -> bool:
        if ok:
            self.caught += kind == "CAUGHT"
            self.confirmed += kind == "CONFIRMED"
            if self.verbose:
                print("  %-9s %s" % (kind, label))
        else:
            self.missed.append(label)
            print("  MISSED    %s  (wanted %s; %s)" % (label, kind, detail))
        return ok

    def skip(self, label: str, why: str) -> None:
        self.skipped += 1
        print("  SKIPPED   %s  (%s)" % (label, why))

    # ---- what a run must say

    @staticmethod
    def holds(found: tuple[int, str], line: int, words: str | tuple[str, ...]) -> bool:
        return found[0] == line and all(w in found[1] for w in ((words,) if isinstance(words, str) else words))

    @classmethod
    def matches(cls, found: list[tuple[int, str]], expect: list[tuple[int, str]]) -> bool:
        """Each expected finding is one of those found, at its line and holding its words, and none is left over."""
        left = list(found)
        for line, words in expect:
            hit = next((f for f in left if cls.holds(f, line, words)), None)
            if hit is None:
                return False
            left.remove(hit)
        return not left

    def batch(self, title: str, cases: list[Case], *args: str) -> Result:
        """One tree, one file a case, one run: each file's findings are its case's, and nothing is found elsewhere."""
        print(title + ":")
        files, names = {}, []
        for k, case in enumerate(cases):
            names.append("src/" + (case.name or "p%03d.h" % k))
            if names[-1] in files:
                raise CannotRun("two cases of `%s` share the file %s" % (title, names[-1]))
            files[names[-1]] = case.text
        res = self.run(self.tree(files), *args)
        wanted = 1 if any(c.expect for c in cases) else 0
        for case, path in zip(cases, names):
            found = [(n, w) for p, n, w in res.findings if p == path]
            pins = [n for n in res.notes if n[0] == path]
            ok = res.rc == wanted and self.matches(found, case.expect) and len(pins) == case.pinned
            self.verdict(ok, "CAUGHT" if case.expect else "CONFIRMED", case.label,
                         "exit %d, %d pinned, found %s" % (res.rc, len(pins), [(n, w[:60]) for n, w in found]))
        stray = [(p, n, w[:60]) for p, n, w in res.findings if p not in names]
        self.verdict(not stray, "CONFIRMED", "%s: nothing found outside the plants" % title, str(stray[:3]))
        return res

    def refused(self, label: str, files: dict[str, str | bytes], expect: dict[str, list[tuple[int, str]]],
                *args: str, also: str = "", derived: list[str] | None = None, exit_code: int = 1,
                at_least: bool = False) -> Result:
        """A tree of its own: the findings are those expected, by path -- or hold them, `at_least` --, `also` is in
        the output, the derived macros are those named."""
        res = self.run(self.tree(files), *args)
        ok = res.rc == exit_code and also in res.out and (derived is None or res.derived() == derived)
        for path in ({p for p, _n, _w in res.findings} | set(expect)):
            found = [(n, w) for p, n, w in res.findings if p == path]
            if at_least:
                ok = ok and all(any(self.holds(f, line, words) for f in found)
                                for line, words in expect.get(path, []))
            else:
                ok = ok and self.matches(found, expect.get(path, []))
        self.verdict(ok, "CAUGHT", label, res.brief() + ("" if derived is None else ", derived %s" % res.derived()))
        return res

    def accepted(self, label: str, files: dict[str, str | bytes], *args: str, pinned: int = 0,
                 derived: list[str] | None = None, also: str = "") -> Result:
        res = self.run(self.tree(files), *args)
        ok = (res.rc == 0 and not res.findings and res.number("pinned") == pinned and also in res.out
              and (derived is None or res.derived() == derived) and res.last.startswith(SUMMARY + "OK -- "))
        self.verdict(ok, "CONFIRMED", label, res.brief() + ", %d pinned" % res.number("pinned"))
        return res

    def said(self, label: str, files: dict[str, str | bytes], want: tuple[str, ...], *args: str,
             absent: tuple[str, ...] = (), exit_code: int = 1) -> None:
        """A tree of its own: the output holds each of `want` and none of `absent` -- what a reader is told to do."""
        res = self.run(self.tree(files), *args)
        lost, stray = [w for w in want if w not in res.out], [w for w in absent if w in res.out]
        self.verdict(res.rc == exit_code and not lost and not stray, "CAUGHT" if exit_code else "CONFIRMED", label,
                     "%s; not said %s, said %s" % (res.brief(), lost, stray))

    def usage(self, label: str, files: dict[str, str | bytes], words: str, *args: str) -> None:
        res = self.run(self.tree(files), *args)
        self.verdict(res.rc == 2 and words in res.out and not res.findings, "CAUGHT", label, res.brief())

    @staticmethod
    def answer(text: str, out: str, path: str) -> str:
        """`text` with every comment the guard printed for `path` written where it says, a reason for the
        placeholder: at a line's end, in the place of the `//` comment that ends it, or in the place of one a
        backslash continues onto it."""
        lines = text.split("\n")
        todo: list[tuple[int, int, str, bool]] = []  # (the line to end, the last line of a comment to drop, ...)
        mine = False
        for line in out.split("\n"):
            m = FINDING.match(line)
            if m:
                mine = m.group("path") == path
                continue
            if not mine:
                continue
            for pattern, cut in ((END_WITH, False), (REPLACE, True), (CONTINUED, True)):
                m = pattern.match(line)
                if m and pattern is CONTINUED:
                    todo.append((int(m.group(1)), int(m.group(2)), m.group(3), cut))
                elif m:
                    todo.append((int(m.group(1)), int(m.group(1)), m.group(2), cut))
        for first, last, comment, cut in sorted(todo, reverse=True):
            kept = lines[first - 1]
            if cut and "//" in kept:
                kept = kept[:kept.rindex("//")].rstrip()
            lines[first - 1:last] = [kept + " " + comment + " " + REASON]
        return "\n".join(lines)

    def kept(self, title: str, cases: list[Case]) -> None:
        """One tree, one file a case: each refusal answered as printed, the second run clean, the units pinned."""
        print(title + ":")
        files = {"src/" + (c.name or "k%03d.h" % k): c.text for k, c in enumerate(cases)}
        first = self.run(self.tree(files))
        second_files = {path: self.answer(text, first.out, path) for path, text in files.items()}
        second = self.run(self.tree(second_files))
        for case, path in zip(cases, files):
            before = [(n, w) for p, n, w in first.findings if p == path]
            after = [(n, w) for p, n, w in second.findings if p == path]
            pins = [n for n in second.notes if n[0] == path]
            ok = (first.rc == 1 and self.matches(before, case.expect) and not after and len(pins) == case.pinned
                  and second_files[path] != files[path])
            self.verdict(ok, "CONFIRMED", case.label, "first %s; then %d pinned, found %s" % (
                [(n, w[:50]) for n, w in before], len(pins), [(n, w[:50]) for n, w in after]))
        self.verdict(second.rc == 0 and second.number("pinned") == sum(c.pinned for c in cases), "CONFIRMED",
                     "%s: the second run is clean, every unit pinned" % title, second.brief())


def governing(r: Control) -> None:
    r.batch("a conditional that names a build-mode macro governs, every branch of it", [
        Case("#ifndef", member("#ifndef NDEBUG"), under(3, "#ifndef NDEBUG")),
        Case("#ifdef", member("#ifdef NDEBUG"), under(3, "#ifdef NDEBUG")),
        Case("#if defined()", member("#if !defined(NDEBUG)"), under(3, "#if !defined(NDEBUG)")),
        Case("#if, the macro among others", member("#if defined(QB_X) && NDEBUG > 1"),
             under(3, "#if defined(QB_X) && NDEBUG > 1")),
        Case("#elif, and the branch before it", rec("#ifdef QB_X", "    int x;", "#elif !defined(NDEBUG)",
                                                    "    int dbg;", "#endif"),
             under(3, "#ifdef QB_X"), under(5, "#ifdef QB_X", "#elif !defined(NDEBUG)")),
        Case("#elifdef", rec("#ifdef QB_X", "#elifdef NDEBUG", "    int rel;", "#endif"),
             under(4, "#ifdef QB_X", "#elifdef NDEBUG")),
        Case("#elifndef", rec("#ifdef QB_X", "#elifndef NDEBUG", "    int dbg;", "#endif"),
             under(4, "#ifdef QB_X", "#elifndef NDEBUG")),
        Case("#else alone holds the line", rec("#ifdef NDEBUG", "#else", "    int dbg;", "#endif"),
             under(4, "#ifdef NDEBUG", "#else")),
        Case("both branches, one unit each", rec("#ifdef NDEBUG", "    int rel;", "#else", "    int dbg;", "#endif"),
             under(3, "#ifdef NDEBUG"), under(5, "#ifdef NDEBUG", "#else")),
        Case("nested in a conditional that does not govern", rec("#ifdef QB_X", "#ifndef NDEBUG", "    int dbg;",
                                                                   "#endif", "#endif"), under(4, "#ifndef NDEBUG")),
        Case("a conditional nested in it is its lines", rec("#ifndef NDEBUG", "#ifdef QB_X", "    int dbg;",
                                                            "#else", "    int other;", "#endif", "#endif"),
             under(3, "#ifndef NDEBUG", lines=2)),
        Case("a directive continued by a backslash", rec("#if defined(QB_X) || \\", "    defined(NDEBUG)",
                                                         "    int rel;", "#endif"),
             under(4, "#if defined(QB_X) || defined(NDEBUG)")),
        Case("a directive behind a comment that crosses a line end", rec("#if defined(QB_X) /* one", " two */ || "
                                                                         "defined(NDEBUG)", "    int rel;", "#endif"),
             under(4, "#if defined(QB_X) || defined(NDEBUG)")),
        Case("a comment inside the directive", member("#ifndef /* which */ NDEBUG"), under(3, "#ifndef NDEBUG")),
        Case("a directive written %:", member("%:ifndef NDEBUG", "%:endif"), under(3, "%:ifndef NDEBUG")),
        Case("blanks around #", member("  #  ifdef\t NDEBUG", "  # endif"), under(3, "# ifdef NDEBUG")),
        Case("CR LF line ends", member("#ifndef NDEBUG").replace("\n", "\r\n").encode(), under(3, "#ifndef NDEBUG")),
        Case("no line end on the last line", member("#ifndef NDEBUG").rstrip("\n"), under(3, "#ifndef NDEBUG")),
        Case("a byte order mark", b"\xef\xbb\xbf" + member("#ifndef NDEBUG").encode(), under(3, "#ifndef NDEBUG")),
        Case("the conditional the last thing of the file", "#ifndef NDEBUG\nstruct S { int dbg; };\n#endif",
             under(1, "#ifndef NDEBUG")),
        Case("a path with a blank in it", member("#ifndef NDEBUG"), under(3, "#ifndef NDEBUG"), name="in it/a b.h"),
        Case("near it: another macro", member("#ifdef QB_SOMETHING")),
        Case("near it: the macro in the directive's comment", rec("#if /* NDEBUG */ defined(QB_X)", "    int x;",
                                                                  "#endif", "// #ifndef NDEBUG")),
        Case("near it: the directive in a string", 'const char *s = "#ifndef NDEBUG";\n'),
        Case("near it: a branch that holds a comment alone", rec("#ifndef NDEBUG", "    // nothing here", "",
                                                                 "    /* nor here */", "#endif")),
        Case("near it: a branch that holds nothing", rec("#ifdef NDEBUG", "#else", "#endif")),
    ])
    r.batch("each build-mode macro, by name", [
        Case(name, member("#ifdef " + name), under(3, "#ifdef " + name)) for name in BUILD_MODE] + [
        Case("under a library's prefix: " + name, member("#if " + name), under(3, "#if " + name))
        for name in UNDER_PREFIX] + [
        Case("near it: " + name, member("#ifdef " + name)) for name in NEAR_NAMES])
    r.batch("a macro's name is one wherever it is a token, DEBUG behind ::, . or -> too", [
        Case("NDEBUG behind ::", "int a{Level::NDEBUG};\n", own(1, "NDEBUG")),
        Case("__OPTIMIZE__ behind .", "int a{level.__OPTIMIZE__};\n", own(1, "__OPTIMIZE__")),
        Case("_DEBUG behind ->", "int a{level->_DEBUG};\n", own(1, "_DEBUG")),
        Case("DEBUG alone", "int a{DEBUG};\n", own(1, "DEBUG")),
        Case("DEBUG behind an operator that is none of the three", "int a{b - DEBUG}; int c{b > DEBUG};\n",
             own(1, "DEBUG")),
        Case("DEBUG in a conditional's directive", member("#if DEBUG"), under(3, "#if DEBUG")),
        Case("DEBUG behind ::, which a project's -DDEBUG=ALT makes A::ALT", "struct T { char x[A::DEBUG]; };\n",
             own(1, "DEBUG")),
        Case("DEBUG behind . and ->, and behind :: with blanks", "int b{l.DEBUG};\nint c{p->DEBUG};\n"
             "int d{LogLevel :: DEBUG};\n", own(1, "DEBUG"), own(2, "DEBUG"), own(3, "DEBUG")),
    ])
    r.batch("a conditional that names a macro which pastes a name governs: what it tests is not read here", [
        Case("##", "#define QB_P1(a, b) a##b\n" + member("#if QB_P1(NDE, BUG)"), under(4, "#if QB_P1(NDE, BUG)")),
        Case("%:%:", "#define QB_P2(a, b) a %:%: b\n" + member("#if QB_P2(NDE, BUG)"), under(4, "#if QB_P2(NDE, BUG)")),
        Case("through another macro", "#define QB_P4(a, b) a##b\n#define QB_P3 QB_P4(NDE, BUG)\n" + member("#if QB_P3"),
             under(5, "#if QB_P3")),
        Case("near it: a macro that makes a string of its argument", "#define QB_P5(a) #a[0]\n" + member("#if QB_P5(x)")),
        Case("near it: ## in a string", '#define QB_P6 "a##b"\n' + member("#ifdef QB_P6")),
        Case("near it: a line of code that names one", "#define QB_P7(a, b) a##b\nint QB_P7(x, y);\n"),
        Case("near it: another conditional", "#define QB_P8(a, b) a##b\n" + member("#ifdef QB_SOMETHING")),
    ])
    r.refused("a #define under such a conditional derives",
              {"src/a.h": "#define QB_P1(a, b) a##b\n#if QB_P1(NDE, BUG)\n#define QB_P9 1\n#endif\n" + member("#if QB_P9")},
              {"src/a.h": [under(2, "#if QB_P1(NDE, BUG)"), under(7, "#if QB_P9")]}, derived=["QB_P9"])


def governed_lines(r: Control) -> None:
    r.batch("a governed line: whatever the branch holds once comments are blanked", [
        Case("a #define", "#ifndef NDEBUG\n#define QB_G1 1\n#endif\n", under(1, "#ifndef NDEBUG")),
        Case("an #undef", "#ifndef NDEBUG\n#undef QB_G2\n#endif\n", under(1, "#ifndef NDEBUG")),
        Case("an #error", "#ifdef NDEBUG\n#error not in this mode\n#endif\n", under(1, "#ifdef NDEBUG")),
        Case("three lines, a blank one and a comment between them",
             rec("#ifndef NDEBUG", "    int one;", "", "    // a comment", "    int two; /* and one */",
                 "    int three;", "#endif"), under(3, "#ifndef NDEBUG", lines=3)),
        Case("every inner line of a raw string, an empty one too",
             '#ifndef NDEBUG\nconst char *s = R"x(\n\ninner\n)x";\n\nint after;\n#endif\n',
             under(1, "#ifndef NDEBUG", lines=5)),
    ])


def derived_macros(r: Control) -> None:
    print("a derived macro governs:")
    use = member("#if QB_CHECKED")
    r.refused("a #define in a governed branch derives; a conditional on it, in another header, governs",
              {"src/d.h": "#ifndef NDEBUG\n#define QB_CHECKED 1\n#else\n#define QB_CHECKED 0\n#endif\n",
               "src/u.h": use},
              {"src/d.h": [under(1, "#ifndef NDEBUG"), under(3, "#ifndef NDEBUG", "#else")],
               "src/u.h": [under(3, "#if QB_CHECKED")]}, derived=["QB_CHECKED"])
    r.accepted("near it: the same #define under a conditional that does not govern",
               {"src/d.h": "#ifdef QB_X\n#define QB_CHECKED 1\n#else\n#define QB_CHECKED 0\n#endif\n", "src/u.h": use},
               derived=[])
    r.refused("an #undef in a governed branch derives",
              {"src/d.h": "#ifdef NDEBUG\n#undef QB_CHECKED\n#endif\n", "src/u.h": member("#ifdef QB_CHECKED")},
              {"src/d.h": [under(1, "#ifdef NDEBUG")], "src/u.h": [under(3, "#ifdef QB_CHECKED")]},
              derived=["QB_CHECKED"])
    r.refused("a #define nested deeper in a governed branch derives",
              {"src/d.h": "#ifndef NDEBUG\n#ifdef QB_X\n#define QB_CHECKED 1\n#endif\n#endif\n", "src/u.h": use},
              {"src/d.h": [under(1, "#ifndef NDEBUG")], "src/u.h": [under(3, "#if QB_CHECKED")]},
              derived=["QB_CHECKED"])
    r.refused("a replacement that names a build-mode macro derives, and its #define is no finding",
              {"src/a.h": "#define QB_CHECKED (!defined(NDEBUG))\n" + use}, {"src/a.h": [under(4, "#if QB_CHECKED")]},
              derived=["QB_CHECKED"])
    r.accepted("near it: a replacement that names another macro",
               {"src/a.h": "#define QB_CHECKED (!defined(QB_X))\n" + use}, derived=[])
    r.accepted("near it: the macro's name in the replacement's string and in its comment",
               {"src/a.h": '#define QB_CHECKED "NDEBUG" // NDEBUG\n' + use}, derived=[])
    r.refused("a replacement that names `debug` derives",
              {"src/a.h": "#define QB_CHECKED (qb::debug)\n" + use}, {"src/a.h": [under(4, "#if QB_CHECKED")]},
              derived=["QB_CHECKED"])
    r.accepted("near it: a replacement that names `debugger`", {"src/a.h": "#define QB_CHECKED (debugger)\n" + use},
               derived=[])
    r.refused("a function-like macro's replacement derives",
              {"src/a.h": "#define QB_CHECKED(x) ((x) + NDEBUG)\n" + member("#if QB_CHECKED(1)")},
              {"src/a.h": [under(4, "#if QB_CHECKED(1)")]}, derived=["QB_CHECKED"])
    r.accepted("near it: the name is a parameter's, not the replacement's",
               {"src/a.h": "#define QB_CHECKED(NDEBUG) (1)\n" + member("#if QB_CHECKED(1)")}, derived=[])
    r.refused("a name behind the parameters that is none of them derives",
              {"src/a.h": "#define QB_CHECKED(x) ((x) + debug)\n" + member("#if QB_CHECKED(1)")},
              {"src/a.h": [under(4, "#if QB_CHECKED(1)")]}, derived=["QB_CHECKED"])
    r.accepted("near it: a replacement that is its parameter, whatever the parameter's name",
               {"src/a.h": "#define QB_ID(debug) debug\n#define QB_IT(a, NDEBUG) (a + NDEBUG)\nint i = QB_ID(3) + QB_IT(1, 2);\n"
                + member("#if QB_IT(1, 2)")}, derived=[])
    r.refused("the argument is read where it is written",
              {"src/a.h": "#define QB_ID(debug) debug\nint i{QB_ID(debug)};\n"}, {"src/a.h": [own(2, "debug")]},
              derived=[])
    r.refused("a name in parentheses behind an object-like macro is no parameter",
              {"src/a.h": "#define QB_ID (debug)\nint i{QB_ID};\n"}, {"src/a.h": [own(2, "QB_ID")]}, derived=["QB_ID"])
    level = "nanolog::LogLevel::DEBUG"
    r.accepted("a logging macro whose whole replacement is cast to void: the level's name selects no value",
               {"src/a.h": "#define QB_LOG(X) (void) (is_logged(%s) && LOG(%s) << X)\n"
                           "#define QB_LOG2(X)  \\\n    ( void )(is_logged(%s)  \\\n    && (LOG(%s) << (X)))\n"
                           "inline void f() { QB_LOG(1); QB_LOG2(2); }\n" % (level, level, level, level)}, derived=[])
    for label, text in (("a level's name that is no such macro's", "#define QB_LOG(X) (is_logged(%s) && X)" % level),
                        ("a value behind the one cast to void", "#define QB_LOG(X) (void) (X), int(%s)" % level),
                        ("a value beside it", "#define QB_LOG(X) (void) (X) + (%s)" % level),
                        ("a cast to a type that is not void", "#define QB_LOG(X) (void *) (%s + X)" % level),
                        ("DEBUG alone in one cast to void", "#define QB_LOG(X) (void) (DEBUG + X)"),
                        ("NDEBUG behind :: in one cast to void", "#define QB_LOG(X) (void) (Level::NDEBUG + X)")):
        r.refused("near it: " + label, {"src/a.h": text + "\nint i{QB_LOG(1)};\n"}, {"src/a.h": [own(2, "QB_LOG")]},
                  derived=["QB_LOG"])
    for label, sign in (("written", "="), ("added", "+=")):
        r.refused("near it: a value %s in one cast to void, and the line that uses it" % label,
                  {"src/a.h": "#define QB_LOG(X) (void) (X %s %s)\nint i{QB_LOG(1)};\n" % (sign, level)},
                  {"src/a.h": [(1, "right of an assignment"), own(2, "QB_LOG")]}, derived=["QB_LOG"])
    r.refused("to a fixpoint: a macro derived from one derived from one",
              {"src/a.h": "#define QB_C (QB_B + 1)\n#define QB_B QB_A\n#define QB_A NDEBUG\n" + member("#if QB_C")},
              {"src/a.h": [under(6, "#if QB_C")]}, derived=["QB_A", "QB_B", "QB_C"])
    r.refused("a #define in a branch a derived macro governs derives in its turn",
              {"src/a.h": "#define QB_A NDEBUG\n#if QB_A // %s\n#define QB_B 1\n#endif\n" % REASON
               + member("#if QB_B")},
              {"src/a.h": [under(2, "#if QB_A"), under(7, "#if QB_B")]}, derived=["QB_A", "QB_B"])
    r.refused("a line of code that names a derived macro is governed on its own",
              {"src/a.h": "#define QB_SLOTS (NDEBUG + 0)\nint slots[QB_SLOTS];\n"}, {"src/a.h": [own(2, "QB_SLOTS")]},
              derived=["QB_SLOTS"])
    r.refused("a directive that names a derived macro is governed on its own",
              {"src/a.h": "#define QB_SLOTS (NDEBUG + 0)\n#error QB_SLOTS\n"}, {"src/a.h": [own(2, "QB_SLOTS")]},
              derived=["QB_SLOTS"])
    r.accepted("near it: a #define and an #undef of a build-mode macro's own name are no finding",
               {"src/a.h": "#undef NDEBUG\n#define NDEBUG 1\n#define QB_PLAIN 2\nint slots[QB_PLAIN];\n"}, derived=[])


def on_its_own(r: Control) -> None:
    r.batch("a line governed on its own: it names a build-mode macro or `debug`", [
        Case("a line of code that names a build-mode macro", "int level{__OPTIMIZE__ + 0};\n",
             own(1, "__OPTIMIZE__")),
        Case("two of them on a line", "int level{NDEBUG + _DEBUG};\n", own(1, "NDEBUG", "_DEBUG")),
        Case("a directive that names one", "#error built with NDEBUG\n", own(1, "NDEBUG")),
        Case("qb::debug", rec("    char pad[qb::debug ? 16 : 8];"), own(3, "debug")),
        Case("debug, unqualified", "inline bool on() { if (debug) { log(); } }\n", own(1, "debug")),
        Case("debug behind .", "bool c{options.debug};\n", own(1, "debug")),
        Case("debug behind ->", "bool d{options->debug};\n", own(1, "debug")),
        Case("debug at a line's start", "bool e{\ndebug};\n", own(2, "debug")),
        Case("near it: debugger, my_debug, Debug, debug_, a string, a comment",
             'bool a = debugger; bool b = my_debug; bool c = Debug; bool d = debug_; // debug\n'
             'const char *s = "debug"; char k = \'d\'; /* qb::debug */\n'),
        Case("a line behind a division, which opens no comment", "int half = 8 / 2;\nint level{NDEBUG};\n",
             own(2, "NDEBUG")),
        Case("a line that holds a division with no blank before the name", "int half = 8/2; int level{NDEBUG};\n",
             own(1, "NDEBUG")),
        Case("a line behind an #include that another line's > would close", "#include <a\nint level{NDEBUG > 1};\n",
             own(2, "NDEBUG")),
        Case("a line behind a name with a string directly behind it, no raw string's prefix",
             'const char *s = "%" PRIu64"x(";\nint level{NDEBUG};\n', own(2, "NDEBUG")),
        Case("a line before a raw string never closed", 'int level{NDEBUG}; const char *s = R"x(a\n',
             own(1, "NDEBUG")),
        Case("a line behind a raw string's prefix and no delimiter",
             'const char *s = R"a b(c)a b";\nint level{NDEBUG};\n',
             own(2, "NDEBUG")),
        Case("a line behind an #error with an apostrophe", "#error don't\nint level{NDEBUG};\n#error can't\n",
             own(2, "NDEBUG")),
        Case("a line behind an #include never closed", "#include <a'b\nint level{NDEBUG};\nchar c = 'x';\n",
             own(2, "NDEBUG")),
        Case("a line that holds a digit separator before the name", "int q = 1'0; int level{NDEBUG};\n",
             own(1, "NDEBUG")),
        Case("one behind a hexadecimal digit", "int q = 0xA'B; int level{NDEBUG};\n", own(1, "NDEBUG")),
        Case("a line that holds an escaped quote before the name",
             "char c = '\\''; int level{NDEBUG}; char d = 'x';\n",
             own(1, "NDEBUG")),
        Case("a character literal's prefix that holds a digit", "auto c = u8'x'; int level{NDEBUG};\n",
             own(1, "NDEBUG")),
        Case("a line before a comment never closed", "int level{NDEBUG}; /* a\n", own(1, "NDEBUG")),
        Case("a line before a number that ends the file", "int level{NDEBUG};\ndouble d = 1e", own(1, "NDEBUG")),
        Case("a line before a literal that ends the file", "int level{NDEBUG};\n#error don't", own(1, "NDEBUG")),
        Case("near it: a directive other than #define is not read for `debug`",
             "#include <debug/vector>\n#if 0\n#error no debug here\n#endif\n#pragma debug\n"),
    ])
    r.batch("an `assert` whose argument writes", [
        Case("++", fn("    assert(++n);"), writes(2)),
        Case("--", fn("    assert(n--);"), writes(2)),
        Case("an assignment", fn("    assert((n = 3));"), writes(2)),
        Case("+=", fn("    assert(n += 2);"), writes(2)),
        Case("^=", fn("    assert(n ^= 2);"), writes(2)),
        Case("<<=", fn("    assert(n <<= 2);"), writes(2)),
        Case(">>=", fn("    assert(n >>= 2);"), writes(2)),
        Case("the argument over two lines: the place is its last", fn("    assert(n", "           += 2);"), writes(3)),
        Case("blanks before the parenthesis, the write on the next line", fn("    assert (", "        (n = 3));"),
             writes(3)),
        Case("the write opens the next line", fn("    assert(n == 3 &&", "++m);"), writes(3)),
        Case("the write behind a parenthesis closed inside the argument", fn("    assert((n) == 3 && ++m);"),
             writes(2)),
        Case("the argument never closed, to the file's end", "void f(int n) {\n    assert(++n\n", writes(2)),
        Case("the argument never closed before a directive, a blank line between",
             fn("    assert(++n", "", "#error a", ");"),
             writes(2)),
        Case("an `assert` on the file's first line", "inline void f(int n) { assert(++n); }\n", writes(1)),
        Case("the second `assert` of a line", fn("    assert(n == 1); assert(m = 2);"), writes(2)),
        Case("or_eq, and_eq, xor_eq", fn("    assert(n or_eq 2);", "    assert(n and_eq 2);", "    assert(n xor_eq 2);"),
             writes(2), writes(3), writes(4)),
        Case("the parenthesis on the next line", fn("    assert", "        (++n);"), writes(3)),
        Case("the parenthesis two lines below, a comment and an empty line between",
             fn("    assert // why", "", "        (n = 3);"), writes(4)),
        Case("a write beside an unevaluated operand", fn("    assert(sizeof(n) + (n = 2));"), writes(2)),
        Case("a write in the bound of an array type, which GCC evaluates", fn("    assert(sizeof(int[n++]) > 1);"),
             writes(2)),
        Case("a write in a function whose name ends in sizeof", fn("    assert(my_sizeof(n = 2) > 1);"), writes(2)),
        Case("a write behind sizeof with no parenthesis", fn("    assert(sizeof ++n);"), writes(2)),
        Case("near it: a write in an unevaluated operand",
             fn("    assert(sizeof(n = 2) == 4);", "    assert(noexcept(++n) && alignof(decltype(n = (3))) > 1);",
                "    assert(sizeof", "           (n += 1) > 1);")),
        Case("near it: a name that holds or_eq", fn("    assert(n == vector_eq(m, or_eq_2));")),
        Case("near it: `assert` that opens no parenthesis", fn("    using std::assert;", "    ++n;", "    (n = 3);")),
        Case("near it: comparisons and shifts",
             fn("    assert(n == 3 && n != 4 && n <= 5 && n >= 1 && n < 9 && m > 0);", "    assert(n << 2 | m >> 1);",
                "    assert(-n + +m);")),
        Case("near it: a write in a comment, a string, a character", fn("    assert(n /* ++n */ == 3); // n = 4",
                                                                        "    assert(m == '=' || s == \"n = 3\");")),
        Case("near it: a plus that ends a line, a plus that opens the next", fn("    assert(n +", "+ m == 3);")),
        Case("near it: another name", fn("    my_assert(++n);", "    assert_ok(n = 3);", "    static_assertion(n--);")),
        Case("near it: the write behind the `assert`, not in it", fn("    assert(n == 3); n = 4; ++m;")),
    ])


def no_reason_answers(r: Control) -> None:
    r.batch("macros and assignments that must be rewritten", [
        Case("an alias for assert", "#define Q assert\nvoid f(int& n) { Q(++n); }\n", (1, "names `assert`")),
        Case("a call in a replacement", "#define CHECK(x) assert /* why */ (x)\n", (1, "names `assert`")),
        Case("a definition of assert", "#define assert(x) ((void)0)\n", (1, "defines `assert`")),
        Case("near it: another name, a comment and a string",
             '#define VERIFY(x) my_assert(x, "assert") /* assert */\n'),
        Case("a void cast discards the result of the assignment",
             "#define HIT(n) (void)(n = A::DEBUG)\nconstexpr int size(){ int n=1; HIT(n); return n; }\n"
             "struct T { char x[size()]; };\n", (1, "right of an assignment"), (2, "returns a value")),
        Case("a compound assignment inside a call", "#define ADD(n) use((n += (qb::debug)))\n",
             (1, "right of an assignment")),
        Case("a derived name beyond a splice", "#define MODE NDEBUG\n#define SET(n) n or_eq \\\n MODE\n",
             (3, "right of an assignment")),
        Case("an assignment in code over two lines", fn("    (void)(n =", "        (A::DEBUG));"),
             (3, "right of an assignment")),
        Case("a reason cannot answer the assignment",
             "n = DEBUG; " + allow("set.h", "n = DEBUG;") + "\n", (1, "right of an assignment"), name="set.h"),
        Case("near it: compare the level", "#define SAME(n) (void)(n == A::DEBUG)\nSAME(1);\n"),
        Case("near it: the parameter stands for the argument", "#define SET_ARG(DEBUG) (n = DEBUG)\nSET_ARG(1);\n"),
        Case("near it: an assignment from an ordinary name", "#define TAKE(n) (void)(n = A::NORMAL)\nTAKE(n);\n"),
        Case("near it: a comment and a string", '#define TEXT(n) n = "DEBUG" /* = DEBUG */\n'),
    ])
    r.said("name the rewrite for a macro hiding assert", {"src/a.h": "#define Q assert\n"},
           ("write `assert` directly",), absent=("to keep it",))
    r.said("name the rewrite for an assignment", {"src/a.h": "#define HIT(n) (void)(n = A::DEBUG)\n"},
           ("assign the same value in both modes",), absent=("to keep it",))
    r.said("sizeof without parentheses still looks like a write", {"src/a.h": fn("    assert(sizeof n++);")},
           ("write it without the side effect",))
    r.accepted("near it: sizeof without a write", {"src/a.h": fn("    assert(sizeof n);")})
    at = "under `#ifndef NDEBUG`"
    stale = " // abi-lint: allow 000000000000 " + REASON
    r.batch("six things no reason answers", [
        Case("return and a value", fn("#ifndef NDEBUG", "    return 1;", "#endif"), closed(2, 3, at, "returns")),
        Case("co_return and a value", fn("#ifndef NDEBUG", "    co_return n;", "#endif"),
             closed(2, 3, at, "returns")),
        Case("co_yield and a value", fn("#ifndef NDEBUG", "    co_yield n;", "#endif"), closed(2, 3, at, "returns")),
        Case("return, its value on the next line", fn("#ifndef NDEBUG", "    return", "        n;", "#endif"),
             closed(2, 3, at, "returns")),
        Case("return ends the file, its value in none of its lines", "int level{NDEBUG}; return",
             closed(1, 1, "governed on its own", "returns")),
        Case("return in a #define, within the line", "#ifndef NDEBUG\n#define QB_N1 return 1\n#endif\n",
             closed(1, 2, at, "returns")),
        Case("return and nothing in a #define, a ; on the next line",
             "#ifndef NDEBUG\n#define QB_N1 return\n;\n#endif\n",
             closed(1, 2, at, "returns")),
        Case("return on a line governed on its own", "inline bool on() {\n    return qb::debug;\n}\n",
             closed(2, 2, "governed on its own", "returns")),
        Case("return in a nested conditional", fn("#ifndef NDEBUG", "#ifdef QB_X", "    return 1;", "#endif",
                                                  "#endif"), closed(2, 4, at, "returns")),
        Case("return in the #else of it", fn("#ifdef NDEBUG", "#else", "    return 1;", "#endif"),
             closed(3, 4, "under `#ifdef NDEBUG` / `#else`", "returns")),
        Case("an annotation does not answer it", fn("#ifndef NDEBUG" + stale, "    return 1;", "#endif"),
             closed(2, 3, at, "returns")),
        Case("nor does one that holds the lines' own digest",
             fn("#ifndef NDEBUG " + allow("own.h", "#ifndef NDEBUG", "return 1;"), "    return 1;", "#endif"),
             closed(2, 3, at, "returns"), name="own.h"),
        Case("#pragma", rec("#ifndef NDEBUG", "#pragma pack(1)", "#endif"), closed(3, 4, at, "pragma")),
        Case("%:pragma", rec("#ifndef NDEBUG", "%:pragma pack(1)", "#endif"), closed(3, 4, at, "pragma")),
        Case("_Pragma", rec("#ifndef NDEBUG", '_Pragma("pack(1)")', "#endif"), closed(3, 4, at, "pragma")),
        Case("__pragma", rec("#ifndef NDEBUG", "__pragma(pack(1))", "#endif"), closed(3, 4, at, "pragma")),
        Case("_Pragma on a line governed on its own", 'int a = NDEBUG; _Pragma("pack(1)")\n',
             closed(1, 1, "governed on its own", "pragma")),
        Case("#include", rec("#ifndef NDEBUG", '#include "members.def"', "#endif"), closed(3, 4, at, "include")),
        Case("#include_next", rec("#ifndef NDEBUG", "#include_next <members.h>", "#endif"),
             closed(3, 4, at, "include")),
        Case("#import", rec("#ifndef NDEBUG", '#import "members.h"', "#endif"), closed(3, 4, at, "include")),
        Case("#line", rec("#ifndef NDEBUG", "#line 100", "#endif"), closed(3, 4, at, "line")),
        Case("a line marker", rec("#ifndef NDEBUG", '# 100 "other.h"', "#endif"), closed(3, 4, at, "line")),
        Case("__COUNTER__ on a governed line", rec("#ifndef NDEBUG", "    int id = __COUNTER__;", "#endif"),
             closed(3, 4, at, "counter")),
        Case("__COUNTER__ in a nested conditional's directive", rec("#ifndef NDEBUG", "#if __COUNTER__", "#endif",
                                                                    "#endif"), closed(3, 4, at, "counter")),
        Case("__COUNTER__ in the governing directive, no line under it",
             "#if !defined(NDEBUG) && __COUNTER__\n#endif\n",
             closed(1, 1, "under `#if !defined(NDEBUG) && __COUNTER__`", "counter")),
    ])
    r.batch("__COUNTER__ in a macro defined under it", [
        Case("each expansion moves the value", "#ifndef NDEBUG\n#define QB_N2 __COUNTER__\n#endif\n",
             closed(1, 2, at, "counter")),
    ])
    r.kept("near them: the same lines without what no reason answers are answered by a reason", [
        Case("return and nothing", fn("#ifndef NDEBUG", "    return;", "#endif"), under(2, "#ifndef NDEBUG"), pinned=1),
        Case("return and its ; on two lines", fn("#ifndef NDEBUG", "    return", "        ;", "#endif"),
             under(2, "#ifndef NDEBUG", lines=2), pinned=1),
        Case("return and its ; behind a line of comment and an empty one",
             fn("#ifndef NDEBUG", "    return", "        // nothing", "", "        ;", "#endif"),
             under(2, "#ifndef NDEBUG", lines=2), pinned=1),
        Case("a name that holds return", fn("#ifndef NDEBUG", "    int return_code = 1, returns = 2;", "#endif"),
             under(2, "#ifndef NDEBUG"), pinned=1),
        Case("a name that ends in return", fn("#ifndef NDEBUG", "    int early_return = 1;", "#endif"),
             under(2, "#ifndef NDEBUG"), pinned=1),
        Case("a name that holds pragma, a #error", rec("#ifndef NDEBUG", "    int pragma_pack;", "#error stop",
                                                       "#endif"), under(3, "#ifndef NDEBUG", lines=2), pinned=1),
        Case("a name that holds counter and line", rec("#ifndef NDEBUG", "    int counter, line, COUNTER__;",
                                                       "#endif"), under(3, "#ifndef NDEBUG"), pinned=1),
    ])
    print("in a header's template, what CMake writes:")
    cm = NO_ANSWER["cmake"]
    r.refused("a #cmakedefine on a unit's line", {"src/c.h.cmakein": "#ifndef NDEBUG\n#cmakedefine QB_T1\n#endif\n"},
              {"src/c.h.cmakein": [closed(1, 2, at, "cmake")]})
    r.refused("a #cmakedefine01 on a unit's line",
              {"src/c.h.cmakein": "#ifndef NDEBUG\n#cmakedefine01 QB_T1\n#endif\n"},
              {"src/c.h.cmakein": [closed(1, 2, at, "cmake")]})
    r.refused("@VAR@ on a unit's line", {"src/c.h.cmakein": "#ifndef NDEBUG\n#define QB_T1 @VALUE@\n#endif\n"},
              {"src/c.h.cmakein": [closed(1, 2, at, "cmake")]})
    r.refused("${VAR} on a unit's line", {"src/c.h.cmakein": "#ifndef NDEBUG\nint t = ${VALUE};\n#endif\n"},
              {"src/c.h.cmakein": [closed(1, 2, at, "cmake")]})
    r.refused("@VAR@ in the directive that selects the unit",
              {"src/c.h.cmakein": "#if NDEBUG && @ENABLE@\nint x;\n#endif\n"},
              {"src/c.h.cmakein": [closed(1, 1, "under `#if NDEBUG && @ENABLE@`", "cmake")]})
    r.refused("@VAR@ in a directive before the one that selects the unit",
              {"src/c.h.cmakein": "#if @ENABLE@\n#elif defined(NDEBUG)\nint x;\n#else\nint y;\n#endif\n"},
              {"src/c.h.cmakein": [closed(2, 1, "under `#if @ENABLE@` / `#elif defined(NDEBUG)`", "cmake"),
                                   closed(4, 1, "under `#if @ENABLE@` / `#elif defined(NDEBUG)` / `#else`", "cmake")]})
    r.refused("near it: @VAR@ in a directive behind it, in one of a conditional around it",
              {"src/c.h.cmakein": "#if @ENABLE@\n#if defined(NDEBUG)\nint x;\n#elif @OTHER@\n#endif\n#endif\n"},
              {"src/c.h.cmakein": [under(2, "#if defined(NDEBUG)")]})
    reach = "#define QB_T2 QB_T1\n" + rec("#ifndef NDEBUG", "    int t[QB_T2];", "#endif")
    r.refused("a unit, in a header, that names a macro whose definitions reach a @VAR@",
              {"src/c.h.cmakein": "#define QB_T1 @VALUE@\n", "src/a.h": reach}, {"src/a.h": [(4, cm)]})
    r.refused("a unit that names a macro whose definitions reach a #cmakedefine",
              {"src/c.h.cmakein": "#cmakedefine QB_T1\n", "src/a.h": reach}, {"src/a.h": [(4, cm)]})
    r.refused("a line governed on its own that names a macro whose definitions reach a @VAR@",
              {"src/c.h.cmakein": "#define QB_T1 @VALUE@\n",
               "src/a.h": "#define QB_T2 QB_T1\nint t[QB_T2 + NDEBUG];\n"},
              {"src/a.h": [(2, ("line 2, governed on its own", cm))]})
    r.refused("near it: the template's #define holds no variable, and the unit is one a reason answers",
              {"src/c.h.cmakein": "#define QB_T1 8\n#cmakedefine QB_OTHER\n", "src/a.h": reach},
              {"src/a.h": [under(4, "#ifndef NDEBUG")]})
    r.refused("near it: the same text in a header, which no build writes, is a unit a reason answers",
              {"src/c.h": "#ifndef NDEBUG\n#define QB_T1 @VALUE@\n#endif\n"}, {"src/c.h": [under(1, "#ifndef NDEBUG")]})


def refused_whole(r: Control) -> None:
    splice = "ends with a backslash and blanks"
    name = "a header-name holds `%s`"
    behind = "a block comment behind `%s`"
    embed = "`#embed` or `__has_embed`"
    said = "a `#%s` line holds `/*`"
    raw = "a directive line holds a raw string's opener"
    trip = "begins with a conditional's directive"
    r.batch("a file refused whole, where this reading and a compiler's can part", [
        Case("not UTF-8", b"int a; // \xff\n", whole("not UTF-8 (byte 10)")),
        Case("a NUL", b"int a;\x00\n", whole("holds a NUL character")),
        Case("a carriage return alone", b"int a;\rint b;\n", whole("line 1 ends with U+000D")),
        Case("U+0085", "int a; // x\u0085y\n", whole("line 1 ends with U+0085")),
        Case("U+2028", "int a;\nint b; // x\u2028y\n", whole("line 2 ends with U+2028")),
        Case("U+2029, in a string", 'const char *s = "x\u2029y";\n', whole("line 1 ends with U+2029")),
        Case("a backslash and a space end a line", "#define A 1 \\ \n    + 2\n", whole("line 1 " + splice)),
        Case("a backslash and a tab", "// c \\\t\nint a;\n", whole("line 1 " + splice)),
        Case("a backslash and a form feed", "int a; \\\f\nint b;\n", whole("line 1 " + splice)),
        Case("a backslash and a vertical tab", "int a;\nint b; \\\v\nint c;\n", whole("line 2 " + splice)),
        Case("a character that is not ASCII, in code", "int caf\u00e9;\n",
             whole("line 1 holds U+00E9 outside every comment and literal")),
        Case("a header-name holds /*", "#include <a/*b.h>\n", whole(name % "/*")),
        Case("a header-name holds //", "#include <a//b.h>\n", whole(name % "//")),
        Case("a header-name holds '", "#include_next <a'b.h>\n", whole(name % "'")),
        Case("a header-name holds a quote", '#if __has_include(<a"b.h>)\n#endif\n', whole(name % '"')),
        Case("a header-name of #import", "#import <a'b.h>\n", whole(name % "'")),
        Case("a header-name of __has_include_next", "#if __has_include_next(<a//b.h>)\n#endif\n", whole(name % "//")),
        Case("a backslash in <...>", "#include <a\\b.h>\n", whole(name % "\\")),
        Case("a backslash between quotes", '#include "a\\b.h"\n', whole(name % "\\")),
        Case("a block comment behind #include", "#include /* which */ <a.h>\n", whole(behind % "include")),
        Case("a block comment behind #include, no name after it", "#include /* none */\n", whole(behind % "include")),
        Case("a block comment behind __has_include's parenthesis", "#if __has_include( /* which */ <a.h>)\n#endif\n",
             whole(behind % "__has_include")),
        Case("#embed", 'const char d[] = {\n#embed "d.bin"\n};\n', whole("line 2: " + embed)),
        Case("__has_embed", '#if __has_embed("d.bin")\n#endif\n', whole("line 1: " + embed)),
        Case("two of these, the first said", "#embed <a>\n#embed <b>\n", whole("line 1: " + embed)),
        Case("a header-name that holds an apostrophe behind %:include", "%:include <a'b>\n",
             whole("a header-name holds `'` (line 1)")),
        Case("import and a header-name, in code", "import <vector>;\n", whole("`import` followed by a header-name")),
        Case("a #pragma line holds /*", "#pragma mark /* x */\n", whole(said % "pragma")),
        Case("a #pragma line whose /* a line splice cuts", "#pragma mark /\\\n* x */\n", whole(said % "pragma")),
        Case("an #error line holds /*", "#if 0\n#error a /* b */\n#endif\n", whole(said % "error")),
        Case("a #warning line holds /*", "#if 0\n#warning a /* b */\n#endif\n", whole(said % "warning")),
        Case("a directive line holds a raw string's opener", '#define A R"x(a)x"\n', whole(raw)),
        *[Case("the opener with its encoding prefix, " + p, '#define A %s"(a)"\n' % p, whole(raw))
          for p in ("u8R", "uR", "UR", "LR")],
        Case("the opener, cut by a line splice", '#define A R\\\n"(a)"\n', whole(raw)),
        Case("near it: a macro's name that ends in R, a string that opens a parenthesis behind it",
             '#define A QB_R"(a)"\n'),
        Case("a literal directly before a raw string's prefix", 'const char *s = "a"R"(b)";\n',
             whole("a literal followed directly by `R\"`")),
        Case("a conditional's directive begins a raw string's line", 'const char *t = R"x(\n#ifndef NDEBUG\n)x";\n',
             whole("line 2 " + trip)),
        Case("a conditional's directive begins a block comment's line", "/* a\n#ifndef NDEBUG\n*/\nint a;\n",
             whole("line 2 " + trip)),
        *[Case("a comment's line begins with " + d, "/* a\n%s\n*/\nint a;\n" % d, whole("line 2 " + trip))
          for d in ("#if 1", "#ifdef QB_X", "#elif 1", "#elifdef QB_X", "#elifndef QB_X", "#else", "#endif", "%:if 1")],
        Case("a conditional's directive begins a string's continued line", 'const char *s = "a\\\n#endif";\n',
             whole("line 2 " + trip)),
        Case("a spliced directive begins a comment's logical line", "/* a\n#\\\nifndef NDEBUG\n*/\nint a;\n",
             whole(trip)),
        Case("the same behind an empty first line", "\n/* a\n#\\\nifndef NDEBUG\n*/\nint a;\n", whole(trip)),
        Case("#endif with no conditional open", "int a;\n#endif\n", whole("line 2: `#endif` with no conditional open")),
        Case("#else with no conditional open", "int a;\n#else\n", whole("line 2: `#else` with no conditional open")),
        Case("#elif with no conditional open", "int a;\n#elif 1\n", whole("line 2: `#elif` with no conditional open")),
        Case("a conditional never closed", "int a;\n#ifdef QB_X\nint b;\n",
             whole("line 2: a conditional never closed")),
        Case("a header's template named .in", "#define A 1\n", whole("a header's template named `.in`"),
             name="config.h.in"),
        Case("a header's template named .cmake", "#define A 1\n", whole("a header's template named `.cmake`"),
             name="config.hpp.cmake"),
        Case("near it: CR LF line ends", b"struct S {\r\n    int a;\r\n};\r\n"),
        Case("near it: a backslash that ends a line, and one a word follows",
             "#define A 1 \\\n    + 2\nint a; // a backslash \\ and a word\n"),
        Case("near it: a character that is not ASCII in a comment and in a literal",
             'int a; // caf\u00e9\nconst char *s = "caf\u00e9"; /* \u00e9 */ char32_t c = U\'\u00e9\';\n'),
        Case("near it: header-names that hold none of these",
             '#include <a/b.h>\n#include "c/d.h"\n#if __has_include(<e.h>) && __has_include("f.h")\n#endif\n'),
        Case("near it: the comment behind the header-name, or a // comment",
             "#include <a.h> /* which */\n#include <b.h> // which\n"),
        Case("near it: embed and import as names", "int embed = 1; int import_all = embed; import std;\n"),
        Case("near it: a // comment on a #pragma and on an #error",
             "#pragma once // c\n#if 0\n#error a // b\n#endif\n"),
        Case("near it: a raw string in code, a string that holds R",
             'const char *s = R"x(a)x";\n#define A "R"\nconst char *t = "a" R"(b)";\n'),
        Case("near it: a directive's text that begins no line of a comment or a literal",
             '/* a\n * #ifndef NDEBUG\n */\n// #ifndef NDEBUG\nconst char *t = R"x(\n a #ifndef NDEBUG\n)x";\n'
             'const char *s = "#ifndef NDEBUG";\n'),
        Case("near it: conditionals that balance", "#ifdef QB_X\n#if 1\n#elif 2\n#else\n#endif\n#else\n#endif\n"),
        Case("near it: a header's template named .cmakein", "#define A 1\n#cmakedefine B\n#define C @C@\n",
             name="config.h.cmakein"),
    ])


def annotations(r: Control) -> None:
    def base(name: str, comment: str) -> tuple[str, str]:
        """A member under #ifndef, `comment` behind the directive, `%s` in it the unit's digest."""
        return name, member("#ifndef NDEBUG" + comment.replace("%s", digest(name, "#ifndef NDEBUG", "int dbg;")))

    unit = under(3, "#ifndef NDEBUG")
    nowhere = "where no annotation is read"
    cases = []
    for label, comment, expect, pinned in (
            ("a digest and a reason", " // abi-lint: allow %s " + REASON, [], 1),
            ("blanks around the colon, a reason in another script",
             " //  abi-lint :  allow %s \u0645\u062b\u0627\u0644", [], 1),
            ("a digest that is not the unit's", " // abi-lint: allow 0123456789ab " + REASON,
             [(3, "what this annotation pinned changed since its reason was written")], 0),
            ("a digest one digit too long", " // abi-lint: allow %sf " + REASON,
             [(3, "an annotation with no digest, a form that no longer exists")], 0),
            ("no digest", " // abi-lint: allow statements of a function's body",
             [(3, "an annotation with no digest, a form that no longer exists")], 0),
            ("no reason", " // abi-lint: allow %s", [(3, "an annotation with no reason")], 0),
            ("a reason that holds no letter", " // abi-lint: allow %s 123 ... !",
             [(3, "an annotation with no reason")], 0),
            ("the placeholder for a reason", " // abi-lint: allow %s " + QUESTION,
             [(3, "the reason is the placeholder the refusal prints")], 0),
            ("a part of the placeholder", " // abi-lint: allow %s <why it is fine",
             [(3, "the reason is the placeholder the refusal prints")], 0),
            ("its end alone", " // abi-lint: allow %s it is used elsewhere>",
             [(3, "the reason is the placeholder the refusal prints")], 0),
            ("an earlier one's end", " // abi-lint: allow %s nothing in these lines>",
             [(3, "the reason is the placeholder the refusal prints")], 0),
            ("the placeholder without its brackets", " // abi-lint: allow %s " + QUESTION.strip("<>"),
             [(3, "the reason is the placeholder the refusal prints")], 0),
            ("in a block comment", " /* abi-lint: allow %s " + REASON + " */",
             [(3, "`abi-lint:` in a block comment, " + nowhere), unit], 0),
            ("not at its comment's start", " // see: abi-lint: allow %s " + REASON,
             [(3, "`abi-lint:` not at the start of its `//` comment, " + nowhere), unit], 0),
            ("another verb", " // abi-lint: ignore %s " + REASON,
             [(3, "`abi-lint: ignore` is no annotation"), unit], 0),
            ("no verb", " // abi-lint: %s " + REASON, [(3, "is no annotation -- write"), unit], 0)):
        name = "n%02d.h" % len(cases)
        cases.append(Case(label, base(name, comment)[1], *expect, name=name, pinned=pinned))
    d = digest("x", "#ifndef NDEBUG", "int dbg;")
    cases += [
        Case("an #else's digest reads the directive that opens its conditional, then its own",
             rec("#ifdef NDEBUG", "#else " + allow("else.h", "#ifdef NDEBUG", "#else", "int dbg;"), "    int dbg;",
                 "#endif"), name="else.h", pinned=1),
        Case("an #elif's digest reads each directive up to its own, and its lines' nested directives",
             rec("#ifdef QB_X", "#elif !defined(NDEBUG) " + allow(
                 "elif.h", "#ifdef QB_X", "#elif !defined(NDEBUG)", "#ifdef QB_Y", "int dbg;", "#endif"),
                 "#ifdef QB_Y", "    int dbg;", "#endif", "#else", "#endif"), name="elif.h", pinned=1),
        Case("on a line that is no unit's place", rec("    int b; // abi-lint: allow %s %s" % (d, REASON)),
             (3, "`abi-lint:` on a line that is no unit's place, " + nowhere)),
        Case("on the #endif's line", member("#ifndef NDEBUG", "#endif // abi-lint: allow %s %s" % (d, REASON)),
             unit, (5, "`abi-lint:` on a line that is no unit's place, " + nowhere)),
        Case("in a string literal", 'const char *s = "abi-lint: allow";\n',
             (1, "`abi-lint:` in a string literal, " + nowhere)),
        Case("in a // comment a backslash continues", rec("    int b; // abi-lint: allow %s reason \\" % d,
                                                          "    and more"),
             (3, "`abi-lint:` in a `//` comment a backslash continues onto the next line, " + nowhere)),
        Case("in a string literal behind a comment", '/* a */ const char *s = "abi-lint: allow";\n',
             (1, "`abi-lint:` in a string literal, " + nowhere)),
        Case("outside every comment, behind a literal and a comment", '/* a */ const char *s = "b"; int abi-lint: x;\n',
             (1, "`abi-lint:` outside every comment, " + nowhere)),
        Case("outside every comment", "int abi-lint: x;\n", (1, "`abi-lint:` outside every comment, " + nowhere)),
        Case("near it: abi-lint apart from its colon", "int a; // the abi-lint comment, an abi-lint digest: none\n"),
    ]
    r.batch("an annotation is one comment, in one place, with a digest and a reason", cases)
    r.kept("a refusal answered as the guard prints it", [
        Case("a branch: the comment ends its directive", member("#ifndef NDEBUG"), unit, pinned=1),
        Case("an #else: the comment ends the #else", rec("#ifdef NDEBUG", "#else", "    int dbg;", "#endif"),
             under(4, "#ifdef NDEBUG", "#else"), pinned=1),
        Case("two branches, two comments", rec("#ifdef QB_X", "    int x;", "#elif !defined(NDEBUG)", "    int dbg;",
                                               "#endif"),
             under(3, "#ifdef QB_X"), under(5, "#ifdef QB_X", "#elif !defined(NDEBUG)"), pinned=2),
        Case("a continued directive: the comment ends its last line",
             rec("#if defined(QB_X) || \\", "    defined(NDEBUG)", "    int rel;", "#endif"),
             under(4, "#if defined(QB_X) || defined(NDEBUG)"), pinned=1),
        Case("a // comment already there is replaced", member("#ifndef NDEBUG // debug builds only"), unit, pinned=1),
        Case("a // comment a backslash continues onto the place is removed",
             rec("#ifndef NDEBUG // debug builds \\", "   only", "    int dbg;", "#endif"),
             under(4, "#ifndef NDEBUG"), pinned=1),
        Case("a line governed on its own", "int level{NDEBUG + 0}; // which\n", own(1, "NDEBUG"), pinned=1),
        Case("a line that names `debug`", rec("    char pad[qb::debug ? 16 : 8];"), own(3, "debug"), pinned=1),
        Case("an `assert` over two lines: the comment ends the last", fn("    assert(n", "           += 2);"),
             writes(3), pinned=1),
    ])

    name, text = base("wrong.h", " // abi-lint: allow 0123456789ab " + REASON)
    res = r.run(r.tree({"src/" + name: text}))
    want = "write: // abi-lint: allow %s " % digest(name, "#ifndef NDEBUG", "int dbg;")
    r.verdict(res.rc == 1 and want in res.out, "CAUGHT",
              "a wrong annotation's refusal prints the comment to write, the unit's digest in it", res.brief())

def digests(r: Control) -> None:
    print("the digest: what the head says it reads, and what it does not:")
    defs = ("#define QB_SEL 1\n#ifdef QB_SEL\n#define QB_ROOT 8\n#endif\n#define QB_BASE QB_ROOT\n"
            "#define QB_LIMIT QB_BASE\n")
    line = '    int dbg[QB_LIMIT]; const char *s = "a  b";'
    # the recipe, in its order: the path; the directives that select the branch; its lines; then, in the order of the
    # names, each definition of a name the lines hold, of a macro it expands through and of a macro the directives
    # that select such a definition name -- each behind those directives
    recipe = ["a.h", "#ifndef NDEBUG", line.strip(), "#define QB_BASE QB_ROOT", "#define QB_LIMIT QB_BASE",
              "#ifdef QB_SEL\n#define QB_ROOT 8", "#define QB_SEL 1"]
    head = "#ifndef NDEBUG " + allow(*recipe)
    text = defs + rec(head, line, "#endif")
    at = 9  # the line of `head` in `text`
    r.accepted("the recipe: the path, the selecting directives, the lines, the definitions of the names they hold",
               {"src/a.h": text}, pinned=1)
    stale = "what this annotation pinned changed since its reason was written"

    def moved(label: str, files: dict[str, str | bytes], path: str = "src/a.h", line_no: int = at,
              words: str = stale) -> None:
        r.refused("it moves with " + label, files, {path: [(line_no, words)]})

    def stays(label: str, files: dict[str, str | bytes]) -> None:
        r.accepted("it does not move with " + label, files, pinned=1)

    def edit(old: str, new: str) -> dict[str, str | bytes]:
        if text.count(old) != 1:
            raise CannotRun("the edit of %r did not land" % old)
        return {"src/a.h": text.replace(old, new)}

    moved("a changed line", edit("int dbg[", "long dbg["))
    moved("a character of a literal", edit('"a  b"', '"a b"'))
    moved("a line added", edit(line, line + "\n    int more;"))
    moved("a line removed", edit(line + "\n", ""), words="`abi-lint:` on a line that is no unit's place")
    moved("a changed condition", edit("#ifndef NDEBUG", "#if !defined(NDEBUG)"))
    moved("the directive respelled %:", edit("#ifndef NDEBUG", "%:ifndef NDEBUG"))
    moved("a blank between two tokens", edit("dbg[QB_LIMIT]", "dbg [QB_LIMIT]"))
    moved("a comment between two tokens", edit("dbg[QB_LIMIT]", "dbg/* which */[QB_LIMIT]"))
    moved("the header renamed", {"src/b.h": text}, path="src/b.h")
    moved("the header moved", {"src/sub/a.h": text}, path="src/sub/a.h")
    moved("a changed definition of a name it holds", edit("QB_LIMIT QB_BASE", "QB_LIMIT (QB_BASE)"))
    moved("a changed definition of a macro that one expands through, two expansions away",
          edit("QB_ROOT 8", "QB_ROOT 9"))
    moved("a changed definition of a macro the directives that select such a definition name",
          edit("QB_SEL 1", "QB_SEL 2"))
    moved("a changed directive that selects such a definition", edit("#ifdef QB_SEL", "#ifndef QB_SEL"))
    moved("such a definition put under another conditional",
          edit("#define QB_BASE QB_ROOT\n", "#ifdef QB_X\n#define QB_BASE QB_ROOT\n#endif\n"), line_no=at + 2)
    moved("a definition of a name it holds added in another header",
          {"src/a.h": text, "src/other.h": "#define QB_LIMIT 4\n"})
    moved("an #undef of a macro it expands through added in another header",
          {"src/a.h": text, "src/other.h": "#undef QB_ROOT\n"})
    stays("a comment and a blank line added among its lines", edit(line, "    // which\n\n" + line + "\n    /* and */"))
    stays("a comment added beside blanks", edit("; const", "; /* which */ const"))
    stays("a run of blanks made longer, a tab for a space",
          edit("int dbg[QB_LIMIT]; const", "int \t  dbg[QB_LIMIT];\tconst"))
    stays("blanks made longer in the directive and before its comment",
          edit("#ifndef NDEBUG //", "#ifndef  NDEBUG   //"))
    stays("the lines around the unit", edit("struct S {", "class S {"))
    stays("a definition of another name added in another header",
          {"src/a.h": text, "src/other.h": "#define QB_OTHER 4\n"})
    stays("CR LF line ends", {"src/a.h": text.replace("\n", "\r\n").encode()})
    # a second definition of a name, in a header whose path sorts first: the definitions in the order of the paths
    ordered = list(recipe)
    ordered[4:4] = ["#define QB_LIMIT 4"]
    r.accepted("a name defined in two headers: its definitions in the order of the headers' paths",
               {"src/a.h": text.replace(head, "#ifndef NDEBUG " + allow(*ordered)), "src/0.h": "#define QB_LIMIT 4\n"},
               pinned=1)
    res = r.run(r.tree({"top/a.h": text}), ".")
    r.verdict(res.rc == 1 and [(p, n) for p, n, _w in res.findings] == [("./top/a.h", at)] and stale in res.out,
              "CAUGHT", "it moves with the root the header is scanned from", res.brief())
    alone = "int level[QB_LIMIT + NDEBUG];"
    two = text + "%s %s\n" % (alone, allow("a.h", alone, *recipe[3:]))
    r.accepted("a line governed on its own: the path, the line, the definitions; two annotations under their root",
               {"src/a.h": two}, pinned=2)
    r.refused("a line governed on its own moves with a definition of a name it holds",
              {"src/a.h": two.replace("QB_LIMIT QB_BASE", "QB_LIMIT (QB_BASE)")},
              {"src/a.h": [(at, stale), (at + 4, stale)]})
    res = r.run(r.tree({"top/a.h": two}), ".")
    first = next((ln for ln in res.out.split("\n") if ln.strip()), "")
    r.verdict(res.rc == 1 and "2 of the 2 annotations read are stale at once" in first and len(res.findings) == 2,
              "CAUGHT", "most annotations stale at once: the run says first that the root is not theirs", res.brief())


def script_table(r: Control, guard: str) -> None:
    print("the script's own table, over the two files of qb it pins:")
    name = os.path.basename(guard)
    ev_dir = os.path.join(os.path.dirname(HERE), "src", "qb", "ev")
    try:
        with open(os.path.join(ev_dir, "ev.h"), encoding="utf-8") as fh:
            ev = fh.read()
        with open(os.path.join(ev_dir, "config.h.cmakein"), encoding="utf-8") as fh:
            config = fh.read()
    except OSError as exc:
        raise CannotRun("cannot read the files the script's table pins: %s" % exc)
    files = {"src/qb/ev/ev.h": ev, "src/qb/ev/config.h.cmakein": config}
    user = {"src/user.h": member("#if (EV_FEATURES) & 2")}
    stale = "that the file no longer holds under src: a stale pin never stays"
    res = r.accepted("its pins answer the file's units, and EV_FEATURES derives nothing by them",
                     dict(files, **user), pinned=2, derived=[], also="2 in the script")
    pins = sorted((n[1], n[3]) for n in res.notes if n[2])
    if len(pins) != 2:
        r.verdict(False, "CONFIRMED", "the table's two pins are listed at their places", str(res.notes))
        return
    lines = ev.split("\n")
    one = lines[pins[0][0]]  # the line under the first pin's directive: the unit's one governed line
    if ev.count(one + "\n") != 1 or "EV_FEATURES" not in one:
        raise CannotRun("line %d of ev.h is not the pinned unit's line: %r" % (pins[0][0] + 1, one))
    r.refused("a pinned line changed: the pins are stale, and EV_FEATURES derives as any macro does",
              dict(user, **{"src/qb/ev/ev.h": ev.replace(one + "\n", one + " + 0\n"),
                            "src/qb/ev/config.h.cmakein": config}),
              {name: [(0, stale), (0, stale)], "src/user.h": [under(3, "#if (EV_FEATURES) & 2")]}, at_least=True)
    r.refused("a #define of EV_FEATURES in another header: the pins are stale, it derives",
              dict(files, **{"src/user.h": "#ifdef NDEBUG\n#define EV_FEATURES 0\n#endif\n"
                             + member("#if EV_FEATURES")}),
              {name: [(0, stale), (0, stale)], "src/user.h": [under(1, "#ifdef NDEBUG"), under(6, "#if EV_FEATURES")]},
              at_least=True)
    r.refused("another macro a pinned file defines by build mode derives, its pins standing",
              dict(files, **{"src/qb/ev/ev.h": ev + "#ifdef NDEBUG\n#define QB_OWN 1\n#endif\n",
                             "src/user.h": member("#if QB_OWN")}),
              {"src/qb/ev/ev.h": [under(len(lines), "#ifdef NDEBUG")], "src/user.h": [under(3, "#if QB_OWN")]},
              derived=["QB_OWN"])
    r.refused("the file gone, its directory still under the root: each pin is stale",
              {"src/qb/ev/other.h": "int a;\n"}, {name: [(0, stale), (0, stale)]})
    r.accepted("near it: no such directory under the root, the table answers nothing", {"src/qb/other.h": "int a;\n"})
    r.refused("two files read at the pins' path: none is answered",
              {"src/qb/ev/ev.h": ev, "src/qb/ev/config.h.cmakein": config, "ctx/qb/ev/ev.h": ev},
              {name: [(0, "and 2 files are read at that path")]}, "--context", "ctx", "src", at_least=True)
    lines[pins[0][0] - 1] += " // abi-lint: allow %s %s" % (pins[0][1], REASON)
    r.refused("a unit pinned by the table and by a comment",
              {"src/qb/ev/ev.h": "\n".join(lines), "src/qb/ev/config.h.cmakein": config},
              {"src/qb/ev/ev.h": [(pins[0][0], "this unit is pinned twice")]})
    res = r.run(r.tree(files), "src/qb/ev/ev.h")
    r.verdict(res.rc == 1 and "is given as a file: it is read under its own name" in res.out and not res.notes,
              "CAUGHT", "the file given by its own path: its pins read another path, and the run says so", res.brief())


def roots_and_usage(r: Control) -> None:
    print("roots, contexts, usage and the vacuous runs:")
    clean = {"src/a.h": "int a;\n"}
    derive = "#ifndef NDEBUG\n#define QB_CHECKED 1\n#endif\n"
    use = member("#if QB_CHECKED")
    r.refused("a context is read for what it defines: a conditional on a macro it derives governs",
              {"ctx/d.h": derive, "src/u.h": use}, {"src/u.h": [under(3, "#if QB_CHECKED")]}, "--context", "ctx", "src",
              derived=["QB_CHECKED"], also="1 read as context (ctx: 1)")
    r.accepted("near it: the same root with no context read, and the run says so",
               {"ctx/d.h": derive, "src/u.h": use}, derived=[], also="no context read")
    r.accepted("a context is never judged: its units are no finding, its annotations are not read",
               {"ctx/d.h": derive + "int a; // abi-lint: allow\n", "src/a.h": "int a;\n"}, "src", "--context", "ctx",
               derived=["QB_CHECKED"])
    r.refused("a context header refused whole: its definitions go unread, an error",
              {"ctx/d.h": "int a;\n#endif\n", "src/a.h": "int a;\n"},
              {"ctx/d.h": [(0, "read as a context, so its definitions are not read")]}, "--context", "ctx", "src")
    r.refused("no path named: `src` is judged", {"src/a.h": "int a[NDEBUG];\n", "ctx/b.h": "int b;\n"},
              {"src/a.h": [own(1, "NDEBUG")]}, "--context", "ctx", also="1 header(s) scanned (src: 1)")
    r.usage("two paths to judge", {"src/a.h": "int a;\n", "inc/b.h": "int b;\n"}, "one root is judged a run", "src",
            "inc")
    r.usage("a header under the path judged and under a context", clean, "a header is one or the other", "--context",
            "src", "src")
    r.usage("a context that is no directory", clean, "a context is a directory", "--context", "src/a.h", "src")
    r.usage("a context that does not exist", clean, "no such directory: nowhere", "--context", "nowhere", "src")
    r.usage("a path that does not exist", clean, "no such path: nowhere", "nowhere")
    r.usage("an option that is none", clean, "no other option but -h", "--strict", "src")
    r.usage("--context with no value", clean, "usage:", "src", "--context")
    r.usage("--units-to whose value is an option: no file of that name is written", clean, "usage:", "--units-to",
            "--context", "src")
    r.usage("--context with an empty value", clean, "usage:", "--context", "", "src")
    r.usage("--units-to given twice", clean, "usage:", "--units-to", "u1", "--units-to", "u2", "src")
    r.usage("--units-to a file that cannot be written", clean, "cannot write the list of units", "--units-to",
            "nowhere/units.tsv", "src")
    member_text = member("#ifndef NDEBUG")
    no_header = {"src/x.cpp": member_text, "src/x.cc": member_text, "src/x.def": member_text, "src/x.inc": member_text,
                 "src/x.ixx": member_text, "src/noext": member_text, "src/x.h++": member_text,
                 "src/x.hpp.in2": member_text, "src/x.cmakein": member_text, "src/h": member_text}
    r.usage("a root that holds no header", no_header, "no headers found under src", "src")
    r.usage("an empty root", {"src/.keep": "", "other/a.h": "int a;\n"}, "no headers found under src", "src")
    left_out = {"src/%s/a.h" % d: member_text for d in LEFT_OUT}
    left_out["src/deep/tests/sub/b.h"] = member_text
    r.usage("a root whose headers all stand under a directory left out", left_out, "no headers found under src", "src")
    r.accepted("near it: one header beside them, and it alone is read", dict(left_out, **{"src/x/a.h": "int a;\n"}),
               also="1 header(s) scanned (src: 1)")
    r.accepted("near it: files that are no header, beside one", dict(no_header, **{"src/a.h": "int a;\n"}),
               also="1 header(s) scanned (src: 1)")
    r.batch("every header suffix, in any case; a directory named near one left out", [
        Case(name, member_text, under(3, "#ifndef NDEBUG"), name=name) for name in (
            "s.h", "s.hh", "s.hpp", "s.hxx", "s.tpp", "s.ipp", "s.inl", "u.H", "u.HPP", "u.Inl", "t.h.cmakein",
            "t.Hpp.CMakeIn", "vendors/a.h", "test/a.h", "tests.d/a.h", "a/b/c/d/e.h", "Vendor/a.h", ".cache/a.h")])
    res = r.run(r.tree({"src/sub/a.def": member_text}), "src/sub/a.def")
    r.verdict(res.rc == 1 and [(p, n) for p, n, _w in res.findings] == [("src/sub/a.def", 3)]
              and "is given as a file" in res.out, "CAUGHT", "a file given is read whatever its name", res.brief())
    given = rec("#ifndef NDEBUG " + allow("a.def", "#ifndef NDEBUG", "int dbg;"), "    int dbg;", "#endif")
    res = r.run(r.tree({"src/sub/a.def": given}), "src/sub/a.def")
    r.verdict(res.rc == 0 and not res.findings and res.number("pinned") == 1, "CONFIRMED",
              "a file given: its annotation is pinned under the file's own name, no directory before it", res.brief())
    res = r.run(r.tree({"src/c.h.in": "int a;\n"}), "src/c.h.in")
    r.verdict(res.rc == 1 and [(p, n) for p, n, w in res.findings if WHOLE in w] == [("src/c.h.in", 0)], "CAUGHT",
              "a template given by its path and named otherwise than .cmakein is refused whole", res.brief())
    res = r.run(r.tree(clean), "--help")
    r.verdict(res.rc == 0 and res.out.startswith("usage: ") and not res.last, "CONFIRMED", "--help prints the usage",
              res.brief())
    pinned = {"src/a.h": member("#ifndef NDEBUG " + allow("a.h", "#ifndef NDEBUG", "int dbg;"))}
    top = r.tree(pinned)
    res = r.run(top, "--units-to", "units.tsv", "src")
    try:
        with open(os.path.join(top, "units.tsv"), encoding="utf-8") as fh:
            listed = fh.read()
    except OSError:
        listed = ""
    r.verdict(res.rc == 0 and listed == "src\ta.h\t%s\t1\t%s\n" % (digest("a.h", "#ifndef NDEBUG", "int dbg;"), REASON),
              "CONFIRMED", "--units-to lists each pinned unit: root, path, digest, governed lines, reason",
              res.brief() + ", listed %r" % listed)
    # an output its reader closed is exit 2, never 0 and never 1
    top = r.tree(dict(pinned, **{"src/b.h": member_text}))
    read_end, write_end = os.pipe()
    os.close(read_end)
    try:
        res2 = r.ended([sys.executable, r.guard, "src"], top, stdout=write_end, stderr=subprocess.DEVNULL)
    finally:
        os.close(write_end)
    r.verdict(res2.returncode == 2, "CAUGHT", "an output its reader closed is exit 2", "exit %d" % res2.returncode)


def beside_the_reading(r: Control) -> None:
    """Texts that stand beside what the reading looks for: a condition of the reading taken away, one at a time, leaves
    every case above green and changes the verdict on one of these."""
    slashes = whole("a header-name holds `//`")
    r.batch("ordinary texts beside what the reading looks for", [
        Case("an indented #include whose name holds //", "  #include <a//b.h>\n", slashes),
        Case("a constant that ends in E at a line's end, an #include below it",
             "#define QB_MASK 0xFE\n#include <a//b.h>\n", slashes),
        Case("an apostrophe in an #error, an #include below it", "#error don't\n#include <a//b.h>\n", slashes),
        Case("near it: a quoted name that holds //", '#include "../qb//io.h"\n'),
        Case("near it: a quoted name that holds an apostrophe", "#include \"it's.h\"\n"),
        Case("a comment directly behind a constant that ends in E", "int q = 0xE/* NDEBUG */;\n"),
        Case("a number of two digits plus a character, then the name", "int q = 12+'a'; int level{NDEBUG};\n",
             own(1, "NDEBUG")),
        Case("a raw string directly behind a number and a comma, then the name",
             'void g() { f(1,R"(")"); int level{NDEBUG}; }\n', own(1, "NDEBUG")),
        Case("a variable named embed, first on its line", "void f(int embed) {\n    embed = 3;\n}\n"),
        Case("a division by a number, then the name", "int half = n/2; int level{NDEBUG};\n",
             own(1, "NDEBUG")),
        *[Case("a raw string of prefix %s that holds a quote, then the name" % p,
               'const auto *s = %s"x(")x"; int level{NDEBUG};\n' % p, own(1, "NDEBUG"))
          for p in ("R", "u8R", "uR", "UR", "LR")],
        Case("near it: a literal's suffix spelled as the name", "auto q = 1_DEBUG + 0x1NDEBUG;\n"),
        Case("a wide string that opens a parenthesis, then the name", 'const wchar_t *w = L"x("; int level{NDEBUG};\n',
             own(1, "NDEBUG")),
        Case("code behind a block comment that began on the line above", "int a; /* x\n y */ int level{NDEBUG};\n",
             own(2, "NDEBUG")),
        Case("a nested #ifdef that names __pragma is no pragma",
             "#ifdef NDEBUG " + allow("pr.h", "#ifdef NDEBUG", "#ifdef __pragma", "#endif", "int a;")
             + "\n#ifdef __pragma\n#endif\nint a;\n#endif\n", name="pr.h", pinned=1),
        Case("a #define that ends in `return`, a `;` on the next line", "#ifdef NDEBUG\n#define QB_R return\n;\n#endif\n",
             closed(1, 2, "under `#ifdef NDEBUG`", "returns")),
        Case("a governed #error whose text says `return a value`",
             "#ifdef NDEBUG\n#error this function must return a value\n#endif\n", under(1, "#ifdef NDEBUG")),
        Case("a blank line inside an `assert` that writes is not in its digest",
             fn("    assert(n == 1 &&", "", "           ++n); " + allow("bl.h", "assert(n == 1 &&", "++n);")),
             name="bl.h", pinned=1),
        Case("a branch that holds a pragma and a name CMake defines: the pragma is said",
             "#ifdef NDEBUG\n#pragma pack(1)\nint a = QB_C;\n#endif\n",
             closed(1, 2, "under `#ifdef NDEBUG`", "pragma")),
        Case("the template that defines it", "#pragma once\n#cmakedefine QB_C\n", name="tc.h.cmakein"),
        Case("a template's #pragma once defines no `once`",
             "#ifdef NDEBUG " + allow("on.h", "#ifdef NDEBUG", "int once;") + "\nint once;\n#endif\n", name="on.h",
             pinned=1),
        Case("a template's conditional whose own line holds an @VAR@",
             "#if defined(NDEBUG) && @QB_FLAG@\nint a;\n#endif\n",
             closed(1, 1, "under `#if defined(NDEBUG) && @QB_FLAG@`", "cmake"), name="tv.h.cmakein"),
    ])
    r.batch("texts a compiler takes and few headers hold", [
        Case("a name that ends in R behind a `$`, before a string", 'const char *s = $R"x(";\nint level{NDEBUG};\n',
             own(2, "NDEBUG")),
        Case("a string's suffix named R", 'auto a = "x"R;\nint b;\n'),
        Case("a # inside a line of code no compiler reads", "#if 0\nx # include <a//b.h>\n#endif\n"),
        Case("__has_include outside a directive, in code no compiler reads",
             "#if 0\nint q = __has_include(<a//b.h>);\n#endif\n"),
        Case("a string behind R that is no raw string, in code no compiler reads",
             '#if 0\nconst char *s = R"a b"; int level{NDEBUG};\n#endif\n', own(2, "NDEBUG")),
        Case("an #include never closed on its line, a `>` below it",
             "#if 0\n#include <a\nint level{NDEBUG}; bool more = 1 > 0;\n#endif\n", own(3, "NDEBUG")),
        Case("a number whose exponent's sign is followed by a prefix, as a macro's argument",
             'const char *q{QB_S(0xE+R"("NDEBUG")")};\n', own(1, "NDEBUG")),
        Case("a blank as a character directly behind a digit, a string directly behind it",
             "const char *q = QB_S(1' '\"x\"); int level{NDEBUG};\n", own(1, "NDEBUG")),
        Case("a backslash that ends the file's last line", "int level{NDEBUG} \\\n", own(1, "NDEBUG")),
        Case("the name behind an #else, which a compiler reads past", "#ifdef QB_X\nint a;\n#else NDEBUG\nint b;\n#endif\n"),
        Case("the name behind an #undef's, which a compiler reads past",
             "#undef QB_U NDEBUG\n#ifdef QB_U\nint a;\n#endif\n"),
        Case("a #cmakedefine in a header that is no template, in lines no compiler reads",
             "#if 0\n#cmakedefine QB_P\n#endif\n#ifdef NDEBUG "
             + allow("cm.h", "#ifdef NDEBUG", "int a = QB_P;") + "\nint a = QB_P;\n#endif\n", name="cm.h", pinned=1),
        Case("a template's #undef with an @VAR@ behind it", "#undef QB_V @QB_W@\n", name="tu.h.cmakein"),
        Case("the name it undefines is no name CMake defines",
             "#ifdef NDEBUG " + allow("un.h", "#ifdef NDEBUG", "int a = QB_V;", "#undef QB_V @QB_W@")
             + "\nint a = QB_V;\n#endif\n", name="un.h", pinned=1),
        Case("a nested conditional that governs and names __COUNTER__: one refusal, the outer's",
             "#ifdef NDEBUG\n#if DEBUG + __COUNTER__\nint a;\n#endif\n#endif\n",
             closed(1, 2, "under `#ifdef NDEBUG`", "counter")),
    ])
    r.batch("texts no compiler takes: the scan ends, and says what it says of the rest", [
        Case("two backslashes at the end of an unclosed literal, a blank line below",
             "#error don't\\\\\n\nint level{NDEBUG};\n", own(3, "NDEBUG")),
        Case("a quote behind a number, the file's last character", "#error 6'"),
        Case("a raw string never closed", 'const char *s = R"(abc\nint level{NDEBUG};\n'),
        Case("an `assert` never closed", "void f(int n) {\n    assert(++n", writes(2)),
        Case("a comment that holds a conditional, then one never closed: the first refusal is said",
             "/*\n#ifdef QB_X\n*/\n#if QB_Y\nint a;\n", whole("line 2 begins with a conditional's directive")),
    ])
    r.refused("a macro defined as itself in a governed branch: the scan ends",
              {"src/a.h": "#ifdef NDEBUG\n#define QB_L QB_L\n#endif\n"}, {"src/a.h": [under(1, "#ifdef NDEBUG")]},
              derived=["QB_L"])
    r.refused("a header refused whole derives nothing",
              {"src/a.h": "#ifdef NDEBUG\n#define QB_Z 1\n", "src/b.h": "#ifdef QB_Z\nint z;\n#endif\n"},
              {"src/a.h": [whole("line 1: a conditional never closed")]}, derived=[])
    r.accepted("--units-to before --context, the order the usage line prints",
               {"src/a.h": "int a;\n", "ctx/b.h": "int b;\n"}, "--units-to", "u.tsv", "--context", "ctx", "src")
    r.usage("an empty path", {"src/a.h": "int a;\n"}, "no other option but -h", "")
    top = r.tree({"src/a.h": "int level{NDEBUG}; // caf\u00e9\n"})
    kept, r.env = r.env, {k: v for k, v in r.env.items() if k != "PYTHONUTF8"}
    r.env.update(PYTHONIOENCODING="ascii")
    try:
        res = r.run(top)
    finally:
        r.env = kept
    r.verdict(res.rc == 1 and len(res.findings) == 1, "CAUGHT", "a line that is not ASCII, the output's encoding ASCII",
              res.brief())
    if os.name == "posix":
        top = r.tree({"src/a.h": "int a;\n"})
        res2 = r.ended(["/bin/sh", "-c", 'exec "$@" >&-', "sh", sys.executable, r.guard, "src"], top,
                       capture_output=True)
        r.verdict(res2.returncode == 2, "CAUGHT", "a clean tree, the output closed: exit 2, never a pass",
                  "exit %d: %s" % (res2.returncode, res2.stderr[-200:]))
    else:
        r.skip("a clean tree, the output closed: exit 2, never a pass", "no shell to close it")


def what_is_said(r: Control) -> None:
    """The words a reader acts on: where the comment goes, what the lines are, which advice closes the run."""
    print("what a run says beside its findings:")
    comments, rewriting = "A line a build mode alone compiles is refused", "A finding that prints no comment to write"
    r.said("a refusal a comment answers: the advice on comments, and no other", {"src/a.h": "int level{NDEBUG};\n"},
           (comments, "to keep it, end line 1 with: "), absent=(rewriting,))
    r.said("a refusal no comment answers: the advice on rewriting, and no other",
           {"src/a.h": "#ifdef NDEBUG\n#pragma pack(1)\n#endif\n"}, (rewriting,), absent=(comments, "to keep it"))
    r.said("a header refused whole alone: the advice on rewriting, and no other", {"src/a.h": "int a;\n#endif\n"},
           (rewriting,), absent=(comments, "to keep it"))
    r.said("a context's header refused whole alone: the same",
           {"src/a.h": "int a;\n", "ctx/d.h": "int a;\n#endif\n"}, (rewriting,), "--context", "ctx", "src",
           absent=(comments, "to keep it"))
    r.said("a // comment on another line leaves the place's instruction alone",
           {"src/a.h": "// top\nint level{NDEBUG};\n"}, ("to keep it, end line 2 with: ",))
    r.said("a block comment that ends the place is not replaced", {"src/a.h": "int level{NDEBUG}; /* why */\n"},
           ("to keep it, end line 1 with: ",))
    r.said("a // comment that ends the place, begun on it, is replaced", {"src/a.h": "int level{NDEBUG}; // why\n"},
           ("to keep it, replace the `//` comment that ends line 1 with: ",))
    r.said("a line that names a macro and whose `assert` writes: both are said",
           {"src/a.h": fn("    int x{NDEBUG}; assert(++n);")},
           ("a line that names `NDEBUG`: it expands, or selects, differently by build mode, and whose `assert` argument "
            "writes",))
    r.said("an #error is no code: `debug` in it is not named", {"src/a.h": "#error NDEBUG debug\n"},
           ("a line that names `NDEBUG`: it expands",))
    r.said("the lines of a refused branch are shown", {"src/a.h": "#ifdef NDEBUG\nint a;\n#endif\n"},
           ("     2 | int a;",), absent=("     1 | #ifdef NDEBUG",))
    r.said("a refused directive with no line under it is shown", {"src/a.h": "#if NDEBUG + __COUNTER__\n#endif\n"},
           ("     1 | #if NDEBUG + __COUNTER__",))
    r.said("a line end that is a carriage return: its escape", {"src/a.h": "int a;\rint b;\n"}, ("escape, `\\r`",))
    r.said("a line end that is U+0085: its escape", {"src/a.h": "int a;\u0085int b;\n"}, ("escape, `\\u0085`",))
    # A digest written out: one asked for otherwise would void the pins a header already holds.
    r.said("code behind a block comment that began above: its own line is shown, and its digest asked for",
           {"src/a.h": "int a; /* x\n y */ int level{NDEBUG};\n"},
           ("     2 |  y */ int level{NDEBUG};", "abi-lint: allow 862838137811 "), absent=("     1 | int a;",))
    r.said("a backslash that ends the file's last line: the digest of that line alone",
           {"src/a.h": "int level{NDEBUG} \\\n"}, ("abi-lint: allow 9fbf746171cf ",))
    pinned = "#ifndef NDEBUG " + allow("a.h", "#ifndef NDEBUG", "int dbg;")
    alone = "int level{NDEBUG};"
    r.said("a pinned unit is listed with its lines, and a branch's with its directive",
           {"src/a.h": member(pinned), "src/b.h": "%s %s\n" % (alone, allow("b.h", alone))},
           ("1 governed line(s) (4-4) under `#ifndef NDEBUG`: " + REASON, "1 governed line(s) (1-1): " + REASON,
            "0 derived macro(s)."), exit_code=0)
    stale = "are stale at once"
    old = member("#ifndef NDEBUG // abi-lint: allow 0123456789ab " + REASON)
    r.said("one annotation stale alone is no word on the root", {"src/x.h": old}, ("1 finding(s)",), absent=(stale,))
    r.said("two stale beside three that stand are no word on the root", dict(
        {"src/x.h": old, "src/y.h": old}, **{"src/%s.h" % n: member("#ifndef NDEBUG " + allow(
            n + ".h", "#ifndef NDEBUG", "int dbg;")) for n in "abc"}), ("2 finding(s)",), absent=(stale,))
    r.said("nor are two stale beside two that stand", dict({"src/x.h": old, "src/y.h": old}, **{
        "src/%s.h" % n: member("#ifndef NDEBUG " + allow(n + ".h", "#ifndef NDEBUG", "int dbg;")) for n in "ab"}),
           ("2 finding(s)",), absent=(stale,))
    if os.name != "posix":
        r.skip("the system's own words on what cannot be read", "another system's words")
        return

    def because(number: int) -> str:
        return ": %s\n" % os.strerror(number)

    r.usage("a list of units that cannot be written: the system's reason, once", {"src/a.h": "int a;\n"},
            "to nowhere/units.tsv" + because(errno.ENOENT), "--units-to", "nowhere/units.tsv", "src")
    top = r.tree({"src/a.h": "int a;\n"})
    os.symlink("round.h", os.path.join(top, "src", "round.h"))
    res = r.run(top)
    r.verdict(res.rc == 2 and "src/round.h is" + because(errno.ELOOP) in res.out, "CAUGHT",
              "a link to itself: the system's reason, once", res.brief())


def own_table(r: Control, guard: str) -> None:
    """The script's table with rows of this control's own, in a copy of the guard: what each row does, on texts made
    for it."""
    print("the script's own table, with rows made here:")
    with open(guard, encoding="utf-8") as fh:
        source = fh.read()
    table = re.compile(r"^PINNED_IN_SCRIPT = \(\n.*?^\)\n", re.S | re.M)
    if len(table.findall(source)) != 1 or 'NOT_DERIVED = ("EV_FEATURES",)' not in source:
        raise CannotRun("the guard's table is not where this control reads it")
    name = os.path.basename(guard)
    body = "#ifdef NDEBUG\n%s\n#endif\n"
    defines = "#define EV_FEATURES (NDEBUG + 1)"
    x, y = body % defines, body % "int y;"
    row_x = ("a/x.h", digest("a/x.h", "#ifdef NDEBUG", defines, "#ifdef NDEBUG\n" + defines))
    row_y = ("a/y.h", digest("a/y.h", "#ifdef NDEBUG", "int y;"))
    pack = ("a/p.h", digest("a/p.h", "#ifdef NDEBUG", "#pragma pack(1)"))
    flat = ("x.h", digest("x.h", "#ifdef NDEBUG", "int x;"))
    user = {"src/user.h": "#ifdef EV_FEATURES\nint u;\n#endif\n"}

    def with_rows(*rows: tuple[str, str]) -> None:
        r.guard = os.path.join(r.work, "table", name)
        os.makedirs(os.path.dirname(r.guard), exist_ok=True)
        with open(r.guard, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(table.sub(lambda _m: "PINNED_IN_SCRIPT = (\n%s)\n" % "".join(
                "    (%r, %r, %r),\n" % (path, d, REASON) for path, d in rows), source))

    kept = r.guard
    try:
        with_rows(row_x, row_y)
        r.accepted("two files pinned: the rows of one ask nothing of the other, and its macro derives nothing, even "
                   "defined by a build-mode macro", dict({"src/a/x.h": x, "src/a/y.h": y}, **user), pinned=2,
                   derived=[])
        with_rows(row_x)
        r.refused("two files at a row's path: the row answers neither",
                  {"src/a/x.h": x, "ctx/a/x.h": x.replace("+ 1", "+ 2")},
                  {name: [(0, "and 2 files are read at that path"), (0, "a stale pin never stays")],
                   "src/a/x.h": [under(1, "#ifdef NDEBUG")]}, "--context", "ctx", "src")
        rewriting = "A finding that prints no comment to write"
        r.said("two files at a row's path, both read as contexts: a finding of its own, answered by a rewriting",
               {"src/z.h": "int z;\n", "one/a/x.h": x, "two/a/x.h": x},
               ("and 2 files are read at that path", "check-abi-macro-split: 1 finding(s) in", rewriting), "--context",
               "one", "--context", "two", "src")
        with_rows(flat)
        r.said("a row that answers no unit, alone: the same", {"src/y.h": "int y;\n"},
               ("a stale pin never stays", "check-abi-macro-split: 1 finding(s) in", rewriting))
        with_rows(pack)
        r.refused("a row that pins a line no reason answers: the line is refused, the row is not stale",
                  {"src/a/p.h": body % "#pragma pack(1)"},
                  {"src/a/p.h": [closed(1, 2, "under `#ifdef NDEBUG`", "pragma")]})
        with_rows(flat)
        r.accepted("a row whose path has no directory answers the file under a root", {"src/x.h": body % "int x;"},
                   pinned=1)
        r.refused("the same file given by its path is read under no root: the row does not answer it",
                  {"src/x.h": body % "int x;"}, {"src/x.h": [under(1, "#ifdef NDEBUG")]}, "src/x.h")
    finally:
        r.guard = kept


def links_and_permissions(r: Control) -> None:
    print("links and what cannot be read:")
    member_text = member("#ifndef NDEBUG")
    top = r.tree({"src/real/a.h": member_text, "src/b.h": "int b;\n"})
    try:  # `build` is read before `real`, the directory it names
        os.symlink("real", os.path.join(top, "src", "build"), target_is_directory=True)
        os.symlink("b.h", os.path.join(top, "src", "c.h"))
    except (OSError, NotImplementedError, AttributeError) as exc:
        for label in ("a link named `build` does not hide the directory it names",
                      "a link to a directory left out stays left out", "a link back up the tree is not followed round",
                      "a link to nothing is an error", "a link to nothing, whose name is no header's, is an error"):
            r.skip(label, "no link can be made here: %s" % exc)
    else:
        res = r.run(top)
        r.verdict(res.rc == 1 and [(p, n) for p, n, _w in res.findings] == [("src/real/a.h", 3)]
                  and res.number("headers") == 2, "CAUGHT",
                  "a link named `build` does not hide the directory it names; a file two names reach is read once",
                  res.brief() + ", %d header(s)" % res.number("headers"))
        top = r.tree({"src/a.h": "int a;\n", "src/vendor/kept/b.h": member_text, "outside/c.h": member_text})
        os.symlink(os.path.join("vendor", "kept"), os.path.join(top, "src", "inside"), target_is_directory=True)
        os.symlink(os.path.join("..", "outside"), os.path.join(top, "src", "reached"), target_is_directory=True)
        res = r.run(top)
        r.verdict(res.rc == 1 and [(p, n) for p, n, _w in res.findings] == [("src/reached/c.h", 3)]
                  and res.number("headers") == 2, "CAUGHT",
                  "a link to a directory left out stays left out; one to a directory outside the root is read under "
                  "the link's name", res.brief() + ", %d header(s)" % res.number("headers"))
        top = r.tree({"src/sub/a.h": member_text})
        os.symlink("..", os.path.join(top, "src", "sub", "up"), target_is_directory=True)
        res = r.run(top)
        r.verdict(res.rc == 1 and [(p, n) for p, n, _w in res.findings] == [("src/sub/a.h", 3)]
                  and res.number("headers") == 1, "CAUGHT", "a link back up the tree is not followed round",
                  res.brief() + ", %d header(s)" % res.number("headers"))
        top = r.tree({"src/a.h": "int a;\n"})
        os.symlink("nothing.h", os.path.join(top, "src", "gone.h"))
        res = r.run(top)
        r.verdict(res.rc == 2 and "a link to nothing" in res.out, "CAUGHT", "a link to nothing is an error",
                  res.brief())
        top = r.tree({"src/a.h": "int a;\n", "LICENSE": "x\n"})
        os.symlink("../LICENSE", os.path.join(top, "src", "LICENSE"))
        res = r.run(top)
        r.verdict(res.rc == 0 and res.number("headers") == 1, "CONFIRMED",
                  "a link to a file that is no header is passed over", res.brief())
        top = r.tree({"src/a.h": "int a;\n"})
        os.symlink("nothing", os.path.join(top, "src", "sub"))
        res = r.run(top)
        r.verdict(res.rc == 2 and "a link to nothing" in res.out, "CAUGHT",
                  "a link to nothing, whose name is no header's, may have been a directory: an error", res.brief())
    if hasattr(os, "mkfifo"):
        top = r.tree({"src/a.h": "int a;\n"})
        os.mkfifo(os.path.join(top, "src", "pipe"))
        res = r.run(top)
        r.verdict(res.rc == 0 and res.number("headers") == 1, "CONFIRMED",
                  "a pipe whose name is no header's is passed over", res.brief())
        os.mkfifo(os.path.join(top, "src", "b.h"))
        res = r.run(top)
        r.verdict(res.rc == 2 and "or no file" in res.out, "CAUGHT", "a pipe with a header's name is an error",
                  res.brief())
    else:
        r.skip("a pipe with a header's name is an error", "no pipe has a name here")
    if os.name != "posix" or os.geteuid() == 0:
        r.skip("a file and a directory that cannot be read are errors", "this user reads every file")
        return
    top = r.tree({"src/a.h": "int a;\n", "src/locked.h": "int b;\n"})
    os.chmod(os.path.join(top, "src", "locked.h"), 0)
    try:
        res = r.run(top)
    finally:
        os.chmod(os.path.join(top, "src", "locked.h"), 0o600)
    r.verdict(res.rc == 2 and "cannot read src/locked.h: %s\n" % os.strerror(errno.EACCES) in res.out, "CAUGHT", "a file that cannot be read is an error",
              res.brief())
    top = r.tree({"src/a.h": "int a;\n", "src/locked/b.h": "int b;\n"})
    os.chmod(os.path.join(top, "src", "locked"), 0)
    try:
        res = r.run(top)
    finally:
        os.chmod(os.path.join(top, "src", "locked"), 0o700)
    r.verdict(res.rc == 2 and "cannot list the directory src/locked: %s\n" % os.strerror(errno.EACCES) in res.out, "CAUGHT",
              "a directory that cannot be listed is an error", res.brief())


def census(root: str) -> tuple[int, int, int]:
    """Another reader's count of a root: its headers and their templates outside the directories left out, each file
    once whatever names reach it, a link's target too; the `abi-lint: allow` comments they hold; the links met. What is
    no file to read -- a link to nothing, a pipe -- ends the control by its name: nothing is opened that may not end."""
    marker = re.compile(rb"//[ \t]*abi-lint[ \t]*:[ \t]*allow[ \t]+[0-9a-f]{12}(?![0-9A-Za-z_])")
    files: set[str] = set()
    walked: set[str] = set()
    links, top = 0, os.path.realpath(root)
    todo = [root]
    while todo:
        at = todo.pop()
        real = os.path.realpath(at)
        inside = os.path.relpath(real, top) if (real + os.sep).startswith(top + os.sep) else os.path.basename(at)
        if real in walked or set(inside.split(os.sep)) & set(LEFT_OUT):
            continue
        walked.add(real)
        for name in os.listdir(at):
            path = os.path.join(at, name)
            links += os.path.islink(path)
            if os.path.isdir(path):
                todo.append(path)
                continue
            low = name.lower()
            stem = next((low[:-len(t)] for t in TEMPLATES if low.endswith(t)), low)
            if not stem.endswith(SUFFIXES):
                continue
            if not os.path.isfile(path):
                raise CannotRun("the count of the tree's headers cannot read %s: a link to nothing, or no file" % path)
            files.add(os.path.realpath(path))
    comments = 0
    for path in files:
        with open(path, "rb") as fh:
            comments += len(marker.findall(fh.read()))
    return len(files), comments, links


def counted_alike(r: Control) -> None:
    print("the count made here, over trees with links:")
    text = "int a;\n"
    for label, files, links, want in (
            ("no link", {}, {}, 2),
            ("a header that is a link to a file outside", {"far.h": text}, {"link.h": "../far.h"}, 3),
            ("a header that is a link to one counted", {}, {"link.h": "a.h"}, 2),
            ("a header that is a link into a directory left out", {"src/vendor/v.h": text}, {"link.h": "vendor/v.h"}, 3),
            ("a link to a directory outside", {"far/f.h": text}, {"more": "../far"}, 3),
            ("a link to a directory of the tree, named as one left out", {}, {"build": "sub"}, 2),
            ("a link to a directory left out", {"src/vendor/v.h": text}, {"more": "vendor"}, 2),
            ("a link up the tree", {}, {"sub/up": ".."}, 2)):
        top = r.tree({"src/a.h": text, "src/sub/b.hpp": text, "src/tests/t.h": text, **files})
        try:
            for name, target in links.items():
                os.symlink(target, os.path.join(top, "src", name))
        except (OSError, NotImplementedError, AttributeError) as exc:
            r.skip("counted alike: " + label, "no link can be made here: %s" % exc)
            continue
        headers, _comments, met = census(os.path.join(top, "src"))
        res = r.run(top)
        r.verdict(res.rc == 0 and headers == res.number("headers") == want and met == len(links), "CONFIRMED",
                  "counted alike: " + label, "%d counted here, %d link(s); %s" % (headers, met, res.brief()))
    for label, make in (("a link to nothing", lambda path: os.symlink("nothing.h", path)),
                        ("a pipe", getattr(os, "mkfifo", None))):
        if make is None:
            r.skip("a header that is %s ends the count" % label, "no pipe has a name here")
            continue
        top = r.tree({"src/a.h": text})
        try:
            make(os.path.join(top, "src", "b.h"))
        except OSError as exc:
            r.skip("a header that is %s ends the count" % label, "none can be made here: %s" % exc)
            continue
        try:
            census(os.path.join(top, "src"))
            said = "counted"
        except CannotRun as why:
            said = str(why)
        r.verdict("cannot read" in said and "b.h" in said, "CAUGHT", "a header that is %s ends the count" % label, said)


def inventory(r: Control) -> None:
    """Every macro that a compiler found here defines otherwise under one of MODES than under none is one of the
    guard's: its list says what compilers do, so compilers are asked."""
    print("what the compilers here define otherwise by build mode:")
    found = {}
    for where in os.environ.get("PATH", "").split(os.pathsep):
        for name in sorted(os.listdir(where)) if os.path.isdir(where) else ():
            path = os.path.join(where, name)
            if COMPILERS.match(name) and os.access(path, os.X_OK):
                found.setdefault(os.path.realpath(path), path)
    source = "#include <version>\n#include <vector>\n"

    def defined(path: str, options: str) -> dict[str, str] | None:
        res = child([path, "-std=c++20", *options.split(), "-dM", "-E", "-x", "c++", "-"], LIMIT, input=source,
                    capture_output=True, text=True)
        rows = [line.split(" ", 2)[1:] for line in res.stdout.split("\n") if line.startswith("#define ")]
        return {row[0].split("(")[0]: " ".join(row) for row in rows} if res.returncode == 0 else None

    asked: list[dict[str, str]] = []
    for path in found.values():
        plain = defined(path, "")
        if plain is None:
            r.skip("the macros of %s" % path, "it does not compile a C++20 unit here")
            continue
        if plain in asked:  # another name of the same compiler
            continue
        asked.append(plain)
        differs: dict[str, str] = {}
        for options in MODES:
            here = defined(path, options)
            if here is not None:  # an option the compiler has not
                for name in here.keys() | plain.keys():
                    if here.get(name) != plain.get(name):
                        differs.setdefault(name, options)
        r.verdict({"NDEBUG", "__OPTIMIZE__"} <= set(differs), "CONFIRMED",
                  "%s defines NDEBUG and __OPTIMIZE__ by its options" % path, ", ".join(sorted(differs)))
        top = r.tree({"src/%04d.h" % k: member("#ifdef " + name) for k, name in enumerate(sorted(differs))})
        res = r.run(top)
        refused = {p for p, _n, _w in res.findings}
        missing = ["%s (%s)" % (name, differs[name]) for k, name in enumerate(sorted(differs))
                   if "src/%04d.h" % k not in refused]
        r.verdict(not missing, "CAUGHT", "each of the %d macros %s defines otherwise by a build mode's options governs" % (
            len(differs), path), "not one of the guard's: " + ", ".join(missing))
    if not asked:
        r.skip("the macros a compiler defines by build mode", "no compiler here")


def own_tree(r: Control, root: str) -> None:
    print("the tree's own run (%s):" % root)
    if not os.path.isdir(root):
        raise CannotRun("no such directory: %s" % root)
    headers, comments, links = census(root)
    res = r.run(os.path.dirname(os.path.abspath(root)), os.path.basename(os.path.abspath(root)))
    detail = "%s; counted here: %d header(s), %d annotation(s), %d link(s)" % (res.last or res.brief(), headers,
                                                                              comments, links)
    r.verdict(res.rc in (0, 1) and headers > 0 and res.number("headers") == headers, "CONFIRMED",
              "the headers the guard scanned are the headers counted here (%d)" % headers, detail)
    if res.rc == 0:
        r.verdict(res.number("pinned") - res.number("script") == comments
                  and res.number("script") == sum(n[2] for n in res.notes), "CONFIRMED",
                  "the units it pins by a comment are the annotations counted here (%d)" % comments, detail)
    else:  # the guard's own run says what: this control holds the counts, not the tree's verdict
        r.skip("the units it pins by a comment are the annotations counted here", "the run has findings")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--guard", default=os.path.join(HERE, GUARD_NAME), help="the guard to control (default: the one "
                                                                             "beside this file)")
    ap.add_argument("--tree", default=os.path.join(os.path.dirname(HERE), "src"),
                    help="the root of the last case (default: this repository's `src`)")
    ap.add_argument("--verbose", action="store_true", help="print every case")
    args = ap.parse_args()
    guard = os.path.abspath(args.guard)
    if not os.path.isfile(guard):
        print("%s: no such guard: %s" % (PROG, guard), file=sys.stderr)
        return 2
    work = tempfile.mkdtemp(prefix="abi-macro-split-selftest-")
    try:
        r = Control(guard, work, args.verbose)
        governing(r)
        governed_lines(r)
        derived_macros(r)
        on_its_own(r)
        no_reason_answers(r)
        refused_whole(r)
        annotations(r)
        digests(r)
        script_table(r, guard)
        roots_and_usage(r)
        beside_the_reading(r)
        what_is_said(r)
        own_table(r, guard)
        links_and_permissions(r)
        counted_alike(r)
        inventory(r)
        own_tree(r, args.tree)
        r.verdict(r.runs > 0 and not r.miscounted, "CONFIRMED", "every run's own numbers are those of the lines it "
                  "printed (%d runs)" % r.runs, "%d are not: %s" % (len(r.miscounted), r.miscounted[:3]))
        total = r.caught + r.confirmed + len(r.missed)
        print("%s: %d CAUGHT, %d CONFIRMED, %d SKIPPED, %d MISSED of %d case(s)" % (
            PROG, r.caught, r.confirmed, r.skipped, len(r.missed), total + r.skipped))
        return 1 if r.missed else 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


def run() -> int:
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except AttributeError:  # pragma: no cover
        pass
    try:
        return main()
    except CannotRun as exc:
        print("%s: could not run: %s" % (PROG, exc), file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(bounded(run, 900))
