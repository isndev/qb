#!/usr/bin/env python3
"""check-abi-macro-split.py — refuse a build-mode macro that changes qb's ABI.

WHY THIS EXISTS
---------------
Twice in one day a *public type* was found to be selected by a build-mode macro:

  * `qb::unordered_map` picked a different container under `NDEBUG`;
  * `qb::Event::id_type` was `EventId` under `NDEBUG` and `const char *` otherwise,
    which moved `Event::dest` from byte 8 to byte 16.

Both are the same defect. `NDEBUG` is not part of a library's identity — a consumer sets
it from `CMAKE_BUILD_TYPE`, which nothing forces to agree with how the installed
`libqb-core.a` was compiled. When a build-mode macro selects a type, member or alignment
in a *header*, the library and its consumer silently disagree about memory layout. qb's
events are memcpy-relocated across cores and the header is shipped in the install tree,
so the failure mode is silent misrouting or a corrupted read, not a link error.

No CMake gate can catch this: `find_package()` runs before generator expressions are
evaluated, and any `add_compile_options(-UNDEBUG)` placed after it escapes. The only
check that sees the truth is one that reads the header the compiler will actually read.
That is this script.

WHAT IT FORBIDS
---------------
Inside a `#if`/`#ifdef`/`#ifndef`/`#elif` conditional on a build-mode macro
(`NDEBUG`, `_DEBUG`, `DEBUG`, or a macro derived from one: `#define`d inside such a
conditional, or whose replacement names a derived macro -- it governs as the macro it
derives from does) in a scanned header, these are errors. The conditional is read WHOLE:
its continuation lines are joined to it (`#if defined(X) \\` / `&& !defined(NDEBUG)`), and so
are the lines a block comment it opened runs over (`#if defined(X) /* ...` / `... */ &&
!defined(NDEBUG)`: a comment is one space before any directive is read).

  1. an alignment: `alignas(...)`, `#pragma pack`, `__declspec(align(...))`,
     `__attribute__((aligned / packed))`, `[[gnu::aligned / packed]]` -- in any position
     of its list: `[[nodiscard, gnu::aligned(8)]]`, `__attribute__((unused,
     aligned(8)))`, `__declspec(noinline align(8))` --, and the project's alignment
     macros -- a name the scanned headers `#define` as one of those, or any `QB_*ALIGN*`
  2. a type alias           `using X = ...;`  /  `typedef ...;` -- wherever it stands on
     its line: behind an attribute (`[[maybe_unused]] typedef ...;`) or a macro that takes
     no `;`, and in the REPLACEMENT of a `#define` the conditional governs (`#define
     QB_ID_DECL using id_type = std::uint16_t`: the declaration, carried by a macro)
  3. a class/struct/union/enum DEFINITION (a forward declaration is fine), in such a
     replacement too
  4. a NON-STATIC DATA MEMBER, read STRUCTURALLY: at class scope, every declaration
     that is not a member function, a static member, a `using` / `typedef`, a `friend`,
     a `static_assert`, a template or a nested type -- whatever its declarator: an
     initializer (`T x = v;`, `T x{};`), a pointer or a reference in any style
     (`T *p;`, `T &r;`), east const, a type of several words (`unsigned long long x;`,
     `struct S s;`, `enum E e;`), a bit-field, several declarators (`int a, b;`), an
     array of several bounds, template arguments that hold parentheses
     (`std::function<void()> f;`), a nested name (`typename T::type x;`), a pointer to
     function (`void (*fn)(int);`) or to member (`void (Event::*pm)(int);`) -- behind a
     calling convention or a macro too (`void (__cdecl *fn)(int);`, `void (WINAPI
     *fn)(DWORD);`, `int (DEP_UNUSED *p);`, `void (__cdecl Event::*pm)(int);`) --, an
     attribute, and a declaration written over several lines, one of which the
     conditional governs
  5. a VIRTUAL function declared at class scope (`virtual`, `override`, `final`): a
     slot of the vtable, and the pointer to it, in one build mode alone
  6. a BASE CLASS: a line of a class head that the conditional governs when the head
     began outside it
  9. an `#include` at class scope: the file it names declares members there, and the
     directive is no code this reads

And anywhere in a scanned header, conditional or not:

  7. `qb::debug` -- the `constexpr bool` that qb/io.h derives from `NDEBUG` -- as a
     template argument, an array bound or the operand of `alignas`
  8. a macro derived from a build-mode macro, expanded in a class head, in a declaration
     at class scope -- a member, a base or a `virtual` behind a `#define` -- or in a type
     alias WHEREVER it stands (`using id_type = QB_ID_T;` at namespace scope, under no
     conditional, then `struct Event { id_type id; };`: the 2026-08 defect, through a
     macro) -- behind an attribute or a macro too (`[[maybe_unused]] typedef QB_ID_T
     id_type;`) --; and such a macro that CARRIES a declaration -- an alias or a type's
     definition in its replacement, or in the replacement of a macro it expands --,
     expanded outside class scope (`#define QB_ID_DECL using id_type = QB_ID_T`, then
     `QB_ID_DECL;`)
 10. a header whose braces this cannot follow (below): the structural rules 4, 5, 6 and 8
     are off for it, so it is an error of its own unless a line of the header says why --
     `// abi-lint: unfollowed <reason>` --, and that line is an error where the braces
     ARE followed, or with no reason

Outside class scope -- at namespace scope, in a function body -- rule 4 is the first
version's SHAPE match (`Type name;` with no initialiser and no `(`), unchanged.

WHAT IT ALLOWS
--------------
Everything that changes behaviour but not layout: `assert`, `static_assert`, logging,
`fprintf` diagnostics, `constexpr bool` flags, statements, function bodies, member
functions and static members declared under the conditional, and `#define`s that do
not name a type. Those are why the conditionals qb has today pass. (They still leave a
formal ODR difference on inline functions containing `assert()` — see
dev/analysis/EVENT-ID-ABI-3.0.md §3.4 — but they change no layout.)

HOW IT READS A HEADER, AND WHAT IT STILL DOES NOT SEE
-----------------------------------------------------
It is not a compiler. Comments and literals are blanked, the preprocessor's
conditionals are followed (each branch read from the scope its `#if` began in), and
braces are matched to tell a class's scope from a namespace's, a function's body or an
initializer's. A declaration at class scope is then classified by its shape: a
parameter list makes a function, `static` a static member, anything else a data
member. A name in capitals before a parenthesis is read as a macro's -- unless it stands
where a function's own name does: as the constructor or destructor of its class, or
behind exactly one type AND before what ends a function's declarator (`void RESET();`,
`void RESET() const noexcept {`, `= 0`, `-> T`, `&&`, an attribute): a name behind its
parenthesis makes it a macro, and the declaration a data member's (`int DEP_ATTR(8)
debug_x;`), and so do an array's bound, a bit-field's width or a second declarator. And
`void (*get())(int);` is the function it declares only where a parenthesis stands
directly behind the declared name: one inside an array's bound declares no function
(`void (*hooks[sizeof(void *)])(int);` is an array of pointers, a data member). A
parenthesised group that begins with a NAME before its pointer operator -- a calling
convention, a macro, an attribute -- is a declarator too where it stands directly behind
the declaration's type and before another group, an initializer or the declaration's end
(`void (__cdecl *hook)(int);`, `void (WINAPI *hook)(DWORD);`, `int (DEP_UNUSED *p);`);
behind a name it is a parameter list (`void RESET(Event *other);`), and behind the
class's own name with nothing after it, its constructor's (`Event(Event *parent);`). A
pointer to member's operator is its class's qualified NAME before the `*` -- names joined
by `::`, a template-id among them (`Event::*`, `A::B::*`, `T<int, long>::*`), behind a
calling convention or a macro too (`void (__cdecl Event::*pm)(int);`) --; a type's words
before that name make the group a parameter list (`void visit(int Event::*field) const;`,
`Event(int Event::*f);`: functions, which the first qualified prefix read as data
members). What that reading misses, by construction:

  * a layout selected by `qb::debug` named WITHOUT its namespace (`debug` alone, inside
    `namespace qb`), or through a variable or a trait computed from it;
  * a build-mode macro tested in an expression (`#if` aside): `sizeof`, a template
    argument or an array bound that names `NDEBUG`-derived constants other than
    `qb::debug`;
  * a macro defined OUTSIDE the scanned roots from a build-mode macro (a compiler's, a
    dependency's), and a macro that derives from one through `#if defined(X)` in a file
    the scan does not read;
  * a derived macro expanded where no rule looks: a function's parameter or return type,
    an enumeration's underlying type, a variable or a constant at namespace scope that a
    type then reads (`inline constexpr std::size_t n = QB_N; struct S { char a[n]; };`),
    a template argument outside an alias and outside a class;
  * a declaration a macro CARRIES when it is none of the two this looks for in a
    replacement -- an alias, a type's definition at the replacement's beginning --: a
    variable or a constant a type then reads, a definition behind other tokens of the
    replacement, a replacement built by `##`; an alias of a derived macro whose KEYWORD
    a macro defined under no conditional supplies (`#define QB_TYPEDEF typedef`, then
    `QB_TYPEDEF QB_ID_T id_type;`); and a carrying macro defined outside the scanned
    roots;
  * a function-like macro invoked at class scope with no `;` after it, which is read as
    part of the declaration that follows; a member declared with a parenthesised
    declarator-id (`int (x);`, `int (__cdecl x);`), read as a function; a pointer or a
    reference to the class's OWN type declared in parentheses behind a macro, with
    nothing after the group (`Event (DEP_UNUSED *next);`: spelled as the constructor
    `Event(Event *parent);` is, and read as it); and a data member whose declarator
    a macro from OUTSIDE the scanned roots produces directly behind its type with
    nothing but a function's own qualifiers after it (`Flags DEP_FIELD(mask);`, `int
    DEP_ATTR(8) DEP_FIELD(x);`): a name in capitals behind one type is read as a
    function's own unless the scanned headers `#define` it or it carries the project's
    prefix (`QB_`, `QBM_`, `QEV_`). The other way -- a false positive, one annotated
    line --: a function named in capitals with a name behind its parameter list that is
    none of a function's qualifiers (`void RESET() DEP_COLD;`) is read as a data member;
  * a directive spelled with a digraph or a trigraph (`%:ifndef NDEBUG`, `??=if`): it is
    read as code;
  * an alignment attribute written over several lines, its keyword on a line of its own
    (rule 1 reads a line at a time);
  * an `#include` under a build-mode conditional OUTSIDE class scope whose file declares
    types or aliases (the file is read on its own when it lies under the scanned roots,
    with no knowledge of the conditional that includes it);
  * a header whose braces do not balance once comments and literals are blanked -- a
    brace a macro supplies, a brace the two branches of an `#if` do not agree on in a
    way the snapshot of the scope cannot follow: rule 10 refuses it, and with its
    `abi-lint: unfollowed <reason>` line the shape rule ALONE reads its declarations: a
    member with an initializer, a base or a virtual function under a build-mode
    conditional are not seen in that header (the note the run prints says so);
  * anything in a file the scan excludes (vendored code) or that is not a header.

The bias is deliberate — a false positive costs one annotated line, a false negative
costs silent memory corruption in a consumer — and the escape hatch below is how a
line the reading takes wrongly is resolved.

ESCAPE HATCH
------------
A line may be exempted with a trailing comment:

    // abi-lint: allow <reason>

The reason is mandatory; a bare `abi-lint: allow` is itself an error, so an exemption
always carries an argument someone had to write down. A declaration written over
several lines is exempted by the comment on any of the lines the conditional governs.

USAGE
-----
    ./scripts/check-abi-macro-split.py            # scans src/ from the qb root
    ./scripts/check-abi-macro-split.py DIR [DIR…]

Exit status: 0 clean, 1 findings, 2 usage/IO error.
"""

