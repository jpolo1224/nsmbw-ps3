#!/usr/bin/env python3
# soon.py <map.bin> <image.bin> <by distance.txt> <codeahead.txt>: writes what tools/ahead.cpp (MANY=...) and tools/codeahead.cpp found into
# tools/lift/ahead.h (what is new, behind what is there) and tools/lift/soon.h. The map is the one of the build that was recorded.
import sys, re, struct, array, bisect, os
M, I, A, C = sys.argv[1:]; H = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'lift/')
im = open(I, 'rb').read(); w = lambda a: struct.unpack_from('>I', im, a - 0x80000000)[0]
m = array.array('I'); m.frombytes(open(M, 'rb').read()); m.byteswap(); W = array.array('I'); W.frombytes(open(M[:-7] + 'words.bin', 'rb').read()); W.byteswap(); E = len(m) // 2
lead = [i for i in range(E) if m[2 * i + 1] & 1] + [E]; num = {m[2 * i]: k for k, i in enumerate(lead[:-1])}
s = open(H + 'ahead.h').read(); have = {(int(a, 16), int(d)) for a, d in re.findall(r'\{0x([0-9A-Fa-f]{8})u, (-?\d+)\}', s)}; new = []; left = 0
for l in open(A):
    p, d = l.split(); p = int(p, 16); d = int(d); x = w(p); op = x >> 26; imm = (x & 0xFFFF) - ((x & 0x8000) << 1) if op < 56 else ((x & 0xFFF) ^ 0x800) - 0x800 if op < 58 else 0
    if (p, d) in have: continue
    if not -32000 < imm + d < 32000: left += 1; continue
    new.append((p, d))
i = s.rindex('}, ', 0, s.index('{0, 0}') if '{0, 0}' in s else len(s)) if False else s.rindex('}', 0, s.index('};', s.index('BY_DISTANCE'))) + 1
if new: rows = [', '.join('{0x%08Xu, %d}' % e for e in new[k:k + 8]) for k in range(0, len(new), 8)]
if new: open(H + 'ahead.h', 'w').write(s[:i] + ',\n    // the many small ones (MANY=64)\n    ' + ',\n    '.join(rows) + s[i:])
code = []; data = []
for l in open(C):
    f = l.split(); p = int(f[0], 16)
    if f[1] == 'look-up': data.append((p, int(f[2], 16))); continue
    k = num[int(f[1], 16)]; line = (0x10000000 + (m[2 * lead[k] + 1] & ~3) >> 7) + int(f[2]); inside = [q for q in range(lead[k], lead[k + 1]) if 0x10000000 + (m[2 * q + 1] & ~3) >> 7 == line]
    if inside: code.append((p, m[2 * inside[len(inside) // 2]]))      # the middle of what it has there: that stays in when everything moves a little
    else: left += 1
row = lambda v: ',\n    '.join(', '.join('{0x%08X, 0x%08X}' % e for e in v[k:k + 6]) for k in range(0, len(v), 6))
open(H + 'soon.h', 'w').write('''// What the game needs soon after a place it comes through: another piece of its code, or something that always lies at the same address
// (its own data, and the word where a jump through a register finds its new target). Found by tools/codeahead.cpp in recorded
// play and checked with other levels. A PS3 waits some 450 steps for a line of 128 bytes that is in none of its caches.
#pragma once
#include <cstdint>
namespace game { struct Soon { uint32_t at, what; };
constexpr Soon SOON_CODE[] = {
    %s};
constexpr Soon SOON_DATA[] = {
    %s};
}
''' % (row(code), row(data)))
print(len(new), 'by distance,', len(code), 'of code,', len(data), 'of data;', left, 'left out')
