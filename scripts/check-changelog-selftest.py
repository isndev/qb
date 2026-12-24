#!/usr/bin/env python3
"""check-changelog-selftest.py -- NEGATIVE CONTROLS for check-changelog.py: what it reads, the titles, --base, each
rule.

One commit took another entry out of a CHANGELOG, a later one left a section title twice, and the guard passed both.
Every case here writes a small CHANGELOG, changes ONE thing in it, runs the real guard over it as doc-lint.sh does, a
child process, and requires its verdict and its words:

  * a section title that stands twice in a block, [Unreleased] or a release, next to the first or far from it, in
    another case, with blanks or `#` behind it: refused with both lines; the same title in two blocks, in a code block
    of a release, a deeper heading twice: passed;
  * in [Unreleased], each two neighbours of the order exchanged: refused with both lines; Removed and Fixed either way,
    an order of its own in a release, a title that is none of the order's: passed;
  * a code block and a comment over several lines open no block, no section and no entry: what they show is no base, no
    duplicate and no entry kept, and in [Unreleased] a line of theirs the release body would read is refused; a heading
    in another spelling, a release that stands twice, a file that is no UTF-8 text: refused;
  * with --base, an entry taken out, two of them, one without a headline, a headline whose text went into the entry
    above it, one moved into a release the base holds: refused, by name; an entry moved to another section, one whose
    body changed, one whose headline changed, one more, the section become a release: passed; the entry taken out named
    in the text of --named, across its line ends: passed, and said; named by a part of its headline, inside a longer
    word or headline, or in pieces over two messages: refused. Two entries made one, one whose old body two others open
    on, a body too short to know an entry by: refused until they are named;
  * a base that is not there, or has no [Unreleased], and the options given wrong: exit 2.

  * one refusal for each rule on paragraphs and headlines. Their forms are controlled by the superproject's dev/agent,
    over the real files too; what doc-lint.sh makes of a finding, by doc-lint-selftest.py.

Each plant is asserted LANDED -- the text differs from the one it was made from -- before the guard is asked.

USAGE
-----
    ./scripts/check-changelog-selftest.py                 # the guard beside this file
    ./scripts/check-changelog-selftest.py --guard PATH    # another copy of it (a mutant, to see this fail)

Exit status: 0 every case came out as required, 1 one did not (MISSED), 2 the control could not run, 3 it did not end.
"""

from __future__ import annotations

import argparse
import os
import sys
import tempfile

from bounded import bounded, child