from __future__ import annotations

import copy
import os
import re
import sys

BUILD_MODE_MACROS = ("NDEBUG", "_DEBUG", "DEBUG")

HEADER_SUFFIXES = (".h", ".hh", ".hpp", ".hxx", ".tpp", ".ipp", ".inl")

# Directories that are not qb's own public surface.
EXCLUDED_PARTS = ("/vendor/", "/modules/", "/build/", "/tests/", "/third_party/")

COND_OPEN = re.compile(r"^\s*#\s*(if|ifdef|ifndef)\b(.*)$")
COND_ELIF = re.compile(r"^\s*#\s*(elif|elifdef|elifndef|else)\b(.*)$")
COND_CLOSE = re.compile(r"^\s*#\s*endif\b")
DIRECTIVE = re.compile(r"^\s*#")
DEFINE = re.compile(r"^\s*#\s*define\s+([A-Za-z_]\w*)(.*)$")
INCLUDE = re.compile(r"^\s*#\s*include\b")

ALLOW = re.compile(r"//\s*abi-lint:\s*allow\b(?P<reason>.*)$")
UNFOLLOWED = re.compile(r"//\s*abi-lint:\s*unfollowed\b(?P<reason>.*)$")

# An alignment, wherever it stands in its list: `[[nodiscard, gnu::aligned(8)]]`, `__attribute__((unused,
# aligned(8)))`, `__declspec(noinline align(8))` -- the first version anchored each as the FIRST of its list.
ALIGNMENT = (
    r"alignas\s*\(|#\s*pragma\s+pack\b"
    r"|__declspec\s*\((?:[^()]|\([^()]*\))*?\balign\s*\("
    r"|__attribute__\s*\(\s*\((?:[^()]|\([^()]*\))*?\b_*(?:aligned|packed)_*\b"
    r"|\[\[[^\[\]]*?\b(?:gnu|clang)\s*::\s*(?:aligned|packed)\b"
    r"|\[\[\s*using\s+(?:gnu|clang)\s*:[^\[\]]*?\b(?:aligned|packed)\b"
)
ALIGNMENT_RE = re.compile(ALIGNMENT)

