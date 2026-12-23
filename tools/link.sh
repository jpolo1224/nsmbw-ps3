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
bash "$R/tools/game_object.sh" "$DISC" "$O/hle.bin" | grep -E "tables|traps"
link() { "$B-ld" -T "$L/lv2.ld" -Map "$O/nsmbw.map" -o "$R/out/nsmbw.elf" "$L"/lv2-crti.o "$L/crtbegin.o" "$L/lv2-crt0.o" "$O"/o/*.o "$R/out/game/game.o" $1 -L"$L" \
  --start-group -lstdc++ -lc -lm -lrt -lrsx -lgcm_sys -lio -laudio -lnetctl -lnet -lsysmodule -lsysutil -lz -llv2 -lgcc --end-group "$L/crtend.o" "$L/lv2-crtn.o" > "$O/link.log" 2>&1; }
link || true
grep -oE "undefined reference to .*|cannot find .*|relocation truncated.*|multiple definition of [^;]*" "$O/link.log" | sort | uniq -c | sort -rn > "$O/missing.txt" || true
echo "$(wc -l < "$O/missing.txt") different problems"; head -${SHOW:-60} "$O/missing.txt" | cut -c1-170
[ -s "$O/missing.txt" ] || "$B-size" "$R/out/nsmbw.elf"
