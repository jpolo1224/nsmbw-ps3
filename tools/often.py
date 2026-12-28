#!/usr/bin/env python3
# often.py <out.bin> <list.txt>...: which pieces of the game's code ran in recorded play, for the converter (tools/lift/often.bin):
# a bit for each instruction of its code. The lists have an address and how often it ran, a line each; one that ran is enough.
import sys
b = bytearray((0x82800000 - 0x80004000) // 32 + 1); n = set()
for f in sys.argv[2:]:
    for l in open(f):
        a = int(l.split()[0], 16)
        if 0x80004000 <= a < 0x82800000: k = (a - 0x80004000) // 4; b[k // 8] |= 1 << k % 8; n.add(a)
open(sys.argv[1], 'wb').write(b); print(len(n), 'pieces')