RULE_ALIGNMENT = "alignment directive selected by a build-mode macro"
RULE_ALIAS = "type alias selected by a build-mode macro"
RULE_TYPE = "type DEFINITION inside a build-mode conditional"
RULE_MEMBER = "data member declared inside a build-mode conditional"
RULE_VIRTUAL = "virtual function declared inside a build-mode conditional"
RULE_BASE = "base class selected by a build-mode macro"
RULE_DEBUG = "qb::debug selects a template argument, an array bound or an alignment"
RULE_EXPANDS = "macro defined under a build-mode conditional expands at class scope"
RULE_EXPANDS_ALIAS = "macro defined under a build-mode conditional expands in a type alias"
RULE_EXPANDS_TYPE = "macro defined under a build-mode conditional expands to a type definition"
RULE_INCLUDE = "#include at class scope inside a build-mode conditional"
RULE_UNFOLLOWED = "braces not followed: the structural rules cannot read this header"
RULE_FOLLOWED = "`abi-lint: unfollowed` on a header whose braces are followed"
RULE_NO_REASON = "`abi-lint: allow` without a reason"
RULE_UNFOLLOWED_NO_REASON = "`abi-lint: unfollowed` without a reason"

# An alias, wherever it stands in a line, in a declaration written over several lines or in a macro's replacement:
# behind `template <...>`, an attribute (`[[maybe_unused]] typedef T x;`) or a macro that takes no `;` -- the first
# versions anchored it at the first token. `using X;` and `using namespace N;` are none: no `=`.
ALIAS = re.compile(r"\b(?:using\s+[A-Za-z_]\w*\s*(?:\[\[.*?\]\]\s*)?=(?!=)|typedef\b)")
TYPE_RE = re.compile(r"^\s*(?:template\s*<[^>]*>\s*)?(?:struct|class|union|enum)\b(?![^{;]*;\s*$)")
# The first version's rule 4, kept for what is not at class scope: `Qualified::Type  name;` /
# `Type *name;` — no '(', no '=', not a statement keyword.
SHAPE_RE = re.compile(
    r"^\s*(?!return\b|delete\b|throw\b|break\b|continue\b|goto\b|case\b|using\b|friend\b)"
    r"(?:(?:const|volatile|mutable|static|inline|constexpr|unsigned|signed)\s+)*"
    r"[A-Za-z_][\w:]*(?:\s*<[^;()]*>)?(?:\s*[*&]+)?\s+"
    r"[A-Za-z_]\w*\s*(?:\[[^\];]*\])?\s*;\s*$"
)

IDENT = re.compile(r"[A-Za-z_]\w*")
OPERATOR = re.compile(
    r"\boperator\s*(?:\(\s*\)|\[\s*\]|<=>|<<=|>>=|<<|>>|->\*|->|<=|>=|==|!=|&&|\|\||\+\+|--"
    r"|[-+*/%^&|~!=<>,]=?|new\b(?:\s*\[\s*\])?|delete\b(?:\s*\[\s*\])?|co_await\b|\"\s*\"\s*\w+)"
)
ACCESS = re.compile(r"^\s*(?:(?:public|private|protected)\s*:(?!:)\s*)+")
NOT_A_MEMBER = ("using", "typedef", "friend", "static_assert", "template", "namespace", "concept", "requires")
# What may stand before a parenthesis without making a function of the declaration.
NO_CALL = r"\b(?:alignas|__attribute__|__declspec|decltype|__typeof__|typeof|noexcept|requires|sizeof)\s*\(\)"
MACRO_CALL = re.compile(r"\b([A-Z][A-Z0-9_]{2,})\s*\(\)")
CAPITALS = re.compile(r"^[A-Z][A-Z0-9_]{2,}$")
PROJECT_PREFIXES = ("QB_", "QBM_", "QEV_")  # a name in capitals that begins so is a macro of the project's, never a function
# What a declaration's type is made of when it is no name of the program's: the fundamental types' words, and the
# words that are neither a type nor a declarator's name.
TYPE_WORDS = frozenset("void bool char wchar_t char8_t char16_t char32_t short int long signed unsigned float double auto".split())
NO_NAME = frozenset(("static inline constexpr consteval constinit virtual explicit friend mutable extern thread_local const volatile "
                     "typename register struct class union enum template").split())
QUALIFIED = re.compile(r"[A-Za-z_]\w*(?:\s*<>)?(?:\s*::\s*[A-Za-z_]\w*(?:\s*<>)?)*")
# What may follow the parameter list of a FUNCTION's declarator, in a flattened declaration: its qualifiers -- an
# attribute is `[[]]` there, an array's bound `[]` --, then the declaration's end, a body, `= 0` / `= default` / `=
# delete`, a trailing return type, a requires-clause or a function-try-block. Anything else behind a name in capitals
# and its parenthesis -- a declarator's name, a bound, a bit-field's width, a comma -- makes that name a macro's.
ENDS_A_FUNCTION = re.compile(
    r"\s*(?:(?:const\b|volatile\b|noexcept\b|override\b|final\b|&&?|\[\[\]\]|throw\s*\(\))\s*)*(?:$|;|\{\}|=|ARROW\b|requires\b|try\b)")
# The class a pointer to member names before its `::*`: a qualified NAME and nothing else -- names joined by `::`, a
# template-id among them (`Event::`, `A::B::`, `T<int, long>::`, `::Event::`), white space alone between them. A
# parameter's type words stand BEFORE it (`int Event::*field`): the first prefix, `[\w:<>\s]*::`, took them for part of
# the name, and a member function whose parameter is a pointer to member was read as a data member (review 17, d4).
ANGLES = r"<(?:[^<>;{}]|<(?:[^<>;{}]|<[^<>;{}]*>)*>)*>"
MEMBER_OF = rf"(?:::\s*)?(?:[A-Za-z_]\w*\s*(?:{ANGLES}\s*)?::\s*)+"
MEMBER_OF_RE = re.compile(MEMBER_OF)
# The pointer, reference and member-pointer operators a parenthesised declarator begins with, and their qualifiers.
POINTER_OPS = re.compile(rf"(?:{MEMBER_OF})?[*&^]\s*(?:(?:[*&^]|const\b|volatile\b)\s*)*")
DECLARED_NAME = re.compile(r"[A-Za-z_]\w*(?:\s*::\s*~?[A-Za-z_]\w*)*\s*")


def spaces(text: str) -> str:
    """`text` with everything but its newlines made a space."""
    return "".join("\n" if c == "\n" else " " for c in text)


