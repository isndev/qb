#!/usr/bin/env python3
"""check-coro-fixture-linkage.py — a test fixture handed to a coroutine-spawning
framework template must have LINKAGE. Anonymous namespace is not it.

WHY THIS EXISTS
---------------
Until 3.4 `qbm::http::ws::coro_session<Self, Server>` spawned its receive loop by handing a lambda to
`qb::io::async::CoroutineScheduler::spawn()`. The scheduler moves that callable into the
frame of `invoke_owned_<F>` (qb/src/qb/io/async/coroutine/scheduler.h), so a class DEFINED
IN A QB HEADER ends up with a field whose type is the closure. When `Self`/`Server` are
declared in the test's anonymous namespace, the closure type has NO LINKAGE, and gcc says so:

    qb/src/qb/io/async/coroutine/scheduler.h:1100: error:
      'qb::io::async::CoroutineScheduler::invoke_owned_<qb::http::ws::coro_session<
       {anonymous}::BoundedSession, {anonymous}::BoundedServer>::spawn_run_loop()::<lambda()> >
       ...Frame' has a field ... whose type has no linkage [-Werror=subobject-linkage]

GCC's own advice for that diagnostic — "give the enclosing class internal linkage too" —
is unavailable: the enclosing class is in qb, and qb is not going to be per-test-file. The
fixture is the end that can move, so it moves: a named `<file>_test` namespace, which is the
convention `ws-lifecycle.cpp`, `ws-robustness.cpp` and `ws-client-echo.cpp` already used.

WHY A SCRIPT AND NOT JUST THE COMPILER
--------------------------------------
Because the compiler is a demonstrably unreliable oracle for this class. Measured at 3.0.0
with g++-14 14.2.0, `-O3`, `QB_TESTS_WERROR=ON`, over a full build of all 349 test targets:
FIVE test files carried the shape, across TWO repos, and gcc-14 diagnoses exactly ONE of
them (`ws-framing-edge.cpp`, twice — once per fixture pair). Exactly four qbm-http test
sources instantiate `coro_session` at all, and pre-fix all four passed anonymous-namespace
fixtures to it: `ws-framing-edge.cpp` plus `ws-coro-server.cpp`, `ws-coro-handoff.cpp` and
`ws-coro-handshake-negative.cpp`, which carry the identical shape and compile silently. The
fifth is qb's own `tests/io/unit/coroutine/stream-transforms.cpp`, which reached the same
frame through a different carrier (`async_stream`, one until 3.3) — so the set is NOT one
repo's, and a check scoped to qbm-http would miss a fifth of it. A rule enforced only by
the instance gcc happens to notice is not enforced.

(`ws-lifecycle.cpp`, `ws-robustness.cpp` and `ws-client-echo.cpp` are where the
`<file>_test` naming convention comes from, but they instantiate no carrier and were never
part of this set.)

The gcc-14 axis in `.github/workflows/qbm-tests.yml` still runs, and is still the thing that
catches an unrelated diagnostic. This script is the part that does not depend on which
instantiation gcc's front end decided to complain about.

WHY `examples/` IS A ROOT, AND WHY HEADERS ARE IN SCOPE
------------------------------------------------------
The rule is about a fixture type handed to a framework template, and nothing about it is
specific to a test. `examples/06-modules/ws/03-coro-session.cpp` and `04-coro-client.cpp` both
derive from `coro_session`, and `examples/04-patterns/08-batching-and-idempotency.cpp` and
`examples/07-applications/03-market-data-hub/` both instantiate `batcher` — so the same
diagnostic is reachable from a tree that has no test in it at all. `examples/` is scanned as
its own root, with its own floor, for the same reason every other root has one.

Headers are scanned because in `examples/` the fixture is routinely NOT in the `.cpp`. The
multi-file tiers (`05-services/`, `07-applications/`) put actor and session classes in
`.h` files, and `examples/07-applications/03-market-data-hub/src/actors.h:126` instantiates
`qb::batcher<Quote>` in a header — a carrier use a `.cpp`-only scan cannot see. An anonymous
namespace in a header is a worse form of the same defect (every TU gets its own no-linkage
type), so the scan covers `.cpp`, `.h` and `.hpp`. Measured at 3.0.0 the header scope adds
78 files across the five roots and reports ZERO findings; it is a strict superset that costs
nothing today and closes the hole the `examples/` root would otherwise open with it.

WHAT IT CHECKS
--------------
For every translation-unit source AND header (`*.cpp`, `*.h`, `*.hpp`) under each scanned root:

  1. Find every anonymous-namespace region (`namespace {` … matching `}`) and collect the
     class/struct names DECLARED inside it (including forward declarations, which is how
     the CRTP server type is always introduced).
  2. Find every use of a CARRIER template — a framework class template that spawns a
     coroutine — and split its explicit template-argument list at top level.
  3. Report any argument naming one of those anonymous-namespace types.

The carriers are DERIVED from the framework source, never typed here: `--framework <dir>`
roots are scanned for `template <…> class|struct NAME` whose brace-matched body contains a
`spawn(` call taking a lambda literal. At 3.0.0, with `--framework qb/src --framework
qbm/http/src`, that found THREE — `async_stream` (qb/src/qb/io/async/coroutine/stream.h),
`batcher` (qb/src/qb/core/patterns/aggregate.h) and `coro_session`
(qbm/http/src/qbm/http/ws/coro.h). Since 3.3 it finds TWO: the QB-289 change (commit
38ea6392) made `async_stream::debounce()`'s producer the named coroutine
`debounce_produce_task` instead of a lambda spawned in place, so `async_stream` spawns no
lambda and left the derived set — exactly what deriving the set is for; the negative
control keeps that shape ALLOWED. Since 3.4 it finds NONE: `batcher` and `coro_session` spawn
a named coroutine too (`end_of_window()`, `run_to_its_end()`), whose frame is made in the call.
The rule stays for the next class template that spawns a lambda in place, and for a fixture
that outlives a change of its carrier.

An empty set is therefore an answer, and a scan that broke gives the same one. Two things tell
them apart, on every run: the derivation is first held to SELF_CHECK, a source with one carrier
among three shapes that are none, and each framework root has a floor of class templates READ
(`--framework <dir>:MIN`, 1 without it). A run that fails either is a hard stop. The run PRINTS
what it found and how many it read.

WHAT IT DELIBERATELY DOES NOT CATCH
-----------------------------------
Deduced template arguments. `qb::ask_quorum<E>` (qb/src/qb/core/patterns/scatter.h) spawns
too, and an anonymous-namespace event type reaches its frame the same way — but nobody
writes `ask_quorum<MyEvent>`, they write `ask_quorum(ctx, targets, k, req, timeout)` and let
E deduce. There is no token for a textual check to see. CRTP bases like `coro_session` are
the shape that IS written out, and they are the shape this catches. Saying so here is the
point: the limit is stated, not hidden behind a green run.

ANTI-VACUOUS FLOORS
-------------------
Each root carries a `NAME:MIN` floor — the minimum number of `*.cpp` that must be VISITED —
and the floors are PER ROOT, never shared, so one tree collapsing cannot be absorbed by
another growing. Raise a floor when a tree grows; never lower one to make a run pass.
`--min-anon` floors the number of anonymous-namespace regions actually parsed, so a broken
region scanner reports as itself rather than as "no findings".

USAGE
-----
    ./scripts/check-coro-fixture-linkage.py                       # qb alone, from the qb root
    ./scripts/check-coro-fixture-linkage.py --framework qb/src:220 --framework qbm/http/src:75 \
        qb/tests:240 qbm/http/tests:125 qbm/pgsql/tests:41 qbm/redis/tests:48 examples:138

Exit status: 0 clean, 1 findings, 2 usage/IO error.
"""

