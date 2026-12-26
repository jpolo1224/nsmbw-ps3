#!/bin/sh
# the tools that run on this computer
cd "$(dirname "$0")/../.." && mkdir -p out/lift
F="-std=c++17 -O2 -ffp-contract=off -Wall -Wno-parentheses"
clang++ $F -o out/liftx tools/lift/lift.cpp tools/lift/order.cpp tools/lift/main.cpp ps3/src/game_image.cpp & clang++ $F -o out/sim tools/lift/sim.cpp tools/lift/lift.cpp tools/lift/order.cpp ps3/src/game_image.cpp &
sed -e 's/vector unsigned int/VU/g' -e 's/__asm__ volatile("dcbz[^;]*;/memset(d, 0, 128);/' -e 's/^#include.*//' ps3/src/fast.cpp > out/lift/fast_host.inc
sed -e 's/vector float/Vec<float>/g; s/vector unsigned char/Vec<uint8_t>/g; s/vector unsigned int/Vec<unsigned>/g; s/vector signed int/Vec<int32_t>/g; s/vector signed short/Vec<int16_t>/g; s/vector signed char/Vec<int8_t>/g' \
    -e 's/reinterpret_cast<const signed char\*>/reinterpret_cast<const int8_t*>/; s/const signed char\* p/const int8_t* p/; s/const uint32_t s_\([a-z]*\)\[4\] __attribute__((aligned(16))) =/static const Words s_\1 __attribute__((aligned(16))) =/g; s/^#include.*//' ps3/src/fast_math.cpp > out/lift/fast_math_host.inc
clang++ -std=c++17 -O2 -ffp-contract=off -w -o out/fast tools/lift/fast.cpp tools/lift/lift.cpp tools/lift/order.cpp ps3/src/game_image.cpp & wait
