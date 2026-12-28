/* gx_state.c — what the command stream means.
 *
 * See gx_state.h. This file is the sink the parser calls into: it applies XF
 * and BP writes, keeps the decoded state a renderer reads, and forwards draws
 * and framebuffer copies to a backend.
 */
#include "gx_state.h"
#include "../mem/memmap.h"
#include "../../common/log.h"

#include <string.h>
#ifdef __ALTIVEC__
#include <altivec.h>
#endif

GXState g_gx_state;

/* ------------------------------------------------------------------ */
/* XF                                                                   */
/* ------------------------------------------------------------------ */

/* XF values are IEEE floats in the command stream, delivered as raw words. The
 * reinterpretation goes through memcpy rather than a pointer cast: the JIT is
 * built with -fno-strict-aliasing but this file is not required to be, and a
 * cast here is exactly the kind of thing that works until an optimiser
 * notices. */
static float word_to_float(u32 v)
{
    float f;
    memcpy(&f, &v, sizeof f);
    return f;
}

static void xf_decode(XFState *xf, u16 addr)
{
    if (addr >= XF_VIEWPORT && addr < XF_VIEWPORT + 6) {
        unsigned i;
        for (i = 0; i < 3; i++) {
            xf->viewport_scale[i]  = word_to_float(xf->mem[XF_VIEWPORT + i]);
            xf->viewport_offset[i] = word_to_float(xf->mem[XF_VIEWPORT + 3 + i]);
        }
        return;
    }
    if (addr >= XF_PROJECTION && addr < XF_PROJECTION + 7) {
        unsigned i;
        for (i = 0; i < 6; i++)
            xf->projection[i] = word_to_float(xf->mem[XF_PROJECTION + i]);
        /* The seventh word is not a coefficient: it selects between an
         * orthographic and a perspective matrix, which changes what the six
         * mean. Reading it as a float would give a denormal and no warning. */
        xf->projection_orthographic = xf->mem[XF_PROJECTION + 6] & 1u;
        return;
    }
    if (addr == XF_NUMTEXGENS) {
        xf->num_texgens = xf->mem[XF_NUMTEXGENS] & 0xFu;
        return;
    }
    if (addr == XF_NUMCOLORS) {
        xf->num_colorchans = xf->mem[XF_NUMCOLORS] & 0x3u;
        return;
    }
}

/* ------------------------------------------------------------------ */
/* Parser sink                                                          */
/* ------------------------------------------------------------------ */

u32 g_xf_generation;   /* bumped on every XF memory write; lets the render
                        * backend skip re-uploading unchanged matrices */

/* Bumped only when the *program* changes. Matrix loads bump
 * g_xf_generation on every draw, and the shader lookup was hashing the
 * whole TEV state on the back of that. The hash does not read matrix
 * values, so a matrix write must not force it. */
u32 g_prog_generation;

/* Narrower generations for the per-draw constant caches: matrix loads bump
 * g_xf_generation on every draw, but lights, material colours and the
 * post-transform matrices are written rarely, and keying their uploads on the
 * global counter rebuilt them -- with int-to-float conversions the PPE pays
 * dearly for -- on every draw. A write anywhere in a range bumps its counter. */
u32 g_xf_light_generation;   /* lights, channel colours and controls */
u32 g_xf_post_generation;    /* post-transform matrices and their indices */
u32 g_xf_rest_generation;    /* everything but the position matrices (0 to 9) and the normal ones:
                              * small shapes that differ in those alone share a draw (gx_render.c) */
/* Which address it was, for the log, and whether it holds again what it held when a small draw was begun. */
u32 g_xf_rest_last;
u32 g_xf_mat_generation;     /* the first channel's colour alone, which can go along with the corners (g_xf_mat_carry) */
#define XF_MAT 0x100Cu
#define XF_ONLY_PLACES(a, n) ((u32)(a) + (n) <= 120u || ((a) >= 0x400u && (u32)(a) + (n) <= 0x460u))

static void xf_note_region(u16 a)
{
    if ((a >= 0x0600u && a < 0x0680u) || (a >= 0x100Au && a <= 0x1011u))
        g_xf_light_generation++;
    else if ((a >= 0x0500u && a < 0x0600u) || (a >= 0x1050u && a < 0x1058u))
        g_xf_post_generation++;
}

