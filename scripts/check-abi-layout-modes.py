#!/usr/bin/env python3
"""check-abi-layout-modes.py -- the compiled oracle: no build-mode macro changes a record's layout.

WHY THIS EXISTS
---------------
qb's headers must not change a class's LAYOUT with a build-mode macro (`NDEBUG`, `_DEBUG`, `DEBUG`): a
library compiled in one mode and a consumer in another then disagree on every object that crosses between
them -- the 2026-08 `qb::Event::id_type` split moved `Event::dest` from byte 8 to byte 16. `NDEBUG` is no part
of a library's identity: a consumer sets it from its own `CMAKE_BUILD_TYPE`, and nothing makes it agree with
how the installed archive was built.

`check-abi-macro-split.py` reads the headers' TEXT for the shapes that do that. Five review rounds (Huly
QB-1284) each found shapes it reads wrongly: a reader of C++ text is not a compiler. This script asks the
compiler. It compiles ONE translation unit of the given headers once per build mode and compares the layout
clang computed for every record, record by record, and the underlying type of every enumeration a record
holds. It is the completeness authority for those layouts; the text reader stays the early warning,
line-precise, for what no layout shows (below).

HOW IT READS
------------
Five modes: release (`-DNDEBUG`), plain (none), `_DEBUG` (`-D_DEBUG`), `DEBUG` (`-DDEBUG`) and `_DEBUG+DEBUG`
(both, as Windows and Xcode Debug builds often have them), each with the other build-mode macros undefined
-- the macros `check-abi-macro-split.py` names. Each mode runs

    <compiler> <flags> -D.../-U... -fsyntax-only -w -Xclang -fdump-record-layouts-complete
               -Xclang -fdump-record-layouts-canonical -x c++ -

on a TU of `#include <header>` lines, and clang prints the layout of every complete record of the TU: its
size, data size and alignment, every base and every member at its offset with its CANONICAL type -- an alias
printed as the type it names, so a member whose alias widens prints another type even where the next
member's alignment absorbs the width -- and the layouts of the bases and members held by value inside it. A
record is keyed by its name as clang prints it, template arguments included (`struct std::array<int, 5>`),
a lambda's closure by its place (`class (lambda at qb/io/async/listener.h:931:39)`). clang prints a
function's local class without its function (`struct Busy`): two local classes of one name share a key, and
the layouts under one key are compared as a MULTISET -- a change in either is a difference, since a layout
carries each member's name and type, and only two of them trading their exact layouts between modes would
compare equal.

An enumeration prints by its name alone (`enum qb::level l`), its underlying type nowhere: a second compile
per mode appends a PROBE for every enumeration a record present in every mode holds by value --
`template struct qb_abi_enum_probe<enum qb::level>;`, a record of the underlying type, the enumeration and a
`char` (explicit instantiation, so a private nested enumeration is named too) -- and the probe is compared as
any record: its underlying type, size and alignment, mode against mode. An enumeration clang names without
a spelling (`enum (unnamed at ...)`, one in a function) is not probed: the run counts and lists it, and a
probe that does not compile is dropped, listed the same way, before the second compile runs again.

The flags are the caller's -- a target's include directories, definitions and options -- and each mode's
own `-D`/`-U` of the three macros come after them: the `-DNDEBUG` of CMake's Release flags is undone in
every mode but release. `-w` comes after them too: a warning is no layout, and under it `-Werror`,
`-Werror=...` and `-pedantic-errors` fail nothing (measured). Several `-arch` (an Apple universal build):
the driver reads the TU from stdin for the first architecture only, so the run is made once per
architecture, each with its own control, and fails when one does.

WHAT IS A FINDING
-----------------
  * Every record present in every mode whose layouts differ -- whoever owns it: qb's own, a vendored
    library's (`uuids::uuid` is the public `qb::uuid`, returned by value from the library; nanolog's
    `NanoLogLine` is built inline by `QB_LOG_*` in the consumer and read by the library), the standard
    library's, a C structure, a local class or a lambda's closure of an inline function (a static of one is
    one object per program). A record of another namespace is named with the records that hold it by value
    -- as a base or a member, an array of it, at any depth --, and an enumeration's probe with the records
    that hold the enumeration.
  * A record of a project namespace (`--namespace`; qb's call names `qb`, `nanolog`, `ska` and `uuids` --
    every namespace qb and the three qbm modules declare is `qb` or nested in it, and the three others are
    the vendored libraries qb ships) whose OWN name -- its keyword and template arguments taken off -- is in
    one of them, and that exists in some modes only: a shipped header declares a type in one build mode
    alone. A template's specialization is the exception the run measures rather than assumes: the second
    compile instantiates it in every mode (`template struct qb_abi_record_probe<struct qb::checked<int>>;`)
    and compares it there -- one that only an `assert` instantiates splits nothing when its layout is the
    same in every mode, and is then no finding.
  * Counted, not reported: a record of another namespace that exists in some modes only -- the standard
    library instantiates its traits in the modes without `NDEBUG` alone (assert's machinery: 15 on qb's tree,
    `std::__is_val_expr<class std::shared_ptr<class qb::CircuitBreaker> >` among them); a record one mode
    never has holds no object of the other mode's -- and an enumeration not probed (above).

WHAT IT DOES NOT SEE
--------------------
  * a VTABLE is NOT compared: clang lays one out only when code generation needs it. Measured on qb's
    five umbrella headers (a TU with 205 dynamic records, 42 of them in `qb::`): `-Xclang
    -fdump-vtable-layouts` dumps none under `-fsyntax-only`, 7 under `-emit-llvm` and 128 under `-emit-llvm
    -femit-all-decls` -- 36 of them for a class of `qb::`, not every one, in 2.7 times the time. A virtual
    function added under a conditional to a class that has no other one adds the vtable pointer, a layout,
    and is seen; one added to a class that already has a vtable moves no byte of the record and is not:
    `check-abi-macro-split.py`'s rule 5 is that guard;
  * a template the headers never instantiate: it has no layout until something does (the text reader reads
    its text);
  * an enumeration that no record of every mode holds by value (one passed by value to a function only),
    and one that is not probed (above);
  * a header that is not in the TU, a combination of macros that is none of the five modes (`NDEBUG` with
    `DEBUG`), and a layout chosen by anything but the three macros -- the configuration's capabilities
    (`QB_HAS_SSL`, ...) are the ABI fingerprint's axes;
  * what is no layout: a function's signature or body (`assert`), a static member, an inline variable.

THE POSITIVE CONTROL
--------------------
Before the headers, every run compiles a planted fixture in the same five modes, with the same compiler and
flags, through the same two compiles and the same compare. For each of the three macros: a member, a base,
a virtual function (the class's only one), an alignment, an alias whose width the next member's alignment
absorbs, an enumeration's underlying type absorbed the same way, an enumeration's underlying type and one
widened by an enumerator (each with a member behind it), a class template instantiated by a member, a
record that exists under the conditional only, a template that only that mode instantiates with a member
under it, a record of another namespace held as a member and one held as a base, one held by nothing, one
instantiated with a project type, a local class, two local classes of one name and a lambda's capture --
each under a conditional on that macro; an alias and an enumeration selected through a constant derived
from `NDEBUG` (as `qb::debug` is); and a member under `_DEBUG` and `DEBUG` together. Every planted record
must be named, for the reason planted, as differing in exactly the modes its conditional selects; a twin
whose conditional changes no layout (static members, member functions, an alias, a function body) must not
be seen differing, a template only one mode instantiates with one layout in all must not be named, and an
instantiation of another namespace's template in some modes only must be counted. A control that does not
come out exactly so fails the run: a broken oracle is never green.

REFUSING TO PASS VACUOUSLY
--------------------------
The run FAILS, saying why, when: the compiler cannot be run; a mode does not compile (its errors are
printed) -- a build-mode macro that breaks the headers is a finding too: until 3.4, a `DEBUG` macro rewrote
nanolog's `LogLevel::DEBUG` and no translation unit that defined it compiled `<qb/io.h>` (Huly QB-1284); the
second compile fails where no probe is to blame; a mode prints no layout; fewer records of a project
namespace than `--floor` were compared in every mode; an `--exclude` matches no header of the trees (an
exclusion that outlives its file). A compiler that does not take `-Xclang -fdump-record-layouts-complete`
(not clang, or a clang without it) ends the run SKIPPED, exit status 77, with what the compiler said.

USAGE
-----
    check-abi-layout-modes.py --compiler clang++ --floor N
                              [--flags-file FILE] [--include-root DIR --tree SUBDIR ...]
                              [--header H ...] [--exclude REGEX ...] [--namespace NS ...]
                              [--dump-dir DIR] [--jobs N] [-- FLAG ...]
    check-abi-layout-modes.py --self-test --compiler clang++ [--flags-file FILE]

`--flags-file` holds one compiler argument per line (CMake writes it, cmake/qbAbiLayout.cmake); a line
`SHELL:a b` is split as a shell would. `--header` names a header as the TU includes it (`qb/main.h`), in
order, first; `--tree SUBDIR` adds every `.h` and `.hpp` under `--include-root`/SUBDIR, sorted, less those an
`--exclude` (a regular expression searched in the path relative to the include root) matches. `--namespace`
names a project namespace (default `qb`). `--floor` is the number of records of a project namespace the
compare must reach in every mode. `--dump-dir` keeps each mode's layouts. `--self-test` runs the refusals
above on planted headers -- each must refuse, with its words, and the sound cases pass, a caller's `-DNDEBUG`
and a warning made an error among them -- with the compiler and flags given; off Windows, three stand-in
compilers too: one that refuses the dump option (a skip), one that prints nothing, and the real one blind to
the three macros, under which the positive control must fail the run; on macOS, two architectures, the
second of which a planted header splits.

Exit status: 0 -- the control came out exactly and no record differs between modes (what is counted is
listed: not a difference, as above); 1 a finding or a failure; 2 a usage error; 77 skipped (the compiler
dumps no layout).
"""

