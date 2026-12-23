#!/usr/bin/env python3
"""where.py <linked program> <address>...: the function each address lies in (from the function descriptors)."""
import struct, subprocess, sys, os, bisect
prog = sys.argv[1]; f = open(prog, 'rb').read(); u = lambda t, a: struct.unpack_from('>' + t, f, a)
B = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../tools-local/ppu/bin/powerpc64-ps3-elf-')
shoff, = u('Q', 0x28); n, = u('H', 0x3C)
S = [u('IIQQQQIIQQ', shoff + 64 * i) for i in range(n)]
def rd(v):
    for s in S:
        if s[1] == 1 and s[3] <= v < s[3] + s[5]: return u('Q', s[4] + v - s[3])[0]
opd = next(s for s in S if s[1] == 1 and s[3] and s[2] & 1 and rd(s[3]) and s[5] % 24 == 0 and 0x10000 <= rd(s[3]) < 0x10000000 and rd(s[3] + 8) == rd(s[3] + 32) and s[5] > 100000)
L = {}
for l in subprocess.run([B + 'nm', '-C', prog], capture_output=True, text=True).stdout.splitlines():
    p = l.split(' ', 2)
    if len(p) < 3 or not p[0]: continue
    v = int(p[0], 16)
    if opd[3] <= v < opd[3] + opd[5]: L.setdefault(rd(v), p[2])
    elif p[1] in 'tT': L.setdefault(v, p[2])
k = sorted(L)
for a in sys.argv[2:]:
    v = int(a, 16); i = bisect.bisect_right(k, v) - 1
    print('%08x %s +0x%x' % (v, L[k[i]] if i >= 0 else '?', v - k[i] if i >= 0 else 0))
