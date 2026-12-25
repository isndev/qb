"""bounded.py -- a guard's run ends within a bound, and what it started ends with it (Huly QB-1284).

    if __name__ == "__main__":
        sys.exit(bounded(lambda: main(sys.argv), 300))

and, for a script that is none of Python's,

    bounded.py <seconds> <command> [<argument> ..]

The run is a process of its own, at the head of a session of its own: what it starts, and what that starts, is in one
process group. At the bound the group is killed, whatever it waits for -- a child, a FIFO, a regular expression --, the
line `<name>: DID NOT END` says so, and the exit status is DID_NOT_END, which no guard here gives for anything else. At
the end of a run that ends, what is left of the group is killed too. Under a run that is bounded already -- a self-test
that starts its guard -- there is one bound, the outer one's. QB_GUARD_LIMIT, in seconds, takes the place of the limit
the script gives.

A process that leaves the session (setsid) is out of reach. Without os.fork (Windows), the run itself ends at the bound,
its children do not, and the line says that.
"""

from __future__ import annotations

import os
import shlex
import signal
import subprocess
import sys
import threading
import time
import traceback
from collections.abc import Callable

DID_NOT_END = 3  # and the line of it says DID NOT END
UNDER = "QB_GUARD_UNDER_A_BOUND"


def child(words: list[str], limit: float = 120, **how: object) -> "subprocess.CompletedProcess":
    """subprocess.run with a limit of its own. Over it, the whole run ends: a case that hangs is no answer to
    compare."""
    try:
        return subprocess.run(words, timeout=limit, **how)
    except subprocess.TimeoutExpired:
        print(f"::error::{os.path.basename(sys.argv[0])}: DID NOT END -- {limit:g} s for one child: "
              + shlex.join(map(str, words)), flush=True)
        raise SystemExit(DID_NOT_END) from None


def bounded(run: Callable[[], int], limit: int) -> int:
    """The exit status of `run`, or DID_NOT_END after `limit` seconds."""
    if os.environ.get(UNDER):
        return run()
    limit = int(os.environ.get("QB_GUARD_LIMIT") or limit)
    os.environ[UNDER] = "1"
    line = f"::error::{os.path.basename(sys.argv[0])}: DID NOT END -- {limit} s are over; stopped, "
    sys.stdout.flush()
    if not hasattr(os, "fork"):
        def stop() -> None:
            print(line + "what it started may go on", flush=True)
            os._exit(DID_NOT_END)

        timer = threading.Timer(limit, stop)
        timer.daemon = True
        timer.start()
        return run()

    pid = os.fork()
    if pid == 0:
        status: object = 1
        try:
            os.setsid()
            status = run()
        except SystemExit as leave:
            status = leave.code
        except BaseException:
            traceback.print_exc()
        if status is not None and not isinstance(status, int):
            print(status, file=sys.stderr)
            status = 1
        sys.stdout.flush()
        sys.stderr.flush()
        os._exit(status or 0)

    def end(leader: bool) -> None:
        if leader:  # by its number too: the group is there once the child has made it
            os.kill(pid, signal.SIGKILL)
        for _ in range(50):  # until none is left: on macOS a process being forked meanwhile escapes the first of them
            try:
                os.killpg(pid, signal.SIGKILL)
            except OSError:  # none is (EPERM: zombies alone, on macOS)
                break
            time.sleep(0.01)

    def stopped(number: int, _: object) -> None:
        end(True)
        os._exit(128 + number)

    for number in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(number, stopped)
    until = time.monotonic() + limit
    while time.monotonic() < until:
        done, status = os.waitpid(pid, os.WNOHANG)
        if done:
            end(False)
            return os.WEXITSTATUS(status) if os.WIFEXITED(status) else 128 + os.WTERMSIG(status)
        time.sleep(0.005)
    end(True)
    os.waitpid(pid, 0)
    print(line + "its children with it", flush=True)
    return DID_NOT_END


def main(argv: list[str]) -> int:
    if len(argv) < 3 or not argv[1].isdigit():
        print(__doc__, file=sys.stderr)
        return 2
    sys.argv = argv[2:] if len(argv) == 3 or not argv[2].endswith("sh") else argv[3:]  # the name a DID NOT END gives

    def run() -> int:
        status = subprocess.run(argv[2:]).returncode
        return status if status >= 0 else 128 - status

    return bounded(run, int(argv[1]))


if __name__ == "__main__":
    sys.exit(main(sys.argv))
