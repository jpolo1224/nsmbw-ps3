/* places.sh: which counters move when the game writes matrices and colours (gx_state.c). A shared draw relies on them:
 * a change that no counter reports would be drawn with the old value. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gx_state.h"
extern u32 g_xf_rest_generation, g_xf_mat_generation;
int main(void)
{
    GXState *g = calloc(1, sizeof *g);
    unsigned k, i, missed = 0, needless = 0, rests = 0, mats = 0;
    srand(1);
    for (k = 0; k < 2000000; k++) {
        static const u16 from[] = {0, 100, 0x3F0, 0x450, 0x500, 0x600, 0x1005, 0x100A, 0x100C, 0x1018, 0x1020};
        const u16 addr = (u16)(from[rand() % 11] + rand() % 12);
        const unsigned n = 1 + rand() % 16;
        u32 v[16], rest = g_xf_rest_generation, mat = g_xf_mat_generation;
        int r = 0, m = 0;
        if (addr + n > XF_MEM_SIZE) continue;
        for (i = 0; i < n; i++) {
            const unsigned a = addr + i;
            v[i] = rand() % 3 ? g->xf.mem[a] : (u32)(rand() % 4);
            if (v[i] == g->xf.mem[a]) continue;
            if (a == 0x100C) m = 1; else if (!(a < 120 || (a >= 0x400 && a < 0x460))) r = 1;
        }
        { u32 w[16]; for (i = 0; i < n; i++) w[i] = __builtin_bswap32(v[i]); gx_state_load_xf(g, addr, w, n); }   /* as the game writes them, high byte first */
        for (i = 0; i < n; i++) if (g->xf.mem[addr + i] != v[i]) { printf("not written\n"); return 1; }
        if ((r && rest == g_xf_rest_generation) || (m && mat == g_xf_mat_generation)) missed++;
        if (m && !r && rest != g_xf_rest_generation) needless++;
        rests += r; mats += m;
    }
    printf("%u changes elsewhere, %u of the colour: %u missed, %u told as something else\n", rests, mats, missed, needless);
    return missed || needless;
}