from __future__ import annotations

import argparse
import concurrent.futures
import contextlib
import difflib
import io
import os
import re
import shlex
import subprocess
import sys
import tempfile
import time

PROG = "check-abi-layout-modes"

# (mode, the build-mode macros it defines); every mode undefines the others.
BUILD_MODE_MACROS = ("NDEBUG", "_DEBUG", "DEBUG")
MODES = (("release", ("NDEBUG",)), ("plain", ()), ("_DEBUG", ("_DEBUG",)), ("DEBUG", ("DEBUG",)),
         ("_DEBUG+DEBUG", ("_DEBUG", "DEBUG")))
MODE_NAMES = tuple(m for m, _ in MODES)
MODE_MACROS = dict(MODES)
REFERENCE_MODE = "release"

DUMP_OPTIONS = ("-fsyntax-only", "-w", "-Xclang", "-fdump-record-layouts-complete", "-Xclang",
                "-fdump-record-layouts-canonical", "-x", "c++", "-")
DUMP_MARK = "*** Dumping AST Record Layout"
# The record's line: offset 0, its name unindented -- `struct qb::Event`, and a specialization clang names by its
# preferred name with no keyword, `std::string_view` -- and ` (empty)` when it is.
HEAD_RE = re.compile(r"^\s*0 \| (?P<key>\S.*?)(?: \(empty\))?$")
UNKNOWN_OPTION_RE = re.compile(
    r"unknown argument|unrecognized command[- ]line option|unknown command line argument|"
    r"unsupported option|unknown option", re.IGNORECASE)
BASE_RE = re.compile(r"^ \((?:primary |virtual )?base\)")
STDIN_LINE_RE = re.compile(r"<stdin>:(\d+):")
HEADER_SUFFIXES = (".h", ".hpp")
SKIP_STATUS = 77
DIFF_LINES = 60       # per record shown
SHOWN_RECORDS = 25    # records shown in full

ENUM_PROBE = "qb_abi_enum_probe"
RECORD_PROBE = "qb_abi_record_probe"
PROBE_PRELUDE = ("#include <cstddef>\n#include <type_traits>\n"
                 "template <class E> struct %s { std::underlying_type_t<E> underlying; E value; char after; };\n"
                 "template <class T> struct %s { static constexpr std::size_t size = sizeof(T); };\n"
                 % (ENUM_PROBE, RECORD_PROBE))


class Failure(Exception):
    """A run that cannot conclude: said, exit status 1."""


class Skip(Exception):
    """The compiler dumps no layout: said, exit status 77."""


def say(msg: str = "") -> None:
    print(msg, flush=True)


# --------------------------------------------------------------------------------------------------------------
# Flags

def read_flags_file(path: str) -> list[str]:
    try:
        with open(path, encoding="utf-8") as f:
            lines = f.read().splitlines()
    except OSError as exc:
        raise Failure("cannot read the flags file %s: %s" % (path, exc)) from exc
    out: list[str] = []
    for line in lines:
        if not line.strip():
            continue
        if line.startswith("SHELL:"):
            out.extend(shlex.split(line[len("SHELL:"):]))
        else:
            out.append(line)
    return out


def mode_flags(mode: str) -> list[str]:
    defined = MODE_MACROS[mode]
    return [("-D" if m in defined else "-U") + m for m in BUILD_MODE_MACROS]


