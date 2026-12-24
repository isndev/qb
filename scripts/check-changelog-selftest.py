#!/usr/bin/env python3
"""check-changelog-selftest.py -- NEGATIVE CONTROLS for two rules of check-changelog.py: the section titles, --base.

One commit took another entry out of a CHANGELOG, a later one left a section title twice, and the guard passed both.
Every case here writes a small CHANGELOG, changes ONE thing in it, runs the real guard over it as doc-lint.sh does, a
child process, and requires its verdict and its words:

  * a section title that stands twice in a block, [Unreleased] or a release, next to the first or far from it, in
    another case, with blanks or `#` behind it: refused with both lines; the same title in two blocks, in a code block
    of a release, a deeper heading twice: passed;
  * in [Unreleased], each two neighbours of the order exchanged: refused with both lines; Removed and Fixed either way,
    an order of its own in a release, a title that is none of the order's: passed;
  * with --base, an entry taken out, two of them, one without a headline, a headline whose text went into the entry
    above it, one moved into a release the base holds: refused, by name; an entry moved to another section, one whose
    body changed, one whose headline changed, one more, the section become a release: passed; the entry taken out named
    in the text of --named, across its line ends: passed, and said; named by a part of its headline: refused;
  * a base that is not there, or has no [Unreleased], and the options given wrong: exit 2.

What the guard says of paragraphs and headlines is controlled by the superproject's dev/agent, over the real files.

Each plant is asserted LANDED -- the text differs from the one it was made from -- before the guard is asked.

USAGE
-----
    ./scripts/check-changelog-selftest.py                 # the guard beside this file
    ./scripts/check-changelog-selftest.py --guard PATH    # another copy of it (a mutant, to see this fail)

Exit status: 0 every case came out as required, 1 one did not (MISSED), 2 the control could not run.
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
PROG = "check-changelog-selftest.py"
FLOOR = 56  # the cases below, at least
LIMIT = 60  # seconds a run of the guard may take; it takes a tenth of one

SECTIONS = ("Added", "Changed", "Deprecated", "Removed", "Fixed", "Security", "Documentation")
CLEAN = "# Changelog\n\n## [Unreleased]\n\n" + "".join(
    f"### {title}\n\n- **{title}, the first entry.** Its body says what {title.lower()} means, in one sentence that is "
    f"long\n  enough to be told from every other one of this file, whatever else is written behind it: {title}.\n"
    f"- **{title}, the second\n  entry.** Its body is short.\n\n" for title in SECTIONS) + """## [2.0.0] - 2026-01-02

### Fixed

- **Released, fixed.** Its body.

### Changed

- **Released, changed.** Its body.

### Added

- **Released, added.** Its body.

  ```md
### Added
  ```

## [1.0.0]

### Added