static int xf_addr_affects_program(u16 a)
{
    if (a == XF_NUMTEXGENS || a == XF_NUMCOLORS || a == XF_DUALTEXTRAN)
        return 1;
    if (a == (u16)(XF_PROJECTION + 6u))
        return 1;                          /* ortho bit, not the coefficients */
    if (a >= 0x100Eu && a <= 0x1011u)
        return 1;                          /* colour-channel control */
    if (a >= 0x1040u && a < 0x1048u)
        return 1;                          /* texgen inputs */
    if (a >= 0x1050u && a < 0x1058u)
        return 1;                          /* texgen matrix index */
    return 0;
}

/* Raster state (blend, depth, scissor, EFB copy, fog distances) is not
 * compiled into the program. Everything else the TEV hash reads is.
 * `oldv`/`newv` are the 24-bit register values. Texture address, cache
 * layout and filter are sampler state: the hash only reads the wrap
 * nibble of mode0 and, for an indirect stage, the size in image0. */
static int bp_affects_program(u8 reg, u32 oldv, u32 newv)
{
    if (reg <= 0x05u) return 1;
    if (reg >= 0x06u && reg <= 0x1Fu) return 1;
    if (reg >= 0x25u && reg <= 0x2Fu) return 1;
    if ((reg >= 0x80u && reg <= 0x83u) || (reg >= 0xA0u && reg <= 0xA3u))
        return ((oldv ^ newv) & 0xFu) != 0;
    if ((reg >= 0x88u && reg <= 0x8Bu) || (reg >= 0xA8u && reg <= 0xABu))
        return 1;
    if (reg >= 0xC0u && reg <= 0xE7u) return 1;
    if (reg >= 0xF1u && reg <= 0xFDu) return 1;
    return 0;
}

/* Titles re-send whole state blocks per material: in a Mario Kart Wii race
 * about 78% of XF loads and 60% of BP writes leave every register as it was.
 * Such a write changes nothing, so it is dropped before it bumps a generation,
 * which would otherwise send the shader lookup back to rehashing and the
 * constant caches back to uploading what the RSX already has. */
static int xf_unchanged(const GXState *g, u16 addr, const u32 *values, unsigned count)
{
    unsigned i;
    for (i = 0; i < count; i++) {
        const u16 a = (u16)(addr + i);
        if (a >= XF_MEM_SIZE || g->xf.mem[a] != values[i])
            return 0;
    }
    return 1;
}

/* All of the matrix memories: places and textures, normals, and what comes after the textures'. */
#define XF_MATRICES(a, n) ((u32)(a) + (n) <= 0x100u || ((a) >= 0x400u && (u32)(a) + (n) <= 0x460u) || ((a) >= 0x500u && (u32)(a) + (n) <= 0x600u))

/* Matrices, which is most of what is loaded: compared and stored at once, wherever the values lie. A picture has
 * thousands, nearly all of twelve words (three rows) or nine (a normal's), so these two have a way of their own.
 * Nothing but the counters hangs on them (xf_note_region, xf_decode, programs: other addresses). What the mirror has
 * to take over again is all of it: nothing uses the mirror, and to work out the rows takes a PS3 longer than the rest. */
