#!/usr/bin/env python3
"""check-awaiter-return.py — an `await_suspend` that can throw does not return `void`.

WHY THIS EXISTS
---------------
`co_await a` whose `a.await_suspend(h)` throws resumes the coroutine with the exception. MSVC 19.51,
optimising, unwinds the coroutine wrongly where that `await_suspend` returns `void`: it can run the
destructors of objects declared after the `co_await`, which nothing has constructed (Huly QB-1284). A
`std::string` or a `std::shared_ptr` among them is an access violation. The same function returning
`bool` is unwound rightly, and `return true` means exactly what `void` does: suspended. Whether a given
coroutine is hit depends on what it holds and on the file around it, so no test of an awaiter can stand
for its users' coroutines; the form can. `tests/io/unit/coroutine/await-suspend-throws.cpp` is the
compiled half: the product's awaiters, and the `void` form as its witness.

WHAT IT CHECKS
--------------
For every `.h`/`.cpp` under each subject root, every DEFINITION of a member `await_suspend(...)`:

  V1  it does not return `void` -- written before the name, as a trailing return type, or deduced by an
      `auto` whose body returns no value --, unless it is `noexcept` (nothing can leave it), or
      `override`s a virtual of a base while its own class gives `co_await` a better one beside it: an
      `await_suspend` template on the promise, `bool await_suspend(std::coroutine_handle<Promise>)`,
      which an exact match prefers. A `noexcept(<condition>)` is not `noexcept`: the condition may be false.

ESCAPE HATCH: `// awaiter-return: <reason>` on the definition's line or one of the two lines above it.
The reason is MANDATORY.

WHAT IT DELIBERATELY DOES NOT CATCH
-----------------------------------
It is textual. An `await_suspend` produced by a macro, or whose return type is an alias of `void`, is
invisible to it. It does not judge a `noexcept` that is wrong: that one ends the program, under every
compiler.

ANTI-VACUOUS FLOORS
-------------------
Each subject root is `NAME:MIN_FILES:MIN_AWAITERS` -- the files visited and the `await_suspend`
definitions read, per root, never shared: one tree collapsing cannot hide behind another growing.

USAGE
-----
    ./scripts/check-awaiter-return.py                       # qb alone, from the qb root
    ./scripts/check-awaiter-return.py qb/src:160:61 qbm/http/src:105:2 qbm/pgsql/src:37:5 qbm/redis/src:29:3 \
        examples:100:0

Exit status: 0 clean, 1 findings, 2 usage/IO error or a vacuous run.
"""

from __future__ import annotations

import importlib.util
import os
import re
import sys

sys.dont_write_bytecode = True  # importing the sibling must not leave a __pycache__ beside it
_spec = importlib.util.spec_from_file_location(
    "check_awaiter_tracking", os.path.join(os.path.dirname(os.path.abspath(__file__)), "check-awaiter-tracking.py")
)
_trk = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_trk)

ANNOTATION_RE = re.compile(r"awaiter-return:\s*(\S.*)")
QUALIFIER = r"(?:(?:::)?[A-Za-z_]\w*\s*(?:<[^;{}]*>)?\s*::\s*)*"
VOID_RE = re.compile(r"\bvoid\s*" + QUALIFIER + r"$")
AUTO_RE = re.compile(r"\bauto\s*" + QUALIFIER + r"$")
TRAILING_RE = re.compile(r"\s*->\s*(void)?\b")
RETURNS_RE = re.compile(r"\breturn\s*[^;\s]")
TEMPLATE_RE = re.compile(r"\btemplate\s*<[^;{}]*>\s*(?:requires\b[^;{}]*)?[^;{}]*$")
# the specifiers one by one, an exception specification with its parentheses balanced
NOEXCEPT_RE = re.compile(r"\s*noexcept\b\s*")
OTHER_RE = re.compile(r"\s*(const\b|override\b|final\b|&&|&)")


class Definition:
    """One await_suspend with a body: where it is, what it returns, what it promises."""

    def __init__(self, at: int, returns_void: bool, no_throw: bool, overrides: bool, template: bool, scope: int):
        self.at = at
        self.returns_void = returns_void
        self.no_throw = no_throw
        self.overrides = overrides
        self.template = template
        self.scope = scope  # offset of the brace of the class it is written in, -1 outside of one


