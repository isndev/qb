#!/usr/bin/env python3
"""check-abi-macro-split.py -- refuse every line a build mode alone compiles, unless a reason pinned to it keeps it.

WHY THIS EXISTS
---------------
A consumer's NDEBUG comes from its own CMAKE_BUILD_TYPE, and nothing makes it agree with the one the installed qb was
compiled with. When a build-mode macro selects a type, a member, a base, a virtual function, an alignment or an
enumerator in a shipped header, qb and its consumer disagree about a layout and nothing says so: the linker sees one
name, find_package() runs before any flag of the consumer's is known, and qb's events are memcpy-relocated across
cores. It happened twice: `qb::unordered_map` picked another container under NDEBUG, and `qb::Event::id_type` moved
`Event::dest` from byte 8 to byte 16. An `assert` whose argument writes does the same with no conditional written: its
argument runs where NDEBUG is not defined alone (`assert(++n)`, then `n` read).

WHAT IT IS FOR, AND WHAT BOUNDS IT
----------------------------------
It is a tripwire: it puts every build-mode conditional of a scanned header in front of whoever reads the change, and it
is not a proof. A text cannot tell a function's body from a class's -- `struct S<int{1}> : std::true_type {`, a class
key a macro supplies, a call that may be a macro's -- and every reading of C++ that tried let a member through
somewhere. So this script reads no declaration: it reads lines, the comments and literals in them, and the directives;
where its reading and a compiler's can part, it refuses the file whole instead of reading further. A reason it accepts
is a human's sentence pinned to the lines it was written for; the digest says when those lines change, not whether the
sentence is true. What bounds a wrong reason, and the limits below, is the compiled layout check
(scripts/check-abi-layout-modes.py), for the records it lays out, the macros it varies, on the host that runs it.

WHAT IT REFUSES
---------------
A conditional GOVERNS when one of its directives (`#if`, `#ifdef`, `#ifndef`, `#elif`, `#elifdef`, `#elifndef`)
names a build-mode macro (below), a derived one, or a macro of the headers read that pastes a name (`##` in its
replacement, or in that of a macro it names, to a fixpoint: what such a conditional tests is not read here) -- the
directive read whole: its continuation lines spliced, its comments blanked. A macro's name is a macro wherever it is a
token, behind `::`, `.` or `->` too, as a preprocessor expands it: where a project defines `DEBUG` as `ALT`, `A::DEBUG`
is `A::ALT`. Every branch of a governing conditional is governed, `#else` too, and everything nested in it.

  * A GOVERNED LINE is any line of a governed branch that holds something once comments are blanked, the
    conditionals' own directives aside: `#define`, `#undef`, `#error` too, and every inner line of a raw string, an
    empty or a blank one too.
  * A macro is DERIVED when a `#define` or an `#undef` of it stands in a governed branch, or when its replacement
    names a build-mode macro, a derived one or the identifier `debug` (over every header read, to a fixpoint) -- its own
    parameters aside, which stand for the arguments, read on the line that writes them --; a conditional on a derived
    macro governs. Two exceptions. A logging level's name, `LogLevel::DEBUG`, in a replacement that is whole one
    parenthesis cast to `void`, `(void) (...)`: the name alone derives nothing (the four logging macros of qbm-http's
    logger.h are all it answers); where an operator in it writes, the name counts, and the line needs a rewrite
    (below). And `EV_FEATURES` derives nothing by the two `#define` lines
    of src/qb/ev/ev.h's fallback under `__OPTIMIZE_SIZE__`, and only while the two units holding them carry the digests
    this script pins (below); by any other line, in any file, it derives as any macro does.
  * Outside every governed branch, a line of code that names a derived macro, a build-mode macro or the identifier
    `debug`, and a directive other than a conditional's, `#define` and `#undef` that names a derived or a build-mode
    macro, is GOVERNED ON ITS OWN: what it names expands, or selects, differently by build mode. So is a line of code
    on which the argument of `assert` writes -- `++`, `--`, an `=` that is no comparison's, a compound assignment, with
    punctuators or as `or_eq`, `and_eq`, `xor_eq` --, the argument read, comments and literals blanked, from its `(`,
    the next thing written behind `assert`, to its closing parenthesis over the next lines of code, a directive ending
    the reading; not what `sizeof(...)`, `alignof(...)`, `decltype(...)` or `noexcept(...)` holds there, which never
    runs, unless it holds a `[`. The unit is those lines, its comment ends the last line of code read (what this reads
    as a write and does not: LIMITS).
  * Two shapes require a rewrite even outside a branch, in a macro definition too. A macro that defines `assert` or
    names it in its replacement hides the argument from this reading. And a build-mode macro, a derived macro or
    `debug` to the right of an assignment can change a stored value even under a cast to `void`. Read from the
    assignment through the next semicolon, across lines of code, or to the end of the replacement if that comes
    first. This includes initializers written with `=`. A macro's parameters still stand for its arguments.
  * `qb::debug` -- qb/io.h's constant, `true` where NDEBUG is not defined -- is read as the identifier `debug`, in a
    line of code or in a `#define`'s replacement: qualified or not, by anything, behind `.` or `->` too, at a line's
    start or not. A directive other than `#define` (`#include <debug/vector>`, `#pragma`, `#error`) is not read for it.
    Anything else named `debug` in a scanned header is renamed, or its line carries its reason.

A UNIT is the governed lines of one branch of an OUTERMOST governing conditional (nested conditionals included), or one
line governed on its own. A unit needs an annotation. Besides the two shapes above, six things require a rewrite
because their effects reach beyond the unit or CMake writes them. The first
five are WRITTEN on a governed line (one a macro's replacement holds -- a packing macro, `DISABLE_WARNING_PUSH`, a counter
behind a name -- is an annotated line like another: its reason's reader sees the macro's name, and the compiled layout
check bounds it for the records it lays out), the sixth written there or reached through the unit's macros:
  * a governed line that returns a value: `return`, `co_return` or `co_yield` followed by anything but `;` -- the next
    thing written, on a later line too; within the line on a `#define`. A function's value is the build mode under a
    name nothing follows (`N = f() ? 64 : 32` sizes a record by it), on a branch's line as on a line governed on its
    own;
  * a governed `#pragma`, `_Pragma` or `__pragma` (a packing, a saved macro, a diagnostic for every later line);
  * a governed `#include`, `#include_next` or `#import` (what it brings);
  * a governed `#line`, or a line marker `# 100 "file"`, its GNU spelling (every later line's number);
  * `__COUNTER__` on a governed line, in a nested conditional's directive, or in a governing conditional's own (every
    later use's value);
  * in a header's template, a `#cmakedefine`, a `#cmakedefine01`, a `@VAR@` or a `${VAR}` on a unit's line or in a
    directive that selects it (its conditional's, up to its branch's own), and a unit anywhere that names a macro whose
    definitions -- through the digest's fourth item, below -- reach one: what CMake writes there is decided when the
    build is configured, and no text here holds it.
Every refusal says what to do, from one table, REMEDIES: let the statement that differs return nothing, or make the two
values equal; define a function in both modes (one defined under the conditional is a declaration a build mode
selects); drop a conditional around an `assert`, which is redundant (the library's `assert` is a limit below); define
above the conditional, in both modes, the lambda a debug-only check that is no `assert` calls; write the directive in
both modes; define the macro with `#define` in a header. One shape has no way through, and its refusal says so: a
pragma only one mode can hold (MSVC's `#pragma comment(lib, ...)` naming a debug library) -- the build selects the
library, not a header.

A FILE IS REFUSED WHOLE, not read and not answerable, where this reading and a compiler's can part -- each a rule of
one line, fixed by rewriting the text it names:
  * it is not UTF-8, or holds a NUL;
  * a line ends otherwise than with a line feed or a carriage return before one (a carriage return alone, U+0085,
    U+2028, U+2029);
  * a line ends with a backslash and blanks -- space, tab, form feed, vertical tab -- (GCC and Clang join it with the
    next line, MSVC only from C++23 on: in C++20 a `//` comment ends there for one and goes on for the others);
  * a character outside every comment and literal is not ASCII (where a compiler's identifier ends is not modelled);
  * a header-name `<...>` (of `#include`, `#include_next`, `#import`, `__has_include`, `__has_include_next`) holds
    `/*`, `//`, `'` or `"` (a compiler that does not evaluate it -- a group it skips, a `#define`, the extra tokens
    of another directive -- reads tokens, and these open a comment or a literal there);
  * a header-name of these, `<...>` or `"..."`, holds a backslash (Clang reads the character behind it into the
    name; GCC, and MSVC in C++20, end the name at the next quote or `>`);
  * a block comment directly behind one of these keywords, or behind the parenthesis that follows it, whether a
    name follows the comment or not (a compiler reads it as a blank; this reading reads a header-name behind blanks
    alone);
  * `#embed` or `__has_embed`, and `import` followed by a header-name in code (C++20's header unit): what follows
    is a header-name this reading does not read;
  * a `#pragma`, `#error` or `#warning` line holds `/*`, wherever on the line (which text a compiler reads as written
    there is not modelled -- RUN: behind `#pragma mark` Clang 19 reads `/*` as written where GCC 14 opens a comment;
    behind `#pragma pack` both open one);
  * a directive line holds a raw string's opener, `R"` with or without its encoding prefix, a delimiter and `(`;
  * a literal is followed directly by a raw string's prefix (GCC reads a suffix, Clang a raw string);
  * a physical or a logical line that begins with a conditional's directive is read as the inside of a comment or a
    literal (the tripwire, for what none of the rules above sees);
  * its conditionals do not balance;
  * it is a header's template named otherwise than `<header>.cmakein` (`config.h.in`, `config.h.cmake`): the one
    template of the trees scanned is a `.cmakein`, read as such, and no other suffix is read.

HOW TO ANSWER A REFUSAL
-----------------------
Move the lines out of the conditional, or keep them and say why nothing they do changes a layout, a value or a
definition used elsewhere, in either mode: every refusal prints the comment to write, as in

    #ifndef NDEBUG // abi-lint: allow 0f3a9c21d4b7 statements of a function's body: they check, return nothing
        assert(state_ok());
    #endif

The comment ends the LAST physical line of the branch's own directive (`#if...`, `#elif...`, `#else`), or the line
governed on its own (its last physical line, when a backslash continues it; for an `assert` read over several lines,
the last of them); a `//` comment already there is replaced.
Its reason is words -- at least one letter, of any script --, and not the placeholder the refusal prints. Each of these
is an error: a unit with no annotation; an annotation whose digest is not its unit's (the new comment is printed; when
most annotations of a run are stale at once, the run says first that the root named is not the one they were pinned
under); one with no reason, or the placeholder for one; one on a line that is no unit's place; `abi-lint:` anywhere
else -- in a string literal, in a block comment, in a `//` comment a backslash continues, or not at a `//` comment's
start; the form with no digest, `// abi-lint: allow <reason>`, which no longer exists. A run that fails ends on what
answers its findings: the comment to write, where a finding prints one; a rewriting of the text, where none is printed
-- a header refused whole, a line no reason answers, an annotation where none is read, a unit pinned twice, a pin of
the script's table that answers nothing.

THE DIGEST
----------
The first 12 hex digits of the SHA-256 of these lines, joined by line feeds, in this order:
  1. the header's path under the root it is scanned from, `/` between names (qb's root is `src`: `qb/io.h`; scanned
     from another root, every digest of the tree reads another path; a renamed or moved header is pinned again);
  2. for a branch, the directives that select it: the conditional's opening directive, then each sibling up to the
     branch's own;
  3. every line of the unit -- of the branch, nested conditionals' directives included, or the line governed on its own
     -- that holds something once comments are blanked; every inner line of a raw string is one, an empty one too;
  4. for every name the unit holds (its lines, and the directives of its conditional), and every name a definition so
     read holds -- in its replacement, a function-like macro's parameters aside, which stand for its arguments, and in
     the directives that select it --, and so on to a fixpoint, in the order
     of the names, every `#define` and `#undef` line of that name in the headers read -- judged and context --, each
     behind the directives that select it (of every conditional it stands in, the outermost first, each as the second
     item reads a branch's), in the order of the headers' paths under their roots, then of the lines.
Each line is a LOGICAL one: its continuation lines spliced; a directive goes on behind a block comment that crosses a
line end. In each, every comment is a blank; every character of a literal -- a string, a character, a raw string's line,
a header-name -- is kept as written, but a line splice inside a raw string, which the line is read without (LIMITS);
outside literals each run of spaces and tabs is one space, and none stands at
either end. So a changed line, a character changed in a literal, a line added or removed, a changed condition, a header
moved or renamed and a changed definition of any name the unit holds, of a macro such a definition expands through or of
one the directives that select it name, however far -- or such a definition put under another conditional --, change the
digest (a chain that reaches a macro whose value CMake writes refuses the unit, above); a comment or a blank line added
or removed beside blanks, and a run of spaces and tabs made longer or shorter, outside literals, do not -- a run, or a
comment, added or removed between two tokens does, and so does a directive respelled with `%:`. The price is paid in
harmless edits: a parameter renamed, a word changed in the replacement of a macro three expansions away from a unit, in
any header read, and the unit is refused until its lines are read again. Every run lists each annotated unit, its digest
and its reason, and its totals; `--units-to FILE` writes one line a pinned unit (the root, the header's path under it,
the digest, the governed lines, the reason) for a list read in the change that alters it.

A file that cannot carry the comment -- src/qb/ev/ev.h, libev's C header, held byte-identical with another repository
-- has its units pinned in this script's own table, PINNED_IN_SCRIPT (its path under the root scanned, the digest, the
reason), listed at every run. The table answers ONE file: two files read at its path, judged or context, are an error
and neither is answered. A pin that answers no unit where the directory of its file is under a root judged is an
error, and so is a unit pinned both there and by a comment. A header the repository can edit never uses the table.

ROOTS, CONTEXTS AND LANES
-------------------------
The path given is JUDGED: its headers' units are refused or pinned. One root is judged a run: two paths to judge are a
usage error, since a macro one of them derived would be derived for the other. `--context DIR`, repeatable, names a
directory READ for what it defines -- its `#define` and `#undef` lines, its conditionals -- for the derivation and for
the digest's fourth item, and never judged: no unit, no annotation read, its count printed apart. A header under both is
an error, and so is a context header refused whole (its definitions would go unread). A root is judged with the roots
it depends on as its context, never with a root that depends on it, so that a header gets the same units and the same
digests whichever run reads it:
    qb:              check-abi-macro-split.py src
    a module:        <qb>/scripts/check-abi-macro-split.py --context <qb>/src src
    the examples:    the same, with qb's and the three modules' `src` as contexts
qb's own lane runs the first line; the development superproject's verify leg runs the five, one run each, and is today
the only run that judges a module's or the examples' headers -- the second line is the command a module's own lane
would run, not one any of them runs yet. The script cannot tell that a root depends on another: its last line says
what it read -- the headers judged, then those read as context, each root with its count, or `no context read` --, so
that a module judged alone, where no macro qb derives is one, says so itself.

THE BUILD-MODE MACROS
---------------------
Each with where it comes from: RUN, `-dM -E` of a translation unit that includes <version> and <vector>, or READ in the
source named. What bounds the list is what was asked: the self-test asks every compiler it finds on its host what it
defines under each of the options its MODES names -- the optimisation levels, -g, -DNDEBUG, -fno-inline, the stack
protectors, the -ffast-math family, -fno-omit-frame-pointer, -ftrapv, -fwrapv -- and a macro defined otherwise than
under none of them must be one of these (Apple clang 21, Clang 22 and 23 and GCC 16.2 on macOS, Clang 22 and GCC 14 on
Ubuntu 24.04, all on arm64). A compiler not asked, another option, a header those two do not bring, a project's own -D:
not known here. Every name under the configuration prefix of the three standard libraries, and glibc's, is one, none
listed:
  _LIBCPP_*, _GLIBCXX_*, _MSVC_STL_*
                         libc++'s, libstdc++'s and MSVC's library's own names, which follow a build mode or a -D. Among
                         them: _GLIBCXX_ASSERTIONS where __OPTIMIZE__ is not defined, _GLIBCXX_EXTERN_TEMPLATE -1 at -O0
                         against 1 at -O2 (RUN, GCC 16); _LIBCPP_VECTORIZE_ALGORITHMS 1 at -O0, -O2 and -O3 and 0 at
                         -Os, defined through <vector> and not through <version> (RUN, Apple clang 21); _GLIBCXX_DEBUG,
                         which "changes the sizes and behavior" of libstdc++'s containers (READ: its manual, "Using the
                         Debug Mode"); _LIBCPP_HARDENING_MODE, a vendor's default or a -D (READ: its documentation, the
                         mode itself changes no ABI, a header that tests it may change a layout); _MSVC_STL_HARDENING
                         and the eighteen _MSVC_STL_HARDENING_<type> that follow it, 0 by default, and
                         _MSVC_STL_DESTRUCTOR_TOMBSTONES, 0 by default (READ: microsoft/STL's stl/inc/yvals.h at
                         b0610f7b, through a fetch of the public repository -- no toolset of Microsoft's on the host).
  __glibc_*              glibc's checked functions, which follow _FORTIFY_SOURCE: RUN, Ubuntu 24.04's GCC 14.
                         A name a library spells outside these prefixes is listed below by name.
  __USE_FORTIFY_LEVEL, __fortified_attr_access, __wur, __USE_EXTERN_INLINES
                         glibc's others, which follow _FORTIFY_SOURCE or __OPTIMIZE__: RUN, there.
  __glibcxx_assert       libstdc++'s own check, which follows _GLIBCXX_ASSERTIONS: RUN, GCC 16.
  NDEBUG                 CMake's Release, RelWithDebInfo and MinSizeRel flags (`-DNDEBUG`): RUN.
  _DEBUG                 MSVC's /MDd, /MTd and /LDd, the runtime library CMake's Debug selects: READ (Microsoft's
                         documentation of /MD, /MT, /LD and of predefined macros; CMake's
                         Modules/Platform/Windows-MSVC.cmake).
  DEBUG                  defined by no compiler and by no CMake default (RUN); a project's own debug flags may.
  __OPTIMIZE__           GCC and Clang from -O1 on: RUN.
  __NO_INLINE__          GCC and Clang at -O0: RUN.
  __OPTIMIZE_SIZE__      GCC and Clang at -Os, MinSizeRel's: RUN.
  __SSP__                Apple clang's default stack protector, defined at -O3 and not under qb's Debug flags
                         (-fstack-protector-strong defines __SSP_STRONG__ alone there): RUN.
  __SSP_STRONG__         -fstack-protector-strong, in qb's own Debug flags (cmake/qbCompiler.cmake): RUN.
  __SSP_ALL__, __SSP_EXPLICIT__  -fstack-protector-all, and GCC's -fstack-protector-explicit: RUN.
  __FAST_MATH__          -ffast-math, which QB_ENABLE_FAST_MATH adds to Release (cmake/qbCompiler.cmake): RUN, both.
  __FINITE_MATH_ONLY__   0 against 1 under -ffast-math: RUN, GCC and Clang.
  __ARM_FP_FAST          defined under -ffast-math on arm64: RUN, Apple clang 21 and GCC 16.
  __CLANG_CUDA_APPROX_TRANSCENDENTALS__
                         defined at -Ofast by clang up to 17, and by none after: RUN, Ubuntu 24.04's clang 16 and 17.
  __NO_MATH_ERRNO__, __NO_SIGNED_ZEROS__, __NO_TRAPPING_MATH__, __RECIPROCAL_MATH__, __ASSOCIATIVE_MATH__,
  __GCC_IEC_559, __GCC_IEC_559_COMPLEX
                         GCC's -ffast-math family, with libstdc++'s _GLIBCXX_FAST_MATH (each defined, undefined or
                         valued otherwise under it): RUN, GCC 16.
  __STDC_IEC_559__, __STDC_IEC_559_COMPLEX__, __STDC_IEC_60559_BFP__, __STDC_IEC_60559_COMPLEX__
                         glibc's, which follow __GCC_IEC_559: RUN, Ubuntu 24.04's GCC 14.
  _M_FP_FAST, _M_FP_PRECISE, _M_FP_CONTRACT  MSVC's /fp:fast, which QB_ENABLE_FAST_MATH adds to MSVC's Release
                         (cmake/qbCompiler.cmake), defines the first and the third and not the second: READ
                         (Microsoft's documentation of predefined macros; the third since Visual Studio 2022, and
                         under /fp:contract).
  __MSVC_RUNTIME_CHECKS  any /RTC option; CMake's and qb's Debug flags for MSVC hold /RTC1: READ (Microsoft's
                         documentation of /RTC; CMake's module; cmake/qbCompiler.cmake).
  _ITERATOR_DEBUG_LEVEL  MSVC's library: 2 by default in Debug, 0 in Release: READ (Microsoft's documentation of
                         _ITERATOR_DEBUG_LEVEL; microsoft/STL's yvals.h at b0610f7b). qb's build sets 0 in every mode
                         unless QB_ENABLE_MSVC_ITERATOR_DEBUG is ON (cmake/qbCompiler.cmake).
  _HAS_ITERATOR_DEBUGGING, _SECURE_SCL  MSVC's library, the two it derives _ITERATOR_DEBUG_LEVEL from: the first 1
                         under _DEBUG and 0 otherwise, the second following the first: READ (<yvals.h> of MSVC 14.44
                         and 14.51; microsoft/STL's at b0610f7b).
  _CONTAINER_DEBUG_LEVEL MSVC's library: 0 where _ITERATOR_DEBUG_LEVEL is 0, 1 otherwise: READ (microsoft/STL's
                         <yvals.h> at vs-2022-17.0; at b0610f7b it refuses it, STL1006, superseded by
                         _MSVC_STL_HARDENING).
  _FORTIFY_SOURCE        the C library's checked functions: READ (the macOS SDK's <_types.h> sets 2 by default, in every
                         mode); Ubuntu 24.04's GCC 14 defines it from -O1 on: RUN.
  EV_FEATURE_CODE        libev's two bits of EV_FEATURES that -Os and -O2 set differently in ev.h's fallback, which is
  EV_FEATURE_DATA        compiled only where no configuration defined EV_FEATURES first (src/qb/ev/ev.h): READ, and held
                         by name. Where qb's CMake target is linked the configuration does: the target's QB_EV_CONFIG_H
                         is PUBLIC (src/qb/ev/CMakeLists.txt) and names the header written from
                         src/qb/ev/config.h.cmakein, 0x7f in every mode -- a line the two pins' digests read with
                         the directives around it: READ -- no build was configured, no tree installed to see it.
Not in the list, not verified: what clang-cl defines under /RTC1. A sanitizer's macros are out of scope: a sanitizer
build is one whole build, with no consumer's CMAKE_BUILD_TYPE of its own. So are the architecture's feature macros
(`__AVX2__`, `__ARM_FEATURE_*`) that QB_ENABLE_NATIVE_ARCH adds to Release alone through -march=native (or MSVC's
`/arch:AVX2`, on 64-bit x86 alone): qb's headers test `__SSE2__`, a baseline of every x86-64 target, and the target's
own names (`_M_X64`, `_M_IX86`, `_M_IX86_FP`, `_M_ARM64`, `__aarch64__`), which neither changes: READ
(cmake/qbCompiler.cmake).

READING A FILE
--------------
The headers under the path given whose name ends in `.h`, `.hh`, `.hpp`, `.hxx`, `.tpp`, `.ipp` or `.inl` -- in any
case: a file system that folds case opens `LAYOUT.H` for `#include "layout.h"` --, and the templates a build writes a
header from, named as a header with `.cmakein` behind (src/qb/ev/config.h.cmakein, from which CMake writes the
`ev_config.h` every unit includes before ev.h's own defaults: the one template of qb's, the modules' and the examples'
trees), outside any directory named `vendor`, `modules`, `build`, `tests` or `third_party` under the root. A template is
read as the text it is, before the build writes it: a limit below; a file given is read whatever its name -- but a
header's template not named `.cmakein`, refused whole as under a directory --, under its own name (its digests then read
that name, not its path under its directory). A directory is named under its root by its real path when that lies under
the root's real path -- a link named `tests` to a directory of the tree does not hide it -- else by the link that
reaches it; each is read once, and so is each file. A directory that cannot be listed, an entry that cannot be told a
directory or a file (a link to nothing, or to what cannot be reached), and a file that cannot be read are errors. The
text is read as translation phases 1 to 3 read it, in their order: UTF-8, its byte order mark dropped, a line ends at a
line feed or a carriage return before one; then a backslash before a line end splices two lines (blanks between the two:
refused whole, above); then comments, string and character literals (an encoding prefix, a raw string -- its prefix a
token of its own, its splices undone between its quotes to find where it ends -- a digest reads the line spliced),
numbers (a digit separator and an exponent's sign are in a
number), and the header-name, `<...>` or `"..."`, of `#include`, `#include_next`, `#import`, `__has_include` and
`__has_include_next` -- read only behind its keyword and blanks, inside its parenthesis for the last two, in any
directive --, which ends at the next `>` or quote. A directive written `%:` is a directive; a trigraph is read as
written. Where this reading and a compiler's can part, the file is refused whole (above); the reading is held by the
forms of this script's negative control, check-abi-macro-split-selftest.py beside it, which the workflow runs first. The
two rules that name MSVC were RUN on their texts under GCC 14.2, Clang 19.1 and MSVC 19.51 (`/std:c++20`; under
`/std:c++latest` it joins the lines as the two others do, and reads a quoted name as Clang does); MSVC's reading of any
other text -- Ctrl+Z as an end of file, what it reads on a `#pragma` or an `#error` line -- is not verified.

LIMITS
------
  * a text this reading misreads where none of the whole-file refusals sees anything -- a conditional's directive
    spelled with a comment between `#` and its keyword, inside a span the reading takes for a comment; a keyword a
    macro spells (`#define QB_HAS __has_include`, then `QB_HAS(<...>)`), whose header-name is not read; among them;
  * a line splice inside a raw string -- a backslash and a line end, which the literal keeps -- is no part of a
    digest, which reads the logical line: added or removed, it changes the literal, not the digest;
  * two units that end on one line -- an `assert` read over several lines whose last line is a unit of its own --
    share one place: one comment answers both, and its digest is checked against one of them alone;
  * which definition of a name is in force at a unit -- what another header's `#include` brings first, the order of
    a definition and the unit, a `#pragma push_macro` / `pop_macro` --: the fourth item reads every definition of the
    name in the headers read, each behind its directives, and none of what decides which one the unit sees;
  * what no digest reads: the lines around a unit -- a function's head made a class's around a pinned unit, a
    one-line unit inside a longer declaration whose other lines change, the same block pasted elsewhere in the SAME
    header; what a name that is no macro stands for -- the body of a function the lines call, a constant's value,
    a type: the fourth item follows `#define` lines, nothing else;
  * a macro defined outside the paths read -- a compiler's not in the list, a library's neither in it nor under the
    four prefixes, a project's passed by `-D` -- is no build-mode macro here. The known instance is the library's own
    `assert` (MSVC's `_STL_ASSERT` is of its kind): it expands differently under NDEBUG and is not seen -- but where
    its argument, as written in the header, writes (above) --, and what it can change is not a function's body alone:
    in an unevaluated operand it selects a type with no line under a conditional and nothing naming `qb::debug` (a
    default template argument `!noexcept(assert(true))`); a side effect made by a function the argument calls is not
    read, nor is a write inside a macro the argument names (`QB_TAKE(n)`) or behind a directive inside the argument
    (the reading stops at it);
  * every `=` of an `assert`'s argument that is no comparison's reads as a write -- a capture default `[=]`, a
    lambda's local, a designated initializer, an unevaluated operand of another spelling (`sizeof n++`, a
    `requires` expression, one that holds a `[`) -- unless another rule requires a rewrite, a reason answers it.
    `assert(sizeof n++)` is refused like an evaluated write even though the operand is unevaluated — write it without
    the side effect.
    A `return` inside the argument -- a lambda's -- then makes it a unit no reason answers, whose remedy names the
    rewrite (a capture by name, or the lambda defined above the `assert`);
  * a definition in a root that depends on the one judged (a module's `#define` of a macro qb's unit uses) is not in
    the judged root's run, so not in its digests: a module that redefines a qb macro is read by the module's run alone;
  * a name made by `##` is not seen on a line of code (`#define QB_CAT(a, b) a##b`, then `int a = QB_CAT(ND, EBUG);`);
    a conditional that names such a macro governs (above), and where the macro is defined in no header read, it does
    not;
  * a member or a parameter named `debug`, an enumerator named `DEBUG`: refused as the constant and the macro they may
    be, for a text does not say; renamed, or answered by a reason;
  * a constant or an alias initialised from a build-mode fact: the line that initialises it is refused, its later
    uses are not followed (`inline constexpr bool checked = qb::debug;`, then `checked` elsewhere);
  * a value a build mode selects with no `return` under the conditional -- an out-parameter, a global, a local
    assigned there, a `throw`, a different callee, a `return` written outside with its operand under it -- and a macro
    defined outside the unit that expands to `return`, used under it: not seen as a value; what such a function changes
    in a type is scripts/check-abi-layout-modes.py's to see, and that check lays out a template with its own default
    arguments only where it is asked to;
  * libev's bits read under another name than the two above (`#if (EV_FEATURES) & 2`) where EV_FEATURES is the one
    src/qb/ev/ev.h defines, its two units pinned: that macro is not derived there;
  * a header's template is read as its text stands, not as the header a build writes from it: the macro a
    `#cmakedefine` or `#cmakedefine01` line will define is not derived (a conditional on it governs nothing), and
    `@VAR@` is read as written. A unit that holds one, or reaches one, is refused (above); in
    src/qb/ev/config.h.cmakein they write the `EV_USE_*` and `HAVE_*` answers, the watcher families and the link
    names, under no build-mode macro, and none of qb's units reaches one;
  * a file the scan excludes, or that is no header, is not read: what an unconditional `#include` brings from such a
    file -- enumerators into an enumeration, members into a class (qb/io/system/sys__socket.h includes a `.cpp` under
    QB_HEADER_ONLY) -- is not seen;
  * a copy of qb's tree scanned as a root of its own, alone, has its libev fallback answered by this script's two pins,
    as qb's own is;
  * a root given in two Unicode normal forms on a file system that folds them is read twice: its findings and units
    are counted twice (loud, never silent).

EXIT
----
0 clean; 1 findings, the last line the closing count; 2 a usage, input or output error, or an internal error -- never
1; 3 the run did not end within its bound (scripts/bounded.py), and the line DID NOT END says so. The output is UTF-8
whatever the locale or the pipe, every path in it `/`-joined on every platform; its line ends are the platform's text
mode's (CR LF on Windows).
"""
from __future__ import annotations