def split_architectures(flags: list[str]) -> list[list[str]]:
    """One flag list per `-arch` (the flags less every `-arch` pair, then that one); the flags alone with none or one."""
    archs: list[str] = []
    rest: list[str] = []
    i = 0
    while i < len(flags):
        if flags[i] == "-arch" and i + 1 < len(flags):
            if flags[i + 1] not in archs:
                archs.append(flags[i + 1])
            i += 2
            continue
        rest.append(flags[i])
        i += 1
    if len(archs) <= 1:
        return [flags]
    return [rest + ["-arch", a] for a in archs]


# --------------------------------------------------------------------------------------------------------------
# The dump

Layouts = tuple  # the layouts printed under one key in one mode, sorted: a multiset


def parse_dump(text: str) -> tuple[dict[str, Layouts], int]:
    """{record key: the multiset of its layouts}, and the number of layouts read."""
    chunks = text.split(DUMP_MARK)
    if chunks[0].strip():
        raise Failure("the compiler printed something before its first layout: %r" % chunks[0].strip()[:200])
    records: dict[str, list[str]] = {}
    count = 0
    for chunk in chunks[1:]:
        lines = [line.rstrip() for line in chunk.splitlines()]
        while lines and not lines[0].strip():
            lines.pop(0)
        while lines and not lines[-1].strip():
            lines.pop()
        if not lines:
            raise Failure("an empty layout in the compiler's output")
        head = HEAD_RE.match(lines[0])
        if not head:
            raise Failure("a layout that does not begin with its record: %r" % lines[0])
        records.setdefault(head.group("key"), []).append("\n".join(lines))
        count += 1
    return {k: tuple(sorted(v)) for k, v in records.items()}, count


def own_name(key: str) -> str:
    """The record's own qualified name: its keyword and every template argument list taken off."""
    name = re.sub(r"^(?:struct|class|union|__interface) ", "", key)
    out, depth = [], 0
    for ch in name:
        if ch == "<":
            depth += 1
        elif ch == ">" and depth:
            depth -= 1
        elif not depth:
            out.append(ch)
    return "".join(out)


class Ownership:
    """Whether a record's own name is in a project namespace."""

    def __init__(self, namespaces: list[str]) -> None:
        self.own = re.compile(r"^(?:%s)::" % "|".join(re.escape(ns) for ns in namespaces))

    def owns(self, key: str) -> bool:
        return bool(self.own.match(own_name(key)))


def _content(line: str) -> str:
    """A layout line's text, its offset column and indentation off."""
    return line.split("|", 1)[1].strip() if "|" in line else line.strip()


def holds(text: str, key: str) -> bool:
    """Whether a layout line is a base or a member OF TYPE `key` held by value (an array of it too) -- not a pointer
    to it, a reference or a function."""
    if not text.startswith(key):
        return False
    rest = text[len(key):]
    if not rest or rest[0] == "[":
        return True
    if BASE_RE.match(rest):
        return True
    return rest[0] == " " and not rest[1:].lstrip().startswith(("*", "&", "("))


def enumerations_held(layouts: Layouts) -> set[str]:
    """The enumerations a record's layouts hold by value (`enum qb::level l`, `enum qb::level[4] ls`), as typed."""
    out: set[str] = set()
    for layout in layouts:
        for line in layout.splitlines()[1:]:
            text = _content(line)
            if not text.startswith("enum "):
                continue
            body = text[len("enum "):]
            body = re.sub(r"\s+", " ", re.sub(r"(\[\d+\])+", " ", body)).strip()
            if body.endswith(("*", "&")) or "(*" in body or "(&" in body:
                continue
            if " " in body:
                head, tail = body.rsplit(" ", 1)
                if re.fullmatch(r"[A-Za-z_]\w*", tail) and head.count("<") == head.count(">"):
                    body = head.strip()
            if body.endswith(("*", "&")):
                continue
            out.add(body)
    return out


# --------------------------------------------------------------------------------------------------------------
# The compare

class Finding:
    def __init__(self, why: str, layouts: dict[str, Layouts | None], holders: list[str]) -> None:
        self.why, self.layouts, self.holders = why, layouts, holders


OWN, FOREIGN, ENUMERATION, ONE_MODE = ("of a project namespace", "of another namespace",
                                       "an enumeration's underlying type", "exists in some modes only")


class Compared:
    """What the compare of the modes' records found."""

    def __init__(self) -> None:
        self.findings: dict[str, Finding] = {}
        self.counted: list[str] = []  # differing records not reported: another namespace's, in some modes only
        self.own_compared = 0  # records of a project namespace present in every mode
        self.compared = 0  # records present in every mode
        self.not_probed: list[str] = []  # enumerations held and not probed


def partition(layouts: dict[str, Layouts | None]) -> list[tuple[str, ...]]:
    """The modes grouped by what they hold for one record (None: absent), each group in MODES order."""
    groups: dict[Layouts | None, list[str]] = {}
    for mode in MODE_NAMES:
        if mode in layouts:
            groups.setdefault(layouts[mode], []).append(mode)
    return sorted(tuple(g) for g in groups.values())


def probe_target(key: str) -> str | None:
    """The enumeration an enumeration probe's key names, or None."""
    m = re.fullmatch(r"struct %s<enum (.+)>" % ENUM_PROBE, key)
    return m.group(1).rstrip() if m else None


def compare(per_mode: dict[str, dict[str, Layouts]], ownership: Ownership) -> Compared:
    out = Compared()
    modes = [m for m in MODE_NAMES if m in per_mode]
    keys: set[str] = set()
    for recs in per_mode.values():
        keys.update(recs)
    differing: dict[str, dict[str, Layouts | None]] = {}
    for key in keys:
        layouts = {m: per_mode[m].get(key) for m in modes}
        present = all(v is not None for v in layouts.values())
        own = ownership.owns(key)
        out.compared += present
        out.own_compared += present and own
        if len(set(layouts.values())) == 1:
            continue
        if present:
            differing[key] = layouts
        elif own:
            out.findings[key] = Finding(ONE_MODE, layouts, [])
        else:
            out.counted.append(key)
    if differing:
        # Who holds what differs: a record held by value, an enumeration held by a member.
        wanted = {key: ("enum " + probe_target(key)) if probe_target(key) else key for key in differing}
        holders: dict[str, set[str]] = {key: set() for key in differing}
        for key in keys:
            for recs in per_mode.values():
                for layout in recs.get(key, ()):
                    for line in layout.splitlines()[1:]:
                        text = _content(line)
                        for dkey, typed in wanted.items():
                            if dkey != key and holds(text, typed):
                                holders[dkey].add(key)
        for key, layouts in differing.items():
            if probe_target(key):
                why = ENUMERATION
            elif ownership.owns(key):
                why = OWN
            else:
                why = FOREIGN
            out.findings[key] = Finding(why, layouts, sorted(holders[key]))
    out.counted.sort()
    return out


