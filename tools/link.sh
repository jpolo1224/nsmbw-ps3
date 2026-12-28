#!/bin/bash
# link.sh <folder with the objects and the toolkit from the build> [disc]: the program with the game's
# code from your own disc. Stays on this computer.
set -e
R=$(cd "$(dirname "$0")/.." && pwd); I=$1; DISC=${2:-$R/disc/E2}; B=$R/tools-local/ppu/bin/powerpc64-ps3-elf; O=$R/out/link; L=$O/toolkit/lib
rm -rf "$O"; mkdir -p "$O/o" "$O/toolkit"
for a in "$I"/objs-*/objs.tgz; do tar xzf "$a" -C "$O/o"; done
tar xzf "$I/toolkit/toolkit.tgz" -C "$O/toolkit"
for f in "$O"/o/*.o; do "$B-objcopy" -O binary -j .hle_list "$f" "$O/one.bin" 2>/dev/null && [ -s "$O/one.bin" ] && cat "$O/one.bin"; rm -f "$O/one.bin"; done > "$O/hle.bin"
echo "$(($(stat -f %z "$O/hle.bin") / 4)) functions of ours"
python3 -I "$R/tools/our_calls.py" "$R/ext/NSMBWiicompiled" "$R/ps3/version" "$R/ps3/src" > "$O/ours.txt"
bash "$R/tools/game_object.sh" "$DISC" "$O/hle.bin" "$O/ours.txt" | grep -E "tables|traps|places"
LIBS="-lstdc++ -lc -lm -lrt -lrsx -lgcm_sys -lio -laudio -lnetctl -lnet -lsysmodule -lsysutil -lz -llv2 -lsysbase -lsysfs -lgcc"
# The C++ library sets up its streams first of all, before the toolkit has set up memory and system calls: let it wait
( cd "$O" && "$B-ar" x "$L/libstdc++.a" globals_io.o && for c in $("$B-objdump" -h globals_io.o | grep -oE "\.ctors\.[0-9]+"); do "$B-objcopy" --rename-section "$c=.ctors.60000" globals_io.o; done && mv globals_io.o o/ )
# The toolkit's glob() setup asks for memory, and has the same turn as the C library's lock setup, which has to come first
( cd "$O" && "$B-ar" x "$L/librt.a" globfile.o && "$B-objcopy" --rename-section .ctors.65430=.ctors.65000 globfile.o && mv globfile.o o/ )
SPRX=; [ -f "$L/lv2-sprx.o" ] && SPRX=$L/lv2-sprx.o
# The game's code comes first: it then lies at the same address in every build, and an emulator keeps what it compiled of it
sed 's/\*(\.text \.stub \.text\.\* \.gnu\.linkonce\.t\.\*)/KEEP (*(.text.game)) &/' "$L/lv2.ld" > "$O/game.ld"; grep -q 'KEEP (\*(.text.game))' "$O/game.ld"
link() { "$B-ld" --no-demangle --eh-frame-hdr --wrap=fopen --wrap=rename --wrap=__librt_readdir_r --wrap=_ZNSt10filesystem9copy_fileERKNS_7__cxx114pathES3_NS_12copy_optionsERSt10error_code -T "$O/game.ld" -Map "$O/nsmbw.map" -o "$R/out/nsmbw.elf" "$L/lv2-crti.o" "$L/crtbegin.o" "$L/lv2-crt0.o" "$O"/o/*.o "$R/out/game/game.o" $1 -L"$L" \
  --start-group $LIBS --end-group "$L/crtend.o" "$L/lv2-crtn.o" $SPRX > "$O/link.log" 2>&1; }
problems() { grep -oE "undefined reference to .*|cannot find .*|relocation truncated.*|multiple definition of [^;]*" "$O/link.log" | sort | uniq -c | sort -rn || true; }
link || true
problems > "$O/missing.txt"
grep -oE "undefined reference to .*" "$O/missing.txt" | sed -E "s/.*\`(.*)'.*/\1/" | sed 's/^\.//' | sort -u > "$O/names.txt" || true
grep -v "undefined reference" "$O/missing.txt" || true
# A stand-in can only return a number: one for a function that returns a text or a path would hand out garbage
if grep "B5cxx11" "$O/names.txt"; then echo "these have to be written first"; exit 1; fi
# What has no PS3 version yet: functions that say so in the log once and return 0, and empty data
python3 -I - "$O/names.txt" > "$O/missing.s" <<'P'
import sys
data = lambda n: n.startswith(('g_', '_ZTV', '_ZTI', '_ZTT', '_ZTS')) or n == '__dso_handle'
names = [l.strip() for l in open(sys.argv[1]) if l.strip()]
for i, n in enumerate(names):
    if data(n): print(f'\t.section ".bss.missing","aw",@nobits\n\t.align 4\n\t.globl {n}\n{n}:\n\t.space 512'); continue
    print(f'\t.section ".opd","aw"\n\t.align 3\n\t.globl {n}\n{n}:\n\t.quad .Lm{i}, .TOC.@tocbase, 0')
    print(f'\t.section ".rodata.missing","a"\n.Ln{i}:\n\t.asciz "{n}"')
    print(f'\t.section ".text.missing","ax"\n\t.align 2\n.Lm{i}:\n\tlis 3, .Ln{i}@h\n\tori 3, 3, .Ln{i}@l\n\tclrldi 3, 3, 32\n\tb .Lgo')
print('''	.section ".text.missing","ax"
.Lgo:
	mflr 0
	std 0, 16(1)
	stdu 1, -112(1)
	bl .ps3_missing
	nop
	li 3, 0
	addi 1, 1, 112
	ld 0, 16(1)
	mtlr 0
	blr''')
P
echo "$(wc -l < "$O/names.txt") pieces without a PS3 version"
"$B-as" -mcell -a64 -o "$O/missing.o" "$O/missing.s"
link "$O/missing.o" || true
problems | tee "$O/left.txt" | head -20
[ -s "$O/left.txt" ] && exit 1
tail -3 "$O/link.log"
"$B-size" "$R/out/nsmbw.elf"
grep -qE "0x0*10280 +ps3_game_code" "$O/nsmbw.map" || { echo "the game's code lies elsewhere than CODE_AT in tools/lift/lift.h says"; exit 1; }
python3 -I "$R/tools/ctors.py" "$R/out/nsmbw.elf"
"$B-objcopy" --strip-debug "$R/out/nsmbw.elf" "$O/small.elf"
python3 -I "$R/tools/finish.py" "$O/small.elf" "$R/out/game/tables.bin" "$R/out/EBOOT.BIN"