import bisect
import hashlib
import os
import re
import sys
import traceback

from bounded import bounded

BUILD_MODE_MACROS = ("NDEBUG", "_DEBUG", "DEBUG", "__OPTIMIZE__", "__NO_INLINE__", "__OPTIMIZE_SIZE__", "__SSP__",
                     "__SSP_STRONG__", "__FAST_MATH__", "__FINITE_MATH_ONLY__", "__NO_MATH_ERRNO__",
                     "__NO_SIGNED_ZEROS__", "__NO_TRAPPING_MATH__", "__RECIPROCAL_MATH__", "__ASSOCIATIVE_MATH__",
                     "__GCC_IEC_559", "__GCC_IEC_559_COMPLEX", "__MSVC_RUNTIME_CHECKS", "_ITERATOR_DEBUG_LEVEL",
                     "_CONTAINER_DEBUG_LEVEL", "_FORTIFY_SOURCE", "EV_FEATURE_CODE", "EV_FEATURE_DATA", "__ARM_FP_FAST",
                     "__CLANG_CUDA_APPROX_TRANSCENDENTALS__",
                     "_M_FP_FAST", "_M_FP_PRECISE", "_M_FP_CONTRACT", "_HAS_ITERATOR_DEBUGGING", "_SECURE_SCL",
                     "__SSP_ALL__", "__SSP_EXPLICIT__", "__STDC_IEC_559__", "__STDC_IEC_559_COMPLEX__",
                     "__STDC_IEC_60559_BFP__", "__STDC_IEC_60559_COMPLEX__", "__USE_EXTERN_INLINES",
                     "__USE_FORTIFY_LEVEL", "__fortified_attr_access", "__wur", "__glibcxx_assert")
