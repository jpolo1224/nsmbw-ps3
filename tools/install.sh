#!/bin/bash
# install.sh [disc|force]: puts the program (and with "disc", the game's files) on the Odin, unless a game is running there.
R=$(cd "$(dirname "$0")/.." && pwd); S=/storage/EAB4-B680/ARMSX3; G=$S/config/dev_hdd0/game/NSMBPS301
A() { "$HOME/Library/Android/sdk/platform-tools/adb" -P 5038 -s "${ODIN:-192.168.1.208:44687}" "$@"; }
A get-state >/dev/null || exit 1
last=$(A shell "tail -c 3000000 $S/cache/ARMSX3.log" | grep -aE "Quit with|Booting|SYS: Path: |Boot successful" | tail -1 | cut -c1-120); echo "last event: $last"
# a whole log without a single start: ARMSX3 was only just opened
[ -z "$last" ] && [ "$(A shell "stat -c %s $S/cache/ARMSX3.log" | tr -d '\r')" -lt 3000000 ] && last="Quit with nothing started yet"
if [ -n "$(A shell pidof com.armsx3)" ] && ! grep -q "Quit with" <<<"$last" && [ "$1" != force ]; then echo "NOT INSTALLED: a game looks open"; exit 1; fi
A shell "mkdir -p $G/USRDIR/disc"
[ "$1" = disc ] && { A push "$R/disc/E2/sys" "$R/disc/E2/files" "$G/USRDIR/disc/" 2>&1 | tail -1; }
# what the port starts a new Wii storage with, and Dolphin's free sound table
P=$R/ext/NSMBWiicompiled/runtime/assets
[ "$(A shell "ls $G/USRDIR/dsp_coef.bin $G/USRDIR/wii_bootstrap/shared2/wc24/misc.bin 2>/dev/null | wc -l" | tr -d ' \r')" = 2 ] || { A shell "mkdir -p $G/USRDIR/wii_bootstrap"; A push "$P/wii/shared2" "$G/USRDIR/wii_bootstrap/" 2>&1 | tail -1; A push "$P/dsp/dsp_coef.bin" "$G/USRDIR/dsp_coef.bin" 2>&1 | tail -1; }
A push "$R/out/pkg/PARAM.SFO" "$G/PARAM.SFO" 2>&1 | tail -1
A push "$R/art/ICON0.PNG" "$R/art/PIC1.PNG" "$G/" 2>&1 | tail -1
A push "$R/out/vtx_spu.elf" "$G/USRDIR/vtx_spu.elf" 2>&1 | tail -1
A push "$R/out/EBOOT.BIN" "$G/USRDIR/EBOOT.BIN" 2>&1 | tail -1
a=$(A shell "md5sum $G/USRDIR/EBOOT.BIN" | cut -d' ' -f1); b=$(md5 -q "$R/out/EBOOT.BIN"); [ "$a" = "$b" ] && echo "installed $a" || echo "MISMATCH $a $b"
