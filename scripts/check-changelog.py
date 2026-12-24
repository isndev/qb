#!/usr/bin/env python3
"""check-changelog.py -- every sentence of a CHANGELOG's [Unreleased] section is written to its end (installed at
<project>/scripts/, byte-identical in qb and the three qbm repositories; doc-lint.sh runs it on CHANGELOG.md).

An entry is written, rewritten and moved by hand, and nothing read the section whole: qbm-http's [Unreleased] carried,
from 2026-10-29 to 2026-11-02, an entry cut off in mid-sentence -- "a session class that declares an `on()` of its
own (the" -- left beside its rewrite by the edit that should have replaced it, and doc-lint, cite-check, llm-guard and
verify.sh all passed it (Huly QB-1221). The release body is generated from these entries. In [Unreleased]:

  * every paragraph ends its sentence. A paragraph is a run of non-blank lines that a blank line, a heading, a list
    item, a table or a block quote ends -- an item an entry or one of its sub-items, a numbered one only where it can
    open a list (`1.`, `1)`, or a list still open: an entry, or prose at the list's depth, closes it), as Markdown
    reads it -- so an entry cut short and followed at once by the next one is still a paragraph that ends
    unfinished. Past any closing mark (`)`, `]`, `*`, `_`, `~`, a backtick, a quote), its last line ends on `.`, `!`,
    `?` or `…`; on `:` only where what it introduces follows -- a table, a code block, a block quote, or an item or a
    paragraph deeper than the paragraph (indented past the item that opens it, or, in an entry's body, at least as
    deep as the body), which the next entry never is, and a break, a reference or a line of HTML between them
    settles nothing, the first line after them that is none of these does; on `;` only inside an indented list,
    where another of its items follows, at any depth. What ends otherwise and is no sentence was listed from every
    section of the six CHANGELOGs of the superproject (1 190 paragraphs on 2026-11-03, not one other ending): a
    table row, a link reference definition (`[3.0.0]: https://...`), a thematic break (`---`), a fenced code block, read
    from its fence to the fence that closes it -- and a line of HTML tags and of elements that hold text but no tag,
    nothing between them (`<br>`, `<details><summary>More</summary>`), or of closed comments (`<!-- note -->`, `<!-->`),
    which none of them holds, read with its closed comments set aside. HTML comments are read no further: a line that is
    only closed comments is a block of its own, which ends the paragraph before it and settles nothing; one that opens a
    line with text after it ends the paragraph before it; one closed inside a line is set aside; one over several lines
    is text, which a paragraph must end, and one that opens a line and closes nowhere in the section is a finding, for
    it hides the rest of the file. No CHANGELOG writes a comment. A paragraph whose last lines are such lines ends on
    the last line that is not;
  * every entry opens on `- ` and a bold headline, as the release body lists it (one opened with `*`, `+` or a tab is
    folded into the entry before it), and none is cut off -- every bracket or parenthesis it opens is closed, past its
    code spans and escapes, no backtick is left open, and its `**` neither opens nor closes on a space nor closes
    before a letter or a digit, or before a word that holds an odd number of `**` past its code spans (a code span
    or an `_emphasis_` read whole, as part of the word): on the bold of another span. All 993
    headlines of the corpus on 2026-11-03 pass (a closing bracket with nothing open is set aside: `[0, n)`, `a) b)`);
  * no text stands before the first entry of a section or a subsection that holds entries, which the release body
    cannot place;
  * no two entries open on the same bold headline: an entry written twice, as one is in qbm-http's published
    [3.3.0]. Headlines that only read alike are left alone -- parallel entries are written so, and the incident above
    is the cut-off sentence;
  * no block of the file stands twice, whatever the case of its name: [Unreleased] is there once, and so is a release.

What a block, a section and an entry are is read once, and each check asks the same reading (lines_of()): a block opens
on a line `## [name]`, a section on `### Title`, an entry on `- `, at the margin, and none of them in a code block or in
an HTML comment, which show nothing of the kind. The release body's reader looks for those three marks in every line, a
code block's too, so in [Unreleased] a line of a code block or a comment that opens on one of them is a finding of its
own (indent the block). And what Markdown shows as a block's or a section's heading in another spelling -- blanks before
it, a tab or two blanks behind the hashes -- is a finding in any block: neither reader would see what it opens. A `## `
with no `[name]` is text to both. Two titles are one whatever their case, their closing hashes (`### Fixed ###`, where
Markdown takes them so: the hash of `### C#` is its title's) and the comments on their line.

In every block of the file, [Unreleased] and each release, a section title (`### Added`) stands once: one left twice
passed every check here (Huly QB-1284). In [Unreleased] the titles also stand in one order: Added, Changed, Deprecated,
Removed and Fixed -- these two in either --, Security, Documentation; a title that is none of them is not placed. The
released blocks are not held to it: qb's 3.3.0 and 3.2.0 open on Changed, and the 3.0.0 of the three modules ends on
it. Either finding names both lines.

With `--base FILE`, FILE being the CHANGELOG of the commit the work starts from, no entry is lost on the way: each entry
of the base's [Unreleased] has one of its own in this file's, or in a release the base does not hold. It is the one with
its headline; else, among those whose headline the base does not know, the one that opens on the first 120 characters of
its body (on all of a shorter body, of 40 at least), where neither of the two could be paired with another. Two entries
made one, one whose old text two others open on, one written anew from end to end and one taken out are findings, unless
the headline that went stands whole in `--named FILE`: the messages of the commits, where the one that does it says so.
Whole is: in one paragraph of one message, as a phrase of its own -- neither inside a longer word nor inside the longer
headline of another entry. The script asks nothing of git (`-z` ends each message with a NUL):

    git show <base>:CHANGELOG.md > base.md && git log -z --format=%B <base>..HEAD > said.txt
    python3 scripts/check-changelog.py --base base.md --named said.txt CHANGELOG.md

An entry and its headline are read as dev/agent/release-gate.sh's release_notes() reads them to write the release
body -- the section runs from `## [Unreleased]` to the next `## [`, its `### ` subsections split it, an entry opens
with a line `- `, its headline is the `**...**` it opens with -- and `--headlines` lists them (path, line, `bold` or
`none`, the headline), for the superproject's battery to compare with what release_notes() publishes. This is not
the release gate: the length of a headline and the size of the release body are the gate's to judge.

Exit 0 = clean, 1 = at least one finding, 2 = nothing to check: a missing file, one that is no UTF-8 text, or one with
no [Unreleased] section or no paragraph in it, or a base with no [Unreleased]; 3 = the run did not end within its bound.
Usage, from the project root:
    python3 scripts/check-changelog.py [--headlines | --base FILE [--named FILE]] [FILE ...]
(default: ./CHANGELOG.md; one FILE with --base)
"""
import io
import os
import re
import signal
import sys
from typing import NamedTuple

