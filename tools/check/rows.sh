#!/bin/bash
# rows.sh [rows]: whole rows of indexed loads against single ones
cd "$(dirname "$0")/../.."; mkdir -p out/check; D=ps3/gx/src
clang -w -O1 -DGX_HOST -DTEV_LAST -include stddef.h -I$D -I$D/core/gx -I$D/common -o out/check/rows tools/check/rows.c tools/check/state_rest.c $D/core/gx/gx_state.c $D/core/gx/bp.c && out/check/rows ${1:-200000}
