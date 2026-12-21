"""Build the loopback client for an independent count of a warmed write."""
import json
import os
import shlex
import subprocess as sp
import sys
from pathlib import Path

here = Path(__file__).resolve().parent
target = 'qb-io-test-system-tcp-socket-loopback'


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


build = Path(sys.argv[1]).resolve()
for level in ['-O2', '-O3']:
    compile_client(build, level)
    for client in ('OnePlain', 'AllPlain'):
        env = dict(os.environ, P31_CLASS=client.lower(), PROBE_CLASS=client, TAG=sys.argv[2] + level,
                   P31_PHASE=os.environ.get('PROBE_PHASE', 'write'), P31_N='4')
        sp.run(['gdb', '-batch', '-nx', '-x', str(here / 'step.py'), str(build / 'client')],
               cwd=build / 'bin/tests', env=env, check=True, timeout=100)
