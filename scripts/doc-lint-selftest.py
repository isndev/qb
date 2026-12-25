#!/usr/bin/env python3
"""doc-lint-selftest.py -- doc-lint.sh fails where its CHANGELOG check does (byte-identical in qb and qbm-redis).

check-changelog.py has controls of its own, and they ask it alone: a doc-lint.sh that printed its findings and went on
to exit 0 passed them all. Here the wrapper is asked. The files of this working tree are copied into a repository of
their own, one thing is changed in its CHANGELOG and committed, and doc-lint.sh runs there, as the lane runs it:

  * the tree as it is: exit 0, with --base and without;
  * a section title twice: exit 1, and the finding said;
  * an entry of the base taken out: exit 0 with nothing to compare with, exit 1 with --base, by name, and exit 0 where a
    commit's message names it;
  * a base this clone does not have: exit 1; an option it does not know: exit 2.

And the bound it runs under is asked, scripts/bounded.py's, which every guard of this directory shares: a run that ends
keeps its status, whatever way it gives it; one that hangs, or whose child does, ends with 3 and DID NOT END; and what a
run started -- a child of its child, that would write a file three seconds on -- is gone with it: at the bound, at the end
of a run that ends, and when the bound itself is told to stop. Those are asked where there is os.fork; without it (Windows)
the bound is one of the run alone, and it is that one the self-test asks, and says so.

USAGE: python3 scripts/doc-lint-selftest.py

Exit status: 0 every case came out as required, 1 one did not (MISSED), 2 the control could not run, 3 it did not end.
"""

from __future__ import annotations

import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor

from bounded import bounded

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ENV = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")} | {"PYTHONDONTWRITEBYTECODE": "1"}


def git(where: str, *words: str) -> str:
    return subprocess.run(["git", "-C", where, "-c", "user.name=t", "-c", "user.email=t@example.org", "-c",
                           "core.autocrlf=false", *words], check=True, capture_output=True, text=True, encoding="utf-8",
                          env=ENV).stdout


# What a run leaves behind it: a child that writes <file>.on as it begins, waits a minute for <file>.go, which is written
# once the run is over, and writes <file> then. So <file> is a child that outlived the run, however late the bound came.
# It has no hold on the run's output, whose reader would wait for it.
LEFT = """(: > "$0.on"; for i in $(seq 300); do sleep 0.2; [ -e "$0.go" ] && { : > "$0"; exit; }; done) > /dev/null 2>&1 & """
BOUND = """
import os, subprocess, sys, time
from bounded import bounded, child
def left():
    subprocess.Popen(["sh", "-c", sys.argv[1], sys.argv[2]])
    while not os.path.exists(sys.argv[2] + ".on"): time.sleep(0.02)
def ends(): left(); return 7
def says(): left(); raise SystemExit("why")
def raises(): left(); raise RuntimeError("why")
def dies(): left(); import signal; os.kill(os.getpid(), signal.SIGKILL)
def hangs(): left(); time.sleep(30)
def waits(): left(); child(["sleep", "30"], 1); return 0
def under(): return subprocess.run([sys.executable, __file__, *sys.argv[1:3], "hangs", "1"], timeout=20).returncode
sys.exit(bounded(globals()[sys.argv[3]], int(sys.argv[4])))
"""


