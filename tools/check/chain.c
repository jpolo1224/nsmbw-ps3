// chain.c: see chain.sh
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64; typedef int32_t s32;
static u8 *ram; static u32 ramSize;
static u8 mem_read8(u32 a) { return a < ramSize ? ram[a] : 0; }
static u16 mem_read16(u32 a) { return a + 1 < ramSize ? ram[a] << 8 | ram[a + 1] : 0; }
static u32 mem_read32(u32 a) { return a + 3 < ramSize ? (u32)ram[a] << 24 | ram[a + 1] << 16 | ram[a + 2] << 8 | ram[a + 3] : 0; }
static u32 mem_valid_span(u32 a) { return 0; }  // so that the plain way is what is compared with
static void *mem_ptr(u32 a) { return 0; }
#define LOG_WARN_ONCE(...) ((void)0)
#include "../../out/check/decode.h"
#include "../../out/check/decode.inc"
#include "../../ps3/gx/src/video/rsx/tex_chain.h"
static u32 swap(u32 v) { return __builtin_bswap32(v); }
// the plain way, as it was
static u32 oldIndex(u32 x, u32 y, u32 w, u32 h) { u32 idx = 0, shift = 0; while (w > 1 || h > 1) { if (w > 1) { idx |= (x & 1u) << shift; x >>= 1; w >>= 1; shift++; } if (h > 1) { idx |= (y & 1u) << shift; y >>= 1; h >>= 1; shift++; } } return idx; }
int main(int argc, char **argv) {
    const int runs = atoi(argv[1]); long bad = 0, blocks = 0; int taken = 0, rims = 0; srand(5);
    for (int r = 0; r < runs; r++) {
        const u32 w = 8u << rand() % 6, h = 8u << rand() % 6; const unsigned lv = chain_levels(w, h);
        const int kind = r % 3;  // 0: 4 bits, 1: 8 bits, 2: compressed
        const unsigned some = 1 + rand() % lv; const GXTextureFormat F = kind == 0 ? GX_TF_I4 : kind == 1 ? GX_TF_I8 : GX_TF_CMPR;
        ramSize = 0; for (unsigned l = 0; l < some; l++) ramSize += tex_image_bytes(F, w >> l ? w >> l : 1, h >> l ? h >> l : 1);
        if (kind == 2 && ramSize != chain_dxt_bytes(w, h, some, 1)) return printf("sizes differ\n"), 1;
        ram = malloc(ramSize); for (u32 i = 0; i < ramSize; i++) ram[i] = rand() >> 7;
        if (kind == 2) for (u32 i = 0; i < ramSize; i += 8) {
            if (rand() % 9 == 0) { ram[i + 2] = ram[i]; ram[i + 3] = ram[i + 1]; }
            if ((r % 2 || (r % 4 == 2 && (u32)i < w * h / 2)) && (ram[i] << 8 | ram[i + 1]) <= (ram[i + 2] << 8 | ram[i + 3])) for (int k = 4; k < 8; k++) ram[i + k] &= ~(ram[i + k] >> 1 & 0x55);  // no clear ones; or none in the first level only, as the grass of the level with Yoshi's house has it
        }
        u32 *row = malloc(w * h * 4); static u8 few[8192];
        if (tex_decode(F, 0, w, h, row)) return printf("no decoding\n"), 1;
        if (kind < 2) {
            const u32 all = chain_texels(w, h, some); u8 *t = malloc(w * h), *o = malloc((all + 3) & ~3u), *q = o; u32 at = 0, lw = w, lh = h; u32 *want = malloc(w * h * 4);
            for (unsigned l = 0; l < some; l++) {
                tex_decode(F, at, lw, lh, want); chain_bright_level(ram + at, kind == 0, lw, lh, t, few); chain_put8(t, lw, lh, q);
                for (u32 y = 0; y < lh; y++) for (u32 x = 0; x < lw; x++) bad += want[y * lw + x] != q[oldIndex(x, y, lw, lh)] * 0x01010101u;
                q += lw * lh; at += tex_image_bytes(F, lw, lh); lw = lw > 1 ? lw / 2 : 1; lh = lh > 1 ? lh / 2 : 1;
            }
            bad += q != o + all; free(t); free(o); free(want);
        } else {
            u32 *be = malloc(ramSize); for (u32 i = 0; i < ramSize / 4; i++) be[i] = mem_read32(i * 4);
            u32 *mine = malloc(w * h * 4); chain_cmpr((u8 *)be, w, h, mine); for (u32 i = 0; i < w * h; i++) bad += mine[i] != row[i];
            int clear = 0, first = 0; for (u32 i = 0; i < w * h; i++) first |= !(row[i] & 255);
            for (u32 i = 0; i < chain_dxt_bytes(w, h, some, 1); i += 8) if ((ram[i] << 8 | ram[i + 1]) <= (ram[i + 2] << 8 | ram[i + 3])) for (int k = 32; k < 64; k += 2) clear |= (ram[i + k / 8] >> k % 8 & 3) == 3;
            rims += clear && !first;
            bad += clear != chain_dxt_clear((u8 *)be, w, h, some);
            if (!clear) {   // read it back as the RSX does, but with the game's in-between colours: every level has to be the game's
                taken++; const u32 n = chain_dxt_bytes(w, h, some, 0); u32 *d = malloc(n); chain_dxt((u8 *)be, w, h, some, d);
                for (u32 i = 0; i < n / 4; i++) d[i] = swap(d[i]);
                const u8 *p = (u8 *)d; u32 at = 0, lw = w, lh = h;
                for (unsigned l = 0; l < some; l++) {
                    u32 *want = malloc(lw * lh * 4); decode_cmpr(at, lw, lh, want);
                    for (u32 y = 0; y < (lh + 3) / 4; y++) for (u32 x = 0; x < (lw + 3) / 4; x++, p += 8, blocks++) {
                        const u32 c0 = p[0] | p[1] << 8, c1 = p[2] | p[3] << 8, v = p[4] | p[5] << 8 | p[6] << 16 | (u32)p[7] << 24, A = tex_rgb565_to_rgba8(c0), B = tex_rgb565_to_rgba8(c1);
                        for (int k = 0; k < 16; k++) { const u32 X = x * 4 + k % 4, Y = y * 4 + k / 4, i = v >> 2 * k & 3; if (X >= lw || Y >= lh) continue;
                            u32 q = i == 0 ? A : i == 1 ? B : 255; if (i > 1) for (int s = 8; s < 32; s += 8) { const u32 m = A >> s & 255, o = B >> s & 255; q |= (c0 > c1 ? i == 2 ? (o * 3 + m * 5) >> 3 : (m * 3 + o * 5) >> 3 : (m + o) / 2) << s; }
                            bad += q != want[Y * lw + X]; }
                    }
                    at += ((lw + 7) / 8) * ((lh + 7) / 8) * 32; free(want); lw = lw > 1 ? lw / 2 : 1; lh = lh > 1 ? lh / 2 : 1;
                }
                bad += p != (u8 *)d + n; free(d);
            }
            free(be); free(mine);
        }
        // four bytes a texel
        { const u32 lw = w >> rand() % 4, lh = h >> rand() % 4; u32 *q = malloc(w * h * 4), *b = malloc(w * h * 4); for (u32 i = 0; i < lw * lh; i++) q[i] = (u32)rand() * 2654435761u;
          chain_put32(q, lw, lh, b); for (u32 y = 0; y < lh; y++) for (u32 x = 0; x < lw; x++) bad += b[oldIndex(x, y, lw, lh)] != q[y * lw + x]; free(q); free(b); }
        // a level 1 that is level 0 shrunk is not taken for a painted one, one that is lighter is
        if (w > 8 && h > 8) for (int lighter = 0; lighter < 2; lighter++) {
            const unsigned ch = r & 1 ? 4 : 1; u8 *a = malloc(w * h * ch), *b = malloc(w * h * ch / 4); u32 s0[4] = {0}, s1[4] = {0};
            for (u32 i = 0; i < w * h * ch; i++) a[i] = rand() % 200;
            for (u32 y = 0; y < h / 2; y++) for (u32 x = 0; x < w / 2; x++) for (unsigned c = 0; c < ch; c++) { const u8 *p = a + (2 * y * w + 2 * x) * ch + c; b[(y * w / 2 + x) * ch + c] = (p[0] + p[ch] + p[w * ch] + p[(w + 1) * ch]) / 4 + lighter * (c == 0) * 20; }
            chain_sum(a, ch, w, h, 1, s0); chain_sum(b, ch, w / 2, h / 2, 0, s1);
            bad += chain_moved(s0, s1, ch, (w / 2 < 16 ? w / 2 : 16) * (h / 2 < 16 ? h / 2 : 16)) != lighter; free(a); free(b);
            if (w >= 16 && h >= 16) {   // the same, compressed: squares of 8x8 of one colour
                u32 *z = malloc(w * h / 2 + w * h / 8); u32 n = 0; for (u32 y = 0; y < h / 8; y++) for (u32 x = 0; x < w / 8; x++) for (int k = 0; k < 4; k++, n += 2) { z[n] = ((x / 2 * 3 + y / 2 * 5) % 24) * 0x08210000u; z[n + 1] = 0; }
                for (u32 y = 0; y < h / 16; y++) for (u32 x = 0; x < w / 16; x++) for (int k = 0; k < 4; k++, n += 2) { z[n] = ((x * 3 + y * 5) % 24 + lighter * 3) * 0x08210000u; z[n + 1] = 0; }
                bad += chain_cmpr_painted((u8 *)z, w, h) != lighter; free(z);
            }
        }
        free(row); free(ram);
    }
    printf("%d textures, %d of them kept compressed with %ld blocks, %d with clear texels in the smaller levels only, %ld wrong: %s\n", runs, taken, blocks, rims, bad, bad || !taken || !rims ? "FAIL" : "PASS"); return bad || !taken || !rims;
}