from __future__ import annotations

import os
import re
import sys

SKIP_DIRS = {".git", "build", "__pycache__", ".cache", "node_modules", ".venv", "vendor"}

FRAMEWORK_SUFFIXES = (".h", ".hpp")
# Sources AND headers: in `examples/` the fixture usually lives in a `.h` (see the header
# note in the module docstring). `.h` is the only header extension this project allows —
# `qb/scripts/check-header-extensions.py` enforces that — so there is no `.tpp`/`.inl` to add.
SUBJECT_SUFFIXES = (".cpp", ".h", ".hpp")

# `template <...>` followed (possibly across the parameter list) by `class|struct NAME`.
CLASS_TEMPLATE_RE = re.compile(r"\btemplate\s*<", re.MULTILINE)
CLASS_HEAD_RE = re.compile(r"\b(?:class|struct)\s+([A-Za-z_]\w*)\s*(?::|\{)")

# A declaration of a class/struct: `class X;`, `struct X {`, `class X : public …`.
DECL_RE = re.compile(r"\b(?:class|struct)\s+([A-Za-z_]\w*)\s*(?:;|:|\{)")

# `spawn(` immediately followed by a lambda literal.
SPAWN_LAMBDA_RE = re.compile(r"\bspawn\s*\(\s*\[")

