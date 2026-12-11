#!/usr/bin/env python3
"""check-abi-macro-split.py -- refuse every line a build mode alone compiles, unless a reason pinned to it keeps it.

The completeness authority is a compiled fact, `check-abi-layout-modes.py` (ctest
`qb-core-test-unit-abi-layout-modes`: qb's headers compiled in each build mode, the layout
clang gives every record compared), and this reader of qb's own text is the early warning,
line-precise, and a guard of two things no layout shows -- a template no header instantiates,
a virtual function added to a class that has a vtable; the vendored headers it skips.

WHY THIS EXISTS
---------------
A consumer's NDEBUG comes from its own CMAKE_BUILD_TYPE, and nothing makes it agree with the one the installed qb was
compiled with. When a build-mode macro selects a type, a member, a base, a virtual function, an alignment or an
enumerator in a shipped header, qb and its consumer disagree about a layout and nothing says so: the linker sees one
name, find_package() runs before any flag of the consumer's is known, and qb's events are memcpy-relocated across
cores. It happened twice: `qb::unordered_map` picked another container under NDEBUG, and `qb::Event::id_type` moved
`Event::dest` from byte 8 to byte 16. Only a reading of the header the compiler reads can catch it: this script.

WHY IT IS STRICT
----------------
A text cannot tell a function's body from a class's -- `struct S<int{1}> : std::true_type {`, a class key a macro
supplies, a call that may be a macro's -- and every reading of C++ that tried let a member through somewhere. So this
script reads no declaration: it reads lines, the comments and literals in them as translation phases 1 to 3 do, and the
directives. Every line a build-mode conditional compiles is refused, unless the line that selects it carries a human's
reason why no declaration is among those lines -- a reason pinned by a digest (below) to the lines, the directives that
select them, the header's path and the definitions of the macros they use. The digest does not make the reason true: it
says when the lines it was written for changed. What it does not read -- the lines around the unit -- is read again by
whoever reads a change of them. And one thing a TRUE reason does not cover: a governed line that returns a value
returns the build mode under a name nothing follows -- "a statement of f()'s body" is true of `return true;` under
`#ifndef NDEBUG`, and `N = f() ? 64 : 32` sizes a record by it --, so such a unit is refused and no annotation answers
it. In qb, the compiled layout check (a record-layout dump of the headers in each of its build modes, compared record
by record) bounds a wrong reason for the records it lays out; in a module's headers nothing compiled bounds it, and the
superproject's list of every pinned unit makes each reason a line of a reviewed change.

WHAT IT REFUSES
---------------
A conditional GOVERNS when one of its directives (`#if`, `#ifdef`, `#ifndef`, `#elif`, `#elifdef`, `#elifndef`)
names a build-mode macro (below) or a derived one -- the directive read whole: its continuation lines spliced, its
comments blanked. A macro's name is a macro wherever it is a token -- behind `::`, `.` or `->` too, as a preprocessor
expands it --, with one exception: `DEBUG` behind `::`, `.` or `->` is a member's (a logging level's, `LogLevel::DEBUG`)
-- defined by no compiler and no CMake default, and where a project defines it, such a line does not compile: loud, no
layout. Every branch of a governing conditional is governed, `#else` too, and everything nested in it.

  * A GOVERNED LINE is any line of a governed branch that holds something once comments are blanked, the
    conditionals' own directives aside: `#define`, `#undef`, `#include`, `#pragma`, `#error` and `#line` too, and the
    inner lines of a raw string. A macro whose definition a build mode selects reaches every consumer that expands it,
    whether a scanned header does or not.
  * A macro is DERIVED when a `#define` or an `#undef` of it stands in a governed branch, or when its replacement
    names a build-mode macro, a derived one or the identifier `debug` (over every header scanned, to a fixpoint); a
    conditional on a derived macro governs. One macro is not derived, by its name and its file: EV_FEATURES as
    src/qb/ev/ev.h defines it, libev's fallback under `__OPTIMIZE_SIZE__` (the script pins its two units, below).
  * Outside every governed branch, a line of code that names a derived macro, a build-mode macro or the identifier
    `debug`, and a directive other than a conditional's, `#define` and `#undef` that names a derived or a build-mode
    macro, is governed on its own: what it names expands, or selects, differently by build mode. A `#define` whose
    replacement names one derives, and is no finding.
  * A governed line that holds `return`, `co_return` or `co_yield` followed by anything but `;` (a `#define` line of
    a governed branch whose replacement does, too) makes its unit one no annotation answers: a value a build mode
    selects is named through `qb::debug`, whose every use is read, or the conditional moves out of the function. A
    bare `return;` is a statement like any other. The word is read as `debug` is: in the line, not in what encloses it.
  * `qb::debug` -- qb/io.h's constant, `true` where NDEBUG is not defined -- is read as the identifier `debug`, in a
    line of code or in a `#define`'s replacement: qualified or not, by anything, behind `.` or `->` too, at a line's
    start or not. A directive other than `#define` (`#include <debug/vector>`, `#pragma`, `#error`) is not read for it.
    Anything else named `debug` in a scanned header is renamed, or its line carries its reason.

A UNIT is the governed lines of one branch of an OUTERMOST governing conditional (nested conditionals included), or one
line governed on its own. A unit is refused unless it is annotated.

HOW TO ANSWER A REFUSAL
-----------------------
Move the lines out of the conditional, or keep them and say why: every refusal prints the comment to write, as in

    #ifndef NDEBUG // abi-lint: allow 0f3a9c21d4b7 statements of a function's body: no declaration among them
        assert(state_ok());
    #endif

The comment ends the LAST physical line of the branch's own directive (`#if...`, `#elif...`, `#else`), or the line
governed on its own (its last physical line, when a backslash continues it); a `//` comment already there is replaced.
Its reason is words -- at least one letter, of any script --, and not the placeholder the refusal prints. Its digest
is the first 12 hex digits of the SHA-256 of these lines, joined by line feeds, in this order:
  1. the header's path under the root it is scanned from, `/` between names (qb's root is `src`: `qb/io.h`; scanned
     from another root, every digest of the tree reads another path; a renamed or moved header is pinned again);
  2. for a branch, the directives that select it: the conditional's opening directive, then each sibling up to the
     branch's own;
  3. every line of the unit -- of the branch, nested conditionals' directives included, or the line governed on its own
     -- that holds something once comments are blanked; a raw string's inner lines are lines of it;
  4. for each derived macro the unit names (its lines or the directives of its conditional), in the order of the
     macros' names, every `#define` and `#undef` line of that macro in the headers scanned, in the order of the
     headers' paths under their roots, then of the lines.
Each line is a LOGICAL one: its continuation lines spliced; a directive goes on behind a block comment that crosses a
line end. In each, every comment is a blank, a literal is kept as written, a directive's `%:` is read as `#`, each run
of blanks is one space, and none stands at either end. So a changed line, a line added or removed, a changed condition,
a header moved or renamed and a changed definition of a macro the unit uses change the digest; a comment, a blank line
and a re-spacing inside a line do not. Each of these is an error: a unit with no annotation; an annotation whose digest
is not its unit's (read the unit again: the new comment is printed); one with no reason, or the placeholder for one;
one on a line that is no unit's place; `abi-lint:` anywhere else -- in a string literal, in a block comment, in a `//`
comment a backslash continues, or not at a `//` comment's start; the form with no digest, `// abi-lint: allow
<reason>`, and `// abi-lint: unfollowed`, which no longer exist. Every run lists each annotated unit, its digest and
its reason, and its totals; `--units-to FILE` writes one line a pinned unit (the root, the header's path under it, the
digest, the governed lines, the reason) for a list that is checked to be exactly what the run pins.

A file that cannot carry the comment -- src/qb/ev/ev.h, libev's C header, held byte-identical with another repository
-- has its units pinned in this script's own table, PINNED_IN_SCRIPT (its path under the root scanned, the digest, the
reason), listed at every run. A pin that answers no unit where the directory of its file is under a root scanned is an
error, and so is a unit pinned both there and by a comment. A header the repository can edit never uses the table.

THE BUILD-MODE MACROS
---------------------
Each with where it comes from, RUN on the host that wrote this list (Apple clang 21, GCC 16.2, CMake 4.5.1; `-dM -E`
of a translation unit that includes <version>) or READ in the source named:
  NDEBUG                 CMake's Release, RelWithDebInfo and MinSizeRel flags (`-DNDEBUG`): RUN.
  _DEBUG                 MSVC's /MDd and /MTd, the runtime library CMake's Debug selects: READ (Microsoft's
                         documentation of /MD, /MT; CMake's Modules/Platform/Windows-MSVC.cmake).
  DEBUG                  defined by no compiler and by no CMake default (RUN); a project's own debug flags may.
  __OPTIMIZE__           GCC and Clang from -O1 on: RUN.
  __NO_INLINE__          GCC and Clang at -O0: RUN.
  __OPTIMIZE_SIZE__      GCC and Clang at -Os, MinSizeRel's: RUN.
  __SSP__                Apple clang's default stack protector, defined at -O3 and not under qb's Debug flags
                         (-fstack-protector-strong defines __SSP_STRONG__ alone there): RUN.
  __SSP_STRONG__         -fstack-protector-strong, in qb's own Debug flags (cmake/qbCompiler.cmake): RUN.
  _GLIBCXX_ASSERTIONS    libstdc++ (GCC 16) where __OPTIMIZE__ is not defined: RUN.
  _GLIBCXX_EXTERN_TEMPLATE  libstdc++ (GCC 16): -1 at -O0 against 1 at -O2: RUN.
  __FAST_MATH__          -ffast-math, which QB_ENABLE_FAST_MATH adds to Release (cmake/qbCompiler.cmake): RUN, both.
  __FINITE_MATH_ONLY__   0 against 1 under -ffast-math: RUN, GCC and Clang.
  _GLIBCXX_FAST_MATH, __NO_MATH_ERRNO__, __NO_SIGNED_ZEROS__, __NO_TRAPPING_MATH__, __RECIPROCAL_MATH__,
  __ASSOCIATIVE_MATH__, __GCC_IEC_559, __GCC_IEC_559_COMPLEX
                         GCC's -ffast-math family (each defined, undefined or valued otherwise under it): RUN, GCC 16.
  __MSVC_RUNTIME_CHECKS  any /RTC option; CMake's and qb's Debug flags for MSVC hold /RTC1: READ (Microsoft's
                         documentation of /RTC; CMake's module; cmake/qbCompiler.cmake).
  _ITERATOR_DEBUG_LEVEL  MSVC's library: 2 by default in Debug, 0 in Release: READ (Microsoft's documentation).
  _CONTAINER_DEBUG_LEVEL MSVC's library: 0 where _ITERATOR_DEBUG_LEVEL is 0, 1 otherwise: READ (microsoft/STL's
                         <yvals.h> at vs-2022-17.0; today's refuses it, STL1006, superseded by _MSVC_STL_HARDENING).
  _FORTIFY_SOURCE        the C library's checked functions: READ (the macOS SDK's <_types.h> sets 2 by default, in every
                         mode); that a distribution's compiler defines it when optimizing is not verified here.
  _GLIBCXX_DEBUG         libstdc++'s debug mode, which "changes the sizes and behavior" of its containers: READ (its
                         manual, "Using the Debug Mode").
  _LIBCPP_HARDENING_MODE libc++'s hardening mode, a vendor's default or a -D: READ (its documentation: the mode itself
                         changes no ABI; a header that tests it may change a layout).
  EV_FEATURE_CODE        libev's two bits of EV_FEATURES that -Os and -O2 set differently (src/qb/ev/ev.h): READ,
  EV_FEATURE_DATA        and held by name.
Not in the list, not verified: what clang-cl defines under /RTC1. A sanitizer's macros are out of scope: a sanitizer
build is one whole build, with no consumer's CMAKE_BUILD_TYPE of its own. So are the architecture's feature macros
(`__AVX2__`, `__ARM_FEATURE_*`) that QB_ENABLE_NATIVE_ARCH adds to Release alone through -march=native: qb's headers
test `__SSE2__`, a baseline of every x86-64 target, and no other.

READING A FILE
--------------
The headers under each path given (`src` by default) whose name ends in `.h`, `.hh`, `.hpp`, `.hxx`, `.tpp`, `.ipp`
or `.inl`, outside any directory named `vendor`, `modules`, `build`, `tests` or `third_party` under the root (the
vendored headers qb ships are not read); a file given is read whatever its name. A directory is named under its root by
its real path when that lies under the root's real path -- a link named `tests` to a directory of the tree does not
hide it -- else by the link that reaches it; each is read once, and so is each file, a root given twice included. A
directory that cannot be listed, or a file that cannot be read, is an error.
The text is read as translation phases 1 to 3 read it, in their order: UTF-8, its byte order mark dropped, a line ends
at a line feed (a carriage return, alone or before one, is one) -- never at a form feed, a vertical tab or U+2028;
then a backslash and the blanks GCC and Clang accept behind it (space, tab, form feed, vertical tab) before a line end
splice two lines; then comments, string and character literals (an encoding prefix, a raw string -- its prefix a token
of its own, its splices undone between its quotes), numbers (a digit separator is in a number), and the header-name of
`#include` and `__has_include`. A directive written `%:` is a directive; a trigraph is read as written. A file is
refused whole, not read, when that reading and a compiler's may part: it is not UTF-8 or holds a NUL; a `#error` or
`#warning` line holds `/*` (Clang reads such a line as it is written, GCC a comment); a literal is followed directly
by a raw string's prefix (GCC reads a suffix, Clang a raw string); a physical line that begins with a conditional's
directive is read as the inside of a comment or a literal; its conditionals do not balance. No annotation answers it:
it is fixed, not answered. This reading is the script's own, held by the forms of its negative control: a text that
defeats it where none of these refusals sees anything passes -- the first limit below.

LIMITS
------
  * a text this reading misreads where none of the refusals above sees anything;
  * what no digest reads: the lines around a unit -- a function's head made a class's around a pinned unit, a
    one-line unit inside a longer declaration whose other lines change, the same block pasted elsewhere in the SAME
    header;
  * a macro defined outside the scanned paths -- a compiler's or a library's not in the list, a project's passed by
    `-D` -- is no build-mode macro here, and neither is one that a file included under a conditional defines (the
    `#include` line itself is a governed line, the included file is read as any other). The known instance is the
    library's own `assert`: it expands differently under NDEBUG and is not seen, and what it can change is not a
    function's body alone -- `noexcept(assert(...))` is an expression;
  * a name made by `##` (`#define QB_CAT(a, b) a##b`, then `#if QB_CAT(ND, EBUG)`) is not seen;
  * a constant or an alias initialised from a build-mode fact: the line that initialises it is refused, its later
    uses are not followed (`inline constexpr bool checked = qb::debug;`, then `checked` elsewhere);
  * a value a build mode selects WITHOUT a `return` under a conditional -- an out-parameter, a global, a `throw`, a
    different callee -- is not seen; what such a function changes in a type is the compiled layout check's to see,
    and that check lays out a template with its own default arguments only where it is asked to;
  * libev's bits read under another name than the two above (`#if (EV_FEATURES) & 2`) where EV_FEATURES is the one
    src/qb/ev/ev.h defines: that macro is not derived, by its name;
  * a file the scan excludes, or that is no header, is not read: what an unconditional `#include` brings from such a
    file -- enumerators into an enumeration, members into a class (qb/io/system/sys__socket.h includes a `.cpp` under
    QB_HEADER_ONLY) -- is not seen;
  * a copy of qb's tree scanned as a root of its own has its libev fallback answered by this script's two pins, as
    qb's own is.

EXIT
----
0 clean; 1 findings, the last line the closing count; 2 a usage, input or output error, or an internal error -- never
1. The output is UTF-8 whatever the locale or the pipe.
"""
from __future__ import annotations