def show_finding(key: str, finding: Finding) -> list[str]:
    layouts = finding.layouts
    name = ("enumeration " + probe_target(key)) if probe_target(key) else key
    lines = ["  %s -- %s; modes %s" % (name, finding.why, " | ".join(",".join(g) for g in partition(layouts)))]
    if finding.holders:
        lines.append("    %s: %s" % ("held by" if finding.why != ENUMERATION else "held in", ", ".join(finding.holders)))
    ref_mode = REFERENCE_MODE if REFERENCE_MODE in layouts else next(iter(layouts))
    ref = layouts[ref_mode]
    if any(v is None for v in layouts.values()):
        lines.append("    exists in %s only" % ", ".join(m for m, v in layouts.items() if v is not None))
        return lines
    for group in partition(layouts):
        if ref_mode in group:
            continue
        a = "\n\n".join(ref).splitlines()
        b = "\n\n".join(layouts[group[0]]).splitlines()
        diff = list(difflib.unified_diff(a, b, ref_mode, ",".join(group), n=1, lineterm=""))
        for d in diff[:DIFF_LINES]:
            lines.append("    " + d)
        if len(diff) > DIFF_LINES:
            lines.append("    ... %d more diff lines" % (len(diff) - DIFF_LINES))
    return lines


# --------------------------------------------------------------------------------------------------------------
# Compiling

class ModeRun:
    def __init__(self, mode: str, rc: int, stdout: str, stderr: str, seconds: float) -> None:
        self.mode, self.rc, self.stdout, self.stderr, self.seconds = mode, rc, stdout, stderr, seconds


def run_mode(compiler: str, flags: list[str], mode: str, tu: str) -> ModeRun:
    cmd = [compiler, *flags, *mode_flags(mode), *DUMP_OPTIONS]
    start = time.monotonic()
    try:
        proc = subprocess.run(cmd, input=tu, capture_output=True, text=True, encoding="utf-8", errors="replace",
                              timeout=900)
    except FileNotFoundError as exc:
        raise Failure("cannot run the compiler %s: %s" % (compiler, exc)) from exc
    except PermissionError as exc:
        raise Failure("cannot run the compiler %s: %s" % (compiler, exc)) from exc
    except subprocess.TimeoutExpired as exc:
        raise Failure("the %s mode did not end in %d s" % (mode, exc.timeout)) from exc
    return ModeRun(mode, proc.returncode, proc.stdout, proc.stderr, time.monotonic() - start)


def run_modes(compiler: str, flags: list[str], tu: str, jobs: int) -> dict[str, ModeRun]:
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        futures = {mode: pool.submit(run_mode, compiler, flags, mode, tu) for mode in MODE_NAMES}
        return {mode: f.result() for mode, f in futures.items()}


ANSI_RE = re.compile(r"\x1b\[[0-9;]*m")


def first_errors(stderr: str, limit: int = 12) -> list[str]:
    lines = [ANSI_RE.sub("", line) for line in stderr.splitlines() if line.strip()]
    errors = [line for line in lines if "error" in line.lower()]
    return (errors or lines)[:limit]


def parse_modes(per_run: dict[str, ModeRun], what: str) -> dict[str, dict[str, Layouts]]:
    per_mode: dict[str, dict[str, Layouts]] = {}
    for mode in MODE_NAMES:
        r = per_run[mode]
        if r.rc != 0:
            refused = [line for line in r.stderr.splitlines()
                       if UNKNOWN_OPTION_RE.search(line) and ("fdump-record-layouts" in line or "Xclang" in line)]
            if refused:
                raise Skip("the compiler does not take -Xclang -fdump-record-layouts-complete: %s" % refused[0].strip())
            raise Failure("the %s mode does not compile %s (exit status %d):\n%s"
                          % (mode, what, r.rc, "\n".join("    " + line for line in first_errors(r.stderr))))
        records, count = parse_dump(r.stdout)
        if count == 0:
            raise Failure("the %s mode compiled %s and printed no layout" % (mode, what))
        per_mode[mode] = records
    return per_mode


class Layout:
    """The layouts of a TU in every mode, its enumerations probed (the second compile)."""

    def __init__(self) -> None:
        self.per_mode: dict[str, dict[str, Layouts]] = {}
        self.runs: dict[str, ModeRun] = {}
        self.enums_probed = 0
        self.records_probed = 0
        self.not_probed: list[str] = []


def lay_out(compiler: str, flags: list[str], tu: str, ownership: Ownership, jobs: int, what: str) -> Layout:
    """Compile `tu` in every mode, then again with a probe for every enumeration a record of every mode holds and
    for every template specialization of a project namespace that some modes only instantiate."""
    first_runs = run_modes(compiler, flags, tu, jobs)
    first = parse_modes(first_runs, what)
    keys_all = set.intersection(*(set(recs) for recs in first.values()))
    keys_any = set.union(*(set(recs) for recs in first.values()))
    enums: set[str] = set()
    for key in keys_all:
        for recs in first.values():
            enums |= enumerations_held(recs[key])
    out = Layout()
    out.per_mode, out.runs = first, first_runs
    probes: list[tuple[str, str]] = []  # (what it probes, its line)
    for e in sorted(enums):
        if "(" in e:
            out.not_probed.append(e)  # unnamed, or in a function: no spelling
        else:
            probes.append((e, "template struct %s<enum %s>;" % (ENUM_PROBE, e)))
    for key in sorted(keys_any - keys_all):
        if ownership.owns(key) and "<" in key and "(" not in key:
            probes.append((key, "template struct %s<%s>;" % (RECORD_PROBE, key)))
    for attempt in (1, 2):
        if not probes:
            return out
        header_lines = tu.rstrip("\n").split("\n")
        lines = header_lines + PROBE_PRELUDE.rstrip("\n").split("\n")
        first_probe_line = len(lines) + 1
        runs = run_modes(compiler, flags, "\n".join(lines + [p for _, p in probes]) + "\n", jobs)
        failed = {m: r for m, r in runs.items() if r.rc != 0}
        if not failed:
            out.per_mode, out.runs = parse_modes(runs, what + " and its probes"), runs
            out.enums_probed = sum(1 for _, p in probes if ENUM_PROBE in p)
            out.records_probed = sum(1 for _, p in probes if RECORD_PROBE in p)
            return out
        blamed: set[int] = set()
        for mode, r in failed.items():
            # A line of the headers cited, or none of a probe: the probes are not to blame. A line of the prelude is
            # a probe's instantiation, which the probe's own line is cited for too.
            cited = {int(n) for n in STDIN_LINE_RE.findall(r.stderr)}
            probed = {n - first_probe_line for n in cited if n >= first_probe_line}
            if attempt == 2 or not probed or any(n <= len(header_lines) for n in cited):
                raise Failure("the %s mode does not compile %s with its probes (exit status %d):\n%s"
                              % (mode, what, r.rc, "\n".join("    " + line for line in first_errors(r.stderr))))
            blamed |= probed
        # A probe that does not compile is dropped: an enumeration's, listed as not probed; a record's, whose record
        # then stays in some modes only -- a finding.
        out.not_probed += [probes[i][0] for i in sorted(blamed) if ENUM_PROBE in probes[i][1]]
        probes = [p for i, p in enumerate(probes) if i not in blamed]
    return out