static inline void xf_places(GXState *g, u32 addr, const u8 *from, unsigned count)
{
    u32 *const to = g->xf.mem + addr;
    unsigned i;
    if (count == 9u) {
        const u32 a0 = dol_be32(from), a1 = dol_be32(from + 4), a2 = dol_be32(from + 8), a3 = dol_be32(from + 12), a4 = dol_be32(from + 16),
                  a5 = dol_be32(from + 20), a6 = dol_be32(from + 24), a7 = dol_be32(from + 28), a8 = dol_be32(from + 32);
        const u32 b0 = to[0], b1 = to[1], b2 = to[2], b3 = to[3], b4 = to[4], b5 = to[5], b6 = to[6], b7 = to[7], b8 = to[8];
        if (!((a0 ^ b0) | (a1 ^ b1) | (a2 ^ b2) | (a3 ^ b3) | (a4 ^ b4) | (a5 ^ b5) | (a6 ^ b6) | (a7 ^ b7) | (a8 ^ b8)))
            return;
        to[0] = a0; to[1] = a1; to[2] = a2; to[3] = a3; to[4] = a4; to[5] = a5; to[6] = a6; to[7] = a7; to[8] = a8;
    } else
#ifdef __ALTIVEC__
    if (count == 12u && !(addr & 3u)) {
        const vector unsigned char by = vec_lvsl(0, from);
        const vector unsigned int q0 = vec_ld(0, (const u32 *)from), q1 = vec_ld(16, (const u32 *)from),
                                  q2 = vec_ld(32, (const u32 *)from), q3 = vec_ld(47, (const u32 *)from);
        /* values that lie on a boundary have nothing of the next sixteen bytes: then only the first of the two counts */
        const vector unsigned int v0 = vec_perm(q0, q1, by), v1 = vec_perm(q1, q2, by), v2 = vec_perm(q2, q3, by);
        const vector unsigned int o0 = vec_xor(v0, vec_ld(0, to)), o1 = vec_xor(v1, vec_ld(0, to + 4)), o2 = vec_xor(v2, vec_ld(0, to + 8));
        if (vec_all_eq(vec_or(vec_or(o0, o1), o2), vec_splat_u32(0)))
            return;
        vec_st(v0, 0, to); vec_st(v1, 0, to + 4); vec_st(v2, 0, to + 8);
    } else
#endif
    {
        u32 other = 0;
        for (i = 0; i < count; i++)
            other |= to[i] ^ dol_be32(from + i * 4u);
        if (!other)
            return;
        for (i = 0; i < count; i++)
            to[i] = dol_be32(from + i * 4u);
    }
    g_xf_generation++;
    if (addr >= 0x500u) {
        g_xf_post_generation++; g_xf_rest_generation++; g_xf_rest_last = addr;
        g->xf.mirror_dirty_post = ~0ull;
    } else if (addr >= 0x400u) {
        g->xf.mirror_dirty_nrm = ~0u;
    } else {
        if (addr + count > 120u) { g_xf_rest_generation++; g_xf_rest_last = addr; }
        g->xf.mirror_dirty_pos = ~0ull;
    }
}

/* Nearly every indexed load is one of a row of the same kind: three rows of a matrix (0x20) or a normal's nine numbers (0x28), out of
 * one list. What the list and the counters ask for is done once for the row, and the numbers are always written: nearly all
 * of them are new. Gives back where it stopped: at the end of the row, or at one that is not like that. */