import bisect
import hashlib
import os
import re
import sys
import traceback

BUILD_MODE_MACROS = ("NDEBUG", "_DEBUG", "DEBUG", "__OPTIMIZE__", "__NO_INLINE__", "__OPTIMIZE_SIZE__", "__SSP__",
                     "__SSP_STRONG__", "_GLIBCXX_ASSERTIONS", "_GLIBCXX_EXTERN_TEMPLATE", "__FAST_MATH__",
                     "__FINITE_MATH_ONLY__", "_GLIBCXX_FAST_MATH", "__NO_MATH_ERRNO__", "__NO_SIGNED_ZEROS__",
                     "__NO_TRAPPING_MATH__", "__RECIPROCAL_MATH__", "__ASSOCIATIVE_MATH__", "__GCC_IEC_559",
                     "__GCC_IEC_559_COMPLEX", "__MSVC_RUNTIME_CHECKS", "_ITERATOR_DEBUG_LEVEL",
                     "_CONTAINER_DEBUG_LEVEL", "_FORTIFY_SOURCE", "_GLIBCXX_DEBUG", "_LIBCPP_HARDENING_MODE",
                     "EV_FEATURE_CODE", "EV_FEATURE_DATA")
MEMBER_NAMED = ("DEBUG",)  # the one build-mode macro whose name behind `::`, `.` or `->` is no macro (see the head)
NOT_DERIVED = (("EV_FEATURES", "qb/ev/ev.h"),)  # (a macro, the header under its root): its definitions derive nothing
HEADER_SUFFIXES = (".h", ".hh", ".hpp", ".hxx", ".tpp", ".ipp", ".inl")
EXCLUDED_NAMES = ("vendor", "modules", "build", "tests", "third_party")
DIGEST_LENGTH = 12
# Units of a file that cannot carry an annotation, each answered here: (the file's path under the root it is scanned
# from, the unit's digest, the reason). src/qb/ev/ev.h alone: libev's header, held byte-identical with another
# repository, and a C header -- no qb comment belongs in it. A header the repository can edit never uses this table.
EV_REASON = ("libev's fallback: -Os against -O2 changes EV_FEATURES' CODE and DATA bits alone, read through "
             "EV_FEATURE_CODE and EV_FEATURE_DATA, build-mode macros by name; EV_FEATURES itself derives nothing")
