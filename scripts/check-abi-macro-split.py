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
(`NDEBUG`, `_DEBUG`, `DEBUG`, or a macro `#define`d inside such a conditional, which
governs as the macro it derives from does) in a scanned header, these are errors:

  1. an alignment: `alignas(...)`, `#pragma pack`, `__declspec(align(...))`,
     `__attribute__((aligned / packed))`, `[[gnu::aligned / packed]]`, and the project's
     alignment macros -- a name the scanned headers `#define` as one of those, or any
     `QB_*ALIGN*`
  2. a type alias           `using X = ...;`  /  `typedef ...;`
  3. a class/struct/union/enum DEFINITION (a forward declaration is fine)
  4. a NON-STATIC DATA MEMBER, read STRUCTURALLY: at class scope, every declaration
     that is not a member function, a static member, a `using` / `typedef`, a `friend`,
     a `static_assert`, a template or a nested type -- whatever its declarator: an
     initializer (`T x = v;`, `T x{};`), a pointer or a reference in any style
     (`T *p;`, `T &r;`), east const, a type of several words (`unsigned long long x;`,
     `struct S s;`, `enum E e;`), a bit-field, several declarators (`int a, b;`), an
     array of several bounds, template arguments that hold parentheses
     (`std::function<void()> f;`), a nested name (`typename T::type x;`), a pointer to
     function (`void (*fn)(int);`), an attribute, and a declaration written over
     several lines, one of which the conditional governs
  5. a VIRTUAL function declared at class scope (`virtual`, `override`, `final`): a
     slot of the vtable, and the pointer to it, in one build mode alone
  6. a BASE CLASS: a line of a class head that the conditional governs when the head
     began outside it