# --------------------------------------------------------------------------------------------------------------
# The positive control

CONTROL_NS = "qb_abi_layout_control"
OTHER_NS = "qb_abi_layout_other"
# (the macro's tag, the conditional of its plants, the modes in which it holds)
CONTROL_MACROS = (("ndebug", "#ifndef NDEBUG", tuple(m for m in MODE_NAMES if "NDEBUG" not in MODE_MACROS[m])),
                  ("udebug", "#ifdef _DEBUG", tuple(m for m in MODE_NAMES if "_DEBUG" in MODE_MACROS[m])),
                  ("debug", "#ifdef DEBUG", tuple(m for m in MODE_NAMES if "DEBUG" in MODE_MACROS[m])))
NDEBUG_MODES = CONTROL_MACROS[0][2]
BOTH_MODES = tuple(m for m in MODE_NAMES if {"_DEBUG", "DEBUG"} <= set(MODE_MACROS[m]))


def enum_probe_key(enum: str) -> str:
    return "struct %s<enum %s>" % (ENUM_PROBE, enum)


def control_fixture() -> str:
    parts = ["#include <cstddef>", "#include <cstdint>", "#include <type_traits>", """
namespace {ns} {{
#ifdef NDEBUG
inline constexpr bool debug = false;
#else
inline constexpr bool debug = true;
#endif
using tick_t = std::conditional_t<debug, std::uint64_t, std::uint32_t>;
enum class probe_kind : std::conditional_t<debug, std::uint16_t, std::uint8_t> {{ none, armed }};
struct const_alias {{
    tick_t ticks;
    std::uint64_t next;
}};
struct const_enum {{
    probe_kind kind;
    std::uint32_t next;
}};
struct both {{
    int a;
#if defined(DEBUG) && defined(_DEBUG)
    int both_debug;
#endif
}};
}} // namespace {ns}""".format(ns=CONTROL_NS)]
    for t, c, _modes in CONTROL_MACROS:
        parts.append("""
namespace {ns} {{
struct member_{t} {{
    int a;
{c}
    int extra;
#endif
}};
struct base_extra_{t} {{
    long pad[2];
}};
struct base_{t}
{c}
    : base_extra_{t}
#endif
{{
    int a;
}};
struct virtual_{t} {{
    int a;
{c}
    virtual void check() const;
#endif
}};
struct align_{t} {{
{c}
    alignas(32)
#endif
    int a;
}};
{c}
using counter_{t} = std::uint64_t;
#else
using counter_{t} = std::uint32_t;
#endif
struct alias_pad_{t} {{
    counter_{t} n;
    std::uint64_t next;
}};
enum class level_{t} :
{c}
    std::uint16_t
#else
    std::uint8_t
#endif
{{ lo, hi }};
struct enum_pad_{t} {{
    level_{t} l;
    std::uint32_t next;
}};
enum class kind_{t} :
{c}
    std::int64_t
#else
    std::int8_t
#endif
{{ k0, k1 }};
struct enum_type_{t} {{
    kind_{t} k;
    char c;
}};
enum wide_{t} {{
    w0_{t},
{c}
    wbig_{t} = 0x100000000,
#endif
}};
struct enum_wide_{t} {{
    wide_{t} w;
    char c;
}};
template <class T>
struct box_{t} {{
    T v;
{c}
    T shadow;
#endif
}};
struct boxed_{t} {{
    box_{t}<int> b;
}};
{c}
struct only_{t} {{
    int a;
}};
#endif
template <class T>
struct once_same_{t} {{
    T v;
}};
template <class T>
struct once_split_{t} {{
    T v;
{c}
    T extra;
#endif
}};
inline std::size_t once_use_{t}() {{
{c}
    return sizeof(once_same_{t}<int>) + sizeof(once_split_{t}<int>);
#else
    return 0;
#endif
}}
struct calm_{t} {{
    int a;
{c}
    static int counter;
    static constexpr int level = 1;
    void check() const;
    using size_type = std::size_t;
    static_assert(sizeof(int) >= 2, "an int");
#endif
    int value() const {{
{c}
        return a + 1;
#else
        return a;
#endif
    }}
}};
inline int local_{t}() {{
    struct local_state_{t} {{
        int a;
{c}
        int extra;
#endif
    }};
    static local_state_{t} s{{}};
    return s.a;
}}
inline int twin_a_{t}() {{
    struct twin_local_{t} {{
        int a;
    }};
    static twin_local_{t} s{{}};
    return s.a;
}}
inline long twin_b_{t}() {{ // the one that differs sorts after the one that does not: a key holds both
    struct twin_local_{t} {{
        long b;
{c}
        long extra;
#endif
    }};
    static twin_local_{t} s{{}};
    return s.b;
}}
inline int lambda_{t}(int x) {{
    static auto fn_{t} = [a = x
{c}
                         , b = x
#endif
    ]() {{ return a; }};
    return fn_{t}();
}}
}} // namespace {ns}
namespace {other} {{
struct noisy_{t} {{
    int a;
{c}
    int extra;
#endif
}};
struct contained_{t} {{
    int a;
{c}
    int extra;
#endif
}};
struct base_held_{t} {{
    int a;
{c}
    int extra;
#endif
}};
template <class T>
struct wrap_{t} {{
    T v;
{c}
    int extra;
#endif
}};
template <class T>
struct trait_{t} {{
    T *p;
}};
}} // namespace {other}
namespace {ns} {{
struct holds_{t} {{
    {other}::contained_{t} c;
}};
struct derives_{t} : {other}::base_held_{t} {{
    int b;
}};
inline {other}::wrap_{t}<calm_{t}> wrapped_{t}{{}};
inline std::size_t trait_size_{t}() {{
{c}
    return sizeof({other}::trait_{t}<member_{t}>);
#else
    return 0;
#endif
}}
}} // namespace {ns}""".format(ns=CONTROL_NS, other=OTHER_NS, t=t, c=c))
    return "\n".join(parts) + "\n"