def blank(text: str, open_lines: set[int] | None = None) -> str:
    """The header with comments and the contents of literals blanked, every line kept. `open_lines`, when given,
    receives the lines (from 0) that END inside a block comment: the next line continues what that one began --
    a directive too, which the comment does not end (translation phase 3 makes the comment one space before phase 4
    reads a directive: `#if defined(X) /* ...` / `... */ && !defined(NDEBUG)` is ONE conditional)."""
    out: list[str] = []
    i, n = 0, len(text)
    line = counted = 0  # the line of `counted`, kept for the block comments alone
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if c == "/" and nxt == "/":
            j = text.find("\n", i)
            j = n if j < 0 else j
            while j < n and text[j - 1] == "\\":  # a comment continued by a backslash
                k = text.find("\n", j + 1)
                j = n if k < 0 else k
            out.append(spaces(text[i:j]))
            i = j
        elif c == "/" and nxt == "*":
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            if open_lines is not None:
                line += text.count("\n", counted, i)
                counted = i
                open_lines.update(range(line, line + text.count("\n", i, j)))
            out.append(spaces(text[i:j]))
            i = j
        elif c == '"':
            raw = re.compile(r'"([^()\\\s]{0,16})\(').match(text, i) if re.search(r"(?:^|[^\w])(?:u8|u|U|L)?R$", text[max(0, i - 4):i]) else None
            if raw:
                end = text.find(")" + raw.group(1) + '"', raw.end())
                end = n if end < 0 else end + len(raw.group(1)) + 2
                out.append('"' + spaces(text[i + 1:end - 1]) + '"')
                i = end
                continue
            j = i + 1
            while j < n and text[j] not in '"\n':
                j += 2 if text[j] == "\\" else 1
            j = min(j, n)
            closed = j < n and text[j] == '"'
            out.append('"' + spaces(text[i + 1:j]) + ('"' if closed else ""))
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
            out.append("'" + spaces(text[i + 1:j]) + ("'" if closed else ""))
            i = j + 1 if closed else j
        else:
            out.append(c)
            i += 1
    return "".join(out)


def declares_a_function(inner: str) -> bool:
    """Whether the inside of a parenthesised declarator -- `*get()` of `void (*get())(int);` -- declares a FUNCTION:
    a parenthesis stands DIRECTLY behind the declared name, which may itself lie in a group of its own (`*(*get())(int)`:
    a function that returns a pointer to a function that returns one). A parenthesis anywhere else declares none:
    in an array's bound -- `*hooks[sizeof(void *)]`, `*hooks[std::size(names)]`, `*hooks[COUNT_OF(x)]` are arrays of
    pointers, data members (the round-16 reading took any `name(` in the group for a parameter list) -- or behind a
    group that holds a pointer (`*(*fn)(int)`: a pointer to function)."""
    ops = POINTER_OPS.match(inner)
    rest = inner[ops.end():] if ops else inner.lstrip()
    if rest.startswith("("):
        depth = 0
        for k, ch in enumerate(rest):
            depth += (ch == "(") - (ch == ")")
            if depth == 0:
                return declares_a_function(rest[1:k].strip())
        return False
    name = DECLARED_NAME.match(rest)
    return bool(name) and rest[name.end():].startswith("(")


def led_declarator(inner: str) -> str:
    """The inside of a parenthesised group from its pointer operator on, when NAMES ALONE stand before that operator --
    a calling convention, a macro, an attribute with the parenthesis of its own: `__cdecl *hook` gives `*hook`, `WINAPI
    *hooks[4]` gives `*hooks[4]`, `__attribute__((cdecl)) *hook` gives `*hook`, and a pointer to member's operator from
    its class's qualified name on, `__cdecl Event::*pm` gives `Event::*pm` -- and a declared name or a group stands
    behind it; "" for anything else. A parameter list begins with a type's words (`int *p`, `const Event &e`, `int
    Event::*field`) or its qualified name (`std::string *s`), holds a comma or a default argument, or names nothing
    behind its operator (`Event *`). `Event *p` and `Other Event::*f` are read as led by a name too: what stands AROUND
    the group tells a parameter of a constructor from a declarator (`stands_behind_a_type()`)."""
    i, n, led = 0, len(inner), False
    while i < n:
        if inner[i].isspace():
            i += 1
            continue
        if inner[i] in "*&^":
            break
        member = MEMBER_OF_RE.match(inner, i)
        if member and inner.startswith("*", member.end()):
            break  # `Event::*`, `A::B::*`, `T<int, long>::*`: a pointer to member's operator, behind its leading names
        name = IDENT.match(inner, i)
        if not name or name.group() in TYPE_WORDS or name.group() in NO_NAME:
            return ""
        i, led = name.end(), True
        k = i
        while k < n and inner[k].isspace():
            k += 1
        if inner.startswith("::", k) or inner.startswith("<", k):
            return ""  # a qualified name or a template-id: a type, a parameter's
        if k < n and inner[k] == "(":  # the parenthesis a leading name takes: `__attribute__((cdecl))`, `__declspec(x)`
            depth = 0
            for j in range(k, n):
                depth += (inner[j] == "(") - (inner[j] == ")")
                if depth == 0:
                    break
            if depth:
                return ""
            i = j + 1
    if not led or i >= n:
        return ""
    part = inner[i:]
    ops = POINTER_OPS.match(part)
    if not ops or not re.match(r"[A-Za-z_(]", part[ops.end():]):
        return ""
    depth = 0
    for ch in part[ops.end():]:  # behind the operator: a template-id's comma before it (`T<int, long>::*`) is none
        depth += (ch in "([{") - (ch in ")]}")
        if depth == 0 and ch in ",=":
            return ""
    return part


def stands_behind_a_type(before: str, after: str, own: str, macros: frozenset[str]) -> bool:
    """Whether a parenthesised group stands where a DECLARATOR does and a parameter list cannot: directly behind the
    declaration's type -- `void (`, `unsigned long (`, `DWORD (`, `const char *(` -- or behind the comma of an earlier
    declarator, AND before another group (`(WINAPI *hook)(int)`, `(WINAPI *hooks)[4]`) or the declaration's end, its
    initializer or its next declarator. `before`: the declaration up to the group, its earlier groups collapsed;
    `after`: what follows the group. A parameter list stands behind a NAME -- `void RESET(Event *other)`, `bool
    equal(Event const *other)` -- or behind the class's own name, as its constructor's: `Event(Event *parent);` is one,
    `Event (WINAPI *make)(int);` -- another group behind it -- a pointer to a function that returns an Event."""
    tail = after.lstrip()
    another_group = tail[:1] in ("(", "[")
    if not (another_group or tail == "" or tail[:1] in ("=", ",", ";")):
        return False
    head = before.rstrip()
    if head.endswith(","):
        return True
    # `alignas(8)`, a macro's call between the type and the group (`int DEP_ATTR(8) (WINAPI *p)(int);`): no part of the type
    head = re.sub(r"\b[A-Za-z_]\w*\s*\(\)", " ", head).rstrip()
    if not re.search(r"[\w>*&]$", head):
        return False
    while True:
        plain = re.sub(r"<[^<>]*>", "<>", head)
        if plain == head:
            break
        head = plain
    words, named = 0, []
    for token in QUALIFIED.findall(head):
        if token in NO_NAME or token in macros or token.startswith(PROJECT_PREFIXES):
            continue
        if token in TYPE_WORDS:
            words += 1
        else:
            named.append(token)
    if not ((words > 0 and not named) or (words == 0 and len(named) == 1)):
        return False  # a type AND a name stand before the group: a function's parameter list
    return another_group or not (own and named and named[0] == own)


