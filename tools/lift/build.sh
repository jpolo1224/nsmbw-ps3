#!/bin/sh
# the tools that run on this computer
cd "$(dirname "$0")/../.." && mkdir -p out/lift
F="-std=c++17 -O2 -ffp-contract=off -Wall -Wno-parentheses"
clang++ $F -o out/liftx tools/lift/lift.cpp tools/lift/main.cpp ps3/src/game_image.cpp & clang++ $F -o out/sim tools/lift/sim.cpp tools/lift/lift.cpp ps3/src/game_image.cpp & wait
