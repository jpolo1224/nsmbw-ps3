#!/bin/bash
# keep.sh: hands out the room for kept shapes six million times and counts what is written over while the RSX still reads it
set -e; cd "$(dirname "$0")/../.."; O=$(mktemp -d); F=ps3/gx/src/platform/ps3/spu_vtx.c
{ grep -E "^static u32 s_keep_at|^static enum \{ KEEP_FREE" $F; sed -n '/^u8 \*spu_vtx_keep_alloc/,/^void spu_vtx_init/p' $F | sed '$d'; } > "$O/keep.inc"
cc -O1 -w -I"$O" -o "$O/keep" tools/check/keep.c; "$O/keep" | tee "$O/out"; grep -q " 0 lines written over .* 0 other errors" "$O/out"