FENCE = re.compile(r"[ \t]*(`{3,}|~{3,})")
HEADING = re.compile(r"[ \t]*#{1,6}[ \t]")
BULLET = re.compile(r"[ \t]*[-*+][ \t]")
ORDERED = re.compile(r"[ \t]*(\d+)[.)][ \t]")
TABLE = re.compile(r"[ \t]*\|")
QUOTE = re.compile(r"[ \t]*>")
EXEMPT = re.compile(r"[ \t]*(?:\|.*|\[[^\]]+\]:[ \t]+\S.*|(?:-[ \t]*){3,}|(?:\*[ \t]*){3,}|(?:_[ \t]*){3,}"
                    r"|(?:[ \t]*(?:<([A-Za-z][A-Za-z0-9-]*)[^<>]*>(?=[^<>]*[^<>\s])[^<>]*</\1[ \t]*>"
                    r"|<[^<>]*>))+[ \t]*)$")  # an element holds text, or `<b></b>` would match two ways
CLOSERS = r"[)\]*_~`\"'”’»]*$"
ENDS, INTRODUCES, ENUMERATES = re.compile(r"[.!?…]" + CLOSERS), re.compile(r":" + CLOSERS), re.compile(r";" + CLOSERS)
HEADLINE = re.compile(r"- \*\*(.+?)\*\*", re.S)
CODE_SPAN = re.compile(r"(`+)(?:(?!\1).)+\1")
LINE_COMMENT = re.compile(r"<!--(?:-?>|.*?-->)")  # `<!-->` and `<!--->` close where they open
BLOCK = re.compile(r"## \[([^\]]*)\]")
SHOWN = re.compile(r" {0,3}##(?:[ \t]+\[|#(?:[ \t]|$))")     # what Markdown shows as a block's heading or a section's ..
WRITTEN = re.compile(r"## \[[^\]]*\]|### [ \t]*\S")      # .. and how one is written here
MARKS = ("- ", "### ", "## [")                          # what the release body's reader looks for, in every line
ORDER = {"added": 0, "changed": 1, "deprecated": 2, "removed": 3, "fixed": 3, "security": 4, "documentation": 5}
OPENING = 120  # the characters of a body that identify it, as dev/githooks/check-changelog-titles.py reads them
SHORTEST = 40  # of a shorter body, how much there has to be of it; the shortest of the six [Unreleased] has 179
LIMIT = 120    # seconds a run may take; one takes a second
AFTER = re.compile(r"(?:(`+)(?:(?!\1).)+\1|_[^_\n]*_|\S)*")  # the word a bold runs into, spans whole


