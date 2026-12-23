#!/bin/bash
# game_object.sh <disc> [hle.bin]: the game's code from your own disc as an object file for the linker. Stays on this computer.
set -e
R=$(cd "$(dirname "$0")/.." && pwd); O=$R/out/game; mkdir -p "$O"
"$R/out/liftx" "$1" "$O" $2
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
S
"$R"/tools-local/ppu/bin/powerpc64-ps3-elf-as -mcell -a64 -o "$O/game.o" "$O/game.s"
"$R"/tools-local/ppu/bin/powerpc64-ps3-elf-size "$O/game.o"
