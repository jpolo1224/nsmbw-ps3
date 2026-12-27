#!/bin/bash
# game_object.sh <disc> [hle.bin]: the game's code from your own disc as an object file for the linker. Stays on this computer.
set -e
R=$(cd "$(dirname "$0")/.." && pwd); O=$R/out/game; mkdir -p "$O"
bash "$R/tools/lift/build.sh"  # always: one from another version makes code that does not fit the rest
"$R/out/liftx" "$1" "$O" $2 $3
cat > "$O/game.s" <<S
    .section ".text.game","ax"
    .align 7
    .globl ps3_game_code
ps3_game_code:
    .incbin "$O/code.bin"
    .section ".rodata.game","a"
    .align 4
    .globl ps3_game_tables
ps3_game_tables:
    .incbin "$O/tables.bin"
    .section ".data.game","aw"
    .align 3
    .globl ps3_game_calls
ps3_game_calls:                      /* filled by tools/finish.py */
    .space $(python3 -I -c "import struct,sys; print(8*struct.unpack('>3I',open(sys.argv[1],'rb').read(12))[2]+8)" "$O/tables.bin")
S
"$R"/tools-local/ppu/bin/powerpc64-ps3-elf-as -mcell -a64 -o "$O/game.o" "$O/game.s"
"$R"/tools-local/ppu/bin/powerpc64-ps3-elf-size "$O/game.o"