LIBRARY_PREFIXES = ("_LIBCPP_", "_GLIBCXX_", "_MSVC_STL_", "__glibc_")  # every name under them is one (the head)
NOT_DERIVED = ("EV_FEATURES",)  # derives nothing by a `#define` or `#undef` that stands in a unit the script pins
HEADER_SUFFIXES = (".h", ".hh", ".hpp", ".hxx", ".tpp", ".ipp", ".inl")
TEMPLATE_SUFFIXES = (".cmakein", ".in", ".cmake")  # behind a header's name: a template a build writes it from
TEMPLATE_READ = ".cmakein"  # the one template suffix the trees use, and the one read: the others refuse the file
CMAKE_DEFINES = ("cmakedefine", "cmakedefine01")  # a template's directives whose value CMake writes
CMAKE_VARIABLE = re.compile(r"@[A-Za-z_][A-Za-z0-9_]*@|\$\{[^}\n]*\}")  # what configure_file() replaces
EXCLUDED_NAMES = ("vendor", "modules", "build", "tests", "third_party")
DIGEST_LENGTH = 12
# Units of a file that cannot carry an annotation, each answered here: (the file's path under the root it is scanned
# from, the unit's digest, the reason). src/qb/ev/ev.h alone: libev's header, held byte-identical with another
# repository, and a C header -- no qb comment belongs in it. A header the repository can edit never uses this table.
# The pins answer ONE file: two files at the path, among the roots judged and the contexts read, are an error.
EV_REASON = ("libev's fallback: where no configuration defined EV_FEATURES first, 0x7c at -Os and 0x7f otherwise -- "
             "the CODE and DATA bits alone differ, and a conditional on EV_FEATURE_CODE or EV_FEATURE_DATA, which "
             "carry them, is governed as a build-mode macro's; config.h.cmakein defines it 0x7f inside its include "
             "guard alone, a line this digest reads with the directives around it and the definitions of what they "
             "name; that ev.h includes the header CMake writes from it before these lines, in every unit qb's target "
             "compiles, is CMake's and ev.h's, read by no digest")
