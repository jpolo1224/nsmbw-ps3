#!/bin/bash
# own.sh <folder with powerpc64-ps3-elf-as>: own.S as words for the converter (own.inc), which then needs no assembler
cd "$(dirname "$0")"; T=$(mktemp -d); "$1/powerpc64-ps3-elf-as" -a64 -mregnames -maltivec -mcell -o $T/o own.S || exit 1
"$1/powerpc64-ps3-elf-objcopy" -O binary -j .text $T/o $T/b; "$1/powerpc64-ps3-elf-nm" -n $T/o > $T/n
python3 -I - $T <<'P' > own.inc
import struct, sys, re
t = sys.argv[1]; b = open(t + '/b', 'rb').read(); at = {'length': 0x801C14C0, 'direction': 0x801C1470, 'search': 0x802E1C88}
n = [(int(l.split()[0], 16), l.split()[2]) for l in open(t + '/n')]; n.sort()
print('// made of own.S by own.sh')
for (a, x), (e, _) in zip(n, n[1:]): print('{0x%08Xu, {%s}},  // %s' % (at[x], ', '.join('0x%08Xu' % w for w in struct.unpack('>%dI' % ((e - a) // 4), b[a:e])), x))
P
rm -r $T
