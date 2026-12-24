#!/usr/bin/env python3
"""check-process-words.py -- no tracked file cites a review round, a pass number or a role of the development process,
nor the older numbering of its plans and lists or a document of the development superproject.

WHY THIS EXISTS
---------------
The commits that make qb are written in rounds: a change is reviewed, the findings are answered, the answer is reviewed
again, and the people and machines doing it have names inside the process (who steers, who reads, which host ran it).
Those numbers and names leaked into the files: a comment that says where a finding came from by its round, a test that
says which pass of the work fixed it, a CHANGELOG entry that says which role decided. None of it can be read by anyone
outside the process -- the numbering is private, its gaps say more than they should, and the file outlives the
numbering. The released tree had none of it (the tag v3.3.0 reads zero, every pattern of the first eight below); the
work after it put 2366 hits in 112 files by the commit this guard landed on -- `src/` 756, `tests/` 1338, the CHANGELOG
and the other files at the root 153, `scripts/` 105, `cmake/` 11, `readme/` 2, `llm/` 1. A rule written down is advice;
this is the check.

The older work left the same kind of text, and that one shipped: a finding of the I/O plan cited by its dotted number,
the plan file by its name, a defect list's entries, the unit of the work, the test suite restructure's specification,
its sections and its per-file notes, and the analysis documents of the development superproject -- none of them in the
repository, none of them readable by its reader. The five last patterns below hold that numbering; it is older than
the eight, so the v3.3.0 tree does NOT read zero on them (CENSUS below), and the tree after them was cleaned to zero.

WHAT IT CATCHES
---------------
Thirteen patterns, each derived from the corpus and named in the output of a census: the forms the tree held, and the
other spellings of the same citation -- a hash, a hyphen or an abbreviation before the number, digits for a word, a
quoted name --, which no tree measured held. The first eight hold zero on the v3.3.0 tree:

  review-number   the word review (or reviews) followed by an identifier: a number (with any suffix, `64-B`; after a
                  hash, `no.`, a hyphen or the letter R as well, or as an ordinal in parentheses), a named set of
                  capitals with hyphens (`X-...`), or one capital letter before `)`, `,`, `;` or `:`; a set's name
                  standing alone -- X, then a dash and two capitals or more, or one capital, then a dash and one
                  capital letter -- the shape only the review sets' names take in this tree; and a finding by its
                  review and number, R and digits, a dash, one lowercase letter and digits.
  review-ordinal  an ordinal -- first to thirty-ninth spelled out, or any in digits (`<N>th`) -- before review or
                  reviews, an `independent` or `focused` between them allowed.
  round-number    the word round (or rounds) followed by a number from 3 up, a letter suffix allowed (`9b`), a hash or
                  a hyphen before it, or spelled out from three to twelve.
  pass-ordinal    an ordinal word from fourth up, spelled out, before pass (`-` or a blank between them), sixteenth
                  left out (see below).
  pilot           the role noun pilot after the definite article, in the plural or in quotes as well, or in the
                  possessive.
  reviewer        the role noun reviewer in the possessive, or after the agent's `by the` / `by a`.
  implementer     the role noun implementer after the definite article, or in the possessive.
  machine         a machine named by its place in the process: the definite article, then other, Windows, Linux,
                  macOS or WSL, then machine; or the definite article before Mac.

The five of the older numbering:

  plan-finding    the word finding followed by a dotted number (2.7, 2.B.5, 2.C.14), a hash before it allowed; a
                  finding by hash and number alone; and the I/O plan's file name, in capitals as the tree wrote it.
  defect-list     a defect list's entry: a lowercase name, then -defect- and a number.
  work-unit       the unit of the work, the word lot: after perf; after the or this when before, outside or of comes
                  first; after this, in the possessive, and so after the where own, mutant, measure, base, tree, change
                  or commit follows; before a number; and lots after composition of. And the paper a lot is given by,
                  the word brief in the possessive.
  suite-spec      the test suite restructure's specification, the word spec: after restructure, suite or test-suite;
                  before a section sign; before addition or strengthening (a plural allowed); after per the; after the,
                  in the possessive or before calls for. And a per-file note of that work, by its word or by its name
                  (qbio-c or qbcore-c, then a number). The word spec is read in lowercase, a capital only where a
                  sentence starts with it: an identifier `spec` in code is the usual reading, and it never stands
                  beside these words.
  superproject-doc  a path under the superproject's analysis or tests-audit directory, read to its end: a document of
                  the development superproject, which a reader of this repository cannot open.

The words are read in any case (a heading in capitals cites as much as a sentence); an identifier is read in its own,
and Mac keeps its capital -- the MAC of a record is a message authentication code. A phrase is read across ONE line
break, the next line's indentation and comment leader (`//`, `///`, `/*`, `*`, `#`, `--`, `;`, `>`, `%`) dropped: a
comment wrapped at the column limit splits a two-word phrase as often as not. The hit is reported on the line where it
starts.

WHAT IT DELIBERATELY DOES NOT CATCH
-----------------------------------
Every word above has an innocent use in this tree, and the patterns are as wide as the corpus allows and no wider:

  * review alone, "code review", "peer review", an independent review with no ordinal, "the review of <a change>",
    "N rounds of independent review" (a count, not a citation): no identifier, so no numbering to read.
  * round 1 and round 2: the QUIC handshake test's two rounds of traffic (tests/io/system/quic/quic-handshake.cpp),
    and "round trip". A process citation of a first or second round is therefore missed (none in the tree measured).
  * pass followed by a number, and the first, second and third pass: the event loop's own passes (pass 0 is a
    core's construction, the dispatch tests count passes 1 to 3, a measurement reads "a quiet socket's pass 47x").
    A process citation of pass <N> is therefore missed (none in the tree measured). The sixteenth pass is the
    coroutine scheduler's bound (src/qb/io/async/coroutine/scheduler.h, the readme and the reference say it), so
    a process sixteenth is missed too.
  * the reviewer and a reviewer: "a reviewer should know" (the pull-request template), "a verdict a reviewer can act
    on" (coverage.yml) and "the compiler is the reviewer" are the public's reviewer of a pull request or a metaphor.
    Only the possessive and the agent (`by the`) are process forms in this tree.
  * pilot inside a word or a name (`istio-pilot`, a service port in src/qb/io/uri.cpp), other machines, the M4, the
    machine that built it, a state machine.
  * role as an HTTP or a database word, pass by value, pass through, passes the test, two-pass: none matches.
  * the identifiers that sit beside a citation -- a finding's `m3`, `d7`, `M1`, a decision's number, a mutant's name
    -- are not caught alone: they are read when the citation they belong to is removed.
  * finding as a verb ("finding it", "each finding the peer's consumer index") and as a guard's or a test's result
    ("a finding", "the record the finding names"): no dotted number follows. A class named Finding is code.
  * a numbered defect defined in its own file: the scaffold workflow numbers its three defects in its header and says
    "defect 2" after; no list name joins them.
  * a lot as an amount ("sleep a lot longer", "a lot of extra syscalls", "lots of weird code", "a lot 2 times"):
    upstream libev's words and ordinary English; and the lot an auction sells ("the lot's row lock" in the examples).
  * spec as an identifier (`spec`, `specs`, `module_from_spec`, a CMake parameter), a specification the text names
    (the llms.txt one: "the spec requires", "the spec gives"; an interface's: "when the spec is empty"), the C++
    standard's labels (`[temp.spec.general]`), and the section sign after an RFC, a named standard, a public guide or
    a page's own sections ("RFC 9000 §8.1", "docs/TUNING.md §21.8", "(§1, §2)"). A section sign alone is therefore
    never read: a restructure section cited with no spec before it is missed (none in the tree measured).
  * the superproject's tools, hooks and gates named as what runs a check (`dev/agent/...`, `dev/githooks/...`), and
    its other directories: a tool is run, not read, and the scope of this guard is the documents.

CENSUS OF THE OLDER NUMBERING
-----------------------------
Read by this guard, `--census --rev`: the v3.3.0 tree holds 211 hits of the five (plan-finding 124, defect-list 2,
work-unit 6, suite-spec 56, superproject-doc 23) and 0 of the first eight; the tree the cleaning started from held 229
of the five (128, 2, 21, 56, 22) beside 2365 of the eight; the cleaned tree reads 0 of all thirteen.

SCOPE
-----
Every file git tracks in the repository (`git ls-files`; with `--rev`, the tree of that revision), read as bytes, and
its path, where `-`, `_`, `.` and `/` stand for a blank too (a hit in a file's name is reported at line 0). In the
working tree the files not yet added are read as well, those git ignores aside: they are what the next commit adds.
They are counted apart, and no floor counts them. The variables git exports to a hook (`GIT_DIR`, `GIT_INDEX_FILE`) are
not followed: the repository read is the one of the directory asked for.

  * a binary file is skipped -- a NUL byte in its first 8000 bytes, git's own test; counted and said. A text of 16-bit
    units is one for git and not here: with its byte-order mark it is decoded and read;
  * a symbolic link and a submodule are not files of this repository's text, and are skipped;
  * nothing else is excluded. `src/qb/ev/` is qb's own fork of the event loop and in scope; the vendored units under
    `src/qb/vendor/` are read too, unlike for formatting: the patterns are this project's vocabulary, not upstream's,
    and the only hits under `vendor/` are qb's own fork notes in nanolog.cpp -- qb's text, held like any other.
    If an upstream drop ever carries one of these phrases, exclude that file by path here, with its reason.

The text is decoded as UTF-8 (a byte that is not is replaced, never fatal); a line ends at a line feed, a carriage
return before it dropped, so a CRLF file reads exactly as its LF twin.

ANTI-VACUOUS FLOORS
-------------------
  * `--min-files N` floors the number of text files read (default 750 for qb's own run, 1 for a `--root` given): a
    moved root, an empty listing or a git that answers nothing would otherwise read as a clean tree. Zero files read
    is refused whatever the floor.
  * Every run first proves each pattern live: its example, assembled at run time, must be caught, and the near-misses
    above must not be. A pattern that no longer reads its own example fails the run (exit 2) before any file is read.

THE NEGATIVE CONTROL
--------------------
`scripts/check-process-words-selftest.py` plants each pattern alone in a scratch repository and requires the hit, plants
each near-miss and requires none, refuses the vacuous runs, reads CRLF as LF, and runs this guard over its own files.

USAGE
-----
    ./scripts/check-process-words.py                         # qb, working tree: every hit, exit 1 if any
    ./scripts/check-process-words.py --census                # the count per top-level directory and per pattern
    ./scripts/check-process-words.py --census --rev v3.3.0   # the same for a revision's tree, nothing checked out
    ./scripts/check-process-words.py --root ../qev --min-files 50  # another repository, its own floor

Exit status: 0 clean (or a census printed), 1 hits, 2 usage / git / IO error, a vacuous run, or a pattern not live.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys

PROG = os.path.basename(__file__)
# qb's own run: 760 text files at v3.3.0, 914 when this guard landed -- every tree since the release clears it. Raise it
# when the tree grows; never lower it to make a run pass.
DEFAULT_MIN_FILES = 750

# The ordinal words, spelled out, first to thirty-ninth.
_UNITS = ["first", "second", "third", "fourth", "fifth", "sixth", "seventh", "eighth", "ninth"]
_TEENS = ["tenth", "eleventh", "twelfth", "thirteenth", "fourteenth", "fifteenth", "sixteenth", "seventeenth",
          "eighteenth", "nineteenth"]
ORDINALS = _UNITS + _TEENS + ["twentieth"] + ["twenty-" + u for u in _UNITS] + ["thirtieth"] + \
    ["thirty-" + u for u in _UNITS]
# A pass from the fourth up; the first three are the event loop's, the sixteenth the coroutine scheduler's bound.
PASS_ORDINALS = [o for o in ORDINALS if o not in ("first", "second", "third", "sixteenth")]


# A round spelled out, from the third up as in digits.
CARDINALS = ["three", "four", "five", "six", "seven", "eight", "nine", "ten", "eleven", "twelve"]


def _alt(words: list[str]) -> str:
    return "|".join(sorted(words, key=len, reverse=True))


B = r"[ \t]+"  # the blanks between two words (a line break is read as one blank, see join below)
APOS = "['\u2019]"

# The words are read in any case -- a heading in capitals is as private as the sentence under it --, an identifier in
# its own: a number, a set's name in capitals, one capital letter. `Mac` keeps its capital: "the MAC" is a message
# authentication code.
PATTERNS: list[tuple[str, re.Pattern[str]]] = [
    ("review-number", re.compile(r"\b(?i:reviews?)" + B + r"(?:\d+[\w-]*|X[A-Z]*(?:-[A-Z]+)+|[A-Z](?=[),;:]))"
                                 r"|\b(?i:reviews?)(?:[ \t]*#[ \t]*|" + B + r"(?:[Nn]o\.?[ \t]*|R)|-)\d[\w-]*"
                                 r"|\b(?i:reviews?)[ \t]*\([ \t]*\d+(?:st|nd|rd|th)\b"
                                 r"|\bX(?:-[A-Z]{2,}|[A-Z])-[A-Z]\b|\bR\d+-[a-z]\d+\b")),
    ("review-ordinal", re.compile(r"(?i)\b(?:\d+(?:st|nd|rd|th)|" + _alt(ORDINALS) + r")(?:" + B +
                                  r"(?:independent|focused))?" + B + r"reviews?\b")),
    ("round-number", re.compile(r"\b(?i:rounds?)(?:" + B + r"|[ \t]*#[ \t]*|-)(?:[3-9]|[1-9]\d+)[a-z]?\b"
                                r"|\b(?i:rounds?" + B + "(?:" + _alt(CARDINALS) + r"))\b")),
    ("pass-ordinal", re.compile(r"(?i)\b(?:" + _alt(PASS_ORDINALS) + r")(?:" + B + r"|-[ \t]*)pass(?:es|" + APOS +
                                r"s)?\b")),
    ("pilot", re.compile(r"(?i)\bthe" + B + r"[`\"'*_]*pilots?\b|(?<![\w-])pilot" + APOS + r"s\b")),
    ("reviewer", re.compile(r"(?i)(?<![\w-])reviewer" + APOS + r"s\b|\bby" + B + r"(?:the|a)" + B + r"reviewer\b")),
    ("implementer", re.compile(r"(?i)\bthe" + B + r"implementer\b|(?<![\w-])implementer" + APOS + r"s\b")),
    ("machine", re.compile(r"\b(?i:the" + B + r"(?:other|windows|linux|macos|wsl)" + B + r"machine)\b|\b[Tt]he" + B +
                           r"Mac\b")),
    # The older numbering. The plan file's name and the per-file notes' word are assembled from pieces, so that this
    # file's own text holds neither.
    ("plan-finding", re.compile(r"\b(?i:finding)" + B + r"#?\d+(?:\.[A-Z0-9]+)+|\b(?i:finding)[ \t]*#[ \t]*\d+\b|\b" +
                                "QB_IO" + r"_PLAN\b")),
    ("defect-list", re.compile(r"\b[a-z]+-defect-\d+\b")),
    ("work-unit", re.compile(r"(?i)\bperf" + B + r"lot\b|\b(?:before|outside|of)" + B + r"(?:the|this)" + B + r"lot\b"
                             r"|\bthis" + B + r"lot" + APOS + r"s\b|\bthe" + B + r"lot" + APOS + r"s" + B +
                             r"(?:own|mutants?|measures?|base|tree|changes?|commits?)\b"
                             r"|(?<!\ba[ \t])\blots?" + B + r"#?\d+\b|\bbrief" + APOS + r"s\b"
                             r"|\bcomposition" + B + r"of" + B + r"lots\b")),
    ("suite-spec", re.compile(r"\b(?:[Rr]estructure|[Ss]uite|[Tt]est-suite)" + B + r"spec\b|\bspec" + B + r"§"
                              r"|\b[Ss]pec" + B + r"(?:addition|strengthening)s?\b|\b[Pp]er" + B + r"the" + B +
                              r"spec\b|\bthe" + B + r"spec(?:" + APOS + r"s\b|" + B + r"calls" + B + r"for\b)"
                              r"|\b(?i:" + "dossi" + r"er)s?\b|(?<![/\w-])qb(?:io|core)-c\d+\b")),
    ("superproject-doc", re.compile(r"\bdev/(?:analysis|tests-audit)/[\w./-]*")),
]
PATTERN_NAMES = [name for name, _ in PATTERNS]

# The liveness proof run before every scan: each pattern's example must be caught by that pattern, each near-miss by
# none. Assembled from pieces at run time, so that this file's own text holds none of the phrases it refuses.
LIVE_EXAMPLES = [
    ("review-number", "(Huly QB-1, " + "review" + " 12, m3)"),
    ("review-number", "(" + "review" + " #12)"),
    ("review-number", "R12" + "-m3: the case"),
    ("review-ordinal", "the " + "twelfth independent" + " review"),
    ("review-ordinal", "the " + "12th" + " review"),
    ("round-number", "red on " + "round" + " 10"),
    ("pass-ordinal", "the " + "fourteenth" + " pass"),
    ("pilot", "the " + "pilot" + "'s decision"),
    ("reviewer", "the " + "reviewer" + "'s witness"),
    ("implementer", "told to " + "the" + " implementer"),
    ("machine", "for " + "the" + " other machine"),
    ("plan-finding", "(" + "Finding" + " 2.B.5)"),
    ("defect-list", "red (" + "io-defect" + "-3)"),
    ("work-unit", "red before " + "the" + " lot"),
    ("work-unit", "lot" + " 5 measured it"),
    ("suite-spec", "(per the " + "restructure" + " spec)"),
    ("superproject-doc", "see " + "dev/" + "analysis/a.md"),
]
NEAR_MISSES = [
    "a code review", "peer review", "one review (2 files)", "a preview-12 build",
    "pass by value", "the first pass of the loop", "a second pass over the buffer",
    "a two-pass scan", "pass through", "it passes the test", "the role of the user", "a PostgreSQL role",
    "round 1 below", "a round trip", "pass 0", "past the sixteenth pass", "the compiler is the reviewer",
    "a reviewer should know", "istio-pilot", "other machines", "the machine that built it", "the MAC of a record",
    "X-Forwarded-For",
    "finding it", "each finding the peer's index", "the record the finding names", "class Finding:",
    "defect 2 is back", "sleep a lot longer", "a lot of extra syscalls", "lots of weird code",
    "it runs a lot 2 times out of 3", "takes the lot's row lock", "in brief, no", "module_from_spec(spec)",
    "the spec requires it", "when the spec is empty", "[temp.spec.general]", "RFC 9000 §8.1", "docs/TUNING.md §21.8",
    "dev/agent/verify.sh", "dev/githooks/pre-push",
]

# The leader of a continuation line: its indentation and one comment marker.
LEADER = re.compile(r"^[ \t]*(?:///?!?|/\*+!?|\*+(?!/)|#+|--|;+|>+|%+)?[ \t]*")


def scan_text(text: str) -> list[tuple[int, str, str]]:
    """Every hit of a text: (line number, pattern name, the words). A phrase may run over one line break."""
    lines = text.split("\n")
    lines = [ln[:-1] if ln.endswith("\r") else ln for ln in lines]
    hits: list[tuple[int, str, str]] = []
    told = 0  # how much of this line a phrase begun on the line above already covers
    for i, line in enumerate(lines):
        nxt = lines[i + 1] if i + 1 < len(lines) else ""
        lead = LEADER.match(nxt).end() if nxt else 0
        tail = nxt[lead:]
        joined = line + " " + tail if tail else line
        covers = 0
        for name, rx in PATTERNS:
            for m in rx.finditer(joined):
                if m.start() >= len(line) or m.start() < told:
                    continue  # begins on the next line (reported there), or inside a phrase reported above
                hits.append((i + 1, name, m.group(0)))
                if m.end() > len(line) + 1:
                    covers = max(covers, lead + m.end() - len(line) - 1)
        told = covers
    return hits


def liveness() -> list[str]:
    """What is wrong with the patterns (empty: each catches its example and no near-miss)."""
    wrong = []
    for name, example in LIVE_EXAMPLES:
        got = {n for _, n, _ in scan_text(example)}
        if got != {name}:
            wrong.append(f"pattern {name} read its own example as {sorted(got) or 'nothing'}")
    for phrase in NEAR_MISSES:
        got = scan_text(phrase)
        if got:
            wrong.append(f"the near-miss {phrase!r} was caught by {sorted({n for _, n, _ in got})}")
    return wrong


# A hook's git exports the repository it works on, and every git below would read that one, whatever the directory.
GIT_ENV = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}


def git(top: str, *args: str) -> bytes:
    r = subprocess.run(["git", "-C", top, *args], capture_output=True, env=GIT_ENV)
    if r.returncode != 0:
        raise RuntimeError(f"git {' '.join(args)}: {r.stderr.decode('utf-8', 'replace').strip()}")
    return r.stdout


def listing(top: str, rev: str | None) -> list[tuple[str, str, str]]:
    """(mode, object id, path) of every tracked entry -- the index, or the tree of `rev`."""
    out = []
    if rev is None:
        for rec in git(top, "ls-files", "-z", "-s").split(b"\0"):
            if rec:
                meta, path = rec.split(b"\t", 1)
                mode, oid, _stage = meta.decode().split()
                out.append((mode, oid, path.decode("utf-8", "surrogateescape")))
    else:
        for rec in git(top, "ls-tree", "-r", "-z", "--full-tree", rev).split(b"\0"):
            if rec:
                meta, path = rec.split(b"\t", 1)
                mode, _type, oid = meta.decode().split()
                out.append((mode, oid, path.decode("utf-8", "surrogateescape")))
    return out


def not_added(top: str) -> list[str]:
    """The files of the working tree git neither tracks nor ignores; a repository in it (`dir/`) is not this one's."""
    out = git(top, "ls-files", "-z", "--others", "--exclude-standard").split(b"\0")
    return [p.decode("utf-8", "surrogateescape") for p in out if p and not p.endswith(b"/")]


