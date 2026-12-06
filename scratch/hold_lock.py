"""QB-1283 round 59 (d3, d6): hold an fcntl lock on <file> -- the kind apt takes on its lists lock -- for <seconds>, so
that an apt-get update of the lab meets a held lock. Prints "held" once the lock is taken.
    python3 hold_lock.py <file> <seconds>"""
import fcntl
import sys
import time

with open(sys.argv[1], "a+") as f:
    fcntl.lockf(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
    print("held", flush=True)
    time.sleep(float(sys.argv[2]))
