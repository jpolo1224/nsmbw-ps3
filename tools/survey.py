"""survey.py: what kinds of instructions the game's code is made of, and what the PS3's processor does differently"""
import struct, sys, collections
from pathlib import Path
C = Path(__file__).resolve().parent.parent / 'ext/NSMBWiicompiled/NSMBW-Versions/E2'
def dol(p):
    b = p.read_bytes(); w = struct.unpack('>54I', b[:216])
    return [b[w[i]:w[i] + w[36 + i]] for i in range(7) if w[36 + i]]
def rel(p):
    b = p.read_bytes(); n, at = struct.unpack('>II', b[0xC:0x14]); out = []
    for i in range(n):
        o, s = struct.unpack('>II', b[at + 8 * i:at + 8 * i + 8])
        if o & 1: out.append(b[o & ~1:(o & ~1) + s])
    return out
LOADS = {32, 33, 34, 35, 40, 41, 42, 43, 46, 48, 49, 50, 51, 36, 37, 38, 39, 44, 45, 47, 52, 53, 54, 55}
X31 = {23: 'mem', 55: 'mem', 87: 'mem', 119: 'mem', 279: 'mem', 311: 'mem', 343: 'mem', 375: 'mem', 151: 'mem', 183: 'mem', 215: 'mem', 247: 'mem', 407: 'mem', 439: 'mem', 535: 'mem', 567: 'mem', 599: 'mem', 631: 'mem', 663: 'mem', 695: 'mem', 727: 'mem', 759: 'mem', 983: 'mem', 534: 'mem', 662: 'mem', 790: 'mem', 918: 'mem', 20: 'mem', 150: 'mem',
       10: 'carry', 138: 'carry', 202: 'carry', 234: 'carry', 8: 'carry', 136: 'carry', 200: 'carry', 232: 'carry', 792: 'carry', 824: 'carry',
       83: 'system', 146: 'system', 595: 'system', 210: 'system', 659: 'system', 242: 'system', 371: 'timebase', 470: 'cache', 54: 'cache', 86: 'cache', 278: 'cache', 246: 'cache', 1014: 'cache', 982: 'cache', 598: 'same', 339: 'spr', 467: 'spr', 144: 'same', 19: 'same', 512: 'other'}
n = collections.Counter(); size = {}
for name, parts in [('main', dol(C / 'main.dol'))] + [(p.stem, rel(p)) for p in sorted(C.glob('*.rel'))]:
    size[name] = sum(map(len, parts))
    for t in parts:
        for (w,) in struct.iter_unpack('>I', t[:len(t) & ~3]):
            op, x = w >> 26, w >> 1 & 0x3FF; ra = w >> 16 & 31
            if op in LOADS: k = 'mem: off the stack pointer' if ra == 1 else 'mem: small data (r2, r13)' if ra in (2, 13) else 'mem: other'
            elif op in (56, 57, 60, 61): k = 'paired: load and store'
            elif op == 4: k = 'paired: load and store' if (x & 63) in (6, 7, 38, 39) or x in (6, 7) else 'cache' if x == 1014 else 'paired: arithmetic'
            elif op in (12, 13, 8): k = 'carry'
            elif op == 16 or op == 18: k = 'branch and call'
            elif op == 19: k = {16: 'return', 528: 'jump through a register', 50: 'system'}.get(x, 'same')
            elif op == 31: k = X31.get(x, X31.get(x & 511, 'same')); k = 'mem: other' if k == 'mem' else k
            elif op in (59, 63): k = 'float'
            elif op in (7, 10, 11, 14, 15, 20, 21, 23, 24, 25, 26, 27, 28, 29): k = 'same'
            elif w == 0: k = 'padding'
            else: k = 'not code (%d)' % op if op not in (17,) else 'system'
            n['not code' if k.startswith('not code') else k] += 1
t = sum(n.values()) - n['padding']
print({k: '%.2f MB' % (v / 1e6) for k, v in size.items()}, 'all %.2f MB, %d instructions' % (sum(size.values()) / 1e6, t))
for k, v in n.most_common(): print('%6.2f%%  %8d  %s' % (100 * v / t, v, k))
