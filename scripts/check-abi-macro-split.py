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
script reads no C++ beyond comments, literals and directives. Every line a build-mode conditional compiles is refused,
unless the line that selects it says why no declaration is among those lines: a human's reason, PINNED to the lines by
a digest that changes when a line or the condition changes. What a header instantiates is laid out by the compiler,
and the compiled layout check (a record-layout dump of the headers in each build mode, compared record by record)
measures it; what no layout shows -- a template nothing instantiates, a virtual function, an enumerator's value --
rests on the pinned reason.

WHAT IT REFUSES
---------------
A conditional GOVERNS when one of its directives (`#if`, `#ifdef`, `#ifndef`, `#elif`, `#elifdef`, `#elifndef`)
names a build-mode macro (below) or a derived one -- the directive read whole: its continuation lines spliced, its
comments blanked; a name behind `::`, `.` or `->` is a member's, no macro. Every branch of a governing conditional is
governed, `#else` too, and everything nested in it.

  * A GOVERNED LINE is any line of a governed branch that holds something once comments are blanked, the
    conditionals' own directives aside: `#define`, `#undef`, `#include`, `#pragma`, `#error` and `#line` too. A macro
    whose definition a build mode selects reaches every consumer that expands it, whether a scanned header does or not.
  * A macro is DERIVED when a `#define` or an `#undef` of it stands in a governed branch, or when its replacement
    names a build-mode macro, a derived one or `qb::debug` (over every header scanned, to a fixpoint); a conditional
    on a derived macro governs. `__OPTIMIZE_SIZE__` derives nothing (see the macros); a line under it is governed
    like any other.
  * Outside every governed branch, a line -- code, or a directive other than a conditional's, `#define` and `#undef`
    -- that names a derived macro, a build-mode macro or `qb::debug` is governed on its own: what it names expands,
    or selects, differently by build mode. A `#define` whose replacement names one derives, and is no finding.
  * `qb::debug` -- qb/io.h's constant, `true` where NDEBUG is not defined -- is named by the word `debug`: bare, its
    natural spelling inside `namespace qb`, or behind `qb::` (`::qb::`, blanks between); not behind `.` or `->` (a
    member's), nor behind the `::` of another name. Another thing DECLARED `debug` reads the same: rename it.

A UNIT is the governed lines of one branch of an OUTERMOST governing conditional (nested conditionals included), or one
line governed on its own. A unit is refused unless it is annotated. A file that is not UTF-8 (a byte order mark aside),
or that holds a NUL character, is refused whole: it is not read -- a compiler may find a conditional in it -- and no
annotation answers it: it is converted, not answered.

HOW TO ANSWER A REFUSAL
-----------------------
Move the lines out of the conditional, or keep them and say why: every refusal prints the comment to write, as in

    #ifndef NDEBUG // abi-lint: allow 0f3a9c21d4b7 statements of a function's body: no declaration among them
        assert(state_ok());
    #endif

The comment ends the LAST physical line of the branch's own directive (`#if...`, `#elif...`, `#else`), or the line
governed on its own (its last physical line, when a backslash continues it). The digest is the first 12 hex digits of
the SHA-256 of the unit's lines -- comments blanked, each run of blanks one space, leading and trailing blanks dropped,
the lines joined by line feeds -- and, for a branch, of the directives that select it (the conditional's opening
directive and each sibling up to the branch's own, read the same way), so that a changed line, an added or removed
line or a changed condition changes it, and a comment or a reformatting inside a line does not. The reason is words:
at least one letter, of any script. Each of these is an error: a unit with no annotation; an annotation whose digest is
not its unit's (its lines changed since the reason was written: read them again, the new comment is printed); one with
no reason; one on a line that is no unit's place; `abi-lint:` anywhere else -- in a string literal, in a block comment,
in a `//` comment a backslash continues, or not at a `//` comment's start; the form with no digest, `// abi-lint:
allow <reason>`, and `// abi-lint: unfollowed`, which no longer exist. Every run lists each annotated unit, with its
reason, and its totals.

A file that cannot carry the comment -- src/qb/ev/ev.h, libev's C header, held byte-identical with another repository
-- has its units pinned in this script's own table, PINNED_IN_SCRIPT (its path under the root scanned, the digest, the
reason), listed at every run. A pin that answers no unit where its file is scanned is an error, and so is a unit
pinned both there and by a comment. A header the repository can edit never uses the table.

THE BUILD-MODE MACROS
---------------------
Each with where it comes from, RUN on the host that wrote this list (Apple clang 21, GCC 16.2, CMake 4.5.1) or READ in
the source named:
  NDEBUG                 CMake's Release, RelWithDebInfo and MinSizeRel flags (`-DNDEBUG`): RUN.
  _DEBUG                 MSVC's /MDd and /MTd, the runtime library CMake's Debug selects: READ (Microsoft's
                         documentation of /MD, /MT; CMake's Modules/Platform/Windows-MSVC.cmake).
  DEBUG                  defined by no compiler and by no CMake default (RUN); a project's own debug flags may.
  __OPTIMIZE__           GCC and Clang from -O1 on: RUN.
  __NO_INLINE__          GCC and Clang at -O0: RUN.
  __OPTIMIZE_SIZE__      GCC and Clang at -Os, MinSizeRel's: RUN. It derives nothing: libev's fallback in
                         src/qb/ev/ev.h derives EV_FEATURES from it, and of what that changes a header reads no more
                         than the two bits named last.
  __SSP_STRONG__         -fstack-protector-strong, in qb's own Debug flags (cmake/qbCompiler.cmake): RUN.
  _GLIBCXX_ASSERTIONS    libstdc++ (GCC 16) where __OPTIMIZE__ is not defined: RUN.
  __FAST_MATH__          -ffast-math, which QB_ENABLE_FAST_MATH adds to Release (cmake/qbCompiler.cmake): RUN.
  __MSVC_RUNTIME_CHECKS  any /RTC option; CMake's and qb's Debug flags for MSVC hold /RTC1: READ (Microsoft's
                         documentation of /RTC; CMake's module; cmake/qbCompiler.cmake).
  _ITERATOR_DEBUG_LEVEL  MSVC's library: 2 by default in Debug, 0 in Release: READ (Microsoft's documentation).
  EV_FEATURE_CODE        libev's two bits of EV_FEATURES that -Os and -O2 set differently (src/qb/ev/ev.h): READ,
  EV_FEATURE_DATA        and held by name.
Not in the list, not verified: MSVC's `_CONTAINER_DEBUG_LEVEL`, and what clang-cl defines under /RTC1. A sanitizer's
macros are out of scope: a sanitizer build is one whole build, with no consumer's CMAKE_BUILD_TYPE of its own.

READING A FILE
--------------
The headers under each path given (`src` by default) whose name ends in `.h`, `.hh`, `.hpp`, `.hxx`, `.tpp`, `.ipp`
or `.inl`, outside any `vendor`, `modules`, `build`, `tests` or `third_party` directory; a file given is read whatever
its name. A directory reached through a symbolic link is read, once (a link back to one already read is not walked
again). UTF-8, its byte order mark dropped. A line ends at a line feed (a carriage return, alone or before one, is
one) -- never at a form feed, a vertical tab, U+2028 or another character a compiler takes for a blank. A directive
written `%:` is a directive; a trigraph is read as written (C++17 removed them: `??=ifndef` is no directive here).

LIMITS
------
  * a macro defined outside the scanned paths -- a compiler's or a library's not in the list, a project's passed by
    `-D` -- is no build-mode macro here, and neither is one that a file included under a conditional defines (the
    `#include` line itself is a governed line, the included file is read as any other). The known instance is the
    library's own `assert`: it expands differently under NDEBUG and is not seen; what it can change is a function's
    body;
  * a name made by `##` (`#define QB_CAT(a, b) a##b`, then `#if QB_CAT(ND, EBUG)`) is not seen;
  * a constant or an alias initialised from a build-mode fact: the line that initialises it is refused, its later
    uses are not followed (`inline constexpr bool checked = qb::debug;`, then `checked` elsewhere);
  * libev's bits read under another name than the two above (`#if (EV_FEATURES) & 2`) are not seen, wherever
    EV_FEATURES is defined: since __OPTIMIZE_SIZE__ derives nothing, EV_FEATURES is no derived macro -- its fallback's
    `#define` lines are units of their own;
  * a file the scan excludes, or that is no header, is not read: enumerators an unconditional `#include` brings into
    an enumeration from such a file are not seen;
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

BUILD_MODE_MACROS = ("NDEBUG", "_DEBUG", "DEBUG", "__OPTIMIZE__", "__NO_INLINE__", "__OPTIMIZE_SIZE__",
                     "__SSP_STRONG__", "_GLIBCXX_ASSERTIONS", "__FAST_MATH__", "__MSVC_RUNTIME_CHECKS",
                     "_ITERATOR_DEBUG_LEVEL", "EV_FEATURE_CODE", "EV_FEATURE_DATA")
GOVERNS_ONLY = ("__OPTIMIZE_SIZE__",)  # a conditional on it governs; a macro defined under it alone is not derived
HEADER_SUFFIXES = (".h", ".hh", ".hpp", ".hxx", ".tpp", ".ipp", ".inl")
EXCLUDED_PARTS = ("/vendor/", "/modules/", "/build/", "/tests/", "/third_party/")
DIGEST_LENGTH = 12
# Units of a file that cannot carry an annotation, each answered here: (the file's path under the root it is scanned
# from, the unit's digest, the reason). src/qb/ev/ev.h alone: libev's header, held byte-identical with another
# repository, and a C header -- no qb comment belongs in it. A header the repository can edit never uses this table.
PINNED_IN_SCRIPT = (
    ("qb/ev/ev.h", "349dbaba3da7", "libev's fallback: -Os against -O2 changes EV_FEATURES' CODE and DATA bits alone, "
                             "build-mode macros by name; nothing is derived from __OPTIMIZE_SIZE__"),
    ("qb/ev/ev.h", "dfa5efc7da3e", "libev's fallback: -Os against -O2 changes EV_FEATURES' CODE and DATA bits alone, "
                             "build-mode macros by name; nothing is derived from __OPTIMIZE_SIZE__"),
)

DIRECTIVE = re.compile(r"[ \t\f\v]*(?:#|%:)")
DIGRAPH = re.compile(r"^([ \t\f\v]*)%:")
COND_OPEN = re.compile(r"\s*#\s*(if|ifdef|ifndef)\b(.*)", re.S)
COND_ELIF = re.compile(r"\s*#\s*(elif|elifdef|elifndef|else)\b(.*)", re.S)
COND_CLOSE = re.compile(r"\s*#\s*endif\b")
DEFINE = re.compile(r"\s*#\s*(define|undef)\s+([A-Za-z_]\w*)(.*)", re.S)
WORD = re.compile(r"[A-Za-z_]\w*")
MEMBER = re.compile(r"(?:::|\.|->)\s*[A-Za-z_]\w*")  # a name behind `::`, `.` or `->`: a member's, no macro
DEBUG_WORD = re.compile(r"(?<![\w$])debug(?![\w$])")
QB_LEFT = re.compile(r"(?<![\w$])qb\s*$")  # what stands left of the `::` before `debug`: `qb`, `::qb` or `x::qb`
BLANKS = re.compile(r"\s+")
MARKER = re.compile(r"abi-lint\s*:")
PLACED = re.compile(r"//[ \t]*abi-lint[ \t]*:[ \t]*(?P<verb>[A-Za-z_]*)(?P<rest>.*)", re.S)
PINNED = re.compile(r"[ \t]+(?P<digest>[0-9a-f]{%d})(?![0-9A-Za-z_])(?P<reason>.*)" % DIGEST_LENGTH, re.S)
NOT_A_NEWLINE = re.compile(r"[^\n]")
COMMENT_OR_LITERAL = re.compile(r"[/\"']")
RAW_STRING = re.compile(r'"([^()\\\s]{0,16})\(')
RAW_PREFIX = re.compile(r"(?:^|[^\w])(?:u8|u|U|L)?R$")


def blank(text: str, open_lines: set[int], comments: list[tuple[int, int]]) -> str:
    """`text` with its comments and the contents of its literals made blanks, every line feed kept; into `open_lines`
    the lines (from 0) that end inside a block comment, into `comments` where each comment is: (start, end)."""
    out: list[str] = []
    i, n = 0, len(text)
    line = counted = 0
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if c == "/" and nxt == "/":
            j = text.find("\n", i)
            j = n if j < 0 else j
            while j < n and text[i:j].rstrip(" \t").endswith("\\"):  # a backslash continues it, blanks behind it too
                k = text.find("\n", j + 1)
                j = n if k < 0 else k
            comments.append((i, j))
            out.append(NOT_A_NEWLINE.sub(" ", text[i:j]))
            i = j
        elif c == "/" and nxt == "*":
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            line += text.count("\n", counted, i)
            counted = i
            open_lines.update(range(line, line + text.count("\n", i, j)))
            comments.append((i, j))
            out.append(NOT_A_NEWLINE.sub(" ", text[i:j]))
            i = j
        elif c == '"':
            raw = RAW_STRING.match(text, i) if RAW_PREFIX.search(text[max(0, i - 4):i]) else None
            if raw:
                end = text.find(")" + raw.group(1) + '"', raw.end())
                end = n if end < 0 else end + len(raw.group(1)) + 2
                out.append('"' + NOT_A_NEWLINE.sub(" ", text[i + 1:end - 1]) + '"')
                i = end
                continue
            j = i + 1
            while j < n and text[j] not in '"\n':
                j += 2 if text[j] == "\\" else 1
            j = min(j, n)
            closed = j < n and text[j] == '"'
            out.append('"' + NOT_A_NEWLINE.sub(" ", text[i + 1:j]) + ('"' if closed else ""))
            i = j + 1 if closed else j
        elif c == "'":
            k = i
            while k > 0 and (text[k - 1].isalnum() or text[k - 1] in "_'."):
                k -= 1
            if k < i and text[k].isdigit():  # a digit separator: 1'000
                out.append(" ")
                i += 1
                continue
            j = i + 1
            while j < n and text[j] not in "'\n":
                j += 2 if text[j] == "\\" else 1
            j = min(j, n)
            closed = j < n and text[j] == "'"
            out.append("'" + NOT_A_NEWLINE.sub(" ", text[i + 1:j]) + ("'" if closed else ""))
            i = j + 1 if closed else j
        else:
            m = COMMENT_OR_LITERAL.search(text, i + 1)
            j = m.start() if m else n
            out.append(text[i:j])
            i = j
    return "".join(out)


def names(text: str) -> set[str]:
    """The names `text` holds, a member's aside."""
    return set(WORD.findall(MEMBER.sub(" ", text)))


def normal(text: str) -> str:
    """A line as its digest reads it: a directive's `%:` as `#`, each run of blanks one space, none at either end."""
    return BLANKS.sub(" ", DIGRAPH.sub(r"\1#", text)).strip()


def digest_of(texts: list[str]) -> str:
    return hashlib.sha256("\n".join(texts).encode("utf-8")).hexdigest()[:DIGEST_LENGTH]


class Line:
    """A logical line: physical lines `first`..`last` (from 1) spliced, comments and literals blanked."""
    __slots__ = ("first", "last", "text", "kept", "kind", "name", "rest", "branch")

    def __init__(self, first: int, last: int, text: str) -> None:
        self.first, self.last, self.text = first, last, text
        self.kept = text  # the same line with its literals KEPT (comments blanked alone): what its digest reads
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
    __slots__ = ("parent", "branches", "names", "defines", "children", "governs", "covered")

    def __init__(self, parent: Branch | None) -> None:
        self.parent = parent
        self.branches: list[Branch] = []
        self.names: set[str] = set()  # the names its directives hold
        self.defines: set[str] = set()  # the macros a `#define` or `#undef` directly in one of its branches names
        self.children: list[Cond] = []
        self.governs = self.covered = False


class Unit:
    __slots__ = ("place", "lines", "governed", "digest", "selector")

    def __init__(self, place: int, lines: list[Line], governed: int, digest: str, selector: str) -> None:
        self.place, self.lines, self.governed, self.digest = place, lines, governed, digest
        self.selector = selector  # the directives that select a branch, as its digest reads them; "" for a line


class Header:
    def __init__(self, path: str) -> None:
        self.path = path
        self.refused = ""  # why the file is not read
        self.raw: list[str] = []
        self.joined = self.blanked = ""
        self.starts: list[int] = [0]
        self.comments: list[tuple[int, int]] = []
        self.lines: list[Line] = []
        self.conds: list[Cond] = []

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
            self.starts.append(self.starts[-1] + len(line) + 1)
        opened: set[int] = set()
        self.blanked = blank(self.joined, opened, self.comments)
        code = self.blanked.split("\n")
        kept = list(self.joined)  # comments blanked, literals kept: a changed string changes a digest
        for a, b in self.comments:
            for k in range(a, b):
                if kept[k] != "\n":
                    kept[k] = " "
        kept_lines = "".join(kept).split("\n")
        # translation phase 2: a backslash that ends a line splices the next to it; and for a directive phase 3: a block
        # comment across lines is one blank, the directive goes on behind it
        i = 0
        while i < len(code):
            directive = bool(DIRECTIVE.match(code[i]))
            j, parts, kept_parts = i, [], []
            while True:
                line = code[j].rstrip(" \t")
                continued = line.endswith("\\")
                parts.append(line[:-1] if continued else code[j] + (" " if directive and j in opened else ""))
                line = kept_lines[j].rstrip(" \t")
                kept_parts.append(line[:-1] if continued
                                  else kept_lines[j] + (" " if directive and j in opened else ""))
                if j + 1 < len(code) and (continued or (directive and j in opened)):
                    j += 1
                    continue
                break
            self.lines.append(Line(i + 1, j + 1, "".join(parts)))
            self.lines[-1].kept = "".join(kept_parts)
            i = j + 1
        stack: list[Branch] = []
        for lg in self.lines:
            lg.branch = stack[-1] if stack else None
            if not lg.text.strip():
                lg.kind = "empty"
                continue
            if not DIRECTIVE.match(lg.text):
                continue
            text = DIGRAPH.sub(r"\1#", lg.text)
            m = COND_OPEN.match(text)
            if m:
                lg.kind = "open"
                cond = Cond(stack[-1] if stack else None)
                if cond.parent is not None:
                    cond.parent.cond.children.append(cond)
                self.conds.append(cond)
                cond.branches.append(Branch(cond, lg, 0))
                cond.names |= names(m.group(2))
                stack.append(cond.branches[0])
                continue
            m = COND_ELIF.match(text)
            if m and stack:
                lg.kind = "else" if m.group(1) == "else" else "elif"
                cond = stack[-1].cond
                lg.branch = cond.parent
                cond.branches.append(Branch(cond, lg, len(cond.branches)))
                if m.group(1) != "else":
                    cond.names |= names(m.group(2))
                stack[-1] = cond.branches[-1]
                continue
            if COND_CLOSE.match(text) and stack:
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

    def line_of(self, offset: int) -> int:
        return bisect.bisect_right(self.starts, offset)


def names_qb_debug(text: str) -> bool:
    """Whether `text` names `qb::debug`: the word `debug` -- bare, the natural spelling inside `namespace qb`, or
    behind `qb::` -- that is neither a member's (behind `.` or `->`) nor another name's (behind its `::`)."""
    for m in DEBUG_WORD.finditer(text):
        left = text[:m.start()].rstrip()
        if left.endswith((".", "->")):
            continue
        if left.endswith("::") and not QB_LEFT.search(left[:-2]):
            continue
        return True
    return False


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
    base = set(BUILD_MODE_MACROS) - set(GOVERNS_ONLY)
    conds_naming: dict[str, list[Cond]] = {}
    defines_naming: dict[str, list[str]] = {}
    derived: set[str] = set()
    pending: list[str] = []

    def add(name: str) -> None:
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
                    add(name)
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
                named = names(replacement(lg.rest))
                for name in named:
                    defines_naming.setdefault(name, []).append(lg.name)
                if named & base or names_qb_debug(replacement(lg.rest)):
                    add(lg.name)
    while pending:
        name = pending.pop()
        for cond in conds_naming.get(name, ()):
            cover(cond)
        for defined in defines_naming.get(name, ()):
            add(defined)
    return derived


def units_of(h: Header, macros: set[str]) -> list[Unit]:
    """The units of a header, in the order of their places."""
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
        elif lg.kind in ("code", "directive") and (names(lg.text) & macros or names_qb_debug(lg.text)):
            units.append(Unit(lg.last, [lg], 1, digest_of([normal(lg.kept)]), ""))
    for cond in h.conds:
        if not cond.governs or cond.branches[0].outer is not cond.branches[0]:
            continue
        selectors: list[str] = []
        for branch in cond.branches:
            selectors.append(normal(branch.head.kept))
            governed = sum(1 for lg in branch.lines if lg.kind in ("code", "directive", "define", "undef"))
            if governed:
                body = [normal(lg.kept) for lg in branch.lines if lg.kind != "empty"]
                units.append(Unit(branch.head.last, branch.lines, governed, digest_of(selectors + body),
                                  " / ".join("`%s`" % t for t in selectors)))
    return sorted(units, key=lambda u: u.place)


class Finding:
    __slots__ = ("line", "words", "details")

    def __init__(self, line: int, words: str, details: list[str]) -> None:
        self.line, self.words, self.details = line, words, details


def comment_to_write(unit: Unit) -> str:
    return "// abi-lint: allow %s <why no declaration is among these lines>" % unit.digest


def check(h: Header, units: list[Unit], macros: set[str], pins: dict[str, tuple[int, str]],
          used: set[int]) -> tuple[list[Finding], list[tuple[Unit, str, bool]]]:
    """The findings of a header's units and markers, and its answered units: (unit, reason, pinned in the script).
    `pins`: the script's pins for this file, by digest; `used` receives each pin that answers a unit."""
    at_place = {u.place: u for u in units}
    answered: dict[int, Finding | str] = {}  # a unit's place -> its reason, or the finding its annotation is
    findings: list[Finding] = []
    starts = [a for a, _b in h.comments]

    def shown(u: Unit) -> list[str]:
        out = []
        for lg in u.lines:
            for n in range(lg.first, lg.last + 1):
                out.append("%6d | %s" % (n, h.raw[n - 1]))
        return out

    for m in MARKER.finditer(h.joined):
        at = m.start()
        n = h.line_of(at)
        k = bisect.bisect_right(starts, at) - 1
        inside = k >= 0 and h.comments[k][0] <= at < h.comments[k][1]
        where = ""
        if not inside:
            where = "in a string literal" if h.blanked[at] != h.joined[at] else "outside every comment"
        elif h.joined.startswith("/*", h.comments[k][0]):
            where = "in a block comment"
        elif h.comments[k][1] > h.starts[n] - 1:
            where = "in a `//` comment a backslash continues onto the next line"
        elif h.joined[h.comments[k][0] + 2:at].strip(" \t"):
            where = "not at the start of its `//` comment"
        placed = PLACED.match(h.joined, h.comments[k][0], h.comments[k][1]) if not where else None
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
            words = ("the lines this annotation pinned changed since its reason was written: read them again, and "
                     "write the new digest")
        elif not any(ch.isalpha() for ch in pinned.group("reason")):
            words = "an annotation with no reason: write why no declaration is among these lines"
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
                named += ["`qb::debug`"] if names_qb_debug(u.lines[0].text) else []
                what = "a line that names %s: it expands, or selects, differently by build mode" % ", ".join(named)
            findings.append(Finding(u.place, what + "; no reason is pinned to it",
                                    shown(u) + ["  to keep it, end line %d with: %s" % (u.place, comment_to_write(u))]))
    return sorted(findings, key=lambda f: f.line), annotated


def main(argv: list[str]) -> int:
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="backslashreplace")
    args = argv[1:]
    if any(a in ("-h", "--help") for a in args):
        print("usage: check-abi-macro-split.py [path ...]   (the headers under each path; `src` by default)")
        return 0
    if any(a.startswith("-") for a in args):
        print("usage: check-abi-macro-split.py [path ...]   (no option but -h)", file=sys.stderr)
        return 2
    roots = args or ["src"]
    files: list[str] = []
    keys: dict[str, list[str]] = {}  # a header's path -> its paths under the roots it is scanned from
    for root in roots:
        if os.path.isfile(root):
            files.append(root)
            keys.setdefault(root, []).append(root.replace(os.sep, "/"))
            continue
        if not os.path.isdir(root):
            print("check-abi-macro-split: no such path: %s" % root, file=sys.stderr)
            return 2
        walked: set[str] = set()  # each directory read once, through whatever link reaches it first: no loop
        for dirpath, dirnames, filenames in os.walk(root, followlinks=True):
            if os.path.realpath(dirpath) in walked:
                dirnames[:] = []
                continue
            walked.add(os.path.realpath(dirpath))
            for name in filenames:
                if not name.endswith(HEADER_SUFFIXES):
                    continue
                path = os.path.join(dirpath, name)
                probe = "/" + path.replace(os.sep, "/").lstrip("./") + "/"
                if not any(part in probe for part in EXCLUDED_PARTS):
                    files.append(path)
                    keys.setdefault(path, []).append(os.path.relpath(path, root).replace(os.sep, "/"))
    if not files:
        print("check-abi-macro-split: no headers found under %s" % ", ".join(roots), file=sys.stderr)
        return 2
    headers = []
    for path in sorted(set(files)):
        h = Header(path)
        try:
            h.read()
        except OSError as exc:
            print("check-abi-macro-split: cannot read %s: %s" % (path, exc), file=sys.stderr)
            return 2
        headers.append(h)
    derived = derive([h for h in headers if not h.refused])
    macros = set(BUILD_MODE_MACROS) | derived
    total = pinned_units = pinned_lines = script_units = 0
    used: set[int] = set()
    for h in headers:
        if h.refused:
            total += 1
            print("%s: error: %s" % (h.path, h.refused))
            continue
        mine = {}  # the script's pins for this file: a path under a root equal to the pin's, or a file given
        for i, (pin_path, pin_digest, reason) in enumerate(PINNED_IN_SCRIPT):
            if any(key == pin_path or (key.endswith("/" + pin_path) and os.path.isfile(key)) for key in keys[h.path]):
                mine[pin_digest] = (i, reason)
        findings, annotated = check(h, units_of(h, macros), macros, mine, used)
        for f in findings:
            total += 1
            print("%s:%d: error: %s" % (h.path, f.line, f.words))
            for d in f.details:
                print("    %s" % d)
        for u, reason, in_script in annotated:
            pinned_units += 1
            script_units += in_script
            pinned_lines += u.governed
            print("%s:%d: note: pinned%s, %d governed line(s) (%d-%d)%s: %s" % (
                h.path, u.place, " in the script" if in_script else "", u.governed, u.lines[0].first,
                u.lines[-1].last, " under %s" % u.selector if u.selector else "", reason))
    # a pin of the script's table that answers no unit, where the file it names is scanned (its directory under a root
    # given, or the file given itself), is stale: a finding, never kept
    for i, (pin_path, pin_digest, _reason) in enumerate(PINNED_IN_SCRIPT):
        met = [r for r in roots if (os.path.isdir(r) and os.path.isdir(os.path.join(r, os.path.dirname(pin_path))))
               or (os.path.isfile(r) and r.replace(os.sep, "/").endswith("/" + pin_path))]
        if met and i not in used:
            total += 1
            print("%s: error: the script pins a unit of %s (digest %s) that the file no longer holds under %s: a "
                  "stale pin never stays -- remove it, or pin the unit as it is now" % (
                      os.path.basename(__file__), pin_path, pin_digest, ", ".join(met)))
    counted = "%d unit(s) pinned (%d in the script), %d governed line(s); %d derived macro(s)%s" % (
        pinned_units, script_units, pinned_lines, len(derived), (": " + ", ".join(sorted(derived))) if derived else "")
    if total:
        print()
        print("A line a build mode alone compiles is refused: no text can tell a function's body from a class's,")
        print("so whether it changes a layout is a human's decision. Move it out of the conditional, or end the line")
        print("named with the comment printed under it: a reason pinned to the lines by their digest, which a change")
        print("of a line or of the condition makes stale.")
        print("check-abi-macro-split: %d finding(s) in %d header(s); %s." % (total, len(headers), counted))
        return 1
    print("check-abi-macro-split: OK -- %d header(s) scanned; %s." % (len(headers), counted))
    return 0


if __name__ == "__main__":
    try:
        code = main(sys.argv)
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
