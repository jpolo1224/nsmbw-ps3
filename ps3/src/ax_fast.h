// The sound mixer's inner loops for the PS3. A voice is taken as one run of samples instead of a ring of four that is written
// and read back for each one, and what goes to the many buses is done eight samples at a time. Bit for bit the same sound:
// the loops of the PC port stay for what is rare, and are what the eight at a time are compared with when the game starts.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#ifdef __ALTIVEC__
#include <altivec.h>
#undef vector
#undef pixel
#undef bool
#endif
void ps3_log(const char* format, ...);

namespace AxFast {
inline bool g_eight = false;
// For the log: what the mixer worked, and what the game waited for it, in the console's ticks
inline uint64_t g_worked = 0, g_waited = 0; inline uint32_t g_voices = 0;
inline uint64_t Now() {
#ifdef __PPU__
    uint64_t t; do __asm__ volatile("mftb %0" : "=r"(t)); while (!(t & 0xFFFFFFFFu)); return t;
#else
    return 0;
#endif
}
struct Clock { uint64_t& sum; uint64_t from = Now(); ~Clock() { sum += Now() - from; } };
inline int16_t Clamp(int64_t v) { return int16_t(v < -0x8000 ? -0x8000 : v > 0x7fff ? 0x7fff : v); }

// in: the four samples before, then the new ones; pos: where the first one lies, in 65536ths
inline void Polyphase(const int16_t* in, uint32_t pos, uint32_t ratio, const int16_t* coeffs, int16_t* out, uint32_t n) {
    for (uint32_t i = 0; i < n; i++, pos += ratio) {
        const int16_t *w = in + (pos >> 16), *c = coeffs + ((pos & 0xffffu) >> 9 << 2);
        out[i] = Clamp((int64_t(w[0]) * c[0] + int64_t(w[1]) * c[1] + int64_t(w[2]) * c[2] + int64_t(w[3]) * c[3]) >> 15);
    }
}
inline void Linear(const int16_t* in, uint32_t pos, uint32_t ratio, int16_t* out, uint32_t n) {
    for (uint32_t i = 0; i < n; i++, pos += ratio) {
        const int16_t* w = in + (pos >> 16); const int32_t f = pos & 0xffffu;
        out[i] = f ? int16_t((w[0] * (0x10000 - f) + w[1] * f) >> 16) : w[0];
    }
}
// Whether a volume stays between 0 and 1 all the way, or is exactly 1
inline bool Plain(uint16_t volume, uint16_t delta, uint32_t n) {
    if (volume > 0x7fff) return volume == 0x8000 && !delta;
    const int32_t last = int32_t(volume) + int16_t(delta) * int32_t(n - 1);
    return last >= 0 && last <= 0x7fff;
}
#ifdef __ALTIVEC__
typedef __vector signed short VS;
typedef __vector signed int VI;
inline bool Fits(const void* a, const void* b, uint32_t n) { return g_eight && n && !(n & 7) && !((uintptr_t(a) | uintptr_t(b)) & 15); }
inline void PolyphaseEight(const int16_t* in, uint32_t pos, uint32_t ratio, const int16_t* coeffs, int16_t* out, uint32_t n) {
    const VI zero = vec_splat_s32(0); const __vector unsigned int by = vec_splat_u32(15);
    for (uint32_t i = 0; i < n; i += 8) {
        VI m[8];
#define ONE(j) { const short* w = in + (pos >> 16); const short* c = coeffs + ((pos & 0xffffu) >> 9 << 2); pos += ratio; \
        m[j] = vec_msum(vec_perm(vec_ld(0, w), vec_ld(7, w), vec_lvsl(0, w)), vec_perm(vec_ld(0, c), vec_ld(7, c), vec_lvsl(0, c)), zero); }
        ONE(0) ONE(1) ONE(2) ONE(3) ONE(4) ONE(5) ONE(6) ONE(7)
#undef ONE
        const VI a = vec_mergeh(m[0], m[2]), b = vec_mergeh(m[1], m[3]), c = vec_mergeh(m[4], m[6]), d = vec_mergeh(m[5], m[7]);
        vec_st(vec_packs(vec_sra(vec_add(vec_mergeh(a, b), vec_mergel(a, b)), by), vec_sra(vec_add(vec_mergeh(c, d), vec_mergel(c, d)), by)), 0, out + i);
    }
}
struct Volumes {
    VS now, step;
    Volumes(uint16_t volume, uint16_t delta) {
        alignas(16) uint16_t v[16];
        for (int k = 0; k < 8; k++) { v[k] = uint16_t(volume + k * delta); v[k + 8] = uint16_t(8 * delta); }
        now = vec_ld(0, reinterpret_cast<const short*>(v)); step = vec_ld(16, reinterpret_cast<const short*>(v));
    }
};
inline void AddEight(int32_t* out, const int16_t* in, uint32_t n, uint16_t volume, uint16_t delta) {
    int* o = reinterpret_cast<int*>(out);
    if (volume == 0x8000) { for (uint32_t i = 0; i < n; i += 8, o += 8) { const VS x = vec_ld(0, in + i); vec_st(vec_add(vec_ld(0, o), vec_unpackh(x)), 0, o); vec_st(vec_add(vec_ld(16, o), vec_unpackl(x)), 16, o); } return; }
    const __vector unsigned int by = vec_splat_u32(15); Volumes v(volume, delta);
    for (uint32_t i = 0; i < n; i += 8, o += 8) {
        const VS x = vec_ld(0, in + i); const VI e = vec_mule(x, v.now), d = vec_mulo(x, v.now); v.now = vec_add(v.now, v.step);
        vec_st(vec_add(vec_ld(0, o), vec_sra(vec_mergeh(e, d), by)), 0, o); vec_st(vec_add(vec_ld(16, o), vec_sra(vec_mergel(e, d), by)), 16, o);
    }
}
inline void ScaleEight(int16_t* s, uint32_t n, uint16_t volume, uint16_t delta) {
    if (volume == 0x8000) return;
    const __vector unsigned int by = vec_splat_u32(15); Volumes v(volume, delta);
    for (uint32_t i = 0; i < n; i += 8) {
        const VS x = vec_ld(0, s + i); const VI e = vec_mule(x, v.now), d = vec_mulo(x, v.now); v.now = vec_add(v.now, v.step);
        vec_st(vec_packs(vec_sra(vec_mergeh(e, d), by), vec_sra(vec_mergel(e, d), by)), 0, s + i);
    }
}
#endif
// Each gives whether it did the work
inline bool MixAdd(int32_t* out, const int16_t* in, uint32_t n, uint16_t volume, uint16_t delta, int16_t& last) {
    if (!n) return true;
    if (!volume && !delta) { last = 0; return true; }
#ifdef __ALTIVEC__
    if (Fits(out, in, n) && Plain(volume, delta, n)) { AddEight(out, in, n, volume, delta); last = int16_t((int32_t(in[n - 1]) * int32_t(uint16_t(volume + delta * (n - 1)))) >> 15); return true; }
#endif
    return false;
}
inline bool Scale(int16_t* s, uint32_t n, uint16_t volume, uint16_t delta) {
#ifdef __ALTIVEC__
    if (Fits(s, s, n) && Plain(volume, delta, n)) { ScaleEight(s, n, volume, delta); return true; }
#endif
    return false;
}
inline void Voice(const int16_t* in, uint32_t pos, uint32_t ratio, const int16_t* coeffs, int16_t* out, uint32_t n) {
#ifdef __ALTIVEC__
    if (Fits(out, out, n)) { PolyphaseEight(in, pos, ratio, coeffs, out, n); return; }
#endif
    Polyphase(in, pos, ratio, coeffs, out, n);
}
// Once, with the game's own table (four times 128 places of four numbers)
template <class Add, class Scaled> void Check(const int16_t* table, Add add, Scaled scaled) {
#ifdef __ALTIVEC__
    alignas(16) static int16_t in[1024], x[96], y[96]; alignas(16) static int32_t a[96], b[96];
    uint32_t seed = 12345, wrong = 0; auto next = [&seed] { seed = seed * 1103515245u + 12345u; return seed >> 8; };
    for (int k = 0; k < 0x800; k += 4) { int all = 0; for (int j = 0; j < 4; j++) all += table[k + j] < 0 ? -table[k + j] : table[k + j]; wrong += all > 0xffff; }
    for (int k = 0; k < 1024; k++) in[k] = int16_t(k & 64 ? (k & 1 ? 0x7fff : -0x8000) : next());
    g_eight = true;
    for (int round = 0; round < 400; round++) {
        const uint32_t pos = next() & 0x1ffff, ratio = next() % 0x90000; const int16_t* c = table + (round & 3) * 0x200;
        PolyphaseEight(in + round % 8, pos, ratio, c, x, 96); Polyphase(in + round % 8, pos, ratio, c, y, 96); wrong += std::memcmp(x, y, sizeof x) != 0;
        const uint16_t volume = round % 7 == 0 ? 0x8000 : next() & 0x7fff, delta = round % 7 == 0 || round % 3 == 0 ? 0 : uint16_t(int(next() % 301) - 150);
        for (int k = 0; k < 96; k++) a[k] = b[k] = int32_t(next());
        int16_t p = 5, q = 5;
        if (MixAdd(a, x, 96, volume, delta, p)) { add(b, x, 96, volume, delta, q); wrong += std::memcmp(a, b, sizeof a) != 0 || p != q; }
        if (Scale(x, 96, volume, delta)) { scaled(y, 96, volume, delta); wrong += std::memcmp(x, y, sizeof x) != 0; }
    }
    g_eight = !wrong;
    ps3_log("[sound] eight at a time %s\n", wrong ? "is not the same: one at a time" : "is the same");
#endif
}
}
