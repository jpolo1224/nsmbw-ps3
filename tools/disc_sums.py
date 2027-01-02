#!/usr/bin/env python3
# disc_sums.py <folder of the extracted disc> > ps3/src/disc_sums.inc: for every file of the disc, a number for its name
# and a check number for what is in it, in the order of the first
import struct, sys, os
from multiprocessing import Pool
R = sys.argv[1]; l = open(R + '/sys/fst.bin', 'rb').read(); n = struct.unpack_from('>I', l, 8)[0]
def check(p):  # import.cpp has the same
    h = 0xCBF29CE484222325; M = (1 << 64) - 1
    with open(p, 'rb') as f:
        while True:
            b = f.read(1 << 20)
            if not b: break
            b += bytes(-len(b) % 8)
            for w in struct.unpack('>%dQ' % (len(b) // 8), b): h = ((h ^ w) * 0x100000001B3) & M
    return (h >> 32 ^ h) & 0xFFFFFFFF
if __name__ == '__main__':
    where = [R + '/sys/main.dol']; inside = [(n, R + '/files')]
    for i in range(1, n):
        a, _, s = struct.unpack_from('>III', l, 12 * i)
        while len(inside) > 1 and i >= inside[-1][0]: inside.pop()
        k = 12 * n + (a & 0xFFFFFF); p = inside[-1][1] + '/' + l[k:l.index(0, k)].decode('latin1')
        if a >> 24: inside.append((s, p)); where.append(None)
        else: assert os.path.getsize(p) == s, p; where.append(p)
    where = [p for p in where if p]
    with Pool(4) as pool: v = pool.map(check, where, 8)
    def name(p):  # import.cpp has the same
        h = 2166136261
        for c in p[len(R):].encode('latin1'): h = ((h ^ c) * 16777619) & 0xFFFFFFFF
        return h
    t = sorted((name(p), x) for p, x in zip(where, v)); assert len(set(a for a, _ in t)) == len(t)
    print('// made by tools/disc_sums.py from the US disc, revision 2'); print('const uint32_t SUMS[%d][2] = {' % len(t))
    for i in range(0, len(t), 6): print('    ' + ' '.join('{0x%08X, 0x%08X},' % x for x in t[i:i + 6]))
    print('};')