class Line(NamedTuple):
    number: int
    text: str
    kind: str          # "block", "section", "entry", "text"; "fence" for a code block's, "comment" for a comment's
    opened: int        # for the last two, the line their block opens on


class Unclosed(NamedTuple):
    kind: str
    number: int


def read(path):
    """The text of `path`, its CRLF line ends read as LF, without the mark some editors put before it."""
    with io.open(path, encoding="utf-8-sig", newline="") as fh:
        return fh.read().replace("\r\n", "\n")


def lines_of(text):
    """(each line of a text with what it is, the code block or the comment left open at its end or None): the one
    reading every check here asks. A comment is a block of its own where it opens a line, up to the line that closes it;
    one inside a line is the line's."""
    out, fence, comment, opened, never = [], None, False, 0, None
    lines = text.split("\n")
    closes = max((number for number, line in enumerate(lines, 1) if "-->" in line), default=0)
    for number, line in enumerate(lines, 1):
        kind = "text"
        opens = None if fence or comment else FENCE.match(line)
        if fence:
            kind, closing = "fence", line.strip()
            if closing.startswith(fence) and closing == fence[0] * len(closing):
                fence = None
        elif comment:
            kind, comment = "comment", "-->" not in line
        elif opens:
            kind, fence, opened = "fence", opens.group(1), number
        elif line.lstrip().startswith("<!--"):
            if "-->" in line[line.index("<!--") + 2:]:  # `<!-->` closes where it opens
                pass
            elif number < closes:
                kind, comment, opened = "comment", True, number
            else:  # text, which hides nothing here
                never = never or Unclosed("comment", number)
        elif BLOCK.match(line):
            kind = "block"
        elif line.startswith("### "):
            kind = "section"
        elif line.startswith("- "):
            kind = "entry"
        out.append(Line(number, line, kind, opened if kind in ("fence", "comment") else 0))
    return out, Unclosed("fence", opened) if fence else never


def blocks(text):
    """[(its name, its lines), ...] of [Unreleased] and each release, in the file's order, their headings aside."""
    out = []
    for line in lines_of(text)[0]:
        if line.kind == "block":
            out.append((BLOCK.match(line.text).group(1), []))
        elif out:
            out[-1][1].append(line)
    return out


def unreleased(text):
    """The lines of the first [Unreleased], or None."""
    return next((lines for name, lines in blocks(text) if name == "Unreleased"), None)


def title_of(line):
    """What a line `### Title` names: its closing hashes and the comments on it aside."""
    return " ".join(re.sub(r"(?:^|[ \t])#+[ \t]*$", "", LINE_COMMENT.sub("", line[4:]).rstrip()).split())


