// Small functions of the game's that it runs all the time, written for a PS3. The game's code comes here almost straight
// away (glue.S: ps3_fast_entry), without the whole context being kept: they take whole numbers and pointers only, and use
// no float that a function has to leave as it was. Their order is that of game::FAST (game_image.h).
#ifndef FAST_TEST
#include "game_image.h"
#include "game_memory.h"
#include "gx_front.h"
#include <altivec.h>
#endif
#include <cstdint>
#include <cstring>

namespace {
using W = uint32_t __attribute__((may_alias));

// The game copies byte by byte, from the end when the target lies above the source
uint32_t copyOver(uint32_t to, uint32_t from, uint32_t n) { std::memmove(ram(to), ram(from), n); return to; }

// Fills memory. Whole lines of 128 bytes are made in the cache, without reading first what they held
uint32_t fillWith(uint32_t to, uint32_t with, uint32_t n) {
    uint8_t* d = ram(to); const uint32_t v = (with & 255) * 0x01010101u;
    if (n >= 16) {
        while (uintptr_t(d) & 3) { *d++ = uint8_t(v); n--; }
        while (uintptr_t(d) & 15 && n >= 4) { *reinterpret_cast<W*>(d) = v; d += 4; n -= 4; }
        if (n >= 128) {
            union { uint32_t w[4]; vector unsigned int v; } all = {{v, v, v, v}}; const vector unsigned int x = all.v;
            while (uintptr_t(d) & 127 && n >= 16) { vec_st(x, 0, reinterpret_cast<unsigned int*>(d)); d += 16; n -= 16; }
            for (; n >= 128; n -= 128, d += 128) {
                __asm__ volatile("dcbz 0,%0" : : "b"(d) : "memory");
                if (v) for (int i = 0; i < 128; i += 16) vec_st(x, i, reinterpret_cast<unsigned int*>(d));
            }
        }
        for (; n >= 4; n -= 4, d += 4) *reinterpret_cast<W*>(d) = v;
    }
    while (n--) *d++ = uint8_t(v);
    return to;
}

// Whole lines of 32 bytes to zero
uint32_t zero(uint32_t at, uint32_t n, uint32_t) { if (n) fillWith(at & ~31u, 0, ((at & 31) + n + 31) & ~31u); return 0; }

#ifndef FAST_TEST
// The game writes lines of the cache back: what the renderer made of that memory is out of date. The graphics commands
// written so far go over first, as for every other function of ours.
}
extern "C" void dirty_mark(uint32_t, uint32_t);
namespace {
uint32_t written(uint32_t at, uint32_t n, uint32_t) { ps3_drain_fifo(); if (n) dirty_mark(at, n); return 0; }
#else
uint32_t written(uint32_t, uint32_t, uint32_t) { return 0; }
#endif
}

uint32_t fast_concat(uint32_t, uint32_t, uint32_t), fast_inverse(uint32_t, uint32_t, uint32_t), fast_turn(uint32_t, uint32_t, uint32_t);   // fast_math.cpp
extern "C" void* const ps3_fast[] = {(void*)copyOver, (void*)fillWith, (void*)zero, (void*)written, (void*)written, (void*)written, (void*)written, (void*)fast_concat, (void*)fast_inverse, (void*)fast_turn};
