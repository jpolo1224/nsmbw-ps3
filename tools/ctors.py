#!/usr/bin/env python3
"""ctors.py <linked program>: stops the build if anything is set up before the toolkit's own system calls and memory."""
import os, struct, subprocess, sys
here = os.path.dirname(os.path.abspath(__file__)); f = open(sys.argv[1], 'rb').read(); u = lambda t, a: struct.unpack_from('>' + t, f, a)
o, = u('Q', 0x28); n, = u('H', 0x3C); S = [u('IIQQQQIIQQ', o + 64 * i) for i in range(n)]; names = S[u('H', 0x3E)[0]][4]
def rd(v):
    for s in S:
        if s[1] == 1 and s[3] <= v < s[3] + s[5]: return u('Q', s[4] + v - s[3])[0]
c = next(s for s in S if f[names + s[0]:].startswith(b'.ctors\0')); e = [x for x in u('%dQ' % (c[5] // 8), c[4]) if x not in (0, 2 ** 64 - 1)][::-1]
r = [l.split(' ', 1)[1].split(' +')[0] for l in subprocess.run([sys.executable, '-I', here + '/where.py', sys.argv[1]] + ['%x' % rd(x) for x in e], capture_output=True, text=True).stdout.splitlines()]
print('set up first:', ', '.join(r[:6]))
if set(r[:2]) != {'sbrk_init', '__syscalls_init'} or r[2] != 'init_metalock': sys.exit('the toolkit is not set up first')