def flatten(text: str, own: str | None = None, macros: frozenset[str] = frozenset()) -> str:
    """A declaration with its groups collapsed: `()` -- `(*)` for a declarator, `(*name)` --, `[]` -- `[[]]` for an
    attribute, which is no array's bound --, `{}` and `<>`; an operator's name made `operator_`. With `own` -- the
    name of the class whose scope the declaration stands at, "" for none known: a declaration AT CLASS SCOPE -- a
    group that begins with a name before its pointer operator is a declarator too where it stands behind the
    declaration's type: `void (__cdecl *hook)(int);`, `void (WINAPI *hook)(DWORD);`, `int (DEP_UNUSED *p);` (the
    round-17 reading took a group for a declarator only when it BEGAN with `*`, `&`, `^` or a qualified name before
    one, and read those three as functions)."""
    t = OPERATOR.sub(" operator_ ", text).replace("->", " ARROW ")
    out: list[str] = []
    i, n = 0, len(t)
    pairs = {"(": ")", "[": "]", "{": "}"}
    while i < n:
        c = t[i]
        if c in pairs:
            depth, j = 1, i + 1
            while j < n and depth:
                if t[j] in pairs:
                    depth += 1
                elif t[j] in ")]}":
                    depth -= 1
                j += 1
            inner = t[i + 1:j - 1].strip()
            if c == "(" and re.match(rf"(?:{MEMBER_OF})?[*&^]", inner):
                # `(*fn)` declares a pointer, `(Event::*pm)` a pointer to member -- the class's qualified name and
                # nothing before it: `(int Event::*field)` is a parameter list --; `(*get())` -- a parameter list
                # directly behind the declared name -- declares a function that returns one (`void (*get())(int);`):
                # its own `()` is kept for the reader of the declaration
                out.append(" returns_declarator_ () " if declares_a_function(inner) else "(*)")
            elif c == "(" and own is not None and led_declarator(inner) and stands_behind_a_type("".join(out), t[j:], own, macros):
                # `(__cdecl *hook)`, `(WINAPI *hook)`, `(DEP_UNUSED *p)` behind the declaration's type: a declarator
                # whose pointer operator a calling convention or a macro precedes -- and `(__cdecl *get())` a function
                out.append(" returns_declarator_ () " if declares_a_function(led_declarator(inner)) else "(*)")
            elif c == "[" and inner.startswith("[") and inner.endswith("]"):
                out.append("[[]]")  # an attribute: what may follow a function's parameter list, where a bound may not
            else:
                out.append(c + pairs[c])
            i = j
        else:
            out.append(c)
            i += 1
    t = "".join(out)
    # Template brackets: a `<` that follows a name, `template` or another closing bracket.
    out = []
    i, n = 0, len(t)
    while i < n:
        c = t[i]
        if c == "<" and re.search(r"(?:[\w>]|\btemplate)\s*$", t[:i]):
            depth, j = 1, i + 1
            while j < n and depth:
                if t[j] == "<":
                    depth += 1
                elif t[j] == ">":
                    depth -= 1
                j += 1
            if depth == 0:
                out.append("<>")
                i = j
                continue
        out.append(c)
        i += 1
    return "".join(out)


def before_initializer(flat: str) -> str:
    """What stands before the first `=` of a flattened declaration: its specifiers and its declarator."""
    m = re.search(r"(?<![=!<>])=(?!=)", flat)
    return flat[:m.start()] if m else flat


def names_a_function(before: str, name: str, own: str, macros: frozenset[str], after: str = "") -> bool:
    """Whether `name`, written in capitals before a parenthesis, stands where a FUNCTION's name does and not a
    macro's: as the constructor or the destructor of the class `own`, or behind exactly one type -- `void RESET()`,
    `unsigned long RESET()`, `Result RESET()`, `std::size_t COUNT()` -- AND before what ends a function's declarator
    (`after`, what follows its parenthesis: `ENDS_A_FUNCTION`). A parameter list is never followed by a declarator's
    name: `int DEP_ATTR(8) debug_x;` and `std::atomic<int> DEP_ATTR(64) debug_n = 0;` invoke a macro behind their
    type and declare a data member (the round-16 reading asked nothing of what follows, and took both for
    functions); nor by a bound, a bit-field's width or a second declarator. Never a name the scanned headers
    `#define` (`macros`), nor one that carries the project's prefix: `Flags QB_FIELD(mask);` declares what the macro
    expands to, a data member as far as this can tell. Behind a type AND a name it is a macro invoked after a
    declarator (`int x GUARDED_BY(mutex);`), and with nothing before it a macro that declares (`QB_ALIGNED(8) int
    x;`): both leave the declaration a data member's. A name in capitals with no parenthesis (`QB_NODISCARD`) is
    neither a type nor a name."""
    if name in macros or name.startswith(PROJECT_PREFIXES):
        return False
    if own and name == own:
        return True
    if not ENDS_A_FUNCTION.match(after):
        return False
    words = named = 0
    for token in QUALIFIED.findall(before):
        if token in NO_NAME or CAPITALS.match(token):
            continue
        if token in TYPE_WORDS:
            words += 1
        else:
            named += 1
    return (words > 0 and named == 0) or (words == 0 and named == 1)


def calls(flat: str, own: str = "", macros: frozenset[str] = frozenset()) -> str:
    """A flattened declaration with the parentheses that make no function of it taken out: an operand of `alignas`,
    `decltype` and their like, a declarator -- `(*fn)(int)`, `(*table)[4]` --, and a macro's arguments: a name in
    capitals before a parenthesis, unless it stands where a function's own name does (`names_a_function()`: the first
    version read `void RESET();` as a data member)."""
    flat = re.sub(NO_CALL, " ", re.sub(r"\(\*\)(?:\s*(?:\(\)|\[\]))*", " declarator_ ", flat))
    out: list[str] = []
    last = 0
    for m in MACRO_CALL.finditer(flat):
        if names_a_function(flat[:m.start()], m.group(1), own, macros, flat[m.end():]):
            continue
        out.append(flat[last:m.start()])
        out.append(" ")
        last = m.end()
    out.append(flat[last:])
    return "".join(out)


def class_name(head: str) -> str:
    """The name a class head declares: its last name before the base clause, `final` aside."""
    names = [name for name in IDENT.findall(re.split(r"(?<!:):(?!:)", flatten(head), maxsplit=1)[0]) if name != "final"]
    return names[-1] if names else ""


def classify_member(text: str, own: str = "", macros: frozenset[str] = frozenset()) -> str:
    """What a declaration at class scope is: 'data', 'function', 'virtual' or 'other'. `own`: the class's name;
    `macros`: the names the scanned headers `#define`."""
    t = ACCESS.sub("", text)
    flat = re.sub(r"^(?:\s*(?:\[\[\]\]|\[\])\s*)+", "", flatten(t, own, macros)).strip()
    if not flat:
        return "other"
    names = IDENT.findall(flat)
    if not names or names[0] in NOT_A_MEMBER:
        return "other"
    head = before_initializer(flat)
    if "static" in IDENT.findall(head):
        return "other"  # a static member: no part of an object
    function = "operator" in IDENT.findall(head) or "operator_" in head or "()" in calls(head, own, macros)
    if function:
        if re.search(r"\bvirtual\b", head) or re.search(r"\(\)[\w\s&]*\b(?:override|final)\b", flat):
            return "virtual"
        return "function"
    first = names[0]
    if first in ("class", "struct", "union", "enum"):
        if "{}" in flat:
            return "data" if IDENT.search(flat.split("{}", 1)[1]) else "other"  # `struct S {...} s;` declares s
        rest = flat[len(first):]
        if first == "enum":
            rest = re.sub(r"^\s*(?:class|struct)\b", "", rest).split(":", 1)[0]
        return "data" if len(re.findall(r"[A-Za-z_]\w*(?:\s*::\s*[A-Za-z_]\w*)*", rest)) >= 2 else "other"
    return "data"