def text_of(data: bytes) -> str | None:
    """The text of a file's bytes, its byte-order mark dropped; None for a binary."""
    if data[:2] in (b"\xff\xfe", b"\xfe\xff") and data[:4] != b"\xff\xfe\0\0":
        return data.decode("utf-16", "replace")
    if b"\0" in data[:8000]:
        return None
    text = data.decode("utf-8", "replace")
    return text[1:] if text.startswith("\ufeff") else text


def scan_name(path: str) -> list[tuple[int, str, str]]:
    """The hits of a file's name, each pattern once: as it stands, then with its separators read as blanks."""
    seen: dict[str, str] = {}
    for spelled in (path, re.sub(r"[-_./]+", " ", path)):
        for _, name, words in scan_text(spelled):
            seen.setdefault(name, words)
    return [(0, name, words + " (the file's name)") for name, words in seen.items()]


def blobs(top: str, oids: list[str]) -> list[bytes]:
    """The contents of the objects, in order, through one `git cat-file --batch`."""
    p = subprocess.Popen(["git", "-C", top, "cat-file", "--batch"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                         env=GIT_ENV)
    data, _ = p.communicate("".join(o + "\n" for o in oids).encode())
    if p.returncode != 0:
        raise RuntimeError("git cat-file --batch failed")
    out, pos = [], 0
    for oid in oids:
        nl = data.index(b"\n", pos)
        head = data[pos:nl].split()
        if len(head) != 3 or head[1] != b"blob":
            raise RuntimeError(f"git cat-file: {oid} is not a blob")
        size = int(head[2])
        out.append(data[nl + 1:nl + 1 + size])
        pos = nl + 1 + size + 1
    return out


def top_dir(path: str) -> str:
    return path.split("/", 1)[0] if "/" in path else "(root)"


def main() -> int:
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except AttributeError:  # pragma: no cover - a stream that cannot be reconfigured
        pass
    ap = argparse.ArgumentParser(prog=PROG, description="No tracked file cites a review round, a pass number or a "
                                 "role of the development process, nor the older numbering of its plans and lists or "
                                 "a document of the development superproject (see the docstring).")
    ap.add_argument("--root", help="a directory of the repository to read (default: the repository of this script)")
    ap.add_argument("--rev", help="read this revision's tree instead of the working tree")
    ap.add_argument("--census", action="store_true", help="print the count per top-level directory and per pattern, "
                    "exit 0")
    ap.add_argument("--min-files", type=int, help=f"the floor of text files read (default {DEFAULT_MIN_FILES} for "
                    "the repository of this script, 1 for --root)")
    try:
        a = ap.parse_args()
    except SystemExit as e:
        return 2 if e.code else 0

    wrong = liveness()
    if wrong:
        for w in wrong:
            print(f"::error::{PROG}: NOT LIVE: {w}", file=sys.stderr)
        return 2

    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    floor = a.min_files if a.min_files is not None else (1 if a.root else DEFAULT_MIN_FILES)
    if floor < 1:
        print(f"usage error: --min-files must be at least 1 (zero files read is never a pass): {floor}",
              file=sys.stderr)
        return 2
    try:
        top = git(a.root or here, "rev-parse", "--show-toplevel").decode().strip()
        entries = listing(top, a.rev)
        added = [] if a.rev else not_added(top)
    except (RuntimeError, OSError) as e:
        print(f"::error::{PROG}: {e}", file=sys.stderr)
        return 2

    entries = [e for e in entries if e[0] not in ("120000", "160000")]  # links and submodules are not text here
    tracked = len(entries)
    entries += [("", "", p) for p in added if not os.path.islink(os.path.join(top, p))]
    try:
        if a.rev is None:
            contents: list[bytes | None] = []
            for _, _, path in entries:
                try:
                    with open(os.path.join(top, path), "rb") as fh:
                        contents.append(fh.read())
                except FileNotFoundError:
                    contents.append(None)  # deleted in the working tree, not yet in the index
        else:
            contents = list(blobs(top, [oid for _, oid, _ in entries]))
    except (RuntimeError, OSError, ValueError) as e:
        print(f"::error::{PROG}: {e}", file=sys.stderr)
        return 2

    read = binary = absent = lines = new = 0
    hits: list[tuple[str, int, str, str]] = []
    per_dir: dict[str, int] = {}
    for k, ((_, _, path), data) in enumerate(zip(entries, contents)):
        if data is None:
            absent += 1
            continue
        text = text_of(data)
        found = scan_name(path)
        if text is None:
            binary += 1
        else:
            if k < tracked:
                read += 1
            else:
                new += 1
            lines += text.count("\n") + (0 if text.endswith("\n") or not text else 1)
            found += scan_text(text)
        if text is not None or found:
            per_dir.setdefault(top_dir(path), 0)
        for line_no, name, words in found:
            hits.append((path, line_no, name, words))
            per_dir[top_dir(path)] += 1

    where = f"{a.rev}'s tree" if a.rev else "the working tree"
    if read < floor:
        print(f"::error::{PROG}: VACUOUS: {read} text file(s) read in {where} of {top} ({binary} binary, {absent} "
              f"absent), floor {floor}. The root is wrong or the listing collapsed; a pass here proves nothing.",
              file=sys.stderr)
        return 2

    summary = (f"{len(hits)} hit(s) in {len({h[0] for h in hits})} file(s); {read} text files ({lines} lines) read in "
               f"{where}, {binary} binary skipped" + (f", {absent} absent" if absent else "") +
               (f", and {new} not yet added" if new else ""))
    if a.census:
        print(f"census of {os.path.basename(top)} ({where}): {summary}")
        print("  per top-level directory:")
        for d in sorted(per_dir):
            print(f"    {d:24s} {per_dir[d]}")
        print("  per pattern:")
        for name in PATTERN_NAMES:
            print(f"    {name:24s} {sum(1 for h in hits if h[2] == name)}")
        cells: dict[tuple[str, str], int] = {}
        for path, _, name, _ in hits:
            cells[(top_dir(path), name)] = cells.get((top_dir(path), name), 0) + 1
        if cells:
            print("  per directory and pattern:")
            for (d, name), n in sorted(cells.items()):
                print(f"    {d:24s} {name:16s} {n}")
        return 0

    if hits:
        for path, line_no, _, words in hits:
            print(f"{path}:{line_no}: {words}")
        print(f"\n{summary}. No file of this repository may cite a review round, a pass number or a role of the "
              f"development process, nor the older numbering of its plans and lists or a document of the development "
              f"superproject: say what the code does and why, never who said it, in which round or where else it is "
              f"written (see {PROG}).")
        return 1
    print(f"OK -- {summary}; every pattern proven live first.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
