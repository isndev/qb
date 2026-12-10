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
clang computed for every record, record by record, and the underlying type of every enumeration a record of
every mode holds by value as a member, whatever its spelling. It is the authority for the layouts the TU lays
out -- the reach is measured, below, not assumed: a class template has no layout until a specialization of it is
laid out --; the text reader stays the early warning, line-precise, for what no layout shows (below) -- and it
skips the vendored headers (`/vendor/`), which only this script reads, through the headers that include them.

HOW IT READS
------------
Seven modes: release (`-DNDEBUG`), plain (none), `_DEBUG` (`-D_DEBUG`), `DEBUG` (`-DDEBUG`) and `_DEBUG+DEBUG`
(both, as Windows and Xcode Debug builds often have them), each with the other build-mode macros undefined
-- the macros `check-abi-macro-split.py` names -- and compiled at `-O0`; and O2 and Os, no macro, compiled at
`-O2` and `-Os`. The optimizer's level is a build mode too (round 20, review F, d7): GCC and Clang define
`__OPTIMIZE__` from `-O1` on, `__OPTIMIZE_SIZE__` at `-Os` and `__NO_INLINE__` at `-O0`, from the consumer's `-O`
-- its `CMAKE_BUILD_TYPE` --, and a member under `#ifndef __OPTIMIZE__` is one more in a Debug consumer than in a
Release one. No mode defines one of them by hand: the level is given, after the caller's flags. Each mode runs

    <compiler> <flags> -D.../-U... -fsyntax-only -w -Xclang -fdump-record-layouts-complete
               -Xclang -fdump-record-layouts-canonical -x c++ -

on a TU of `#include <header>` lines, and clang prints the layout of every complete record of the TU: its
size, data size and alignment, every base and every member at its offset with its CANONICAL type -- an alias
printed as the type it names, so a member whose alias widens prints another type even where the next
member's alignment absorbs the width -- and the layouts of the bases and members held by value inside it. A
record is keyed by its name as clang prints it, template arguments included (`struct std::array<int, 5>`),
a lambda's closure by its place (`class (lambda at qb/io/async/listener.h:931:39)`), the path of a place
normalised (`qb/io/async/../system/sys__socket.h` is `qb/io/system/sys__socket.h`: a header is one place
whichever spelling a mode entered it by first). clang prints a function's local class without its function
(`struct Busy`), and a closure of a function template once per instantiation under one place: such a key
names several records, and holds their layouts as a multiset.

