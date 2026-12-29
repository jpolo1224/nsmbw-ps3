#!/bin/bash
# again.sh [gx_render.c]: see again.c
set -e; cd "$(dirname "$0")/../.."; O=$(mktemp -d); F=ps3/gx/src/platform/ps3/spu_vtx.c; R=${1:-ps3/gx/src/video/rsx/gx_render.c}
{ grep -E "^static u32 s_keep_at|^static enum \{ KEEP_FREE" $F; sed -n '/^u8 \*spu_vtx_keep_alloc/,/^void spu_vtx_init/p' $F | sed '$d'; } > "$O/store.inc"
sed -n '/^static void kept_forget/,/^\/\* Which memory the shape is made of/p' "$R" | sed '$d' > "$O/again.inc"
cc -O1 -w -I"$O" -o "$O/again" tools/check/again.c; "$O/again"
