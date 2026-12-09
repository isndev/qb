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
clang computed for every record, record by record. It is the completeness authority for the layouts of the
records those headers define and instantiate; the text reader stays the early warning, line-precise, for
what no layout shows (below).

HOW IT READS
------------
Four modes, each with the other two macros undefined: release (`-DNDEBUG`), plain (none), `_DEBUG`
(`-D_DEBUG`), `DEBUG` (`-DDEBUG`) -- the build-mode macros `check-abi-macro-split.py` names. Each mode runs

    <compiler> <flags> -U.../-D... -fsyntax-only -w -Xclang -fdump-record-layouts-complete -x c++ -

on a TU of `#include <header>` lines, and clang prints the layout of every complete record of the TU: its
size, alignment, every base and every member at its offset -- the layouts of the bases and members held by
value printed inside it. A record is keyed by its name as clang prints it, template arguments included
(`struct std::array<int, 5>`); two modes agree on it when the SETS of layouts printed under its name are
equal (a local class's name repeats across functions; its layouts are compared as a set). The flags are the
caller's -- a target's include directories, definitions and options -- less any definition or undefinition
of the three macros (each mode sets its own), `-Werror*` and `-pedantic-errors` (a warning is no layout,
and `-w` silences them).

WHAT IS THE PROJECT'S
---------------------
The project's namespaces are `--namespace` (default `qb`, read from the trees: every namespace qb and the
three qbm modules declare is `qb` or nested in it -- `qb::http`, `qb::pg`, `qb::redis`, `qb::protocol`,
`qb::allocator`). A record whose OWN name -- its keyword and template arguments taken off -- is in one of
them (`qb::Event`, `qb::Event::(anonymous at ...)`, `qb::detail::box<std::string>`) is a FINDING when it
differs between two modes or exists in some modes only. A record of another namespace instantiated with the
project's types (`std::hash<qb::ActorId>`, `std::vector<qb::Event>`: a template argument names a project
namespace) is a finding when it exists in every mode and differs; one that exists in some modes only is
counted -- the standard library instantiates its traits in one mode alone (assert's machinery: 15 on qb's
tree, `std::__is_val_expr<class std::shared_ptr<class qb::CircuitBreaker> >` among them), and a record one
mode never has splits nothing. Any other record -- the standard library's, nlohmann's, the vendored
libraries' (`ska`, `nanolog`, `uuids`, which `check-abi-macro-split.py` does not scan either), the
platform's C structures, a function's local class -- is compared too, and is a finding when it differs and
a project record HOLDS it (as a base or a member held by value, an array of it, at any depth: the holder is
named with it); it is only counted when no project record holds it -- a type no project record holds by
value moves no project record's byte.

WHAT IT DOES NOT SEE
--------------------
  * a VTABLE: clang lays one out only when code generation needs it. Measured on qb's five umbrella headers
    (a TU with 205 dynamic records, 42 of them in `qb::`): `-Xclang -fdump-vtable-layouts` dumps none under
    `-fsyntax-only`, 7 under `-emit-llvm` and 128 under `-emit-llvm -femit-all-decls` -- 36 of them for a
    class of `qb::`, in 2.7 times the time. A virtual function added under a conditional to a class that has
    no other one adds the vtable pointer, a layout, and is seen; one added to a class that already has a
    vtable moves no byte of the record and is not: `check-abi-macro-split.py`'s rule 5 is that guard;
  * a template the headers never instantiate: it has no layout until something does (the text reader reads
    its text);
  * a header that is not in the TU, and a layout chosen by anything but the three macros -- the
    configuration's capabilities (`QB_HAS_SSL`, ...) are the ABI fingerprint's axes;
  * what is no layout: a function's signature or body (`assert`), a static member, an inline variable.

