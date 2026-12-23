#!/bin/bash
# crash.sh: what the last run on the Odin left behind: our log, and where and how it stopped, with names.
R=$(cd "$(dirname "$0")/.." && pwd); S=/storage/EAB4-B680/ARMSX3; G=$S/config/dev_hdd0/game/NSMBPS301/USRDIR; O=$R/out/crash; mkdir -p "$O"
A() { perl -e 'alarm 40; exec @ARGV' "$HOME/Library/Android/sdk/platform-tools/adb" -P 5038 -s "${ODIN:-192.168.1.208:44687}" "$@"; }
A shell "head -c 400000 $G/log.txt; echo; echo ~~~~; tail -c 100000 $G/log.txt" > "$O/log.txt" & A shell "tail -c 3000000 $S/cache/ARMSX3.log" > "$O/armsx3.log" & A shell "tail -c 3000 $S/cache/TTY.log" > "$O/tty.txt" & wait
echo "== log ($(wc -l < "$O/log.txt") lines)"; head -${1:-25} "$O/log.txt" | cut -c1-200; echo ...; tail -${2:-45} "$O/log.txt" | cut -c1-200
echo "== console"; tail -8 "$O/tty.txt" | cut -c1-200
python3 -I - "$R" "$O/armsx3.log" <<'P'
import re, struct, subprocess, sys
R, p = sys.argv[1:]; s = open(p, errors='replace').read(); i = s.rfind('SYS: Path:'); s = s[max(i, 0):]
f = [m for m in re.finditer(r'.F \d:\d\d:\d\d.*', s)]
print('== stop'); print('\n'.join(m.group()[:230] for m in f[:3]) or 'none')
if not f: sys.exit()
c = s[:f[0].start()]; k = c.rfind("PPU[0x1000001]; State"); c = c[k:]
b = open(R + '/out/game/tables.bin', 'rb').read(); n = struct.unpack_from('>3I', b, 0); o = 12 + 4 * n[0] + 8 * n[1]
P = sorted((struct.unpack_from('>II', b, o + 8 * j)[::-1]) for j in range(n[2]))
sym = subprocess.run([R + '/tools-local/ppu/bin/powerpc64-ps3-elf-nm', R + '/out/nsmbw.elf'], capture_output=True, text=True).stdout
base = int(re.search(r'^([0-9a-f]+) . ps3_game_code$', sym, re.M).group(1), 16)
import bisect
def where(a):
    if base <= a < base + 0x800000: j = bisect.bisect_right(P, (a - base, 1 << 32)) - 1; return 'game %08X +0x%x (rewritten)' % (P[j][1], a - base - P[j][0])
    if 0x10000 <= a < 0xA00000: return subprocess.run([sys.executable, '-I', R + '/tools/where.py', R + '/out/nsmbw.elf', '%x' % a], capture_output=True, text=True).stdout.strip()[9:]
    if 0x80000000 <= a < 0x94000000: return 'the game\'s own memory'
    return ''
for r in ('CIA', 'LR', 'CTR'):
    m = re.search(r'^' + r + r': (0x[0-9a-f]+)', c, re.M)
    if m: print(r, m.group(1), where(int(m.group(1), 16)))
print(' '.join('%s=%s' % (a, v) for a, v in re.findall(r'^(r\d+) *: (0x[0-9a-f]+)', c, re.M)))
i = c.find('Call stack'); print('\n'.join(l + '  ' + where(int(l.split()[0], 16)) for l in c[i:].splitlines()[2:26] if l.startswith('0x')))
P