def definitions_of(src: str) -> list[Definition]:
    """Every definition of a member await_suspend in a source whose comments and literals are blanked."""
    spans = _trk.brace_spans(src)
    closes = dict(spans)
    found: list[Definition] = []
    for m in _trk.AWAIT_SUSPEND_RE.finditer(src):
        before = src[: m.start()].rstrip()
        if before.endswith((".", "->")):
            continue  # a call through an object
        k = _trk.match_paren(src, m.end() - 1)
        if k < 0:
            continue
        no_throw = overrides = False
        while True:
            if sm := NOEXCEPT_RE.match(src, k):
                k = sm.end()
                no_throw = True
                if src.startswith("(", k):
                    end = _trk.match_paren(src, k)
                    if end < 0:
                        break
                    no_throw = src[k + 1 : end - 1].strip() == "true"
                    k = end
            elif sm := OTHER_RE.match(src, k):
                overrides = overrides or sm.group(1) in ("override", "final")
                k = sm.end()
            else:
                break
        head = before[max(before.rfind(c) for c in ";{}") + 1 :]
        trailing = TRAILING_RE.match(src, k)
        brace = src.find("{", k)
        if brace < 0:
            continue
        if trailing:
            semi = src.find(";", k)
            if 0 <= semi < brace:
                continue
        elif src[k:brace].strip():
            continue  # a declaration, or a call in an expression
        body = src[brace + 1 : closes.get(brace, len(src))]
        if trailing:
            returns_void = trailing.group(1) is not None and src[trailing.end() : brace].strip() in ("", "override", "final")
            overrides = overrides or re.search(r"\b(?:override|final)\b", src[trailing.end() : brace]) is not None
        elif AUTO_RE.search(head):
            returns_void = RETURNS_RE.search(body) is None
        elif VOID_RE.search(head):
            returns_void = True
        else:
            if not re.search(r"[\w>&*]\s*" + QUALIFIER + r"$", head):
                continue  # no return type before the name: a call
            returns_void = False
        scope = max((o for o, c in spans if o < m.start() < c), default=-1)
        found.append(Definition(m.start(), returns_void, no_throw, overrides, TEMPLATE_RE.search(head) is not None, scope))
    return found


def scan_file(path: str) -> tuple[list[str], int, int]:
    """(findings, definitions read, void ones a reason, a noexcept or a better overload lets stand)."""
    try:
        with open(path, encoding="utf-8", errors="replace") as stream:
            raw = stream.read()
    except OSError:
        return ([f"{path}: unreadable"], 0, 0)
    if "await_suspend" not in raw:
        return ([], 0, 0)
    src = _trk.strip_comments(raw)
    raw_lines = raw.split("\n")
    found = definitions_of(src)
    findings: list[str] = []
    standing = 0
    for d in found:
        if not d.returns_void:
            continue
        line = src.count("\n", 0, d.at) + 1
        better = any(o.template and not o.returns_void and o.scope == d.scope for o in found)
        noted = any((note := ANNOTATION_RE.search(text)) and note.group(1).strip() for text in raw_lines[max(0, line - 3) : line])
        if d.no_throw or (d.overrides and better) or noted:
            standing += 1
            continue
        findings.append(
            f"{path}:{line}: [V1] this await_suspend returns void and may throw: MSVC, optimising, unwinds a coroutine wrongly "
            f"when an exception leaves it, and destroys what was never constructed. Return bool, with `return true;` where the "
            f"coroutine stays suspended; if it overrides a virtual void one, keep it and add beside it `template <typename Promise> "
            f"bool await_suspend(std::coroutine_handle<Promise>)`; or annotate `// awaiter-return: <reason>`."
        )
    return findings, len(found), standing


def main() -> int:
    qb_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    argv = sys.argv[1:] or [f"{os.path.join(qb_root, 'src')}:160:61"]
    specs: list[tuple[str, int, int]] = []
    for a in argv:
        parts = a.rsplit(":", 2)
        if a.startswith("--") or len(parts) != 3 or not (parts[1].isdigit() and parts[2].isdigit()):
            print(f"usage error: '{a}' must be NAME:MIN_FILES:MIN_AWAITERS", file=sys.stderr)
            return 2
        if not os.path.isdir(parts[0]):
            print(f"::error::no such root: {parts[0]}", file=sys.stderr)
            return 2
        specs.append((parts[0], int(parts[1]), int(parts[2])))
    findings: list[str] = []
    files = read = standing = 0
    for root, min_files, min_awaiters in specs:
        visited = definitions = kept = 0
        for path in _trk.walk(root):
            visited += 1
            f, d, k = scan_file(path)
            findings.extend(f)
            definitions += d
            kept += k
        print(f"  {root}: {visited} sources+headers visited (floor {min_files}), {definitions} await_suspend definitions read "
              f"(floor {min_awaiters}), {kept} void one(s) standing")
        if visited < min_files or visited == 0:
            print(f"::error::{root} visited {visited} sources, below its floor of {max(min_files, 1)}", file=sys.stderr)
            return 2
        if definitions < min_awaiters:
            print(f"::error::{root} read {definitions} await_suspend definitions, below its floor of {min_awaiters}: the scanner "
                  f"no longer sees them", file=sys.stderr)
            return 2
        files, read, standing = files + visited, read + definitions, standing + kept
    if findings:
        for finding in findings:
            print(f"::error::{finding}", file=sys.stderr)
        print(f"\n{len(findings)} await_suspend definition(s) return void and may throw.", file=sys.stderr)
        return 1
    print(f"OK: {files} files, {read} await_suspend definitions read, {standing} void ones standing (noexcept, an override with a "
          f"better overload beside it, or a reason).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