PINNED_IN_SCRIPT = (
    ("qb/ev/ev.h", "4be82122026a", EV_REASON),
    ("qb/ev/ev.h", "9ffae4a88fef", EV_REASON),
)
PLACEHOLDER = "<why nothing these lines do changes a layout, a value or a definition used elsewhere>"
QUESTION = "why nothing these lines do changes a layout, a value or a definition used elsewhere, in either mode"
# Each refusal and what answers it, printed behind its words; the negative control reads each one's words. A tuple is
# printed one line a remedy, each saying the shape it is for.
REMEDIES = {
    # a file refused whole
    "not-utf8": "save the file as UTF-8",
    "nul": "save the file as UTF-8; a NUL meant in a literal is written as its escape, `\\0`, in an ordinary literal",
    "line-end": ("end every line with a line feed, or a carriage return and a line feed; where the character itself is "
                 "meant in an ordinary literal, write its escape, `%s` -- a raw string holds no escape: write that "
                 "literal as an ordinary one, with the escape"),
    "splice-blanks": "remove the blanks behind the backslash, or end the line with another character",
    "not-ascii": "write the name in ASCII (prose goes in a comment, text in a literal)",
    "header-name": "write the name without it, `/` between its names",
    "comment-behind": "write the comment behind the directive as a `//` comment, or on a line of its own",
    "embed": "embed the data from a source file, which is not scanned, or test for it in the build",
    "import": "`#include` the header, or import it from a source file",
    "literal-raw": "put a blank between them",
    "diagnostic": "write the text without `/*`; a comment goes behind `//`, or on a line of its own",
    "raw-directive": "write the string as an ordinary literal, or in code",
    "tripwire": "begin the line with another character, or rewrite what opens the comment or the literal before it",
    "unopened": "remove it, or open the conditional it belongs to",
    "unclosed": "close it with `#endif`",
    "template": ("name it `<header>.cmakein`, the one template's name read here (in its configure_file() too), or move "
                 "it out of the root scanned"),
    # a unit, and an annotation that answers it or does not
    "unit": "to keep it, end line %d with: %s",
    "unit-replace": "to keep it, replace the `//` comment that ends line %d with: %s",
    "unit-continued": ("to keep it, remove the `//` comment that a backslash continues from line %d onto line %d, then "
                       "end line %d with: %s"),
    "annotation": "write: %s",
    "marker": ("move the annotation to the end of the line that selects its lines -- the line a refusal names -- as "
               "`// abi-lint: allow <digest> <reason>`; a text that is no annotation writes `abi-lint` apart from its "
               "colon"),
    "verb": "write `// abi-lint: allow <digest> <reason>`",
    "pinned-twice": "remove the comment: the script's table holds the reason",
    # the script's own table
    "two-files": "judge each in a run of its own, the other read in neither run's context",
    "stale-pin": "remove it from the script's table, or pin the unit as it is now",
    # a line no reason answers
    "assert-macro": ("remove the macro and write `assert` directly with a side-effect-free argument.",),
    "assignment": ("assign the same value in both modes and keep the build-mode name out of the assignment.",),
    "returns": ("the statement that differs returns nothing -- it checks, logs or throws --, or the two values are "
                "made equal;",
                "a function DEFINED under the conditional (a member function too) is a declaration a build mode "
                "selects: define it in both modes;",
                "a lambda inside an `assert(...)`: capture by name (`[limit]`, not `[=]`) where the lambda writes "
                "nothing, or define the lambda -- or the whole expression -- above the `assert`, `[[maybe_unused]]`, "
                "and name it there: an `=` that is no comparison's makes the argument read as one that writes; a "
                "conditional around the `assert`, where there is one, is then redundant -- remove it (the library's "
                "`assert` under NDEBUG is a written limit of this script);",
                "a lambda that returns a value in a debug-only check that is no `assert`: define it above the "
                "conditional, in both modes, and name it under it (`[[maybe_unused]] const auto ordered = [](int a, "
                "int b) { return a < b; };`);",
                "`return` and its `;` on two lines return nothing: they are not refused."),
    "pragma": ("move it out of the conditional, or write it the same in both modes;",
               "a pragma only one mode can hold -- MSVC's `#pragma comment(lib, ...)` naming a debug library -- has "
               "no way through here: select the library where the build links it (CMake's `debug` and `optimized` "
               "keywords of target_link_libraries), not in a header."),
    "include": ("include the file in both modes, and select inside it.",),
    "line": ("remove it, or write it the same in both modes.",),
    "counter": ("name `__COUNTER__` outside the conditional, or not at all.",),
    "cmake": ("move the line out of the conditional, or let it name no macro whose value CMake writes: define that "
              "macro with `#define` in a header, not with a template's `#cmakedefine` or `@VAR@`.",),
}


def whole(what: str, remedy: str, *args: object) -> str:
    """A file refused whole: what is refused, then what answers it."""
    return "%s: refused whole, not read -- %s" % (what, REMEDIES[remedy] % args if args else REMEDIES[remedy])

SPLICE = re.compile(r"\\\n")  # translation phase 2: a backslash before a line end joins two lines
SPLICE_BEHIND_BLANKS = re.compile(r"\\[ \t\f\v]+$", re.M)  # a splice for GCC and Clang, for MSVC only from C++23 on
DIRECTIVE = re.compile(r"[ \t\f\v]*(?:#|%:)")
DIGRAPH = re.compile(r"^([ \t\f\v]*)%:")
COND_OPEN = re.compile(r"\s*#\s*(if|ifdef|ifndef)\b(.*)", re.S)
COND_ELIF = re.compile(r"\s*#\s*(elif|elifdef|elifndef|else)\b(.*)", re.S)
COND_CLOSE = re.compile(r"\s*#\s*endif\b")
CONDITIONAL_LINE = re.compile(r"[ \t\f\v]*(?:#|%:)[ \t\f\v]*(?:if|ifdef|ifndef|elif|elifdef|elifndef|else|endif)\b")
DEFINE = re.compile(r"\s*#\s*(define|undef)\s+([A-Za-z_$][A-Za-z0-9_$]*)(.*)", re.S)
NAME = re.compile(r"(?<![A-Za-z0-9_$])[A-Za-z_$][A-Za-z0-9_$]*")  # a name: ASCII alone, as a file read holds in code
DEBUG_WORD = re.compile(r"(?<![\w$])debug(?![\w$])")
RETURNS = re.compile(r"(?<![\w$])(?:return|co_return|co_yield)(?![\w$])")  # a value returned, unless `;` follows
ASSERT = re.compile(r"(?<![A-Za-z0-9_$])assert(?![A-Za-z0-9_$])")  # the library's, where `(` is the next thing written
ASSIGNMENT = re.compile(r"(?<![=!<>])=(?!=)|(?:<<|>>)=|(?<![A-Za-z0-9_$])(?:or|and|xor)_eq(?![A-Za-z0-9_$])")
WRITES = re.compile(r"\+\+|--|" + ASSIGNMENT.pattern)
UNEVALUATED = re.compile(r"(?<![A-Za-z0-9_$])(?:sizeof|alignof|decltype|noexcept)\s*\(")  # what it holds never runs
PASTES = re.compile(r"##|%:%:")  # in a replacement: a name made of two
LEVEL = re.compile(r"(::[ \t\f\v]*)DEBUG(?![A-Za-z0-9_$])")  # a logging level's, `LogLevel::DEBUG`
CAST_TO_VOID = re.compile(r"\s*\([ \t\f\v]*void[ \t\f\v]*\)[ \t\f\v]*\(")
LINE_MARKER = re.compile(r"[ \t\f\v]*#[ \t\f\v]*[0-9]")  # GNU's `# 100 "file"`: a `#line` by another spelling
LINE_ENDS = re.compile("\r(?!\n)|[\x85\u2028\u2029]")  # a line end that is neither LF nor CR LF (NUL: refused apart)
NOT_ASCII = re.compile(r"[^\x00-\x7f]")
RAW_OPENER = re.compile(r'(?<![A-Za-z0-9_$])(?:u8|u|U|L)?R"[^()\\ \t\f\v\n]*\(')  # a raw string's opener, as spelled
KEYWORD = re.compile(r"[ \t\f\v]*#[ \t\f\v]*([A-Za-z_][A-Za-z0-9_]*)")  # a directive's keyword (`%:` read as `#`)
DIAGNOSTIC_KEYWORDS = ("pragma", "error", "warning")  # a line of these holding `/*`: refused whole
INCLUDING_KEYWORDS = ("include", "include_next", "import")
PRAGMA_OPERATORS = ("_Pragma", "__pragma")
BLANK_RUN = re.compile(r"[ \t]+")  # outside literals, what a digest reads as one space
MARKER = re.compile(r"abi-lint\s*:")
PLACED = re.compile(r"//[ \t]*abi-lint[ \t]*:[ \t]*(?P<verb>[A-Za-z_]*)(?P<rest>.*)", re.S)
PINNED = re.compile(r"[ \t]+(?P<digest>[0-9a-f]{%d})(?![0-9A-Za-z_])(?P<reason>.*)" % DIGEST_LENGTH, re.S)
HEADER_NAME_AFTER = re.compile(r"[ \t\f\v]*[<\"]")  # `#include <...>`, `#include "..."`: a header-name, no code
HEADER_NAME_IN_PARENS = re.compile(r"[ \t\f\v]*\([ \t\f\v]*[<\"]")  # `__has_include(<...>)`, `__has_include("...")`
COMMENT_BEHIND = re.compile(r"[ \t\f\v]*(?:\([ \t\f\v]*)?/\*")  # a block comment where a header-name may follow
RAW_DELIMITER = re.compile(r'"([^()\\ \t\f\v\n]{0,16})\(')
RAW_PREFIXES = ("R", "u8R", "uR", "UR", "LR")
NOT_A_NEWLINE = re.compile(r"[^\n]")


class Unreadable(Exception):
    """A directory or a file the scan cannot read: exit 2, by name."""


def is_name_start(ch: str) -> bool:  # ASCII alone: a file whose code holds another character is refused whole
    return ch == "_" or ch == "$" or ("a" <= ch <= "z") or ("A" <= ch <= "Z")


