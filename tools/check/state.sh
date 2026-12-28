#!/bin/bash
# state.sh [commit]: the pixel registers after 300,000 writes, by the code as it is and as it was: every step has to agree
cd "$(dirname "$0")/../.."; O=$PWD/out/check; rm -rf $O/was; mkdir -p $O/was; git archive ${1:-356cde0} ps3/gx/src | tar x -C $O/was
for k in now was; do D=$([ $k = now ] && echo ps3/gx/src || echo $O/was/ps3/gx/src); F=-DTEV_LAST
  clang -w -O1 -g -DGX_HOST $F -include stddef.h -I$D -I$D/core/gx -I$D/common -o $O/state-$k tools/check/state.c tools/check/state_rest.c $D/core/gx/gx_state.c $D/core/gx/bp.c || exit 1; done
$O/state-now 300000 > $O/now.txt & $O/state-was 300000 > $O/was.txt; wait
cmp $O/now.txt $O/was.txt && echo "all steps agree"
