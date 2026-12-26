#!/usr/bin/env python3
"""check-coroutine-return-object.py — no promise type declares `get_return_object_on_allocation_failure`.

WHY THIS EXISTS
---------------
A promise type that declares `get_return_object_on_allocation_failure()` asks the compiler for a second way out of
the coroutine's call: when the frame's `operator new` answers null, the call returns that function's object and no
frame is made. clang builds it as a store into the call's return slot and a jump to the return, around the frame.

Without optimisation, clang moves into the frame every local of the call whose address leaves it. The return slot is
one when the coroutine's type is returned in a register -- a small class with no destructor of its own -- and the
return object is written through a pointer: under the Microsoft ABI a member function returns every class that way,
`get_return_object()` included, and elsewhere a return object built from another type by a converting constructor
is. The moved slot is the frame's; the return, which the way out above reaches without a frame, still reads the one
on the stack. So the call returns what the stack held, on every call and not only a refused one: for
the suspension recorder of qb-io under clang-cl without optimisation, a handle nobody wrote, where the next tracked
`co_await` of a task jumped (Huly QB-1284; in 3.3.0). Optimised builds, MSVC's compiler and g++ returned the right
object, and no test fails there.

What replaces the declaration: the frame's `operator new` throws, and the caller of the coroutine catches --
`set_on()` in src/qb/io/async/coroutine/tracking.cpp.

WHAT IT CHECKS
--------------
  C1  the name `get_return_object_on_allocation_failure` appears in no source or header, comments and string literals
      apart.

WHAT IT DELIBERATELY DOES NOT CATCH
-----------------------------------
It is textual: a declaration a macro pastes together is invisible. And it holds one of the two shapes the moved slot
makes wrong. The other needs no declaration: a coroutine that has ended and freed its frame before its call returns
-- it starts without suspending and does not suspend at its end -- has its return object read from the freed frame,
under the same compilers and for the same return objects. A return class with a destructor, or a static
`get_return_object()`, is returned without the slot; nothing here looks for that shape.

ANTI-VACUOUS FLOORS
-------------------
Each root is `NAME:MIN_FILES:MIN_PROMISES` -- files visited, and declarations of `get_return_object(` found, per root:
a scanner that stopped reading the promise types would count none.

USAGE
-----
    ./scripts/check-coroutine-return-object.py                    # qb alone, from the qb root: src and tests
    ./scripts/check-coroutine-return-object.py qb/src:200:5 qb/tests:480:7 qbm/pgsql:100:1 examples:160:0

Exit status: 0 clean, 1 findings, 2 usage/IO error or a vacuous run.
"""

from __future__ import annotations

import bisect
import importlib.util
import os
import re
import sys

sys.dont_write_bytecode = True  # importing the sibling must not leave a __pycache__ beside it
_spec = importlib.util.spec_from_file_location(
    "_awaiter_tracking", os.path.join(os.path.dirname(os.path.abspath(__file__)), "check-awaiter-tracking.py"))
_trk = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_trk)

FORBIDDEN_RE = re.compile(r"\bget_return_object_on_allocation_failure\b")
PROMISE_RE = re.compile(r"\bget_return_object\s*\(")
STRING_RE = re.compile(r'"(?:[^"\\\n]|\\.)*"')


def scan_file(path: str) -> tuple[list[str], int]:
    """(findings, declarations of `get_return_object(` found)."""
    try:
        with open(path, encoding="utf-8", errors="replace") as stream:
            raw = stream.read()
    except OSError:
        return ([f"{path}: unreadable"], 0)
    if "get_return_object" not in raw:
        return ([], 0)
    src = STRING_RE.sub(lambda m: '"' + " " * (len(m.group(0)) - 2) + '"', _trk.strip_comments(raw))
    lines = [m.start() for m in re.finditer("\n", src)]
    findings = [
        f"{path}:{bisect.bisect_left(lines, m.start()) + 1}: [C1] `get_return_object_on_allocation_failure`: with it, clang "
        f"without optimisation returns from the coroutine's call a slot `get_return_object()` did not write -- under the "
        f"Microsoft ABI always. Let the frame's `operator new` throw, and catch where the coroutine is called (Huly QB-1284)."
        for m in FORBIDDEN_RE.finditer(src)
    ]
    return findings, len(PROMISE_RE.findall(src))


def main() -> int:
    qb_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    # Measured on qb alone (Huly QB-1284): src 213 files and 5 promise types, tests 517 files and 7.
    argv = sys.argv[1:] or [f"{os.path.join(qb_root, 'src')}:200:5", f"{os.path.join(qb_root, 'tests')}:480:7"]
    specs: list[tuple[str, int, int]] = []
    for a in argv:
        parts = a.rsplit(":", 2)
        if a.startswith("--") or len(parts) != 3 or not (parts[1].isdigit() and parts[2].isdigit()):
            print(f"usage error: '{a}' must be NAME:MIN_FILES:MIN_PROMISES", file=sys.stderr)
            return 2
        if not os.path.isdir(parts[0]):
            print(f"::error::no such root: {parts[0]}", file=sys.stderr)
            return 2
        specs.append((parts[0], int(parts[1]), int(parts[2])))
    findings: list[str] = []
    files = promises = 0
    for root, min_files, min_promises in specs:
        visited = found = 0
        for path in _trk.walk(root):
            visited += 1
            f, n = scan_file(path)
            findings.extend(f)
            found += n
        print(f"  {root}: {visited} sources+headers visited (floor {min_files}), {found} declarations of get_return_object "
              f"(floor {min_promises})")
        if visited < min_files or visited == 0:
            print(f"::error::{root} visited {visited} sources, below its floor of {max(min_files, 1)}", file=sys.stderr)
            return 2
        if found < min_promises:
            print(f"::error::{root}: {found} declarations of get_return_object, below its floor of {min_promises}: the scanner "
                  f"no longer sees the promise types", file=sys.stderr)
            return 2
        files, promises = files + visited, promises + found
    if findings:
        for finding in findings:
            print(f"::error::{finding}", file=sys.stderr)
        print(f"\n{len(findings)} declaration(s) of get_return_object_on_allocation_failure.", file=sys.stderr)
        return 1
    print(f"OK: {files} files, {promises} declarations of get_return_object, none of get_return_object_on_allocation_failure.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