static const u8 *xf_row(GXState *g, const u8 *p, const u8 *end)
{
    const u8 op = *p, normal = op >> 3 & 1;
    const u32 base = g->parser.cp.array_base[12u + normal], stride = g->parser.cp.array_stride[12u + normal];
    u32 from = 0, room = 0, any = 0;
#ifdef __ALTIVEC__
    vector unsigned int other = vec_splat_u32(0);
#endif
    while (end - p >= 5 && *p == op) {
        const u32 w = dol_be32(p + 1), addr = w & 0xFFFu, src = base + (w >> 16) * stride;
        if (normal ? (w & 0xF000u) != 0x8000u || addr - 0x400u > 0x60u - 9u : (w & 0xF003u) != 0xB000u || addr > 120u - 12u)
            break;
        if (src - from >= room) {           /* another stretch of memory than the last ones */
            const u32 span = mem_valid_span(src);
            if (span < 48u) break;
            from = src; room = span - 47u;
        }
        if (end - p >= 20 && p[15] == op)   /* the matrix after the next two: the game has just written it, on the other thread */
            __builtin_prefetch(g_renderer_arena + mem_fold(base + (dol_be32(p + 16) >> 16) * stride));
        const u8 *const at = g_renderer_arena + mem_fold(src);
        u32 *const to = g->xf.mem + addr;
#ifdef __ALTIVEC__
        if (!normal) {
            const vector unsigned char by = vec_lvsl(0, at);
            const vector unsigned int q0 = vec_ld(0, (const u32 *)at), q1 = vec_ld(16, (const u32 *)at),
                                      q2 = vec_ld(32, (const u32 *)at), q3 = vec_ld(47, (const u32 *)at);
            const vector unsigned int v0 = vec_perm(q0, q1, by), v1 = vec_perm(q1, q2, by), v2 = vec_perm(q2, q3, by);
            other = vec_or(other, vec_or(vec_xor(v0, vec_ld(0, to)), vec_or(vec_xor(v1, vec_ld(0, to + 4)), vec_xor(v2, vec_ld(0, to + 8)))));
            vec_st(v0, 0, to); vec_st(v1, 0, to + 4); vec_st(v2, 0, to + 8);
            p += 5;
            continue;
        }
#endif
        {
            const u32 a0 = dol_be32(at), a1 = dol_be32(at + 4), a2 = dol_be32(at + 8), a3 = dol_be32(at + 12), a4 = dol_be32(at + 16),
                      a5 = dol_be32(at + 20), a6 = dol_be32(at + 24), a7 = dol_be32(at + 28), a8 = dol_be32(at + 32);
            any |= (a0 ^ to[0]) | (a1 ^ to[1]) | (a2 ^ to[2]) | (a3 ^ to[3]) | (a4 ^ to[4]) | (a5 ^ to[5]) | (a6 ^ to[6]) | (a7 ^ to[7]) | (a8 ^ to[8]);
            to[0] = a0; to[1] = a1; to[2] = a2; to[3] = a3; to[4] = a4; to[5] = a5; to[6] = a6; to[7] = a7; to[8] = a8;
        }
#ifndef __ALTIVEC__
        if (!normal) for (unsigned k = 9; k < 12u; k++) { const u32 v = dol_be32(at + 4u * k); any |= to[k] ^ v; to[k] = v; }
#endif
        p += 5;
    }
#ifdef __ALTIVEC__
    if (!vec_all_eq(other, vec_splat_u32(0))) any = 1;
#endif
    if (any) {
        g_xf_generation++;
        if (normal) g->xf.mirror_dirty_nrm = ~0u; else g->xf.mirror_dirty_pos = ~0ull;
    }
    return p;
}

/* Indexed loads, a row of them: a body sets every bone it uses like this before each of its shapes. Five bytes each,
 * the command, then index, count and address. Gives back where the row ends. */
const u8 *gx_state_load_rows(GXState *g, const u8 *p, const u8 *end)
{
    const GXCPRegs *const cp = &g->parser.cp;
    while (end - p >= 5 && (*p & 0xE7u) == 0x20u) {
        if ((*p & 0xF7u) == 0x20u) {
            const u8 *const q = xf_row(g, p, end);
            if (q != p) { p = q; continue; }
        }
        const u32 w = dol_be32(p + 1), addr = w & 0xFFFu, count = (w >> 12 & 15u) + 1u;
        const unsigned array = 12u + (*p >> 3 & 3u);
        const u32 src = cp->array_base[array] + (w >> 16) * cp->array_stride[array];
        if (end - p >= 20 && (p[15] & 0xE7u) == 0x20u) {    /* the matrix after the next two: the game has just written it, on the other thread */
            const unsigned later = 12u + (p[15] >> 3 & 3u);
            __builtin_prefetch(g_renderer_arena + mem_fold(cp->array_base[later] + (dol_be32(p + 16) >> 16) * cp->array_stride[later]));
        }
        if (XF_MATRICES(addr, count) && mem_valid_span(src) >= count * 4u)
            xf_places(g, addr, g_renderer_arena + mem_fold(src), count);
        else
            gx_state_load_index(g, *p, (u16)(w >> 16), (u16)addr, (u8)count);
        p += 5;
    }
    return p;
}