# A number, its digit separators in it (`30'000`, `0xDE'AD'BE`): any other `'` opens a character literal.
PP_NUMBER_RE = re.compile(r"(?<!\w)\d(?:'\w|[eEpP][+-]|[\w.])*")


def strip_comments(src: str) -> str:
    """Blank out // and /* */ comments, preserving offsets and line count."""
    out: list[str] = []
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        nxt = src[i + 1] if i + 1 < n else ""
        if c == "/" and nxt == "/":
            j = src.find("\n", i)
            j = n if j == -1 else j
            out.append(" " * (j - i))
            i = j
        elif c == "/" and nxt == "*":
            j = src.find("*/", i + 2)
            j = n if j == -1 else j + 2
            out.append("".join("\n" if ch == "\n" else " " for ch in src[i:j]))
            i = j
        elif c.isdigit() and (number := PP_NUMBER_RE.match(src, i)):
            out.append(number.group())
            i = number.end()
        elif c in "\"'":
            quote = c
            j = i + 1
            while j < n:
                if src[j] == "\\":
                    j += 2
                    continue
                if src[j] == quote:
                    j += 1
                    break
                j += 1
            out.append("".join("\n" if ch == "\n" else " " for ch in src[i:j]))
            i = j
        else:
            out.append(c)
            i += 1
    return "".join(out)


def match_brace(src: str, open_idx: int) -> int:
    """Index just past the `}` matching the `{` at open_idx, or len(src)."""
    depth = 0
    i, n = open_idx, len(src)
    while i < n:
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                return i + 1
        i += 1
    return n


def match_angle(src: str, open_idx: int) -> int:
    """Index just past the `>` matching the `<` at open_idx, or -1. Skips (), [], {}."""
    depth = 0
    i, n = open_idx, len(src)
    while i < n:
        c = src[i]
        if c == "<":
            depth += 1
        elif c == ">":
            depth -= 1
            if depth == 0:
                return i + 1
        elif c in "([{":
            j = i
            close = {"(": ")", "[": "]", "{": "}"}[c]
            d2 = 0
            while j < n:
                if src[j] == c:
                    d2 += 1
                elif src[j] == close:
                    d2 -= 1
                    if d2 == 0:
                        break
                j += 1
            i = j
        elif c == ";":
            return -1  # a `<` that was a comparison, not a template
        i += 1
    return -1


def split_top_level(args: str) -> list[str]:
    parts, depth, cur = [], 0, []
    for ch in args:
        if ch in "<([{":
            depth += 1
        elif ch in ">)]}":
            depth -= 1
        if ch == "," and depth == 0:
            parts.append("".join(cur))
            cur = []
        else:
            cur.append(ch)
    parts.append("".join(cur))
    return [p.strip() for p in parts if p.strip()]


