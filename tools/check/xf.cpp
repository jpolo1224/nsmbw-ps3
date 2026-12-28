#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
#include "../../out/check/shim.inc"
#undef vec_lvsl
// what of the vectors small.cpp does not need: a load of words that are the computer's own, a store, a comparison
struct XF { u32 mem[0x1058] __attribute__((aligned(16))); u64 mirror_dirty_pos, mirror_dirty_post; u32 mirror_dirty_nrm; }; struct GXState { XF xf; struct { struct { u32 array_base[16], array_stride[16]; } cp; } parser; };
static GXState *now_g; static bool own(const u32* p) { return p >= now_g->xf.mem && p < now_g->xf.mem + 0x1058; }
static VU vec_ld(int o, const u32* p) { if (!own(p)) return (VU)vec_ld(o, (const u8*)p); VU v; memcpy(&v, (u8*)p + o, 16); if (uintptr_t(p) + o & 15) abort(); return v; }
static void vec_st(VU v, int o, u32* p) { if (uintptr_t(p) + o & 15) abort(); memcpy((u8*)p + o, &v, 16); }
static VU vec_or(VU a, VU b) { return a | b; } static VU vec_xor(VU a, VU b) { return a ^ b; } static bool vec_all_eq(VU a, VU b) { for (int i = 0; i < 4; i++) if (a[i] != b[i]) return false; return true; }
static u32 dol_be32(const u8* p) { return be(p); }
static u32 g_xf_generation, g_xf_rest_generation, g_xf_post_generation, g_xf_rest_last;
#include "../../out/check/xf-now.inc"
static u8* g_renderer_arena; static u32 mem_fold(u32 a) { return a & 0x3FFFFFFF; } static u32 mem_valid_span(u32 a) { a = mem_fold(a); return a < 0x4000 ? 0x4000 - a : 0; }
#include "../../out/check/xf-row.inc"
static u64 seed = 3; static u32 rnd(u32 n) { seed = seed * 6364136223846793005ull + 1442695040888963407ull; return u32(seed >> 33) % n; }
static void touch(XF* xf, u32 a) { if (a < 0x100u) xf->mirror_dirty_pos |= 1ull << (a >> 2); else if (a >= 0x400u && a < 0x460u) xf->mirror_dirty_nrm |= 1u << ((a - 0x400u) / 3u); else if (a >= 0x500u && a < 0x600u) xf->mirror_dirty_post |= 1ull << ((a - 0x500u) >> 2); }
int main(int, char** v) {
    static GXState a, b; now_g = &a; static u8 from[256]; long bad = 0, changes = 0, whole = 0; const long runs = atol(v[1]);
    for (long r = 0; r < runs; r++) {
        const u32 kind = rnd(4); const bool nrm = kind == 0; const u32 count = rnd(3) ? (nrm ? 9 : 12) : 1 + rnd(16);
        u32 addr = nrm ? rnd(0x61 - count) : rnd((kind == 1 ? 121 : 257) - count); if (rnd(4)) addr = nrm ? addr / 3 * 3 : addr & ~3u; addr += nrm ? 0x400 : kind == 3 ? 0x500 : 0;
        const u32 at = 16 + rnd(16); u8* p = from + at; for (u32 i = 0; i < count; i++) { const u32 w = rnd(3) ? b.xf.mem[addr + i] : rnd(3); for (int k = 0; k < 4; k++) p[4 * i + k] = w >> (24 - 8 * k); }
        if (rnd(2)) for (u32 i = 0; i < count; i++) for (int k = 0; k < 4; k++) p[4 * i + k] = b.xf.mem[addr + i] >> (24 - 8 * k); // the same again
        const u32 g = g_xf_generation, rest = g_xf_rest_generation, post = g_xf_post_generation; xf_places(&a, addr, p, count);
        bool other = false; for (u32 i = 0; i < count; i++) other |= b.xf.mem[addr + i] != be(p + 4 * i);
        if (other) for (u32 i = 0; i < count; i++) { b.xf.mem[addr + i] = be(p + 4 * i); touch(&b.xf, addr + i); }
        changes += other; whole += !((addr | count) & 3); bad += (g_xf_generation != g) != other || (g_xf_rest_generation != rest) != (other && !nrm && addr + count > 120) || (g_xf_post_generation != post) != (other && kind == 3) || memcmp(a.xf.mem, b.xf.mem, sizeof a.xf.mem)
            || (b.xf.mirror_dirty_pos & ~a.xf.mirror_dirty_pos) || (b.xf.mirror_dirty_post & ~a.xf.mirror_dirty_post) || (b.xf.mirror_dirty_nrm & ~a.xf.mirror_dirty_nrm);
        if (bad && bad < 4) { printf("load %ld: addr %x count %u from +%u, other %d, told %d, marked %llx/%llx %x/%x, words %s\n", r, addr, count, at & 15, other, g_xf_generation != g, (unsigned long long)a.xf.mirror_dirty_pos, (unsigned long long)b.xf.mirror_dirty_pos, a.xf.mirror_dirty_nrm, b.xf.mirror_dirty_nrm, memcmp(a.xf.mem, b.xf.mem, sizeof a.xf.mem) ? "differ" : "agree"); a = b; }
        if (rnd(5) == 0) a.xf.mirror_dirty_pos = b.xf.mirror_dirty_pos = 0, a.xf.mirror_dirty_post = b.xf.mirror_dirty_post = 0, a.xf.mirror_dirty_nrm = b.xf.mirror_dirty_nrm = 0;
    }
    // whole rows of them out of one list, against the numbers put in their places one by one
    static u8 list[0x4040] __attribute__((aligned(16))); g_renderer_arena = list; long rows = 0, in = 0, wrong = 0, moved = 0; a.xf = b.xf;
    for (long r = 0; r < runs / 20; r++) {
        const u32 nrm = rnd(2), n = 1 + rnd(30), count = nrm ? 9 : 12, base = 0x80000000u + rnd(0x3000) / 4 * 4, stride = nrm ? 36 : 48; a.parser.cp.array_base[12 + nrm] = base; a.parser.cp.array_stride[12 + nrm] = stride;
        const bool same = rnd(3) == 0; u8 cmd[200]; u32 k = 0; const u32 g = g_xf_generation, rest = g_xf_rest_generation; bool other = false;
        for (u32 i = 0; i < 0x4000 / 4 && !same && i < 400; i++) list[rnd(0x4000)] = rnd(4);
        const u32 odd = rnd(4) ? 99 : rnd(n); u32 good = n;
        for (u32 i = 0; i < n; i++) { const u32 off = (base & 0x3FFF), most = (0x4000 - off) / stride + (rnd(60) ? 0 : 3), idx = rnd(most < 200 ? most : 200); u32 addr = nrm ? 0x400 + rnd(30) * 3 : rnd(28) * 4, len = count; if (i == odd) { if (rnd(2)) len--; else addr = nrm ? 0x458 : 0x70; }
            u8* q = cmd + 5 * i; q[0] = nrm ? 0x28 : 0x20; const u32 w = idx << 16 | (len - 1) << 12 | addr; q[1] = w >> 24; q[2] = w >> 16; q[3] = w >> 8; q[4] = w;
            if (good == n && (i == odd || mem_valid_span(base + idx * stride) < 48)) good = i;
            if (good == n) for (u32 z = 0; z < count; z++) { const u32 x = be(list + off + idx * stride + 4 * z); other |= b.xf.mem[addr + z] != x; b.xf.mem[addr + z] = x; } }
        const u8* e = xf_row(&a, cmd, cmd + 5 * n); rows++; in += good; const bool told = g_xf_generation != g; moved += told;
        if (e != cmd + 5 * good || memcmp(a.xf.mem, b.xf.mem, sizeof a.xf.mem) || (other && !told) || g_xf_rest_generation != rest) { if (wrong++ < 4) printf("row %ld: %u of %u, stopped at %ld, other %d told %d\n", r, good, n, long(e - cmd) / 5, other, told); a.xf = b.xf; }
        const u32 g2 = g_xf_generation; if (good) { xf_row(&a, cmd, cmd + 5 * good); bool twice = false; for (u32 i = 0; i < good; i++) for (u32 j = 0; j < i; j++) twice |= !memcmp(cmd + 5 * i + 3, cmd + 5 * j + 3, 2) || abs(int((cmd[5 * i + 3] & 15) << 8 | cmd[5 * i + 4]) - int((cmd[5 * j + 3] & 15) << 8 | cmd[5 * j + 4])) < 12; if (!twice && g_xf_generation != g2) { if (wrong++ < 4) printf("row %ld: told of a change when it came again\n", r); } b.xf = a.xf; }
    }
    printf("%ld rows of %ld, %ld told of a change, %ld wrong\n", rows, in, moved, wrong); bad += wrong;
    printf("%ld loads, %ld with vectors, %ld changed something, %ld wrong\n", runs, whole, changes, bad); return bad != 0;
}