void gx_state_load_xf(GXState *g, u16 addr, const void *from, unsigned count)
{
    u32 values[16];
    if (count - 1u < 16u && XF_MATRICES(addr, count)) {
        xf_places(g, addr, (const u8 *)from, count);
        return;
    }
    if (count > 16u)
        return;                         /* a load has sixteen at most */
    if ((u32)addr + count <= XF_MEM_SIZE) {     /* the same again? Before anything is copied */
        const u32 *const have = g->xf.mem + addr;
        unsigned k = 0;
        while (k < count && have[k] == dol_be32((const u8 *)from + k * 4u))
            k++;
        if (k == count)
            return;
    }
    for (unsigned k = 0; k < count; k++)
        values[k] = dol_be32((const u8 *)from + k * 4u);
    if (xf_unchanged(g, addr, values, count))
        return;
    g_xf_generation++;
    if (!XF_ONLY_PLACES(addr, count)) {
        unsigned k;
        for (k = 0; k < count; k++) {
            if (addr + k < XF_MEM_SIZE && g->xf.mem[addr + k] == values[k]) continue;
            if (addr + k == XF_MAT) { g_xf_mat_generation++; continue; }
            g_xf_rest_generation++; g_xf_rest_last = addr + k;
            break;
        }
        /* what is behind the one that ended the loop */
        if (k < count && addr + k < XF_MAT && addr + count > XF_MAT) g_xf_mat_generation++;
    }
    unsigned i;
    int prog = 0;

    for (i = 0; i < count; i++) {
        u16 a = (u16)(addr + i);
        if (a < XF_MEM_SIZE && g->xf.mem[a] == values[i])
            continue;                   /* nothing hangs on a word that stays */
        if (a >= XF_MEM_SIZE) {
            /* Beyond what we model. Reported once rather than per write,
             * because a title that does this does it every frame. */
            LOG_WARN_ONCE(LOG_VIDEO, "XF write to %04x is outside modelled memory",
                          a);
            continue;
        }
        if (xf_addr_affects_program(a) && g->xf.mem[a] != values[i])
            prog = 1;
        if (g->xf.mem[a] != values[i])
            xf_note_region(a);
        g->xf.mem[a] = values[i];
        xf_mirror_touch(&g->xf, a);
        xf_decode(&g->xf, a);
    }
    if (prog)
        g_prog_generation++;
}

/* Bumped on every BP write, the counterpart of g_xf_generation.
 *
 * The renderer's shader lookup hashes the whole XF and TEV state on EVERY
 * draw, and the hash walk -- not the table probe -- is what it costs. A title
 * sets a material and issues many draws with it, so the hash almost always
 * produces the answer it produced last time. With both generations available
 * the lookup can tell "nothing has changed" in two compares. */
u32 g_bp_generation;

/* BP writes that act rather than set state: the pixel engine's finish and
 * tokens, the EFB copy, the TLUT load, cache invalidations, and the mask
 * that applies to the next write. Everything else only records a value. */
static int bp_write_acts(u8 reg)
{
    return reg == BP_SET_DRAWDONE || reg == BP_PE_TOKEN || reg == BP_PE_TOKEN_INT ||
           reg == BP_TRIGGER_EFB_COPY || (reg >= 0x64u && reg <= 0x68u) || reg == BP_BP_MASK;
}

u32 g_bp_rest_generation;       /* the same without colour register c0 (tev_program.h, g_tev_carry) */
u32 g_bp_by[256];               /* which registers changed, for the log */

void gx_state_load_bp(GXState *g, u8 reg, u32 value)
{
    /* The mask alone changes nothing yet; the write after it is judged by what it leaves. */
    if (reg == BP_BP_MASK) {
        g->bp.raw[BP_BP_MASK] = value & 0x00FFFFFFu;
        return;
    }
    /* 0xE0..0xE7 are two sets in one, the registers and the constants: what the other one got last says nothing. */
    if (reg >= 0xE0u && reg <= 0xE7u && g->bp.tev_last[value >> 23 & 1u][reg - 0xE0u] == (value & 0x00FFFFFFu)) {
        g->bp.raw[BP_BP_MASK] = 0x00FFFFFFu;
        return;
    }
    {   /* The value the write would leave, with a pending mask applied as
         * bp_write applies it (not to the TEV colour registers). */
        const u32 mask = g->bp.raw[BP_BP_MASK];
        u32 v = value & 0x00FFFFFFu;
        if (mask != 0x00FFFFFFu && (reg < 0xE0u || reg > 0xE7u))
            v = (g->bp.raw[reg] & ~mask) | (v & mask);
        if (v == g->bp.raw[reg] && !bp_write_acts(reg)) {
            g->bp.raw[BP_BP_MASK] = 0x00FFFFFFu;   /* the mask is spent either way */
            return;
        }
    }
    g_bp_generation++;
    g_bp_by[reg]++;
    if ((reg != 0xE2u && reg != 0xE3u) || value >> 23 & 1u) g_bp_rest_generation++;
    {
        u32 masked = value & 0x00FFFFFFu;
        if (g->bp.raw[reg] != masked &&
            bp_affects_program(reg, g->bp.raw[reg], masked))
            g_prog_generation++;
    }
    u64 before = g->bp.copies;

    bp_write(&g->bp, reg, value);

    /* An EFB copy is the only BP write with a side effect, and it is the one
     * that makes anything visible, so it is forwarded rather than left for the
     * backend to notice by polling. */
    if (g->bp.copies != before && g->backend.efb_copy)
        g->backend.efb_copy(g->backend.ctx, g, &g->bp.copy);
}