PINNED_IN_SCRIPT = (
    ("qb/ev/ev.h", "857e005124c8", EV_REASON),
    ("qb/ev/ev.h", "ee980fca7316", EV_REASON),
)
PLACEHOLDER = "<why no declaration is among these lines>"

SPLICE = re.compile(r"\\[ \t\f\v]*\n")  # translation phase 2: a backslash, the blanks GCC and clang accept, a line end
DIRECTIVE = re.compile(r"[ \t\f\v]*(?:#|%:)")
DIGRAPH = re.compile(r"^([ \t\f\v]*)%:")
COND_OPEN = re.compile(r"\s*#\s*(if|ifdef|ifndef)\b(.*)", re.S)
COND_ELIF = re.compile(r"\s*#\s*(elif|elifdef|elifndef|else)\b(.*)", re.S)
COND_CLOSE = re.compile(r"\s*#\s*endif\b")
CONDITIONAL_LINE = re.compile(r"[ \t\f\v]*(?:#|%:)[ \t\f\v]*(?:if|ifdef|ifndef|elif|elifdef|elifndef|else|endif)\b")
DEFINE = re.compile(r"\s*#\s*(define|undef)\s+((?:[^\W\d]|\$)(?:\w|\$)*)(.*)", re.S)
NAME = re.compile(r"(?<![\w$])(?:[^\W\d]|\$)(?:\w|\$)*")  # a name: a letter of any script, `_` or `$`, then digits too
DEBUG_WORD = re.compile(r"(?<![\w$])debug(?![\w$])")
RETURNS = re.compile(r"(?<![\w$])(?:return|co_return|co_yield)(?![\w$])(?![ \t\f\v]*;)")  # a value returned
BLANKS = re.compile(r"\s+")
MARKER = re.compile(r"abi-lint\s*:")
PLACED = re.compile(r"//[ \t]*abi-lint[ \t]*:[ \t]*(?P<verb>[A-Za-z_]*)(?P<rest>.*)", re.S)
PINNED = re.compile(r"[ \t]+(?P<digest>[0-9a-f]{%d})(?![0-9A-Za-z_])(?P<reason>.*)" % DIGEST_LENGTH, re.S)
HEADER_NAME_AFTER = re.compile(r"[ \t\f\v]*<")  # `#include <...>`: a header-name, no code
HEADER_NAME_IN_PARENS = re.compile(r"[ \t\f\v]*\([ \t\f\v]*<")  # `__has_include(<...>)`
RAW_DELIMITER = re.compile(r'"([^()\\ \t\f\v\n]{0,16})\(')
RAW_PREFIXES = ("R", "u8R", "uR", "UR", "LR")
ENCODING_PREFIXES = ("u8", "u", "U", "L")
NOT_A_NEWLINE = re.compile(r"[^\n]")