An enumeration prints by its name alone (`enum qb::level l`, `qb::state_t s` for one a typedef names), its
underlying type nowhere: a second compile per mode appends a PROBE for every member of a record present in
every mode whose type may be an enumeration -- not a builtin type, a record, a pointer, a reference, a function --
that takes the type from the MEMBER: `template std::size_t qb_abi_member_probe<7, decltype(qb::route::kind)>();`,
its cv-qualifiers and array extents taken off, instantiates `qb_abi_enum_probe<E>` -- a record of the
underlying type, the enumeration and a `char` -- when the type is an enumeration (`std::is_enum_v`), and
nothing otherwise. A const or volatile member, an enumeration a typedef names and an unnamed one are probed
alike; explicit instantiation names a private member too; the members of an anonymous union or structure are
the record's own, and those of a member of an unnamed type are reached through its name (`state.kind`). A
member whose type has a spelling is probed by it as well (`qb_abi_member_probe<8, enum qb::level>`) -- the
only probe of a closure's capture or a local class's member, whose record C++ cannot name, and the one that
reaches a local class's member when a structure of the global namespace has its name and a member of the
same name (the two print alike, `struct Busy`). A probe is trusted only for the record it names, and three rules
say what that covers. (1) A SPELLING that names several records in some mode -- a key of several layouts, or keys
of one spelling (`struct`, `class`, `union` of one name: a local class named as a structure, a class or a union of
the global namespace) -- makes no probe: neither through it nor of a type spelled in its scope. (2) A probe whose
second compile ADDS a layout under a key the first compile has named a stand-in its own spelling declared --
`slot<struct key2>` at namespace scope declares `::key2`, and `slot<key2>` then prints like the local key's
specialization --: every probe through that spelling is dropped. (3) A member printed `enum ...` is probed only
when the second compile holds that enumeration's probe, `qb_abi_enum_probe<enum ...>`, in every mode: an alias or
a namespace of a local class's name compiles the spelling for another entity, which is no enumeration of that
name. A member no probe then reaches is NOT PROBED. An enumeration held through `_Atomic(E)` (libc++'s
`std::atomic<E>`) is probed by E's spelling; an unnamed bit-field holds nothing and is no member. A type is read
through the scopes clang prints it with: an anonymous namespace (`qb::(anonymous namespace)::e`) and, from clang 22,
the function that declares a local class (`qb::f(int)::holder::e`, which Apple clang 21 prints `holder::e`) --
`operator==`, `operator[]` and a conversion function among them -- are scopes, not a function's type; a type clang
prints `enum ...` IS an enumeration, whatever scopes it is printed through, and only what follows its last `::` is
read for a declarator (a pointer, a reference). A builtin type whose name is a keyword (`int`, `__int128`,
`_Float16`) is no enumeration and is never probed; one that clang prints by a name a program may declare too --
`nullptr_t`, which libstdc++ declares in `std` alone, `__mfp8`, and `char8_t`, a keyword from C++20 only (under
C++17 or `-fno-char8_t` a program may name a type so) -- is probed by its spelling first, and taken for the builtin
only when that probe does not compile. A probe that does not compile is dropped and the second compile runs again.
A member none of whose probes compiles and holds is NOT PROBED, and that fails the run -- the safe side: an
enumeration whose name C++ cannot spell at namespace scope, one a function or its local class declares, one of a
class template's specialization keyed by a local class or a closure. Its way out, which the failure says: declare
the enumeration where C++ can name it -- out of the function, out of the class template, an alias left in the class
(as `tcp::connector`'s phase is, `qb::io::async::detail::connector_phase`) --, or, for an enumeration whose
definition reads the template's parameter, the KEY out of the function. The probe is compared as any record: its
underlying type -- its size and its signedness (`signed char` against `unsigned char`) --, alignment, mode against
mode. The probes need C++17.

THE REACH
---------
A class template has no layout until a specialization of it is laid out, and a project's headers name few of
theirs: qb's name 38 of the 145 class templates their text defines. `--instantiations HEADER` is included after the
tree's headers: one specialization of each class template, with stub arguments at namespace scope, each laid out
(`sizeof`, or an object) -- qb's is `tests/core/unit/build-contracts/abi-layout/instantiations.h`. The run counts the
class templates of a project namespace with a specialization laid out in every mode, prints it, and holds it to
`--template-floor`. With `--not-laid-out FILE`, a census BY TEXT of the class templates the tree's headers define
at namespace scope (`template <...> class|struct|union name` followed by its body or its bases; not a partial or an
explicit specialization, not a member template, not a declaration) is held against what is laid out: a template
neither laid out nor listed in FILE with its reason (`name  reason`), a listed one that is laid out, and a listed one
no header defines any longer fail the run; a reason that begins `conditional:` names a template laid out in some
configurations only (qb's own `expected`, where the standard library has none), neither required nor refused. The
census is a reader of the text, not a compiler: a class template a macro declares is not seen.

The flags are the caller's -- a target's include directories, definitions and options -- and each mode's
own `-D`/`-U` of the three macros and its `-O` come after them: the `-DNDEBUG` of CMake's Release flags is undone
in every mode but release, its `-O3` in every mode. `-w` comes after them too: a warning is no layout, and under it
`-Werror`, `-Werror=...` and `-pedantic-errors` fail nothing (measured). Several `-arch` (an Apple universal build):
the driver reads the TU from stdin for the first architecture only, so the run is made once per
architecture, each with its own control, and fails when one does.

WHAT IS A FINDING
-----------------
  * A record present in every mode whose layouts differ -- whoever owns it: qb's own, a vendored library's
    (`uuids::uuid` is the public `qb::uuid`, returned by value from the library; nanolog's `NanoLogLine` is
    built inline by `QB_LOG_*` in the consumer and read by the library), the standard library's, a C
    structure, a local class or a lambda's closure of an inline function (a static of one is one object per
    program). A record of another namespace is named with the records that hold it by value -- as a base or
    a member, const or not, an array of it, at any depth --, and an enumeration's probe with the records
    that hold the enumeration. Under a key that names several records, the layouts differ when two modes
    each hold a layout the other holds fewer of -- a record changed; some modes holding MORE records, every
    record of the others among them (a debug-only copy of a closure, an instantiation of their own), is no
    difference: it is counted.
  * A record of a project namespace (`--namespace`; qb's call names `qb`, `nanolog`, `ska` and `uuids` --
    every namespace qb and the three qbm modules declare is `qb` or nested in it, and the three others are
    the vendored libraries qb ships) whose OWN name -- its keyword and template arguments taken off -- is in
    one of them, and that exists in some modes only: a shipped header declares a type in one build mode
    alone. So is a specialization of one of their templates that exists in some modes only, whatever the
    other modes hold: a mode may SELECT it (a static or an inline variable of the type a mode chooses, one
    object per program of two layouts -- whether or not the other mode's choice exists anyway), or only those
    modes instantiate it (an `assert`, a function body that names it): the run cannot tell the two apart, and
    takes the safe side. That is the price of the second, and the finding says its way out: instantiate in
    every mode, outside the conditional, each record it names -- `static_assert(sizeof(qb::checked<long>) != 0,
    "...");`, one a record (a nested `promise_type` is a record of its own) -- and it is compared like any
    record. A closure or a local class that a specialization's member initializer declares
    (`qb::keyed<long>::(lambda at ...)`) is a record of a project namespace by its name too: its way out is the
    object, `static_assert(sizeof(qb::keyed<long>{}) != 0, "...")`, which instantiates the initializers. The
    self-test runs the four. Closures and local classes of a function, which have no name of a project
    namespace, are not under this rule (counted, above).
  * A member of a record of every mode that may be an enumeration and that no probe reaches (above): an
    enumeration not compared is not passed.
  * Counted, not reported: a record of another namespace that exists in some modes only -- the standard
    library instantiates its traits in the modes without `NDEBUG` alone (assert's machinery: 15 on qb's tree,
    `std::__is_val_expr<class std::shared_ptr<class qb::CircuitBreaker> >` among them); a record one mode
    never has holds no object of the other mode's -- and a key some modes hold more records under (above).

WHAT IT DOES NOT SEE
--------------------
  * a VTABLE is NOT compared: clang lays one out only when code generation needs it. Measured on qb's
    five umbrella headers (a TU with 205 dynamic records, 42 of them in `qb::`): `-Xclang
    -fdump-vtable-layouts` dumps none under `-fsyntax-only`, 7 under `-emit-llvm` and 128 under `-emit-llvm
    -femit-all-decls` -- 36 of them for a class of `qb::`, not every one, in 2.7 times the time. A virtual
    function added under a conditional to a class that has no other one adds the vtable pointer, a layout,
    and is seen; one added to a class that already has a vtable moves no byte of the record and is not:
    `check-abi-macro-split.py`'s rule 5 is that guard for qb's own headers, and none for the vendored ones;
  * a class template no specialization of which is laid out: it has no layout until something does. The census
    (THE REACH) names every one the tree's text defines; a vendored library's are not in the tree, and a
    specialization laid out is one specialization: a width a template's ARGUMENT selects in another one is not seen;
  * a probe through a spelling that names one entity in the probe and another in the record (rule 3) when both
    are enumerations of one printed name -- a namesake enumeration of the global namespace and the local class's:
    the probe holds, of the other one; a typedef a FUNCTION declares of a builtin's name (`nullptr_t`,
    `char8_t`): the probe of the name compiles for the global one, or for none;
  * an enumeration that no record of every mode holds by value as a member: one held through a pointer, a
    reference or a heap container -- a `std::vector<E>`'s element, whose stride follows the mode --, one a
    static member or a function's parameter has (a `std::array<E, N>`, a `std::optional<E>`, a `std::pair`, a
    `std::atomic<E>` hold it by value and are seen);
  * an enumerator's VALUE: an enumerator declared under a conditional renumbers the ones after it and moves no
    byte (`enum class state : std::uint8_t { running, #ifndef NDEBUG checking, #endif stopped }`): no layout
    shows it, and this script leaves it to the reader of the text;
  * under a key that names several records (a local class's name, a closure's place): some modes holding a
    record of a layout the others have none of while every record of the others is among theirs -- the
    debug-only `qb::io::async::task<short>` brings a `final_awaiter` of its own -- is taken for an
    instantiation of those modes, not a change; and records that trade their exact layouts between modes, or
    any permutation of them, compare equal;
  * a closure or a local class that a mode selects from two places of a function's code: each exists in some
    modes only, as a record of another namespace, and is counted; the type of a static or an inline variable
    that a mode selects among a template of another namespace's specializations (`std::array<tick_t, 4>`) or
    among builtin types;
  * per contra, a specialization of a project template that only a function body or an `assert` of some modes
    instantiates is named, though no object of it crosses a build (the price above): the finding says what it
    saw, "exists in some modes only", and that a selection and an instantiation look alike;
  * a header that is not in the TU, a combination of macros that is none of the seven modes (`NDEBUG` with
    `DEBUG`, `NDEBUG` at `-O2`), and a layout chosen by anything but the three macros and the optimizer's level
    (`-O1` and `-O3` define what `-O2` does; `-Og`, `-Oz` and `-ffast-math`'s macros are not compiled) -- the
    configuration's capabilities
    (`QB_HAS_SSL`, ...) are the ABI fingerprint's axes;
  * what is no layout: a function's signature or body (`assert`), a static member, an inline variable of a
    type that is the same in every mode.

THE POSITIVE CONTROL
--------------------
Before the headers, every run compiles a planted fixture in the same seven modes, with the same compiler and
flags, through the same two compiles and the same compare. For each of the three macros and of three conditionals on
the optimizer's macros (`#ifndef __OPTIMIZE__`, `#ifdef __OPTIMIZE_SIZE__`, `#ifdef __NO_INLINE__`): a member, a base,
a virtual function (the class's only one), an alignment, an alias whose width the next member's alignment
absorbs, an enumeration's underlying type absorbed the same way -- held by a member, a const member and a
volatile one, an enumeration a typedef names, an unnamed one, one in a member of unnamed type, one a local
class holds and one a local class named as a structure of the global namespace holds --, an
enumeration's underlying type and one widened by an enumerator (each with a member behind it), a class
template instantiated by a member, a record that exists under the conditional only, a template that only
that mode instantiates with a member under it and one with none, the two specializations a static of the
mode's type selects and a selection whose other side is held in every mode anyway, an enumeration held through
`std::atomic` whose underlying type changes its signedness alone, a record of another namespace held as a member and one held as a
base, one held by nothing, one instantiated with a project type, a local class, two local classes of one name of
two layouts and two of one layout, and a lambda's capture -- each under a conditional on that macro; an alias and
an enumeration selected through a constant derived from `NDEBUG` (as `qb::debug` is); and a member under `_DEBUG`
and `DEBUG` together. Every planted record must be named, for the reason planted, as differing in exactly the
modes its conditional selects, and every probed one with the records that hold it; a twin whose conditional
changes no layout (static members, member functions, an alias, a function body) must not be seen differing, a
specialization instantiated in every mode by a `static_assert` outside the conditional (the way out) must not be
named, nor an unnamed bit-field of an enumeration type; an instantiation of another namespace's template in some modes only must be
counted, and two closures of a function template that one mode instantiates more -- a copy, and one of another
layout -- must be counted as held more, not named. No member of the fixture may be left not probed. A
control that does not come out exactly so fails the run: a broken oracle is never green.

REFUSING TO PASS VACUOUSLY
--------------------------
The run FAILS, saying why, when: the compiler cannot be run; a mode does not compile (its errors are
printed) -- a build-mode macro that breaks the headers is a finding too: until 3.4, a `DEBUG` macro rewrote
nanolog's `LogLevel::DEBUG` and no translation unit that defined it compiled `<qb/io.h>` (Huly QB-1284); the
second compile fails where no probe is to blame; a member that may be an enumeration is reached by no probe; a
mode prints no layout; fewer records of a project namespace than `--floor` were compared in every mode; fewer class
templates of a project namespace than `--template-floor` were laid out; the census finds a template neither laid
out nor listed, or a list that names one laid out or one no header defines; `--not-laid-out` is given without a
`--template-floor` (a census of a TU that lays out no template would pass); an `--exclude` matches no header of the
trees (an exclusion that outlives its file). Every failure is printed before the floors': the run says all it saw.
A compiler that does not take
`-Xclang -fdump-record-layouts-complete` (not clang, or a clang without it) ends the run SKIPPED, exit status 77,
with what the compiler said.

USAGE
-----
    check-abi-layout-modes.py --compiler clang++ --floor N
                              [--flags-file FILE] [--include-root DIR --tree SUBDIR ...]
                              [--header H ...] [--exclude REGEX ...] [--namespace NS ...]
                              [--instantiations HEADER] [--template-floor N] [--not-laid-out FILE]
                              [--dump-dir DIR] [--jobs N] [-- FLAG ...]
    check-abi-layout-modes.py --self-test --compiler clang++ [--flags-file FILE]

`--flags-file` holds one compiler argument per line (CMake writes it, cmake/qbAbiLayout.cmake); a line
`SHELL:a b` is split as a shell would. `--header` names a header as the TU includes it (`qb/main.h`), in
order, first; `--tree SUBDIR` adds every `.h` and `.hpp` under `--include-root`/SUBDIR, sorted, less those an
`--exclude` (a regular expression searched in the path relative to the include root) matches. `--namespace`
names a project namespace (default `qb`). `--floor` is the number of records of a project namespace the
compare must reach in every mode. `--dump-dir` keeps each mode's layouts. `--self-test` runs the refusals
above on planted headers -- each must refuse, with its words, and the sound cases pass, a caller's `-DNDEBUG`
and a warning made an error among them, a header entered by two spellings of its path must be one place, an
enumeration a function declares, one of a local class whose values a mode changes -- whichever scope the compiler
prints its type with, `operator==`, `operator<` and `operator[]` among the functions, typedef-named ones too, through
an anonymous namespace, a lambda's call operator and an unnamed structure -- and
one of a local class named as a structure, a class or an alias of the global namespace, or by a structure or a class
that declares a namesake enumeration, and one of a specialization a probe's spelling stands in for, must fail the run as
not probed, saying the way out, one of an anonymous namespace and ones a typedef names `half` or `char8_t` must be
probed, a builtin type no probe can spell must not fail it, each price's way out must pass, the census must refuse a
template neither laid out nor listed, a listed one laid out, a listed one no header defines and a run without a
template floor, the template floor must hold, a member not probed must be said with a floor not met, a table of
printed member types must read as it says (a type printed `enum ...` through a scope the scope reader does not take is
an enumeration), an instantiation
header must lay out a template whose width a derived constant selects, and with a flags file qb's own class
templates keyed by types a function declares -- the QUIC handler's among them -- must pass -- with the compiler
and flags given (C++17 when no flags file gives a standard); off Windows, three stand-in compilers too: one that
refuses the dump option (a skip), one that prints nothing, and the real one blind to the three macros and one
blind to the optimization level, under which the positive control must fail the run; a member under `__OPTIMIZE__`
and one under `__OPTIMIZE_SIZE__` must be named in the modes their level selects; on macOS, two architectures, the
second of which a planted header splits.

Exit status: 0 -- the control came out exactly and no record differs between modes (what is counted is
listed: not a difference, as above); 1 a finding or a failure; 2 a usage error; 77 skipped (the compiler
dumps no layout).
"""

from __future__ import annotations

import argparse
import collections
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

# (mode, the build-mode macros it defines, its optimization level); every mode undefines the other macros. The level is
# a build mode too (round 20, review F, d7): GCC and Clang define __OPTIMIZE__ from -O1 on, __OPTIMIZE_SIZE__ at -Os and
# __NO_INLINE__ at -O0, from the consumer's -O -- its CMAKE_BUILD_TYPE. The macro modes are compiled at -O0, O2 and Os
# at theirs, each after the caller's flags: no optimizer macro is defined by hand.
BUILD_MODE_MACROS = ("NDEBUG", "_DEBUG", "DEBUG")
OPTIMIZER_MACROS = ("__OPTIMIZE__", "__OPTIMIZE_SIZE__", "__NO_INLINE__")
MODES = (("release", ("NDEBUG",), "-O0"), ("plain", (), "-O0"), ("_DEBUG", ("_DEBUG",), "-O0"),
         ("DEBUG", ("DEBUG",), "-O0"), ("_DEBUG+DEBUG", ("_DEBUG", "DEBUG"), "-O0"), ("O2", (), "-O2"),
         ("Os", (), "-Os"))
MODE_NAMES = tuple(m for m, _, _ in MODES)
MODE_MACROS = {m: d for m, d, _ in MODES}
MODE_LEVEL = {m: o for m, _, o in MODES}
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
MEMBER_PROBE = "qb_abi_member_probe"
# A member's probe takes its type from the member itself (decltype), cv-qualifiers and array extents off: an enumeration
# -- named, typedef-named or unnamed, const or volatile -- instantiates the enumeration's probe, anything else nothing.
PROBE_PRELUDE = ("#if __cplusplus < 201703L\n#error the layout oracle's probes need C++17 or later\n#endif\n"
                 "#include <cstddef>\n#include <type_traits>\n"
                 "template <class E> struct %s { std::underlying_type_t<E> underlying; E value; char after; };\n"
                 "template <std::size_t N, class M, class E = std::remove_cv_t<std::remove_all_extents_t<M>>>\n"
                 "std::size_t %s() { if constexpr (std::is_enum_v<E>) return sizeof(%s<E>); else return 0; }\n"
                 % (ENUM_PROBE, MEMBER_PROBE, ENUM_PROBE))
PROBE_OPTIONS = ("-ferror-limit=0",)  # every probe that does not compile is named at once
PROBE_ATTEMPTS = 6  # a probe that does not compile, or that names another record, is dropped and the second
                    # compile runs again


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
    return [("-D" if m in defined else "-U") + m for m in BUILD_MODE_MACROS] + [MODE_LEVEL[mode]]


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

# A place clang names a record by -- a closure, an unnamed or anonymous record -- carries the path of its header as the
# preprocessor first entered it (`qb/io/async/../system/sys__socket.h`): normalised, one header is one place whichever
# spelling a mode reached it by first.
PLACE_RE = re.compile(r"\((lambda|unnamed|anonymous) at (.+?):(\d+):(\d+)\)")


def _normal_place(m: re.Match) -> str:
    return "(%s at %s:%s:%s)" % (m.group(1), os.path.normpath(m.group(2)), m.group(3), m.group(4))


def parse_dump(text: str) -> tuple[dict[str, Layouts], int]:
    """{record key: the multiset of its layouts}, and the number of layouts read."""
    chunks = PLACE_RE.sub(_normal_place, text).split(DUMP_MARK)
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


CV_RE = re.compile(r"^(?:(?:const|volatile) )+")


def holds(text: str, key: str) -> bool:
    """Whether a layout line is a base or a member OF TYPE `key` held by value (an array of it too, const or volatile)
    -- not a pointer to it, a reference or a function."""
    text = CV_RE.sub("", text)
    if not text.startswith(key):
        return False
    rest = text[len(key):]
    if not rest or rest[0] == "[":
        return True
    if BASE_RE.match(rest):
        return True
    return rest[0] == " " and not rest[1:].lstrip().startswith(("*", "&", "("))


# A layout's member line: its offset (`20:0-3` for a bit-field), then two spaces of indentation a level.
FIELD_RE = re.compile(r"^\s*\d+(?P<bits>:\d+-\d+)? \|(?P<indent> +)(?P<text>\S.*)$")
NOT_A_MEMBER_RE = re.compile(r" \((?:primary |virtual )?base\)(?: \(empty\))?$|^\([^()]* pointer\)$")
# clang 22 names a record without a name, inside another one's name, by its kind alone: `(unnamed struct)`.
UNNAMED_KIND_RE = re.compile(r"\((?:unnamed|anonymous) (?:struct|union|class|enum)\)")
UNSPELLABLE_RE = re.compile(r"\((?:lambda|unnamed|anonymous) at |" + UNNAMED_KIND_RE.pattern)
CLOSURE_RE = re.compile(r"\(lambda at [^()]*\)$")
RECORD_TYPE_RE = re.compile(r"^(?:struct|class|union|__interface) ")
MEMBER_NAME_RE = re.compile(r"^(?P<type>.*\S) (?P<name>[A-Za-z_]\w*)$")
TAG_WORDS = frozenset(("enum ", "struct ", "class ", "union "))
TYPE_WORDS = frozenset(("_Bool", "bool", "char", "wchar_t", "char8_t", "char16_t", "char32_t", "short", "int", "long",
                        "signed", "unsigned", "__int128", "float", "double", "const", "volatile"))
# What no enumeration is: a builtin type, as clang prints it in a layout -- measured with clang 22 on x86_64, aarch64
# and powerpc64le Linux and on macOS. Its name is a KEYWORD, which no program declares: a member of one is never
# probed. `_BitInt(N)`, `_Complex T` and vector types are no enumeration either: a parenthesis rules out the first and
# the last, a probe of `_Complex T` compiles.
BUILTIN_TYPES = frozenset((
    "_Bool", "bool", "char", "signed char", "unsigned char", "wchar_t", "char16_t", "char32_t", "short",
    "unsigned short", "int", "unsigned int", "long", "unsigned long", "long long", "unsigned long long", "__int128",
    "unsigned __int128", "float", "double", "long double", "_Float16", "__fp16", "__bf16", "__float128", "__ibm128",
    "decltype(nullptr)"))
# A builtin type clang prints by a name that is no keyword, which a program may declare too (a typedef of an unnamed
# enumeration in the global namespace prints by its name alone): probed by its spelling like any type, and taken for
# the builtin only when no probe of it compiles. `nullptr_t` is decltype(nullptr): libc++'s <cstddef> declares
# ::nullptr_t, libstdc++ declares std::nullptr_t alone (no probe of `nullptr_t` compiles there); `__mfp8` is AArch64's
# FP8 type; `char8_t` is a keyword from C++20 only -- under C++17 or -fno-char8_t a program may name a type so. (`half`
# is OpenCL's and HLSL's: clang prints it for no C++ type.) A typedef a FUNCTION declares of one of these names is not
# seen: where the probe of the name compiles for the global one (libc++'s ::nullptr_t) or none does (libstdc++).
BUILTIN_NAMES = frozenset(("nullptr_t", "std::nullptr_t", "__mfp8", "char8_t"))


# clang 22 prints a local class's member type through the function that declares the class, `qb::f(int)::holder::e`,
# where Apple clang 21 prints `holder::e`: a parameter list right after a name and followed by `::` is a scope.
SCOPE_TAIL_RE = re.compile(r"(?: ?(?:const|volatile|&&|&|noexcept))*::")


# An operator function's name, before its parameter list: `operator==`, `operator[]`, `operator const char *`.
OPERATOR_NAME_RE = re.compile(r"\boperator\s*(?:\(\)|\[\]|new\[\]|delete\[\]|->\*?|[-+*/%^&|~!=<>,]+|\"\"\s*\w+"
                              r"|[A-Za-z_][\w:<>*& ]*)$")


def _function_scopes(text: str) -> list[tuple[int, int]]:
    """The spans of the parameter lists of the functions a qualified name goes through: `(int)` in `qb::f(int)::e`,
    an operator's too (`qb::t::operator[](int)::holder::e`). A place, `(unnamed at ...)`, and `(anonymous namespace)`
    follow `::` or a space, never a name."""
    spans: list[tuple[int, int]] = []
    at = 0
    while True:
        start = text.find("(", at)
        if start < 0:
            return spans
        depth, end = 0, len(text)
        for i in range(start, len(text)):
            depth += {"(": 1, ")": -1}.get(text[i], 0)
            if not depth:
                end = i + 1
                break
        if depth:
            return spans  # unbalanced: no scope
        named = start and (text[start - 1].isalnum() or text[start - 1] in "_>)" or OPERATOR_NAME_RE.search(text, 0,
                                                                                                         start))
        if named and SCOPE_TAIL_RE.match(text, end):
            spans.append((start, end))
        at = end


def spell(name: str) -> str | None:
    """A type or record as C++ spells it at namespace scope, or None: a closure and an unnamed record have no name.
    (A class a function declares prints, on clang 22, through the function: a probe of that spelling does not
    compile, and is dropped.)"""
    name = RECORD_TYPE_RE.sub("", name).replace("(anonymous namespace)::", "")
    if UNSPELLABLE_RE.search(name):
        return None
    return re.sub(r"\b_Bool\b", "bool", name)


# A scope without a name in a qualified name: an anonymous namespace, clang 22's closure (`qb::(lambda)::operator()()`).
NAMELESS_SCOPE_RE = re.compile(r"\((?:anonymous namespace|lambda)\)::")


def _outside_arguments(text: str) -> str:
    """The text less its template argument lists, the places of unnamed records, its scopes without a name and the
    parameter lists of the functions it is scoped by -- what is left of a parenthesis is a function's or a pointer's."""
    text = NAMELESS_SCOPE_RE.sub("", UNNAMED_KIND_RE.sub("", PLACE_RE.sub("", text)))
    text = re.sub(r"\boperator\(\)(?=\()", "operator", text)  # a call operator's name, before its parameter list
    for start, end in reversed(_function_scopes(text)):
        text = text[:start] + text[end:]
    out, depth = [], 0
    for ch in text:
        if ch == "<":
            depth += 1
        elif ch == ">" and depth:
            depth -= 1
        elif not depth:
            out.append(ch)
    return "".join(out)


ATOMIC_RE = re.compile(r"_Atomic\((.*)\)")


# An operator's name whose characters would open or close a list: `operator<`, `operator<<=`, `operator->`.
OPERATOR_ANGLE_RE = re.compile(r"\boperator\s*(?:<=>|<<=?|>>=?|<=|>=|->\*?|[<>])")


def _last_name(text: str) -> str:
    """What follows a qualified name's last `::` outside template argument lists and parentheses -- its declarator."""
    text = OPERATOR_ANGLE_RE.sub("operator_", text)
    depth, cut = 0, 0
    for i, ch in enumerate(text):
        if ch in "<(":
            depth += 1
        elif ch in ">)" and depth:
            depth -= 1
        elif not depth and text.startswith("::", i):
            cut = i + 2
    return text[cut:]


def may_be_enumeration(typ: str) -> str | None:
    """A member's type with its cv-qualifiers and array extents off, unless it can be no enumeration held by value: a
    builtin type, a record (compared itself), a pointer, a reference, a function, an atomic. A type printed `enum ...`
    IS an enumeration, whatever scopes it is printed through (clang 22: a local class of `operator==`): only what
    follows its last `::` is read for a declarator (`*`, `&`, a parameter list)."""
    t = CV_RE.sub("", re.sub(r"(?:\[\d*\])+$", "", CV_RE.sub("", typ.strip()))).strip()
    atomic = ATOMIC_RE.fullmatch(t)
    if atomic:
        return may_be_enumeration(atomic.group(1))  # libc++'s std::atomic<E> holds `_Atomic(E)`: E by value
    if not t or t in BUILTIN_TYPES or RECORD_TYPE_RE.match(t):
        return None
    if t.startswith("enum "):
        tail = _last_name(PLACE_RE.sub("", t[5:]))
        return None if any(c in tail for c in "*&()") else t
    if any(c in _outside_arguments(t) for c in "*&()"):
        return None
    return t


def members(key: str, layout: str) -> tuple[list[tuple[str | None, str]], list[str]]:
    """A record's data members, as (the path a member is named by from the record, or None: a closure's capture has no
    name; its type as printed), the members of an anonymous union or structure among the record's own and those of a
    member of an unnamed type through its name (`state.kind`); and the unnamed records so reached."""
    closure = bool(CLOSURE_RE.search(key))
    out: list[tuple[str | None, str]] = []
    reached: list[str] = []
    reach: dict[int, str] = {1: ""}  # depth -> the path prefix of the members reachable at it
    for line in layout.splitlines()[1:]:
        m = FIELD_RE.match(line)
        if not m:
            continue
        depth = (len(m.group("indent")) - 1) // 2
        for d in [d for d in reach if d > depth]:
            del reach[d]
        if depth not in reach:
            continue
        prefix = reach[depth]
        text = m.group("text")
        if NOT_A_MEMBER_RE.search(text):
            continue
        text = re.sub(r" \(empty\)$", "", text)
        bare = CV_RE.sub("", text)
        if RECORD_TYPE_RE.match(bare) and UNSPELLABLE_RE.search(bare) and not closure:
            # A member of an unnamed type: its own members are reached through it, an anonymous one's as the record's.
            places = list(PLACE_RE.finditer(bare))
            place = places[-1] if places else None  # the member's own type: the last place of its name
            rest = bare[place.end():].strip() if place else ""
            if place and (not rest or re.fullmatch(r"[A-Za-z_]\w*", rest)):
                reach[depth + 1] = prefix + (rest + "." if rest else "")
                reached.append(bare[:place.end()].replace("(anonymous at ", "(unnamed at "))
                continue
        name = MEMBER_NAME_RE.match(text) if not closure else None
        if name and (name.group("name") in TYPE_WORDS or CV_RE.sub("", name.group("type") + " ") in TAG_WORDS):
            name = None  # an unnamed bit-field: `unsigned int`, `enum glevel` -- its type's last word is no name
        if not name and m.group("bits"):
            continue  # an unnamed bit-field holds nothing: no member
        if name:
            out.append((prefix + name.group("name"), name.group("type")))
        else:
            out.append((None, text))
    return out, reached


# --------------------------------------------------------------------------------------------------------------
# The compare

class Finding:
    def __init__(self, why: str, layouts: dict[str, Layouts | None], holders: list[str]) -> None:
        self.why, self.layouts, self.holders = why, layouts, holders


OWN, FOREIGN, ENUMERATION, ONE_MODE, ONE_MODE_SPEC = (
    "of a project namespace", "of another namespace", "an enumeration's underlying type", "exists in some modes only",
    "exists in some modes only -- a specialization a mode selects, or one only those modes instantiate (an assert, a "
    "function body): the run cannot tell them apart. Its way out: instantiate it in every mode, outside the "
    "conditional -- static_assert(sizeof(T) != 0) for each record named; for a closure or a local class a "
    "specialization's member initializer declares, the object: static_assert(sizeof(T{}) != 0) -- and it is compared")
# The way out of an enumeration no probe reaches, in the failure.
NOT_PROBED_WAY_OUT = (
    "an enumeration whose name C++ cannot spell at namespace scope -- one a function or its local class declares, one "
    "of a class template's specialization keyed by a local class or a closure, an unnamed one in a record without a "
    "name -- or one of a local class named as another entity of the global namespace. Declare it where C++ can name "
    "it: out of the function, out of the class template, an alias left in the class -- as tcp::connector's phase is, "
    "qb::io::async::detail::connector_phase; or, for an enumeration whose definition reads the template's parameter, "
    "the KEY out of the function (the template's argument declared where C++ names it)")


class Compared:
    """What the compare of the modes' records found."""

    def __init__(self) -> None:
        self.findings: dict[str, Finding] = {}
        self.counted: list[str] = []  # differing records not reported: another namespace's, in some modes only
        self.grown: list[str] = []  # keys some modes hold more records under, every record of the others among them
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
    """The enumeration an enumeration probe's key names, as a member's type prints it (`enum qb::level`, `qb::state_t`
    for an enumeration named by a typedef), or None."""
    m = re.fullmatch(r"struct %s<(.+)>" % ENUM_PROBE, key)
    return m.group(1).rstrip() if m else None


def splits(layouts: dict[str, Layouts]) -> bool:
    """Whether two modes hold, under one key, each a layout the other has fewer of: a record that changed. Some modes
    holding more of the records -- a copy, an instantiation of their own -- while every record of the others is among
    them changes none (a key names several records: a local class's name, a closure's place in a template, a record
    keyed by a closure)."""
    counts = [collections.Counter(v) for v in layouts.values()]
    return any(a - b and b - a for i, a in enumerate(counts) for b in counts[i + 1:])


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
            if splits(layouts):
                differing[key] = layouts
            else:
                out.grown.append(key)
        elif own:
            out.findings[key] = Finding(ONE_MODE_SPEC if "<" in key else ONE_MODE, layouts, [])
        else:
            out.counted.append(key)
    if differing:
        # Who holds what differs: a record held by value, an enumeration held by a member.
        wanted = {key: probe_target(key) or key for key in differing}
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
    out.grown.sort()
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


def run_mode(compiler: str, flags: list[str], mode: str, tu: str, extra: tuple[str, ...] = ()) -> ModeRun:
    cmd = [compiler, *flags, *mode_flags(mode), *extra, *DUMP_OPTIONS]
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


def run_modes(compiler: str, flags: list[str], tu: str, jobs: int, extra: tuple[str, ...] = ()) -> dict[str, ModeRun]:
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        futures = {mode: pool.submit(run_mode, compiler, flags, mode, tu, extra) for mode in MODE_NAMES}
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
        self.members_probed = 0  # members of a record of every mode probed through decltype
        self.types_probed = 0  # member types probed by their spelling (a closure's, a local class's)
        self.enums_probed = 0  # enumerations among them
        self.not_probed: list[str] = []  # a member type that may be an enumeration, and that no probe compiled for


class Probe:
    def __init__(self, kind: str, what: str, argument: str) -> None:
        self.kind, self.what, self.argument, self.dropped = kind, what, argument, False


class Member:
    """A member of a record of every mode whose type may be an enumeration, and the probes that reach it: through
    decltype of the member when the record can be named, through its type's spelling when the type has one -- both
    when both are. A probe is made only where it names THIS record: never through a spelling that names several
    records (a local class named as a structure, a class or a union of the global namespace, two records of one
    spelling), nor of a type spelled in such a scope. A probe that adds a layout under its holder's key named a stand-in
    its own spelling declared (`slot<struct key>` at namespace scope declares `::key`): dropped. A member printed `enum
    ...` is probed only when the second compile holds that enumeration's probe in every mode (an alias or a namespace
    of the local class's name compiles for another entity). Probed when one of them compiles and holds."""

    def __init__(self, key: str, typ: str) -> None:
        self.key, self.typ, self.probes = key, typ, []
        self.unheld = False  # an `enum ...` member whose enumeration's probe the second compile does not hold

    def probed(self) -> bool:
        return not self.unheld and any(not p.dropped for p in self.probes)


def member_probes(first: dict[str, dict[str, Layouts]], keys_all: set[str]) -> tuple[list[Probe], list[Member]]:
    """The probes of every member of a record of every mode whose type may be an enumeration."""
    per_key: dict[str, set[tuple[str | None, str]]] = {}
    reached: set[str] = set()
    atomic_paths: dict[str, set[str]] = {}
    for key in keys_all:
        common: set[tuple[str | None, str]] | None = None
        for recs in first.values():
            here: set[tuple[str | None, str]] = set()
            for layout in recs[key]:
                fields, unnamed = members(key, layout)
                here |= {(path, t) for path, typ in fields for t in [may_be_enumeration(typ)] if t}
                atomic_paths.setdefault(key, set()).update(
                    path for path, typ in fields if path and ATOMIC_RE.match(CV_RE.sub("", typ.strip())))
                if spell(key):
                    reached.update(unnamed)
            common = here if common is None else common & here
        if common:
            per_key[key] = common
    # A SPELLING that names several records in some mode -- a key of several layouts, or keys of one spelling (`struct`,
    # `class`, `union` of one name): a probe through it would name whichever C++ finds -- the global structure, not the
    # local class it prints alike --, so none is made through it, nor of a type spelled in its scope.
    by_spelling: dict[str, set[str]] = {}
    for recs in first.values():
        for key in recs:
            spelled_key = spell(key)
            if spelled_key:
                by_spelling.setdefault(spelled_key, set()).add(key)
    several = {sp for sp, keys in by_spelling.items()
               if len(keys) > 1 or any(len(recs.get(k, ())) > 1 for k in keys for recs in first.values())}
    probes: list[Probe] = []
    by_type: dict[str, Probe] = {}
    found: list[Member] = []
    for key in sorted(per_key):
        if key in reached:
            continue  # an unnamed record a member of a named one holds: probed through that one's members
        holder = spell(key) if spell(key) not in several else None
        for path, t in sorted(per_key[key], key=lambda c: (c[0] or "", c[1])):
            member = Member(key, t)
            if holder and path and path not in atomic_paths.get(key, ()):
                probes.append(Probe("member", "%s::%s" % (key, path), "decltype(%s::%s)" % (holder, path)))
                member.probes.append(probes[-1])
            bare = re.sub(r"^enum ", "", t)
            spelled = spell(t) if bare.rpartition("::")[0] not in several else None
            if spelled:
                if spelled not in by_type:
                    by_type[spelled] = Probe("type", t, spelled)
                    probes.append(by_type[spelled])
                member.probes.append(by_type[spelled])
            found.append(member)
    return probes, found


def not_probed(found: list[Member]) -> list[str]:
    """The types of the members no probe reaches, each with the records that hold such a member -- less a builtin
    type that clang prints by a name a program may declare too, whose probe did not compile (BUILTIN_NAMES)."""
    holders: dict[str, set[str]] = {}
    for m in found:
        if not m.probed() and m.typ not in BUILTIN_NAMES:
            holders.setdefault(m.typ, set()).add(m.key)
    return ["%s (held by %s)" % (t, ", ".join(sorted(k))) for t, k in sorted(holders.items())]


def _names(probe: Probe, key: str) -> bool:
    """Whether a probe's spelling names a record: decltype of its member, a type spelled in its scope, or a holder
    whose template arguments spell it (`std::pair<const K, io_handler<struct h, struct s>::ended_stream>`)."""
    spelled_key = spell(key)
    if not spelled_key:
        return False
    return re.search(r"(?<![\w:])" + re.escape(spelled_key) + r"(?![\w<])", probe.argument) is not None


def lay_out(compiler: str, flags: list[str], tu: str, jobs: int, what: str) -> Layout:
    """Compile `tu` in every mode, then again with a probe for every member of a record of every mode that may be an
    enumeration; a probe that does not compile is dropped, and the second compile runs again."""
    first_runs = run_modes(compiler, flags, tu, jobs)
    first = parse_modes(first_runs, what)
    keys_all = set.intersection(*(set(recs) for recs in first.values()))
    out = Layout()
    out.per_mode, out.runs = first, first_runs
    probes, found = member_probes(first, keys_all)
    header_lines = tu.rstrip("\n").split("\n")
    for attempt in range(1, PROBE_ATTEMPTS + 1):
        if not probes:
            out.not_probed = not_probed(found)
            return out
        lines = header_lines + PROBE_PRELUDE.rstrip("\n").split("\n")
        first_probe_line = len(lines) + 1
        for i, p in enumerate(probes):
            lines.append("template std::size_t %s<%d, %s>();" % (MEMBER_PROBE, i, p.argument))
        runs = run_modes(compiler, flags, "\n".join(lines) + "\n", jobs, PROBE_OPTIONS)
        failed = {m: r for m, r in runs.items() if r.rc != 0}
        if not failed:
            second = parse_modes(runs, what + " and its probes")
            # A probe that ADDS a layout under a key the first compile has named a stand-in its spelling declared:
            # every probe through that key's spelling, or of a type spelled in its scope, is dropped.
            grown = {key for key in keys_all
                     if any(len(second[mode].get(key, ())) > len(first[mode][key]) for mode in MODE_NAMES)}
            stand_ins = [p for p in probes if any(_names(p, key) for key in grown)]
            if stand_ins and attempt < PROBE_ATTEMPTS:
                for p in stand_ins:
                    p.dropped = True
                probes = [p for p in probes if not p.dropped]
                continue
            out.per_mode, out.runs = second, runs
            out.members_probed = sum(1 for p in probes if p.kind == "member")
            out.types_probed = sum(1 for p in probes if p.kind == "type")
            out.enums_probed = sum(1 for k in out.per_mode[REFERENCE_MODE] if probe_target(k))
            for m in found:
                if m.typ.startswith("enum ") and m.probed():
                    m.unheld = not all(enum_probe_key(m.typ[5:]) in second[mode] for mode in MODE_NAMES)
            out.not_probed = not_probed(found)
            return out
        blamed: set[int] = set()
        for mode, r in failed.items():
            # The headers compiled alone in every mode (the first compile): an error now is a probe's, at its line or
            # at a line its instantiation reached (the prelude, a template of the headers), the probe's line cited in
            # the note that requested it. None of a probe cited: no probe to blame.
            cited = {int(n) for n in STDIN_LINE_RE.findall(r.stderr)}
            probed = {n - first_probe_line for n in cited if n >= first_probe_line}
            if attempt == PROBE_ATTEMPTS or not probed:
                raise Failure("the %s mode does not compile %s with its probes (exit status %d):\n%s"
                              % (mode, what, r.rc, "\n".join("    " + line for line in first_errors(r.stderr))))
            blamed |= probed
        # A probe that does not compile is dropped: a member that no other probe reaches is NOT PROBED -- a failure.
        for i in blamed:
            probes[i].dropped = True
        probes = [p for p in probes if not p.dropped]
    out.not_probed = not_probed(found)
    return out


# --------------------------------------------------------------------------------------------------------------
# The positive control

CONTROL_NS = "qb_abi_layout_control"
OTHER_NS = "qb_abi_layout_other"
# (the macro's tag, the conditional of its plants, the modes in which it holds)
CONTROL_MACROS = (("ndebug", "#ifndef NDEBUG", tuple(m for m in MODE_NAMES if "NDEBUG" not in MODE_MACROS[m])),
                  ("udebug", "#ifdef _DEBUG", tuple(m for m in MODE_NAMES if "_DEBUG" in MODE_MACROS[m])),
                  ("debug", "#ifdef DEBUG", tuple(m for m in MODE_NAMES if "DEBUG" in MODE_MACROS[m])),
                  ("optimize", "#ifndef __OPTIMIZE__", tuple(m for m in MODE_NAMES if MODE_LEVEL[m] == "-O0")),
                  ("optimize_size", "#ifdef __OPTIMIZE_SIZE__",
                   tuple(m for m in MODE_NAMES if MODE_LEVEL[m] == "-Os")),
                  ("no_inline", "#ifdef __NO_INLINE__", tuple(m for m in MODE_NAMES if MODE_LEVEL[m] == "-O0")))
NDEBUG_MODES = CONTROL_MACROS[0][2]
BOTH_MODES = tuple(m for m in MODE_NAMES if {"_DEBUG", "DEBUG"} <= set(MODE_MACROS[m]))


def enum_probe_key(enum: str) -> str:
    return "struct %s<enum %s>" % (ENUM_PROBE, enum)


def control_fixture() -> str:
    parts = ["#include <atomic>", "#include <cstddef>", "#include <cstdint>", "#include <type_traits>", """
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
enum class cv_level_{t} :
{c}
    std::uint16_t
#else
    std::uint8_t
#endif
{{ lo, hi }};
struct const_member_{t} {{
    const cv_level_{t} l;
    std::uint32_t next;
}};
enum class vol_level_{t} :
{c}
    std::uint16_t
#else
    std::uint8_t
#endif
{{ lo, hi }};
struct volatile_member_{t} {{
    volatile vol_level_{t} l;
    std::uint32_t next;
}};
typedef enum :
{c}
    std::uint16_t
#else
    std::uint8_t
#endif
{{ tag_lo_{t}, tag_hi_{t} }} tag_{t}_t;
struct typedef_enum_{t} {{
    tag_{t}_t tag;
    std::uint32_t next;
}};
struct unnamed_enum_{t} {{
    enum :
{c}
        std::uint16_t
#else
        std::uint8_t
#endif
    {{ u_lo_{t}, u_hi_{t} }} state;
    std::uint32_t next;
}};
struct nested_enum_{t} {{
    struct {{
        enum :
{c}
            std::uint16_t
#else
            std::uint8_t
#endif
        {{ n_lo_{t}, n_hi_{t} }} e;
        std::uint32_t pad;
    }} s;
    std::uint32_t next;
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
template <class T>
struct select_{t} {{
    T slots[2];
}};
{c}
using selected_{t} = long long;
#else
using selected_{t} = int;
#endif
inline select_{t}<selected_{t}> &selected_ring_{t}() {{ // one object per program, of the specialization a mode selects
    static select_{t}<selected_{t}> r{{}};
    return r;
}}
template <class T>
struct also_{t} {{
    T slots[2];
}};
struct also_stats_{t} {{
    also_{t}<int> recent; // the specialization the other modes select, held in every mode: one way only
}};
inline also_{t}<selected_{t}> &also_ring_{t}() {{
    static also_{t}<selected_{t}> r{{}};
    return r;
}}
template <class T>
struct out_{t} {{
    T v;
}};
static_assert(sizeof(out_{t}<int>) != 0, "instantiated in every mode: the way out of an assert's instantiation");
inline std::size_t out_use_{t}() {{
{c}
    return sizeof(out_{t}<int>);
#else
    return 0;
#endif
}}
enum class sign_{t} :
{c}
    std::uint8_t
#else
    std::int8_t
#endif
{{ lo, hi }};
struct atomic_sign_{t} {{
    std::atomic<sign_{t}> s; // the same size, another signedness: the probe of the enumeration inside the atomic
    std::uint32_t next;
}};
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
enum class local_level_{t} :
{c}
    std::uint16_t
#else
    std::uint8_t
#endif
{{ lo, hi }};
inline int local_enum_{t}() {{
    struct local_enum_holder_{t} {{
        local_level_{t} l;
        std::uint32_t next;
    }};
    static local_enum_holder_{t} h{{}};
    return int(h.next);
}}
enum class collide_level_{t} :
{c}
    std::uint16_t
#else
    std::uint8_t
#endif
{{ lo, hi }};
inline int collide_{t}() {{
    struct qb_abi_collide_{t} {{ // named as a structure of the global namespace, a member of the same name
        collide_level_{t} l;
        std::uint32_t next;
    }};
    static qb_abi_collide_{t} c{{}};
    return int(c.next);
}}
inline int same_a_{t}() {{
    struct same_local_{t} {{
        int a;
    }};
    static same_local_{t} s{{}};
    return s.a;
}}
inline int same_b_{t}() {{ // two local classes of one name, alike but in one mode: the other keeps its layout
    struct same_local_{t} {{
        int a;
{c}
        int extra;
#endif
    }};
    static same_local_{t} s{{}};
    return s.a;
}}
template <class T>
inline int copies_{t}(T v) {{
    auto empty_{t} = [] {{ return 1; }};
    auto capture_{t} = [v] {{ return int(v); }};
    return empty_{t}() + capture_{t}();
}}
inline int copies_use_{t}() {{ // some modes instantiate more: a copy of a closure, and one of another layout
{c}
    return copies_{t}(1) + copies_{t}(2L);
#else
    return copies_{t}(1);
#endif
}}
}} // namespace {ns}
struct qb_abi_collide_{t} {{
    int l;
}};
enum qb_abi_glevel_{t} : unsigned {{ qb_abi_g0_{t}, qb_abi_g1_{t} }};
struct qb_abi_unnamed_bits_{t} {{ // an unnamed bit-field of an enumeration type: no member, nothing to probe
    unsigned a : 3;
    qb_abi_glevel_{t} : 5;
    unsigned b : 8;
}};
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
                ("one-mode template, split", own("once_split_%s<int>" % t), ONE_MODE_SPEC, None),
                ("one-mode template, alike (the price)", own("once_same_%s<int>" % t), ONE_MODE_SPEC, None),
                ("one-way selected specialization", own("also_%s<long long>" % t), ONE_MODE_SPEC, None),
                ("enumeration held through std::atomic, another signedness", enum_probe_key("%s::sign_%s" % (ns, t)),
                 ENUMERATION, None),
                ("held member", "struct %s::contained_%s" % (other, t), FOREIGN, [own("holds_" + t)]),
                ("held member", own("holds_" + t), OWN, None),
                ("held base", "struct %s::base_held_%s" % (other, t), FOREIGN, [own("derives_" + t)]),
                ("held base", own("derives_" + t), OWN, None),
                ("held by nothing", "struct %s::noisy_%s" % (other, t), FOREIGN, []),
                ("instantiated", "struct %s::wrap_%s<struct %s::calm_%s>" % (other, t, ns, t), FOREIGN, None),
                ("local class", "struct local_state_" + t, FOREIGN, None),
                ("two local classes of one name", "struct twin_local_" + t, FOREIGN, None),
                ("two local classes of one name alike", "struct same_local_" + t, FOREIGN, None),
                ("const member's enumeration", enum_probe_key("%s::cv_level_%s" % (ns, t)), ENUMERATION,
                 [own("const_member_" + t)]),
                ("volatile member's enumeration", enum_probe_key("%s::vol_level_%s" % (ns, t)), ENUMERATION,
                 [own("volatile_member_" + t)]),
                ("enumeration named by a typedef", "struct %s<%s::tag_%s_t>" % (ENUM_PROBE, ns, t), ENUMERATION,
                 [own("typedef_enum_" + t)]),
                ("selected specialization", own("select_%s<long long>" % t), ONE_MODE_SPEC, None),
                ("selected specialization", own("select_%s<int>" % t), ONE_MODE_SPEC, None),
                ("local class's enumeration", enum_probe_key("%s::local_level_%s" % (ns, t)), ENUMERATION,
                 ["struct local_enum_holder_" + t]),
                ("enumeration of a local class named as a structure", enum_probe_key("%s::collide_level_%s" % (ns, t)),
                 ENUMERATION, ["struct qb_abi_collide_" + t])):
            exp[key] = (plant, why, modes, holders)
        marker = "    static auto fn_%s = [" % t
        row = next(i for i, line in enumerate(lines) if line.startswith(marker))
        exp["class (lambda at <stdin>:%d:%d)" % (row + 1, len(marker))] = ("lambda capture", FOREIGN, modes, None)
        row = next(i for i, line in enumerate(lines) if line == "struct unnamed_enum_%s {" % t) + 1
        exp[enum_probe_key("%s::unnamed_enum_%s::(unnamed at <stdin>:%d:5)" % (ns, t, row + 1))] = (
            "unnamed enumeration", ENUMERATION, modes, [own("unnamed_enum_" + t)])
        row = next(i for i, line in enumerate(lines) if line == "struct nested_enum_%s {" % t) + 1
        exp[enum_probe_key("%s::nested_enum_%s::(unnamed at <stdin>:%d:9)" % (ns, t, row + 2))] = (
            "unnamed enumeration in a member of unnamed type", ENUMERATION, modes,
            [own("nested_enum_" + t), own("nested_enum_%s::(unnamed at <stdin>:%d:5)" % (t, row + 1))])
    return exp


def control_grown(fixture: str) -> list[str]:
    """The closures some modes instantiate more of -- an identical copy, and one of another layout -- each record of
    the other modes among them: counted, never named."""
    lines = fixture.split("\n")
    out = []
    for t, _c, _modes in CONTROL_MACROS:
        for marker in ("    auto empty_%s = [" % t, "    auto capture_%s = [" % t):
            row = next(i for i, line in enumerate(lines) if line.startswith(marker))
            out.append("class (lambda at <stdin>:%d:%d)" % (row + 1, len(marker)))
    return out


TWINS = ["struct {ns}::calm_{t}", "struct {ns}::out_{t}<int>", "struct qb_abi_unnamed_bits_{t}"]
COUNTED = ["struct {other}::trait_{t}<struct {ns}::member_{t}>"]


def control_key(key: str, found: Compared) -> str:
    """The key under which this compiler names a planted record: clang 22 names an unnamed enumeration declared in a
    member of unnamed type through `(unnamed struct)`, AppleClang 21 without it."""
    if key not in found.findings and "(unnamed at <stdin>" in key:
        head, sep, tail = key.rpartition("::(unnamed at <stdin>")
        other = head + "::(unnamed struct)" + sep + tail
        if other in found.findings:
            return other
    return key


def check_control(found: Compared, fixture: str) -> list[str]:
    """What the control's compare got wrong (empty: it came out exactly)."""
    wrong: list[str] = []
    expected = {control_key(k, found): v for k, v in control_expected(fixture).items()}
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
    for key in control_grown(fixture):
        if key not in found.grown:
            wrong.append("`%s` is held more in some modes, every record of the others among them, and is not counted so"
                         % key)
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
# The reach: the class templates the tree's headers define, by text

def _strip_source(text: str) -> str:
    """The text less its comments, string and character literals and preprocessor lines, each newline kept."""
    out, i, n = [], 0, len(text)
    while i < n:
        if text.startswith("//", i):
            j = text.find("\n", i)
            i = n if j < 0 else j
            continue
        if text.startswith("/*", i):
            j = text.find("*/", i)
            j = n if j < 0 else j + 2
            out.append("\n" * text.count("\n", i, j))
            i = j
            continue
        raw = re.match(r'R"([^()\\ ]{0,16})\(', text[i:i + 20]) if text[i] == "R" else None
        if raw:
            j = text.find(")" + raw.group(1) + '"', i)
            j = n if j < 0 else j + len(raw.group(1)) + 2
            out.append('""' + "\n" * text.count("\n", i, j))
            i = j
            continue
        if text[i] in "\"'" and not (text[i] == "'" and i and (text[i - 1].isalnum())):  # 1'000'000 is no literal
            j = i + 1
            while j < n and text[j] != text[i] and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            out.append(text[i] * 2)
            i = j + 1
            continue
        out.append(text[i])
        i += 1
    lines = "".join(out).split("\n")
    joined, keep = [], False  # a directive, and its continuation lines, are blanked
    for line in lines:
        directive = keep or line.lstrip().startswith("#")
        keep = directive and line.rstrip().endswith("\\")
        joined.append("" if directive else line)
    return "\n".join(joined)


CENSUS_TOKEN_RE = re.compile(r'\b(?:inline\s+)?namespace\s*((?:[A-Za-z_]\w*)(?:\s*::\s*(?:inline\s+)?[A-Za-z_]\w*)*)?'
                             r'\s*\{|\bextern\s*""\s*\{|\btemplate\s*<|[{}]')
CLASS_HEAD_RE = re.compile(r"\s*(?:requires\b[^{;]*?)?\s*(?:class|struct|union)\s+(?:alignas\s*\([^)]*\)\s*)?"
                           r"(?:\[\[[^\]]*\]\]\s*)*(?:[A-Z][A-Z0-9_]*\s+)?([A-Za-z_]\w*)\s*(?:final\s*)?(?=\{|:(?!:))")


def class_templates(include_root: str, headers: list[str]) -> dict[str, str]:
    """{qualified name: `header:line`} of every class template a header DEFINES at namespace scope -- `template <...>
    class|struct|union name` followed by its body or its bases; not a partial or explicit specialization, not a
    member template, not a declaration. A small reader of the text, not a compiler: what a macro declares is not
    seen."""
    found: dict[str, str] = {}
    for rel in headers:
        path = os.path.join(include_root, rel)
        if not os.path.isfile(path):
            continue
        with open(path, encoding="utf-8", errors="replace") as f:
            text = _strip_source(f.read())
        stack: list[list[str] | None] = []  # a namespace's names, or None for any other brace
        at = 0
        while True:
            m = CENSUS_TOKEN_RE.search(text, at)
            if not m:
                break
            token = m.group(0)
            at = m.end()
            if token == "{":
                stack.append(None)
            elif token == "}":
                if stack:
                    stack.pop()
            elif token.startswith("extern"):
                stack.append([])
            elif token.startswith(("namespace", "inline")):
                names = [w.strip() for w in re.sub(r"\binline\s+", "", m.group(1) or "").split("::") if w.strip()]
                stack.append(names or ["(anonymous namespace)"])
            else:  # a template head: its argument list, then what it declares
                depth, i = 1, at
                while i < len(text) and depth:
                    depth += {"<": 1, ">": -1}.get(text[i], 0)
                    i += 1
                at = i
                head = CLASS_HEAD_RE.match(text, i)
                if head and all(level is not None for level in stack):
                    name = "::".join([n for level in stack for n in level] + [head.group(1)])
                    found.setdefault(name, "%s:%d" % (rel, text.count("\n", 0, m.start()) + 1))
    return found


def read_not_laid_out(path: str) -> dict[str, str]:
    """{qualified name: the reason it is not laid out}, one `name  reason` a line, `#` a comment. A reason that begins
    `conditional:` says the template is laid out in some configurations only (its definition under a condition the
    reader of the text does not evaluate): it is then neither required nor refused."""
    out: dict[str, str] = {}
    try:
        with open(path, encoding="utf-8") as f:
            lines = f.read().splitlines()
    except OSError as exc:
        raise Failure("cannot read the list of the templates not laid out %s: %s" % (path, exc)) from exc
    for number, line in enumerate(lines, 1):
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        name, _, why = line.partition(" ")
        if not why.strip():
            raise Failure("%s:%d: %s is listed without its reason" % (path, number, name))
        out[name] = why.strip()
    return out


# --------------------------------------------------------------------------------------------------------------
# The self-test: the refusals, each on a planted case

# Two of the prices, each with a way out to fill in: a record nested in a specialization, a closure a specialization's
# member initializer declares.
_PRICE_NESTED = ("namespace qb {\ntemplate <class T>\nstruct task_like {\n    struct promise_type {\n        T v;\n"
                 "    };\n    T value;\n};\n%s#ifndef NDEBUG\ninline task_like<short>::promise_type debug_only_promise() {\n"
                 "    return {};\n}\n#endif\n}\n")
_PRICE_CLOSURE = ("#include <cassert>\nnamespace qb {\ntemplate <class T>\nstruct keyed {\n    T key{};\n"
                  "    int (*hash)(T) = [](T v) { return static_cast<int>(v); };\n};\n%s\nstruct anchor_keyed {\n"
                  "    keyed<int> k;\n};\ninline int check(int x) {\n    assert(keyed<long>{}.hash(x) == x);\n"
                  "    return x;\n}\n}\n")
SELF_TEST_HEADERS = {
    "planted/clean.h": "namespace qb {\nstruct clean_a {\n    int a;\n};\nstruct clean_b {\n    long b;\n};\n}\n",
    "planted/layout.h": ("namespace qb {\nstruct planted_layout {\n    int a;\n#ifndef NDEBUG\n    int debug_only;\n#endif\n"
                         "};\n}\n"),
    "planted/refuse_udebug.h": "#ifdef _DEBUG\n#error planted: this header refuses _DEBUG\n#endif\nnamespace qb {\nstruct r {\n};\n}\n",
    "planted/warns.h": ("namespace qb {\nstruct warns {\n    int a;\n};\ninline int warns_f() {\n    int unused = 0;\n"
                        "    return 0;\n}\n}\n"),
    # <type_traits> first: a probe's instantiation error inside it is printed under an include stack that names a
    # header line of the TU, which blames no header. An enumeration of a function: no probe names it.
    "planted/enum_local.h": ("#include <type_traits>\nnamespace qb {\nstruct anchor {\n    int a;\n};\n"
                             "inline int enum_local() {\n    enum class local_kind : unsigned char { a = 1, b };\n"
                             "    struct holder {\n        local_kind k;\n    };\n    static holder h{};\n"
                             "    return int(h.k);\n}\n}\n"),
    # An unnamed enumeration of a local class: no probe names it.
    "planted/enum_unnamed_local.h": ("#include <type_traits>\nnamespace qb {\nstruct anchor {\n    int a;\n};\n"
                                     "inline int enum_unnamed_local() {\n    struct holder {\n"
                                     "        enum : unsigned char { a, b } k;\n    };\n    static holder h{};\n"
                                     "    return int(h.k);\n}\n}\n"),
    # A named enumeration of a local class whose enumerators' values a mode changes, not its record's layout, in a
    # function and in a lambda: clang 22 prints the type through the function, `qb::enum_local_sign()::holder::sign_e`,
    # `qb::(lambda)::operator()()::holder_l::sign_l`, where Apple clang 21 prints `holder::sign_e`, `holder_l::sign_l`
    # -- a type, not a function's, which no probe names.
    "planted/enum_local_sign.h": ("#include <type_traits>\nnamespace qb {\nstruct anchor {\n    int a;\n};\n"
                                  "inline int enum_local_sign() {\n    struct holder {\n        enum sign_e {\n"
                                  "#ifdef NDEBUG\n            lo = -1\n#else\n            lo = 1\n#endif\n"
                                  "        } k;\n    };\n    static holder h{};\n    return int(h.k);\n}\n"
                                  "inline auto enum_local_sign_lambda = [] {\n    struct holder_l {\n"
                                  "        enum sign_l {\n#ifdef NDEBUG\n            lo = -1\n#else\n"
                                  "            lo = 1\n#endif\n        } k;\n    };\n    static holder_l h{};\n"
                                  "    return int(h.k);\n};\n}\n"),
    # An enumeration of an anonymous namespace, whose type clang prints with that scope: `qb::(anonymous namespace)::e`.
    "planted/enum_anon_ns.h": ("namespace qb {\nnamespace {\nenum anon_e {\n#ifdef NDEBUG\n    lo = -1\n#else\n"
                               "    lo = 1\n#endif\n};\n}\nstruct holder_anon {\n    anon_e k;\n};\n}\n"),
    # A builtin type no probe may spell: clang prints decltype(nullptr) `nullptr_t`, which names nothing at namespace
    # scope under libstdc++ (std::nullptr_t alone; libc++'s <cstddef> declares ::nullptr_t), and the holder's name
    # holds it too.
    "planted/builtin_np.h": ("namespace qb {\ntemplate <class T>\nstruct holder_np {\n    T p;\n    int a;\n};\n"
                             "inline holder_np<decltype(nullptr)> np_instance{};\n}\n"),
    # An unnamed enumeration of the global namespace a typedef names `half` -- a builtin's name in OpenCL, none in C++:
    # probed by its spelling like any type.
    "planted/typedef_half.h": ("typedef enum {\n#ifdef NDEBUG\n    half_lo = -1\n#else\n    half_lo = 1\n#endif\n"
                               "} half;\nnamespace qb {\nstruct holder_half {\n    half h;\n};\n}\n"),
    # A local class named as a structure of the global namespace, with a member of the same name: its own enumeration,
    # whose values a mode changes, is no probe's -- decltype(d_busy::k) names the global structure's int.
    "planted/collide_local.h": ("#include <type_traits>\nstruct d_busy {\n    int k;\n};\nnamespace qb {\n"
                                "struct anchor_collide {\n    int a;\n};\ninline int busy_state() {\n"
                                "    struct d_busy {\n        enum sign_e {\n#ifdef NDEBUG\n            lo = -1\n#else\n"
                                "            lo = 1\n#endif\n        } k;\n    };\n    static d_busy b{};\n"
                                "    return int(b.k);\n}\n}\n"),
    # The four prices of the safe side and their ways out (a specialization that only the modes without NDEBUG
    # instantiate): an assert, a nested record, a closure a member initializer declares, a function body.
    "planted/price_assert.h": ("#include <cassert>\nnamespace qb {\ntemplate <class T>\nstruct checked {\n    T v;\n};\n"
                               "static_assert(sizeof(checked<long>) != 0, \"the way out\");\ninline int f(int x) {\n"
                               "    assert(sizeof(checked<long>) == sizeof(long));\n    return x;\n}\n}\n"),
    "planted/price_nested.h": _PRICE_NESTED % ("static_assert(sizeof(task_like<short>) != 0, \"the way out\");\n"
                                               "static_assert(sizeof(task_like<short>::promise_type) != 0, \"the way "
                                               "out\");\n"),
    "planted/price_nested_one.h": _PRICE_NESTED % "static_assert(sizeof(task_like<short>) != 0, \"one record\");\n",
    "planted/price_closure.h": _PRICE_CLOSURE % "static_assert(sizeof(keyed<long>{}) != 0, \"the way out\");",
    "planted/price_closure_type.h": _PRICE_CLOSURE % "static_assert(sizeof(keyed<long>) != 0, \"the class alone\");",
    "planted/price_body.h": ("#include <cstddef>\n#include <cstdint>\nnamespace qb {\ntemplate <class T>\n"
                             "struct width {\n    T probe;\n};\nstatic_assert(sizeof(width<std::uint32_t>) != 0 && "
                             "sizeof(width<std::uint64_t>) != 0, \"the way out\");\nstruct anchor_width {\n    int a;\n};\n"
                             "inline std::size_t record_width() {\n#ifdef NDEBUG\n    return sizeof(width<std::uint32_t>);\n"
                             "#else\n    return sizeof(width<std::uint64_t>);\n#endif\n}\n}\n"),
    # qb's own class templates keyed by types a function declares: their enumerations are declared out of them (Huly
    # QB-1284, review A4-D), so a probe names each; nothing changes with a macro. Needs qb's headers (the flags file).
    "planted/qb_keyed_local.h": ("#include <qb/io/async/coroutine/shared_task.h>\n#include <qb/core/Actor.h>\n"
                                 "#include <qb/io/async/quic/io_handler.h>\n"
                                 "namespace qb::planted_keyed {\nstruct anchor {\n    int a;\n};\n"
                                 "inline qb::io::async::task<int> local_shared() {\n    struct reply {\n"
                                 "        int v;\n    };\n"
                                 "    auto inner = []() -> qb::io::async::task<reply> { co_return reply{1}; };\n"
                                 "    auto s     = qb::io::async::make_shared_task(inner());\n"
                                 "    reply r    = co_await s;\n    co_return r.v;\n}\n"
                                 "inline std::size_t local_ask() {\n"
                                 "    struct local_reply : qb::Event {\n        int v;\n    };\n"
                                 "    return sizeof(qb::detail::ask_awaiter<local_reply>);\n}\n"
                                 "inline bool local_quic_handler() {\n    struct session_local {};\n"
                                 "    struct handler_local\n"
                                 "        : qb::io::async::quic::io_handler<handler_local, session_local> {};\n"
                                 "    handler_local h;\n    return h.is_ended_stream(0, 0);\n}\n}\n"),
    "planted/standin.h": ("#include <cstdint>\n#include <type_traits>\nnamespace qb {\nstruct anchor_standin {\n"
                          "    int a;\n};\ntemplate <class T, class = void>\nstruct rep_of {\n"
                          "    using type = std::uint8_t;\n};\ntemplate <class T>\n"
                          "struct rep_of<T, std::void_t<typename T::rep>> {\n    using type = typename T::rep;\n};\n"
                          "template <class T>\nstruct slot {\n    enum kind : typename rep_of<T>::type { lo, hi };\n"
                          "    kind k;\n    std::uint32_t next;\n};\ninline int use_slot() {\n    struct key2 {\n"
                          "#ifdef NDEBUG\n        using rep = std::uint8_t;\n#else\n"
                          "        using rep = std::uint16_t;\n#endif\n    };\n    static slot<key2> s{};\n"
                          "    return int(s.next);\n}\n}\n"),
    "planted/collide_class.h": ("class d_busy {\npublic:\n    int k;\n};\nnamespace qb {\nstruct anchor_cc {\n"
                                "    int a;\n};\ninline int busy_class() {\n    struct d_busy {\n"
                                "        enum sign_e {\n#ifdef NDEBUG\n            lo = -1\n#else\n"
                                "            lo = 1\n#endif\n        } k;\n    };\n    static d_busy b{};\n"
                                "    return int(b.k);\n}\n}\n"),
    "planted/collide_alias.h": ("struct d_other {\n    int k;\n};\nusing d_busy = d_other;\nnamespace qb {\n"
                                "struct anchor_ca {\n    int a;\n};\ninline int busy_alias() {\n    struct d_busy {\n"
                                "        enum sign_e {\n#ifdef NDEBUG\n            lo = -1\n#else\n"
                                "            lo = 1\n#endif\n        } k;\n    };\n    static d_busy b{};\n"
                                "    return int(b.k);\n}\n}\n"),
    "planted/collide_struct_enum.h": ("struct d_busy {\n    enum sign_e { g0, g1 } k;\n};\nnamespace qb {\n"
                                      "struct anchor_cs {\n    int a;\n};\ninline int busy_struct_enum() {\n"
                                      "    struct d_busy {\n        enum sign_e {\n#ifdef NDEBUG\n"
                                      "            lo = -1\n#else\n            lo = 1\n#endif\n        } k;\n    };\n"
                                      "    static d_busy b{};\n    return int(b.k);\n}\n}\n"),
    "planted/collide_class_enum.h": ("class d_busy {\npublic:\n    enum sign_e { g0, g1 } k;\n};\nnamespace qb {\n"
                                     "struct anchor_ce {\n    int a;\n};\ninline int busy_class_enum() {\n"
                                     "    struct d_busy {\n        enum sign_e {\n#ifdef NDEBUG\n"
                                     "            lo = -1\n#else\n            lo = 1\n#endif\n        } k;\n    };\n"
                                     "    static d_busy b{};\n    return int(b.k);\n}\n}\n"),
    # Round 20, review F, d7: a member the optimizer's level selects (its OPT-min.h), and one -Os selects.
    "planted/optimize.h": ("namespace qb {\nstruct planted_optimize {\n    int v;\n#ifndef __OPTIMIZE__\n"
                           "    int debug_x = 0;\n#endif\n};\nstruct planted_optimize_size {\n    int v;\n"
                           "#ifdef __OPTIMIZE_SIZE__\n    int small_x = 0;\n#endif\n};\n}\n"),
    # A typedef-named enumeration prints without `enum`: read through an anonymous namespace and, on clang 22, through
    # a lambda's call operator, the scopes a type printed `enum ...` no longer needs read.
    "planted/typedef_scopes.h": ("namespace qb {\nnamespace {\ntypedef enum {\n#ifdef NDEBUG\n    ta_lo = -1\n#else\n"
                                 "    ta_lo = 1\n#endif\n} anon_kind_t;\n}\n"
                                 "struct holder_anon_t {\n    anon_kind_t k;\n};\n"
                                 "inline int typedef_in_lambda() {\n    auto f = [] {\n        struct holder_l {\n"
                                 "            typedef enum {\n#ifdef NDEBUG\n                tl_lo = -1\n#else\n"
                                 "                tl_lo = 1\n#endif\n            } lam_kind_t;\n"
                                 "            lam_kind_t k;\n"
                                 "        };\n        static holder_l h{};\n        return int(h.k);\n    };\n"
                                 "    return f();\n}\n"
                                 "struct holder_unnamed {\n    struct {\n        typedef enum {\n#ifdef NDEBUG\n"
                                 "            tu_lo = -1\n#else\n            tu_lo = 1\n#endif\n        } inner_t;\n"
                                 "        inner_t k;\n    } s;\n};\n"
                                 "inline int unnamed_in_function() {\n    struct local_u {\n        struct {\n"
                                 "            typedef enum {\n#ifdef NDEBUG\n                tf_lo = -1\n#else\n"
                                 "                tf_lo = 1\n#endif\n            } inner_f;\n            inner_f k;\n"
                                 "        } s;\n    };\n    static local_u h{};\n    return int(h.s.k);\n}\n}\n"),
    "planted/op_local.h": ("namespace qb {\nstruct ord {\n    int v;\n    int operator[](int i) const {\n"
                           "        struct holder_i {\n            enum pick_i {\n#ifdef NDEBUG\n"
                           "                lo = -1\n#else\n                lo = 1\n#endif\n            } k;\n"
                           "        };\n        static holder_i h{};\n        return v + i + int(h.k);\n    }\n};\n"
                           "inline bool operator==(const ord &a, const ord &b) {\n    struct holder_e {\n"
                           "        enum pick_e {\n#ifdef NDEBUG\n            lo = -1\n#else\n            lo = 1\n"
                           "#endif\n        } k;\n        typedef enum {\n#ifdef NDEBUG\n            t_lo = -1\n"
                           "#else\n            t_lo = 1\n#endif\n        } pick_t;\n        pick_t t;\n"
                           "    };\n    static holder_e h{};\n"
                           "    return a.v == b.v + int(h.k);\n}\n"
                           "inline bool operator<(const ord &a, const ord &b) {\n    struct holder_l {\n"
                           "        enum pick_l {\n#ifdef NDEBUG\n            lo = -1\n#else\n            lo = 1\n"
                           "#endif\n        } k;\n    };\n    static holder_l h{};\n"
                           "    return a.v < b.v + int(h.k);\n}\n}\n"),
    "planted/typedef_char8.h": ("typedef enum {\n#ifdef NDEBUG\n    c8_lo = -1\n#else\n    c8_lo = 1\n#endif\n"
                                "} char8_t;\nnamespace qb {\nstruct holder_c8 {\n    char8_t h;\n};\n}\n"),
    "planted/m1/tmpl.h": ("namespace qb::m1 {\nstruct anchor {\n    int a;\n};\ntemplate <class T>\nstruct unlaid {\n"
                          "    T v;\n};\ntemplate <class T>\nstruct laid {\n    T v;\n};\n"
                          "inline laid<int> laid_one{};\n}\n"),
    "planted/m1/listed.txt": ("# planted: the templates of planted/m1 not laid out\n"
                              "qb::m1::unlaid  planted: nothing names it\n"),
    "planted/m1/laid.txt": ("qb::m1::unlaid  planted: nothing names it\nqb::m1::laid  planted: listed, and laid out\n"),
    "planted/m1/gone.txt": ("qb::m1::unlaid  planted: nothing names it\nqb::m1::gone  planted: no header defines it\n"),
    "planted/m1b/handler.h": ("#pragma once\n#include <type_traits>\nnamespace qb::m1b {\n"
                              "struct anchor {\n    int a;\n};\n"
                              "#ifdef NDEBUG\ninline constexpr bool checked = false;\n#else\n"
                              "inline constexpr bool checked = true;\n#endif\ntemplate <class D>\nstruct handler {\n"
                              "    std::conditional_t<checked, unsigned long long, unsigned> marks = 0;\n};\n}\n"),
    "planted/m1b/listed.txt": "",
    "planted/m1b_inst.h": ("#include <cstddef>\n#include <planted/m1b/handler.h>\nnamespace qb_abi_reach_planted {\n"
                           "struct derived_stub {};\n"
                           "inline constexpr std::size_t laid = sizeof(qb::m1b::handler<derived_stub>);\n}\n"),
    "planted/arch.h": ("namespace qb {\nstruct arch_split {\n    int a;\n#if defined(__x86_64__) && !defined(NDEBUG)\n"
                       "    int x86_debug_only;\n#endif\n};\n}\n"),
    # One header, entered first through another spelling of its path in the modes without NDEBUG.
    "planted/path/a.h": ("#pragma once\nnamespace qb {\nstruct path_anchor {\n    int a;\n};\ninline int path_state(int x) {\n"
                         "    static auto fn = [a = x\n#ifndef NDEBUG\n                      , b = x\n#endif\n"
                         "    ]() { return a; };\n    return fn();\n}\n}\n"),
    "planted/path/sub/keep.h": "// a directory the other spelling walks through\n",
    "planted/path_main.h": '#ifndef NDEBUG\n#include "path/sub/../a.h"\n#endif\n#include "path/a.h"\n',
}


# Printed member types and how they read (None: no enumeration held by value). The first two hold the `enum ` rule
# alone: a scope the reader of function scopes does not take (a parameter list followed by `noexcept(true)`), through
# which a type printed `enum ...` is still an enumeration, and one that is not printed `enum` is not read.
READ_CASES = (
    ("enum qb::f(int) noexcept(true)::holder::e", "enum qb::f(int) noexcept(true)::holder::e"),
    ("qb::f(int) noexcept(true)::holder::e", None),
    ("enum qb::table::operator[](int)::holder::e", "enum qb::table::operator[](int)::holder::e"),
    ("enum qb::operator<(const qb::ord &, const qb::ord &)::holder::e",
     "enum qb::operator<(const qb::ord &, const qb::ord &)::holder::e"),
    ("qb::operator==(int)::holder::pick_t", "qb::operator==(int)::holder::pick_t"),
    ("enum qb::level *", None),
    ("enum qb::level &", None),
    ("int (*)(int)", None),
)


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
                                         % shlex.quote(compiler)),
                               # The real compiler, blind to the optimization level: every mode at the caller's.
                               ("blind_opt", "for a do\n    shift\n    case \"$a\" in -O0|-O2|-Os) ;; "
                                             "*) set -- \"$@\" \"$a\" ;; esac\ndone\nexec %s \"$@\"\n"
                                             % shlex.quote(compiler))):
                path = os.path.join(tmp, name + "-compiler")
                with open(path, "w", encoding="utf-8") as f:
                    f.write("#!/bin/sh\n" + body)
                os.chmod(path, 0o755)
                stubs[name] = path
        common = ["--jobs", str(jobs)] + (["--flags-file", flags_file] if flags_file else [])
        extra = ["--", "-I" + inc] + ([] if flags_file else ["-std=c++17"])  # the probes' standard
        not_release = ",".join(m for m in MODE_NAMES if m != REFERENCE_MODE)
        at_o0 = [m for m in MODE_NAMES if MODE_LEVEL[m] == "-O0"]
        at_opt = [m for m in MODE_NAMES if MODE_LEVEL[m] != "-O0"]
        at_os = [m for m in MODE_NAMES if MODE_LEVEL[m] == "-Os"]
        not_os = [m for m in MODE_NAMES if MODE_LEVEL[m] != "-Os"]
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
            ("an enumeration of a function no probe names fails the run, saying the way out", [
                compiler, "--header", "planted/enum_local.h", "--floor", "1"], 1,
             ("not probed: enum ", "local_kind (held by struct holder)", "Declare it where C++ can name it",
              "the KEY out of the function")),
            ("an unnamed enumeration of a local class fails the run", [
                compiler, "--header", "planted/enum_unnamed_local.h", "--floor", "1"], 1,
             ("not probed: enum ", "holder::(unnamed at ")),
            ("an enumeration of a local class fails the run, however the compiler prints its scope", [
                compiler, "--header", "planted/enum_local_sign.h", "--floor", "1"], 1,
             ("not probed: enum ", "holder::sign_e (held by struct holder)",
              "holder_l::sign_l (held by struct holder_l)")),
            ("a probe of a global structure is not taken for the local class it prints as", [
                compiler, "--header", "planted/collide_local.h", "--floor", "1"], 1,
             ("not probed: enum ", "d_busy::sign_e (held by struct d_busy)")),
            ("an enumeration a typedef names half is probed", [compiler, "--header", "planted/typedef_half.h",
                                                               "--floor", "1"], 1,
             ("enumeration half -- " + ENUMERATION, "held in: struct qb::holder_half")),
            ("an enumeration of an anonymous namespace is probed", [compiler, "--header", "planted/enum_anon_ns.h",
                                                                    "--floor", "1"], 1,
             ("enumeration enum qb::(anonymous namespace)::anon_e -- " + ENUMERATION,
              "held in: struct qb::holder_anon")),
            ("a builtin type no probe can spell is no enumeration", [compiler, "--header", "planted/builtin_np.h",
                                                                     "--floor", "1"], 0, "OK -- "),
            ("a member the optimizer's level selects is named, in the modes compiled at that level", [
                compiler, "--header", "planted/optimize.h", "--floor", "1"], 1,
             ("struct qb::planted_optimize -- %s; modes %s | %s" % (OWN, ",".join(at_opt), ",".join(at_o0)),
              "struct qb::planted_optimize_size -- %s; modes %s | %s" % (OWN, ",".join(at_os), ",".join(not_os)))),
            ("a stand-in specialization a probe's spelling declares is not taken for the local key's", [
                compiler, "--header", "planted/standin.h", "--floor", "1"], 1,
             ("not probed: enum qb::slot<", "::kind (held by struct qb::slot<")),
            ("a class of the local class's name is no probe of its member", [
                compiler, "--header", "planted/collide_class.h", "--floor", "1"], 1,
             ("not probed: enum ", "d_busy::sign_e (held by struct d_busy)")),
            ("an alias of the local class's name is no probe of its member", [
                compiler, "--header", "planted/collide_alias.h", "--floor", "1"], 1,
             ("not probed: enum ", "d_busy::sign_e (held by struct d_busy)")),
            ("a structure that declares a namesake enumeration is no probe of the local class's", [
                compiler, "--header", "planted/collide_struct_enum.h", "--floor", "1"], 1,
             ("not probed: enum ", "d_busy::sign_e (held by struct d_busy)")),
            ("a class of the local class's name that declares a namesake enumeration is no probe either", [
                compiler, "--header", "planted/collide_class_enum.h", "--floor", "1"], 1,
             ("d_busy::sign_e (held by ", "struct d_busy)")),
            ("an enumeration of a local class of operator==, operator< and operator[] fails the run", [
                compiler, "--header", "planted/op_local.h", "--floor", "1"], 1,
             ("not probed: enum ", "holder_e::pick_e (held by struct holder_e)",
              "holder_i::pick_i (held by struct holder_i)", "holder_e::pick_t (held by struct holder_e)",
              "holder_l::pick_l (held by struct holder_l)")),
            ("typedef-named enumerations are read through an anonymous namespace, a lambda's call operator and an "
             "unnamed structure", [compiler, "--header", "planted/typedef_scopes.h", "--floor", "1"], 1,
             ("enumeration qb::(anonymous namespace)::anon_kind_t -- " + ENUMERATION,
              "lam_kind_t (held by struct holder_l)", "inner_t -- " + ENUMERATION,
              "inner_f (held by struct local_u)")),
            ("an enumeration a typedef names char8_t is probed (-fno-char8_t)", [
                compiler, "--header", "planted/typedef_char8.h", "--floor", "1", "--", "-fno-char8_t"], 1,
             ("enumeration char8_t -- " + ENUMERATION, "held in: struct qb::holder_c8")),
            ("a class template no specialization lays out, listed nowhere, fails the run", [
                compiler, "--include-root", inc, "--tree", "planted/m1", "--floor", "1", "--template-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/m1b/listed.txt")], 1,
             ("listed nowhere and laid out by no specialization: qb::m1::unlaid",)),
            ("listed with its reason, it passes, and the class templates laid out are counted", [
                compiler, "--include-root", inc, "--tree", "planted/m1", "--floor", "1", "--template-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/m1/listed.txt")], 0,
             ("OK -- ", "1 class templates laid out")),
            ("a template listed as not laid out that is laid out fails the run", [
                compiler, "--include-root", inc, "--tree", "planted/m1", "--floor", "1", "--template-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/m1/laid.txt")], 1,
             ("listed as not laid out, and laid out: qb::m1::laid",)),
            ("a template listed that the tree does not define fails the run", [
                compiler, "--include-root", inc, "--tree", "planted/m1", "--floor", "1", "--template-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/m1/gone.txt")], 1,
             ("listed, and no header of the tree defines it: qb::m1::gone",)),
            ("a census without a template floor is refused: it would pass a TU that lays out none", [
                compiler, "--include-root", inc, "--tree", "planted/m1", "--floor", "1", "--not-laid-out",
                os.path.join(inc, "planted/m1/listed.txt")], 1,
             ("--not-laid-out needs a --template-floor of at least 1",)),
            ("a member no probe reaches and a floor not met are both said, the member first", [
                compiler, "--header", "planted/enum_local.h", "--floor", "1000"], 1,
             ("not probed: enum ", "under the floor of 1000")),
            ("a template floor not met fails the run", [
                compiler, "--include-root", inc, "--tree", "planted/m1", "--floor", "1", "--template-floor", "2",
                "--not-laid-out", os.path.join(inc, "planted/m1/listed.txt")], 1,
             ("1 class template(s) of a project namespace with a specialization laid out, under the template floor "
              "of 2",)),
            ("the instantiation header lays a template out, and a width a derived constant selects there is found", [
                compiler, "--include-root", inc, "--tree", "planted/m1b", "--floor", "1", "--template-floor", "1",
                "--instantiations", os.path.join(inc, "planted/m1b_inst.h"), "--not-laid-out",
                os.path.join(inc, "planted/m1b/listed.txt")], 1,
             ("struct qb::m1b::handler<struct qb_abi_reach_planted::derived_stub> -- " + OWN,)),
            ("the way out of an assert's instantiation passes", [compiler, "--header", "planted/price_assert.h",
                                                                 "--floor", "1"], 0, "OK -- "),
            ("one assert for the class, a nested record still named", [
                compiler, "--header", "planted/price_nested_one.h", "--floor", "1"], 1,
             ("struct qb::task_like<short>::promise_type -- " + ONE_MODE_SPEC,)),
            ("one assert a record named: the way out of a nested record", [
                compiler, "--header", "planted/price_nested.h", "--floor", "1"], 0, "OK -- "),
            ("sizeof of the class leaves its member initializer's closure named", [
                compiler, "--header", "planted/price_closure_type.h", "--floor", "1"], 1,
             ("qb::keyed<long>::(lambda at ", ONE_MODE_SPEC)),
            ("sizeof of the object: the way out of a closure a member initializer declares", [
                compiler, "--header", "planted/price_closure.h", "--floor", "1"], 0, "OK -- "),
            ("the way out of a function body's instantiation passes", [compiler, "--header", "planted/price_body.h",
                                                                       "--floor", "1"], 0, "OK -- "),
            ("a header entered by two spellings of its path is one place", [compiler, "--header",
                                                                            "planted/path_main.h", "--floor", "1"], 1,
             "planted/path/a.h:7:22) -- of another namespace"),
            ("a mode that does not compile fails the run", [compiler, "--header", "planted/refuse_udebug.h",
                                                            "--floor", "1"], 1,
             "the _DEBUG mode does not compile the headers"),
            ("a floor not met fails the run", [compiler, "--header", "planted/clean.h", "--floor", "3"], 1,
             "2 records of a project namespace compared in every mode, under the floor of 3"),
            ("a missing compiler fails the run", [os.path.join(tmp, "no-such-compiler"), "--header", "planted/clean.h",
                                                  "--floor", "1"], 1, "cannot run the compiler"),
            ("a tree less its exclusions passes", [compiler, "--include-root", inc, "--tree", "planted", "--exclude",
                                                   "/(refuse_|layout|arch|enum_|path|typedef_half|collide_|"
                                                   "price_nested_one|price_closure_type|qb_keyed|standin|op_local|"
                                                   "typedef_char8|typedef_scopes|m1|optimize)", "--floor", "2"],
             0,
             "OK -- "),
            ("an exclusion that excludes nothing fails the run", [compiler, "--include-root", inc, "--tree", "planted",
                                                                  "--exclude", "/no_such_header", "--floor", "1"], 1,
             "an exclusion that excludes nothing"),
        ]
        if flags_file:  # qb's headers: the flags file's include directories and standard
            cases.append(("qb's own templates keyed by types a function declares hold enumerations a probe names", [
                compiler, "--header", "planted/qb_keyed_local.h", "--floor", "1"], 0, "OK -- "))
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
                ("a compare blind to the optimization level fails the control", [
                    stubs["blind_opt"], "--header", "planted/optimize.h", "--floor", "1"], 1,
                 "the positive control did not come out exactly"),
            ]
        wrong = 0
        for typ, want in READ_CASES:
            got = may_be_enumeration(typ)
            wrong += got != want
            say("%s: self-test: the member type %r reads %r -- %s" % (PROG, typ, got, "ok" if got == want else "WRONG"))
        for name, (cxx, *rest), want_rc, want_text in cases:
            own = rest[rest.index("--") + 1:] if "--" in rest else []
            rest = rest[:rest.index("--")] if "--" in rest else rest
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                rc = main(["--compiler", cxx, *rest, *common, *extra, *own])
            text = out.getvalue()
            needles = want_text if isinstance(want_text, tuple) else (want_text,)  # every one, in any order
            ok = rc == want_rc and all(n in text for n in needles)
            wrong += not ok
            say("%s: self-test: %s -- %s (exit %d)" % (PROG, name, "ok" if ok else "WRONG", rc))
            if not ok:
                say("  wanted exit %d and %s; the run said:" % (want_rc, " and ".join(repr(n) for n in needles)))
                for line in text.splitlines()[-12:]:
                    say("    " + line)
        if not stubs:
            say("%s: self-test: the three cases of a stub compiler are not run on Windows (a shell script)" % PROG)
        if not flags_file:
            say("%s: self-test: the case of qb's own templates needs a flags file (qb's headers): not run" % PROG)
        if sys.platform != "darwin":
            say("%s: self-test: the case of two architectures is run on macOS only (Apple's -arch)" % PROG)
        say("%s: self-test: %s -- %d case(s), %d wrong" % (PROG, "OK" if not wrong else "FAIL",
                                                          len(cases) + len(READ_CASES), wrong))
        return 1 if wrong else 0


