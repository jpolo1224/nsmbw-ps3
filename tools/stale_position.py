#!/usr/bin/env python3
"""stale_position.py <elf>: functions that go on writing at the old place after the command buffer moved to its next block.
See ps3/gx/src/librsx/rsx_function_macros.h."""
import os, re, subprocess, sys
tool = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../tools-local/ppu/bin/powerpc64-ps3-elf-objdump')
fn, code = '', {}
for l in subprocess.run([tool, '-d', '--no-show-raw-insn', sys.argv[1]], stdout=subprocess.PIPE, universal_newlines=True).stdout.splitlines():
    m = re.match(r'[0-9a-f]+ <([^>]+)>:', l)
    if m: fn = m.group(1); code[fn] = []; continue
    m = re.match(r'\s*([0-9a-f]+):\s+(\S+)\s*(.*)', l)
    if m: code.setdefault(fn, []).append((int(m.group(1), 16), m.group(2), m.group(3)))
calls, bad = 0, []
for f, c in code.items():
    at = {x[0]: i for i, x in enumerate(c)}
    for i, (a, op, arg) in enumerate(c):
        if op != 'bl' or '<.rsxContextCallback>' not in arg: continue
        calls += 1; go = None
        for j in range(i + 1, min(i + 14, len(c))):  # where it goes on when the move worked
            if c[j][1].startswith('beq'): go = at.get(int(re.search(r'([0-9a-f]+) <', c[j][2]).group(1), 16)); break
            if c[j][1].startswith('bne'): go = j + 1; break
        fresh = False
        for _, o, r in c[go:go + 16] if go is not None else []:
            if o == 'lwz' and re.search(r',8\(r\d+\)$', r): fresh = True; break
            if o in ('stw', 'std', 'stfs'): break
        if not fresh: bad.append('%s+%x' % (f.lstrip('.'), a - c[0][0]))
print('%d calls, %d go on at the old place' % (calls, len(bad)))
for b in bad: print(' ', b)