def walk(root: str, suffixes: tuple[str, ...]):
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(d for d in dirnames if d not in SKIP_DIRS)
        for fn in sorted(filenames):
            if fn.endswith(suffixes):
                yield os.path.join(dirpath, fn)


# One carrier, and three shapes that are none: a named coroutine, a comment, a class that is no template.
SELF_CHECK = """
template <typename Self, typename Server>
class spawns_a_lambda : public base<Self> {
    void start() { scheduler().spawn([self = self_ptr()]() -> task<void> { co_await self->run(); }); }
};
template <typename Self>
class spawns_a_named_coroutine {
    void start() { scheduler().spawn(run_to_its_end(self_ptr())); }
};
// template <typename T> class named_in_a_comment { void start() { spawn([] {}); } };
class is_no_template {
    void start() { scheduler().spawn([]() -> task<void> { co_return; }); }
};
"""


def class_templates(src: str):
    """(name, line, whether its body spawns a lambda) of every class template @p src defines, comments blanked."""
    for m in CLASS_TEMPLATE_RE.finditer(src):
        end_params = match_angle(src, m.end() - 1)
        if end_params < 0:
            continue
        head = CLASS_HEAD_RE.match(src, end_params) or CLASS_HEAD_RE.search(src, end_params, end_params + 200)
        if not head:
            continue
        body = src.find("{", head.end() - 1)
        if body < 0:
            continue
        close = match_brace(src, body)
        yield head.group(1), src.count("\n", 0, head.start()) + 1, bool(SPAWN_LAMBDA_RE.search(src, body, close))


def find_carriers(root: str) -> tuple[dict[str, str], int]:
    """The class templates under @p root whose body spawns a lambda, name -> where, and how many class templates were read."""
    carriers: dict[str, str] = {}
    read = 0
    for path in walk(root, FRAMEWORK_SUFFIXES):
        try:
            src = strip_comments(open(path, encoding="utf-8", errors="replace").read())
        except OSError:
            continue
        for name, line, spawns in class_templates(src):
            read += 1
            if spawns:
                carriers.setdefault(name, f"{path}:{line}")
    return carriers, read


def anon_regions(src: str) -> list[tuple[int, int]]:
    """(start, end) byte spans of every `namespace {` … `}` region."""
    spans = []
    for m in re.finditer(r"\bnamespace\s*\{", src):
        open_idx = src.index("{", m.start())
        spans.append((open_idx, match_brace(src, open_idx)))
    return spans


def check_file(path: str, carriers: dict[str, str]) -> tuple[list[str], int]:
    try:
        raw = open(path, encoding="utf-8", errors="replace").read()
    except OSError:
        return ([f"{path}: unreadable"], 0)
    src = strip_comments(raw)
    spans = anon_regions(src)
    if not spans:
        return ([], 0)

    anon_types: dict[str, int] = {}
    for start, end in spans:
        for m in DECL_RE.finditer(src, start, end):
            anon_types.setdefault(m.group(1), src.count("\n", 0, m.start()) + 1)
    if not anon_types:
        return ([], len(spans))

    findings = []
    for carrier in sorted(carriers):
        for m in re.finditer(r"\b" + re.escape(carrier) + r"\s*<", src):
            close = match_angle(src, src.index("<", m.end() - 1))
            if close < 0:
                continue
            args = src[src.index("<", m.end() - 1) + 1 : close - 1]
            for arg in split_top_level(args):
                name = re.sub(r".*::", "", arg).strip().rstrip("*&").strip()
                if name in anon_types:
                    line = src.count("\n", 0, m.start()) + 1
                    findings.append(
                        f"{path}:{line}: {carrier}<… {name} …> — {name} is declared in an "
                        f"anonymous namespace (line {anon_types[name]}). {carrier} spawns a "
                        f"coroutine whose frame is defined in a qb header, so the frame gets a "
                        f"field of no-linkage type (-Wsubobject-linkage). Move the fixtures to a "
                        f"named `<file>_test` namespace."
                    )
    return (findings, len(spans))