class Unreadable(Exception):
    """A directory or a file the scan cannot read: exit 2, by name."""


def is_name_start(ch: str) -> bool:
    return ch == "_" or ch == "$" or ch.isalpha()


def is_name_char(ch: str) -> bool:
    return ch == "_" or ch == "$" or ch.isalnum()


class Text:
    """A header's text through translation phases 1 to 3, as this script reads them: the logical text (phase 2's
    splices done), each character's physical offset, and the comments, literals and header-names found in it."""

    def __init__(self, physical: str) -> None:
        self.physical = physical
        pieces, self.log_starts, self.phys_starts = [], [], []
        at = 0
        logical = 0
        for m in SPLICE.finditer(physical):
            pieces.append(physical[at:m.start()])
            self.log_starts.append(logical)
            self.phys_starts.append(at)
            logical += m.start() - at
            at = m.end()
        pieces.append(physical[at:])
        self.log_starts.append(logical)
        self.phys_starts.append(at)
        self.logical = "".join(pieces)
        self.comments: list[tuple[int, int, str]] = []  # (start, end, "//" or "/*"), logical offsets
        self.literals: list[tuple[int, int]] = []  # strings, characters, raw strings, header-names
        self.refused = ""

    def to_physical(self, k: int) -> int:
        i = bisect.bisect_right(self.log_starts, k) - 1
        return self.phys_starts[i] + (k - self.log_starts[i])

    def to_logical(self, p: int) -> int:
        i = bisect.bisect_right(self.phys_starts, p) - 1
        return self.log_starts[i] + min(p - self.phys_starts[i], self.log_end(i) - self.log_starts[i])

    def log_end(self, i: int) -> int:
        return self.log_starts[i + 1] if i + 1 < len(self.log_starts) else len(self.logical)

    def scan(self) -> None:
        """Phase 3: the comments, the literals and the header-names, token by token over the logical text."""
        t, n = self.logical, len(self.logical)
        i = 0
        line_start = True  # nothing but blanks and comments since the last line feed
        directive = keyword = ""  # in a directive: "#"; its keyword once read
        last_literal_end = -1
        while i < n:
            c = t[i]
            if c == "\n":
                line_start, directive, keyword = True, "", ""
                i += 1
                continue
            if c in " \t\f\v\r":
                i += 1
                continue
            if c == "/" and t.startswith("/", i + 1):
                j = t.find("\n", i)
                j = n if j < 0 else j
                self.comments.append((i, j, "//"))
                i = j
                continue
            if c == "/" and t.startswith("*", i + 1):
                if keyword in ("error", "warning"):
                    self.refused = ("a `#%s` line holds `/*`: clang reads the rest of that line as it is written, GCC "
                                    "reads a comment -- the two do not agree on the lines after" % keyword)
                j = t.find("*/", i + 2)
                j = n if j < 0 else j + 2
                self.comments.append((i, j, "/*"))
                i = j
                continue
            if line_start and (c == "#" or t.startswith("%:", i)):
                line_start, directive = False, "#"
                i += 1 if c == "#" else 2
                continue
            line_start = False
            if is_name_start(c):
                j = i + 1
                while j < n and is_name_char(t[j]):
                    j += 1
                name = t[i:j]
                if directive and not keyword:
                    keyword = name
                    if name in ("include", "include_next", "import"):
                        m = HEADER_NAME_AFTER.match(t, j)
                        if m and self.header_name(m.end() - 1):
                            i = self.literals[-1][1]
                            continue
                elif directive and name in ("__has_include", "__has_include_next"):
                    m = HEADER_NAME_IN_PARENS.match(t, j)
                    if m and self.header_name(m.end() - 1):
                        i = self.literals[-1][1]
                        continue
                if j < n and t[j] == '"' and name in RAW_PREFIXES:
                    if i == last_literal_end:
                        self.refused = ("a literal followed directly by `%s\"`: GCC reads a suffix and an ordinary "
                                        "string, clang a raw string" % name)
                    end = self.raw_string(j)
                    if end is not None:
                        self.literals.append((j, end))
                        last_literal_end = i = end
                        continue
                if j < n and t[j] in "\"'" and name in ENCODING_PREFIXES:
                    i = j  # the literal's prefix: the quote is read next
                    continue
                i = j
                continue
            if c.isdigit() or (c == "." and i + 1 < n and t[i + 1].isdigit()):  # a pp-number, walked forward
                j = i + 1
                while j < n:
                    d = t[j]
                    if d in "eEpP" and j + 1 < n and t[j + 1] in "+-":
                        j += 2
                    elif d == "'" and j + 1 < n and is_name_char(t[j + 1]):
                        j += 2
                    elif d == "." or is_name_char(d):
                        j += 1
                    else:
                        break
                i = j
                continue
            if c in "\"'":
                j = i + 1
                while j < n and t[j] != c and t[j] != "\n":
                    j += 2 if t[j] == "\\" and t[j + 1:j + 2] != "\n" else 1
                j = min(j + 1, n) if j < n and t[j] == c else min(j, n)
                self.literals.append((i, j))
                last_literal_end = i = j
                continue
            i += 1

    def header_name(self, at: int) -> bool:
        """A header-name `<...>` at `at`, closed on its line: recorded as a literal."""
        t = self.logical
        end = t.find(">", at)
        eol = t.find("\n", at)
        if end < 0 or (0 <= eol < end):
            return False
        self.literals.append((at, end + 1))
        return True

    def raw_string(self, quote: int) -> int | None:
        """The logical end of a raw string whose opening quote is at `quote`: read on the PHYSICAL text, the splices
        of phases 1 and 2 reverted between its quotes, as the standard says."""
        p = self.to_physical(quote)
        m = RAW_DELIMITER.match(self.physical, p)
        if not m:
            return None
        close = self.physical.find(")" + m.group(1) + '"', m.end())
        if close < 0:
            return len(self.logical)
        return self.to_logical(close + len(m.group(1)) + 2)

    def blanked(self, keep_literals: bool) -> str:
        """The logical text with its comments made blanks -- and, unless kept, the inside of its literals -- every
        line feed kept."""
        out = list(self.logical)
        spans = [(a, b) for a, b, _k in self.comments]
        if not keep_literals:
            spans += [(a + 1, b - 1) for a, b in self.literals]
        for a, b in spans:
            for k in range(a, b):
                if out[k] != "\n":
                    out[k] = " "
        return "".join(out)


