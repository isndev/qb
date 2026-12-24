#!/usr/bin/env python3
"""check-process-words-selftest.py -- NEGATIVE CONTROLS for check-process-words.py.

A guard that has never been seen to refuse anything is indistinguishable from no guard, and one whose target count is
zero is the easiest kind to break unseen: a pattern that stopped matching reads exactly like a clean tree. Every case
below builds a scratch git repository, plants ONE thing, runs the real guard over it the way CI runs it (a child
process, `--root`), and requires its verdict:

  * each pattern, each of its forms, planted alone -- the hit, at the line it was planted on, under that pattern's
    name in the census, and nothing else;
  * every word of every list the patterns are made of -- the ordinals, the numbers, the machines, what follows a lot,
    what stands before a spec --, spelled here and never read from the guard: a line a word in one file, and each line's
    hit in its own words, so that a word dropped from a list is seen even where a shorter one inside it still matches;
  * a phrase split across a comment's line break -- one hit, on the line where it starts --, behind each marker that
    opens a continuation line;
  * each near-miss -- code review, pass by value, the loop's own passes, a round trip, role as an HTTP or a database
    word, and the innocent uses the corpus holds -- planted alone and NOT caught;
  * the vacuous runs refused (exit 2): an empty repository, a tree under its floor, a binary file alone, a floor of
    zero; and git's own refusals, in its words: a directory it does not know, a revision there is not, a blob its store
    lost, one it cannot read;
  * a tracked file the working tree no longer holds: counted, and each file behind it read under its own name; the count
    of the lines read;
  * a hit in a file's name, in a file not yet added, in a text of 16-bit units; a file git ignores left alone;
  * a run from a hook, where git exports GIT_DIR: the guard reads the directory asked for, and this control leaves the
    caller's repository as it was;
  * a CRLF file read exactly as its LF twin, a binary file skipped, a path printed with `/` on every platform, a
    revision's tree read with nothing checked out;
  * a NUL in a file's first 8000 bytes making it binary and one past them leaving it a text whose plant is read; a
    link and a submodule, as the index and a revision's tree hold them, never read as files;
  * the guard's own files -- its patterns, its docstring, this control and the workflow that runs both -- read clean;
  * a guard whose pattern no longer reads its own example, each of the thirteen, or reads a near-miss, refused before
    it reads a file;
  * the ban as a ban: English sentences that use the words are hits like the others; an exception written in the guard
    lets its words pass in its file, and is refused where it excepts nothing;
  * the floor of the guard's own run, asked for with no option, over a tree of a few files.

What no case can tell, the guard's answer being the same without it: the marker `*` not read before a `/` (the `/` left
behind it begins no pattern's word, as the `*/` does not), and the two bounds that keep a phrase to its line, moved by
one onto the blank that joins two lines (no phrase begins or ends with a blank).

Each plant is assembled from pieces at run time, so this file holds none of the phrases it plants (the self case
proves it), and each is asserted LANDED -- the file holds it, git tracks it -- before the guard is allowed an opinion.

USAGE
-----
    ./scripts/check-process-words-selftest.py                 # the guard beside this file
    ./scripts/check-process-words-selftest.py --guard PATH    # another copy of it (a mutant, to see this fail)

Exit status: 0 every case came out as required, 1 one did not (MISSED), 2 the control could not run, 3 it, or a guard
it started, did not end.
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile

from bounded import bounded, child

HERE = os.path.dirname(os.path.abspath(__file__))
PROG = os.path.basename(__file__)
GUARD_NAME = "check-process-words.py"
WORKFLOW = os.path.join(os.path.dirname(HERE), ".github", "workflows", "format-check.yml")

# (pattern, the line to plant, the words the guard must print). Pieces joined at run time: see the docstring.
PLANTS = [
    ("review-number", "// a mechanical fix (Huly QB-1, " + "review" + " 8)", "review" + " 8"),
    ("review-number", "/// " + "Review" + " 13, m4: the table of passes", "Review" + " 13"),
    ("review-number", "# found there (" + "reviews" + " 6 and 7)", "reviews" + " 6"),
    ("review-number", "// read as apt reads it (" + "review" + " 64-B i4 a)", "review" + " 64-B"),
    ("review-number", "// the told failure (" + "review" + " X-" + "AB-C, m2)", "review" + " X-" + "AB-C"),
    ("review-number", "// QB-1, " + "REVIEW" + " 13 (m2): A START AFTER A CLOSE", "REVIEW" + " 13"),
    ("review-number", "/// the three close it (" + "X-" + "SEAMS-I, d5).", "X-" + "SEAMS-I"),
    ("review-number", "  " + "XH" + "-A, F1: the alert", "XH" + "-A"),
    ("review-number", "// a clean end (the addendum to " + "review" + " K).", "review" + " K"),
    ("review-number", "// red before " + "review" + " #12", "review" + " #12"),
    ("review-number", "// red before " + "review" + " no. 12", "review" + " no. 12"),
    ("review-number", "// red before " + "review" + "-12", "review" + "-12"),
    ("review-number", "// found in " + "review" + " R12", "review" + " R12"),
    ("review-number", "// see the " + "review" + " (12th)", "review" + " (12th"),
    ("review-number", "// " + "R12" + "-m3: the case that failed", "R12" + "-m3"),
    ("review-ordinal", "// " + "the " + "12th" + " review said so", "12th" + " review"),
    ("review-ordinal", "// the " + "1st independent" + " review", "1st independent" + " review"),
    ("review-ordinal", "A " + "second" + " review found the docs promising more.", "second" + " review"),
    ("review-ordinal", "// the " + "twenty-first independent" + " review", "twenty-first independent" + " review"),
    ("review-ordinal", "// (the " + "fourth focused" + " review's finding)", "fourth focused" + " review"),
    ("round-number", "// red on " + "round" + " 10, on Linux", "round" + " 10"),
    ("round-number", "* (Huly QB-1, " + "rounds" + " 12 to 15)", "rounds" + " 12"),
    ("round-number", "// on the tree before " + "round" + " 9b: a record", "round" + " 9b"),
    ("round-number", "/// " + "Round" + " 11 made them one datagram", "Round" + " 11"),
    ("round-number", "// since " + "round" + " 3 the free operator", "round" + " 3"),
    ("round-number", "// ---- " + "ROUND" + " 12: THE BUILDER", "ROUND" + " 12"),
    ("round-number", "// red on " + "round" + " #4", "round" + " #4"),
    ("round-number", "// red since " + "round" + "-10", "round" + "-10"),
    ("round-number", "// asked for in " + "round" + " five", "round" + " five"),
    ("pass-ordinal", "where the " + "twelfth" + " pass's record took 200", "twelfth" + " pass's"),
    ("pass-ordinal", "// the " + "seventh" + "-pass decision", "seventh" + "-pass"),
    ("pass-ordinal", "// The " + "Fourth" + " pass dropped each such send", "Fourth" + " pass"),
    ("pilot", "// as documented (the " + "pilot" + "'s decision 3).", "the " + "pilot"),
    ("pilot", "// ---- " + "pilot" + "'s decision 6: a debug build", "pilot" + "'s"),
    ("pilot", "// re-run by " + "the" + " pilot on the commit itself", "the" + " pilot"),
    ("pilot", "// " + "THE" + " PILOT" + "'S DECISION 2", "THE" + " PILOT"),
    ("pilot", "// asked by " + "the" + " pilots", "the" + " pilots"),
    ("pilot", "// a limit " + "the" + " `pilot` decided", "the" + " `pilot"),
    ("reviewer", "// where the " + "reviewer" + "'s witness asserted the contrary", "reviewer" + "'s"),
    ("reviewer", "// d6: measured " + "by the" + " reviewer, each told reason 0", "by the" + " reviewer"),
    ("implementer", "// the case " + "the" + " implementer added", "the" + " implementer"),
    ("implementer", "// an " + "implementer" + "'s own reading", "implementer" + "'s"),
    ("machine", "// value told, for " + "the" + " Windows machine to read.", "the" + " Windows machine"),
    ("machine", "// measured again on " + "the" + " other machine", "the" + " other machine"),
    ("machine", "on " + "the" + " Mac where the ticket was found", "the" + " Mac"),
    # Each word in another case, in markup, in curly quotes.
    ("review-number", "// " + "REVIEW" + " NO. 7", "REVIEW" + " NO. 7"),
    ("review-number", "// " + "REVIEW" + " (12TH)", "REVIEW" + " (12TH"),
    ("review-number", "// see _" + "review" + " 12_", "review" + " 12"),
    ("review-ordinal", "// THE " + "12TH" + " REVIEW", "12TH" + " REVIEW"),
    ("round-number", "// red on " + "round" + " 9B", "round" + " 9B"),
    ("round-number", "// red on " + "round" + " 03", "round" + " 03"),
    ("pilot", "// The \u201c" + "pilot" + "\u201d decided", "The \u201c" + "pilot"),
    ("pilot", "// the _" + "pilot" + "_ decided", "the _" + "pilot"),
    ("reviewer", "// told by the *" + "reviewer" + "*", "by the *" + "reviewer"),
    ("reviewer", "// the reviewer" + "\u2019s witness", "reviewer" + "\u2019s"),
    ("implementer", "// told to " + "THE" + " IMPLEMENTER", "THE" + " IMPLEMENTER"),
    ("machine", "ON " + "THE" + " Mac", "THE" + " Mac"),
    ("suite-spec", "// The " + "spec calls" + " for", "The " + "spec calls" + " for"),
    ("superproject-doc", "see dev" + "\\analysis\\secret.md", "dev" + "\\analysis\\secret.md"),
    # English that uses the words: banned as words, whatever they mean (the guard's head says so).
    ("pass-ordinal", "This is the " + "fourth" + " pass of the event loop.", "fourth" + " pass"),
    ("review-number", "Please " + "review" + " 4 changed files.", "review" + " 4"),
    ("reviewer", "Approved " + "by the" + " reviewer of this pull request.", "by the" + " reviewer"),
    ("machine", "The" + " Mac build needs Xcode.", "The" + " Mac"),
    # The older numbering, each form as the tree wrote it before it was removed.
    ("plan-finding", "// deadline. " + "Finding" + " 2.B.5", "Finding" + " 2.B.5"),
    ("plan-finding", "// post-fix contract (" + "Finding" + " 2.C.14).", "Finding" + " 2.C.14"),
    ("plan-finding", "// qb's notes, " + "finding" + " 2.7 for background.", "finding" + " 2.7"),
    ("plan-finding", "// the same guard (" + "finding" + " #12)", "finding" + " #12"),
    ("plan-finding", " * **Intrusive bookkeeping (" + "QB_IO" + "_PLAN 2.20):** every registered event",
     "QB_IO" + "_PLAN"),
    ("defect-list", "// its _system_error finalized at error: (" + "io" + "-defect-3: a graceful close",
     "io" + "-defect-3"),
    ("work-unit", "// registrations of every actor (single-stepped, Huly QB-970 " + "perf" + " lot).",
     "perf" + " lot"),
    ("work-unit", "// Red " + "before" + " the lot: the source kept the length reported", "before" + " the lot"),
    ("work-unit", "// the hazard the texts name, not " + "this" + " lot's to change in code", "this" + " lot's"),
    ("work-unit", " * the spellings every text " + "of" + " the lot gives, did not compile", "of" + " the lot"),
    ("work-unit", "// a case " + "outside" + " this lot", "outside" + " this lot"),
    ("work-unit", '    "re-measure, and the ' + "composition" + ' of lots re-measures on its own tree")',
     "composition" + " of lots"),
    ("work-unit", "// " + "lot" + " 5 measured it", "lot" + " 5"),
    ("work-unit", "// " + "the" + " lot's own measure", "the" + " lot's own"),
    ("work-unit", "// as the " + "brief" + "'s fourth point asks", "brief" + "'s"),
    ("suite-spec", " * CRITICAL invariant (per the " + "restructure" + " spec): NO fixed ports anywhere",
     "restructure" + " spec"),
    ("suite-spec", " * Per the " + "test-suite" + " spec" + " §7 the harness ships the certificate",
     "test-suite" + " spec"),
    ("suite-spec", " * Split out of system/test-cpu.cpp (" + "spec" + " §2): the CPU cases live here",
     "spec" + " §"),
    ("suite-spec", "// " + "Spec" + " addition: an unset endpoint has no address", "Spec" + " addition"),
    ("suite-spec", " * @brief " + "Spec" + " strengthening: a null pointer never calls its deleter",
     "Spec" + " strengthening"),
    ("suite-spec", " * pipe/json unit " + "per" + " the spec.", "per" + " the spec"),
    ("suite-spec", " *        counter assertions are " + "the" + " spec's \"written-byte\" check",
     "the" + " spec's"),
    ("suite-spec", " * plain pipes; " + "the" + " spec calls for a probe", "the" + " spec calls for"),
    ("suite-spec", " * collision-free under ctest -j (see the " + "dossi" + "er's notes)", "dossi" + "er"),
    ("suite-spec", "// the notes of " + "qbio" + "-c15 say so", "qbio" + "-c15"),
    ("superproject-doc", "# convention args (see " + "dev/" + "tests-audit/_CONVENTIONS.md §4). They are parsed",
     "dev/" + "tests-audit/_CONVENTIONS.md"),
    ("superproject-doc", " * Hardening over the original (see " + "dev/" + "tests-audit/qb-core/qbcore-c10.md):",
     "dev/" + "tests-audit/qb-core/qbcore-c10.md"),
    ("superproject-doc", "// see " + "dev/" + "analysis/TEMPLATE-LINKAGE-AUDIT-3.0.md §3.2 for the census",
     "dev/" + "analysis/TEMPLATE-LINKAGE-AUDIT-3.0.md"),
]
PATTERNS = sorted({p for p, _, _ in PLANTS})

# Every word of the lists the patterns are made of, spelled here and never read from the guard: (pattern, what stands
# before the hit, the hit). The words of the hit are compared: `seventh` alone would still be hit in `twenty-seventh`.
_UNITS = "first second third fourth fifth sixth seventh eighth ninth".split()
_ORDINALS = (_UNITS + ("tenth eleventh twelfth thirteenth fourteenth fifteenth sixteenth seventeenth eighteenth "
                       "nineteenth twentieth thirtieth").split() + [f"{t}-{u}" for t in ("twenty", "thirty")
                                                                    for u in _UNITS])
_LOTS = "own mutant mutants measure measures base tree change changes commit commits".split()
EVERY_WORD = (
    [("review-ordinal", "the ", w + " " + "review") for w in _ORDINALS + ["31st", "22nd", "23rd", "12th"]]
    + [("review-ordinal", "the ", "fourth " + w + " " + "reviews") for w in ("independent", "focused")]
    + [("review-number", "", "review" + " (" + w) for w in ("1st", "2nd", "3rd", "12th")]
    + [("pass-ordinal", "the ", w + " " + "pass") for w in _ORDINALS if w not in ("first", "second", "third",
                                                                                  "sixteenth")]
    + [("pass-ordinal", "the ", "fourth " + "passes")]
    + [("round-number", "", "round " + w) for w in "three four five six seven eight nine ten eleven twelve".split()]
    + [("reviewer", "told ", "by " + w + " reviewer") for w in ("the", "a")]
    + [("machine", "on ", "the " + w + " machine") for w in ("other", "Windows", "Linux", "macOS", "WSL")]
    + [("work-unit", "red ", w + " " + t + " lot") for w in ("before", "outside", "of") for t in ("the", "this")]
    + [("work-unit", "", "the " + "lot's " + w) for w in _LOTS]
    + [("suite-spec", "", w + " " + "spec") for w in ("restructure", "Restructure", "suite", "Suite", "test-suite",
                                                      "Test-suite")]
    + [("suite-spec", "", "spec " + w) for w in ("addition", "additions", "strengthening", "strengthenings")]
    + [("suite-spec", "", "qb" + w + "-c15") for w in ("io", "core")]
    + [("superproject-doc", "see ", "dev/" + w + "/a.md") for w in ("analysis", "tests-audit")])
# Each marker that opens a continuation line: a phrase crosses the line end behind every one of them.
LEADERS = ("//", "///", "//!", "///!", "/*", "/**", "/*!", "*", "**", "#", "##", "--", ";", ";;", ">", ">>", "%", "%%",
           "")
# The first plant of a pattern, for the cases below that need one hit of a known pattern.
FIRST = {p: next(x for x in PLANTS if x[0] == p) for p in PATTERNS}

# A phrase wrapped by a comment's line break: the hit is on the first line, once.
SPLITS = [
    ("pilot", "// this case's question (P4 of the\n// " + "pilot" + "'s reading); since then", "the " + "pilot"),
    ("review-number", " * left where it was (qb Huly QB-1, " + "review" + "\n * 48 m1).", "review" + " 48"),
    ("pass-ordinal", "    // the " + "thirteenth" + "\n    // pass read it for every transport",
     "thirteenth" + " pass"),
    ("reviewer", "# measured by the\n# " + "reviewer" + ", each told reason 0", "by the" + " reviewer"),
    ("plan-finding", " * its result then dropped naturally -- " + "Finding" + "\n * 2.B.4 -- once the race is lost",
     "Finding" + " 2.B.4"),
    ("suite-spec", " * Split from system/test-buffered-io.cpp (" + "spec" + "\n * §2): the session lifecycle",
     "spec" + " §"),
    ("work-unit", "    # it re-measures, and the " + "composition" + "\n    # of lots re-measures on its own tree",
     "composition" + " of lots"),
]

# Not targets: near-misses of each pattern, then the innocent uses the corpus holds. Literal on purpose -- they must not
# trip the guard, here as anywhere.
NEAR_MISSES = [
    "// **the** `MAC`, _third_ **pass**, a __reviewer__, round *3.14*",
    "// sent for code review before it lands",
    "// a peer review of the protocol",
    "// one review (2 files), a preview-12 build, no review at all",
    "// So round 2 below; rounds of three requests, a round-2 key",
    "// pass by value, never by reference",
    "// the first pass of the loop flushes it",
    "// a second pass over the buffer; the third pass of the loop reads what the second left",
    "// a two-pass scan of the headers",
    "// the bytes pass through untouched",
    "// the build passes the test suite",
    "// the Authorization header carries the role of the user",
    "-- SET ROLE reporting; a PostgreSQL role owns the schema",
    "// So round 1 below is what actually flushes it; only round 2 present fails it",
    "// a round trip of 40 ms",
    "// round 3.14 down to 3, and round 10.5 up",
    "#define MALLOC_ROUND 4096 /* must be a power of two */",
    "// kept in s_review 12 and preview_ 12",
    "// construction and onInit() are pass 0; pass 2: the batch",
    "// past the sixteenth pass, where it abandons what those passes left",
    "// so that the compiler is the reviewer",
    "## Anything a reviewer should know",
    '{"istio-pilot", "15011"},',
    "// istio-pilot's port, an autopilot's heading",
    "// a code-reviewer's bot, a prereviewer's page",
    "// a re-implementer's choice, a coimplementer's",
    "- **Shipping a native binary to other machines.** It can fault.",
    "// tuned for the machine that built it; a state machine; the M4 Pro",
    "An independent review then found it; nine rounds of independent review, the last clean.",
    "// the review of the six entries below",
    "// a reviewer can act on it -- it compiles",
    "// the MAC of the record is checked before anything reads it",
    "// X-Forwarded-For and X-Request-Id are read, and X-API-KEY",
    "// each finding the peer's consumer index, finding it, finding nothing",
    "# a finding, the record the finding names; class Finding:",
    "# `set -e` cannot see defect 2 -- no command failed; defect 2 is back",
    "/* sleep a lot longer when we can reliably detect timejumps */",
    "// a lot of extra syscalls and lots of weird code",
    "// it runs a lot 2 times out of 3; an UPDATE takes the lot's row lock; in brief, nothing",
    "    module = importlib.util.module_from_spec(spec)",
    "That region holds the blockquote the spec requires; the spec gives that title its meaning",
    "// Returns 0 (\"any interface\") when the spec is empty or cannot be resolved.",
    "// [temp.spec.general]/2 and [expr.await]/5.1",
    "// RFC 9000 §8.1, MQTT 5.0 §1.5.5, docs/TUNING.md §21.8, the page's own (§1, §2)",
    "# run by dev/agent/verify.sh and refused by dev/githooks/pre-push",
    "// unix:///tmp/qb-dev/socket/service.sock; the dev/docs-overhaul/ tree moved",
]


class Runner:
    def __init__(self, guard: str, work: str) -> None:
        self.guard = guard
        self.work = work
        self.hooks = os.path.join(work, "no-hooks")
        os.makedirs(self.hooks)
        # Without the variables git exports to a hook: GIT_DIR sent every plant below into the caller's repository.
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        self.env.update(GIT_CEILING_DIRECTORIES=work, PYTHONIOENCODING="utf-8",
                        PYTHONPATH=os.path.dirname(guard))  # a mutated guard finds what it imports
        self.n = 0
        self.caught = self.confirmed = 0
        self.missed: list[str] = []

    def git(self, repo: str, *args: str) -> None:
        child(["git", "-C", repo, "-c", "core.autocrlf=false", "-c", "core.safecrlf=false",
                        "-c", "core.hooksPath=" + self.hooks, "-c", "user.name=selftest",
                        "-c", "user.email=selftest@invalid", "-c", "commit.gpgsign=false", *args],
                       check=True, capture_output=True, env=self.env)

    def repo(self, files: dict[str, bytes], git: bool = True) -> str:
        """A scratch repository holding `files`, every one asserted landed and tracked."""
        self.n += 1
        root = os.path.join(self.work, f"case-{self.n:03d}")
        os.makedirs(root)
        if git:
            child(["git", "-c", "init.defaultBranch=main", "init", "-q", root], check=True,
                           capture_output=True, env=self.env)
        for rel, data in files.items():
            path = os.path.join(root, *rel.split("/"))
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "wb") as fh:
                fh.write(data)
            with open(path, "rb") as fh:
                if fh.read() != data:
                    raise RuntimeError(f"the plant did not land: {rel}")
        if git and files:
            self.git(root, "add", "--", *files)
            listed = child(["git", "-C", root, "ls-files", "-z"], capture_output=True, check=True,
                                    env=self.env).stdout.decode().split("\0")
            if sorted(f for f in listed if f) != sorted(files):
                raise RuntimeError(f"git does not track the plants: {listed}")
        return root

    def run(self, *args: str) -> tuple[int, str]:
        r = child([sys.executable, self.guard, *args], capture_output=True, env=self.env)
        out = (r.stdout + r.stderr).decode("utf-8", "replace").replace("\r\n", "\n")
        return r.returncode, out

    def verdict(self, ok: bool, polarity: str, label: str, why: str = "") -> None:
        if ok:
            print(f"  {polarity:9s} {label}")
            if polarity == "CAUGHT":
                self.caught += 1
            else:
                self.confirmed += 1
        else:
            print(f"  MISSED    {label}: {why}")
            self.missed.append(label)


def hit_lines(out: str) -> list[str]:
    return [ln for ln in out.split("\n") if ln and not ln.startswith((" ", "::", "OK ", "census ")) and ": " in ln
            and ln.split(": ", 1)[0].rsplit(":", 1)[-1].isdigit()]


def census(out: str) -> dict[str, int]:
    """The per-pattern block of a census."""
    counts, inside = {}, False
    for ln in out.split("\n"):
        if ln.strip() == "per pattern:":
            inside = True
            continue
        if inside:
            if not ln.startswith("    "):
                break
            name, n = ln.split()
            counts[name] = int(n)
    return counts


def emphasis(r: Runner) -> None:
    """Each word alone, then all of them. The diagnostic still starts on the first line of the phrase."""
    for banned, phrases in (
            (True, [("the", "pilot"), ("by", "the", "reviewer"), ("the", "implementer"), ("fourth", "pass"),
                    ("review", "12"), ("review", "#12"), ("review", "(12th)"), ("round", "three"), ("the", "Mac"),
                    ("the", "other", "machine"), ("first", "focused", "review"), ("finding", "2.B.5"),
                    ("perf", "lot"), ("per", "the", "spec"), ("the", "spec", "calls", "for")]),
            (False, [("the", "MAC"), ("a", "reviewer"), ("third", "pass"), ("round", "3.14"),
                     ("s_review", "12"), ("a", "lot", "2")])):
        lines = []
        for words in phrases:
            for mark in ("*", "**", "_", "__", "`"):
                for pos in range(len(words) + 1):
                    lines.append(" ".join(mark + w + mark if i == pos or pos == len(words) else w
                                          for i, w in enumerate(words)))
        rc, out = r.run("--root", r.repo({"words.md": ("\n\n".join(lines) + "\n").encode()}))
        got = [int(hit.split(":")[1]) for hit in hit_lines(out)]
        want = list(range(1, 2 * len(lines), 2)) if banned else []
        missed = [lines[n // 2] for n in sorted(set(want) ^ set(got))]
        r.verdict(rc == int(banned) and got == want, "CAUGHT" if banned else "CONFIRMED",
                  f"{len(lines)} phrases with emphasis", f"exit {rc}, {len(got)} hits, differences {missed[:8]}")
    rc, out = r.run("--root", r.repo({"split.md": b"// **by** _the_\n// `reviewer`\n"}))
    r.verdict(rc == 1 and hit_lines(out) == ["split.md:1: by** _the_ `reviewer"], "CAUGHT",
              "mixed emphasis over a comment break, in the original spelling", f"exit {rc}, hits {hit_lines(out)}")


def main() -> int:
    ap = argparse.ArgumentParser(prog=PROG)
    ap.add_argument("--guard", default=os.path.join(HERE, GUARD_NAME), help="the guard to control (default: beside "
                    "this file)")
    a = ap.parse_args()
    guard = os.path.abspath(a.guard)
    if not os.path.isfile(guard) or shutil.which("git") is None:
        print(f"::error::{PROG}: cannot run: guard {guard} {'found' if os.path.isfile(guard) else 'missing'}, git "
              f"{'found' if shutil.which('git') else 'missing'}", file=sys.stderr)
        return 2
    print(f"{PROG}: controlling {guard}")
    with tempfile.TemporaryDirectory(prefix="process-words-selftest-") as work:
        r = Runner(guard, work)
        emphasis(r)

        print("each pattern, each form, planted alone:")
        for pattern, line, words in PLANTS:
            repo = r.repo({"notes/plant.cpp": ("// a file of the tree\n" + line + "\n").encode()})
            rc, out = r.run("--root", repo)
            got = hit_lines(out)
            want = f"notes/plant.cpp:2: {words}"
            crc, cout = r.run("--root", repo, "--census")
            counts = census(cout)
            ok = rc == 1 and got == [want] and crc == 0 and counts.get(pattern) == 1 and sum(counts.values()) == 1
            r.verdict(ok, "CAUGHT", f"{pattern}: {line.strip()!r}",
                      f"exit {rc}, hits {got}, census exit {crc} {counts}")

        print("a phrase across a line break, one hit on its first line:")
        for pattern, text, words in SPLITS:
            repo = r.repo({"src/split.h": ("// head\n" + text + "\n").encode()})
            rc, out = r.run("--root", repo)
            got = hit_lines(out)
            ok = rc == 1 and got == [f"src/split.h:2: {words}"]
            r.verdict(ok, "CAUGHT", f"{pattern} split: {text.splitlines()[0].strip()!r}", f"exit {rc}, hits {got}")

        print("every word of each list and every continuation line's marker, a line each in one file:")
        # An empty line between two, so that none is read into the next.
        repo = r.repo({"notes/words.md": "".join(at + words + "\n\n" for _, at, words in EVERY_WORD).encode()})
        rc, out = r.run("--root", repo)
        want = [f"notes/words.md:{2 * n + 1}: {words}" for n, (_, _, words) in enumerate(EVERY_WORD)]
        got = hit_lines(out)
        crc, cout = r.run("--root", repo, "--census")
        counts = {p: n for p, n in census(cout).items() if n}
        r.verdict(rc == 1 and got == want and counts == {p: sum(q == p for q, _, _ in EVERY_WORD) for p in counts},
                  "CAUGHT", f"{len(EVERY_WORD)} words, each hit once, in its own words",
                  f"exit {rc}, not hit: {sorted(set(want) - set(got))}, hit: {sorted(set(got) - set(want))}, {counts}")
        text = "".join(f"{m} by the\n  {m} " + "reviewer\n\n" for m in LEADERS)
        rc, out = r.run("--root", r.repo({"notes/leaders.md": text.encode()}))
        got = hit_lines(out)
        want = [f"notes/leaders.md:{3 * n + 1}: " + "by the" + " reviewer" for n in range(len(LEADERS))]
        r.verdict(rc == 1 and got == want, "CAUGHT",
                  f"a phrase across a line end behind each of {len(LEADERS)} markers",
                  f"exit {rc}, not read behind {[m for n, m in enumerate(LEADERS) if want[n] not in got]}")

        print("each near-miss planted alone, never caught:")
        for line in NEAR_MISSES:
            repo = r.repo({"notes/miss.md": ("# a page\n" + line + "\n").encode()})
            rc, out = r.run("--root", repo)
            r.verdict(rc == 0 and not hit_lines(out), "CONFIRMED", f"not a target: {line.strip()!r}",
                      f"exit {rc}, hits {hit_lines(out)}")

        print("the vacuous runs, refused:")
        repo = r.repo({})
        rc, out = r.run("--root", repo)
        r.verdict(rc == 2 and "VACUOUS" in out, "CAUGHT", "an empty repository (zero files read)", f"exit {rc}")
        repo = r.repo({"a.txt": b"one\n", "b.txt": b"two\n"})
        rc, out = r.run("--root", repo, "--min-files", "3")
        r.verdict(rc == 2 and "VACUOUS" in out, "CAUGHT", "two files read under a floor of three", f"exit {rc}")
        rc, out = r.run("--root", repo, "--min-files", "3", "--census")
        r.verdict(rc == 2 and "VACUOUS" in out, "CAUGHT", "the same floor holds a census", f"exit {rc}")
        repo = r.repo({"blob.bin": b"\0\1" + ("the " + "pilot" + "'s decision\n").encode()})
        rc, out = r.run("--root", repo)
        r.verdict(rc == 2 and "VACUOUS" in out, "CAUGHT", "a binary file alone (zero text files read)", f"exit {rc}")
        rc, out = r.run("--root", repo, "--min-files", "0")
        r.verdict(rc == 2 and "at least 1" in out, "CAUGHT", "a floor of zero is a usage error", f"exit {rc}")
        plain = r.repo({"x.txt": b"x\n"}, git=False)
        rc, out = r.run("--root", plain)
        r.verdict(rc == 2 and "git rev-parse --show-toplevel: " in out, "CAUGHT",
                  "a directory git does not know, in git's words", f"exit {rc}, {out.strip()[-160:]!r}")

        print("a revision there is not, a blob the store lost, one it cannot read, a file gone from the working tree:")
        # Text whose object, cut short, still tells its size: git gives up in the middle of it.
        text = "".join(f"line {k * 7919 % 10007}\n" for k in range(4000)).encode()
        repo = r.repo({"a.txt": text, "b.txt": b"clean\n"})
        r.git(repo, "commit", "-q", "-m", "a revision")
        rc, out = r.run("--root", repo, "--rev", "nosuch")
        r.verdict(rc == 2 and "git ls-tree -r -z --full-tree nosuch: " in out, "CAUGHT", "a revision there is not",
                  f"exit {rc}, {out.strip()[-160:]!r}")
        oid = child(["git", "-C", repo, "rev-parse", "HEAD:a.txt"], capture_output=True, check=True,
                             env=r.env).stdout.decode().strip()
        held = os.path.join(repo, ".git", "objects", oid[:2], oid[2:])
        with open(held, "rb") as fh:
            data = fh.read()
        for label, words, rest in (("cannot read", "git cat-file --batch failed", data[:len(data) // 2]),
                                   ("does not hold", f"git cat-file: {oid} is not a blob", None)):
            os.chmod(held, 0o600)
            if rest is None:
                os.remove(held)
            else:
                with open(held, "wb") as fh:
                    fh.write(rest)
            rc, out = r.run("--root", repo, "--rev", "HEAD")
            r.verdict(rc == 2 and words in out and "Traceback" not in out, "CAUGHT",
                      f"a revision's blob the store {label}", f"exit {rc}, {out.strip()[-160:]!r}")
        repo = r.repo({"a.md": b"one\n", "b.md": b"two\ntwo, its line not ended", "c.md": b"",
                       "d.md": (FIRST["pilot"][1] + "\n").encode()})
        rc, out = r.run("--root", repo)
        r.verdict(rc == 1 and "4 text files (4 lines) read" in out and "absent" not in out, "CONFIRMED",
                  "the lines read are counted, the last one ended or not", f"exit {rc}, {out.strip()[-400:]!r}")
        os.remove(os.path.join(repo, "a.md"))
        rc, out = r.run("--root", repo)
        r.verdict(rc == 1 and hit_lines(out) == ["d.md:1: " + FIRST["pilot"][2]] and
                  "3 text files (3 lines) read" in out and ", 1 absent" in out, "CAUGHT",
                  "a file gone from the working tree is counted, and those behind it keep their own text",
                  f"exit {rc}, hits {hit_lines(out)}, {out.strip()[-400:]!r}")

        print("line ends, binary files, paths, revisions:")
        body = ["// head", FIRST["review-number"][1], "// the " + "thirteenth", "// pass read it",
                FIRST["round-number"][1], "// tail"]
        repo = r.repo({"lf/f.cpp": ("\n".join(body) + "\n").encode(),
                       "crlf/f.cpp": ("\r\n".join(body) + "\r\n").encode()})
        rc, out = r.run("--root", repo)
        got = hit_lines(out)
        lf = sorted(h.split("/", 1)[1] for h in got if h.startswith("lf/"))
        crlf = sorted(h.split("/", 1)[1] for h in got if h.startswith("crlf/"))
        r.verdict(rc == 1 and len(lf) == 3 and lf == crlf, "CONFIRMED", "a CRLF file reads exactly as its LF twin",
                  f"exit {rc}, LF {lf}, CRLF {crlf}")
        repo = r.repo({"img.png": b"\x89PNG\0" + ("round" + " 12").encode(), "ok.txt": b"clean\n"})
        rc, out = r.run("--root", repo)
        r.verdict(rc == 0 and "1 binary skipped" in out, "CONFIRMED", "a binary file is skipped and said",
                  f"exit {rc}, {out.strip()[-120:]!r}")
        repo = r.repo({"a/b/c.txt": ("x\n" + FIRST["pilot"][1] + "\n").encode()})
        rc, out = r.run("--root", repo)
        r.verdict(rc == 1 and hit_lines(out) == ["a/b/c.txt:2: " + FIRST["pilot"][2]], "CAUGHT",
                  "a nested path is printed joined with /", f"exit {rc}, hits {hit_lines(out)}")
        repo = r.repo({"t.md": ("x\n" + FIRST["machine"][1] + "\n").encode()})
        r.git(repo, "commit", "-q", "-m", "plant")
        with open(os.path.join(repo, "t.md"), "wb") as fh:
            fh.write(b"x\nclean now\n")
        r.git(repo, "add", "t.md")  # the index holds the clean file too: only the revision's tree holds the plant
        rc_wt, out_wt = r.run("--root", repo)
        rc_rev, out_rev = r.run("--root", repo, "--rev", "HEAD")
        r.verdict(rc_wt == 0 and rc_rev == 1 and hit_lines(out_rev) == ["t.md:2: " + FIRST["machine"][2]], "CAUGHT",
                  "--rev reads the committed plant the working tree no longer holds",
                  f"working tree exit {rc_wt}, --rev exit {rc_rev} {hit_lines(out_rev)}")

        print("a file's name, a file not yet added, a text of 16-bit units:")
        for path, pattern, words in (("notes/" + "review" + "-12.md", "review-number", "review" + "-12"),
                                     ("tests/" + "round" + "_10/a.cpp", "round-number", "round" + " 10"),
                                     ("the" + "-pilot.png", "pilot", "the" + " pilot"),
                                     ("review" + "/12.txt", "review-number", "review" + " 12"),
                                     ("notes_" + "R12" + "-m3.txt", "review-number", "R12" + "-m3"),
                                     ("notes_" + "io-defect" + "-3.txt", "defect-list", "io-defect" + "-3"),
                                     ("notes_" + "qbio" + "-c15.txt", "suite-spec", "qbio" + "-c15"),
                                     ("copy_" + "QB_IO" + "_PLAN.png", "plan-finding", "QB IO" + " PLAN")):
            # The third is a binary: its bytes are not read, its name is.
            repo = r.repo({path: b"\0\1" if path.endswith(".png") else b"clean\n", "ok.txt": b"clean\n"})
            rc, out = r.run("--root", repo)
            r.verdict(rc == 1 and hit_lines(out) == [f"{path}:0: {words} (the file's name)"], "CAUGHT",
                      f"{pattern} in a file's name: {path}", f"exit {rc}, hits {hit_lines(out)}")
        repo = r.repo({"ok.txt": b"clean\n", ".gitignore": b"build/\n"})
        for rel in ("new/case.cpp", "build/out.txt"):
            os.makedirs(os.path.join(repo, os.path.dirname(rel)))
            with open(os.path.join(repo, *rel.split("/")), "wb") as fh:
                fh.write((FIRST["pilot"][1] + "\n").encode())
        rc, out = r.run("--root", repo)
        r.verdict(rc == 1 and hit_lines(out) == ["new/case.cpp:1: " + FIRST["pilot"][2]] and
                  "2 text files" in out and "and 1 not yet added" in out, "CAUGHT",
                  "a file not yet added is read and counted apart, an ignored one is not read",
                  f"exit {rc}, hits {hit_lines(out)}, {out.strip()[-300:]!r}")
        rc, out = r.run("--root", repo, "--min-files", "3")
        r.verdict(rc == 2 and "VACUOUS" in out, "CAUGHT", "no floor counts a file not yet added", f"exit {rc}")
        for label, encoded in (("little-endian", b"\xff\xfe" + ("x\n" + FIRST["pilot"][1] + "\n").encode("utf-16-le")),
                               ("big-endian", b"\xfe\xff" + ("x\n" + FIRST["pilot"][1] + "\n").encode("utf-16-be"))):
            repo = r.repo({"wide.txt": encoded})
            rc, out = r.run("--root", repo)
            r.verdict(rc == 1 and hit_lines(out) == ["wide.txt:2: " + FIRST["pilot"][2]], "CAUGHT",
                      f"a text of 16-bit units, {label}, with its byte-order mark", f"exit {rc}, hits {hit_lines(out)}")

        print("from a hook, where git exports the repository it works on:")
        caller = r.repo({"caller.txt": b"clean\n"})
        asked = r.repo({"t.md": (FIRST["pilot"][1] + "\n").encode()})
        index = os.path.join(caller, ".git", "index")
        with open(index, "rb") as fh:
            before = fh.read()
        hook = {"GIT_DIR": os.path.join(caller, ".git"), "GIT_INDEX_FILE": index, "GIT_WORK_TREE": caller,
                "GIT_OBJECT_DIRECTORY": os.path.join(caller, ".git", "objects")}
        res = child([sys.executable, guard, "--root", asked], capture_output=True, env=dict(r.env, **hook))
        out = (res.stdout + res.stderr).decode("utf-8", "replace").replace("\r\n", "\n")
        r.verdict(res.returncode == 1 and hit_lines(out) == ["t.md:1: " + FIRST["pilot"][2]], "CAUGHT",
                  "the guard reads the directory asked for, not the repository exported",
                  f"exit {res.returncode}, {out.strip()[-200:]!r}")
        saved = dict(os.environ)
        os.environ.update(hook)
        try:
            inner = Runner(guard, os.path.join(work, "inner"))
            wrong = ""
            inner.repo({"notes/plant.cpp": b"a plant\n"})
        except (RuntimeError, subprocess.CalledProcessError) as e:
            wrong = str(e)
        finally:
            os.environ.clear()
            os.environ.update(saved)
        with open(index, "rb") as fh:
            same = fh.read() == before
        r.verdict(same and not wrong, "CONFIRMED", "this control's plants leave the exported repository as it was",
                  f"its index {'unchanged' if same else 'CHANGED'}, {wrong or 'no error'}")

        print("a NUL makes a file binary in its first 8000 bytes, and no further:")
        head = ("x\n" + FIRST["round-number"][1] + "\n").encode()
        for label, at, binary in (("the last byte the test reads", 7999, True), ("the first it does not", 8000, False)):
            data = head + b"y" * (at - len(head)) + b"\0 tail\n"
            if data.index(b"\0") != at:
                raise RuntimeError(f"the NUL did not land at byte {at}")
            repo = r.repo({"padded.txt": data, "ok.txt": b"clean\n"})
            rc, out = r.run("--root", repo)
            if binary:
                ok = rc == 0 and not hit_lines(out) and "1 text files" in out and "1 binary skipped" in out
            else:
                ok = (rc == 1 and hit_lines(out) == ["padded.txt:2: " + FIRST["round-number"][2]]
                      and "2 text files" in out and "0 binary skipped" in out)
            what = "binary, skipped" if binary else "a text, its plant read"
            r.verdict(ok, "CONFIRMED" if binary else "CAUGHT", f"a NUL at offset {at}, {label}: the file is {what}",
                      f"exit {rc}, hits {hit_lines(out)}, {out.strip()[-100:]!r}")

        print("a link and a submodule are no text of the tree, in the index or in a revision:")
        plant = (FIRST["pilot"][1] + "\n").encode()
        # A link as git holds one -- mode 120000, its blob the path it names -- with a plant for that path, and at its
        # place in the working tree a link to a file that holds the plant too: read as a file, either way is a hit.
        repo = r.repo({"ok.txt": b"clean\n"})
        oid = child(["git", "-C", repo, "hash-object", "-w", "--stdin"], input=plant, capture_output=True,
                             check=True, env=r.env).stdout.decode().strip()
        r.git(repo, "update-index", "--add", "--cacheinfo", f"120000,{oid},link.txt")
        outside = os.path.join(work, "link-target.txt")
        with open(outside, "wb") as fh:
            fh.write(plant)
        os.symlink(outside, os.path.join(repo, "link.txt"))
        r.git(repo, "commit", "-q", "-m", "a link")
        modes = child(["git", "-C", repo, "ls-files", "-s"], capture_output=True, check=True,
                               env=r.env).stdout.decode()
        if "120000 " + oid not in modes:
            raise RuntimeError(f"the link did not land: {modes!r}")
        rc, out = r.run("--root", repo)
        r.verdict(rc == 0 and "1 text files" in out and not hit_lines(out), "CONFIRMED",
                  "a link is not read through, in the working tree", f"exit {rc}, {out.strip()[-120:]!r}")
        rc, out = r.run("--root", repo, "--rev", "HEAD")
        r.verdict(rc == 0 and "1 text files" in out and not hit_lines(out), "CONFIRMED",
                  "a link's blob, the path it names, is not read in a revision", f"exit {rc}, {out.strip()[-120:]!r}")
        # The index's record of a file is not the file: a link replaced by a text is read, a text replaced by a link not.
        for label, name, there, ok in (("a link of the index replaced by a text is read", "link.txt", None, False),
                                       ("a text of the index replaced by a link is not", "ok.txt", "plant", True)):
            repo = r.repo({"ok.txt": b"clean\n", "more.txt": b"clean\n"})
            os.symlink("more.txt", os.path.join(repo, "link.txt"))
            r.git(repo, "add", "link.txt")
            at = os.path.join(repo, name)
            os.remove(at)
            if there:
                outside = os.path.join(work, f"{r.n}-plant.txt")
                with open(outside, "wb") as fh:
                    fh.write(plant)
                os.symlink(outside, at)
            else:
                with open(at, "wb") as fh:
                    fh.write(plant)
            rc, out = r.run("--root", repo)
            want = [] if ok else [f"{name}:1: " + FIRST["pilot"][2]]
            r.verdict(rc == (0 if ok else 1) and hit_lines(out) == want, "CONFIRMED" if ok else "CAUGHT", label,
                      f"exit {rc}, hits {hit_lines(out)}")
        # A submodule as git holds one -- mode 160000, a commit of another repository -- over a directory.
        repo = r.repo({"ok.txt": b"clean\n"})
        os.makedirs(os.path.join(repo, "sub"))
        with open(os.path.join(repo, "sub", "inner.txt"), "wb") as fh:
            fh.write(plant)
        r.git(repo, "update-index", "--add", "--cacheinfo", "160000," + "1" * 40 + ",sub")
        r.git(repo, "commit", "-q", "-m", "a submodule")
        modes = child(["git", "-C", repo, "ls-files", "-s"], capture_output=True, check=True,
                               env=r.env).stdout.decode()
        if "160000 " + "1" * 40 not in modes:
            raise RuntimeError(f"the submodule did not land: {modes!r}")
        rc, out = r.run("--root", repo)
        r.verdict(rc == 0 and "1 text files" in out and not hit_lines(out), "CONFIRMED",
                  "a submodule's directory is not opened as a file, in the working tree",
                  f"exit {rc}, {out.strip()[-160:]!r}")
        rc, out = r.run("--root", repo, "--rev", "HEAD")
        r.verdict(rc == 0 and "1 text files" in out and not hit_lines(out), "CONFIRMED",
                  "a submodule's commit is not asked of this repository, in a revision",
                  f"exit {rc}, {out.strip()[-160:]!r}")

        print("a directory whose name ends in a blank, beside one whose name does not:")
        spaced = r.repo({"t.md": plant})
        os.rename(spaced, spaced + " ")
        shutil.copytree(r.repo({"t.md": b"clean\n"}), spaced)
        rc, out = r.run("--root", spaced + " ")
        r.verdict(rc == 1 and hit_lines(out) == ["t.md:1: " + FIRST["pilot"][2]], "CAUGHT",
                  "the repository read is the one asked for", f"exit {rc}, hits {hit_lines(out)}")

        print("the guard's own repository, asked for by no option:")
        small = r.repo({"t.md": b"clean\n"})
        shutil.copytree(HERE, os.path.join(small, "scripts"), ignore=shutil.ignore_patterns("__pycache__"))
        shutil.copyfile(guard, os.path.join(small, "scripts", "check-process-words.py"))
        res = child([sys.executable, os.path.join(small, "scripts", "check-process-words.py")], capture_output=True,
                    env=r.env)
        out = (res.stdout + res.stderr).decode("utf-8", "replace")
        r.verdict(res.returncode == 2 and "750" in out, "CAUGHT", "a tree of a few files is under its floor of 750",
                  f"exit {res.returncode}, {out.strip()[-200:]!r}")

        print("a phrase that runs onto the next line covers its words there, to the last letter:")
        repo = r.repo({"t.md": ("finding" + "\n" + "2.X-" + "AB-A\n").encode()})
        rc, out = r.run("--root", repo)
        r.verdict(rc == 1 and hit_lines(out) == ["t.md:1: " + "finding" + " 2.X"], "CAUGHT",
                  "one hit, and none that begins inside it", f"exit {rc}, hits {hit_lines(out)}")

        print("a written exception:")
        with open(guard, encoding="utf-8") as fh:
            src = fh.read()
        empty = "EXCEPTIONS: list[tuple[str, str, str]] = []"
        for label, path, ok in (("excepts its words in its file", "t.md", True),
                                ("excepts nothing in another file, and says that it is of no use", "u.md", False)):
            mutant = os.path.join(work, "excepting.py")
            if src.count(empty) != 1:
                raise RuntimeError("the exception did not land: the guard's list is not empty, or is spelled otherwise")
            with open(mutant, "w", encoding="utf-8", newline="\n") as fh:
                fh.write(src.replace(empty, f"EXCEPTIONS = [({path!r}, {FIRST['pilot'][2]!r}, 'a reason')]"))
            res = child([sys.executable, mutant, "--root", r.repo({"t.md": plant})], capture_output=True, env=r.env)
            out = (res.stdout + res.stderr).decode("utf-8", "replace")
            r.verdict((res.returncode == 0 and "1 hit(s) of 1 written exception(s)" in out) if ok else
                      (res.returncode == 1 and "excepts nothing" in out and "t.md:1: " in out),
                      "CONFIRMED" if ok else "CAUGHT", "an exception " + label, f"exit {res.returncode}, {out[-200:]!r}")

        print("the census:")
        repo = r.repo({"src/a.h": (FIRST["review-number"][1] + "\n" + FIRST["round-number"][1] + "\n").encode(),
                       "tests/b.cpp": (FIRST["pilot"][1] + "\n").encode(), "README.md": b"clean\n"})
        rc, out = r.run("--root", repo, "--census")
        dirs = {ln.split()[0]: int(ln.split()[1]) for ln in out.split("per pattern:")[0].split("\n")
                if ln.startswith("    ")}
        ok = (rc == 0 and dirs == {"(root)": 0, "src": 2, "tests": 1} and
              census(out) == {p: (1 if p in ("review-number", "round-number", "pilot") else 0) for p in PATTERNS})
        r.verdict(ok, "CONFIRMED", "a census counts per top-level directory and per pattern, exit 0",
                  f"exit {rc}, {dirs}, {census(out)}")

        print("the guard's own files:")
        own = {"scripts/" + GUARD_NAME: guard, "scripts/" + PROG: os.path.abspath(__file__),
               ".github/workflows/format-check.yml": WORKFLOW}
        missing = [p for p in own.values() if not os.path.isfile(p)]
        if missing:
            r.verdict(False, "CONFIRMED", "the guard's own files read clean", f"cannot read {missing}")
        else:
            files = {}
            for rel, src in own.items():
                with open(src, "rb") as fh:
                    files[rel] = fh.read()
            repo = r.repo(files)
            rc, out = r.run("--root", repo)
            r.verdict(rc == 0 and "3 text files" in out, "CONFIRMED",
                      "its patterns, its docstring, this control and the workflow read clean",
                      f"exit {rc}, hits {hit_lines(out)}")

        print("a guard whose patterns are not live, refused before it reads:")
        with open(guard, encoding="utf-8") as fh:
            src = fh.read()
        clean = r.repo({"ok.txt": b"clean\n"})
        # Each mutation names the guard's own source text: it must occur exactly once (the plant landed) or the case
        # is MISSED, never skipped -- a guard rewritten past this control is a control to rewrite with it.
        blind = tuple((f"{p} reads nothing", f'("{p}", re.compile(',
                       f'("{p}", re.compile("(?!)") if True else re.compile(') for p in PATTERNS)
        for k, (label, old, new) in enumerate(blind + (
                ("the role noun's word no longer read", 'MARKUP + "pilots?" + E + "|(?<![A-Za-z0-9-])pilot"',
                 'MARKUP + "pil0ts?" + E + "|(?<![A-Za-z0-9-])pil0t"'),
                ("a number after the word no longer read", r'"(?:\d+[A-Za-z0-9-]*|X[A-Z]*', r'"(?:\d{9}[A-Za-z0-9-]*|X[A-Z]*'),
                ("the first round read, a near-miss", r'(?:[3-9]|[1-9]\d+)', r'(?:[1-9]|[1-9]\d+)'),
                ("the plan's dotted number no longer read", r'#?\d+(?:\.[A-Z0-9]+)+', r'#?\d{9}(?:\.[A-Z0-9]+)+'),
                ("a pilot inside a name read, a near-miss", '"|(?<![A-Za-z0-9-])pilot" + APOS + "s"', '"|pilot"'),
                ("a pattern not tried on its lines", '"pilot": ("pilot",)', '"pilot": ("co-pilot",)'))):
            if src.count(old) != 1:
                r.verdict(False, "CAUGHT", label, f"the mutation did not land: {old!r} occurs {src.count(old)} time(s)")
                continue
            mutant = os.path.join(work, f"mutant-{k}.py")
            with open(mutant, "w", encoding="utf-8", newline="\n") as fh:
                fh.write(src.replace(old, new))
            res = child([sys.executable, mutant, "--root", clean], capture_output=True, env=r.env)
            out = (res.stdout + res.stderr).decode("utf-8", "replace")
            r.verdict(res.returncode == 2 and "NOT LIVE" in out, "CAUGHT", f"a guard not live: {label}",
                      f"exit {res.returncode}")

        total = r.caught + r.confirmed + len(r.missed)
        print(f"{PROG}: {r.caught} CAUGHT, {r.confirmed} CONFIRMED, {len(r.missed)} MISSED of {total} case(s)")
        return 1 if r.missed else 0


if __name__ == "__main__":
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    except AttributeError:  # pragma: no cover
        pass
    sys.exit(bounded(main, 900))
