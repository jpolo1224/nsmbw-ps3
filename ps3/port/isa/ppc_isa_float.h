#pragma once
#include "ppc_isa_context.h"
#include <cstring>
// Two floats side by side in the bits of a double: only the copied camera code keeps them like this.
inline uint32_t PpcBitCastToU32Inline(float v) { uint32_t r; std::memcpy(&r, &v, 4); return r; }
inline float PpcBitCastToFloatInline(uint32_t v) { float r; std::memcpy(&r, &v, 4); return r; }
inline float PpcForceSingleValueInline(double v) { return static_cast<float>(v); }
inline double PpcFmulsInline(double a, double c) { return static_cast<double>(static_cast<float>(a * c)); }
inline double PpcPackPairedInline(float a, float b) { PPC_FPR r; r.paired.ps0 = a; r.paired.ps1 = b; return r.d; }
inline float PpcGetPs0Inline(double v) { PPC_FPR r; r.d = v; return r.paired.ps0; }
inline float PpcGetPs1Inline(double v) { PPC_FPR r; r.d = v; return r.paired.ps1; }
inline double PPC_PsFromScalarInline(double v) { return PpcPackPairedInline(static_cast<float>(v), static_cast<float>(v)); }
inline double PpcBitCastToDoubleInline(uint64_t v) { double r; std::memcpy(&r, &v, 8); return r; }
inline uint32_t PPC_FprLowWordInline(double v) { uint64_t r; std::memcpy(&r, &v, 8); return static_cast<uint32_t>(r); }
