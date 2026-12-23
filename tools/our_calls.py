#!/usr/bin/env python3
"""our_calls.py <port> <ps3/version folder> <our sources>: the game's addresses that our code and the PC port's name, as
this version of the game has them. Those that are code can be jumped to from outside, which the game's own code can't show."""
import os, re, sys
port, version, ours = sys.argv[1:4]
R = [tuple(int(x.rstrip('u'), 0) for x in m) for m in re.findall(r'\{(0x[0-9A-Fa-f]+u), (0x[0-9A-Fa-f]+u), (-?\d+)\}', open(version + '/nsmbw_va_ranges.inc').read())]
found = set()
for top in (port + '/runtime/src', port + '/runtime/include', port + '/projects/nsmbw/native', ours):
    for d, _, names in os.walk(top):
        for n in names:
            if n.endswith(('.cpp', '.h', '.hpp')):
                s = re.sub(r'//[^\n]*', '', open(os.path.join(d, n), encoding='utf-8', errors='replace').read())
                for a in re.findall(r'NSMBW_VA(?:_HOOK)?\(\s*(0x[0-9A-Fa-f]{8})u?\s*\)', s): found.add(int(a, 16))
for a in sorted(found):
    for lo, hi, by in R:
        if lo <= a <= hi: print('%08X' % (a + by)); break