class Scope:
    """One level of braces: what it is, and the declaration being read in it."""

    __slots__ = ("kind", "name", "buf", "lines", "paren", "pending_end")

    def __init__(self, kind: str, name: str = "") -> None:
        self.kind = kind  # 'ns', 'class', 'enum', 'init' (a braced initializer) or 'other' (a function's body)
        self.name = name  # a class's own name: what its constructors and its destructor are written with
        self.buf: list[str] = []
        self.lines: dict[int, bool] = {}  # the lines of the declaration: whether a build-mode conditional governs each
        self.paren = 0
        self.pending_end = False  # a function's braces just closed: the declaration ends unless `,` or `{` follows

    def reset(self) -> None:
        self.buf, self.lines, self.paren, self.pending_end = [], {}, 0, False


class Reader:
    """Follows the braces of one header and classifies what is declared at class scope."""

    def __init__(self, derived: frozenset[str], macros: frozenset[str] = frozenset(), carried: dict[str, str] | None = None) -> None:
        self.stack = [Scope("ns")]
        self.derived = derived
        self.macros = macros  # every name the scanned headers `#define`: never a function's own name
        self.carried = carried or {}  # the derived macros whose replacement IS a declaration: 'alias' or 'type'
        self.found: list[tuple[int, str, tuple[int, ...]]] = []  # (line, rule, the governed lines of the declaration)
        self.underflow = False
        self.lost_at = 0  # the line of the first closing brace that matched no opening one

    def snapshot(self) -> list[Scope]:
        return copy.deepcopy(self.stack)

    def restore(self, stack: list[Scope]) -> None:
        self.stack = copy.deepcopy(stack)

    def group_kind(self, top: Scope) -> str:
        """What the brace about to open at `top` is, from what was read before it."""
        if top.paren:
            return "other"  # inside a parenthesis: a lambda's body, a braced argument
        head = "".join(top.buf)
        flat = flatten(head)
        if before_initializer(flat) != flat:
            return "init"
        names = IDENT.findall(flat)
        function = "()" in calls(flat, top.name, self.macros) or "operator" in names or "operator_" in names
        if not function:
            if "namespace" in names or re.match(r'^\s*extern\s*"\s*"\s*$', head):
                return "ns"
            if "enum" in names:
                return "enum"
            if any(key in names for key in ("class", "struct", "union")):
                return "class"
            return "init" if top.kind in ("class", "ns") and names else "other"
        return "other"

    def carries(self, text: str) -> str:
        """The rule a declaration breaks by expanding a macro that carries an alias or a type's definition; "" for none."""
        kinds = {self.carried[name] for name in IDENT.findall(text) if name in self.carried}
        return RULE_EXPANDS_ALIAS if "alias" in kinds else RULE_EXPANDS_TYPE if kinds else ""

    def function_like(self, top: Scope) -> bool:
        flat = before_initializer(flatten("".join(top.buf)))
        return "()" in calls(flat, top.name, self.macros) or "operator_" in flat

    def end_declaration(self, scope: Scope) -> None:
        text, lines = "".join(scope.buf).strip(), scope.lines
        scope.reset()
        if not text:
            return
        governed = tuple(sorted(n for n, g in lines.items() if g))
        at = governed[0] if governed else min(lines) if lines else 0
        expands = bool(self.derived and self.derived.intersection(IDENT.findall(text)))
        if scope.kind != "class":
            # An alias made of such a macro selects a type wherever it stands -- at namespace scope, and under no
            # conditional: `using id_type = QB_ID_T;`, then `struct Event { id_type id; };` --, behind an attribute or
            # a macro that takes no `;` too. And so does the expansion of a macro that CARRIES the declaration:
            # `QB_ID_DECL;`, whose replacement is the alias, or a type's definition
            if expands and ALIAS.search(text):
                self.found.append((at, RULE_EXPANDS_ALIAS, governed or (at,)))
            elif expands and self.carries(text):
                self.found.append((at, self.carries(text), governed or (at,)))
            return
        if expands:
            self.found.append((at, RULE_EXPANDS, governed or (at,)))
            return
        if not governed:
            return
        what = classify_member(text, scope.name, self.macros)
        if what == "data":
            self.found.append((at, RULE_MEMBER, governed))
        elif what == "virtual":
            self.found.append((at, RULE_VIRTUAL, governed))

    def feed(self, ch: str, line: int, governed: bool) -> None:
        top = self.stack[-1]
        if ch.isspace():
            if top.buf and top.buf[-1] != " ":
                top.buf.append(" ")
            return
        if top.pending_end:
            top.pending_end = False
            if not (ch == ";" or (ch in ",{" and self.function_like(top))):
                self.end_declaration(top)
        if ch == "{":
            kind = self.group_kind(top)
            if kind == "class":
                head = sorted(top.lines)
                late = [n for n in head if top.lines[n]]
                if late and not top.lines[head[0]]:
                    self.found.append((late[0], RULE_BASE, tuple(late)))
                if self.derived and self.derived.intersection(IDENT.findall("".join(top.buf))):
                    self.found.append((head[0] if head else line, RULE_EXPANDS, tuple(late) or (head[0] if head else line,)))
            elif kind == "ns" and self.carried and self.carries("".join(top.buf)):
                # a carrying macro that takes no `;`, read with the namespace that follows it: the head is dropped
                # when that namespace closes, so it is said here
                head = sorted(top.lines)
                self.found.append((head[0] if head else line, self.carries("".join(top.buf)), (head[0] if head else line,)))
            self.stack.append(Scope(kind, class_name("".join(top.buf)) if kind == "class" else ""))
            return
        if ch == "}":
            if len(self.stack) == 1:
                if not self.underflow:
                    self.lost_at = line
                self.underflow = True
                return
            closed = self.stack.pop()
            top = self.stack[-1]
            top.buf.append("{}")
            if top.paren == 0:
                if closed.kind == "ns":
                    top.reset()
                elif closed.kind == "other":
                    top.pending_end = True
            return
        if ch == ";" and top.paren == 0:
            self.end_declaration(top)
            return
        if ch in "([":
            top.paren += 1
        elif ch in ")]":
            top.paren = max(0, top.paren - 1)
        top.buf.append(ch)
        top.lines[line] = top.lines.get(line, False) or governed


def read_lines(path: str) -> list[str]:
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as fh:
            return fh.read().splitlines()
    except OSError as exc:  # pragma: no cover
        print("check-abi-macro-split: cannot read %s: %s" % (path, exc), file=sys.stderr)
        raise SystemExit(2)