THE POSITIVE CONTROL
--------------------
Before the headers, every run compiles a planted fixture in the same four modes, with the same compiler and
flags, and compares it with the same code: for each of the three macros, a member, a base, a virtual
function (the class's only one), an alignment, an enumeration's underlying type and an enumeration widened by
an enumerator (each used by a member), a class template instantiated by a member, and a record that exists
under the conditional only, a record of another namespace held by a project record, and one instantiated
with a project type -- each its own record, each under a conditional on that macro. Every planted record
must be named, for the reason planted, as differing in that macro's mode and in no other; a twin whose
conditional changes no layout (static members, member functions, an alias, a function body) must not be
seen differing; a record of another namespace that differs and that no project record holds, and one
instantiated with a project type in that mode only, must be counted, not named. A control that does not come
out exactly so fails the run: a broken oracle is never green.

REFUSING TO PASS VACUOUSLY
--------------------------
The run FAILS, saying why, when: the compiler cannot be run; a mode does not compile (its errors are
printed); a mode prints no layout; fewer records of a project namespace than `--floor` were compared in
every mode; an
`--exclude` matches no header of the trees (an exclusion that outlives its file); a mode declared
`--known-failing` compiles (the failure it names is gone: compare its layouts, drop the declaration). A
compiler that does not take `-Xclang -fdump-record-layouts-complete` (not clang, or a clang without it) ends
the run SKIPPED, exit status 77, with what the compiler said.

`--known-failing MODE=REASON` declares a mode the headers do not compile in: the mode is compiled all the
same, must FAIL, and the reason and its first errors are printed at every run. A mode the headers refuse
splits no layout -- there is nothing to compare --, and the day it compiles the run fails until its
layouts are compared.

USAGE
-----
    check-abi-layout-modes.py --compiler clang++ --floor N
                              [--flags-file FILE] [--include-root DIR --tree SUBDIR ...]
                              [--header H ...] [--exclude REGEX ...] [--namespace NS ...]
                              [--known-failing MODE=REASON ...] [--dump-dir DIR] [--jobs N] [-- FLAG ...]
    check-abi-layout-modes.py --self-test --compiler clang++ [--flags-file FILE]

`--flags-file` holds one compiler argument per line (CMake writes it, cmake/qbAbiLayout.cmake); a line
`SHELL:a b` is split as a shell would. `--header` names a header as the TU includes it (`qb/main.h`), in
order, first; `--tree SUBDIR` adds every `.h` and `.hpp` under `--include-root`/SUBDIR, sorted, less those an
`--exclude` (a regular expression searched in the path relative to the include root) matches. `--floor` is
the number of records of a project namespace the compare must reach in every mode. `--dump-dir` keeps each
mode's layouts. `--self-test` runs the refusals above on planted headers -- each must refuse, with its words,
and the sound cases pass -- with the compiler and flags given; off Windows, three stand-in compilers too: one
that refuses the dump option (a skip), one that prints nothing, and the real one blind to the three macros,
under which the positive control must fail the run.

Exit status: 0 no difference (and the control came out exactly), 1 a finding or a failure, 2 a usage error,
77 skipped (the compiler dumps no layout).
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

# (mode, the macro it defines or None); every mode undefines the other build-mode macros.
BUILD_MODE_MACROS = ("NDEBUG", "_DEBUG", "DEBUG")
MODES = (("release", "NDEBUG"), ("plain", None), ("_DEBUG", "_DEBUG"), ("DEBUG", "DEBUG"))
MODE_NAMES = tuple(m for m, _ in MODES)
REFERENCE_MODE = "release"

DUMP_OPTIONS = ("-fsyntax-only", "-w", "-Xclang", "-fdump-record-layouts-complete", "-x", "c++", "-")
DUMP_MARK = "*** Dumping AST Record Layout"
# The record's line: offset 0, its name unindented -- `struct qb::Event`, and a specialization clang names by its
# preferred name with no keyword, `std::string_view` -- and ` (empty)` when it is.
HEAD_RE = re.compile(r"^\s*0 \| (?P<key>\S.*?)(?: \(empty\))?$")
UNKNOWN_OPTION_RE = re.compile(
    r"unknown argument|unrecognized command[- ]line option|unknown command line argument|"
    r"unsupported option|unknown option", re.IGNORECASE)
HEADER_SUFFIXES = (".h", ".hpp")
SKIP_STATUS = 77
DIFF_LINES = 60       # per record shown
SHOWN_RECORDS = 25    # records shown in full


class Failure(Exception):
    """A run that cannot conclude: said, exit status 1."""


class Skip(Exception):
    """The compiler dumps no layout: said, exit status 77."""


def say(msg: str = "") -> None:
    print(msg, flush=True)


# --------------------------------------------------------------------------------------------------------------
# Flags

def _mode_macro_flag(args: list[str], i: int) -> int:
    """How many arguments from args[i] define or undefine a build-mode macro (0: none)."""
    a = args[i]
    for opt in ("-D", "-U", "/D", "/U"):
        if a == opt and i + 1 < len(args):
            name = args[i + 1].split("=", 1)[0]
            return 2 if name in BUILD_MODE_MACROS else 0
        if a.startswith(opt) and len(a) > len(opt):
            name = a[len(opt):].split("=", 1)[0]
            return 1 if name in BUILD_MODE_MACROS else 0
    return 0


def clean_flags(raw: list[str]) -> tuple[list[str], list[str]]:
    """The caller's flags less the build-mode macros and the warning promotions; and what was dropped."""
    kept: list[str] = []
    dropped: list[str] = []
    i = 0
    while i < len(raw):
        n = _mode_macro_flag(raw, i)
        if n:
            dropped.append(" ".join(raw[i:i + n]))
            i += n
            continue
        a = raw[i]
        if a.startswith("-Werror") or a == "-pedantic-errors":
            dropped.append(a)
        else:
            kept.append(a)
        i += 1
    return kept, dropped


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


def mode_flags(macro: str | None) -> list[str]:
    return [("-D" if m == macro else "-U") + m for m in BUILD_MODE_MACROS]


# --------------------------------------------------------------------------------------------------------------
# The dump

def parse_dump(text: str) -> tuple[dict[str, frozenset[str]], int]:
    """{record key: the set of its layouts}, and the number of layouts read."""
    chunks = text.split(DUMP_MARK)
    if chunks[0].strip():
        raise Failure("the compiler printed something before its first layout: %r" % chunks[0].strip()[:200])
    records: dict[str, set[str]] = {}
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
        records.setdefault(head.group("key"), set()).add("\n".join(lines))
        count += 1
    return {k: frozenset(v) for k, v in records.items()}, count


OWN, MENTIONS = "own", "mentions"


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
    """Whose a record is: OWN (its own name is in a project namespace), MENTIONS (a template argument names one) or
    None (another namespace's)."""

    def __init__(self, namespaces: list[str]) -> None:
        alternatives = "|".join(re.escape(ns) for ns in namespaces)
        self.own = re.compile(r"^(?:%s)::" % alternatives)
        # At the start of a qualified name: not behind a name's character nor behind `::`.
        self.mentions = re.compile(r"(?<![\w:])(?:%s)::" % alternatives)

    def of(self, key: str) -> str | None:
        if self.own.match(own_name(key)):
            return OWN
        if self.mentions.search(key):
            return MENTIONS
        return None


# --------------------------------------------------------------------------------------------------------------
# The compare

class Finding:
    def __init__(self, why: str, layouts: dict[str, frozenset[str] | None], holders: list[str]) -> None:
        self.why, self.layouts, self.holders = why, layouts, holders


class Compared:
    """What the compare of the modes' records found."""

    def __init__(self) -> None:
        self.findings: dict[str, Finding] = {}
        # Differing records not reported: key -> True when the record exists in some modes only.
        self.counted: dict[str, bool] = {}
        self.own_compared = 0  # records of a project namespace present in every mode
        self.compared = 0  # records present in every mode


def partition(layouts: dict[str, frozenset[str] | None]) -> list[tuple[str, ...]]:
    """The modes grouped by what they hold for one record (None: absent), each group in MODES order."""
    groups: dict[frozenset[str] | None, list[str]] = {}
    for mode in MODE_NAMES:
        if mode in layouts:
            groups.setdefault(layouts[mode], []).append(mode)
    return sorted(tuple(g) for g in groups.values())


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
    return rest[0] == " " and not rest[1:].lstrip().startswith(("*", "&", "("))


def compare(per_mode: dict[str, dict[str, frozenset[str]]], ownership: Ownership) -> Compared:
    out = Compared()
    modes = [m for m in MODE_NAMES if m in per_mode]
    keys: set[str] = set()
    for recs in per_mode.values():
        keys.update(recs)
    whose = {key: ownership.of(key) for key in keys}
    foreign: dict[str, dict[str, frozenset[str] | None]] = {}
    for key in keys:
        layouts = {m: per_mode[m].get(key) for m in modes}
        present = all(v is not None for v in layouts.values())
        out.compared += present
        out.own_compared += present and whose[key] == OWN
        if len(set(layouts.values())) == 1:
            continue
        if whose[key] == OWN:
            out.findings[key] = Finding("its own", layouts, [])
        elif whose[key] == MENTIONS and present:
            out.findings[key] = Finding("instantiated with the project's", layouts, [])
        elif present:
            foreign[key] = layouts
        else:
            out.counted[key] = True
    if foreign:
        # Which project records hold a differing record of another namespace by value.
        holders: dict[str, list[str]] = {key: [] for key in foreign}
        for key in keys:
            if whose[key] is None:
                continue
            for recs in per_mode.values():
                for layout in recs.get(key, ()):
                    for line in layout.splitlines()[1:]:
                        text = _content(line)
                        for fkey, found in holders.items():
                            if key not in found and holds(text, fkey):
                                found.append(key)
        for key, layouts in foreign.items():
            if holders[key]:
                out.findings[key] = Finding("held by the project's", layouts, sorted(holders[key]))
            else:
                out.counted[key] = False
    return out


def show_finding(key: str, finding: Finding) -> list[str]:
    layouts = finding.layouts
    head = "  %s -- %s; modes %s" % (key, finding.why, " | ".join(",".join(g) for g in partition(layouts)))
    lines = [head]
    if finding.holders:
        lines.append("    held by: %s" % ", ".join(finding.holders))
    ref_mode = REFERENCE_MODE if REFERENCE_MODE in layouts else next(iter(layouts))
    ref = layouts[ref_mode]
    if any(v is None for v in layouts.values()):
        lines.append("    exists in %s only" % ", ".join(m for m, v in layouts.items() if v is not None))
        return lines
    for group in partition(layouts):
        if ref_mode in group:
            continue
        a = "\n\n".join(sorted(ref)).splitlines()
        b = "\n\n".join(sorted(layouts[group[0]])).splitlines()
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


def run_mode(compiler: str, flags: list[str], mode: str, macro: str | None, tu: str) -> ModeRun:
    cmd = [compiler, *flags, *mode_flags(macro), *DUMP_OPTIONS]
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
        futures = {mode: pool.submit(run_mode, compiler, flags, mode, macro, tu) for mode, macro in MODES}
        return {mode: f.result() for mode, f in futures.items()}


ANSI_RE = re.compile(r"\x1b\[[0-9;]*m")


def first_errors(stderr: str, limit: int = 12) -> list[str]:
    lines = [ANSI_RE.sub("", line) for line in stderr.splitlines() if line.strip()]
    errors = [line for line in lines if "error" in line.lower()]
    return (errors or lines)[:limit]


# --------------------------------------------------------------------------------------------------------------
# The positive control

CONTROL_NS = "qb_abi_layout_control"
OTHER_NS = "qb_abi_layout_other"
CONTROL_MACROS = (("NDEBUG", "ndebug", "#ifndef NDEBUG", "release"), ("_DEBUG", "udebug", "#ifdef _DEBUG", "_DEBUG"),
                  ("DEBUG", "debug", "#ifdef DEBUG", "DEBUG"))
# Each plant: the records it must make the compare NAME, and why (Finding.why).
PLANTS = {
    "member": [("struct {ns}::member_{t}", "its own")],
    "base": [("struct {ns}::base_{t}", "its own")],
    "virtual": [("struct {ns}::virtual_{t}", "its own")],
    "alignment": [("struct {ns}::align_{t}", "its own")],
    "enum-type": [("struct {ns}::enum_type_{t}", "its own")],
    "enum-wide": [("struct {ns}::enum_wide_{t}", "its own")],
    "template": [("struct {ns}::box_{t}<int>", "its own"), ("struct {ns}::boxed_{t}", "its own")],
    "one-mode": [("struct {ns}::only_{t}", "its own")],
    "held": [("struct {other}::contained_{t}", "held by the project's"), ("struct {ns}::holds_{t}", "its own")],
    "instantiated": [("struct {other}::wrap_{t}<struct {ns}::calm_{t}>", "instantiated with the project's")],
}
# And what it must NOT name: the twins, of the project's (their conditionals change no layout) and of another namespace
# (a difference no project record holds; an instantiation the project's code makes in one mode only).
COUNTED = {
    "struct {other}::noisy_{t}": False,
    "struct {other}::trait_{t}<struct {ns}::member_{t}>": True,
}
TWINS = ["struct {ns}::calm_{t}"]


def control_fixture() -> str:
    parts = ["#include <cstddef>", "#include <cstdint>"]
    for _macro, t, cond, _mode in CONTROL_MACROS:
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
}} // namespace {other}
namespace {other} {{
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
inline {other}::wrap_{t}<calm_{t}> wrapped_{t}{{}};
inline std::size_t trait_size_{t}() {{
{c}
    return sizeof({other}::trait_{t}<member_{t}>);
#else
    return 0;
#endif
}}
}} // namespace {ns}
""".format(ns=CONTROL_NS, other=OTHER_NS, t=t, c=cond))
    return "\n".join(parts) + "\n"


def check_control(found: Compared) -> list[str]:
    """What the control's compare got wrong (empty: it came out exactly)."""
    wrong: list[str] = []
    expected: dict[str, tuple[str, str, str]] = {}  # key -> (plant, why, mode)
    for _macro, t, _cond, mode in CONTROL_MACROS:
        for plant, names in PLANTS.items():
            for name, why in names:
                expected[name.format(ns=CONTROL_NS, other=OTHER_NS, t=t)] = (plant, why, mode)
    for key, (plant, why, mode) in sorted(expected.items()):
        finding = found.findings.get(key)
        if finding is None:
            wrong.append("the planted %s `%s` is not named" % (plant, key))
            continue
        want = sorted([(mode,), tuple(m for m in MODE_NAMES if m != mode)])
        got = partition(finding.layouts)
        if got != want:
            wrong.append("the planted %s `%s` is named for modes %s, not %s" % (plant, key, got, want))
        if finding.why != why:
            wrong.append("the planted %s `%s` is named as %r, not %r" % (plant, key, finding.why, why))
    for _macro, t, _cond, _mode in CONTROL_MACROS:
        holder = "struct %s::holds_%s" % (CONTROL_NS, t)
        contained = "struct %s::contained_%s" % (OTHER_NS, t)
        if contained in found.findings and found.findings[contained].holders != [holder]:
            wrong.append("`%s` is named as held by %s, not by `%s` alone"
                         % (contained, found.findings[contained].holders, holder))
        for twin in TWINS:
            twin = twin.format(ns=CONTROL_NS, other=OTHER_NS, t=t)
            if twin in found.findings or twin in found.counted:
                wrong.append("the twin `%s` is seen differing: its conditional changes no layout" % twin)
        for name, one_mode in COUNTED.items():
            key = name.format(ns=CONTROL_NS, other=OTHER_NS, t=t)
            if key not in found.counted:
                wrong.append("`%s` differs%s and is not counted" % (key, " in existence" if one_mode else ""))
            elif found.counted[key] != one_mode:
                wrong.append("`%s` is counted as %s" % (key, "existing in some modes only" if found.counted[key]
                                                         else "differing in every mode"))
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