And anywhere in a scanned header, conditional or not:

  7. `qb::debug` -- the `constexpr bool` that qb/io.h derives from `NDEBUG` -- as a
     template argument, an array bound or the operand of `alignas`
  8. a macro `#define`d inside a build-mode conditional, expanded in a class head or in
     a declaration at class scope: a member, a base or a `virtual` behind a `#define`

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
member. What that reading misses, by construction:

  * a layout selected by `qb::debug` named WITHOUT its namespace (`debug` alone, inside
    `namespace qb`), or through a variable or a trait computed from it;
  * a build-mode macro tested in an expression (`#if` aside): `sizeof`, a template
    argument or an array bound that names `NDEBUG`-derived constants other than
    `qb::debug`;
  * a macro defined OUTSIDE the scanned roots from a build-mode macro (a compiler's, a
    dependency's), and a macro that derives from one through `#if defined(X)` in a file
    the scan does not read;
  * a function-like macro invoked at class scope with no `;` after it, which is read as
    part of the declaration that follows; and a member declared with a parenthesised
    declarator-id (`int (x);`), read as a function;
  * a data member of a class defined INSIDE a function body's own conditional when the
    body's braces are unbalanced across `#if` branches in a way the snapshot of the
    scope cannot follow -- a header whose braces do not balance is reported as not
    followed (the summary line counts them), and the shape rule alone applies to it;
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

ALLOW = re.compile(r"//\s*abi-lint:\s*allow\b(?P<reason>.*)$")

ALIGNMENT = (
    r"alignas\s*\(|#\s*pragma\s+pack\b|__declspec\s*\(\s*align"
    r"|__attribute__\s*\(\s*\(\s*_*(?:aligned|packed)"
    r"|\[\[\s*(?:gnu|clang)\s*::\s*(?:aligned|packed)"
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
RULE_NO_REASON = "`abi-lint: allow` without a reason"

ALIAS_RE = re.compile(r"^\s*(?:template\s*<[^>]*>\s*)?(?:using\s+\w+\s*=|typedef\b)")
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
MACRO_CALL = re.compile(r"\b[A-Z][A-Z0-9_]{2,}\s*\(\)")


def spaces(text: str) -> str:
    """`text` with everything but its newlines made a space."""
    return "".join("\n" if c == "\n" else " " for c in text)


def blank(text: str) -> str:
    """The header with comments and the contents of literals blanked, every line kept."""
    out: list[str] = []
    i, n = 0, len(text)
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


def flatten(text: str) -> str:
    """A declaration with its groups collapsed: `()` -- `(*)` for a declarator, `(*name)` --, `[]`, `{}` and
    `<>`; an operator's name made `operator_`."""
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
            if c == "(" and re.match(r"(?:[\w:<>\s]*::\s*)?[*&^]", inner):
                out.append("(*)")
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


def calls(flat: str) -> str:
    """A flattened declaration with the parentheses that make no function of it taken out: an operand of `alignas`,
    `decltype` and their like, a macro's arguments, and a declarator -- `(*fn)(int)`, `(*table)[4]`."""
    flat = re.sub(r"\(\*\)(?:\s*(?:\(\)|\[\]))*", " declarator_ ", flat)
    return MACRO_CALL.sub(" ", re.sub(NO_CALL, " ", flat))


def classify_member(text: str) -> str:
    """What a declaration at class scope is: 'data', 'function', 'virtual' or 'other'."""
    t = ACCESS.sub("", text)
    flat = re.sub(r"^(?:\s*\[\]\s*)+", "", flatten(t)).strip()
    if not flat:
        return "other"
    names = IDENT.findall(flat)
    if not names or names[0] in NOT_A_MEMBER:
        return "other"
    head = before_initializer(flat)
    if "static" in IDENT.findall(head):
        return "other"  # a static member: no part of an object
    function = "operator" in IDENT.findall(head) or "operator_" in head or "()" in calls(head)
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

    __slots__ = ("kind", "buf", "lines", "paren", "pending_end")

    def __init__(self, kind: str) -> None:
        self.kind = kind  # 'ns', 'class', 'enum', 'init' (a braced initializer) or 'other' (a function's body)
        self.buf: list[str] = []
        self.lines: dict[int, bool] = {}  # the lines of the declaration: whether a build-mode conditional governs each
        self.paren = 0
        self.pending_end = False  # a function's braces just closed: the declaration ends unless `,` or `{` follows

    def reset(self) -> None:
        self.buf, self.lines, self.paren, self.pending_end = [], {}, 0, False


class Reader:
    """Follows the braces of one header and classifies what is declared at class scope."""

    def __init__(self, derived: frozenset[str]) -> None:
        self.stack = [Scope("ns")]
        self.derived = derived
        self.found: list[tuple[int, str, tuple[int, ...]]] = []  # (line, rule, the governed lines of the declaration)
        self.underflow = False

    def snapshot(self) -> list[Scope]:
        return copy.deepcopy(self.stack)

    def restore(self, stack: list[Scope]) -> None:
        self.stack = copy.deepcopy(stack)

    @staticmethod
    def group_kind(top: Scope) -> str:
        """What the brace about to open at `top` is, from what was read before it."""
        if top.paren:
            return "other"  # inside a parenthesis: a lambda's body, a braced argument
        head = "".join(top.buf)
        flat = flatten(head)
        if before_initializer(flat) != flat:
            return "init"
        names = IDENT.findall(flat)
        function = "()" in calls(flat) or "operator" in names or "operator_" in names
        if not function:
            if "namespace" in names or re.match(r'^\s*extern\s*"\s*"\s*$', head):
                return "ns"
            if "enum" in names:
                return "enum"
            if any(key in names for key in ("class", "struct", "union")):
                return "class"
            return "init" if top.kind in ("class", "ns") and names else "other"
        return "other"

    def function_like(self, top: Scope) -> bool:
        flat = before_initializer(flatten("".join(top.buf)))
        return "()" in calls(flat) or "operator_" in flat

    def end_declaration(self, scope: Scope) -> None:
        text, lines = "".join(scope.buf).strip(), scope.lines
        scope.reset()
        if scope.kind != "class" or not text:
            return
        governed = tuple(sorted(n for n, g in lines.items() if g))
        at = governed[0] if governed else min(lines) if lines else 0
        if self.derived and self.derived.intersection(IDENT.findall(text)):
            self.found.append((at, RULE_EXPANDS, governed or (at,)))
            return
        if not governed:
            return
        what = classify_member(text)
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
            self.stack.append(Scope(kind))
            return
        if ch == "}":
            if len(self.stack) == 1:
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


def directives(code: list[str]) -> list[bool]:
    """For each blanked line, whether it belongs to a preprocessor directive -- its continuation lines too."""
    flags, continued = [], False
    for line in code:
        directive = continued or bool(DIRECTIVE.match(line))
        flags.append(directive)
        continued = directive and line.rstrip().endswith("\\")
    return flags


def defined_names(paths: list[str]) -> tuple[frozenset[str], frozenset[str]]:
    """The macros the headers define inside a build-mode conditional (to a fixpoint: a conditional on one of them
    governs as the macro it derives from does), and those they define as an alignment."""
    blanked = {path: blank("\n".join(read_lines(path))).split("\n") for path in paths}
    derived: set[str] = set()
    aligned: set[str] = set()
    while True:
        macros = re.compile(r"\b(" + "|".join(BUILD_MODE_MACROS + tuple(sorted(derived))) + r")\b")
        align = re.compile(ALIGNMENT + "".join(r"|\b%s\b" % re.escape(name) for name in sorted(aligned)))
        before = (len(derived), len(aligned))
        for code in blanked.values():
            stack: list[bool] = []
            for line, directive in zip(code, directives(code)):
                m = COND_OPEN.match(line)
                if m:
                    stack.append(bool(macros.search(m.group(2))))
                    continue
                m = COND_ELIF.match(line)
                if m:
                    if stack and m.group(1) != "else" and macros.search(m.group(2)):
                        stack[-1] = True
                    continue
                if COND_CLOSE.match(line):
                    if stack:
                        stack.pop()
                    continue
                m = DEFINE.match(line) if directive else None
                if m:
                    if any(stack):
                        derived.add(m.group(1))
                    if align.search(m.group(2)):
                        aligned.add(m.group(1))
        if before == (len(derived), len(aligned)):
            return frozenset(derived), frozenset(aligned)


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


def scan(path: str, derived: frozenset[str] = frozenset(), aligned: frozenset[str] = frozenset()) -> tuple[list[tuple[int, str, str]], bool]:
    """Return ([(lineno, rule, source line)], whether the header's braces were followed) for one file."""
    raw = read_lines(path)
    text = blank("\n".join(raw))
    code = text.split("\n")
    macros = re.compile(r"\b(" + "|".join(BUILD_MODE_MACROS + tuple(sorted(derived))) + r")\b")
    alignment = re.compile(ALIGNMENT + r"|\bQB_\w*ALIGN\w*\b" + "".join(r"|\b%s\b" % re.escape(name) for name in sorted(aligned)))

    governed = [False] * (len(code) + 1)
    class_scope = [False] * (len(code) + 1)
    conditional = [False] * (len(code) + 1)
    reader = Reader(derived)
    stack: list[bool] = []  # is this conditional nesting level governed by a build-mode macro?
    branches: list[tuple[list[Scope], list[Scope] | None]] = []  # the scope each #if began in; what its first branch left
    for n, (line, directive) in enumerate(zip(code, directives(code)), 1):
        m = COND_OPEN.match(line)
        if m:
            stack.append(bool(macros.search(m.group(2))))
            branches.append((reader.snapshot(), None))
            conditional[n] = True
            continue
        m = COND_ELIF.match(line)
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
        if COND_CLOSE.match(line):
            if stack:
                stack.pop()
                began, first = branches.pop()
                if first is not None:
                    reader.restore(first)  # ... and what follows from what the first branch left
            conditional[n] = True
            continue
        governed[n] = any(stack)
        if directive:
            continue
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
        elif ALIAS_RE.search(line):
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
    derived, aligned = defined_names(files)
    total = 0
    unfollowed: list[str] = []
    for path in files:
        found, followed = scan(path, derived, aligned)
        if not followed:
            unfollowed.append(path)
        for lineno, rule, text in found:
            total += 1
            print("%s:%d: error: %s" % (path, lineno, rule))
            print("    %s" % text)
    for path in unfollowed:
        print("%s: note: its braces were not followed -- the shape rule alone read its declarations" % path)

    if total:
        print()
        print("check-abi-macro-split: %d finding(s) in %d header(s)." % (total, len(files)))
        print("A build-mode macro (%s) must never select a type, a member or an alignment in a"
              % ", ".join(BUILD_MODE_MACROS))
        print("shipped header: a consumer's NDEBUG comes from its own CMAKE_BUILD_TYPE and is")
        print("not required to match the one qb was compiled with, so the two disagree about")
        print("memory layout with no diagnostic. Pick one representation for all build modes,")
        print("or annotate the line `// abi-lint: allow <reason>` if it provably changes no layout.")
        return 1

    print("check-abi-macro-split: OK — %d header(s) scanned (%d followed brace by brace), no build-mode macro selects a "
          "type, member or alignment." % (len(files), len(files) - len(unfollowed)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
