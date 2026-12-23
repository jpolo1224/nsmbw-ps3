#!/bin/bash
# ci.sh <run>: waits for a build, links it with the game's code and installs it once no game is open on the Odin
R=$(cd "$(dirname "$0")/.." && pwd); cd "$R"; run=$1; D=out/ci3/$run
gh run watch "$run" -R jpolo1224/nsmbw-ps3 --exit-status >/dev/null 2>&1 || { echo "build failed"; gh run view "$run" -R jpolo1224/nsmbw-ps3 --log 2>/dev/null | grep -E "FAIL|error:" | cut -c1-220 | head -20; exit 1; }
mkdir -p "$D" && gh run download "$run" -R jpolo1224/nsmbw-ps3 -D "$D" || exit 1
cp "$D/spu/vtx_spu.elf" out/vtx_spu.elf || exit 1
bash tools/link.sh "$D" > out/link.txt 2>&1 || { echo "link failed"; tail -5 out/link.txt; exit 1; }
tail -1 out/link.txt; python3 -I tools/stale_position.py out/nsmbw.elf
for i in $(seq 1 120); do r=$(bash tools/install.sh 2>&1 | tail -1); case "$r" in installed*) echo "$r"; md5 -q out/EBOOT.BIN; exit 0;; esac; sleep 5; done; echo "$r"; exit 1