def control_expected(fixture: str) -> dict[str, tuple[str, str, tuple[str, ...], list[str] | None]]:
    """{key: (plant, why, the modes in which it differs from the others, its holders or None)}."""
    ns, other = CONTROL_NS, OTHER_NS
    exp: dict[str, tuple[str, str, tuple[str, ...], list[str] | None]] = {
        "struct %s::const_alias" % ns: ("an alias through a constant", OWN, NDEBUG_MODES, None),
        enum_probe_key("%s::probe_kind" % ns): ("an enumeration through a constant", ENUMERATION, NDEBUG_MODES,
                                                 ["struct %s::const_enum" % ns]),
        "struct %s::both" % ns: ("a member under _DEBUG and DEBUG", OWN, BOTH_MODES, None),
    }
    lines = fixture.split("\n")
    for t, _c, modes in CONTROL_MACROS:
        own = lambda name: "struct %s::%s" % (ns, name)  # noqa: E731
        for plant, key, why, holders in (
                ("member", own("member_" + t), OWN, None),
                ("base", own("base_" + t), OWN, None),
                ("virtual", own("virtual_" + t), OWN, None),
                ("alignment", own("align_" + t), OWN, None),
                ("padded alias", own("alias_pad_" + t), OWN, None),
                ("padded enumeration", enum_probe_key("%s::level_%s" % (ns, t)), ENUMERATION, [own("enum_pad_" + t)]),
                ("enumeration type", own("enum_type_" + t), OWN, None),
                ("enumeration type", enum_probe_key("%s::kind_%s" % (ns, t)), ENUMERATION, [own("enum_type_" + t)]),
                ("widened enumeration", own("enum_wide_" + t), OWN, None),
                ("widened enumeration", enum_probe_key("%s::wide_%s" % (ns, t)), ENUMERATION,
                 [own("enum_wide_" + t)]),
                ("template", own("box_%s<int>" % t), OWN, None),
                ("template", own("boxed_" + t), OWN, None),
                ("one-mode record", own("only_" + t), ONE_MODE, None),
                ("one-mode template", own("once_split_%s<int>" % t), OWN, None),
                ("held member", "struct %s::contained_%s" % (other, t), FOREIGN, [own("holds_" + t)]),
                ("held member", own("holds_" + t), OWN, None),
                ("held base", "struct %s::base_held_%s" % (other, t), FOREIGN, [own("derives_" + t)]),
                ("held base", own("derives_" + t), OWN, None),
                ("held by nothing", "struct %s::noisy_%s" % (other, t), FOREIGN, []),
                ("instantiated", "struct %s::wrap_%s<struct %s::calm_%s>" % (other, t, ns, t), FOREIGN, None),
                ("local class", "struct local_state_" + t, FOREIGN, None),
                ("two local classes of one name", "struct twin_local_" + t, FOREIGN, None)):
            exp[key] = (plant, why, modes, holders)
        marker = "    static auto fn_%s = [" % t
        row = next(i for i, line in enumerate(lines) if line.startswith(marker))
        exp["class (lambda at <stdin>:%d:%d)" % (row + 1, len(marker))] = ("lambda capture", FOREIGN, modes, None)
    return exp


TWINS = ["struct {ns}::calm_{t}", "struct {ns}::once_same_{t}<int>"]
COUNTED = ["struct {other}::trait_{t}<struct {ns}::member_{t}>"]


def check_control(found: Compared, fixture: str) -> list[str]:
    """What the control's compare got wrong (empty: it came out exactly)."""
    wrong: list[str] = []
    expected = control_expected(fixture)
    for key, (plant, why, modes, holders) in sorted(expected.items()):
        finding = found.findings.get(key)
        if finding is None:
            wrong.append("the planted %s `%s` is not named" % (plant, key))
            continue
        want = sorted([modes, tuple(m for m in MODE_NAMES if m not in modes)])
        got = partition(finding.layouts)
        if got != want:
            wrong.append("the planted %s `%s` is named for modes %s, not %s" % (plant, key, got, want))
        if finding.why != why:
            wrong.append("the planted %s `%s` is named as %r, not %r" % (plant, key, finding.why, why))
        if holders is not None and finding.holders != holders:
            wrong.append("the planted %s `%s` is named as held by %s, not %s" % (plant, key, finding.holders, holders))
    for t, _c, _modes in CONTROL_MACROS:
        for twin in TWINS:
            twin = twin.format(ns=CONTROL_NS, other=OTHER_NS, t=t)
            if twin in found.findings or twin in found.counted:
                wrong.append("the twin `%s` is seen differing: it changes no layout" % twin)
        for name in COUNTED:
            key = name.format(ns=CONTROL_NS, other=OTHER_NS, t=t)
            if key not in found.counted:
                wrong.append("`%s` exists in some modes only and is not counted" % key)
    for key in sorted(set(found.findings) - set(expected)):
        wrong.append("`%s` is named, and nothing was planted there" % key)
    return wrong


# --------------------------------------------------------------------------------------------------------------
# The headers

def collect_headers(include_root: str | None, trees: list[str], named: list[str],
                    excludes: list[str]) -> tuple[list[str], dict[str, list[str]]]:
    """The TU's headers in order -- the named ones first -- and what each exclusion took."""
    patterns = []
    for rx in excludes:
        try:
            patterns.append((rx, re.compile(rx)))
        except re.error as exc:
            raise Failure("--exclude %r is no regular expression: %s" % (rx, exc)) from exc
    taken: dict[str, list[str]] = {rx: [] for rx in excludes}
    found: list[str] = []
    for tree in trees:
        base = os.path.join(include_root, tree)
        if not os.path.isdir(base):
            raise Failure("no such tree: %s" % base)
        for dirpath, dirnames, filenames in os.walk(base):
            dirnames.sort()
            for name in sorted(filenames):
                if not name.endswith(HEADER_SUFFIXES):
                    continue
                rel = os.path.relpath(os.path.join(dirpath, name), include_root).replace(os.sep, "/")
                hit = [rx for rx, p in patterns if p.search(rel)]
                for rx in hit:
                    taken[rx].append(rel)
                if not hit:
                    found.append(rel)
    stale = [rx for rx, hit in taken.items() if not hit]
    if stale and trees:
        raise Failure("an exclusion that excludes nothing (its header moved or is gone): %s" % ", ".join(stale))
    headers = list(named)
    headers += [h for h in sorted(found) if h not in named]
    return headers, taken


# --------------------------------------------------------------------------------------------------------------
# The self-test: the refusals, each on a planted case

