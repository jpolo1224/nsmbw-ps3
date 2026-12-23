// Forced into the PC port's files: what they expect of a C++ library and a compiler that the PS3's lack.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <setjmp.h>
#if defined(__PPU__)
#undef copysign
#undef fmax
#undef fmin
#undef llround
namespace std {
inline double copysign(double a, double b) { return __builtin_copysign(a, b); }
inline float copysign(float a, float b) { return __builtin_copysignf(a, b); }
inline double fmax(double a, double b) { return __builtin_isnan(a) || a < b ? b : a; }
inline float fmax(float a, float b) { return __builtin_isnan(a) || a < b ? b : a; }
inline double fmin(double a, double b) { return __builtin_isnan(a) || b < a ? b : a; }
inline float fmin(float a, float b) { return __builtin_isnan(a) || b < a ? b : a; }
inline long long llround(double v) { return static_cast<long long>(v < 0 ? v - 0.5 : v + 0.5); }
[[noreturn]] inline void _Exit(int code) { ::_Exit(code); }
}
inline uint32_t ps3_rotl(uint32_t v, uint32_t n) { n &= 31; return v << n | v >> (-n & 31); }
#define __builtin_rotateleft32 ps3_rotl
// lv2 has no signals to come back from
#define sigjmp_buf jmp_buf
#define sigsetjmp(buf, mask) setjmp(buf)
#define siglongjmp longjmp
#endif