def names(text: str) -> set[str]:
    """The names `text` holds: every name, wherever it stands -- but `DEBUG` behind `::`, `.` or `->`."""
    found = set()
    for m in NAME.finditer(text):
        name = m.group()
        if name in MEMBER_NAMED and text[:m.start()].rstrip().endswith(("::", ".", "->")):
            continue
        found.add(name)
    return found


def names_qb_debug(text: str) -> bool:
    """Whether `text` names `qb::debug`: the identifier `debug`, wherever it stands."""
    return DEBUG_WORD.search(text) is not None


def normal(text: str) -> str:
    """A line as its digest reads it: a directive's `%:` as `#`, each run of blanks one space, none at either end."""
    return BLANKS.sub(" ", DIGRAPH.sub(r"\1#", text)).strip()


def digest_of(texts: list[str]) -> str:
    return hashlib.sha256("\n".join(texts).encode("utf-8")).hexdigest()[:DIGEST_LENGTH]


class Line:
    """A logical line: physical lines `first`..`last` (from 1) spliced, comments and literals blanked."""
    __slots__ = ("first", "last", "text", "kept", "kind", "name", "rest", "branch")

    def __init__(self, first: int, last: int, text: str, kept: str) -> None:
        self.first, self.last, self.text = first, last, text
        self.kept = kept  # the same line with its literals KEPT (comments blanked alone): what its digest reads
        self.kind = "code"  # code, empty, open, elif, else, endif, define, undef, directive
        self.name = self.rest = ""
        self.branch: Branch | None = None  # the innermost branch it stands in; a conditional's own lines, the outer


class Branch:
    __slots__ = ("cond", "head", "index", "parent", "outer", "lines")

    def __init__(self, cond: Cond, head: Line, index: int) -> None:
        self.cond, self.head, self.index, self.parent = cond, head, index, cond.parent
        self.outer: Branch | None = None  # the branch of the OUTERMOST governing conditional it stands in, if any
        self.lines: list[Line] = []  # an outermost governed branch's lines, nested ones included


class Cond:
    __slots__ = ("parent", "branches", "names", "defines", "children", "governs", "covered", "rel")

    def __init__(self, parent: Branch | None, rel: str) -> None:
        self.parent, self.rel = parent, rel
        self.branches: list[Branch] = []
        self.names: set[str] = set()  # the names its directives hold
        self.defines: set[str] = set()  # the macros a `#define` or `#undef` directly in one of its branches names
        self.children: list[Cond] = []
        self.governs = self.covered = False


class Unit:
    __slots__ = ("place", "lines", "governed", "digest", "selector", "returns")

    def __init__(self, place: int, lines: list[Line], governed: int, digest: str, selector: str,
                 returns: int = 0) -> None:
        self.place, self.lines, self.governed, self.digest = place, lines, governed, digest
        self.selector = selector  # the directives that select a branch, as its digest reads them; "" for a line
        self.returns = returns  # the first of its lines that returns a value (no reason answers it); 0 for none


class Header:
    def __init__(self, path: str, rel: str | None = None, root: str = "") -> None:
        self.path = path  # as printed
        self.rel = rel if rel is not None else os.path.basename(path)  # its path under its root, `/` between names
        self.root = root
        self.refused = ""  # why the file is not read
        self.raw: list[str] = []
        self.joined = self.blanked = ""
        self.text: Text | None = None
        self.lines: list[Line] = []
        self.conds: list[Cond] = []
        self.line_starts: list[int] = [0]

    def read(self) -> None:
        with open(self.path, "rb") as fh:
            data = fh.read()
        try:
            text = data.decode("utf-8")
        except UnicodeDecodeError as exc:
            self.refused = "not UTF-8 (byte %d): not read -- a compiler may find a conditional in it" % exc.start
            return
        if "\x00" in text:
            self.refused = "holds a NUL character (UTF-16?): not read -- a compiler may find a conditional in it"
            return
        if text.startswith("\ufeff"):
            text = text[1:]
        self.raw = text.replace("\r\n", "\n").replace("\r", "\n").split("\n")
        if self.raw and self.raw[-1] == "":
            self.raw.pop()
        self.joined = "\n".join(self.raw)
        for line in self.raw:
            self.line_starts.append(self.line_starts[-1] + len(line) + 1)
        tx = self.text = Text(self.joined)
        tx.scan()
        if tx.refused:
            self.refused = tx.refused + ": refused whole, not read"
            return
        self.blanked = tx.blanked(keep_literals=False)
        kept = tx.blanked(keep_literals=True)
        self.tripwire()
        if self.refused:
            return
        # the logical lines; a directive goes on behind a block comment that crosses a line end (phase 3: one blank)
        crossing = set()
        for a, b, kind in tx.comments:
            if kind == "/*":
                k = tx.logical.find("\n", a, b)
                while 0 <= k < b:
                    crossing.add(k)
                    k = tx.logical.find("\n", k + 1, b)
        code, kept_lines, ends = self.blanked.split("\n"), kept.split("\n"), []
        at = 0
        for part in code:
            ends.append(at + len(part))  # the logical offset of the line feed that ends it
            at += len(part) + 1
        i = 0
        while i < len(code):
            directive = bool(DIRECTIVE.match(code[i]))
            j = i
            parts, kept_parts = [code[i]], [kept_lines[i]]
            while directive and ends[j] in crossing and j + 1 < len(code):
                j += 1
                parts.append(code[j])
                kept_parts.append(kept_lines[j])
            start = ends[i] - len(code[i])
            last = max(start, ends[j] - 1)
            first_line = self.physical_line(tx.to_physical(start))
            last_line = self.physical_line(tx.to_physical(last)) if ends[j] > start or j > i else first_line
            self.lines.append(Line(first_line, max(first_line, last_line), " ".join(parts), " ".join(kept_parts)))
            i = j + 1
        stack: list[Branch] = []
        for lg in self.lines:
            lg.branch = stack[-1] if stack else None
            if not lg.kept.strip():
                lg.kind = "empty"
                continue
            if not DIRECTIVE.match(lg.text):
                continue
            text = DIGRAPH.sub(r"\1#", lg.text)
            m = COND_OPEN.match(text)
            if m:
                lg.kind = "open"
                cond = Cond(stack[-1] if stack else None, self.rel)
                if cond.parent is not None:
                    cond.parent.cond.children.append(cond)
                self.conds.append(cond)
                cond.branches.append(Branch(cond, lg, 0))
                cond.names |= names(m.group(2))
                stack.append(cond.branches[0])
                continue
            m = COND_ELIF.match(text)
            if m:
                if not stack:
                    self.refused = "line %d: `#%s` with no conditional open: refused whole, not read" % (lg.first,
                                                                                                    m.group(1))
                    return
                lg.kind = "else" if m.group(1) == "else" else "elif"
                cond = stack[-1].cond
                lg.branch = cond.parent
                cond.branches.append(Branch(cond, lg, len(cond.branches)))
                if m.group(1) != "else":
                    cond.names |= names(m.group(2))
                stack[-1] = cond.branches[-1]
                continue
            if COND_CLOSE.match(text):
                if not stack:
                    self.refused = "line %d: `#endif` with no conditional open: refused whole, not read" % lg.first
                    return
                lg.kind = "endif"
                lg.branch = stack.pop().cond.parent
                continue
            m = DEFINE.match(text)
            if m:
                lg.kind, lg.name, lg.rest = m.group(1), m.group(2), m.group(3)
                if lg.branch is not None:
                    lg.branch.cond.defines.add(lg.name)
                continue
            lg.kind = "directive"
        if stack:
            self.refused = ("line %d: a conditional never closed: refused whole, not read" % stack[-1].cond.branches[0]
                            .head.first)

    def physical_line(self, offset: int) -> int:
        return bisect.bisect_right(self.line_starts, offset)

    def tripwire(self) -> None:
        """A physical line that begins with a conditional's directive, read as the inside of a comment or of a
        literal: the reading and a compiler's may part there -- the file is refused, not read."""
        tx = self.text
        spans = sorted([(a, b) for a, b, _k in tx.comments] + tx.literals)
        starts = [a for a, _b in spans]
        for number, line in enumerate(self.raw, 1):
            if not CONDITIONAL_LINE.match(line):
                continue
            at = tx.to_logical(self.line_starts[number - 1] + len(line) - len(line.lstrip(" \t\f\v")))
            k = bisect.bisect_right(starts, at) - 1
            if k >= 0 and spans[k][0] <= at < spans[k][1]:
                self.refused = ("line %d begins with a conditional's directive that this reading takes for the inside "
                                "of a comment or a literal: refused whole, not read" % number)
                return