HERE = os.path.dirname(os.path.abspath(__file__))
PROG = "check-changelog-selftest.py"
FLOOR = 120  # the cases below, at least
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
        r = child([sys.executable, self.guard, *args], LIMIT, capture_output=True, text=True, encoding="utf-8",
                  errors="replace")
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
        self.verdict(got == rc and all(w in flat for w in words) and
                     ("\n" + flat).count("\n  CHANGELOG.md") <= len(words),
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


def reading(c: Control) -> None:
    """One reading of the file, each check asks it: blocks, sections and entries stand where Markdown shows them."""
    print("a code block and a comment open nothing:")
    entry = "- **One more.** Its body.\n"
    for label, opens, closes in (("a code block", "~~~", "~~~"), ("a comment", "<!--", "-->")):
        shown = f"{opens}\n## [Unreleased]\n\n### Fixed\n\n- **Shown.** Its body.\n{closes}\n\n"
        c.passes(f"an [Unreleased] in {label} before the file's own", CLEAN.replace("## [Unreleased]", shown + "## [Unreleased]", 1))
        base = c.write("shown.md", CLEAN.replace("## [Unreleased]", shown + "## [Unreleased]", 1))
        taken = CLEAN.replace("- **Changed, the second\n  entry.** Its body is short.\n", "", 1)
        c.case(f"the same in the base, and an entry of its own [Unreleased] gone", taken, ("Changed, the second entry.",),
               "--base", base)
        kept = taken.replace("## [2.0.0]", f"## [3.0.0]\n\n{opens}\n- **Changed, the second entry.** Its body is short.\n"
                             f"{closes}\n\n## [2.0.0]", 1)
        c.case(f"an entry gone, and shown in {label} of a new release", kept, ("Changed, the second entry.",), "--base",
               c.write("base.md", CLEAN))
        twice = CLEAN.replace("## [1.0.0]\n", f"{opens}\n### Changed\n{closes}\n\n## [1.0.0]\n", 1)
        c.passes(f"a title again in {label} of a release", twice)
        fence = opens == "~~~"
        says = ("- **Shows.** This:\n\n", "\n\n  It ends.\n") if fence else ("- **Shows.** This.\n\n", " It ends.\n")
        hides = CLEAN.replace(entry_of("Changed", "second"), says[0] + f"{opens}\n## [1]\n{closes}" + says[1] +
                              entry_of("Changed", "second"), 1)
        at = line_of(hides, opens)
        c.case(f"a line the release body reads, in {label} at the margin of [Unreleased]", hides,
               (f"CHANGELOG.md:{at}: [Unreleased] {'a code fence' if fence else 'an HTML comment'} opens and never "
                f"closes before line {at + 1}",))
        c.passes(f"the same, in {label} that is indented", hides.replace(f"{opens}\n## [1]\n{closes}",
                                                                        f"  {opens}\n  ## [1]\n  {closes}"))
    c.case("a code fence that never closes", CLEAN + "\n```\n", ("a code fence opens and never closes",))
    text = CLEAN + "\n<!-- more.\n"
    c.case("a comment that never closes", text, (f"CHANGELOG.md:{line_of(text, '<!--')}: an HTML comment opens a line and "
                                                 f"closes nowhere",))
    c.case("the same, and another below it", text + "\n<!-- and more.\n", (f"CHANGELOG.md:{line_of(text, '<!--')}: an HTML",))
    text = CLEAN.replace("### Changed\n", "<!-- one line -->\n\n### Changed\n", 1)
    c.case("a title again, between two comments of one line", text.replace(
        "### Deprecated\n", "### Changed\n\n" + entry + "\n<!-->\n\n### Deprecated\n", 1), ("a second section `### Changed`",))

    note = CLEAN.replace(entry_of("Changed", "second"), entry_of("Changed", "second") +
                         "  <!-- a note that no sentence ends (the\n  * its star\n\n  # its title\n  of: -->\n", 1)
    c.passes("a comment over lines shows nothing, whatever it holds", note)
    text = note.replace("of: -->", "of: --> and the text behind it cut (the", 1)
    c.case("a sentence cut behind its end", text, (f"CHANGELOG.md:{line_of(text, '  of: -->')}: [Unreleased] a paragraph ends "
                                                   f"before its sentence does",))

    print("a heading is written in one way:")
    last = CLEAN.index("## [2.0.0]")
    for label, heading in (("a section's with a blank before it", " ### Fixed"), ("a section's with a tab", "###\tFixed"),
                           ("a block's with a blank before it", " ## [2.1.0]"), ("a block's with two blanks", "##  [2.1.0]"),
                           ("a section's with no title", "###")):
        text = CLEAN[:last] + heading + "\n\n" + entry + "\n" + CLEAN[last:]
        c.case(label, text, (f"CHANGELOG.md:{text.count(chr(10), 0, last) + 1}: UNREADABLE, a heading written",
                             *(["a paragraph ends before its sentence"] if heading == "###" else [])))
    c.passes("a heading of level 2 with no name is text", CLEAN[:last] + "## Notes\n\n" + CLEAN[last:])
    c.passes("`### C` beside `### C#`", CLEAN[:last] + "### C\n\n" + entry + "\n### C#\n\n" + entry.replace("One", "Two") +
             "\n" + CLEAN[last:])
    c.case("`### C#` twice", CLEAN[:last] + "### C#\n\n" + entry + "\n### C# #\n\n" + entry.replace("One", "Two") + "\n" +
           CLEAN[last:], ("a second section `### C#`",))
    c.case("a title again, a comment on its line", CLEAN[:last] + "### Fixed <!-- more -->\n\n" + entry + "\n" + CLEAN[last:],
           ("a second section `### Fixed`",))
    c.case("a title again, in capitals no lower case has", CLEAN[:last] + "### Stra\u00dfe\n\n" + entry + "\n### STRASSE\n\n" +
           entry.replace("One", "Two") + "\n" + CLEAN[last:], ("a second section `### STRASSE`",))
    c.case("a release that stands twice", CLEAN + "\n## [2.0.0]\n\n" + entry, ("a second block `## [2.0.0]`",))
    c.case("[Unreleased] twice", CLEAN + "\n## [Unreleased]\n\n" + entry, ("a second block `## [Unreleased]`, the first at line 3",))
    small, block = f"## [unreleased]\n\n{entry}\n", "## [Unreleased]"
    c.case("[unreleased] after [Unreleased]", CLEAN + "\n" + small, ("a second block `## [unreleased]`",))
    c.case("[unreleased] before [Unreleased]", CLEAN.replace(block, small + block, 1),
           ("a second block `## [Unreleased]`",))
    for first, second in (("unreleased", "Unreleased"), ("Unreleased", "unreleased")):
        c.case(f"[{first}] with nothing in it, before [{second}]", f"## [{first}]\n## [{second}]\n" + entry,
               (f"CHANGELOG.md:2: a second block `## [{second}]`, the first at line 1",))
    c.case("a release with two spellings", CLEAN + "## [Stra\u00dfe]\n## [STRASSE]\n",
           ("a second block `## [STRASSE]`",))
    c.passes("two distinct releases", CLEAN + "## [v1]\n## [V2]\n")

    print("a file is UTF-8 text:")
    c.passes("with the mark some editors put before it", "\ufeff" + CLEAN[len("# Changelog\n\n"):])
    path = c.write("bytes.md", CLEAN)
    with open(path, "ab") as fh:
        fh.write(b"\xff\n")
    for label, args in (("a byte that is none", (path,)), ("the same in the base", ("--base", path, c.write("tip.md", CLEAN)))):
        rc, out = c.run(*args)
        c.verdict(rc == 2 and "no UTF-8 text" in out and "Traceback" not in out, "CAUGHT", label, f"exit {rc}, {out!r}")


def each_rule(c: Control) -> None:
    print("each rule on paragraphs and headlines:")
    entry = entry_of("Changed", "second")
    for label, new, words in (
            ("a sentence with no end", entry.replace("short.", "short, and (the"), "a paragraph ends before its sentence"),
            ("a `:` that introduces nothing", entry.replace("short.", "short:"), "ends on `:` and nothing it introduces"),
            ("a headline with a bracket open", "- **One (more.** Its body.\n" + entry, "a headline cut off -- a bracket"),
            ("a headline that ends inside a word", "- **One mo**re. Its body.\n" + entry, "a headline cut off -- its `**`"),
            ("an entry with no headline", "- One more. Its body.\n" + entry, "an entry with no bold headline"),
            ("a headline twice", entry + entry, "the same headline as at line"),
            ("an entry opened with a star", "* **One more.** Its body.\n" + entry, "an entry opened with `*`")):
        c.case(label, CLEAN.replace(entry, new, 1), (words,))
    text = CLEAN.replace("### Changed\n\n", "### Changed\n\nA note.\nIts second line.\n\n", 1)
    c.case("text before the first entry of a section", text,
           (f"CHANGELOG.md:{line_of(text, 'A note.')}: [Unreleased] text before the first entry of its section, which the "
            f"release body cannot place: A note.",))
    text = CLEAN.replace("## [2.0.0]", "### Notes\n\nA note.\n\n## [2.0.0]", 1)
    c.case("text in a section with no entry, the last", text,
           (f"CHANGELOG.md:{line_of(text, 'A note.')}: [Unreleased] text before the first entry",))
    alone = "# Changelog\n\n## [Unreleased]\n\nNothing yet.\n\n## [2.0.0]\n\n- **A.** B.\n"
    c.passes("an [Unreleased] of one sentence, no section and no entry", alone)
    for label, text in (("a file with no [Unreleased]", alone.replace("## [Unreleased]", "## [2.1.0]")), ("an empty one", "")):
        rc, out = c.run(c.write("none.md", text))
        c.verdict(rc == 2 and "no [Unreleased] section" in out and "Traceback" not in out, "CAUGHT", label, f"exit {rc}, {out!r}")
    path = c.write("listed.md", CLEAN.replace(entry, entry + "- No headline here.\n", 1))
    rc, out = c.run("--headlines", path)
    at, listed = line_of(CLEAN, "- **Changed, the second"), [line.split("\t") for line in out.splitlines()]
    c.verdict(rc == 0 and len(listed) == 15 and [path, str(at), "bold", "Changed, the second entry."] in listed and
              [path, str(at + 2), "none", ""] in listed, "CONFIRMED", "--headlines lists each entry", f"exit {rc}, {out!r}")
    rc, out = c.run("--headlines", os.path.join(c.top, "absent.md"))
    c.verdict(rc == 2 and "nothing to list" in out and "Traceback" not in out, "CAUGHT", "--headlines of a file that is not "
              "there", f"exit {rc}, {out!r}")
    path = c.write("empty.md", "# Changelog\n\n## [Unreleased]\n\n## [2.0.0]\n\n- **A.** B.\n")
    rc, out = c.run(path)
    c.verdict(rc == 2 and "no paragraph in [Unreleased]" in out, "CAUGHT", "an [Unreleased] that holds nothing",
              f"exit {rc}, {out!r}")
    rc, out = c.run("--headlines", path)
    c.verdict(rc == 0 and not out, "CONFIRMED", "--headlines of one that holds nothing", f"exit {rc}, {out!r}")
    with open(c.guard, encoding="utf-8") as fh:
        source = fh.read()
    if source.count("LIMIT = 120 ") != 1:
        raise RuntimeError("the guard's bound is written otherwise")
    soon, pipe = c.write("soon.py", source.replace("LIMIT = 120 ", "LIMIT = 1 ")), os.path.join(c.top, "pipe")
    if hasattr(os, "mkfifo"):
        os.mkfifo(pipe)
        done = child([sys.executable, soon, pipe], LIMIT, capture_output=True, text=True)
        c.verdict(done.returncode == 3 and "DID NOT END" in done.stdout, "CAUGHT", "a pipe nobody writes to",
                  f"exit {done.returncode}, {done.stdout!r}")


def entry_of(title: str, which: str) -> str:
    """The entry of CLEAN with this headline."""
    start = CLEAN.index(f"- **{title}, the {which}")
    ends = [CLEAN.find(mark, start + 1) for mark in ("\n- ", "\n\n")]
    return CLEAN[start:min(e for e in ends if e >= 0) + 1]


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

    entry = entry_of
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
    one = "## [Unreleased]\n- **First.** Text.\n"
    two = "- **Second.** Text.\n"
    for old, current in (("v1", "V1"), ("V1", "v1"), ("Stra\u00dfe", "STRASSE")):
        original = one + two + f"## [{old}]\n" + two
        present = one + f"## [{current}]\n" + two
        args = ("--base", c.write("old.md", original))
        c.case(f"[{old}] respelled [{current}] cannot account for a loss", present,
               (gone.format(3, "Second."),), *args, was=original)
        c.passes(f"the entry moved to a new release beside [{current}]", present + "## [V2]\n" + two, *args,
                 words=("2 entries of the base, none lost",))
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

    print("an entry for an entry:")
    long = "Its body says at some length what became of the thing, " + "and more of it, " * 3 + "all told: "
    assert 80 < len(long) < 120
    letters = "a" * 100

    def two(*items: str) -> str:
        return "# Changelog\n\n## [Unreleased]\n\n" + "".join(f"- **{h}** {b}\n" for h, b in items)

    A, B = ("One.", long + "one."), ("Two.", long + "two.")
    same = ("Two.", long + "one.")
    short = "It is done, whatever the platform is, now."
    for label, was_, now_, named, lost_ in (
            ("two entries made one", (A, same), (("New.", long + "one."),), "", ("One.", "Two.")),
            ("the same, one of them named", (A, same), (("New.", long + "one."),), "One. went into New.", ("Two.",)),
            ("the same, both named", (A, same), (("New.", long + "one."),), "One. and Two. became New.", ()),
            ("one whose body two others open on", (A,), (("New.", long + "one."), ("Newer.", long + "one. More.")), "",
             ("One.",)),
            ("the same, named", (A,), (("New.", long + "one."), ("Newer.", long + "one. More.")), "it was One.", ()),
            ("two written anew, each its own", (A, B), (("New.", A[1]), ("Newer.", B[1])), "", ()),
            ("a headline twice in the base, once now", (A, A), (A,), "", ("One.",)),
            ("a body of a few words, another headline", (("One.", "Body."),), (("New.", "Body."),), "", ("One.",)),
            ("one of a sentence, another headline and more text", (("One.", short),), (("New.", short + " And more."),), "",
             ()),
            ("100 characters of 120 the same", (("One.", letters + "b" * 40 + "."),), (("New.", letters + "c" * 40 + "."),), "",
             ("One.",)),
            ("120 characters the same, and then another end", (("One.", "a" * 120 + "b."),), (("New.", "a" * 120 + "c."),),
             "", ()),
            ("119 characters the same", (("One.", "a" * 119 + "b."),), (("New.", "a" * 119 + "c."),), "", ("One.",)),
            ("named inside a longer word", (("Fix.", A[1]), B), (B,), "HotFix.", ("Fix.",)),
            ("named inside a file's name", (("Fix", A[1]), B), (B,), "see Fix.cpp", ("Fix",)),
            ("named inside the longer headline of another", (("Fix.", A[1]), ("Fix. And more.", B[1])),
             (("Fix. And more.", B[1]),), "Fix. And more. stays", ("Fix.",)),
            ("two named, the longer one's headline first", (("Fix.", A[1]), ("Fix. And more.", B[1])),
             (("New.", "Its body."),), "Fix. And more. is gone, and Fix. is.", ()),
            ("named in two messages, a half in each", (("Fix timeout.", A[1]), B), (B,), "Fix\0timeout.", ("Fix timeout.",)),
            ("the same with a blank line between", (("Fix timeout.", A[1]), B), (B,), "Fix\n\ntimeout.", ("Fix timeout.",)),
            ("named in the second message, in bold", (("Fix timeout.", A[1]), B), (B,), "one\n\0**Fix\ntimeout.** went.", ())):
        args = ("--base", c.write("two.md", two(*was_)), "--named", c.write("two.txt", named))
        if lost_:
            c.case(label, two(*now_), tuple(f": {head}\n" for head in lost_), *args)
        else:
            c.passes(label, two(*now_), *args)

    c.case("two made one: which, is said", two(("New.", long + "one.")),
           ("is written anew, or made one with another, and which is said by nothing -- `New.` opens on its body", ": Two.\n"),
           "--base", c.write("two.md", two(A, same)))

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
            reading(c)
            titles(c)
            base(c)
            each_rule(c)
        except (RuntimeError, ValueError, OSError) as e:
            print(f"{PROG}: could not run: {e}", file=sys.stderr)
            return 2
    ran = sum(c.counts.values())
    print(f"{PROG}: " + ", ".join(f"{n} {k}" for k, n in c.counts.items()) + f" of {ran} case(s)")
    if ran < FLOOR:
        print(f"{PROG}: at least {FLOOR} cases were expected")
        return 1
    return 1 if c.counts["MISSED"] else 0


if __name__ == "__main__":
    sys.exit(bounded(main, 300))