SELF_TEST_HEADERS = {
    "planted/clean.h": "namespace qb {\nstruct clean_a {\n    int a;\n};\nstruct clean_b {\n    long b;\n};\n}\n",
    "planted/layout.h": ("namespace qb {\nstruct planted_layout {\n    int a;\n#ifndef NDEBUG\n    int debug_only;\n#endif\n"
                         "};\n}\n"),
    "planted/refuse_udebug.h": "#ifdef _DEBUG\n#error planted: this header refuses _DEBUG\n#endif\nnamespace qb {\nstruct r {\n};\n}\n",
    "planted/warns.h": ("namespace qb {\nstruct warns {\n    int a;\n};\ninline int warns_f() {\n    int unused = 0;\n"
                        "    return 0;\n}\n}\n"),
    "planted/enum_local.h": ("namespace qb {\nstruct anchor {\n    int a;\n};\ninline int enum_local() {\n"
                             "    enum class local_kind : unsigned char { a, b };\n    struct holder {\n"
                             "        local_kind k;\n    };\n    static holder h{};\n    return int(h.k);\n}\n}\n"),
    "planted/arch.h": ("namespace qb {\nstruct arch_split {\n    int a;\n#if defined(__x86_64__) && !defined(NDEBUG)\n"
                       "    int x86_debug_only;\n#endif\n};\n}\n"),
}


def self_test(compiler: str, flags_file: str | None, jobs: int) -> int:
    """Run the script on planted cases; every refusal must refuse, with its words, and the sound cases pass."""
    with tempfile.TemporaryDirectory(prefix="abi-layout-modes-") as tmp:
        inc = os.path.join(tmp, "inc")
        for rel, text in SELF_TEST_HEADERS.items():
            os.makedirs(os.path.dirname(os.path.join(inc, rel)), exist_ok=True)
            with open(os.path.join(inc, rel), "w", encoding="utf-8") as f:
                f.write(text)
        stubs = {}
        if os.name != "nt":  # a compiler that is a shell script: POSIX only
            for name, body in (("refuses", "echo \"clang: error: unknown argument: '-fdump-record-layouts-complete'\" "
                                           ">&2\nexit 1\n"),
                               ("silent", "cat >/dev/null\nexit 0\n"),
                               # The real compiler, blind to the build-mode macros: every mode compiles the same.
                               ("blind", "for a do\n    shift\n    case \"$a\" in -DNDEBUG|-D_DEBUG|-DDEBUG) ;; "
                                         "*) set -- \"$@\" \"$a\" ;; esac\ndone\nexec %s \"$@\"\n"
                                         % shlex.quote(compiler))):
                path = os.path.join(tmp, name + "-compiler")
                with open(path, "w", encoding="utf-8") as f:
                    f.write("#!/bin/sh\n" + body)
                os.chmod(path, 0o755)
                stubs[name] = path
        common = ["--jobs", str(jobs)] + (["--flags-file", flags_file] if flags_file else [])
        extra = ["--", "-I" + inc]
        not_release = ",".join(m for m in MODE_NAMES if m != REFERENCE_MODE)
        cases = [
            ("a sound header passes", [compiler, "--header", "planted/clean.h", "--floor", "2"], 0,
             "OK -- "),
            ("a member under NDEBUG is named", [compiler, "--header", "planted/layout.h", "--floor", "1"], 1,
             "struct qb::planted_layout -- %s; modes %s | release" % (OWN, not_release)),
            ("a caller's -DNDEBUG is undone in the other modes", [compiler, "--header", "planted/layout.h",
                                                                   "--floor", "1", "--", "-DNDEBUG"], 1,
             "struct qb::planted_layout -- %s; modes %s | release" % (OWN, not_release)),
            ("a warning made an error fails nothing", [compiler, "--header", "planted/warns.h", "--floor", "1", "--",
                                                       "-Werror", "-Wunused-variable", "-pedantic-errors"], 0,
             "OK -- "),
            ("an enumeration a function declares is counted as not probed", [compiler, "--header",
                                                                             "planted/enum_local.h", "--floor", "1"],
             0, "not probed: local_kind"),
            ("a mode that does not compile fails the run", [compiler, "--header", "planted/refuse_udebug.h",
                                                            "--floor", "1"], 1,
             "the _DEBUG mode does not compile the headers"),
            ("a floor not met fails the run", [compiler, "--header", "planted/clean.h", "--floor", "3"], 1,
             "2 records of a project namespace compared in every mode, under the floor of 3"),
            ("a missing compiler fails the run", [os.path.join(tmp, "no-such-compiler"), "--header", "planted/clean.h",
                                                  "--floor", "1"], 1, "cannot run the compiler"),
            ("a tree less its exclusions passes", [compiler, "--include-root", inc, "--tree", "planted", "--exclude",
                                                   "/(refuse_|layout|arch)", "--floor", "2"], 0, "OK -- "),
            ("an exclusion that excludes nothing fails the run", [compiler, "--include-root", inc, "--tree", "planted",
                                                                  "--exclude", "/no_such_header", "--floor", "1"], 1,
             "an exclusion that excludes nothing"),
        ]
        if sys.platform == "darwin":  # two architectures: Apple's driver only
            cases.append(("each architecture is compared, the second one too", [
                compiler, "--header", "planted/arch.h", "--floor", "1", "--", "-arch", "arm64", "-arch", "x86_64"], 1,
                "-arch x86_64: FAIL -- 1 record(s) differ"))
        if stubs:
            cases += [
                ("a compiler without the dump skips", [stubs["refuses"], "--header", "planted/clean.h", "--floor", "1"],
                 SKIP_STATUS, "SKIPPED -- the compiler does not take -Xclang -fdump-record-layouts-complete"),
                ("a compiler that prints no layout fails the run", [stubs["silent"], "--header", "planted/clean.h",
                                                                    "--floor", "1"], 1, "printed no layout"),
                ("a compare blind to the modes fails the control", [stubs["blind"], "--header", "planted/layout.h",
                                                                     "--floor", "1"], 1,
                 "the positive control did not come out exactly"),
            ]
        wrong = 0
        for name, (cxx, *rest), want_rc, want_text in cases:
            own = rest[rest.index("--") + 1:] if "--" in rest else []
            rest = rest[:rest.index("--")] if "--" in rest else rest
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                rc = main(["--compiler", cxx, *rest, *common, *extra, *own])
            text = out.getvalue()
            ok = rc == want_rc and want_text in text
            wrong += not ok
            say("%s: self-test: %s -- %s (exit %d)" % (PROG, name, "ok" if ok else "WRONG", rc))
            if not ok:
                say("  wanted exit %d and %r; the run said:" % (want_rc, want_text))
                for line in text.splitlines()[-12:]:
                    say("    " + line)
        if not stubs:
            say("%s: self-test: the three cases of a stub compiler are not run on Windows (a shell script)" % PROG)
        if sys.platform != "darwin":
            say("%s: self-test: the case of two architectures is run on macOS only (Apple's -arch)" % PROG)
        say("%s: self-test: %s -- %d case(s), %d wrong" % (PROG, "OK" if not wrong else "FAIL", len(cases), wrong))
        return 1 if wrong else 0