def default_args() -> list[str]:
    qb_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    return ["--framework", f"{os.path.join(qb_root, 'src')}:220", f"{os.path.join(qb_root, 'tests')}:240"]


def main() -> int:
    argv = sys.argv[1:] or default_args()
    framework_roots: list[tuple[str, int]] = []
    specs: list[str] = []
    min_anon = 1
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "--framework":
            i += 1
            if i >= len(argv):
                print("usage error: --framework needs a directory", file=sys.stderr)
                return 2
            floor_of = re.fullmatch(r"(.+):(\d+)", argv[i])
            framework_roots.append((floor_of.group(1), int(floor_of.group(2))) if floor_of else (argv[i], 1))
        elif a.startswith("--min-anon="):
            min_anon = int(a.split("=", 1)[1])
        elif a.startswith("--"):
            print(f"usage error: unknown option {a}", file=sys.stderr)
            return 2
        else:
            specs.append(a)
        i += 1

    if not framework_roots:
        print("usage error: at least one --framework <dir> is required", file=sys.stderr)
        return 2
    for r in [root for root, _ in framework_roots] + [s.rsplit(":", 1)[0] for s in specs]:
        if not os.path.isdir(r):
            print(f"::error::no such root: {r}", file=sys.stderr)
            return 2

    known = {name for name, _, spawns in class_templates(strip_comments(SELF_CHECK)) if spawns}
    if known != {"spawns_a_lambda"}:
        print(
            f"::error::the derivation finds {sorted(known)} in its own sample, which holds one coroutine-spawning class "
            "template: the scan broke, so what it says of the framework would be vacuous.",
            file=sys.stderr,
        )
        return 2
    carriers: dict[str, str] = {}
    print("carriers (class templates that spawn a lambda into a coroutine frame):")
    for root, floor in framework_roots:
        found, read = find_carriers(root)
        for name in sorted(found):
            print(f"  {name}  <- {found[name]}")
            carriers.setdefault(name, found[name])
        print(f"  {root}: {read} class templates read (floor {floor}), {len(found)} of them a carrier")
        if read < floor:
            print(f"::error::{root}: {read} class templates read, below its floor of {floor}: the scan does not read this "
                  "framework, and an empty carrier set would be vacuous.", file=sys.stderr)
            return 2

    findings: list[str] = []
    total_visited = 0
    total_anon = 0
    for spec in specs:
        if ":" not in spec:
            print(f"usage error: root spec '{spec}' must be NAME:MIN", file=sys.stderr)
            return 2
        root, floor_s = spec.rsplit(":", 1)
        try:
            floor = int(floor_s)
        except ValueError:
            print(f"usage error: root spec '{spec}' must be NAME:MIN", file=sys.stderr)
            return 2

        visited = 0
        anon = 0
        for path in walk(root, SUBJECT_SUFFIXES):
            visited += 1
            f, a = check_file(path, carriers)
            findings.extend(f)
            anon += a
        print(f"  {root}: {visited} sources+headers visited (floor {floor}), {anon} anonymous-namespace regions")
        if visited < floor:
            print(f"::error::{root} visited {visited} sources, below its floor of {floor}", file=sys.stderr)
            return 2
        total_visited += visited
        total_anon += anon

    if total_anon < min_anon:
        print(
            f"::error::only {total_anon} anonymous-namespace regions parsed across "
            f"{total_visited} sources (floor {min_anon}); the region scanner is not working, "
            "so a clean result would be vacuous.",
            file=sys.stderr,
        )
        return 2

    if findings:
        for f in findings:
            print(f"::error::{f}", file=sys.stderr)
        print(f"\n{len(findings)} finding(s).", file=sys.stderr)
        return 1

    print(f"OK: {total_visited} sources+headers, {total_anon} anonymous-namespace regions, 0 findings.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
