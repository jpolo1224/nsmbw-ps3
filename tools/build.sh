#!/bin/bash
# build.sh <N> <of>: our code and the PC port's for the PS3, as objects. The game's code is not here:
# it is added on the builder's own computer (tools/game_object.sh, tools/link.sh).
set -o pipefail
R=$(cd "$(dirname "$0")/.." && pwd); export P=$R/ext/NSMBWiicompiled O=$R/build; N=${1:-0}; OF=${2:-1}
mkdir -p "$O/o"; rm -rf "$O/include"; cp -R "$P/runtime/include" "$O/include"; cp -R "$R"/ps3/port/* "$O/include/"
mkdir -p "$O/include/aurora"; cp "$P/aurora-main/include/aurora/env.hpp" "$O/include/aurora/"
python3 "$R/tools/patch_port.py" "$P" "$O/include" || exit 1
CC=$(command -v ccache)
export CXX="$CC $PS3DEV/ppu/bin/ppu-g++" AS="$PS3DEV/ppu/bin/ppu-gcc"
LIM="-DLLONG_MAX=__LONG_LONG_MAX__ -DLLONG_MIN=-__LONG_LONG_MAX__-1LL -DULLONG_MAX=__LONG_LONG_MAX__*2ULL+1ULL"
export F="-std=gnu++20 -O2 -g1 -w -mcpu=cell -mminimal-toc -fno-strict-aliasing -fwrapv -ffp-contract=off -ffunction-sections -fdata-sections -DNDEBUG -DNSMBW_VERSION_TABLES -DNSMBW_VERSION_E2 -DNSMBW_PRODUCT=1 -DMKW_RUNTIME_PRODUCT_NSMBW -DTARGET_PS3=1 -DTARGET_PC=1 $LIM -include $R/ps3/compat/ps3compat.h -include $R/ps3/compat/ps3_mutex.hpp -include $R/ps3/compat/port_compat.hpp -I$R/ps3/compat -I$O/include/aurora_include -I$O/include -I$R/ps3/version -I$R/ps3/src -I$P/runtime/src -I$P/runtime/src/hle -I$P/projects/nsmbw/native -I$P/aurora-main/include -I$P/runtime/third_party/toml11 -I$P/runtime/third_party/libco -I$P/runtime/third_party -I$PSL1GHT/ppu/include -I$PS3DEV/portlibs/ppu/include"
{ find "$P/runtime/src" "$P/projects/nsmbw/native" -name '*.cpp' | grep -vE '/product/|_diag\.cpp|/net/|riivolution|recomp_mod|crash|flat_memory|page_table|ppc_helpers|launcher|settings_overlay|wup028|wizard|fault|main\.cpp|host_cpu|/hle/gx/|nsmbw_gx_|nsmbw_guest_ctor_hook|music_attenuation|ax_effects|runtime/src/(abi_bridge|memory|fpu_helpers|system_bridge|audio_backend)\.cpp'
  for m in menu_draw menu_art menu_text layout_patch title_biome hud_live death_counter course_records level_timer; do echo "$P/runtime/src/product/nsmbw_$m.cpp"; done
  ls "$R"/ps3/src/*.cpp "$R"/ps3/src/*.S "$R"/ps3/compat/*.c; find "$R/ps3/gx/src" -name '*.c'; } | sort | awk -v p="$N" -v n="$OF" '(NR-1)%n==p%n' > "$O/part"
one() { n=${1#$P/}; n=${n##*/ps3/}; o=$O/o/${n//\//_}.o
  case $1 in *.S) $AS -mcpu=cell -Wa,-mregnames -c "$1" -o "$o" 2> "$o.err";; */ps3/gx/*) case "$1" in *gx_render.c|*vertex_loader.c) V="-fno-tree-vectorize -fno-tree-slp-vectorize";; *) V=;; esac; $AS $V -std=gnu11 -mcpu=cell -mhard-float -maltivec -mabi=altivec -O3 -fcommon -fno-strict-aliasing -D__PS3__ -DNDEBUG -DLOG_LEVEL_COMPILED=3 -I"$R/ps3/gx" -I$PSL1GHT/ppu/include -I$PSL1GHT/ppu/include/rsx -I$PS3DEV/ppu/include -w -c "$1" -o "$o" 2> "$o.err";; *.c) $AS -O2 -mcpu=cell -w -include $R/ps3/compat/ps3compat.h -I"$R/ps3/compat" -I$PSL1GHT/ppu/include -c "$1" -o "$o" 2> "$o.err";; */product/*|*nsmbw_practice.cpp) $CXX $F -Dg_nsmbwCurrentSceneProfile=g_ps3Scene -I"$P/runtime/src/product" -c "$1" -o "$o" 2> "$o.err";; "$R"/ps3/src/*) $CXX ${F/-mminimal-toc/} -I"$P/runtime/src/product" -c "$1" -o "$o" 2> "$o.err";; *) $CXX $F -I"$P/runtime/src/product" -c "$1" -o "$o" 2> "$o.err";; esac \
  && echo "OK $n" || { echo "FAIL $n"; grep -m4 -E "rror:" "$o.err"; }; }
export -f one; export R
# (No -mminimal-toc for the renderer and our own code: with it every small function stores a register only to load it again at
# once, which a PS3 waits 40 cycles for.)
xargs -P "$(nproc)" -I{} bash -c 'one {}' < "$O/part" | tee "$O/result" | grep -v ^OK
echo "$(grep -c ^OK "$O/result") of $(wc -l < "$O/part") files"
! grep -q ^FAIL "$O/result"