def bound(work: str) -> list[tuple[str, bool, str]]:
    """(the case, whether it came out as wanted, what it said) of each thing asked of bounded.py."""
    shutil.copy2(os.path.join(ROOT, "scripts", "bounded.py"), work)
    script = os.path.join(work, "bound.py")
    with open(script, "w", encoding="utf-8") as fh:
        fh.write(BOUND)
    env = {k: v for k, v in ENV.items() if not k.startswith("QB_GUARD_")}

    def without_fork() -> tuple[str, bool, str]:
        """As on Windows: the run ends, and does not say that what it started has."""
        run = subprocess.run([sys.executable, "-c", "import os, time; vars(os).pop('fork', None)\nfrom bounded import bounded\n"
                              "bounded(lambda: time.sleep(30), 1)"], cwd=work, env=env, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True)
        return ("a run that hangs, where there is no fork", run.returncode == 3 and
                "DID NOT END -- 1 s are over; stopped, what it started may go on" in run.stdout,
                f"exit {run.returncode}: {run.stdout[-600:]}")

    def one(case: tuple[str, int, int, str]) -> tuple[str, bool, str]:
        how, limit, status, said = case
        alive = os.path.join(work, how + ".alive")
        began = False
        for limit in (limit, 4 * limit, 16 * limit):  # a busy host may not have begun it by the first
            run = subprocess.Popen([sys.executable, script, LEFT, alive, "hangs" if how == "stopped" else how, str(limit)],
                                   cwd=work, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            while how == "stopped" and not os.path.exists(alive + ".on") and run.poll() is None:
                time.sleep(0.05)
            if how == "stopped":
                run.send_signal(signal.SIGTERM)
            text = run.communicate(timeout=400)[0]
            began = os.path.exists(alive + ".on")
            if began:
                break
        open(alive + ".go", "w", encoding="utf-8").close()
        time.sleep(3)
        left, said = os.path.exists(alive), said.format(limit=limit)
        return (f"a run that {how}", began and run.returncode == status and said in text and not left,
                f"exit {run.returncode}, wanted {status} and `{said}`; what it started "
                f"{'went on' if left else 'ended' if began else 'had not begun'}: {text[-600:]}")

    if not hasattr(os, "fork"):
        print("  not asked  a run and what it started, ended together: this system has no os.fork", flush=True)
        return [without_fork()]
    with ThreadPoolExecutor(8) as pool:
        return [without_fork(), *pool.map(one, (
            ("ends", 20, 7, ""), ("says", 20, 1, "why"), ("raises", 20, 1, "RuntimeError: why"),
            ("dies", 20, 128 + signal.SIGKILL, ""),
            ("hangs", 1, 3, "DID NOT END -- {limit} s are over; stopped, its children with it"),
            ("waits", 20, 3, "DID NOT END -- 1 s for one child: sleep 30"), ("under", 2, 3, "DID NOT END -- {limit} s are over"),
            ("stopped", 20, 128 + signal.SIGTERM, "")))]


def main() -> int:
    missed = ran = 0
    with tempfile.TemporaryDirectory(prefix="qb-doc-lint-") as work:
        top = os.path.join(work, "tree")
        for path in git(ROOT, "ls-files", "-z", "-c", "-o", "--exclude-standard").split("\0"):
            source = os.path.join(ROOT, path)
            if path and os.path.isfile(source):
                os.makedirs(os.path.dirname(os.path.join(top, path)), exist_ok=True)
                shutil.copy2(source, os.path.join(top, path))
        git(top, "init", "-q")
        git(top, "add", "-A")
        git(top, "commit", "-q", "--no-verify", "-m", "the tree")
        first = git(top, "rev-parse", "HEAD").strip()
        changelog = os.path.join(top, "CHANGELOG.md")
        with open(changelog, encoding="utf-8", newline="") as fh:
            was = fh.read()
        entry = re.search(r"^- \*\*(.+?)\*\*.*?(?=^- |^### |^## \[)", was, re.S | re.M)
        if not entry:
            print("doc-lint-selftest: the CHANGELOG has no entry to take out", file=sys.stderr)
            return 2
        gone = was[:entry.start()] + was[entry.end():]
        title = re.search(r"^### .+$", was, re.M).group()
        twice = was.replace(title + "\n", f"{title}\n\n{title}\n", 1)
        name = " ".join(entry.group(1).split())

        for label, text, message, words, status, said in (
                ("the tree as it is", None, "", [], 0, "doc-lint: passed"),
                ("the tree as it is, and its base", None, "", ["--base", first], 0, "of the base, none lost"),
                ("a section title twice", twice, "more", [], 1, f"a second section `{title}`"),
                ("an entry gone, and no base", gone, "less", [], 0, "doc-lint: passed"),
                ("an entry gone", gone, "less", ["--base", first], 1, "is gone, and nothing names it: " + name),
                ("an entry gone, and named", gone, "less\n\nno release held it:\n" + entry.group(1), ["--base", first], 0,
                 "is gone, and named"),
                ("a base that is not there", None, "", ["--base", "0" * 39 + "1"], 1, "no CHANGELOG to compare with"),
                ("an option it does not know", None, "", ["--bases"], 2, "usage:")):
            git(top, "checkout", "-q", "--detach", first)
            if text is not None:
                if text == was:
                    raise RuntimeError(f"the plant did not land: {label}")
                with open(changelog, "w", encoding="utf-8", newline="") as fh:
                    fh.write(text)
                git(top, "commit", "-q", "--no-verify", "-am", message)
            done = subprocess.run(["bash", "scripts/doc-lint.sh", *words], cwd=top, env=ENV, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace")
            ok = done.returncode == status and said in done.stdout
            ran += 1
            missed += not ok
            print(f"  {'as wanted' if ok else 'MISSED'}  {label}: exit {done.returncode}"
                  + ("" if ok else f", wanted {status} and `{said}`: {done.stdout[-1200:]}"), flush=True)
        for label, ok, said in bound(work):
            ran += 1
            missed += not ok
            print(f"  {'as wanted' if ok else 'MISSED'}  {label}" + ("" if ok else f": {said}"), flush=True)
    print(f"doc-lint-selftest: {ran} cases, {missed} MISSED")
    return 1 if missed else 0


if __name__ == "__main__":
    sys.exit(bounded(main, 540))
