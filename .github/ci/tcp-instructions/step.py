"""Step one warmed loopback write in our test process from callback entry to return."""
import collections
import gdb
import json
import os

def run(command):
    return gdb.execute(command, to_string=True)

run("set pagination off")
run("set confirm off")
run("set disable-randomization off")
run("set print thread-events off")
run("set debuginfod enabled off")
run("set args --gtest_filter=P31Hot.Phase")
run("start")
kind = os.environ.get("PROBE_CLASS", "OnePlain")
symbol = ('qb::io::async::listener::RegisteredKernelEvent<qb::io::async::event::io, '
          'qb::io::async::io<p31_hot_test::' + kind + '> >::invoke()')
addr = int(gdb.parse_and_eval("&'" + symbol + "'"))
bp = gdb.Breakpoint("*" + hex(addr), internal=True)
bp.ignore_count = 2
run("continue")
assert int(gdb.parse_and_eval("$pc")) == addr
bp.delete()
arch = gdb.selected_frame().architecture()
arm = 'aarch64' in arch.name()
finish = int(gdb.parse_and_eval("$x30" if arm else "*(unsigned long*)$rsp"))
counts = collections.Counter()
body = []
for k in range(1200):
    pc = int(gdb.parse_and_eval("$pc"))
    if pc == finish:
        break
    frame = gdb.newest_frame()
    name = frame.name() or '?'
    counts[name] += 1
    if "syscall" not in name and not name.startswith("__"):
        body.append(arch.disassemble(pc, count=1)[0]['asm'].split(' <')[0])
    run("stepi")
else:
    raise RuntimeError("callback did not return")
print("TCP_STEPS", os.environ.get("TAG"), kind, k, json.dumps(counts,sort_keys=True), flush=True)
print("TCP_PATH", os.environ.get("TAG"), kind, json.dumps(body), flush=True)
run("continue")
assert int(gdb.parse_and_eval("$_exitcode")) == 0