def is_name_char(ch: str) -> bool:
    return is_name_start(ch) or ("0" <= ch <= "9")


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

    def refuse(self, why: str) -> None:
        if not self.refused:  # the first refusal met names the file's
            self.refused = why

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
            if c in " \t\f\v":
                i += 1
                continue
            if c == "/" and t.startswith("/", i + 1):
                j = t.find("\n", i)
                j = n if j < 0 else j
                self.comments.append((i, j, "//"))
                i = j
                continue
            if c == "/" and t.startswith("*", i + 1):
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
                after = None  # where a header-name is read behind this name: blanks alone, then `<` or a quote
                first = directive and not keyword  # the directive's keyword
                if first:
                    keyword = name
                    after = HEADER_NAME_AFTER if name in ("include", "include_next", "import") else None
                elif directive and name in ("__has_include", "__has_include_next"):
                    after = HEADER_NAME_IN_PARENS
                if name == "__has_embed" or (first and name == "embed"):
                    self.refuse(whole("line %d: `#embed` or `__has_embed`, whose header-name this reading does not "
                                      "read" % self.line_of(i), "embed"))
                if not directive and name == "import" and HEADER_NAME_AFTER.match(t, j):
                    self.refuse(whole("line %d: `import` followed by a header-name, which C++20 reads as a header "
                                      "unit's name and this reading does not" % self.line_of(i), "import"))
                if after is not None:
                    if COMMENT_BEHIND.match(t, j):
                        self.refuse(whole("line %d: a block comment behind `%s`, where a header-name may follow: a "
                                          "compiler reads the comment as a blank, this reading reads a header-name "
                                          "behind blanks alone" % (self.line_of(i), name), "comment-behind"))
                    m = after.match(t, j)
                    if m and self.header_name(m.end() - 1):
                        i = self.literals[-1][1]
                        continue
                if j < n and t[j] == '"' and name in RAW_PREFIXES:
                    if i == last_literal_end:
                        self.refuse(whole("line %d: a literal followed directly by `%s\"`: GCC reads a suffix and "
                                          "an ordinary string, Clang a raw string" % (self.line_of(i), name),
                                          "literal-raw"))
                    end = self.raw_string(j)
                    if end is not None:
                        self.literals.append((j, end))
                        last_literal_end = i = end
                        continue
                i = j  # a name; an encoding prefix too: its literal's quote is read next
                continue
            if c.isdigit():  # a pp-number, walked forward from its first digit (`.5'0`: the dot is no quote)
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

    def line_of(self, k: int) -> int:
        """The physical line, from 1, of logical offset `k`."""
        return self.physical.count("\n", 0, self.to_physical(k)) + 1

    def header_name(self, at: int) -> bool:
        """A header-name at `at`, `<...>` or `"..."`, closed on its line by the next `>` or quote -- no character
        escapes another in it: recorded as a literal."""
        t = self.logical
        end = t.find(">" if t[at] == "<" else '"', at + 1)
        eol = t.find("\n", at)
        if end < 0 or (0 <= eol < end):
            return False
        # where a compiler does not evaluate the name -- a group it skips, a `#define`, the extra tokens of another
        # directive -- it reads tokens, and in `<...>` these open a comment or a literal; between quotes every compiler
        # reads a string. Measured: `"q\"` and `<q\>` end at that quote and that `>` for GCC 14 and for MSVC 19.51 in
        # C++20, one character later for Clang 19
        held = [s for s in ("/*", "//", "'", '"', "\\") if s in t[at + 1:end] and (t[at] == "<" or s == "\\")]
        if held:
            self.refuse(whole("a header-name holds %s (line %d): in `<...>` a compiler that does not evaluate the "
                              "name reads `/*`, `//` and a quote as the start of a comment or a literal; at a "
                              "backslash Clang reads the next character into the name where GCC and MSVC end it" % (
                                  " and ".join("`%s`" % s for s in held), self.line_of(at)), "header-name"))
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

    def literal_mask(self) -> str:
        """The logical text as `L` inside its literals, `.` outside, every line feed kept: what a digest folds."""
        out = ["\n" if ch == "\n" else "." for ch in self.logical]
        for a, b in self.literals:
            for k in range(a, b):
                if out[k] != "\n":
                    out[k] = "L"
        return "".join(out)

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
    """The names `text` holds: every name, wherever it stands."""
    return set(NAME.findall(text))


def names_qb_debug(text: str) -> bool:
    """Whether `text` names `qb::debug`: the identifier `debug`, wherever it stands."""
    return DEBUG_WORD.search(text) is not None


def normal(lg: Line) -> str:
    """A line as its digest reads it: every character of a literal as written; outside literals, comments blanked, each
    run of spaces and tabs one space, and none at either end (a NUL marks a run: the text holds none)."""
    out = BLANK_RUN.sub(lambda m: m.group() if lg.mask[m.start()] == "L" else "\0", lg.kept)
    return out.strip("\0").replace("\0", " ")


def digest_of(texts: list[str]) -> str:
    return hashlib.sha256("\n".join(texts).encode("utf-8")).hexdigest()[:DIGEST_LENGTH]


class Line:
    """A logical line: physical lines `first`..`last` (from 1) spliced, comments and literals blanked."""
    __slots__ = ("first", "last", "text", "kept", "mask", "inner", "kind", "name", "rest", "branch")

    def __init__(self, first: int, last: int, text: str, kept: str, mask: str) -> None:
        self.first, self.last, self.text = first, last, text
        self.kept = kept  # the same line with its literals KEPT (comments blanked alone): what its digest reads
        self.mask = mask  # `L` where `kept` is inside a literal, `.` elsewhere
        self.inner = False  # the line begins inside a literal: a raw string's inner line, never empty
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
        self.defines: list[Line] = []  # the `#define` and `#undef` lines directly in one of its branches
        self.children: list[Cond] = []
        self.governs = self.covered = False


class Unit:
    __slots__ = ("place", "lines", "governed", "digest", "selector", "closed", "writes")

    def __init__(self, place: int, lines: list[Line], governed: int, digest: str, selector: str,
                 closed: tuple[int, str] | None = None, writes: bool = False) -> None:
        self.place, self.lines, self.governed, self.digest = place, lines, governed, digest
        self.selector = selector  # the directives that select a branch, as its digest reads them; "" for a line
        self.closed = closed  # (the line, what it does) that no reason answers: a value, a pragma, an include, ...
        self.writes = writes  # a line governed on its own by an `assert` whose argument writes


class Header:
    def __init__(self, path: str, rel: str | None = None, root: str = "") -> None:
        self.path = path  # as printed
        self.rel = rel if rel is not None else os.path.basename(path)  # its path under its root, `/` between names
        self.root = root
        self.template = template_suffix(self.rel)  # the suffix of a header's template, "" for a header
        self.refused = ""  # why the file is not read
        self.raw: list[str] = []
        self.joined = self.blanked = ""
        self.text: Text | None = None
        self.lines: list[Line] = []
        self.conds: list[Cond] = []
        self.line_starts: list[int] = [0]

    def read(self) -> None:
        if self.template and self.template != TEMPLATE_READ:
            self.refused = whole("a header's template named `%s`, which this script does not read" % self.template,
                                 "template")
            return
        with open(self.path, "rb") as fh:
            data = fh.read()
        try:
            text = data.decode("utf-8")
        except UnicodeDecodeError as exc:
            self.refused = whole("not UTF-8 (byte %d), where a compiler may find a conditional" % exc.start,
                                 "not-utf8")
            return
        if "\x00" in text:
            self.refused = whole("holds a NUL character (UTF-16?), where a compiler may find a conditional", "nul")
            return
        if text.startswith("\ufeff"):
            text = text[1:]
        m = LINE_ENDS.search(text)
        if m:
            escape = "\\r" if m.group() == "\r" else "\\u%04X" % ord(m.group())
            self.refused = whole("line %d ends with U+%04X, neither a line feed nor a carriage return before one: "
                                 "compilers and editors do not agree where such a line ends" % (
                                     text.count("\n", 0, m.start()) + 1, ord(m.group())), "line-end", escape)
            return
        self.raw = text.replace("\r\n", "\n").split("\n")
        if self.raw and self.raw[-1] == "":
            self.raw.pop()
        self.joined = "\n".join(self.raw)
        m = SPLICE_BEHIND_BLANKS.search(self.joined)
        if m:  # measured: MSVC 19.51 in C++20 ends the line there (warning C5333), GCC 14 and Clang 19 join the two
            self.refused = whole("line %d ends with a backslash and blanks: GCC and Clang join such a line with the "
                                 "next, MSVC only from C++23 on" % (self.joined.count("\n", 0, m.start()) + 1),
                                 "splice-blanks")
            return
        for line in self.raw:
            self.line_starts.append(self.line_starts[-1] + len(line) + 1)
        tx = self.text = Text(self.joined)
        tx.scan()
        if tx.refused:
            self.refused = tx.refused
            return
        self.blanked = tx.blanked(keep_literals=False)
        kept, mask = tx.blanked(keep_literals=True), tx.literal_mask()
        m = NOT_ASCII.search(self.blanked)
        if m:  # where a compiler's identifier ends is not modelled: such a character is refused, never read
            self.refused = whole("line %d holds U+%04X outside every comment and literal: a compiler may continue a "
                                 "name with a character that is not ASCII where this script ends one" % (
                                     self.physical_line(tx.to_physical(m.start())), ord(m.group())), "not-ascii")
            return
        # the logical lines; a directive goes on behind a block comment that crosses a line end (phase 3: one blank)
        crossing = set()
        for a, b, kind in tx.comments:
            if kind == "/*":
                k = tx.logical.find("\n", a, b)
                while 0 <= k < b:
                    crossing.add(k)
                    k = tx.logical.find("\n", k + 1, b)
        code, kept_lines, mask_lines, ends = self.blanked.split("\n"), kept.split("\n"), mask.split("\n"), []
        at = 0
        for part in code:
            ends.append(at + len(part))  # the logical offset of the line feed that ends it
            at += len(part) + 1
        literal_starts = [a for a, _b in tx.literals]
        i = 0
        while i < len(code):
            directive = bool(DIRECTIVE.match(code[i]))
            j = i
            parts, kept_parts, mask_parts = [code[i]], [kept_lines[i]], [mask_lines[i]]
            while directive and ends[j] in crossing and j + 1 < len(code):
                j += 1
                parts.append(code[j])
                kept_parts.append(kept_lines[j])
                mask_parts.append(mask_lines[j])
            start = ends[i] - len(code[i])
            last = max(start, ends[j] - 1)
            first_line = self.physical_line(tx.to_physical(start))
            last_line = self.physical_line(tx.to_physical(last)) if ends[j] > start or j > i else first_line
            self.lines.append(Line(first_line, max(first_line, last_line), " ".join(parts), " ".join(kept_parts),
                                   ".".join(mask_parts)))
            k = bisect.bisect_right(literal_starts, start - 1) - 1  # the line feed before it, inside a raw string?
            self.lines[-1].inner = start > 0 and k >= 0 and tx.literals[k][0] < start - 1 < tx.literals[k][1]
            i = j + 1
        for lg in self.lines:  # a directive line, as written: its physical lines, and the same with its splices done
            if not DIRECTIVE.match(lg.text):
                continue
            written = "\n".join(self.raw[lg.first - 1:lg.last])
            written += "\n" + SPLICE.sub("", written + "\n")
            keyword = KEYWORD.match(DIGRAPH.sub(r"\1#", lg.text))
            keyword = keyword.group(1) if keyword else ""
            if keyword in DIAGNOSTIC_KEYWORDS and "/*" in written:
                self.refused = whole("line %d: a `#%s` line holds `/*`: which text a compiler reads as written behind "
                                     "`#pragma`, `#error` or `#warning` is not modelled here (behind `#pragma mark` "
                                     "Clang reads `/*` as written where GCC opens a comment; behind `#pragma pack` "
                                     "both open one)" % (lg.first, keyword), "diagnostic")
                return
            if RAW_OPENER.search(written):
                self.refused = whole("line %d: a directive line holds a raw string's opener (`R\"...(`): where a "
                                     "compiler does not evaluate the line it may read another token there" % lg.first,
                                     "raw-directive")
                return
        self.tripwire()
        if self.refused:
            return
        stack: list[Branch] = []
        for lg in self.lines:
            lg.branch = stack[-1] if stack else None
            if not lg.kept.strip() and not lg.inner:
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
                    self.refused = whole("line %d: `#%s` with no conditional open" % (lg.first, m.group(1)),
                                         "unopened")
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
                    self.refused = whole("line %d: `#endif` with no conditional open" % lg.first, "unopened")
                    return
                lg.kind = "endif"
                lg.branch = stack.pop().cond.parent
                continue
            m = DEFINE.match(text)
            if m:
                lg.kind, lg.name, lg.rest = m.group(1), m.group(2), m.group(3)
                if lg.branch is not None:
                    lg.branch.cond.defines.append(lg)
                continue
            lg.kind = "directive"
        if stack:
            self.refused = whole("line %d: a conditional never closed" % stack[-1].cond.branches[0].head.first,
                                 "unclosed")

    def physical_line(self, offset: int) -> int:
        return bisect.bisect_right(self.line_starts, offset)

    def tripwire(self) -> None:
        """A physical line that begins with a conditional's directive, read as the inside of a comment or of a
        literal: the reading and a compiler's may part there -- the file is refused, not read."""
        tx = self.text
        spans = sorted([(a, b) for a, b, _k in tx.comments] + tx.literals)
        starts = [a for a, _b in spans]
        begins = [tx.to_logical(self.line_starts[number - 1] + len(line) - len(line.lstrip(" \t\f\v")))
                  for number, line in enumerate(self.raw, 1) if CONDITIONAL_LINE.match(line)]
        at = 0
        while at < len(tx.logical):  # the logical lines: `#\` then `ifndef` on the next physical line is one directive
            end = tx.logical.find("\n", at)
            end = len(tx.logical) if end < 0 else end
            if CONDITIONAL_LINE.match(tx.logical, at, end):
                begins.append(at + len(tx.logical[at:end]) - len(tx.logical[at:end].lstrip(" \t\f\v")))
            at = end + 1
        for at in sorted(begins):
            k = bisect.bisect_right(starts, at) - 1
            if k >= 0 and spans[k][0] <= at < spans[k][1]:
                self.refused = whole("line %d begins with a conditional's directive that this reading takes for the "
                                     "inside of a comment or a literal" % self.physical_line(tx.to_physical(at)),
                                     "tripwire")
                return


