#include "gx_state.h"
#include "tev_program.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
unsigned g_gx_state_mask = ~0u; extern unsigned g_tev_proj_coords, g_tev_carry; unsigned g_tev_intensity_maps; u64 tev_state_hash_full(const BPState *);
static unsigned long long s = 5; static u32 rnd(u32 n) { s = s * 6364136223846793005ull + 1442695040888963407ull; return (u32)(s >> 33) % n; }
static GXState g; static struct { u8 r; u32 v; } seen[64];
int main(int c, char **v) {
    static const u8 regs[] = {0x00, 0x00, 0x28, 0x29, 0x2A, 0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC8, 0xC9, 0xE0, 0xE1, 0xE2, 0xE3, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xF1, 0xF2, 0xF3, 0xF6, 0xF7, 0xF8, 0xFD, 0x80, 0x81, 0x82, 0xA0, 0x88, 0x40, 0x41, 0x42, 0x43, 0x06, 0x07, 0x10, 0x11, 0x25, 0x26, 0x27, 0x08, 0x0B, 0x0E, 0x12, 0x89, 0xA9};
    const int n = atoi(v[1]); int i, bad = 0, carried = 0; gx_state_init(&g, NULL);
    for (i = 0; i < n; i++) {
        const u32 k = rnd(64);
        if (rnd(4) || !seen[k].r) { seen[k].r = regs[rnd(sizeof regs)]; seen[k].v = seen[k].r == 0 ? rnd(4) | rnd(3) << 4 | rnd(5) << 10 | (rnd(3) == 0 ? (1 + rnd(4)) << 16 : 0) : seen[k].r >= 0xE0 && seen[k].r < 0xE8 ? rnd(2) << 23 | (rnd(3) ? rnd(300) : rnd(2048)) | (rnd(3) ? rnd(300) : rnd(2048)) << 12 : rnd(3) ? rnd(1 << 24) : 1u << rnd(24); }
        gx_state_load_bp(&g, seen[k].r, seen[k].v);                /* old registers come back, as materials do */
        if (rnd(5) == 0) g_tev_carry = rnd(2); if (rnd(20) == 0) g_tev_proj_coords = rnd(4); if (rnd(20) == 0) g_tev_intensity_maps = rnd(4); if (rnd(50) == 0) g_gx_state_mask ^= 1u << rnd(12);
        if (tev_state_hash(&g.bp) != tev_state_hash_full(&g.bp)) bad++;
        { const float *f = g.bp.tev_reg[1]; u32 r = 0, a = 7, q, ok = 1; for (q = 0; q < 4; q++) { if (!(f[q] >= 0.0f && f[q] <= 1.0f)) { ok = 0; break; } r = r << 8 | (u32)(f[q] * 255.0f + 0.5f); }
          if (tev_carried_value(&g.bp, &a) != (int)ok || (ok && a != r)) bad++; carried += ok; }
    }
    printf("%d keys, %d colours within range, %d wrong\n", n, carried, bad); return bad != 0;
}