# --------------------------------------------------------------------------------------------------------------

def check_one(compiler: str, flags: list[str], args: argparse.Namespace, namespaces: list[str], label: str) -> int:
    """The control, then the headers, for one architecture's flags."""
    def note(msg: str) -> None:
        say("%s:%s %s" % (PROG, label, msg))

    # 1. The positive control, before the headers.
    fixture = control_fixture()
    control_layout = lay_out(compiler, flags, fixture, args.jobs, "the control's fixture")
    control = compare(control_layout.per_mode, Ownership([CONTROL_NS]))
    wrong = check_control(control, fixture)
    wrong += ["a member of the control could not be probed: %s" % n for n in control_layout.not_probed]
    if wrong:
        note("FAIL -- the positive control did not come out exactly; the compare cannot be trusted:")
        for w in wrong:
            say("  " + w)
        return 1
    note("control -- %d planted records named, each in its conditional's modes alone; %d twins not named, %d "
         "counted, %d held more in some modes" % (len(control.findings), len(TWINS) * len(CONTROL_MACROS),
                                                  len(control.counted), len(control.grown)))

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
    if args.instantiations:  # after the tree: one specialization of each class template it names
        tu += '#include "%s"\n' % os.path.abspath(args.instantiations).replace(os.sep, "/")
    layout = lay_out(compiler, flags, tu, args.jobs, "the headers")
    for mode in MODE_NAMES:
        recs = layout.per_mode[mode]
        own = sum(1 for k in recs if ownership.owns(k))
        say("  %-13s %6d records (%d of a project namespace) in %.1f s" % (mode, len(recs), own,
                                                                         layout.runs[mode].seconds))
    say("  probes: %d members (%d by decltype, %d by their type's spelling), %d enumerations among them" % (
        layout.members_probed + layout.types_probed, layout.members_probed, layout.types_probed, layout.enums_probed))
    if args.dump_dir:
        os.makedirs(args.dump_dir, exist_ok=True)
        for mode in MODE_NAMES:
            with open(os.path.join(args.dump_dir, (label.strip(" :") + "." if label else "") + mode + ".layouts"), "w",
                      encoding="utf-8") as f:
                f.write(layout.runs[mode].stdout)
    found = compare(layout.per_mode, ownership)
    # The reach: the class templates of a project namespace with a specialization laid out in every mode.
    keys_every = set.intersection(*(set(recs) for recs in layout.per_mode.values()))
    laid_out = {own_name(k) for k in keys_every if "<" in k and ownership.owns(k)}
    say("  templates: %d class template(s) of a project namespace with a specialization laid out in every mode%s" % (
        len(laid_out), (" (floor %d)" % args.template_floor) if args.template_floor else ""))
    census_wrong: list[str] = []
    if args.not_laid_out:
        defined = class_templates(args.include_root, headers)
        listed = read_not_laid_out(args.not_laid_out)
        unlisted = sorted(t for t in defined if t not in laid_out and t not in listed)
        say("  census: %d class template(s) the headers define (by text), %d laid out, %d listed as not laid out "
            "(%s)" % (len(defined), sum(1 for t in defined if t in laid_out), len(listed), args.not_laid_out))
        census_wrong += ["listed nowhere and laid out by no specialization: %s (%s) -- name one in the instantiation "
                         "header, or list it with its reason" % (t, defined[t]) for t in unlisted]
        census_wrong += ["listed as not laid out, and laid out: %s -- remove it from the list" % t
                         for t in sorted(listed) if t in laid_out and not listed[t].startswith("conditional:")]
        census_wrong += ["listed, and no header of the tree defines it: %s -- remove it from the list" % t
                         for t in sorted(listed) if t not in defined and t not in laid_out]
    if found.findings:
        note("FAIL -- %d record(s) differ between build modes:" % len(found.findings))
        for i, key in enumerate(sorted(found.findings)):
            if i == SHOWN_RECORDS:
                say("  ... and %d more: %s" % (len(found.findings) - i, ", ".join(sorted(found.findings)[i:])))
                break
            for line in show_finding(key, found.findings[key]):
                say(line)
    if layout.not_probed:
        note("FAIL -- %d member type(s) of a record of every mode may be an enumeration and no probe reaches them: %s:"
             % (len(layout.not_probed), NOT_PROBED_WAY_OUT))
        for n in layout.not_probed:
            say("  not probed: %s" % n)
    if census_wrong:
        note("FAIL -- %d class template(s) of the tree against the list of those not laid out:" % len(census_wrong))
        for w in census_wrong:
            say("  " + w)
    floors = []
    if found.own_compared < args.floor:
        floors.append("%d records of a project namespace compared in every mode, under the floor of %d: the TU does "
                      "not reach what it must" % (found.own_compared, args.floor))
    if args.template_floor and len(laid_out) < args.template_floor:
        floors.append("%d class template(s) of a project namespace with a specialization laid out, under the template "
                      "floor of %d: the TU does not reach what it must" % (len(laid_out), args.template_floor))
    for f in floors:
        note("FAIL -- " + f)
    if found.findings or layout.not_probed or census_wrong or floors:
        return 1
    note("OK -- %d records compared in %d modes, %d of a project namespace (floor %d), %d class templates laid out, "
         "%d enumerations probed; none differs. Counted, not compared: %d record(s) of another namespace that exist in "
         "some modes only, %d key(s) some modes hold more records under, every record of the others among them"
         % (found.compared, len(layout.per_mode), found.own_compared, args.floor, len(laid_out), layout.enums_probed,
            len(found.counted), len(found.grown)))
    for what, keys in (("counted", found.counted), ("held more", found.grown)):
        for i, k in enumerate(keys):
            if i == SHOWN_RECORDS:
                say("  ... and %d more" % (len(keys) - i))
                break
            say("  %s: %s" % (what, k))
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
    ap.add_argument("--instantiations", help="a header that names one specialization of each class template, included "
                    "after the tree's")
    ap.add_argument("--template-floor", type=int, default=0,
                    help="class templates of the project's namespaces with a specialization laid out in every mode")
    ap.add_argument("--not-laid-out", help="the class templates of the tree no specialization lays out, with reasons")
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
    if args.not_laid_out and not args.include_root:
        ap.error("--not-laid-out needs --include-root: the census reads the tree's headers there")
    namespaces = args.namespace or ["qb"]
    for ns in namespaces:
        if not re.fullmatch(r"[A-Za-z_]\w*(?:::[A-Za-z_]\w*)*", ns):
            ap.error("--namespace %r is no namespace name" % ns)

    try:
        if args.not_laid_out and args.template_floor < 1:
            raise Failure("--not-laid-out needs a --template-floor of at least 1: a census of a TU that lays out no "
                          "class template passes vacuously")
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