def directive_texts(code: list[str], open_lines: frozenset[int] | set[int] = frozenset()) -> list[str | None]:
    """For each blanked line: None when it belongs to no preprocessor directive; at the line that BEGINS a directive,
    the directive whole -- its continuation lines joined to it, the backslashes dropped: `#if defined(X) \\` /
    `&& !defined(NDEBUG)` is ONE conditional, and it names a build-mode macro; and so is `#if defined(X) /* ...` /
    `... */ && !defined(NDEBUG)`: a line that ends inside a block comment (`open_lines`, from `blank()`) is continued
    by the next, the comment being one space of the directive --; and "" at each continuation line, which is read
    with the line that began it."""
    texts: list[str | None] = [None] * len(code)
    i = 0
    while i < len(code):
        if not DIRECTIVE.match(code[i]):
            i += 1
            continue
        parts, j = [], i
        while True:
            line = code[j].rstrip()
            continued = line.endswith("\\")
            parts.append(line[:-1] if continued else line)
            texts[j] = ""
            if not (continued or j in open_lines) or j + 1 == len(code):
                break
            j += 1
        texts[i] = " ".join(parts)
        i = j + 1
    return texts


def replacement(rest: str) -> str:
    """What a `#define` replaces its name with: `rest`, what follows the name, less the parameter list of a
    function-like macro (a parenthesis DIRECTLY behind the name)."""
    if rest.startswith("("):
        depth = 0
        for k, ch in enumerate(rest):
            depth += (ch == "(") - (ch == ")")
            if depth == 0:
                return rest[k + 1:].strip()
        return ""
    return rest.strip()


def carried_by(text: str) -> str:
    """The declaration a macro's replacement IS, of the two a build mode must not select: 'alias' (rule 2, wherever
    it stands in the replacement), 'type' (rule 3: a definition, at its beginning and with its body -- `struct box`
    alone names a type, and the body written where it is expanded is a class head's, rule 8), or "" for neither."""
    return "alias" if ALIAS.search(text) else "type" if TYPE_RE.search(text) and "{" in text else ""


def defined_names(paths: list[str]) -> tuple[frozenset[str], frozenset[str], frozenset[str], dict[str, str]]:
    """The macros the headers derive from a build-mode macro, those they define as an alignment, every name they
    `#define`, and the derived macros that CARRY a declaration. Derived, to a fixpoint: a macro `#define`d inside a
    build-mode conditional -- a conditional on one of them governs as the macro it derives from does --, and a macro
    whose REPLACEMENT names one, wherever it is defined (`#define QB_FIELD QB_DBG(int x;)`, under no conditional: what
    expands `QB_FIELD` expands `QB_DBG`). Carrying, to the same fixpoint: a derived macro whose replacement is an
    alias or a type's definition (`#define QB_ID_DECL using id_type = QB_ID_T`), or names a macro that carries one."""
    directives: list[list[str | None]] = []
    for path in paths:
        opened: set[int] = set()
        directives.append(directive_texts(blank("\n".join(read_lines(path)), opened).split("\n"), opened))
    derived: set[str] = set()
    aligned: set[str] = set()
    defined: set[str] = set()
    carried: dict[str, str] = {}
    while True:
        macros = re.compile(r"\b(" + "|".join(BUILD_MODE_MACROS + tuple(sorted(derived))) + r")\b")
        expands = re.compile(r"\b(" + "|".join(sorted(derived)) + r")\b") if derived else None
        align = re.compile(ALIGNMENT + "".join(r"|\b%s\b" % re.escape(name) for name in sorted(aligned)))
        before = (len(derived), len(aligned), len(carried))
        for texts in directives:
            stack: list[bool] = []
            for text in texts:
                if not text:  # no directive, or a continuation line read with the line that began it
                    continue
                m = COND_OPEN.match(text)
                if m:
                    stack.append(bool(macros.search(m.group(2))))
                    continue
                m = COND_ELIF.match(text)
                if m:
                    if stack and m.group(1) != "else" and macros.search(m.group(2)):
                        stack[-1] = True
                    continue
                if COND_CLOSE.match(text):
                    if stack:
                        stack.pop()
                    continue
                m = DEFINE.match(text)
                if m:
                    defined.add(m.group(1))
                    if any(stack) or (expands is not None and expands.search(m.group(2))):
                        derived.add(m.group(1))
                    if align.search(m.group(2)):
                        aligned.add(m.group(1))
                    if m.group(1) in derived and m.group(1) not in carried:
                        what = carried_by(replacement(m.group(2))) or next(
                            (carried[name] for name in IDENT.findall(m.group(2)) if name in carried), "")
                        if what:
                            carried[m.group(1)] = what
        if before == (len(derived), len(aligned), len(carried)):
            return frozenset(derived), frozenset(aligned), frozenset(defined), carried


def debug_selects(code: str) -> list[int]:
    """The offsets at which `qb::debug` stands as a template argument, an array bound or `alignas`'s operand."""
    hits = []
    for m in re.finditer(r"\bqb\s*::\s*debug\b", code):
        depth: dict[str, int] = {")": 0, "]": 0, ">": 0}
        i = m.start() - 1
        opener = ""
        while i >= 0 and m.start() - i < 600 and code[i] not in ";{}":
            c = code[i]
            if c in ")]>" and not (c == ">" and code[i - 1:i] == "-"):
                depth[c] += 1
            elif c in "([<":
                closer = {"(": ")", "[": "]", "<": ">"}[c]
                if depth[closer]:
                    depth[closer] -= 1
                else:
                    opener = c
                    break
            i -= 1
        before = code[:i].rstrip() if opener else ""
        if opener == "[" or (opener == "<" and re.search(r"[\w>]$", before)) or (opener == "(" and before.endswith("alignas")):
            hits.append(m.start())
    return hits