def replacement(rest: str) -> str:
    """What a `#define` replaces its name with: `rest` less a function-like macro's parameter list."""
    if rest.startswith("("):
        depth = 0
        for k, ch in enumerate(rest):
            depth += (ch == "(") - (ch == ")")
            if depth == 0:
                return rest[k + 1:]
        return ""
    return rest


def derive(headers: list[Header]) -> set[str]:
    """The derived macros, over every header: each macro and each conditional is handled once."""
    base = set(BUILD_MODE_MACROS)
    conds_naming: dict[str, list[Cond]] = {}
    defines_naming: dict[str, list[tuple[str, str]]] = {}
    derived: set[str] = set()
    pending: list[str] = []

    def add(name: str, rel: str) -> None:
        if (name, rel) in NOT_DERIVED:
            return
        if name not in derived:
            derived.add(name)
            pending.append(name)

    def cover(cond: Cond) -> None:  # every `#define` and `#undef` in a deriving conditional, nested ones too
        todo = [cond]
        while todo:
            c = todo.pop()
            if not c.covered:
                c.covered = True
                for name in c.defines:
                    add(name, c.rel)
                todo.extend(c.children)

    for h in headers:
        for cond in h.conds:
            for name in cond.names:
                conds_naming.setdefault(name, []).append(cond)
        for cond in h.conds:
            if cond.names & base:
                cover(cond)
        for lg in h.lines:
            if lg.kind == "define":
                text = replacement(lg.rest)
                named = names(text)
                for name in named:
                    defines_naming.setdefault(name, []).append((lg.name, h.rel))
                if named & base or names_qb_debug(text):
                    add(lg.name, h.rel)
    while pending:
        name = pending.pop()
        for cond in conds_naming.get(name, ()):
            cover(cond)
        for defined, rel in defines_naming.get(name, ()):
            add(defined, rel)
    return derived


def definitions(headers: list[Header], derived: set[str]) -> dict[str, list[str]]:
    """Each derived macro's `#define` and `#undef` lines over every header, as a digest reads them, in the order of the
    headers' paths under their roots, then of the lines."""
    found: dict[str, list[tuple[str, int, str]]] = {}
    for h in headers:
        for lg in h.lines:
            if lg.kind in ("define", "undef") and lg.name in derived:
                found.setdefault(lg.name, []).append((h.rel, lg.first, normal(lg.kept)))
    return {name: [text for _r, _n, text in sorted(lines)] for name, lines in found.items()}


def units_of(h: Header, macros: set[str], defs: dict[str, list[str]] | None = None) -> list[Unit]:
    """The units of a header, in the order of their places."""
    defs = defs or {}

    def uses(named: set[str]) -> list[str]:  # the definitions of the derived macros a unit names
        return [text for name in sorted(named & set(defs)) for text in defs[name]]

    for cond in h.conds:  # in the order they open: an outer one first
        cond.governs = bool(cond.names & macros)
        for branch in cond.branches:
            outer = branch.parent.outer if branch.parent is not None else None
            branch.outer = outer or (branch if cond.governs else None)
            branch.lines = []
    units: list[Unit] = []
    for lg in h.lines:
        outer = lg.branch.outer if lg.branch is not None else None
        if outer is not None:
            outer.lines.append(lg)
        elif (lg.kind == "code" and (names(lg.text) & macros or names_qb_debug(lg.text))) or (
                lg.kind == "directive" and names(lg.text) & macros):
            units.append(Unit(lg.last, [lg], 1, digest_of([h.rel, normal(lg.kept)] + uses(names(lg.text))), ""))
    for cond in h.conds:
        if not cond.governs or cond.branches[0].outer is not cond.branches[0]:
            continue
        selectors: list[str] = []
        for branch in cond.branches:
            selectors.append(normal(branch.head.kept))
            governed = [lg for lg in branch.lines if lg.kind in ("code", "directive", "define", "undef")]
            if governed:
                body = [normal(lg.kept) for lg in branch.lines if lg.kind != "empty"]
                named = set(cond.names)
                for lg in branch.lines:
                    named |= names(lg.text)
                returns = next((lg.first for lg in governed if lg.kind in ("code", "define")
                                and RETURNS.search(lg.text)), 0)
                units.append(Unit(branch.head.last, governed, len(governed),
                                  digest_of([h.rel] + selectors + body + uses(named)),
                                  " / ".join("`%s`" % t for t in selectors), returns))
    return sorted(units, key=lambda u: u.place)


class Finding:
    __slots__ = ("line", "words", "details")

    def __init__(self, line: int, words: str, details: list[str]) -> None:
        self.line, self.words, self.details = line, words, details


def comment_to_write(unit: Unit) -> str:
    return "// abi-lint: allow %s %s" % (unit.digest, PLACEHOLDER)


def placeholder_in(reason: str) -> bool:
    """The placeholder a refusal prints, pasted as a reason, whole or in part."""
    folded = " ".join(reason.casefold().split())
    return "<why" in folded or "these lines>" in folded or PLACEHOLDER[1:-1] in folded