def closing(text: str, at: int) -> int:
    """Where the parenthesis open at `at` closes in `text`; its length where it does not."""
    depth = 0
    for k in range(at, len(text)):
        depth += (text[k] == "(") - (text[k] == ")")
        if depth == 0:
            return k
    return len(text)


def replacement(rest: str) -> str:
    """What a `#define` replaces its name with: `rest` less a function-like macro's parameter list."""
    return rest[closing(rest, 0) + 1:] if rest.startswith("(") else rest


def replaced_names(rest: str) -> set[str]:
    """The names a macro is replaced with: its replacement's, less its parameters, which stand for the arguments the
    line that uses it holds. A replacement that is one parenthesis cast to `void` has no value, and a logging level's
    name in it, `LogLevel::DEBUG`, selects none where nothing in it writes: it is not counted. What an assignment writes
    is read on the replacement as it stands (refused_shapes())."""
    body = replacement(rest)
    parameters = names(rest[:len(rest) - len(body)])
    cast = CAST_TO_VOID.match(body)
    if cast and not WRITES.search(body) and not body[closing(body, cast.end() - 1) + 1:].strip():
        body = LEVEL.sub(r"\1", body)
    return names(body) - parameters


def pasting(headers: list[Header]) -> set[str]:
    """The macros whose replacement pastes a name, or names one that does, to a fixpoint."""
    pasted: set[str] = set()
    held: dict[str, set[str]] = {}
    for h in headers:
        for lg in h.lines:
            if lg.kind == "define":
                held.setdefault(lg.name, set()).update(replaced_names(lg.rest))
                if PASTES.search(replacement(lg.rest)):
                    pasted.add(lg.name)
    more = pasted
    while more:
        more = {name for name, holds in held.items() if holds & more} - pasted
        pasted = pasted | more
    return pasted


def derive(headers: list[Header], exempt: set[int], base: set[str], pasted: set[str]) -> set[str]:
    """The derived macros, over every header read (judged or context): each macro and each conditional handled once.
    `exempt`: the `#define` and `#undef` lines that derive nothing (those of NOT_DERIVED in a unit the script pins);
    `base`: the build-mode macros; `pasted`: pasting()'s, which a conditional alone reads as one of these."""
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
                for lg in c.defines:
                    if id(lg) not in exempt:
                        add(lg.name)
                todo.extend(c.children)

    for h in headers:
        for cond in h.conds:
            cond.covered = False
            for name in cond.names:
                conds_naming.setdefault(name, []).append(cond)
        for cond in h.conds:
            if cond.names & (base | pasted):
                cover(cond)
        for lg in h.lines:
            if lg.kind == "define" and id(lg) not in exempt:
                named = replaced_names(lg.rest)
                for name in named:
                    defines_naming.setdefault(name, []).append(lg.name)
                if named & base or "debug" in named:
                    add(lg.name)
    while pending:
        name = pending.pop()
        for cond in conds_naming.get(name, ()):
            cover(cond)
        for defined in defines_naming.get(name, ()):
            add(defined)
    return derived


def enclosure(lg: Line) -> list[Line]:
    """The directives that select each branch a line stands in, the outermost first: of each, its conditional's opening
    directive, then each sibling up to the branch's own."""
    out: list[Line] = []
    b = lg.branch
    while b is not None:
        out[:0] = [x.head for x in b.cond.branches[:b.index + 1]]
        b = b.parent
    return out


def definitions(headers: list[Header]) -> tuple[dict[str, list[str]], dict[str, set[str]], set[str]]:
    """Each macro's `#define` and `#undef` lines over every header read (judged or context), each behind the directives
    that select it, as a digest reads them, in the order of the headers' paths under their roots, then of the lines;
    for each macro, the names those lines hold -- its replacements', a function-like macro's parameters aside: they
    stand for its arguments, which the line that uses it holds; and those of the directives that select each line, which
    select it --; and the macros whose value CMake writes, which no text here holds: a
    template's `#cmakedefine` of them, or a `@VAR@` in a template's `#define` of them."""
    found: dict[str, list[tuple[str, int, str]]] = {}
    holds: dict[str, set[str]] = {}
    unvouched: set[str] = set()
    for h in headers:
        for lg in h.lines:
            if lg.kind in ("define", "undef"):
                selecting = enclosure(lg)
                found.setdefault(lg.name, []).append((h.rel, lg.first, "\n".join([normal(x) for x in selecting]
                                                                                 + [normal(lg)])))
                holds.setdefault(lg.name, set()).update(*[names(x.text) for x in selecting])
            if lg.kind == "define":
                holds.setdefault(lg.name, set()).update(replaced_names(lg.rest))
            if h.template and lg.kind == "define" and CMAKE_VARIABLE.search(lg.kept):
                unvouched.add(lg.name)
            text = DIGRAPH.sub(r"\1#", lg.text)
            m = KEYWORD.match(text) if h.template and lg.kind == "directive" else None
            defined = NAME.search(text, m.end()) if m and m.group(1) in CMAKE_DEFINES else None
            if defined:
                unvouched.add(defined.group())
    return {name: [text for _r, _n, text in sorted(lines)] for name, lines in found.items()}, holds, unvouched


def returns_value(h: Header, k: int) -> bool:
    """Whether line `k` of `h` holds `return`, `co_return` or `co_yield` followed by anything but `;` -- on a line of
    code, by the next thing written, line ends included; on a `#define`, within the line."""
    lg = h.lines[k]
    for m in RETURNS.finditer(lg.text):
        rest = lg.text[m.end():].strip()
        j = k + 1
        while not rest and lg.kind == "code" and j < len(h.lines):
            rest = h.lines[j].text.strip()
            j += 1
        if not rest.startswith(";"):
            return True
    return False


def assert_writes(h: Header, k: int) -> int:
    """The last line of an `assert` that starts on line `k` of `h`, a line of code, and whose argument writes -- from
    its parenthesis, on this line or a later one, to the closing one, over the next lines of code --; -1 for none. Its
    argument runs where NDEBUG is not defined alone, so what it writes is a value a build mode selects."""
    last = -1
    for m in ASSERT.finditer(h.lines[k].text):
        text, starts = h.lines[k].text[m.end():], [0]  # the lines of code from behind the name; where each starts
        j = k + 1
        while j < len(h.lines) and h.lines[j].kind in ("code", "empty"):
            if text.strip() and (not text.lstrip().startswith("(") or closing(text, text.index("(")) < len(text)):
                break  # no `assert(`, or closed
            starts.append(len(text) + 1)
            text += "\n" + h.lines[j].text
            j += 1
        if not text.lstrip().startswith("("):
            continue
        opens = text.index("(")
        end = closing(text, opens)
        argument = text[opens + 1:end]
        if WRITES.search(evaluated(argument)):
            at = bisect.bisect_right(starts, end) - 1 if end < len(text) else len(starts) - 1
            while h.lines[k + at].kind != "code":  # never closed: read to the last line of code
                at -= 1
            last = max(last, k + at)
    return last


def evaluated(argument: str) -> str:
    """An argument less what its `sizeof(...)`, `alignof(...)`, `decltype(...)` and `noexcept(...)` hold, which never
    runs -- but one that holds a `[`: the bound of an array type is computed (GCC's), a lambda is read as written."""
    at = 0
    while True:
        m = UNEVALUATED.search(argument, at)
        if m is None:
            return argument
        end = closing(argument, m.end() - 1)
        if "[" in argument[m.end():end]:
            at = m.end()
        else:
            argument = argument[:m.end()] + argument[end:]
            at = m.end()


def refused_shapes(h: Header, macros: set[str]) -> dict[Line, str]:
    """Read assignments in code and in each original replacement, without the logging exception."""
    refused = {}
    governed = macros | {"debug"}
    pending = False
    for lg in h.lines:
        if lg.kind == "define":
            body = replacement(lg.rest)
            if lg.name == "assert" or ASSERT.search(body):
                refused[lg] = "assert-macro"
                continue
            targets = governed - names(lg.rest[:len(lg.rest) - len(body)])
            rhs = False
        elif lg.kind == "code":
            body, targets, rhs = lg.text, governed, pending
        else:
            continue
        for i, part in enumerate(body.split(";")):
            if i:
                rhs = False
            if not rhs:
                start = ASSIGNMENT.search(part)
                if not start:
                    continue
                rhs = True
                part = part[start.end():]
            if names(part) & targets:
                refused[lg] = "assignment"
        if lg.kind == "code":
            pending = rhs
    return refused


def closed_by(h: Header, k: int) -> str:
    """What line `k` of `h`, governed, does that no reason answers: its effect lands outside the unit, or it returns
    the build mode as a value -- "" for none."""
    lg = h.lines[k]
    named = names(lg.text)
    if lg.kind in ("directive", "open", "elif", "else", "endif"):
        keyword = KEYWORD.match(DIGRAPH.sub(r"\1#", lg.text))
        keyword = keyword.group(1) if keyword else ""
        if lg.kind == "directive" and keyword == "pragma":
            return "pragma"
        if lg.kind == "directive" and keyword in INCLUDING_KEYWORDS:
            return "include"
        if lg.kind == "directive" and (keyword == "line" or LINE_MARKER.match(DIGRAPH.sub(r"\1#", lg.text))):
            return "line"
    if h.template and CMAKE_VARIABLE.search(lg.kept):  # a `#cmakedefine` is refused through the name it defines
        return "cmake"
    if "__COUNTER__" in named:
        return "counter"
    if named & set(PRAGMA_OPERATORS) and lg.kind in ("code", "define", "directive"):
        return "pragma"
    if lg.kind in ("code", "define") and returns_value(h, k):
        return "returns"
    return ""