void gx_state_draw(GXState *g, GXPrimitive prim, unsigned vat,
                   u16 vertex_count, u32 data_addr, u32 vertex_size)
{

    if (!g->backend.draw) {
        g->draws_dropped++;
        return;
    }
    g->backend.draw(g->backend.ctx, g, prim, vat, vertex_count,
                    data_addr, vertex_size);
}

void gx_state_draw_run(GXState *g, unsigned vat, u32 cmd_addr, u32 cmd_bytes,
                       u32 prims, u32 verts, u32 nidx, u32 vertex_size)
{
    if (!g->backend.draw_run) {
        g->draws_dropped += prims;
        return;
    }
    g->backend.draw_run(g->backend.ctx, g, vat, cmd_addr, cmd_bytes, prims,
                        verts, nidx, vertex_size);
}

void gx_state_load_index(GXState *g, u8 which, u16 index, u16 xf_addr, u8 count)
{
    const GXCPRegs *cp = &g->parser.cp;
    unsigned array;
    u32 src;
    const u8 *host;
    unsigned i;

    /* The four index commands name four different arrays. Their numbering is
     * the hardware's and does not follow from the opcode arithmetically, which
     * is why it is a table rather than a shift. */
    switch (which) {
    /* CP arrays 12-15, NOT 0-3. Arrays 0-11 are the vertex ATTRIBUTE arrays
     * (positions, normals, colours, texcoords); the four indexed-XF commands
     * have their own bases at 12-15 (Dolphin: CPArray::XF_A..XF_D). Reading
     * from 0-3 fetched "matrices" out of the position/normal vertex data --
     * every skinned or matrix-palette object (i.e. ALL 3D models) transformed
     * by garbage and left the screen: menus survived because their direct
     * XF loads use matrix 0 via the command stream. */
    case GX_LOAD_INDX_A: array = 12; break;  /* position matrices */
    case GX_LOAD_INDX_B: array = 13; break;  /* normal matrices   */
    case GX_LOAD_INDX_C: array = 14; break;  /* texture matrices  */
    case GX_LOAD_INDX_D: array = 15; break;  /* light objects     */
    default: return;
    }

    src = cp->array_base[array] + (u32)index * cp->array_stride[array];
    /* One translation for the whole run instead of a region scan per word:
     * a skinned model loads a 12-word matrix this way per bone per draw. */
    host = (mem_valid_span(src) >= (u32)count * 4u) ? (const u8 *)mem_ptr(src)
                                                    : NULL;
    if (host && count - 1u < 16u && XF_MATRICES(xf_addr, count)) {
        xf_places(g, xf_addr, host, count);
        return;
    }
    {
        u32 words[16];
        if (count <= 16u) {
            for (i = 0; i < count; i++)
                words[i] = host ? dol_be32(host + i * 4u) : mem_read32(src + i * 4u);
            if (xf_unchanged(g, xf_addr, words, count))
                return;
        }
    }
    g_xf_generation++;
    if (!XF_ONLY_PLACES(xf_addr, count)) { g_xf_rest_generation++; g_xf_mat_generation++; g_xf_rest_last = xf_addr; }

    for (i = 0; i < count; i++) {
        u16 a = (u16)(xf_addr + i);
        if (a >= XF_MEM_SIZE)
            break;
        {
            u32 w = host ? dol_be32(host + i * 4u) : mem_read32(src + i * 4u);
            if (xf_addr_affects_program(a) && g->xf.mem[a] != w)
                g_prog_generation++;
            if (g->xf.mem[a] != w)
                xf_note_region(a);
            g->xf.mem[a] = w;
            xf_mirror_touch(&g->xf, a);
        }
        xf_decode(&g->xf, a);
    }
}

