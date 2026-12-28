#!/bin/bash
# places.sh: does every change of matrices and colours move the counter that shared draws look at? On this computer
cd "$(dirname "$0")/../.."; mkdir -p out/check; D=ps3/gx/src
clang -w -O1 -DGX_HOST -DTEV_LAST -include stddef.h -I$D -I$D/core/gx -I$D/common -o out/check/places tools/check/places.c tools/check/state_rest.c $D/core/gx/gx_state.c $D/core/gx/bp.c && out/check/places
