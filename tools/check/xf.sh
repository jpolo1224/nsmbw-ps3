#!/bin/bash
# xf.sh [commit]: the matrix memories after many loads, by the vector code as it is (gx_state.c: xf_places) and by the code
# as it was, word by word: contents, what is marked for the graphics chip (at least that) and whether a change was told have to agree
cd "$(dirname "$0")/../.."; O=out/check; mkdir -p $O; S='s/static inline/static/;s/vector unsigned char/VB/g;s/const vector unsigned int/const VU/g;s/vector unsigned int/VU/g;s/vec_splat_u32(0)/VU{}/g'
sed -n '/^static inline void xf_places(/,/^}/p' ps3/gx/src/core/gx/gx_state.c | sed "$S" > $O/xf-now.inc
sed -n '/^static const u8 \*xf_row(/,/^}/p' ps3/gx/src/core/gx/gx_state.c | sed "$S" > $O/xf-row.inc
sed -n '/^typedef float VF/,/^static VF vec_ctf/p' tools/check/small.cpp | sed -e '$d' -e '/^static u8 mem/d' > $O/shim.inc
clang++ -std=c++17 -O1 -w -D__ALTIVEC__ -o $O/xf tools/check/xf.cpp && $O/xf ${1:-3000000}
