#!/usr/bin/env python3
# events.py <trace.bin> <map.bin> <image.bin> <out.ev> [the recorder's map.bin]: a recording of the game (ps3/src/runtime.cpp) as tools/ahead.cpp wants it: kind (0 load,
# 1 store, 2 asked for already, 3 a line of code), the instruction's place (0: one that cannot ask for more), address, tenths of a cycle before it
import sys, struct, array, bisect
T, M, D, O = sys.argv[1:5]; t = array.array('I'); t.frombytes(open(T, 'rb').read()); t.byteswap(); n = len(t) - 1; at = t[0] // 4; w = t[1 + at:] + t[1:1 + at]
m = array.array('I'); m.frombytes(open(M, 'rb').read()); m.byteswap(); d = open(D, 'rb').read()   # the game's memory with every module in its place (LIFT_IMAGE)
W = array.array('I'); W.frombytes(open(M[:-7] + 'words.bin', 'rb').read()); W.byteswap()
def ins(a): return struct.unpack_from('>I', d, a - 0x80000000)[0]
E = len(m) // 2; lead = [i for i in range(E) if m[2 * i + 1] & 1] + [E]; num = {m[2 * i]: k for k, i in enumerate(lead[:-1])}; known = {}
def block(a):
    if a not in num: return None
    k = num[a]; i, e = lead[k], lead[k + 1]; f, l = m[2 * i + 1] & ~3, m[2 * e - 1] & ~3; l += 4 * W[e - 1]; acc = []; since = 0
    for q in range(i, e):
        p = m[2 * q]; x = ins(p); op = x >> 26; A = x >> 16 & 31; X = x >> 1 & 1023; since += 1; ok = 1 < A != 13 and A != 2
        if 32 <= op < 56 or op in (56, 57, 60, 61):
            if not A or A in (2, 13): continue
            store = op in (36, 37, 38, 39, 44, 45, 47, 52, 53, 54, 55, 60, 61); hook = ok and op in (32, 33, 34, 35, 40, 41, 42, 43, 48, 49, 50, 51, 56, 57)
        elif op == 31 and (X & 31 == 23 or X == 1014): store = X in (151, 183, 215, 247, 407, 439, 663, 695, 727, 759, 983, 1014); hook = ok and X in (23, 87, 279, 343, 535, 599)
        else: continue
        acc.append((int(store), p if hook else 0, since * 22)); since = 0
    return range(0x10000000 + f >> 7, (0x10000000 + max(l, f + 4) - 1 >> 7) + 1), acc, since * 22
# a program that records has longer code: given its own map as well, what it asks for of its code is put where <map.bin> has it
theirs = {}
if len(sys.argv) > 5: r = array.array('I'); r.frombytes(open(sys.argv[5], 'rb').read()); r.byteswap(); theirs = {r[2 * i + 1] & ~3: m[2 * i + 1] & ~3 for i in range(E - 1, -1, -1)}
o = array.array('I'); cur = None; k = 0; left = 0; odd = blocks = lost = 0
for x in w:
    if not x or x >> 24 == 0x7F: continue
    if 0xC0000000 <= x < 0xC2000000: h = (x ^ 0xC0000000) - 0x10280; o.extend((2, 0, 0x10000000 + theirs.get(h, h), left)); left = 0; continue      # its own code (CODE_AT in lift.h)
    if x >> 30 == 1: o.extend((2, 0, x ^ 0xC0000000, left)); left = 0; continue
    if not x >> 31:
        a = x | 0x80000000
        if a not in known: known[a] = block(a)
        if cur: left += cur[2]; odd += k < len(cur[1])
        cur = known[a]; k = 0; blocks += 1; lost += cur is None
        if cur:
            for l in cur[0]: o.extend((3, a, l, 0))
        continue
    if not cur or k >= len(cur[1]): odd += cur is not None; continue
    s, p, c = cur[1][k]; k += 1; o.extend((s, p, x, left + c)); left = 0
open(O, 'wb').write(o.tobytes()); print(O, blocks, 'blocks', lost, 'not known', odd, 'with other accesses than expected', len(o) // 4, 'events')
