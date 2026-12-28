#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <cstdlib>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64; typedef float f32;
// Vectors as the PS3 has them: element 0 is the first in memory, numbers are stored high byte first
typedef float VF __attribute__((vector_size(16))); typedef u32 VU __attribute__((vector_size(16))); typedef int32_t VI __attribute__((vector_size(16))); typedef u8 VB __attribute__((vector_size(16)));
static u8 mem[3 << 20] __attribute__((aligned(16)));    // big-endian
static u32 be(const u8* p) { return u32(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static const u8* down(const void* p, int o) { return (const u8*)((uintptr_t(p) + o) & ~uintptr_t(15)); }
static VB vec_ld(int o, const u8* p) { p = down(p, o); VU v; for (int i = 0; i < 4; i++) v[i] = be(p + 4 * i); return (VB)v; }
static VB vec_lvsl(int, const u8* p) { VB v; for (int i = 0; i < 16; i++) v[i] = (uintptr_t(p) & 15) + i; return v; }
template <class T> static T vec_perm(T a, T b, VB by) { VU x = (VU)a, y = (VU)b, r; for (int i = 0; i < 4; i++) { u32 w = 0; for (int k = 0; k < 4; k++) { int n = by[4 * i + k] & 31; u32 s = n < 16 ? x[n / 4] : y[(n - 16) / 4]; w = w << 8 | (s >> (24 - 8 * (n & 3)) & 255); } r[i] = w; } return (T)r; }
static VF vec_ctf(VI v, int) { VF r; for (int i = 0; i < 4; i++) r[i] = float(v[i]); return r; }
static VF vec_madd(VF a, VF b, VF c) { VF r; for (int i = 0; i < 4; i++) r[i] = fmaf(a[i], b[i], c[i]); return r; }
static VF vec_splat(VF a, int n) { VF r = {a[n], a[n], a[n], a[n]}; return r; }
#define VSPLAT vec_splat
static VF vec_sel(VF a, VF b, VU m) { return (VF)(((VU)a & ~m) | ((VU)b & m)); } static VU vec_or(VU a, VU b) { return a | b; }
static VF vec_mergeh(VF a, VF b) { VF r = {a[0], b[0], a[1], b[1]}; return r; } static VF vec_mergel(VF a, VF b) { VF r = {a[2], b[2], a[3], b[3]}; return r; }
static void vec_st(VF v, int o, f32* p) { memcpy((u8*)p + o, &v, 16); }
static VF vld_u(const u32* p) { VF v; memcpy(&v, p, 16); return v; }
struct GXCPRegs { u32 vcd_lo; }; struct GXState { struct { GXCPRegs cp; } parser; struct { u32 mem[0x1100]; } xf; };
typedef struct { f32 pos[3]; u32 col; f32 nrm[3]; u32 pad; f32 tex[4][2]; } RenderVertex;
#include "../../ps3/gx/src/video/rsx/spu_vtx_shared.h"
static u32 g_cp_generation; static SpuVtxJob made;
static int vtx_build_spu_job(const GXCPRegs*, unsigned, u32, unsigned, u64, SpuVtxJob* j) { *j = made; return 0; }
static void* mem_ptr(u32 a) { return mem + a; }
#include "../../out/check/small.inc"
static u64 seed = 1; static u32 rnd(u32 n) { seed = seed * 6364136223846793005ull + 1442695040888963407ull; return u32(seed >> 33) % n; }
static void put32(u8* p, u32 v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
int main(int c, char** v) {
    static GXState g; static RenderVertex out[16] __attribute__((aligned(16))); int bad = 0, runs = atoi(v[1]); double worst = 0;
    for (int r = 0; r < runs; r++) {
        if (r % 4000 == 0) for (u32 i = 0; i < sizeof mem; i++) mem[i] = rnd(256);
        for (int i = 0; i < 256; i++) { f32 f = (int(rnd(20001)) - 10000) * 0.01f; memcpy(&g.xf.mem[i], &f, 4); }
        g.xf.mem[0x1018] = rnd(10) * 3; g_cp_generation++; made = {}; made.flags = SPU_JOB_SCAN; u32 off = 0, n = 1 + rnd(12), k = 0; u32 at[10]; const u32 A = 4096 + rnd(4096);
        const int texs = rnd(5); const bool color = rnd(2), normal = rnd(3) == 0;
        auto add = [&](int kind, int fmt, int count, int frac) { SpuVtxAttr& a = made.attr[k]; a.kind = kind; a.fmt = fmt; a.count = count; a.frac = frac; a.mode = rnd(3); at[k++] = off;
            u32 bytes = kind == SVA_COL0 || kind == SVA_COL1 ? (fmt == SVC_RGB8 ? 3 : 4) : count * (fmt <= SVF_S8 ? 1 : fmt <= SVF_S16 ? 2 : 4); a.stride = bytes + rnd(9); a.array_ea = uintptr_t(mem + 65536 * (k + 1) + rnd(64)); off += a.mode == SVM_DIRECT ? bytes : a.mode == SVM_IDX8 ? 1 : 2; };
        add(SVA_POS, rnd(5), 2 + rnd(2), rnd(16)); if (normal) add(SVA_NRM, rnd(5), 3, 6); if (color) add(SVA_COL0, 1 + rnd(2) * 4, 0, 0); if (color && !rnd(3)) add(SVA_COL1, SVC_RGBA8, 0, 0); for (int t = 0; t < texs; t++) add(SVA_TEX0 + t, rnd(5), 1 + rnd(2), rnd(16));
        made.nattrs = k; const u32 size = off;
        auto from = [&](u32 i, u32 a) -> u8* { u8* p = mem + A + i * size + at[a]; const SpuVtxAttr& t = made.attr[a]; if (t.mode == SVM_DIRECT) return p; u32 x = t.mode == SVM_IDX8 ? p[0] : p[0] << 8 | p[1]; return (u8*)t.array_ea + x * t.stride; };
        // floats have to be numbers, but what follows the last one need not be
        for (u32 i = 0; i < n; i++) for (u32 a = 0; a < k; a++) if (made.attr[a].kind != SVA_COL0 && made.attr[a].kind != SVA_COL1 && made.attr[a].fmt == SVF_F32) for (int q = 0; q < made.attr[a].count; q++) { f32 f = (int(rnd(200001)) - 100000) * 0.01f; u32 w; memcpy(&w, &f, 4); put32(from(i, a) + 4 * q, w); }
        if (!small_format(&g, 0, A, size)) { printf("run %d: not taken\n", r); return 1; }
        const u32 own = rnd(1u << 31) * 2 + 1; const bool one = rnd(3) == 0;
        if (!small_put(&g, A, n, size, r * 2654435761u, one ? &own : nullptr, out)) return 1;
        for (u32 i = 0; i < n; i++) {
            f32 p[3] = {}, tx[4][2] = {}; u32 col = ~0u;
            for (u32 a = 0; a < k; a++) { const SpuVtxAttr& t = made.attr[a]; const u8* s = from(i, a); if (t.kind == SVA_NRM || t.kind == SVA_COL1) continue;
                if (t.kind == SVA_COL0) { col = u32(s[0]) << 24 | s[1] << 16 | s[2] << 8 | (t.fmt == SVC_RGB8 ? 255 : s[3]); continue; }
                for (int q = 0; q < t.count; q++) { f32 x; switch (t.fmt) { case SVF_U8: x = s[q]; break; case SVF_S8: x = int8_t(s[q]); break; case SVF_U16: x = s[2 * q] << 8 | s[2 * q + 1]; break; case SVF_S16: x = int16_t(s[2 * q] << 8 | s[2 * q + 1]); break; default: { u32 w = be(s + 4 * q); memcpy(&x, &w, 4); } }
                    if (t.fmt != SVF_F32) x /= f32(1u << t.frac); if (t.kind == SVA_POS) p[q] = x; else if (q < 2) tx[t.kind - SVA_TEX0][q] = x; } }
            if (one) col = own;
            f32 m[12]; memcpy(m, &g.xf.mem[(g.xf.mem[0x1018] & 63) * 4], 48); bool ok = out[i].col == col && out[i].nrm[0] == 0 && out[i].nrm[1] == 0 && out[i].nrm[2] == 1 && out[i].pad == r * 2654435761u && !memcmp(tx, out[i].tex, 32);
            for (int q = 0; q < 3; q++) { double w = double(m[4 * q]) * p[0] + double(m[4 * q + 1]) * p[1] + double(m[4 * q + 2]) * p[2] + m[4 * q + 3], big = fabs(m[4 * q] * p[0]) + fabs(m[4 * q + 1] * p[1]) + fabs(m[4 * q + 2] * p[2]) + fabs(m[4 * q + 3]) + 1e-20, e = fabs(w - out[i].pos[q]) / big; if (!(e < 1e-6)) ok = false; if (e > worst) worst = e; }
            if (!ok && bad++ < 5) { printf("run %d corner %u: col %08x/%08x pos %g %g %g tex %g %g / %g %g\n", r, i, out[i].col, col, out[i].pos[0], out[i].pos[1], out[i].pos[2], out[i].tex[0][0], out[i].tex[0][1], tx[0][0], tx[0][1]); for (u32 a = 0; a < k; a++) printf("  kind %d fmt %d mode %d count %d frac %d\n", made.attr[a].kind, made.attr[a].fmt, made.attr[a].mode, made.attr[a].count, made.attr[a].frac); }
        }
    }
    printf("%d corners wrong in %d shapes, places at most %.1e off\n", bad, runs, worst); return bad != 0;
}
