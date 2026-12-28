#!/bin/bash
# small.sh: the vector code that places small shapes (gx_render.c: small_format, small_put) against plain sums, on this computer
cd "$(dirname "$0")/../.."; mkdir -p out/check; F=ps3/gx/src/video/rsx/gx_render.c
sed -n '/^#define SMALL_CORNERS/,/^\/\* Nothing in the program may ask/p' $F | sed '$d' | sed -e 's/vector unsigned char/VB/g' -e 's/vector unsigned int/VU/g' -e 's/vector signed int/VI/g' -e 's/vector float/VF/g' -e '/extern u32 g_cp_generation/d' > out/check/small.inc
clang++ -std=c++17 -O1 -w -ffp-contract=off -o out/check/small tools/check/small.cpp && out/check/small ${1:-200000}