def headings(path, text):
    """The findings on the file's outline: a block that stands twice, and a heading no reader of a CHANGELOG sees."""
    findings, seen = [], {}
    for number, line, kind, _ in lines_of(text)[0]:
        if kind == "block":
            name = BLOCK.match(line).group(1)
            if name.casefold() in seen and name != "Unreleased":
                findings.append(f"{path}:{number}: a second block `## [{name}]`, the first at line "
                                f"{seen[name.casefold()]}: each is read by its name")
            seen.setdefault(name.casefold(), number)
        elif kind not in ("fence", "comment") and SHOWN.match(line) and not WRITTEN.match(line):
            findings.append(f"{path}:{number}: UNREADABLE, a heading written in a way no reader of this file knows (a "
                            f"block is `## [name]`, a section `### Title`, at the margin, one blank): {line[:70]}")
    return findings


def titles(path, text):
    """The findings on the section titles: one that stands twice in a block, one out of its place in [Unreleased]."""
    findings = []
    for name, lines in blocks(text):
        seen, last = {}, None
        for number, line, kind, _ in lines:
            if kind != "section":
                continue
            title = title_of(line)
            key = title.casefold()
            if key in seen:
                findings.append(f"{path}:{number}: [{name}] a second section `### {title}`, the first at line "
                                f"{seen[key]}: one section a title, its entries together")
                continue
            seen[key] = number
            if name != "Unreleased" or key not in ORDER:
                continue
            if last and ORDER[key] < ORDER[last[0]]:
                findings.append(f"{path}:{number}: [{name}] the section `### {title}` stands after `### {last[2]}`, at "
                                f"line {last[1]}: the order is Added, Changed, Deprecated, Removed and Fixed, "
                                f"Security, Documentation")
            else:
                last = key, number, title
    return findings


def named_in(said, names):
    """Those of `names` that stand whole in the messages `said`: in one paragraph of one message, as a phrase of its
    own, which one inside a longer name of `names`, or inside a longer word, is not."""
    paragraphs = [" ".join(p.split()) for message in said.split("\0") for p in re.split(r"\n[ \t]*\n", message)]
    found = set()
    for paragraph in filter(None, paragraphs):
        taken = []
        for name in sorted(names, key=len, reverse=True):
            for match in re.finditer(r"(?<![\w/-])(?<!\w\.)" + re.escape(name) + r"(?!\w|[-/.]\w)", paragraph):
                if not any(start <= match.start() and match.end() <= end for start, end in taken):
                    taken.append(match.span())
                    found.add(name)
    return found


def lost(path, text, base, named):
    """(findings, notes, entries of the base's [Unreleased]) of --base: which of them have no entry of their own in
    `text`. `named` is the text that names those taken out on purpose. findings is None, with why, where the base has no
    [Unreleased]."""
    held = unreleased(base)
    if held is None:
        return None, "the base has no [Unreleased] section", 0

    def known(entry):
        """(what an entry is known by, its body)."""
        flat = " ".join(entry.text.split())
        return (flat[2:2 + OPENING], flat[2:]) if entry.head is None else \
            (entry.head, flat[len(f"- **{entry.head}**"):].strip())

    before = [(entry.number, *known(entry)) for entry in entries_of(held)[0]]
    released = {name for name, _ in blocks(base)} - {"Unreleased"}
    now = [known(entry) for name, lines in blocks(text) if name not in released for entry in entries_of(lines)[0]]
    names, findings, notes = {name for _, name, _ in before}, [], []

    rest, free = [], [name for name, _ in now]     # the headline first, an entry for an entry
    for number, name, body in before:
        if name in free:
            free.remove(name)
        else:
            rest.append((number, name, body))
    anew = [(name, body) for name, body in now if name not in names]

    def follows(body, other):
        """Whether an entry of the body `other` can be the one of `body`, its headline written anew."""
        return len(body) >= SHORTEST and other.startswith(body[:OPENING])

    said = named_in(named, names | {name for name, _ in now})
    for number, name, body in rest:
        after = [(other, there) for other, there in anew if follows(body, there)]
        rivals = [old for _, old, old_body in rest if after and old_body != body and follows(old_body, after[0][1])] + \
                 [old for at, old, old_body in rest if old_body == body and at != number]
        if len(after) == 1 and not rivals:
            notes.append(f"base:{number}: `{name[:90]}` is written anew as `{after[0][0][:90]}`")
        elif name in said:
            notes.append(f"base:{number}: `{name[:90]}` is gone, and named")
        elif after:
            findings.append(f"{path}: an entry of the base's [Unreleased] (its line {number}) is written anew, or made "
                            f"one with another, and which is said by nothing -- `{after[0][0][:60]}` opens on its body, "
                            f"and {len(after) + len(rivals) - 1} more entries could be paired so: name it in the "
                            f"message of the commit: {name}")
        else:
            findings.append(f"{path}: an entry of the base's [Unreleased] (its line {number}) is gone, and nothing "
                            f"names it: {name}")
    return findings, notes, len(before)