def units_of(h: Header, macros: set[str], pasted: set[str], defs: dict[str, list[str]], holds: dict[str, set[str]],
             unvouched: set[str]) -> list[Unit]:
    """The units of a header, in the order of their places. `pasted`: what pasting() read; `defs`, `holds` and
    `unvouched`: what definitions() did."""
    index = {id(lg): k for k, lg in enumerate(h.lines)}
    refused = refused_shapes(h, macros)

    def refusal(lg: Line) -> str:
        return closed_by(h, index[id(lg)]) or refused.get(lg, "")

    def uses(named: set[str]) -> tuple[list[str], bool]:
        """The definitions, in the headers read, of every name a unit holds, and of every name the replacement of a
        definition so read holds -- to a fixpoint: a macro is pinned with all it expands through; and whether a name
        so reached is one whose value CMake writes."""
        reached = more = set(named)
        while more:
            more = {held for name in more for held in holds.get(name, ())} - reached
            reached = reached | more
        return [text for name in sorted(reached & set(defs)) for text in defs[name]], bool(reached & unvouched)

    for cond in h.conds:  # in the order they open: an outer one first
        cond.governs = bool(cond.names & (macros | pasted))
        for branch in cond.branches:
            outer = branch.parent.outer if branch.parent is not None else None
            branch.outer = outer or (branch if cond.governs else None)
            branch.lines = []
    units: list[Unit] = []
    for lg in h.lines:
        outer = lg.branch.outer if lg.branch is not None else None
        if outer is not None:
            outer.lines.append(lg)
            continue
        k = index[id(lg)]
        end = assert_writes(h, k) if lg.kind == "code" else -1
        if lg in refused or (lg.kind == "code" and (names(lg.text) & macros or names_qb_debug(lg.text) or end >= 0)) or (
                lg.kind == "directive" and names(lg.text) & macros):
            span = h.lines[k:max(k, end) + 1]  # an `assert` that writes: the unit is its lines, to its parenthesis
            named = set().union(*[names(x.text) for x in span])
            read, cmake = uses(named)
            closed = next(((x.first, w) for x in span for w in [refusal(x)] if w), None)
            body = [normal(x) for x in span if x.kind != "empty"]
            units.append(Unit(span[-1].last, span, len(body), digest_of([h.rel] + body + read), "",
                              closed or ((lg.first, "cmake") if cmake else None), end >= 0))
    for cond in h.conds:
        if not cond.governs or cond.branches[0].outer is not cond.branches[0]:
            continue
        selectors: list[str] = []
        for branch in cond.branches:
            selectors.append(normal(branch.head))
            governed = [lg for lg in branch.lines if lg.kind in ("code", "directive", "define", "undef")]
            # what no reason answers: the branch's own directive's `__COUNTER__`, which a build mode evaluates or not;
            # what CMake writes in one of those that select a branch with a line; what a line under it does
            heads = [b.head for b in cond.branches[:branch.index + 1]]
            closed = next(((lg.first, what) for lg in heads for what in [refusal(lg)]
                           if (what == "cmake" and governed) or (what == "counter" and lg is branch.head)), None)
            closed = closed or next(((lg.first, what) for lg in branch.lines if lg.kind != "empty"
                                     for what in [refusal(lg)] if what), None)
            if governed or closed:
                body = [normal(lg) for lg in branch.lines if lg.kind != "empty"]
                named = set(cond.names)
                for lg in branch.lines:
                    named |= names(lg.text)
                read, cmake = uses(named)
                closed = closed or ((governed or [branch.head])[0].first, "cmake") if cmake else closed
                units.append(Unit(branch.head.last, governed or [branch.head], len(governed),
                                  digest_of([h.rel] + selectors + body + read),
                                  " / ".join("`%s`" % t for t in selectors), closed))
    return sorted(units, key=lambda u: u.place)


class Finding:
    __slots__ = ("line", "words", "details", "rewrite")

    def __init__(self, line: int, words: str, details: list[str], rewrite: bool = False) -> None:
        self.line, self.words, self.details = line, words, details
        self.rewrite = rewrite  # answered by rewriting the text, never by a comment (a line no reason answers)


def comment_to_write(unit: Unit) -> str:
    return "// abi-lint: allow %s %s" % (unit.digest, PLACEHOLDER)


def placeholder_in(reason: str) -> bool:
    """The placeholder a refusal prints, pasted as a reason, whole or in part."""
    folded = " ".join(reason.casefold().split())
    return "<why" in folded or "elsewhere>" in folded or "these lines>" in folded or PLACEHOLDER[1:-1] in folded


CLOSED_WORDS = {
    "assert-macro": "defines `assert` or names `assert` in a macro replacement",
    "assignment": "names a build-mode value to the right of an assignment, even if the result is discarded",
    "returns": "returns a value: a function's VALUE must be the same in both modes, and no reason answers a value a "
               "build mode selects",
    "pragma": "is a pragma: its effect lands on every later line in one mode (a packing, a saved macro, a "
              "diagnostic), and no reason answers it",
    "include": "includes a file: what it brings lands outside the unit in one mode, and no reason answers it",
    "line": "is a `#line` or a line marker: it renumbers every later line in one mode, and no reason answers it",
    "counter": "names `__COUNTER__`: each use -- each expansion of a macro defined so -- moves the value of every later "
               "one in one mode, and no reason answers it",
    "cmake": ("holds a template's `#cmakedefine` or `@VAR@`, or names a macro whose definitions reach one: what CMake "
              "writes there is decided when the build is configured, no text here holds it, and no reason answers it"),
}


def check(h: Header, units: list[Unit], macros: set[str], pins: dict[str, tuple[int, str]],
          used: set[int], stale: list[int]) -> tuple[list[Finding], list[tuple[Unit, str, bool]]]:
    """The findings of a header's units and markers, and its answered units: (unit, reason, pinned in the script).
    `pins`: the script's pins for this file, by digest; `used` receives each pin that answers a unit, `stale` each
    annotation whose digest is not its unit's."""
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
        if not where and verb != "allow":
            findings.append(Finding(n, "`abi-lint: %s` is no annotation -- %s" % (verb, REMEDIES["verb"]), [], True))
            continue
        if not where and n not in at_place:
            where = "on a line that is no unit's place"
        if where:
            findings.append(Finding(n, "`abi-lint:` %s, where no annotation is read -- %s" % (
                where, REMEDIES["marker"]), [], True))
            continue
        unit = at_place[n]
        if unit.closed:  # no comment answers it: its own finding says what does
            continue
        pinned = PINNED.match(rest)
        if not pinned:
            words = "an annotation with no digest, a form that no longer exists: the digest pins it to its lines"
        elif pinned.group("digest") != unit.digest:
            stale.append(n)
            words = ("what this annotation pinned changed since its reason was written -- the lines, the directives "
                     "that select them, the header's path under the root named, a definition of a name they hold or "
                     "of a macro it expands through, the directives that select such a definition, or a definition of "
                     "a macro those name: if none of these changed, the root named is not the one it was pinned under "
                     "(scan that one); otherwise read them again and write the new digest")
        elif not any(ch.isalpha() for ch in pinned.group("reason")):
            words = "an annotation with no reason: write %s" % QUESTION
        elif placeholder_in(pinned.group("reason")):
            words = ("the reason is the placeholder the refusal prints, `%s`: write the reason itself" % PLACEHOLDER)
        else:
            answered[n] = pinned.group("reason").strip()
            continue
        finding = Finding(n, words, shown(unit) + ["  " + REMEDIES["annotation"] % comment_to_write(unit)])
        answered[n] = finding
        findings.append(finding)
    annotated: list[tuple[Unit, str, bool]] = []
    for u in units:
        said = answered.get(u.place)
        pin = pins.get(u.digest)
        if u.closed:  # an effect outside the unit, or a value a build mode selects: no reason answers it
            if pin is not None:
                used.add(pin[0])
            line, what = u.closed
            under = ("under %s" % u.selector) if u.selector else "governed on its own"
            findings.append(Finding(u.place, "line %d, %s, %s" % (line, under, CLOSED_WORDS[what]),
                                    shown(u) + ["  " + r for r in REMEDIES[what]], rewrite=True))
            continue
        if pin is not None:
            used.add(pin[0])
            if said is not None:  # one reason, one place: the pair is refused
                findings.append(Finding(u.place, "this unit is pinned twice, by a comment in the header and by the "
                                                 "script's own table: one reason in one place -- %s" %
                                        REMEDIES["pinned-twice"], shown(u), True))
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
                if u.writes:  # `assert`'s argument runs where NDEBUG is not defined alone
                    what = ((what + ", and ") if named else "a line ") + (
                        "whose `assert` argument writes (`++`, `--`, an assignment) or looks like it does, even in "
                        "`assert(sizeof n++)` -- write it without the side effect")
            ending = [line_of(a) for a, b, kind in tx.comments
                      if kind == "//" and line_of(max(a, b - 1)) == u.place]  # a `//` comment ends the place
            if ending and ending[0] < u.place:  # begun above, a backslash continues it onto the place
                how = REMEDIES["unit-continued"] % (ending[0], u.place, ending[0], comment_to_write(u))
            else:
                how = REMEDIES["unit-replace" if ending else "unit"] % (u.place, comment_to_write(u))
            findings.append(Finding(u.place, what + "; no reason is pinned to it", shown(u) + ["  " + how]))
    return sorted(findings, key=lambda f: f.line), annotated


def excluded(rel: str) -> bool:
    """Whether a path under a root goes through a directory the scan leaves out."""
    return any(part in EXCLUDED_NAMES for part in rel.split("/")[:-1])


def printed(path: str) -> str:
    """A path as every message prints it: `/` between names on every platform."""
    return path.replace(os.sep, "/") if os.sep != "/" else path


def template_suffix(name: str) -> str:
    """The template suffix behind a header's name (`config.h.cmakein`), "" for none: compared without regard to case."""
    name = name.lower()
    return next((t for t in TEMPLATE_SUFFIXES if name.endswith(t) and name[:-len(t)].endswith(HEADER_SUFFIXES)), "")


def is_header(name: str) -> bool:
    """Whether a file's name is a header's, or that of a header's template: compared without regard to case."""
    return name.lower().endswith(HEADER_SUFFIXES) or bool(template_suffix(name))


