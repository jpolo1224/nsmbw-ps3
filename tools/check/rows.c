/* rows.c: rows of indexed loads read at once, against the same loads one at a time (gx_state.c) */
#include "gx_state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
extern u8 *g_renderer_arena; extern u32 g_xf_generation, g_xf_rest_generation, g_xf_post_generation, g_xf_light_generation;
static unsigned long long seed = 5; static u32 rnd(u32 n) { seed = seed * 6364136223846793005ull + 1442695040888963407ull; return (u32)(seed >> 33) % n; }
static void be(u8 *p, u32 v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
int main(int c, char **v)
{
    static GXState a, b; static u8 row[400]; long bad = 0, loads = 0, runs = atol(v[1]);
    g_renderer_arena = mmap(0, 0x40000000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    for (u32 i = 0; i < 0x8000; i++) g_renderer_arena[0x300000 + i] = rnd(3);
    for (long r = 0; r < runs; r++) {
        const u32 n = 1 + rnd(40); u8 *p = row + rnd(8), *q = p; u32 g[4], h[4]; const u32 same = rnd(4);   /* half of them like the game's: one kind all along */
        for (int k = 12; k < 16; k++) { a.parser.cp.array_base[k] = b.parser.cp.array_base[k] = rnd(20) ? 0x80300000u + rnd(0x400) * 4 : 0x7F000000u; a.parser.cp.array_stride[k] = b.parser.cp.array_stride[k] = rnd(2) ? 48 : 36; }
        for (u32 i = 0; i < n; i++, q += 5) {
            const u32 kind = same < 2 && rnd(30) ? same : rnd(4), count = kind == 1 ? 9 : (same < 2 && rnd(30)) || rnd(5) ? 12 : 1 + rnd(16);
            u32 addr = kind == 0 ? rnd(30) * 4 : kind == 1 ? 0x400 + rnd(29) * 3 : kind == 2 ? rnd(2) ? 0x78 + rnd(30) * 4 : 0x500 + rnd(60) * 4 : 0x600 + rnd(8) * 16;
            q[0] = same < 2 && rnd(30) ? 0x20 + 8 * same : 0x20 + 8 * rnd(4); be(q + 1, rnd(100) << 16 | (count - 1) << 12 | addr);
        }
        const u8 tail = rnd(2) ? 0x61 : 0; *q = tail;
        g[0] = g_xf_generation; g[1] = g_xf_rest_generation; g[2] = g_xf_post_generation; g[3] = g_xf_light_generation;
        const u8 *e = gx_state_load_rows(&a, p, row + sizeof row);
        h[0] = g_xf_generation; h[1] = g_xf_rest_generation; h[2] = g_xf_post_generation; h[3] = g_xf_light_generation;
        for (u8 *x = p; x < q; x += 5) { u32 w = (u32)x[1] << 24 | x[2] << 16 | x[3] << 8 | x[4]; gx_state_load_index(&b, x[0], w >> 16, w & 0xFFF, (w >> 12 & 15) + 1); }
        bad += e != q || memcmp(a.xf.mem, b.xf.mem, sizeof a.xf.mem) || (h[0] != g[0]) != (g_xf_generation != h[0]) /* once for a row is enough: it is only asked whether it moved */ || h[1] - g[1] != g_xf_rest_generation - h[1] || h[2] - g[2] != g_xf_post_generation - h[2] || h[3] - g[3] != g_xf_light_generation - h[3];
        loads += n;
    }
    printf("%ld loads in %ld rows, %ld rows wrong\n", loads, runs, bad); return bad != 0;
}