class Entry(NamedTuple):
    number: int
    head: "str | None"     # its headline, or None
    written: "str | None"  # the bold's text as it is written
    after: str             # the word its bold runs into (a code span or an `_emphasis_` read whole), or ""
    text: str


def entries_of(lines):
    """(entries, leads) of a block, split as release_notes() does: subsections at `### `, entries at `- `, a headline
    the `**...**` an entry opens with, its whitespace runs made one space. A lead, (line, its first line), is the text
    of a section or a subsection before its first entry, which release_notes() refuses once the block holds an entry or
    a subsection."""
    items, leads, lead, structured = [], [], None, False
    for line in lines:
        if line.kind in ("section", "entry"):
            structured = True
            leads += [lead] if lead else []
            lead = None
        if line.kind == "section":
            items.append(None)
        elif line.kind == "entry":
            items.append([line])
        elif items and items[-1]:
            items[-1].append(line)
        elif line.text.strip() and not lead:
            lead = line.number, line.text.strip()
    leads += [lead] if lead else []
    entries = []
    for item in filter(None, items):
        text = "".join(line.text + "\n" for line in item)
        head = HEADLINE.match(text)
        entries.append(Entry(item[0].number, " ".join(head.group(1).split()), head.group(1),
                             AFTER.match(text, head.end()).group(0), text) if head
                       else Entry(item[0].number, None, None, "", text))
    return entries, leads if structured else []


def balanced(head):
    """Whether every bracket or parenthesis a headline opens is closed, its code spans and escapes (`\\(`) set aside,
    and no backtick is left open. Either kind closes either (`[0, n)`), and a closing one with nothing open is set
    aside (`a) b)`)."""
    text = re.sub(r"\\.", "", CODE_SPAN.sub("", head))
    depth = 0
    for c in text:
        if c in "([":
            depth += 1
        elif c in ")]" and depth:
            depth -= 1
    return not depth and "`" not in text


