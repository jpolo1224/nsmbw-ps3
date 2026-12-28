// The game's matrix products and turns for a PS3 (see fast.cpp). The Wii calculates two floats at once and turns
// bytes into floats while it loads them; on a PS3 both take many steps through memory. The sums are the game's own, in its
// order, so that what comes out is the same to the last bit.
#ifndef FAST_TEST
#include "game_image.h"
#include "game_memory.h"
#include <altivec.h>
// This compiler makes a trip through memory of vec_splat (see VSPLAT in gx_render.c)
#undef vec_splat
#define vec_splat(v, n) __extension__ ({ vector float all_; __asm__("vspltw %0,%1,%2" : "=v"(all_) : "v"((vector float)(v)), "i"(n)); all_; })
#endif
#include <cstdint>
#include <cstring>

typedef vector float VF; typedef vector unsigned char VB; typedef vector signed int VI; typedef vector signed short VS; typedef vector signed char VC;
namespace {
inline VF load(uint32_t a) { const float* p = reinterpret_cast<const float*>(ram(a)); return (VF)vec_or(vec_lvlx(0, p), vec_lvrx(16, p)); }
inline void store(VF v, uint32_t a) { float* p = reinterpret_cast<float*>(ram(a)); if (a & 15) { vec_stvlx(v, 0, p); vec_stvrx(v, 16, p); } else vec_st(v, 0, p); }
inline float madd(float a, float b, float c) { return __builtin_fmaf(a, b, c); }
inline float msub(float a, float b, float c) { return __builtin_fmaf(a, b, -c); }
inline float nmadd(float a, float b, float c) { return -__builtin_fmaf(a, b, c); }
inline float nmsub(float a, float b, float c) { return -__builtin_fmaf(a, b, -c); }
const uint32_t s_last[4] __attribute__((aligned(16))) = {0, 0, 0, 0x3F800000u};
const uint32_t s_minus[4] __attribute__((aligned(16))) = {0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u};
inline VF constant(const uint32_t* p) { return (VF)vec_ld(0, reinterpret_cast<const unsigned int*>(p)); }
}

// a x b, three rows of four each
uint32_t fast_concat(uint32_t a, uint32_t b, uint32_t to) {
    const VF b0 = load(b), b1 = load(b + 16), b2 = load(b + 32), last = constant(s_last), none = constant(s_minus);
    const VF r0 = load(a), r1 = load(a + 16), r2 = load(a + 32);
    VF x0 = vec_madd(b0, vec_splat(r0, 0), none), x1 = vec_madd(b0, vec_splat(r1, 0), none), x2 = vec_madd(b0, vec_splat(r2, 0), none);
    x0 = vec_madd(b1, vec_splat(r0, 1), x0); x1 = vec_madd(b1, vec_splat(r1, 1), x1); x2 = vec_madd(b1, vec_splat(r2, 1), x2);
    x0 = vec_madd(b2, vec_splat(r0, 2), x0); x1 = vec_madd(b2, vec_splat(r1, 2), x1); x2 = vec_madd(b2, vec_splat(r2, 2), x2);
    x0 = vec_madd(last, vec_splat(r0, 3), x0); x1 = vec_madd(last, vec_splat(r1, 3), x1); x2 = vec_madd(last, vec_splat(r2, 3), x2);
    store(x0, to); store(x1, to + 16); store(x2, to + 32); return 0;
}

// The matrix that turns back; 0 when there is none
uint32_t fast_inverse(uint32_t m, uint32_t to, uint32_t) {
    const float a = at<float>(m), b = at<float>(m + 4), c = at<float>(m + 8), x = at<float>(m + 12), d = at<float>(m + 16), e = at<float>(m + 20), f = at<float>(m + 24), y = at<float>(m + 28);
    const float g = at<float>(m + 32), h = at<float>(m + 36), i = at<float>(m + 40), z = at<float>(m + 44);
    float k00 = msub(b, f, e * c), k01 = msub(c, d, f * a), k10 = msub(h, c, b * i), k11 = msub(i, a, c * g), k20 = msub(e, i, h * f), k21 = msub(f, g, i * d);
    float l0 = msub(d, h, e * g), l1 = msub(b, g, a * h), l2 = msub(a, e, b * d);
    const float det = madd(g, k00, madd(d, k10, a * k20));
    if (det == 0.0f) return 0;
    float r = 1.0f / det; r = nmsub(r, det * r, r + r);
    k20 *= r; k21 *= r; k10 *= r; k11 *= r; k00 *= r; k01 *= r; l0 *= r; l1 *= r; l2 *= r;
    const float t0 = nmadd(k00, z, madd(k10, y, k20 * x)), t1 = nmadd(k01, z, madd(k11, y, k21 * x)), t2 = nmadd(l2, z, madd(l1, y, l0 * x));
    at<float>(to) = k20; at<float>(to + 4) = k10; at<float>(to + 8) = k00; at<float>(to + 12) = t0;
    at<float>(to + 16) = k21; at<float>(to + 20) = k11; at<float>(to + 24) = k01; at<float>(to + 28) = t1;
    at<float>(to + 32) = l0; at<float>(to + 36) = l1; at<float>(to + 40) = l2; at<float>(to + 44) = t2;
    return 1;
}

// A turn as a matrix
uint32_t fast_turn(uint32_t to, uint32_t q, uint32_t) {
    const float x = at<float>(q), y = at<float>(q + 4), z = at<float>(q + 8), w = at<float>(q + 12);
    const float xx = x * x, yy = y * y, zz = z * z, zw = z * w, yw = y * w, xw = x * w;
    const float n = madd(z, z, xx) + madd(w, w, yy), i = 1.0f / n, s = i * nmsub(n, i, 2.0f) * 2.0f;
    const float p01 = madd(x, y, zw), m01 = msub(x, y, zw), p02 = madd(x, z, yw), p12 = madd(y, z, xw), m02 = nmsub(yw, 2.0f, p02), m12 = nmsub(xw, 2.0f, p12);
    const float d0 = madd(z, z, xx), d1 = zz + yy, d2 = xx + yy;
    at<float>(to) = nmsub(d1, s, 1.0f); at<float>(to + 4) = m01 * s; at<float>(to + 8) = p02 * s; at<float>(to + 12) = 0;
    at<float>(to + 16) = p01 * s; at<float>(to + 20) = nmsub(d0, s, 1.0f); at<float>(to + 24) = m12 * s; at<float>(to + 28) = 0;
    at<float>(to + 32) = m02 * s; at<float>(to + 36) = p12 * s; at<float>(to + 40) = nmsub(d2, s, 1.0f); at<float>(to + 44) = 0;
    return 0;
}
