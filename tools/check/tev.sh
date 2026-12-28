#!/bin/bash
# tev.sh: a colour program's key as remembered for the registers (tev_program.c: tev_state_hash) against the key worked out
# afresh, and the colour that is carried by the corners against the one out of the floats, after many made-up registers
cd "$(dirname "$0")/../.."; mkdir -p out/check; D=ps3/gx/src; sed 's/^static u64 tev_state_hash_full/u64 tev_state_hash_full/' $D/video/rsx/tev_program.c > out/check/tev_program.c
clang -std=gnu11 -w -O1 -DGX_HOST -include stddef.h -I$D -I$D/core/gx -I$D/common -I$D/video/rsx -o out/check/tev tools/check/tev.c out/check/tev_program.c $D/core/gx/gx_state.c $D/core/gx/bp.c tools/check/state_rest.c -Wl,-undefined,dynamic_lookup && out/check/tev ${1:-400000}
