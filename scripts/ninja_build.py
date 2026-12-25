"""ninja_build.py -- what a Ninja build tree says of its own commands. For the sanitizer lanes' judges, which import
it."""

from __future__ import annotations

import os
import re
import shlex
import subprocess

COMPILER = re.compile(r"(?:.*[-/])?(?:clang|clang\+\+|gcc|g\+\+|cc|c\+\+)(?:-[0-9.]+)?$")
GIVEN = re.compile(r"-|[A-Za-z_]\w*=")  # an option, or a variable, that is given one: `-DWITH=clang++`, `CXX=clang++`
NAMES_ONE = re.compile(r"(?:^|[\s'\"/;&|(=-])(?:clang\+\+|clang|g\+\+|gcc|c\+\+)(?:-[0-9.]+)?(?=$|[\s'\";&|)])")


class Unreadable(Exception):
    pass


def jobs(command: str) -> list[list[str]]:
    """The commands of a line of the graph that start a compiler, each from the compiler on. Behind an option it is one
    that a launcher starts (`cmake -E env A=1 clang++ -c a.cpp`) where a compile's words or a link's come after it, and
    the word of another program where none does (`tool --with clang++`)."""
    lexer = shlex.shlex(command, posix=True, punctuation_chars=True)
    lexer.commenters = ""
    lexer.whitespace_split = True
    try:
        words = list(lexer)
    except ValueError as why:
        raise Unreadable(f"its quoting: {why}") from None
    found, part = [], []
    other = ""  # an operator other than &&
    for word in words + ["&&"]:
        if set(word) <= set("();<>|&") and word != "&&":
            other = word
        if word != "&&":
            part.append(word)
            continue
        before = next((i for i, w in enumerate(part) if w.startswith("-")), len(part))
        at = next((i for i, w in enumerate(part) if COMPILER.match(w) and not GIVEN.match(w)
                   and (i < before or {"-c", "-o"} & set(part[i:]))), None)
        if at is not None:
            found.append(part[at:])
        elif any(NAMES_ONE.search(w) and re.search(r"\s", w) for w in part):
            raise Unreadable("a compiler inside a word")
        part = []
    if found and other:
        raise Unreadable(f"the shell's `{other}` beside a compiler")
    if found and re.search(r"[`$]", command):
        raise Unreadable("the shell's `$` or a backquote beside a compiler")
    return found


def left_to_build(build: str) -> str:
    """A compile or a link the tree's build would still run, "" for none: then the objects come from the graph's
    commands and from the files as they are. It is asked of a copy of the graph, for Ninja otherwise begins with the
    graph itself, which CMake has it make again at each build where a list of files is a glob, and in a dry run it ends
    there. A command with no compiler in it is not an object's: a custom target runs at every build. What Ninja writes
    before a command is NINJA_STATUS's to say, so it is given here."""
    copy = os.path.join("CMakeFiles", "judged.ninja")
    with open(os.path.join(build, "build.ninja"), encoding="utf-8") as fh:
        graph = fh.read()
    with open(os.path.join(build, copy), "w", encoding="utf-8") as fh:
        fh.write(graph)
    said = subprocess.run(["ninja", "-C", build, "-f", copy, "-n", "-v"], check=True, stdout=subprocess.PIPE,
                          text=True, env={**os.environ, "NINJA_STATUS": "[%f/%t] "}).stdout
    for line in said.splitlines():
        command = re.sub(r"^\[\d+/\d+\] ", "", line)
        try:
            if command != line and jobs(command):
                return command
        except Unreadable:
            return command
    return ""