def check(path):
    """(findings, paragraphs, entries) of one CHANGELOG's [Unreleased]; findings is None, with why, if it holds none."""
    text, why = given(path)
    if why:
        return None, f"{path}: {why}", 0
    lines = unreleased(text)
    if lines is None:
        return None, f"{path}: no [Unreleased] section", 0
    findings, paragraphs = [], 0
    sections = sum(1 for name, _ in blocks(text) if name == "Unreleased")
    if sections > 1:
        findings.append(f"{path}: {sections} [Unreleased] sections -- only the first is read, by this check as by "
                        f"the release gate")
    findings += headings(path, text) + titles(path, text)
    hidden = {}  # what shows nothing of the kind, and the release body's reader reads: the first such line of a block
    for number, line, kind, opened in lines:
        if kind in ("fence", "comment") and line.startswith(MARKS):
            hidden.setdefault(opened, (number, line, kind))
    for opened, (number, line, kind) in hidden.items():
        findings.append(f"{path}:{opened}: [Unreleased] {'a code fence' if kind == 'fence' else 'an HTML comment'} opens "
                        f"and never closes before line {number}, which the release body's reader takes for a heading or "
                        f"an entry (indent what it holds): {line[:60]}")
    block, pending = [], None  # pending: (line, ':' or ';', an item's least indent, the paragraph's, text)
    listing = None                          # the indent of the numbered list open, or None

    def close():
        """End the paragraph in `block`: its last line that is not a table row, a link reference, a break or a line of
        HTML, each read with its closed comments set aside."""
        nonlocal paragraphs, pending
        if block:
            paragraphs += 1
            last = next(((n, l) for n, l in reversed(block) if not EXEMPT.match(LINE_COMMENT.sub("", l))), None)
            if last:
                number, written = last
                tail = LINE_COMMENT.sub("", written).rstrip()  # a comment closed on its line is set aside
                opener = block[0][1]
                indent, item = len(opener) - len(opener.lstrip()), BULLET.match(opener) or ORDERED.match(opener)
                if INTRODUCES.search(tail):  # the least indent of an item it introduces
                    pending = (number, ":", indent + 1 if item else max(indent, 1), indent, written.rstrip())
                elif ENUMERATES.search(tail) and item and indent:
                    pending = (number, ";", 1, indent, written.rstrip())
                elif not ENDS.search(tail):
                    findings.append(f"{path}:{number}: [Unreleased] a paragraph ends before its sentence does: "
                                    f"...{written.rstrip()[-70:]}")
            block.clear()

    def follows(kind, indent=0):
        """What opens next -- its kind and its indent -- settles a paragraph that ended on `:` or `;`: a `:`
        introduces a table, a code block, a quote, an item deeper than the paragraph or a paragraph indented past it;
        a `;` is followed by another item of an indented list, at whatever depth (a sub-list, or the next item of the
        list a sub-list closes)."""
        nonlocal pending
        if pending:
            number, mark, own, deep, tail = pending
            if mark == ":" and not (kind in ("table", "fence", "quote") or kind in ("item", "text") and
                                    indent >= own) or mark == ";" and not (kind == "item" and indent >= own):
                what = "nothing it introduces" if mark == ":" else "no other item of its list"
                findings.append(f"{path}:{number}: [Unreleased] a paragraph ends on `{mark}` and {what} follows: "
                                f"...{tail[-70:]}")
            pending = None

    for number, line, kind, opened in lines:
        if kind == "fence":
            if opened == number:
                close()
                follows("fence")
            continue
        if not line.strip():
            close()
            continue
        indent, bare = len(line) - len(line.lstrip()), LINE_COMMENT.sub("", line)
        if kind != "comment" and BULLET.match(line) and not indent and kind != "entry" and not EXEMPT.match(line):
            opener = "`-` and a tab" if line.startswith("-\t") else f"`{line[0]}`"
            findings.append(f"{path}:{number}: [Unreleased] an entry opened with {opener}, which the release body does "
                            f"not read as an entry (it opens on `- `)")
        inside = kind == "comment" and opened != number  # of a comment over several lines: text, whatever it opens on
        heading = not inside and HEADING.match(line)
        if inside:
            pass
        elif BULLET.match(line) and not indent or not block and listing is not None and indent <= listing and \
                not BULLET.match(line) and not ORDERED.match(line):
            listing = None                               # an entry, or prose at the list's depth: the list is over
        ordered = ORDERED.match(line)
        item = not inside and BULLET.match(line) or not inside and ordered and (ordered.group(1) == "1" or listing is not None)
        table = not inside and TABLE.match(line) and not (block and TABLE.match(block[-1][1]))
        quote = not inside and QUOTE.match(line) and not (block and QUOTE.match(block[-1][1]))
        comment = not inside and line.lstrip().startswith("<!--")  # interrupts a paragraph, as Markdown reads it
        if heading or item or table or quote or comment:
            close()
        if comment and not bare.strip():
            continue                                     # a line of closed comments: a block of its own
        if not (EXEMPT.match(bare) and not TABLE.match(bare)):  # a break, a reference or a line of HTML settles
            follows("heading" if heading else "item" if item else "table" if TABLE.match(line) else   # nothing; the
                    "quote" if QUOTE.match(line) else "text", indent)                    # first other line does
        if heading:
            listing = None
            continue
        if ordered and item:
            listing = indent if listing is None else min(listing, indent)
        block.append((number, line))
    close()
    follows("end")
    left = lines_of(text)[1]
    if left and left.kind == "fence":
        findings.append(f"{path}:{left.number}: a code fence opens and never closes")
    elif left:
        findings.append(f"{path}:{left.number}: an HTML comment opens a line and closes nowhere: it hides the rest of "
                        f"the file")
    if not paragraphs:
        return None, f"{path}: no paragraph in [Unreleased]", 0
    (entries, leads), seen = entries_of(lines), {}
    for number, lead in leads:
        findings.append(f"{path}:{number}: [Unreleased] text before the first entry of its section, which the release "
                        f"body cannot place: {lead[:90]}")
    for number, head, written, after, _ in entries:
        if head is None:
            findings.append(f"{path}:{number}: [Unreleased] an entry with no bold headline -- the release body lists "
                            f"each entry by its headline (or its `**` never closes)")
            continue
        if not balanced(head):
            findings.append(f"{path}:{number}: [Unreleased] a headline cut off -- a bracket or a backtick is left "
                            f"open: {head[:90]}")
        elif written != written.strip() or after[:1].isalnum() or CODE_SPAN.sub("", after).count("**") % 2:
            findings.append(f"{path}:{number}: [Unreleased] a headline cut off -- its `**` opens or closes on a space "
                            f"or closes inside a word, on the bold of another span: {head[:90]}")
        if head in seen:
            findings.append(f"{path}:{number}: [Unreleased] the same headline as at line {seen[head]}: {head[:90]}")
        seen.setdefault(head, number)
    return findings, paragraphs, len(entries)