def collect(root: str, seen: set[str], into: list[tuple[str, str, str]]) -> None:
    """The headers under a directory root: (the path printed, the path under the root, the real path). A directory is
    named under the root by its REAL path when that lies under the root's real path, else by the path that reaches it;
    each real directory is read once, under the first name the exclusion lets through; one that cannot be listed,
    and an entry that cannot be told a directory or a file (a link to nothing, or to what cannot be reached), is an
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
            raise Unreadable("cannot list the directory %s: %s" % (printed(path), exc.strerror or exc))
        for e in entries:
            child = os.path.join(path, e.name)
            child_rel = (rel_dir + "/" + e.name) if rel_dir else e.name
            try:
                is_dir = e.is_dir()
                is_file = not is_dir and e.is_file()
                link = e.is_symlink()
            except OSError as exc:
                raise Unreadable("cannot tell what %s is: %s" % (printed(child), exc.strerror or exc))
            if is_dir:
                visit(child, child_rel)
            elif is_file and is_header(e.name):
                into.append((child, child_rel, os.path.realpath(child)))
            elif not is_dir and not is_file and (link or is_header(e.name)):
                raise Unreadable("cannot read %s: a link to nothing, or to what cannot be reached, or no file" %
                                 printed(child))

    visit(root, "")


USAGE = ("usage: check-abi-macro-split.py [--units-to FILE] [--context DIR ...] [path]   (the headers under the path "
         "judged, `src` by default; a context's read for its definitions, never judged; an option stands before the "
         "path or behind it)")


def main(argv: list[str]) -> int:
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="backslashreplace")
    args = argv[1:]
    units_to = None
    contexts: list[str] = []
    paths: list[str] = []
    while args:  # an option stands before the path or behind it; an option's value is never read as an option
        if args[0] in ("-h", "--help"):
            print(USAGE)
            return 0
        if args[0] in ("--units-to", "--context"):
            if len(args) < 2 or not args[1] or args[1].startswith("-") or (args[0] == "--units-to"
                                                                            and units_to is not None):
                print(USAGE, file=sys.stderr)
                return 2
            if args[0] == "--units-to":
                units_to = args[1]
            else:
                contexts.append(args[1])
            args = args[2:]
        elif args[0].startswith("-") or not args[0]:
            print(USAGE + "  -- no other option but -h", file=sys.stderr)
            return 2
        else:
            paths.append(args[0])
            args = args[1:]
    roots = paths or ["src"]
    if len(roots) > 1:  # judged together, a macro one root derives would be derived for the others: one root a run
        print("check-abi-macro-split: %d paths to judge (%s): one root is judged a run -- read the others with "
              "--context DIR" % (len(roots), ", ".join(printed(r) for r in roots)), file=sys.stderr)
        return 2
    for ctx in contexts:
        if not os.path.isdir(ctx):
            print("check-abi-macro-split: no such directory: %s (a context is a directory)" % printed(ctx),
                  file=sys.stderr)
            return 2
    sink = None
    if units_to is not None:
        try:
            sink = open(units_to, "w", encoding="utf-8", newline="\n")
        except OSError as exc:
            print("check-abi-macro-split: cannot write the list of units to %s: %s" % (
                printed(units_to), exc.strerror or exc), file=sys.stderr)
            return 2
    found: list[tuple[str, str, str, int]] = []  # (the path printed, the path under its root, the real path, root)
    seen: set[str] = set()
    for r, root in enumerate(roots):
        if os.path.isfile(root):
            found.append((root, os.path.basename(root), os.path.realpath(root), r))
            continue
        if not os.path.isdir(root):
            print("check-abi-macro-split: no such path: %s" % printed(root), file=sys.stderr)
            return 2
        into: list[tuple[str, str, str]] = []
        try:
            collect(root, seen, into)
        except Unreadable as exc:
            print("check-abi-macro-split: %s" % exc, file=sys.stderr)
            return 2
        found += [(path, rel, real, r) for path, rel, real in into]
    found.sort(key=lambda f: (f[3], f[1]))  # the roots in their order, each one's headers in their paths' order
    in_context: list[tuple[str, str, str, int]] = []
    seen_context: set[str] = set()
    for c, ctx in enumerate(contexts):
        into = []
        try:
            collect(ctx, seen_context, into)
        except Unreadable as exc:
            print("check-abi-macro-split: %s" % exc, file=sys.stderr)
            return 2
        in_context += sorted([(path, rel, real, c) for path, rel, real in into], key=lambda f: f[1])
    both = {f[2] for f in found} & {f[2] for f in in_context}
    if both:
        print("check-abi-macro-split: %s is under a path judged and under a context: a header is one or the other" %
              printed(sorted(both)[0]), file=sys.stderr)
        return 2
    headers: list[Header] = []
    context: list[Header] = []
    read: set[str] = set()
    per_root = [0] * len(roots)
    per_context = [0] * len(contexts)
    for group, places, into_list, counts in ((found, roots, headers, per_root),
                                             (in_context, contexts, context, per_context)):
        for path, rel, real, r in group:
            if real in read:  # one file, read once: under the first root and the first name that reach it
                continue
            read.add(real)
            h = Header(printed(os.path.join(places[r], rel) if not os.path.isfile(places[r]) else path), rel,
                       places[r])
            try:
                h.read()
            except OSError as exc:
                print("check-abi-macro-split: cannot read %s: %s" % (h.path, exc.strerror or exc), file=sys.stderr)
                return 2
            into_list.append(h)
            counts[r] += 1
    if not headers:
        print("check-abi-macro-split: no headers found under %s" % ", ".join(printed(r) for r in roots),
              file=sys.stderr)
        return 2
    readable = [h for h in headers + context if not h.refused]
    defs, holds, unvouched = definitions(readable)
    pasted = pasting(readable)
    base = set(BUILD_MODE_MACROS) | {name for h in readable for lg in h.lines for name in names(lg.text)
                                     if name.startswith(LIBRARY_PREFIXES)}
    out: list[str] = []
    total = 0
    comments = rewrites = 0  # the findings a comment answers, and those only a rewriting does
    # the script's pins: each path answers ONE file among the headers read; their NOT_DERIVED lines derive nothing
    # only while that file's units carry the pinned digests, every one
    pinned_file: dict[str, Header] = {}
    exempt: set[int] = set()
    for pin_path in sorted({p for p, _d, _r in PINNED_IN_SCRIPT}):
        at_path = [h for h in headers + context if h.rel == pin_path and os.path.isdir(h.root)]
        if len(at_path) > 1:
            total += 1
            rewrites += 1
            out.append("%s: error: the script pins units of %s, and %d files are read at that path (%s): its pins "
                       "answer one file, so none of them is answered, and their definitions derive as any other's -- "
                       "%s" % (os.path.basename(__file__), pin_path, len(at_path), ", ".join(h.path for h in at_path),
                               REMEDIES["two-files"]))
            continue
        if not at_path or at_path[0].refused:
            continue
        h = at_path[0]
        digests = {d for p, d, _r in PINNED_IN_SCRIPT if p == pin_path}
        base_units = units_of(h, base, pasted, defs, holds, unvouched)
        if digests <= {u.digest for u in base_units}:  # every pin answers a unit; a definition of the macro added
            # anywhere, in this file or another, is in the digests' fourth item and stops that: the lines below are the
            # pinned units' own
            exempt |= {id(lg) for lg in h.lines if lg.kind in ("define", "undef") and lg.name in NOT_DERIVED}
        if h in headers:
            pinned_file[pin_path] = h
    derived = derive(readable, exempt, base, pasted)
    macros = base | derived
    pinned_units = pinned_lines = script_units = annotations = 0
    used: set[int] = set()
    stale: list[int] = []
    listed: list[tuple[str, str, str, int, str]] = []
    for h in context:
        if h.refused:  # never judged; but what it defines is not read, and every derivation may differ: an error
            total += 1
            rewrites += 1
            out.append("%s: error: read as a context, so its definitions are not read: %s" % (h.path, h.refused))
    for h in headers:
        if h.refused:
            total += 1
            rewrites += 1
            out.append("%s: error: %s" % (h.path, h.refused))
            continue
        mine = {}  # the script's pins for this file: the one file read at the pin's path
        for i, (pin_path, pin_digest, reason) in enumerate(PINNED_IN_SCRIPT):
            if pinned_file.get(pin_path) is h:
                mine[pin_digest] = (i, reason)
        findings, annotated = check(h, units_of(h, macros, pasted, defs, holds, unvouched), macros, mine, used, stale)
        for f in findings:
            total += 1
            rewrites += f.rewrite
            comments += not f.rewrite
            out.append("%s:%d: error: %s" % (h.path, f.line, f.words))
            out.extend("    %s" % d for d in f.details)
        for u, reason, in_script in annotated:
            pinned_units += 1
            script_units += in_script
            annotations += not in_script
            pinned_lines += u.governed
            listed.append((printed(h.root), h.rel, u.digest, u.governed, reason))
            out.append("%s:%d: note: pinned%s %s, %d governed line(s) (%d-%d)%s: %s" % (
                h.path, u.place, " in the script" if in_script else "", u.digest, u.governed, u.lines[0].first,
                u.lines[-1].last, " under %s" % u.selector if u.selector else "", reason))
    # a pin of the script's table that answers no unit, where the directory of the file it names is under a path
    # judged, is stale: a finding, never kept
    for i, (pin_path, pin_digest, _reason) in enumerate(PINNED_IN_SCRIPT):
        met = [r for r in roots if os.path.isdir(r) and os.path.isdir(os.path.join(r, os.path.dirname(pin_path)))]
        if met and i not in used:
            total += 1
            rewrites += 1
            out.append("%s: error: the script pins a unit of %s (digest %s) that the file no longer holds under %s: a "
                       "stale pin never stays -- %s" % (os.path.basename(__file__), pin_path, pin_digest,
                                                        ", ".join(printed(r) for r in met), REMEDIES["stale-pin"]))
    if sink is not None:
        with sink:
            for root, rel, digest, governed, reason in listed:
                sink.write("%s\t%s\t%s\t%d\t%s\n" % (root, rel, digest, governed, " ".join(reason.split())))
    scanned = "%d header(s) scanned (%s)" % (len(headers), ", ".join(
        "%s: %d" % (printed(root), count) for root, count in zip(roots, per_root)))
    if contexts:
        scanned += ", %d read as context (%s)" % (len(context), ", ".join(
            "%s: %d" % (printed(ctx), count) for ctx, count in zip(contexts, per_context)))
    else:  # said at every run: a root that depends on another, judged alone, reads nothing of what that one derives
        scanned += ", no context read"
    counted = "%d unit(s) pinned (%d in the script), %d governed line(s); %d derived macro(s)%s" % (
        pinned_units, script_units, pinned_lines, len(derived), (": " + ", ".join(sorted(derived))) if derived else "")
    if total:
        first = []  # what the findings below are read through, printed before them
        for root in roots:
            if os.path.isfile(root):
                first.append("check-abi-macro-split: note: %s is given as a file: it is read under its own name, "
                             "not under the directory it belongs to, so its digests and the script's pins read "
                             "another path -- scan that directory" % printed(root))
        if len(stale) >= 2 and 2 * len(stale) > len(stale) + annotations:
            first.append("check-abi-macro-split: note: %d of the %d annotations read are stale at once: the root "
                         "named is not the one these were pinned under -- scan that one (qb's `src`, a module's "
                         "`src`) before writing any digest" % (len(stale), len(stale) + annotations))
        for line in first + out:
            print(line)
        print()
        if comments:  # a unit to answer, or an annotation that answers none
            print("A line a build mode alone compiles is refused: no text can tell a function's body from a class's,")
            print("so whether it changes a layout is a human's decision. Move it out of the conditional, or end the")
            print("line named with the comment printed under it, its reason written: why nothing these lines do")
            print("changes a layout, a value or a definition used elsewhere, in either mode. The digest pins the")
            print("lines, every character of their literals but a raw string's line splice, the directives of the")
            print("governing conditional that select them, the header's path and the definitions of every name they")
            print("hold, each with the directives that select it, through every macro these expand to or those")
            print("directives name -- not which of those definitions is in force there, nor the lines around them,")
            print("which the reader of every later change reads again.")
        if rewrites:  # what no comment answers: a header refused whole, a line no reason answers, the table's pins
            print("A finding that prints no comment to write -- a header refused whole, a line no reason answers, an")
            print("annotation where none is read, a pin of the script's table -- is rewritten as its finding says.")
        print("check-abi-macro-split: %d finding(s) in %s; %s." % (total, scanned, counted))
        return 1
    for line in out:
        print(line)
    print("check-abi-macro-split: OK -- %s; %s." % (scanned, counted))
    return 0


def run() -> int:
    try:
        code = main(sys.argv)
        sys.stdout.flush()  # an output its reader closed fails here, small or large: exit 2 below
        return code
    except BaseException:  # an internal error, or an output its reader closed, is never a finding: 2, never 1
        try:
            traceback.print_exc()
            # what stdout still holds would be flushed at exit, fail, and make the status 120: it goes nowhere
            os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())
        except BaseException:
            pass
        return 2


if __name__ == "__main__":
    sys.exit(bounded(run, 300))
