#!/bin/bash
# pkg.sh: makes out/nsmbw.pkg from the linked program. Runs only on the machine that has the game (see package.py).
# Needs PSL1GHT's tools/geohot/include/{keys,oddkeys}.h in tools-local/sign.
set -euo pipefail
R=$(cd "$(dirname "$0")/.." && pwd); B=$R/tools-local/ppu/bin/powerpc64-ps3-elf; X=$R/ext/NSMBWiicompiled; D=$R/build/pkg; ID=UP0001-NSMBPS301_00-0000000000000000
[ -d "$D" ] && mv "$D" "$(mktemp -d "${TMPDIR:-/tmp}/nsmbw-pkg-old.XXXXXX")/"
mkdir -p "$D/USRDIR/wii_bootstrap"
"$B-strip" -o "$R/build/stripped.elf" "$R/out/EBOOT.BIN"
printf '\x66' | dd of="$R/build/stripped.elf" bs=1 seek=7 conv=notrunc 2>/dev/null # strip forgets which system it is for
cp "$R/art/ICON0.PNG" "$R/art/PIC1.PNG" "$D/"
python3 -I "$R/tools/sfo.py" "$D/PARAM.SFO" NSMBPS301 "New Super Mario Bros. Wii"
cp "$R/out/vtx_spu.elf" "$X/runtime/assets/dsp/dsp_coef.bin" "$D/USRDIR/"
cp -R "$X/runtime/assets/wii/shared2" "$D/USRDIR/wii_bootstrap/"
T=$X/runtime/third_party
part() { printf '\n\n======== %s ========\n\n' "$1"; cat "$2"; }
{ echo "New Super Mario Bros. Wii for PS3. Source code: https://github.com/jpolo1224/nsmbw-ps3"
  part "This port, NSMBWiicompiled and WiiCompiled, and the renderer of mkwps3 by rooklz (GPL-3.0)" "$R/LICENSE"
  part "NSMBWiicompiled's notices" "$X/THIRD-PARTY-NOTICES.md"
  part "Texture packs: sms-pc-port and Sunshine for PS3" "$R/ps3/src/LICENSE.packs"
  part "PS3 compatibility code" "$R/ps3/compat/LICENSE"
  part "PSL1GHT and its RSX library" "$R/ps3/gx/src/librsx/LICENSE"
  part "toml11" "$T/toml11/LICENSE"; part "pugixml" "$T/pugixml/LICENSE.md"; part "Crypto++" "$T/cryptopp/License.txt"; part "libco" "$T/libco/LICENSE"
  part "Fluent Emoji" "$X/projects/nsmbw/assets/hud/LICENSE-fluentui-emoji.txt"; } > "$D/USRDIR/licenses.txt"
# nothing from the disc may ever ship as a file
if find "$D" -type f | sed "s|^$D/||" | grep -vxE 'ICON0.PNG|PIC1.PNG|PARAM.SFO|USRDIR/(vtx_spu.elf|dsp_coef.bin|licenses.txt|wii_bootstrap/shared2/wc24/[A-Za-z0-9_./]+)'; then echo "a file that doesn't belong in the package"; exit 1; fi
python3 -I "$R/tools/package.py" "$R/build/stripped.elf" "$D" "$ID" "$R/tools-local/sign" "$R/out/nsmbw.pkg"
python3 -I "$R/tools/package.py" read "$R/out/nsmbw.pkg" "$R/tools-local/sign"
md5 "$R/out/nsmbw.pkg"
