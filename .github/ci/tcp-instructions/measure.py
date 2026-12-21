"""Measure instructions per TCP callback on two already configured qb builds."""
import json
import os
import re
import shlex
import subprocess as sp
import sys
from pathlib import Path

here = Path(__file__).resolve().parent
target = 'qb-io-test-system-tcp-socket-loopback'
builds = [Path(arg).resolve() for arg in sys.argv[1:]]
assert len(builds) == 2


def compile_client(build, level):
    entries = json.loads((build / 'compile_commands.json').read_text())
    [record] = [r for r in entries if r['file'].endswith('/tcp-socket-loopback.cpp')]
    args = shlex.split(record['command'])
    args = [level if a == '-O3' else a for a in args[:args.index('-o')]]
    assert level in args and '-DNDEBUG' in args
    args += ['-g', '-o', 'client.o', '-c', str(here / 'client.cpp')]
    print(shlex.join(args), flush=True)
    sp.run(args, cwd=build, check=True)
    link = sp.check_output(['ninja', '-t', 'commands', target], cwd=build, text=True)
    [line] = [l for l in link.splitlines() if ' -o bin/tests/' + target + ' ' in l]
    libs = shlex.split(line.split(' -o bin/tests/' + target + ' ', 1)[1].split(' &&')[0])
    assert 'lib/libqb-io.a' in libs and any('test' in lib and 'main' in lib for lib in libs)
    sp.run([args[0], level, '-DNDEBUG', '-Wl,--gc-sections', 'client.o', '-o', 'client', *libs],
           cwd=build, check=True)


from write_path import show_write_path


def count(build, kind, op, n):
    symbol = ('qb::io::async::listener::RegisteredKernelEvent<qb::io::async::event::io, '
              'qb::io::async::io<p31_hot_test::' + kind + '> >::invoke()')
    out = build / 'calls.cg'
    out.unlink(missing_ok=True)
    env = dict(os.environ, P31_CLASS=kind.lower(), P31_PHASE=op, P31_N=str(n))
    proc = sp.run(['valgrind', '--tool=callgrind', '--error-exitcode=98', '--dump-instr=yes',
                   '--compress-pos=no', '--compress-strings=no', '--callgrind-out-file=' + str(out),
                   str(build / 'client'), '--gtest_filter=P31Hot.Phase'],
                  cwd=build / 'bin/tests', env=env, text=True, capture_output=True, timeout=160)
    if proc.returncode or '[  PASSED  ] 1 test.' not in proc.stdout:
        raise RuntimeError(proc.stdout[-1600:] + proc.stderr[-1600:])
    raw = out.read_text()
    # A branch to a basic block inside invoke may also be attributed to
    # invoke. Only a call to the symbol's first instruction is a dispatch.
    nm = sp.check_output(['nm', '-C', '--defined-only', build / 'client'], text=True)
    [address] = re.findall(r'^([0-9a-f]+) \w ' + re.escape(symbol) + r'$', nm, re.M)
    entry = int(address, 16)
    edges = re.findall(r'^cfn=' + re.escape(symbol) +
                       r'\ncalls=(\d+) (0x[\da-f]+) [^\n]*\n\S+ \S+ (\d+)', raw, re.M)
    calls = [(int(k), int(cost)) for k, addr, cost in edges if int(addr, 16) == entry]
    actual = sum(k for k, _ in calls)
    if len(calls) != len(edges) or actual != n:
        print('ENTRY', build, kind, op, n, hex(entry), edges, flush=True)
    assert actual == n, (symbol, actual, n)
    total = sum(cost for _, cost in calls)
    assert total > n * 100
    if kind == 'OnePlain' and op == 'write' and n == 2000:
        show_write_path(raw, build, level, build.parent.name if build == builds[0] else os.environ.get('VARIANT', 'x48'), n)
    return total


for level in ['-O2', '-O3']:
    saved = here / ('base-' + level + '.json')
    cached = 'VARIANT' in os.environ
    values_330 = json.loads(saved.read_text()) if cached else {}
    for build in builds[1 if cached else 0:]:
        compile_client(build, level)
    for client in ('OnePlain', 'AllPlain'):
        for op in ('read1', 'read4', 'write'):
            values = []
            for build in builds:
                if build == builds[0] and cached:
                    values.append(values_330[client + op])
                    continue
                a, b = [count(build, client, op, n) for n in (1000, 2000)]
                assert b > a and (b - a) % 1000 == 0, (a, b)
                values.append((b - a) // 1000)
            values_330[client + op] = values[0]
            print('TCP_IR', level, client, op, *values, values[1] - values[0], flush=True)


    if not cached:
        saved.write_text(json.dumps(values_330))
