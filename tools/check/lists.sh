#!/bin/bash
# lists.sh: the reader of the graphics commands (gx_front.cpp: parse) with what it remembers of display lists, against itself
# with nothing remembered, on made-up lists that change now and then: both have to hand over the same
cd "$(dirname "$0")/../.."; mkdir -p out/check; F=ps3/src/gx_front.cpp
{ sed -n '/^uint32_t bits(/,/^\/\/ Where the time of the slowest/p' $F; sed -n '/^bool joinable(/,/^uint32_t indices(/p' $F; sed -n '/^\/\/ A pixel register that holds this already/,/^volatile bool s_menu/p' $F | sed '$d'; } | grep -v '^uint64_t ticks()' | sed 's/mkw_sink_/sink./g' > out/check/lists.inc
clang++ -std=c++20 -O1 -g -w -o out/check/lists tools/check/lists.cpp && out/check/lists ${1:-3000}
