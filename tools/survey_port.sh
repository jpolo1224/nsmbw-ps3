#!/bin/bash
# How much of the PC port's system code the compiler takes with our headers. Mac or PS3 toolchain (CXX).
R=$(cd "$(dirname "$0")/.." && pwd); P=$R/ext/NSMBWiicompiled; O=$R/build/survey
rm -rf "$O"; mkdir -p "$O/err"; cp -R "$P/runtime/include" "$O/include"; cp -R "$R"/ps3/port/* "$O/include/"
mkdir -p "$O/include/aurora"; cp "$P/aurora-main/include/aurora/env.hpp" "$O/include/aurora/"
python3 -I "$R/tools/patch_port.py" "$P" "$O/include"
export CXX=${CXX:-clang++} O P
export F="-std=gnu++20 -fsyntax-only -w -DNSMBW_VERSION_TABLES -DNSMBW_VERSION_E2 -DNSMBW_PRODUCT=1 -DTARGET_PS3=1 -DTARGET_PC=1 -I$O/include -I$R/ps3/version -I$P/runtime/src -I$P/runtime/src/hle -I$P/projects/nsmbw/native -I$O/include/aurora_include -I$P/aurora-main/include -I$P/runtime/third_party/toml11 -I$P/runtime/third_party/toml11/include -I$P/runtime/third_party/libco -I$P/runtime/third_party $EXTRA"
one() { n=${1#$P/}; e=$O/err/${n//\//_}.txt; if $CXX $F -c "$1" 2> "$e"; then echo "OK $n"; rm "$e"; else echo "FAIL $n $(grep -c 'error:' "$e")"; fi; }
export -f one
find "$P/runtime/src" "$P/projects/nsmbw/native" -name '*.cpp' | grep -vE '/product/|_diag\.cpp|/net/|riivolution|recomp_mod|crash|flat_memory|page_table|ppc_helpers|launcher|settings_overlay|wup028|wizard|fault|main\.cpp|host_cpu|runtime/src/(abi_bridge|memory|fpu_helpers|system_bridge|audio_backend)\.cpp' | sort | xargs -P "${JOBS:-8}" -I{} bash -c 'one {}' > "$O/result"
echo "$(grep -c ^OK "$O/result") of $(wc -l < "$O/result") files pass"
cat "$O"/err/*.txt | grep -hoE "(fatal )?error: .*" | sort | uniq -c | sort -rn | head -${TOP:-45}