/* ------------------------------------------------------------------ */

u32 g_cp_generation;

/* CP register loads. The command parser lives in the runtime now
 * (gx_hw.cpp) and hands every load here, so the vertex descriptor, attribute
 * tables and array bases the renderer reads stay in GXState. */
void gx_state_load_cp(GXState *g, u8 reg, u32 value)
{
    GXCPRegs *cp = &g->parser.cp;
    unsigned n = reg & 0x0Fu;

    {   /* What is there already changes nothing: small shapes go on sharing a draw */
        const u32 *was = NULL;
        switch (reg & 0xF0u) {
        case CP_REG_MATINDEX_A:  was = &cp->matindex_a; break;
        case CP_REG_MATINDEX_B:  was = &cp->matindex_b; break;
        case CP_REG_VCD_LO:      was = &cp->vcd_lo; break;
        case CP_REG_VCD_HI:      was = &cp->vcd_hi; break;
        case CP_REG_VAT_A:       if (n < GX_NUM_VAT) was = &cp->vat_a[n]; break;
        case CP_REG_VAT_B:       if (n < GX_NUM_VAT) was = &cp->vat_b[n]; break;
        case CP_REG_VAT_C:       if (n < GX_NUM_VAT) was = &cp->vat_c[n]; break;
        case CP_REG_ARRAY_BASE:  was = &cp->array_base[n]; break;
        case CP_REG_ARRAY_STRIDE:was = &cp->array_stride[n]; break;
        default: break;
        }
        if (was && *was == value) return;
    }
    g_cp_generation++;

    switch (reg & 0xF0u) {
    case CP_REG_MATINDEX_A:  cp->matindex_a = value; break;
    case CP_REG_MATINDEX_B:  cp->matindex_b = value; break;
    case CP_REG_VCD_LO:
        if (cp->vcd_lo != value) {
            cp->vcd_lo = value;
            g_prog_generation++;
        }
        break;
    case CP_REG_VCD_HI:
        if (cp->vcd_hi != value) {
            cp->vcd_hi = value;
            g_prog_generation++;
        }
        break;
    case CP_REG_VAT_A:       if (n < GX_NUM_VAT) cp->vat_a[n] = value; break;
    case CP_REG_VAT_B:       if (n < GX_NUM_VAT) cp->vat_b[n] = value; break;
    case CP_REG_VAT_C:       if (n < GX_NUM_VAT) cp->vat_c[n] = value; break;
    case CP_REG_ARRAY_BASE:  cp->array_base[n]   = value; break;
    case CP_REG_ARRAY_STRIDE:cp->array_stride[n] = value; break;
    default:
        break;
    }
}

static u16 gx_guest_read16(u32 addr) { return mem_read16(addr); }
static const u8 *gx_guest_span(u32 addr, u32 bytes) { return mem_valid_span(addr) >= bytes ? g_renderer_arena + mem_fold(addr) : NULL; }

void gx_state_init(GXState *g, const GXBackend *backend)
{
    memset(g, 0, sizeof *g);
    if (backend)
        g->backend = *backend;

    bp_reset(&g->bp);
    /* After both wipes, or it would be cleared (bp_reset's is the second): the palette loader needs a way
     * to read guest memory and gx_state is the layer that legitimately has
     * one. */
    g->bp.read16 = gx_guest_read16;
    g->bp.span = gx_guest_span;
    /* Everything is unmirrored at the start: the first draw uploads it all. */
    g->xf.mirror_dirty_pos  = ~0ull;
    g->xf.mirror_dirty_post = ~0ull;
    g->xf.mirror_dirty_nrm  = ~0u;
}

void gx_state_reset(GXState *g)
{
    GXBackend saved = g->backend;
    gx_state_init(g, &saved);
}


