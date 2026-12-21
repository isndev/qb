from collections import Counter
import json
import re
import subprocess as sp


def show_write_path(raw, build, level, variant, n):
    # Summarise the instructions executed in qb code and its callback.
    # Exclude inclusive call edges, which Callgrind records at the same PC.
    name = None
    edge = False
    costs = Counter()
    pcs = set()
    for line in raw.splitlines():
        if line.startswith("fn="):
            name = line[3:]
            if not (name.startswith("qb::") or name.endswith("ev_io_modify") or
                    "p31_hot_test::OnePlain" in name):
                name = None
        elif line.startswith("calls="):
            edge = True
        elif line.startswith("0x"):
            if name and not edge:
                addr, _, ir = line.split()
                costs[name] += int(ir)
                if int(ir) == n and ("OnePlain" in name or "stream<" in name):
                    pcs.add(int(addr, 16))
            edge = False
    short = {key: value // n for key, value in costs.items() if value >= n}
    print('TCP_COST', variant, level, json.dumps(short, sort_keys=True), flush=True)
    if not pcs:
        return
    dump = sp.check_output(['objdump', '-d', '--no-show-raw-insn',
                            '--start-address=' + hex(min(pcs)),
                            '--stop-address=' + hex(max(pcs) + 4), str(build / 'client')], text=True)
    path = []
    for line in dump.splitlines():
        m = re.match(r'\s*([0-9a-f]+):\s+([^<]*)', line)
        if m and int(m[1], 16) in pcs:
            path.append(m[2].strip().replace('\t', ' '))
    print('TCP_CODE', variant, level, json.dumps(path), flush=True)
