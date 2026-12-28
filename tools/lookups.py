#!/usr/bin/env python3
# lookups.py <image.bin> <map.bin> <in.ev> <out.ev>: puts what a jump through a register costs into a recording from tools/events.py:
# kind 4, a load at the target's own place in the game's code, where its new address stands. Not where usual.h goes straight on.
import sys, re, os, struct, array
I, M, A, B = sys.argv[1:]; im = open(I, 'rb').read(); m = array.array('I'); m.frombytes(open(M, 'rb').read()); m.byteswap(); E = len(m) // 2
lead = [i for i in range(E) if m[2 * i + 1] & 1] + [E]; end = {}
for k in range(len(lead) - 1):
    a = m[2 * (lead[k + 1] - 1)]
    if struct.unpack_from('>I', im, a - 0x80000000)[0] in (0x4E800421, 0x4E800420): end[m[2 * lead[k]]] = a
us = {int(a, 16): int(b, 16) for a, b in re.findall(r'\{0x([0-9a-fA-F]{8}),\s*0x([0-9a-fA-F]{8})', open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'lift/usual.h')).read())}
e = array.array('I'); e.frombytes(open(A, 'rb').read()); o = array.array('I'); prev = None; new = True; n = 0
for i in range(0, len(e), 4):
    k, p, a, w = e[i:i + 4]
    if k == 3 and (p != prev or new):
        if prev in end and us.get(end[prev]) != p: o.extend((4, end[prev], p, w)); w = 0; n += 1
        prev = p; new = False
    elif k != 3: new = True
    o.extend((k, p, a, w))
open(B, 'wb').write(o.tobytes()); print(B, n, 'look-ups')