def parse_modes(per_run: dict[str, ModeRun], skip_known: dict[str, str], what: str) -> dict[str, dict[str, frozenset[str]]]:
    per_mode: dict[str, dict[str, frozenset[str]]] = {}
    for mode in MODE_NAMES:
        r = per_run[mode]
        if mode in skip_known:
            continue
        if r.rc != 0:
            refused = [line for line in r.stderr.splitlines()
                       if UNKNOWN_OPTION_RE.search(line) and ("fdump-record-layouts-complete" in line or "Xclang" in line)]
            if refused:
                raise Skip("the compiler does not take -Xclang -fdump-record-layouts-complete: %s" % refused[0].strip())
            raise Failure("the %s mode does not compile %s (exit status %d):\n%s"
                          % (mode, what, r.rc, "\n".join("    " + line for line in first_errors(r.stderr))))
        records, count = parse_dump(r.stdout)
        if count == 0:
            raise Failure("the %s mode compiled %s and printed no layout" % (mode, what))
        per_mode[mode] = records
    return per_mode


# --------------------------------------------------------------------------------------------------------------
# The self-test: the refusals, each on a planted case

SELF_TEST_HEADERS = {
    "planted/clean.h": "namespace qb {\nstruct clean_a {\n    int a;\n};\nstruct clean_b {\n    long b;\n};\n}\n",
    "planted/layout.h": ("namespace qb {\nstruct planted_layout {\n    int a;\n#ifndef NDEBUG\n    int debug_only;\n#endif\n"
                         "};\n}\n"),
    "planted/refuse_udebug.h": "#ifdef _DEBUG\n#error planted: this header refuses _DEBUG\n#endif\nnamespace qb {\nstruct r {\n};\n}\n",
    "planted/refuse_debug.h": "#ifdef DEBUG\n#error planted: this header refuses DEBUG\n#endif\nnamespace qb {\nstruct s {\n};\n}\n",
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
        cases = [
            ("a sound header passes", [compiler, "--header", "planted/clean.h", "--floor", "2"], 0,
             "OK -- "),
            ("a member under NDEBUG is named", [compiler, "--header", "planted/layout.h", "--floor", "1"], 1,
             "struct qb::planted_layout -- its own; modes plain,_DEBUG,DEBUG | release"),
            ("a mode that does not compile fails the run", [compiler, "--header", "planted/refuse_udebug.h",
                                                            "--floor", "1"], 1,
             "the _DEBUG mode does not compile the headers"),
            ("a floor not met fails the run", [compiler, "--header", "planted/clean.h", "--floor", "3"], 1,
             "2 records of a project namespace compared in every mode, under the floor of 3"),
            ("a missing compiler fails the run", [os.path.join(tmp, "no-such-compiler"), "--header", "planted/clean.h",
                                                  "--floor", "1"], 1, "cannot run the compiler"),
            ("a declared failing mode that fails passes, said", [compiler, "--header", "planted/refuse_debug.h",
                                                                 "--floor", "1", "--known-failing", "DEBUG=planted"],
             0, "the DEBUG mode does not compile, as declared: planted"),
            ("a declared failing mode that compiles fails the run", [compiler, "--header", "planted/clean.h", "--floor",
                                                                     "1", "--known-failing", "DEBUG=planted"], 1,
             "is declared --known-failing (planted) and compiles now"),
            ("a tree less its exclusions passes", [compiler, "--include-root", inc, "--tree", "planted", "--exclude",
                                                   "/(refuse_|layout)", "--floor", "2"], 0, "OK -- "),
            ("an exclusion that excludes nothing fails the run", [compiler, "--include-root", inc, "--tree", "planted",
                                                                  "--exclude", "/no_such_header", "--floor", "1"], 1,
             "an exclusion that excludes nothing"),
        ]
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
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                rc = main(["--compiler", cxx, *rest, *common, *extra])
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
        say("%s: self-test: %s -- %d case(s), %d wrong" % (PROG, "OK" if not wrong else "FAIL", len(cases), wrong))
        return 1 if wrong else 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(prog=PROG, description="Compare the record layouts of a TU of headers across "
                                 "the build modes (NDEBUG, plain, _DEBUG, DEBUG); see the module's docstring.")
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
    ap.add_argument("--known-failing", action="append", default=[], metavar="MODE=REASON")
    ap.add_argument("--dump-dir")
    ap.add_argument("--jobs", type=int, default=4)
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
    known: dict[str, str] = {}
    for item in args.known_failing:
        mode, sep, reason = item.partition("=")
        if not sep or mode not in MODE_NAMES or not reason.strip():
            ap.error("--known-failing wants MODE=REASON, MODE one of %s, with a reason: %r" % (", ".join(MODE_NAMES), item))
        known[mode] = reason.strip()
    if REFERENCE_MODE in known:
        ap.error("--known-failing %s: the release mode is the reference every other mode is compared with" % REFERENCE_MODE)
    namespaces = args.namespace or ["qb"]
    for ns in namespaces:
        if not re.fullmatch(r"[A-Za-z_]\w*(?:::[A-Za-z_]\w*)*", ns):
            ap.error("--namespace %r is no namespace name" % ns)

    try:
        raw = read_flags_file(args.flags_file) if args.flags_file else []
        flags, dropped = clean_flags(raw + list(args.flags))
        say("%s: %s, %d flag(s)%s" % (PROG, args.compiler, len(flags),
                                       (" -- dropped: " + " ".join(dropped)) if dropped else ""))

        # 1. The positive control, before the headers.
        control_runs = run_modes(args.compiler, flags, control_fixture(), args.jobs)
        control = compare(parse_modes(control_runs, {}, "the control's fixture"), Ownership([CONTROL_NS]))
        wrong = check_control(control)
        if wrong:
            say("%s: FAIL -- the positive control did not come out exactly; the compare cannot be trusted:" % PROG)
            for w in wrong:
                say("  " + w)
            return 1
        say("%s: control -- %d planted records named, each in its macro's mode alone; %d twins and %d differing "
            "records the project's hold nothing of not named" % (PROG, len(control.findings),
                                                                 len(TWINS) * len(CONTROL_MACROS), len(control.counted)))

        # 2. The headers.
        headers, taken = collect_headers(args.include_root, args.tree, args.header, args.exclude)
        if not headers:
            raise Failure("no header to compile")
        excluded = sum(len(v) for v in taken.values())
        say("%s: %d header(s)%s; project namespace(s): %s" % (
            PROG, len(headers), (", %d excluded" % excluded) if excluded else "", ", ".join(namespaces)))
        for rx, hit in taken.items():
            say("  excluded by %s: %s" % (rx, " ".join(hit)))
        tu = "".join("#include <%s>\n" % h for h in headers)
        runs = run_modes(args.compiler, flags, tu, args.jobs)
        for mode, reason in known.items():
            r = runs[mode]
            if r.rc == 0:
                raise Failure("the %s mode is declared --known-failing (%s) and compiles now: drop the declaration, "
                              "its layouts must be compared" % (mode, reason))
            say("%s: the %s mode does not compile, as declared: %s" % (PROG, mode, reason))
            for line in first_errors(r.stderr, 4):
                say("    " + line)
        per_mode = parse_modes(runs, known, "the headers")
        ownership = Ownership(namespaces)
        for mode in MODE_NAMES:
            if mode in per_mode:
                recs = per_mode[mode]
                own = sum(1 for k in recs if ownership.of(k) == OWN)
                say("  %-8s %6d records (%d of a project namespace) in %.1f s" % (mode, len(recs), own,
                                                                                 runs[mode].seconds))
        if args.dump_dir:
            os.makedirs(args.dump_dir, exist_ok=True)
            for mode in MODE_NAMES:
                with open(os.path.join(args.dump_dir, mode + ".layouts"), "w", encoding="utf-8") as f:
                    f.write(runs[mode].stdout)
        found = compare(per_mode, ownership)
        if found.own_compared < args.floor:
            raise Failure("%d records of a project namespace compared in every mode, under the floor of %d: the TU "
                          "does not reach what it must" % (found.own_compared, args.floor))
        if found.findings:
            say("%s: FAIL -- %d record(s) differ between build modes:" % (PROG, len(found.findings)))
            for i, key in enumerate(sorted(found.findings)):
                if i == SHOWN_RECORDS:
                    say("  ... and %d more: %s" % (len(found.findings) - i, ", ".join(sorted(found.findings)[i:])))
                    break
                for line in show_finding(key, found.findings[key]):
                    say(line)
            return 1
        one_mode = sorted(k for k, v in found.counted.items() if v)
        laid_out = sorted(k for k, v in found.counted.items() if not v)
        say("%s: OK -- %d records compared in %d modes, %d of a project namespace (floor %d); none differs. "
            "Not the project's and held by none of its records: %d differing, %d existing in some modes only"
            % (PROG, found.compared, len(per_mode), found.own_compared, args.floor, len(laid_out), len(one_mode)))
        for i, k in enumerate(laid_out + one_mode):
            if i == SHOWN_RECORDS:
                say("  ... and %d more" % (len(laid_out) + len(one_mode) - i))
                break
            say("  counted: %s" % k)
        return 0
    except Skip as exc:
        say("%s: SKIPPED -- %s" % (PROG, exc))
        return SKIP_STATUS
    except Failure as exc:
        say("%s: FAIL -- %s" % (PROG, exc))
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
