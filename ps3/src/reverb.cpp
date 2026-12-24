#include "abi_bridge.h"
#include "hle_stubs.h"
#include "memory.h"
#include "ps3_runtime.h"
#include <altivec.h>
#include <cstdint>
#undef vector
#undef pixel
#undef bool

#define AT(address) (*reinterpret_cast<uint32_t*>(MemoryInline::GetPointerFast(uint32_t(address), 4)))
#define FL(address) (*reinterpret_cast<float*>(MemoryInline::GetPointerFast(uint32_t(address), 4)))
namespace {
typedef __vector signed int VI;
typedef __vector float VF;
// four at a time: from a whole number to a float and back, one at a time has to go through memory
inline void to_floats(float* to, const uint32_t* a, const uint32_t* b) {
    alignas(16) int sum[96]; const int* from = reinterpret_cast<const int*>(a);
    if (b || (uintptr_t(a) & 15)) { for (int k = 0; k < 96; k++) sum[k] = int(b ? a[k] + b[k] : a[k]); from = sum; }
    for (int k = 0; k < 96; k += 4) vec_st(vec_ctf(vec_ld(0, from + k), 0), 0, to + k);
}
inline void to_whole(uint32_t* to, const float* from, float by) {
    alignas(16) float x[96]; alignas(16) int y[96];
    for (int k = 0; k < 96; k += 4) { const float a = from[k] * by, b = from[k + 1] * by, c = from[k + 2] * by, d = from[k + 3] * by; x[k] = a; x[k + 1] = b; x[k + 2] = c; x[k + 3] = d; }
    int* const o = uintptr_t(to) & 15 ? y : reinterpret_cast<int*>(to);
    for (int k = 0; k < 96; k += 4) vec_st(vec_cts(vec_ld(0, x + k), 0), 0, o + k);
    if (o == y) for (int k = 0; k < 96; k++) to[k] = uint32_t(y[k]);
}
}
#include "reverb.inc"

extern "C" void NsmbwReverb_801A39C0(CpuContext* ctx) {
    const uint32_t own = ctx->gpr[2];
    reverb(ctx->gpr[3], ctx->gpr[4], FL(own - 20804), FL(own - 20800), FL(own - 20796), FL(own - 20792));
}
PPC_NATIVE_OVERRIDE_VOID(801A39C0, NsmbwReverb_801A39C0, (CpuContext* ctx), (ctx));