# --------------------------------------------------------------------------------------------------------------

def check_one(compiler: str, flags: list[str], args: argparse.Namespace, namespaces: list[str], label: str) -> int:
    """The control, then the headers, for one architecture's flags."""
    def note(msg: str) -> None:
        say("%s:%s %s" % (PROG, label, msg))

    # 1. The positive control, before the headers.
    fixture = control_fixture()
    control_layout = lay_out(compiler, flags, fixture, Ownership([CONTROL_NS]), args.jobs, "the control's fixture")
    control = compare(control_layout.per_mode, Ownership([CONTROL_NS]))
    wrong = check_control(control, fixture)
    if wrong:
        note("FAIL -- the positive control did not come out exactly; the compare cannot be trusted:")
        for w in wrong:
            say("  " + w)
        return 1
    note("control -- %d planted records named, each in its conditional's modes alone; %d twins not named, %d "
         "counted" % (len(control.findings), len(TWINS) * len(CONTROL_MACROS), len(control.counted)))

    # 2. The headers.
    headers, taken = collect_headers(args.include_root, args.tree, args.header, args.exclude)
    if not headers:
        raise Failure("no header to compile")
    excluded = sum(len(v) for v in taken.values())
    note("%d header(s)%s; project namespace(s): %s" % (
        len(headers), (", %d excluded" % excluded) if excluded else "", ", ".join(namespaces)))
    for rx, hit in taken.items():
        say("  excluded by %s: %s" % (rx, " ".join(hit)))
    ownership = Ownership(namespaces)
    tu = "".join("#include <%s>\n" % h for h in headers)
    layout = lay_out(compiler, flags, tu, ownership, args.jobs, "the headers")
    for mode in MODE_NAMES:
        recs = layout.per_mode[mode]
        own = sum(1 for k in recs if ownership.owns(k))
        say("  %-13s %6d records (%d of a project namespace) in %.1f s" % (mode, len(recs), own,
                                                                         layout.runs[mode].seconds))
    say("  probes: %d enumerations, %d templates of some modes only" % (layout.enums_probed, layout.records_probed))
    if args.dump_dir:
        os.makedirs(args.dump_dir, exist_ok=True)
        for mode in MODE_NAMES:
            with open(os.path.join(args.dump_dir, (label.strip(" :") + "." if label else "") + mode + ".layouts"), "w",
                      encoding="utf-8") as f:
                f.write(layout.runs[mode].stdout)
    found = compare(layout.per_mode, ownership)
    if found.own_compared < args.floor:
        raise Failure("%d records of a project namespace compared in every mode, under the floor of %d: the TU "
                      "does not reach what it must" % (found.own_compared, args.floor))
    if found.findings:
        note("FAIL -- %d record(s) differ between build modes:" % len(found.findings))
        for i, key in enumerate(sorted(found.findings)):
            if i == SHOWN_RECORDS:
                say("  ... and %d more: %s" % (len(found.findings) - i, ", ".join(sorted(found.findings)[i:])))
                break
            for line in show_finding(key, found.findings[key]):
                say(line)
        return 1
    note("OK -- %d records compared in %d modes, %d of a project namespace (floor %d), %d enumerations probed; "
         "none differs. Counted, not compared: %d record(s) of another namespace that exist in some modes only, "
         "%d enumeration(s) not probed%s"
         % (found.compared, len(layout.per_mode), found.own_compared, args.floor, layout.enums_probed,
            len(found.counted), len(layout.not_probed),
            (" (not probed: %s)" % ", ".join(layout.not_probed)) if layout.not_probed else ""))
    for i, k in enumerate(found.counted):
        if i == SHOWN_RECORDS:
            say("  ... and %d more" % (len(found.counted) - i))
            break
        say("  counted: %s" % k)
    return 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(prog=PROG, description="Compare the record layouts of a TU of headers across "
                                 "the build modes (NDEBUG, plain, _DEBUG, DEBUG, both); see the module's docstring.")
    ap.add_argument("--compiler", required=True)
    ap.add_argument("--floor", type=int,
                    help="records of the project's namespaces the compare must reach in every mode")
    ap.add_argument("--self-test", action="store_true", help="run the script's refusals on planted cases")
    ap.add_argument("--flags-file")
    ap.add_argument("--include-root")
    ap.add_argument("--tree", action="append", default=[])
    ap.add_argument("--header", action="append", default=[])
    ap.add_argument("--exclude", action="append", default=[])
    ap.add_argument("--namespace", action="append", default=[])
    ap.add_argument("--dump-dir")
    ap.add_argument("--jobs", type=int, default=len(MODES))
    ap.add_argument("flags", nargs="*", help="more compiler flags, after --")
    args = ap.parse_args(argv)

    if args.self_test:
        return self_test(args.compiler, args.flags_file, args.jobs)
    if args.floor is None:
        ap.error("--floor is required")
    if args.tree and not args.include_root:
        ap.error("--tree needs --include-root")
    if not args.tree and not args.header:
        ap.error("nothing to compile: give --header or --tree")
    if args.floor < 1:
        ap.error("--floor must be at least 1: a floor of 0 lets an empty compare pass")
    namespaces = args.namespace or ["qb"]
    for ns in namespaces:
        if not re.fullmatch(r"[A-Za-z_]\w*(?:::[A-Za-z_]\w*)*", ns):
            ap.error("--namespace %r is no namespace name" % ns)

    try:
        flags = (read_flags_file(args.flags_file) if args.flags_file else []) + list(args.flags)
        per_arch = split_architectures(flags)
        say("%s: %s, %d flag(s)%s" % (PROG, args.compiler, len(flags), (", %d architectures: one run each"
                                                                        % len(per_arch)) if len(per_arch) > 1 else ""))
        rc = 0
        for arch_flags in per_arch:
            label = (" -arch %s:" % arch_flags[-1]) if len(per_arch) > 1 else ""
            rc = max(rc, check_one(args.compiler, arch_flags, args, namespaces, label))
        return rc
    except Skip as exc:
        say("%s: SKIPPED -- %s" % (PROG, exc))
        return SKIP_STATUS
    except Failure as exc:
        say("%s: FAIL -- %s" % (PROG, exc))
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