- **Released before.** Its body.
"""


class Control:
    def __init__(self, guard: str, top: str) -> None:
        self.guard, self.top = guard, top
        self.counts = {"CAUGHT": 0, "CONFIRMED": 0, "MISSED": 0}

    def write(self, name: str, text: str) -> str:
        path = os.path.join(self.top, name)
        with open(path, "w", encoding="utf-8", newline="") as fh:
            fh.write(text)
        return path

    def run(self, *args: str) -> tuple[int, str]:
        r = subprocess.run([sys.executable, self.guard, *args], capture_output=True, text=True, encoding="utf-8",
                           errors="replace", timeout=LIMIT)
        return r.returncode, r.stdout + r.stderr

    def verdict(self, ok: bool, kind: str, label: str, detail: str) -> None:
        self.counts[kind if ok else "MISSED"] += 1
        print(f"  {kind if ok else 'MISSED':9s} {label}" + ("" if ok else f"  ({detail})"))

    def case(self, label: str, text: str, words: tuple[str, ...], *args: str, was: str = CLEAN, rc: int = 1) -> None:
        """The guard over `text` ends with `rc` and says each of `words`; `was` is what the plant was made from."""
        if text == was:
            raise RuntimeError(f"the plant did not land: {label}")
        got, out = self.run(*args, self.write("CHANGELOG.md", text))
        flat = out.replace(self.top + os.sep, "")
        self.verdict(got == rc and all(w in flat for w in words) and flat.count("\n  CHANGELOG.md") <= len(words),
                     "CAUGHT", label, f"exit {got}, {flat.strip()[-500:]!r}")

    def passes(self, label: str, text: str, *args: str, words: tuple[str, ...] = ()) -> None:
        got, out = self.run(*args, self.write("CHANGELOG.md", text))
        self.verdict(got == 0 and all(w in out for w in words), "CONFIRMED", label,
                     f"exit {got}, {out.strip()[-500:]!r}")


def section(text: str, title: str) -> str:
    """The section `title` of [Unreleased], its heading with it."""
    start = text.index(f"### {title}\n")
    ends = [text.find(mark, start + 1) for mark in ("\n### ", "\n## ")]
    return text[start:min(e for e in ends if e >= 0) + 1]


def line_of(text: str, words: str, nth: int = 1) -> int:
    """The line on which `words` opens for the nth time."""
    at = -1
    for _ in range(nth):
        at = text.index("\n" + words, at + 1)
    return text.count("\n", 0, at + 1) + 1


def titles(c: Control) -> None:
    print("a section title stands once in a block:")
    c.passes("the file as it is", CLEAN)
    c.passes("the same with CRLF line ends", CLEAN.replace("\n", "\r\n"))
    entry = "- **One more.** Its body.\n\n"
    last = CLEAN.index("## [2.0.0]")
    for label, heading in (("again at the end of [Unreleased]", "### Fixed"), ("in another case", "### fixed"),
                           ("with blanks behind it", "### Fixed  "), ("closed as Markdown allows", "### Fixed ###"),
                           ("with more blanks before it", "###   Fixed")):
        text = CLEAN[:last] + heading + "\n\n" + entry + CLEAN[last:]
        first, second = line_of(text, "### Fixed"), text.count("\n", 0, last) + 1
        c.case(f"`### Fixed` {label}", text, (f"CHANGELOG.md:{second}: [Unreleased] a second section `### ",
                                              f"the first at line {first}:"))
    text = CLEAN[:last] + "### Fixed ###\n\n" + entry + CLEAN[last:]
    c.case("the same in a file with CRLF line ends", text.replace("\n", "\r\n"), ("a second section `### Fixed`",))
    text = CLEAN.replace("### Fixed\n", "### Fixed\n\n### Fixed\n", 1)
    first = line_of(text, "### Fixed")
    c.case("twice, nothing between", text, (f"CHANGELOG.md:{first + 2}: [Unreleased] a second", f"at line {first}:"))
    text = CLEAN.replace("## [1.0.0]\n", "### Changed\n\n" + entry + "## [1.0.0]\n", 1)
    c.case("twice in a release", text, (f"CHANGELOG.md:{line_of(text, '### Changed', 3)}: [2.0.0] a second section",
                                        f"`### Changed`, the first at line {line_of(text, '### Changed', 2)}:"))
    text = CLEAN + "\n### Added\n\n" + entry
    c.case("twice in the file's last block", text,
           (f"CHANGELOG.md:{line_of(text, '### Added', 5)}: [1.0.0] a second",))
    c.case("again as the file's last line", CLEAN + "\n### Added\n", ("[1.0.0] a second section `### Added`",))
    text = CLEAN.replace("### Changed\n\n- **Released", "```md\n## [1.5.0]\n```\n\n### Fixed\n\n- **Released", 1)
    c.case("again behind a release's heading in a code block", text, ("[2.0.0] a second section `### Fixed`",))
    text = CLEAN[:last] + "### Notes\n\n" + entry + "### Notes\n\n" + entry.replace("One", "Two") + CLEAN[last:]
    c.case("a title that is none of the usual ones, twice", text, ("[Unreleased] a second section `### Notes`",))
    c.passes("the same once", CLEAN[:last] + "### Notes\n\n" + entry + CLEAN[last:])
    c.passes("a deeper heading twice", CLEAN[:last] + "#### Fixed\n\n#### Fixed\n\n" + CLEAN[last:])

    print("the titles of [Unreleased] stand in one order:")
    for a, b in zip(SECTIONS, SECTIONS[1:]):
        one, two = section(CLEAN, a), section(CLEAN, b)
        text = CLEAN.replace(one + two, two + one, 1)
        if (a, b) == ("Removed", "Fixed"):
            c.passes("`### Fixed` before `### Removed`", text)
            continue
        c.case(f"`### {b}` before `### {a}`", text, (
            f"CHANGELOG.md:{line_of(text, '### ' + a)}: [Unreleased] the section `### {a}` stands after",
            f"after `### {b}`, at line {line_of(text, '### ' + b)}: the order is"))
    text = CLEAN.replace(section(CLEAN, "Added"), "", 1)
    text = text.replace("## [2.0.0]", section(CLEAN, "Added") + "## [2.0.0]", 1)
    c.case("`### Added` at the end", text, ("`### Added` stands after `### Documentation`",))
    fixed = section(CLEAN, "Fixed")
    text = CLEAN.replace(fixed, "", 1).replace("### Changed", "### Notes\n\n" + entry + fixed + "### Changed", 1)
    c.case("`### Fixed` before two of them, a title of its own beside it", text,
           ("`### Changed` stands after `### Fixed`", "`### Deprecated` stands after `### Fixed`"))


def base(c: Control) -> None:
    print("no entry of the base's [Unreleased] is lost:")
    was = c.write("base.md", CLEAN)
    given = ("--base", was)
    gone = "CHANGELOG.md: an entry of the base's [Unreleased] (its line {}) is gone, and nothing names it: {}"

    def entry(title: str, which: str) -> str:
        start = CLEAN.index(f"- **{title}, the {which}")
        ends = [CLEAN.find(mark, start + 1) for mark in ("\n- ", "\n\n")]
        return CLEAN[start:min(e for e in ends if e >= 0) + 1]

    first, second = entry("Changed", "first"), entry("Changed", "second")
    line = line_of(CLEAN, "- **Changed, the first")
    c.passes("the file as it was", CLEAN, *given, words=("14 entries of the base, none lost (0 said above)",))
    c.case("an entry taken out", CLEAN.replace(first, "", 1), (gone.format(line, "Changed, the first entry."),), *given)
    c.case("one whose headline is on two lines", CLEAN.replace(second, "", 1),
           (gone.format(line + 2, "Changed, the second entry."),), *given)
    text = CLEAN.replace(entry("Added", "first"), "", 1).replace(entry("Documentation", "second"), "", 1)
    c.case("the first and the last", text, ("Added, the first entry.", "Documentation, the second entry."), *given)
    c.case("a section taken out whole", CLEAN.replace(section(CLEAN, "Security"), "", 1),
           ("Security, the first entry.", "Security, the second entry."), *given)
    c.case("an entry taken out, another written in its place",
           CLEAN.replace(first, "- **Changed, a third entry.** Its body says something else.\n", 1),
           ("Changed, the first entry.",), *given)
    c.case("one taken out, another whose headline begins like it in its place",
           CLEAN.replace(second, "- **Changed, the second.** Another body.\n", 1), ("Changed, the second entry.",),
           *given)
    c.case("one taken out, a longer headline that begins with its own in its place",
           CLEAN.replace(second, "- **Changed, the second entry. And more.** Another body.\n", 1),
           ("Changed, the second entry.",), *given)
    anew = first.replace("the first entry", "a third").replace("in one sentence", "in one word")
    c.case("one written anew, headline and body", CLEAN.replace(first, anew, 1), ("Changed, the first entry.",), *given)
    bare = CLEAN.replace(first, "- **Changed, a headline alone.**\n" + first, 1)
    c.case("one with no body taken out, another written", CLEAN.replace(first, "- **New.** Its body.\n" + first, 1),
           ("Changed, a headline alone.",), "--base", c.write("bare-entry.md", bare), was=bare)
    c.case("a headline lost, its text left in the entry above",
           CLEAN.replace("- **Fixed, the second\n  entry.** Its", "  Its", 1), ("Fixed, the second entry.",), *given)
    text = CLEAN.replace(first, "", 1)
    text = text.replace("### Changed\n\n- **Released", "### Changed\n\n" + first + "- **Released", 1)
    c.case("an entry moved into a release the base holds", text, ("Changed, the first entry.",), *given)
    plain = CLEAN.replace(first, first + "- An entry with no headline, which the other rules refuse.\n", 1)
    c.case("an entry with no headline taken out", CLEAN, ("An entry with no headline",), "--base",
           c.write("plain.md", plain), was=plain)

    moved = CLEAN.replace(first, "", 1).replace("### Fixed\n\n", "### Fixed\n\n" + first, 1)
    c.passes("an entry moved to another section", moved, *given, words=("none lost (0 said above)",))
    c.passes("an entry whose body changed", CLEAN.replace("means, in one sentence", "is", 1), *given,
             words=("none lost (0 said above)",))
    c.passes("one more entry", CLEAN.replace(first, "- **New.** Its body.\n" + first, 1), *given,
             words=("14 entries of the base, none lost (0 said above)",))
    c.passes("an entry whose headline changed", CLEAN.replace("Changed, the first entry.", "Another headline.", 1),
             *given, words=(f"note: base:{line}: `Changed, the first entry.` is written anew as `Another headline.`",
                            "none lost (1 said above)"))
    anew = first.replace("Changed, the first entry.", "Another headline.").replace("behind it: Changed.", "behind it.")
    c.passes("the same, its body changed further on", CLEAN.replace(first, anew, 1), *given,
             words=("is written anew as `Another headline.`",))
    rolled = "## [Unreleased]\n\n### Added\n\n- **New.** Its body.\n\n## [3.0.0] - 2026-02-03\n"
    c.passes("the section become a release", CLEAN.replace("## [Unreleased]\n", rolled, 1), *given,
             words=("none lost (0 said above)",))
    c.passes("a base with CRLF line ends", CLEAN, "--base", c.write("crlf.md", CLEAN.replace("\n", "\r\n")))
    c.passes("a base whose [Unreleased] is empty", CLEAN, "--base", c.write(
        "empty.md", "# Changelog\n\n## [Unreleased]\n\n## [2.0.0]\n\n- **Released.** Its body.\n"),
        words=("0 entries of the base",))

    print("an entry taken out on purpose is named:")
    text = CLEAN.replace(second, "", 1)
    said = c.write("said.txt", "A title\n\nThe entry `Changed, the second\nentry.` says what no release held.\n")
    c.passes("named, across a line end", text, *given, "--named", said,
             words=("`Changed, the second entry.` is gone, and named", "none lost (1 said above)"))
    c.case("two taken out, one of them named", text.replace(first, "", 1), ("Changed, the first entry.",), *given,
           "--named", said)
    c.case("named by a part of its headline", text, ("Changed, the second entry.",), *given, "--named",
           c.write("part.txt", "Changed, the second entry, says what no release held.\n"))
    c.case("named in no word", text, ("Changed, the second entry.",), *given, "--named", c.write("none.txt", ""))

    print("nothing to compare is not a pass:")
    tip = c.write("tip.md", CLEAN)
    absent, bare = os.path.join(c.top, "absent.md"), c.write("bare.md", "# Changelog\n\n## [2.0.0]\n\n- **A.** B.\n")
    for label, args, words in (("a base that is not there", ("--base", absent, tip), "nothing to compare"),
                               ("a base with no [Unreleased]", ("--base", bare, tip), "the base has no [Unreleased]"),
                               ("a text of names that is not there", (*given, "--named", absent, tip),
                                "nothing to compare"),
                               ("--named and no base", ("--named", said, tip), "--base FILE [--named FILE] go with"),
                               ("--base and no file behind it", (tip, "--base"), "--base FILE [--named FILE] go with"),
                               ("two CHANGELOGs", (*given, tip, tip), "--base FILE [--named FILE] go with"),
                               ("--headlines beside it", ("--headlines", *given, tip), "--base FILE [--named FILE]")):
        rc, out = c.run(*args)
        c.verdict(rc == 2 and words in out and "Traceback" not in out, "CAUGHT", label, f"exit {rc}, {out.strip()!r}")


def main() -> int:
    ap = argparse.ArgumentParser(prog=PROG)
    ap.add_argument("--guard", default=os.path.join(HERE, "check-changelog.py"),
                    help="the guard to control (default: beside this file)")
    guard = os.path.abspath(ap.parse_args().guard)
    if not os.path.isfile(guard):
        print(f"{PROG}: no guard at {guard}", file=sys.stderr)
        return 2
    with tempfile.TemporaryDirectory(prefix="qb-changelog-") as top:
        c = Control(guard, os.path.realpath(top))
        try:
            titles(c)
            base(c)
        except (RuntimeError, ValueError, OSError, subprocess.TimeoutExpired) as e:
            print(f"{PROG}: could not run: {e}", file=sys.stderr)
            return 2
    ran = sum(c.counts.values())
    print(f"{PROG}: " + ", ".join(f"{n} {k}" for k, n in c.counts.items()) + f" of {ran} case(s)")
    if ran < FLOOR:
        print(f"{PROG}: at least {FLOOR} cases were expected")
        return 1
    return 1 if c.counts["MISSED"] else 0


if __name__ == "__main__":
    sys.exit(main())