def scan(path: str, derived: frozenset[str] = frozenset(), aligned: frozenset[str] = frozenset(),
         defined: frozenset[str] = frozenset(), carried: dict[str, str] | None = None) -> tuple[list[tuple[int, str, str]], bool]:
    """Return ([(lineno, rule, source line)], whether the header's braces were followed) for one file."""
    raw = read_lines(path)
    opened: set[int] = set()  # the lines that end inside a block comment: a directive begun there goes on
    text = blank("\n".join(raw), opened)
    code = text.split("\n")
    macros = re.compile(r"\b(" + "|".join(BUILD_MODE_MACROS + tuple(sorted(derived))) + r")\b")
    alignment = re.compile(ALIGNMENT + r"|\bQB_\w*ALIGN\w*\b" + "".join(r"|\b%s\b" % re.escape(name) for name in sorted(aligned)))

    governed = [False] * (len(code) + 1)
    class_scope = [False] * (len(code) + 1)
    conditional = [False] * (len(code) + 1)
    included: set[int] = set()  # the `#include` lines a build-mode conditional governs at class scope
    carrying: dict[int, str] = {}  # the `#define` lines it governs whose replacement is a declaration: which
    reader = Reader(derived, defined, carried)
    stack: list[bool] = []  # is this conditional nesting level governed by a build-mode macro?
    branches: list[tuple[list[Scope], list[Scope] | None]] = []  # the scope each #if began in; what its first branch left
    of_a_conditional = False  # the directive being read, and its continuation lines, is a conditional's
    for n, (line, directive) in enumerate(zip(code, directive_texts(code, opened)), 1):
        if directive == "":  # a continuation line: read with the line that began its directive
            conditional[n] = of_a_conditional
            governed[n] = any(stack)
            continue
        if directive is not None:
            of_a_conditional = True
            m = COND_OPEN.match(directive)
            if m:
                stack.append(bool(macros.search(m.group(2))))
                branches.append((reader.snapshot(), None))
                conditional[n] = True
                continue
            m = COND_ELIF.match(directive)
            if m:
                if stack:
                    # `#else` keeps the governing state of its `#if`; `#elif` may add a macro.
                    if m.group(1) != "else" and macros.search(m.group(2)):
                        stack[-1] = True
                    began, first = branches[-1]
                    if first is None:
                        branches[-1] = (began, reader.snapshot())
                    reader.restore(began)  # each branch is read from the scope its #if began in
                conditional[n] = True
                continue
            if COND_CLOSE.match(directive):
                if stack:
                    stack.pop()
                    began, first = branches.pop()
                    if first is not None:
                        reader.restore(first)  # ... and what follows from what the first branch left
                conditional[n] = True
                continue
            of_a_conditional = False
            governed[n] = any(stack)
            # A file included at class scope declares members there: the directive is no code the reader follows
            if governed[n] and INCLUDE.match(directive) and reader.stack[-1].kind == "class":
                included.add(n)
            # A macro the conditional defines may CARRY the declaration rules 2 and 3 refuse: its replacement is
            # read as the line it will be (`#define QB_ID_DECL using id_type = std::uint16_t`, whole: a replacement
            # written over several lines is one text here)
            m = DEFINE.match(directive)
            if governed[n] and m and carried_by(replacement(m.group(2))):
                carrying[n] = carried_by(replacement(m.group(2)))
            continue
        governed[n] = any(stack)
        class_scope[n] = reader.stack[-1].kind == "class"
        for ch in line:
            reader.feed(ch, n, governed[n])
        reader.feed("\n", n, governed[n])
    followed = len(reader.stack) == 1 and not reader.underflow

    def allowed(n: int) -> bool | None:
        """True: exempted with a reason; None: a bare exemption; False: none."""
        allow = ALLOW.search(raw[n - 1])
        if not allow:
            return False
        return True if allow.group("reason").strip() else None

    findings: dict[int, str] = {}
    for n in range(1, len(code) + 1):
        if not governed[n] or conditional[n]:
            continue
        exempt = allowed(n)
        if exempt:
            continue
        if exempt is None:
            findings[n] = RULE_NO_REASON
            continue
        line = code[n - 1]
        if not line.strip():
            continue
        # Order matters: the first matching rule names the finding, so the most specific diagnosis (alignment) is
        # tested before the more general ones. `class alignas(128) X {` satisfies both the alignment rule and the
        # type-definition rule; "alignment" is the useful message.
        if alignment.search(line):
            findings[n] = RULE_ALIGNMENT
        elif n in included:
            findings[n] = RULE_INCLUDE
        elif n in carrying:
            findings[n] = RULE_ALIAS if carrying[n] == "alias" else RULE_TYPE
        elif ALIAS.search(line):
            findings[n] = RULE_ALIAS
        elif TYPE_RE.search(line):
            findings[n] = RULE_TYPE
        elif not (followed and class_scope[n]) and SHAPE_RE.search(line):
            findings[n] = RULE_MEMBER
    if followed:
        for at, rule, lines in reader.found:
            if any(allowed(n) for n in lines if 0 < n <= len(raw)) or any(n in findings for n in lines):
                continue
            if 0 < at <= len(raw):
                findings[at] = rule
    # A header whose braces the reader lost is read by the first version's shape rule alone -- the blind spot the
    # structural rules closed, back for one file: an error, unless a line of the header says why
    # (`// abi-lint: unfollowed <reason>`); and that line is an error on a header that IS followed.
    said = [(n, UNFOLLOWED.search(line)) for n, line in enumerate(raw, 1)]
    marks = [(n, m.group("reason").strip()) for n, m in said if m]
    for n, reason in marks:
        if not reason:
            findings[n] = RULE_UNFOLLOWED_NO_REASON
        elif followed:
            findings[n] = RULE_FOLLOWED
    if not followed and not marks:
        at = reader.lost_at or len(raw) or 1
        findings.setdefault(min(at, max(len(raw), 1)), RULE_UNFOLLOWED)
    lines_of = [0]
    for line in code:
        lines_of.append(lines_of[-1] + len(line) + 1)
    for offset in debug_selects(text):
        n = max(i for i in range(1, len(lines_of)) if lines_of[i - 1] <= offset)
        if n not in findings and not allowed(n):
            findings[n] = RULE_DEBUG
    return [(n, findings[n], raw[n - 1].strip()) for n in sorted(findings)], followed


def main(argv: list[str]) -> int:
    roots = argv[1:] or ["src"]
    files: list[str] = []
    for root in roots:
        if os.path.isfile(root):
            files.append(root)
            continue
        if not os.path.isdir(root):
            print("check-abi-macro-split: no such path: %s" % root, file=sys.stderr)
            return 2
        for dirpath, _dirnames, filenames in os.walk(root):
            for name in filenames:
                if not name.endswith(HEADER_SUFFIXES):
                    continue
                path = os.path.join(dirpath, name)
                probe = "/" + path.replace(os.sep, "/").lstrip("./") + "/"
                if any(part in probe for part in EXCLUDED_PARTS):
                    continue
                files.append(path)

    if not files:
        print("check-abi-macro-split: no headers found under %s" % ", ".join(roots),
              file=sys.stderr)
        return 2

    files = sorted(files)
    derived, aligned, defined, carried = defined_names(files)
    total = 0
    unfollowed: list[str] = []
    for path in files:
        found, followed = scan(path, derived, aligned, defined, carried)
        if not followed:
            unfollowed.append(path)
        for lineno, rule, text in found:
            total += 1
            print("%s:%d: error: %s" % (path, lineno, rule))
            print("    %s" % text)
    for path in unfollowed:
        print("%s: note: its braces were not followed -- the shape rule alone read its declarations: a member with an "
              "initializer, a base, a virtual function under a build-mode conditional are NOT seen in it" % path)

    if total:
        print()
        print("check-abi-macro-split: %d finding(s) in %d header(s)." % (total, len(files)))
        print("A build-mode macro (%s) must never select a type, a member or an alignment in a"
              % ", ".join(BUILD_MODE_MACROS))
        print("shipped header: a consumer's NDEBUG comes from its own CMAKE_BUILD_TYPE and is")
        print("not required to match the one qb was compiled with, so the two disagree about")
        print("memory layout with no diagnostic. Pick one representation for all build modes,")
        print("or annotate the line `// abi-lint: allow <reason>` if it provably changes no layout.")
        print("A header whose braces are not followed is an error of its own: balance them, or say why")
        print("on a line of the header, `// abi-lint: unfollowed <reason>`.")
        return 1

    print("check-abi-macro-split: OK — %d header(s) scanned (%d followed brace by brace), no build-mode macro selects a "
          "type, member or alignment." % (len(files), len(files) - len(unfollowed)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