def check(h: Header, units: list[Unit], macros: set[str], pins: dict[str, tuple[int, str]],
          used: set[int]) -> tuple[list[Finding], list[tuple[Unit, str, bool]]]:
    """The findings of a header's units and markers, and its answered units: (unit, reason, pinned in the script).
    `pins`: the script's pins for this file, by digest; `used` receives each pin that answers a unit."""
    tx = h.text
    at_place = {u.place: u for u in units}
    answered: dict[int, Finding | str] = {}  # a unit's place -> its reason, or the finding its annotation is
    findings: list[Finding] = []
    starts = [a for a, _b, _k in tx.comments]
    literal_starts = [a for a, _b in tx.literals]

    def shown(u: Unit) -> list[str]:
        out = []
        for lg in u.lines:
            for n in range(lg.first, lg.last + 1):
                out.append("%6d | %s" % (n, h.raw[n - 1]))
        return out

    def line_of(k: int) -> int:  # the physical line of a logical offset
        return h.physical_line(tx.to_physical(k))

    for m in MARKER.finditer(tx.logical):
        at = m.start()
        n = line_of(at)
        k = bisect.bisect_right(starts, at) - 1
        inside = k >= 0 and tx.comments[k][0] <= at < tx.comments[k][1]
        where = ""
        if not inside:
            q = bisect.bisect_right(literal_starts, at) - 1
            in_literal = q >= 0 and tx.literals[q][0] <= at < tx.literals[q][1]
            where = "in a string literal" if in_literal else "outside every comment"
        elif tx.comments[k][2] == "/*":
            where = "in a block comment"
        elif line_of(max(tx.comments[k][0], tx.comments[k][1] - 1)) != line_of(tx.comments[k][0]):
            where = "in a `//` comment a backslash continues onto the next line"
        elif tx.logical[tx.comments[k][0] + 2:at].strip(" \t\f\v"):
            where = "not at the start of its `//` comment"
        placed = PLACED.match(tx.logical, tx.comments[k][0], tx.comments[k][1]) if not where else None
        verb, rest = (placed.group("verb"), placed.group("rest")) if placed else ("", "")
        if not where and verb == "unfollowed":
            findings.append(Finding(n, "`// abi-lint: unfollowed` no longer exists: every header is read whole, and "
                                       "a line a build mode compiles is answered by `// abi-lint: allow <digest> "
                                       "<reason>` on the line that selects it", []))
            continue
        if not where and verb != "allow":
            findings.append(Finding(n, "`abi-lint: %s` is no annotation: write `// abi-lint: allow <digest> <reason>`"
                                       % verb, []))
            continue
        if not where and n not in at_place:
            where = "on a line that is no unit's place"
        if where:
            findings.append(Finding(n, "`abi-lint:` %s: an annotation stands at the end of the line that selects its "
                                       "lines (a governing conditional's `#if...`, `#elif...` or `#else`), or of the "
                                       "line governed on its own, as the comment every refusal prints" % where, []))
            continue
        unit = at_place[n]
        pinned = PINNED.match(rest)
        if not pinned:
            words = "an annotation with no digest, a form that no longer exists: the digest pins it to its lines"
        elif pinned.group("digest") != unit.digest:
            words = ("what this annotation pinned changed since its reason was written -- the lines, the directives "
                     "that select them, the header's path or a definition of a macro they use: read them again, and "
                     "write the new digest")
        elif not any(ch.isalpha() for ch in pinned.group("reason")):
            words = "an annotation with no reason: write why no declaration is among these lines"
        elif placeholder_in(pinned.group("reason")):
            words = ("the reason is the placeholder the refusal prints, `%s`: write the reason itself" % PLACEHOLDER)
        else:
            answered[n] = pinned.group("reason").strip()
            continue
        finding = Finding(n, words, shown(unit) + ["  write: %s" % comment_to_write(unit)])
        answered[n] = finding
        findings.append(finding)
    annotated: list[tuple[Unit, str, bool]] = []
    for u in units:
        said = answered.get(u.place)
        pin = pins.get(u.digest)
        if u.returns:  # a value a build mode selects: no true sentence about the lines answers it
            if pin is not None:
                used.add(pin[0])
            findings.append(Finding(u.place, "line %d returns a value under %s: what a build mode returns is the "
                                             "build mode under another name, which nothing follows -- no reason "
                                             "answers it: name the value through `qb::debug`, whose every use is "
                                             "read, or move the conditional out of the function" % (
                                                 u.returns, u.selector), shown(u)))
            continue
        if pin is not None:
            used.add(pin[0])
            if said is not None:  # one reason, one place: the pair is refused
                findings.append(Finding(u.place, "this unit is pinned twice, by a comment in the header and by the "
                                                 "script's own table: one reason in one place -- remove the comment",
                                        shown(u)))
            else:
                annotated.append((u, pin[1], True))
        elif isinstance(said, str):
            annotated.append((u, said, False))
        elif said is None:
            if u.selector:
                what = "%d line(s) compiled only where %s selects them" % (u.governed, u.selector)
            else:
                named = ["`%s`" % name for name in sorted(names(u.lines[0].text) & macros)]
                named += ["`debug` (read as `qb::debug`)"] if (u.lines[0].kind == "code"
                                                               and names_qb_debug(u.lines[0].text)) else []
                what = "a line that names %s: it expands, or selects, differently by build mode" % ", ".join(named)
            ending = [line_of(a) for a, b, kind in tx.comments
                      if kind == "//" and line_of(max(a, b - 1)) == u.place]  # a `//` comment ends the place
            if ending and ending[0] < u.place:  # begun above, a backslash continues it onto the place
                how = ("to keep it, remove the `//` comment that a backslash continues from line %d onto line %d, "
                       "then end line %d with: %s" % (ending[0], u.place, ending[0], comment_to_write(u)))
            else:
                how = ("to keep it, replace the `//` comment that ends line %d with: %s" if ending
                       else "to keep it, end line %d with: %s") % (u.place, comment_to_write(u))
            findings.append(Finding(u.place, what + "; no reason is pinned to it", shown(u) + ["  " + how]))
    return sorted(findings, key=lambda f: f.line), annotated


def excluded(rel: str) -> bool:
    """Whether a path under a root goes through a directory the scan leaves out."""
    return any(part in EXCLUDED_NAMES for part in rel.split("/")[:-1])


def collect(root: str, seen: set[str], into: list[tuple[str, str, str]]) -> None:
    """The headers under a directory root: (the path printed, the path under the root, the real path). A directory is
    named under the root by its REAL path when that lies under the root's real path, else by the path that reaches it;
    each real directory is read once, under the first name the exclusion lets through; one that cannot be listed is an
    error."""
    real_root = os.path.realpath(root)

    def visit(path: str, rel_dir: str) -> None:
        real = os.path.realpath(path)
        if real == real_root or real.startswith(real_root.rstrip(os.sep) + os.sep):
            rel_dir = os.path.relpath(real, real_root).replace(os.sep, "/")
            rel_dir = "" if rel_dir == "." else rel_dir
        if excluded(rel_dir + "/"):
            return
        if real in seen:
            return
        seen.add(real)
        try:
            entries = sorted(os.scandir(path), key=lambda e: e.name)
        except OSError as exc:
            raise Unreadable("cannot list the directory %s: %s" % (path, exc.strerror or exc))
        for e in entries:
            child = os.path.join(path, e.name)
            child_rel = (rel_dir + "/" + e.name) if rel_dir else e.name
            try:
                is_dir = e.is_dir()
                is_file = not is_dir and e.is_file()
            except OSError:
                is_dir = is_file = False
            if is_dir:
                visit(child, child_rel)
            elif is_file and e.name.endswith(HEADER_SUFFIXES):
                into.append((child, child_rel, os.path.realpath(child)))
            elif not is_dir and not is_file and e.name.endswith(HEADER_SUFFIXES):
                raise Unreadable("cannot read %s: a link to nothing, or no file" % child)

    visit(root, "")


