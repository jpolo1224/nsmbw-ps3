#pragma once
#include "ppc_isa_float.h"
#include "ppc_isa_memory.h"
// The game leaves the first quantization register at plain floats; the copied code uses no other.
template <uint32_t W, uint32_t I> inline void PPC_PsqStStackInline(CpuContext*, uint32_t address, double v) {
    static_assert(I == 0u);
    MemoryInline::Put(MemoryInline::At(address), PpcGetPs0Inline(v));
    if constexpr (W == 0u) MemoryInline::Put(MemoryInline::At(address + 4), PpcGetPs1Inline(v));
}