def given(path):
    """(the text of a file, "") or ("", why it has none)."""
    try:
        return read(path), ""
    except OSError as error:
        return "", error.strerror
    except UnicodeDecodeError as error:
        return "", f"no UTF-8 text: the byte {error.start} is 0x{error.object[error.start]:02x}"


def main(argv):
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="backslashreplace")  # a console that cannot print a character names it
    listing, words, paths = "--headlines" in argv, {}, []
    rest = iter(a for a in argv if a != "--headlines")
    for word in rest:
        if word in ("--base", "--named"):
            words[word] = next(rest, None)
        else:
            paths.append(word)
    paths = paths or [os.path.join(os.getcwd(), "CHANGELOG.md")]
    if words and (listing or len(paths) != 1 or "--base" not in words or None in words.values()):
        print("  check-changelog: --base FILE [--named FILE] go with one CHANGELOG, and without --headlines")
        return 2
    compared = ""
    if words:
        texts = {}
        for word, path in (*words.items(), ("tip", paths[0])):
            texts[word], why = given(path)
            if why:
                print(f"  check-changelog: {path}: {why} -- nothing to compare, which is not a pass")
                return 2
        gone, notes, count = lost(paths[0], texts["tip"], texts["--base"], texts.get("--named", ""))
        if gone is None:
            print(f"  check-changelog: {words['--base']}: {notes} -- nothing to compare, which is not a pass")
            return 2
        for note in notes:
            print(f"  note: {note}")
        compared = f"; {count} entr{'y' if count == 1 else 'ies'} of the base, none lost ({len(notes)} said above)"
    bad = paragraphs = entries = 0
    for path in paths:
        if listing:
            text, why = given(path)
            found = None if why else unreleased(text)
            if found is None:
                print(f"  check-changelog: {path}: nothing to list")
                return 2
            for entry in entries_of(found)[0]:
                print(f"{path}\t{entry.number}\t{'bold' if entry.head is not None else 'none'}\t{entry.head or ''}")
            continue
        findings, seen, items = check(path)
        if findings is None:
            print(f"  check-changelog: {seen} -- nothing to check, which is not a pass")
            return 2
        findings += gone if words else []
        for finding in findings:
            print(f"  {finding}")
        bad, paragraphs, entries = bad + len(findings), paragraphs + seen, entries + items
    if listing:
        return 0
    if bad:
        print(f"check-changelog: FAILED ({bad} finding(s))")
        return 1
    print(f"  [Unreleased]: {paragraphs} paragraph(s) and {entries} entr{'y' if entries == 1 else 'ies'} in "
          f"{len(paths)} file(s), every sentence ended, every headline once, every section title once{compared}")
    return 0


def too_long(*_):
    """The bound of a run: a file that is a pipe nobody writes to never ends."""
    os.write(1, f"  check-changelog: DID NOT END -- {LIMIT} s are over, which is no answer\n".encode())
    os._exit(3)


if __name__ == "__main__":
    if hasattr(signal, "SIGALRM"):
        signal.signal(signal.SIGALRM, too_long)
        signal.alarm(LIMIT)
    sys.exit(main(sys.argv[1:]))