def main(argv: list[str]) -> int:
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="backslashreplace")
    args = argv[1:]
    if any(a in ("-h", "--help") for a in args):
        print("usage: check-abi-macro-split.py [--units-to FILE] [path ...]   (the headers under each path; `src` by "
              "default)")
        return 0
    units_to = None
    if args[:1] == ["--units-to"]:
        if len(args) < 2 or not args[1]:
            print("usage: check-abi-macro-split.py [--units-to FILE] [path ...]", file=sys.stderr)
            return 2
        units_to, args = args[1], args[2:]
    if any(a.startswith("-") or not a for a in args):
        print("usage: check-abi-macro-split.py [--units-to FILE] [path ...]   (no other option but -h)",
              file=sys.stderr)
        return 2
    roots = args or ["src"]
    found: list[tuple[str, str, str, int]] = []  # (the path printed, the path under its root, the real path, root)
    seen: set[str] = set()
    for r, root in enumerate(roots):
        if os.path.isfile(root):
            found.append((root, os.path.basename(root), os.path.realpath(root), r))
            continue
        if not os.path.isdir(root):
            print("check-abi-macro-split: no such path: %s" % root, file=sys.stderr)
            return 2
        into: list[tuple[str, str, str]] = []
        try:
            collect(root, seen, into)
        except Unreadable as exc:
            print("check-abi-macro-split: %s" % exc, file=sys.stderr)
            return 2
        found += [(path, rel, real, r) for path, rel, real in into]
    found.sort(key=lambda f: (f[3], f[1]))  # the roots in their order, each one's headers in their paths' order
    headers: list[Header] = []
    read: set[str] = set()
    per_root = [0] * len(roots)
    for path, rel, real, r in found:
        if real in read:  # one file, read once: under the first root and the first name that reach it
            continue
        read.add(real)
        h = Header(os.path.join(roots[r], rel) if not os.path.isfile(roots[r]) else path, rel, roots[r])
        try:
            h.read()
        except OSError as exc:
            print("check-abi-macro-split: cannot read %s: %s" % (h.path, exc.strerror or exc), file=sys.stderr)
            return 2
        headers.append(h)
        per_root[r] += 1
    if not headers:
        print("check-abi-macro-split: no headers found under %s" % ", ".join(roots), file=sys.stderr)
        return 2
    readable = [h for h in headers if not h.refused]
    derived = derive(readable)
    macros = set(BUILD_MODE_MACROS) | derived
    defs = definitions(readable, derived)
    total = pinned_units = pinned_lines = script_units = 0
    used: set[int] = set()
    listed: list[tuple[str, str, str, int, str]] = []
    for h in headers:
        if h.refused:
            total += 1
            print("%s: error: %s" % (h.path, h.refused))
            continue
        mine = {}  # the script's pins for this file: its path under a directory root equal to the pin's
        for i, (pin_path, pin_digest, reason) in enumerate(PINNED_IN_SCRIPT):
            if h.rel == pin_path and os.path.isdir(h.root):
                mine[pin_digest] = (i, reason)
        findings, annotated = check(h, units_of(h, macros, defs), macros, mine, used)
        for f in findings:
            total += 1
            print("%s:%d: error: %s" % (h.path, f.line, f.words))
            for d in f.details:
                print("    %s" % d)
        for u, reason, in_script in annotated:
            pinned_units += 1
            script_units += in_script
            pinned_lines += u.governed
            listed.append((h.root, h.rel, u.digest, u.governed, reason))
            print("%s:%d: note: pinned%s %s, %d governed line(s) (%d-%d)%s: %s" % (
                h.path, u.place, " in the script" if in_script else "", u.digest, u.governed, u.lines[0].first,
                u.lines[-1].last, " under %s" % u.selector if u.selector else "", reason))
    # a pin of the script's table that answers no unit, where the directory of the file it names is under a directory
    # root scanned, is stale: a finding, never kept
    for i, (pin_path, pin_digest, _reason) in enumerate(PINNED_IN_SCRIPT):
        met = [r for r in roots if os.path.isdir(r) and os.path.isdir(os.path.join(r, os.path.dirname(pin_path)))]
        if met and i not in used:
            total += 1
            print("%s: error: the script pins a unit of %s (digest %s) that the file no longer holds under %s: a "
                  "stale pin never stays -- remove it, or pin the unit as it is now" % (
                      os.path.basename(__file__), pin_path, pin_digest, ", ".join(met)))
    if units_to is not None:
        with open(units_to, "w", encoding="utf-8", newline="\n") as fh:
            for root, rel, digest, governed, reason in listed:
                fh.write("%s\t%s\t%s\t%d\t%s\n" % (root, rel, digest, governed, " ".join(reason.split())))
    scanned = "%d header(s) scanned (%s)" % (len(headers), ", ".join(
        "%s: %d" % (root, count) for root, count in zip(roots, per_root)))
    counted = "%d unit(s) pinned (%d in the script), %d governed line(s); %d derived macro(s)%s" % (
        pinned_units, script_units, pinned_lines, len(derived), (": " + ", ".join(sorted(derived))) if derived else "")
    if total:
        print()
        print("A line a build mode alone compiles is refused: no text can tell a function's body from a class's,")
        print("so whether it changes a layout is a human's decision. Move it out of the conditional, or end the line")
        print("named with the comment printed under it, its reason written: the digest pins the lines, the directives")
        print("that select them, the header's path and the definitions of the macros they use -- not the lines")
        print("around them, which the reader of every later change reads again.")
        print("check-abi-macro-split: %d finding(s) in %s; %s." % (total, scanned, counted))
        return 1
    print("check-abi-macro-split: OK -- %s; %s." % (scanned, counted))
    return 0


if __name__ == "__main__":
    try:
        code = main(sys.argv)
        sys.stdout.flush()  # an output its reader closed fails here, small or large: exit 2 below
    except SystemExit:
        raise
    except BaseException:  # an internal error, or an output its reader closed, is never a finding: 2, never 1
        try:
            traceback.print_exc()
            # what stdout still holds would be flushed at exit, fail, and make the status 120: it goes nowhere
            os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())
        except BaseException:
            pass
        code = 2
    sys.exit(code)
