/* gx_render.c — see gx_render.h. */
#include "../../../../src/hd_textures.h"
#include "gx_render.h"
#include "rsx_video.h"
#include "rsx_shader.h"
#include "vertex_loader.h"
#include "spu_vtx_shared.h"
int vtx_build_spu_job(const GXCPRegs *cp, unsigned vat, u32 stream_addr,
                      unsigned count, u64 dest_ea, SpuVtxJob *job);
#include <altivec.h>
/* Four floats from a 4-byte-aligned address, without staging them through
 * a scalar copy (which costs a load-hit-store on the PPE). */
static inline vector float vld_u(const u32 *p)
{
    const float *f = (const float *)p;
    return vec_perm(vec_ld(0, f), vec_ld(15, f), vec_lvsl(0, f));
}
/* One of the four in all four places. vec_splat of floats becomes a store, a load and a store and a load of the one number
 * with this compiler (it goes by vec_extract): four waits of forty cycles for what is one instruction. The builtin of that instruction fares the same. */
#define VSPLAT(v, n) __extension__ ({ vector float all_; __asm__("vspltw %0,%1,%2" : "=v"(all_) : "v"((vector float)(v)), "i"(n)); all_; })
#include "tev_program.h"
#include "fp_tidy.h"
#include "xf_program.h"
#include "vp_emitter.h"
#include "fp_emitter.h"
#include "../../common/log.h"
#include "../../core/mem/dirty_pages.h"
#include "../../core/mem/memmap.h"
/* PHASE PROFILE: the renderer's own CPU cost, split four ways.  See main.c. */
#include "../../common/phase_prof.h"

#include <string.h>
#include <stddef.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <rsx/rsx.h>
#include "vram.h"
#include <altivec.h>


GXRenderStats g_gx_render;
static u32 s_tex_frame;    /* bumped per presented frame for hash throttling */

/* ------------------------------------------------------------------ */
/* Texture cache                                                        */
/*                                                                      */
/* GX textures decode to RGBA8 (texture_decode.c) into RSX-visible memory,      */
/* once per distinct (address, format, size) -- menu art is loaded once and     */
/* sampled for thousands of frames, so decode cost is irrelevant and lookup     */
/* cost is a hash probe. The decoded bytes are R,G,B,A in memory; the sampler   */
/* reads A8R8G8B8, so a channel remap on the unit puts each component back.     */
/*                                                                              */
/* Invalidation is deliberately absent for now: nothing evicts, and CPU writes  */
/* to texture memory between draws are not tracked. Menus survive this;         */
/* render-to-texture effects will need an efb-copy hook when they matter.       */
/* ------------------------------------------------------------------ */

#include "texture_decode.h"
#include "pad_pictures.h"
#include "efb_copy.h"

#include "tex_chain.h"

#define TEXCACHE_SLOTS 2048
#define TEX_QUARANTINE_MAX 1024

typedef struct {
    void *ptr;
    u32   need;      /* free once the frame fence reaches this value */
} TexQuarantine;

static TexQuarantine s_tex_quarantine[TEX_QUARANTINE_MAX];
static unsigned      s_tex_quarantine_n;

/* Free quarantined RSX allocations the GPU has finished with.
 *
 * gx_render_frame_begin emits fence value F+1 when frame F's draws are all
 * queued, so a buffer released during frame F is free once the fence reads
 * F+1. A fixed "three frames later" guess frees memory a GPU that has fallen
 * behind is still sampling. `force_all` (an allocation just failed) fences
 * everything queued so far and waits for it, bounded; rsxSetWaitForIdle would
 * not do that -- it only queues a GPU-side wait and returns. */
static void tex_quarantine_reap(u32 cur_frame, int force_all)
{
    unsigned i = 0;
    u32 done;
    if (s_tex_quarantine_n == 0)
        return;
    if (force_all) {
        if (!rsx_fence_wait(cur_frame + 1u))
            return;                 /* GPU did not get there: keep them */
        done = cur_frame + 1u;
    } else {
        done = rsx_fence_done();
    }
    while (i < s_tex_quarantine_n) {
        if ((s32)(done - s_tex_quarantine[i].need) >= 0) {
            if (s_tex_quarantine[i].ptr)
                rsx_release_block(s_tex_quarantine[i].ptr);
            s_tex_quarantine[i] = s_tex_quarantine[--s_tex_quarantine_n];
        } else {
            i++;
        }
    }
}

static void tex_quarantine_push(void *ptr)
{
    if (!ptr)
        return;
    if (s_tex_quarantine_n >= TEX_QUARANTINE_MAX)
        tex_quarantine_reap(s_tex_frame, 1);
    if (s_tex_quarantine_n < TEX_QUARANTINE_MAX) {
        s_tex_quarantine[s_tex_quarantine_n].ptr  = ptr;
        s_tex_quarantine[s_tex_quarantine_n].need = s_tex_frame + 1u;
        s_tex_quarantine_n++;
    }
    /* Still full after a forced reap means the GPU fence timed out. The
     * buffer leaks: safe, where freeing what the RSX may still read is not. */
}

typedef struct {
    u32   addr;
    u16   width, height;
    u8    fmt;
    u8    valid;
    u32   offset;               /* RSX offset of the decoded pixels */
    u32   pitch;                /* bytes per row, 64-byte aligned      */
    u32  *pixels;               /* CPU view, for the debug thumbnails */
    u8    mips;                 /* uploaded mip levels (1 = no chain)  */
    u8    kept;                 /* TEX_FULL and so on: how it is stored */
    u8    painted;              /* its smaller levels show something else */
    u32   chash;                /* sampled content hash of the guest bytes */
    u32   hash_frame;           /* frame last bound (eviction age) */
    u32   clean_seq;            /* dirty_seq() at which the bytes were last
                                 * known to match the decode */
    u32   bytes;                /* guest bytes the decode was made from */
    u32   pal;                  /* hash of the palette it was decoded with */
    u32   check_frame;          /* when the bytes were last looked at */
    u32   made;                 /* which decode this is */
    u8    stale;                /* the bytes changed: decode again */
    u8    pads;                 /* buttons were drawn into it (pad_pictures.c) */
    int   hd;                   /* its picture in a texture pack, or -1 */
    u32   tlut;                 /* palette selector -- same address + different
                                 * palette is a DIFFERENT texture (character
                                 * icons visibly duplicated without this) */
} TexEntry;

/* Four bytes a texel; one, for those with brightness only; or the game's own
 * compressed blocks (tex_chain.h). With a pitch of 0 it lies in the RSX's own
 * order, as the last two always do. */
enum { TEX_FULL, TEX_BRIGHT, TEX_DXT1 };

/* A linear texture's pitch is a hardware field with an alignment requirement:
 * the RSX reads rows 64 bytes at a time and a pitch that is not a multiple of
 * 64 is not a slightly-slow texture, it is a texture whose rows start in the
 * wrong place -- the image shears progressively down the screen. Most Wii art
 * is an awkward width (233x167 buttons, 831x316 panels, 8x167 slivers: three
 * of the five distinct textures on the title screen), so this is the common
 * case rather than the exotic one. The decoded image is written into a
 * padded buffer; the padding is never sampled. */
static u32 tex_pitch_for(unsigned width)
{
    return ((u32)width * 4u + 63u) & ~63u;
}

static TexEntry s_texcache[TEXCACHE_SLOTS];
static unsigned efb_surf_let_go(u32 age);
static unsigned sheets_let_go(u32 age);

/* Graphics memory for a texture or a copy of the screen. When there is none,
 * the textures of courses left long ago go first: until now one only went when
 * another needed its place in the table, so after an hour of play every new
 * copy was refused, picture after picture. (NSMBW port.) */
static void *tex_memalign(u32 align, u32 bytes)
{
    static const u32 k_age[4] = {3600u, 600u, 60u, 4u};
    static u32 refused_at, refused_bytes;
    static unsigned said;
    void *m = rsxMemalign(align, bytes);
    unsigned a, i, let_go = 0, copies = 0;
    if (m)
        return m;
    /* Only what is as large: a copy of the screen that finds no room must not
     * keep the sheet with the ground on it, half its size, from looking. */
    if (refused_at && s_tex_frame - refused_at < 8u && bytes >= refused_bytes)
        return NULL;                    /* looked just now; what the HD pictures give back takes seven */
    tex_quarantine_reap(s_tex_frame, 1);
    m = rsxMemalign(align, bytes);
    /* A texture is made again when it is needed. A copy of the screen is not:
     * some are drawn once and used for as long as the course lasts. So copies
     * something may still show go only when no texture is left to. */
    for (a = 0; !m && a < 7; a++) {
        if (a >= 4) {
            copies += efb_surf_let_go(k_age[a - 4]);
            tex_quarantine_reap(s_tex_frame, 1);
            m = rsxMemalign(align, bytes);
            continue;
        }
        copies += efb_surf_let_go(0) + sheets_let_go(k_age[a]);   /* those nothing can show any more */
        for (i = 0; i < TEXCACHE_SLOTS; i++) {
            TexEntry *e = &s_texcache[i];
            if (!e->valid || !e->pixels || s_tex_frame - e->hash_frame < k_age[a])
                continue;
            tex_quarantine_push(e->pixels);
            e->pixels = NULL;
            e->valid = 0;
            g_gx_render.texture_evictions++;
            let_go++;
        }
        tex_quarantine_reap(s_tex_frame, 1);
        m = rsxMemalign(align, bytes);
    }
    if (!m) {
        hd_drop();                      /* free a few pictures from now */
        refused_at = s_tex_frame | 1u; refused_bytes = bytes;
    }
    if (said < 40) {
        said++;
        LOG_INFO(LOG_CORE, "graphics memory was full: %u textures and %u copies of the screen let go for %u bytes, %s", let_go, copies, bytes, m ? "which there are now" : "still not enough");
    }
    return m;
}

/* Sampled hash of the texture's guest bytes. The cache was keyed by address,
 * format and size alone, so a texture the CPU rewrites in place -- the THP
 * video player uploads new frames to the SAME address every frame -- kept
 * serving its first decode forever: the attract movie rendered as a flat
 * magenta wash (the YUV->RGB TEV fed stale luma). 64 strided samples catch a
 * rewritten frame with near certainty at negligible bind cost. */
static u32 tex_content_hash(const BPTexture *t)
{
    u32 bytes = tex_image_bytes((GXTextureFormat)t->format, t->width, t->height);
    u32 step = bytes > 256u ? bytes / 64u : 4u;
    u32 h = 2166136261u, off, i = 0;
    if (!bytes) return 0;
    step &= ~3u;
    if (!step) step = 4u;
    /* Each sample lands somewhere else inside its step: an even power of two
     * would look at the left edge of a wide sheet and nowhere else. */
    /* Each lies in a line of its own, which is asked for six samples before. */
    {
        u32 place[8], k = 0, next = 0;
        for (; k < 6u && next + 4u <= bytes; k++, next += step) {
            place[k] = t->address + next + (((k * 2654435761u) >> 8) % step & ~3u);
            __builtin_prefetch(mem_ptr(place[k]));
        }
        for (off = 0; off + 4 <= bytes; off += step, i++) {
            const u32 at = place[i & 7u];
            if (next + 4u <= bytes) {
                place[k & 7u] = t->address + next + (((k * 2654435761u) >> 8) % step & ~3u);
                __builtin_prefetch(mem_ptr(place[k & 7u]));
                k++; next += step;
            }
            h ^= mem_read32(at);
            h *= 16777619u;
        }
    }
    return h;
}

/* Has anything written this entry's guest bytes since it was validated?
 *
 * The console's own rule is that the GPU only sees CPU writes the game has
 * pushed out with DCFlushRange/DCStoreRange, and device writes arrive by DMA;
 * dirty_pages records both. So an entry whose pages carry no newer stamp is
 * still exactly what was decoded, with no read of the texture itself. The
 * common case -- no mark anywhere since the last check -- is one compare. */
/* Texture-path counters for the PROF block: where the texture phase goes. */
u64 g_tex_binds, g_tex_last_hits, g_tex_probes, g_tex_rescans, g_tex_rescan_pages,
    g_tex_rehash, g_tex_unit_skips, g_tex_loads;

static u32 tex_content_hash(const BPTexture *t);

/* NSMBW unpacks a course's tile sheets over the previous course's without a
 * flush that reaches us, so now and then the bytes themselves are looked at:
 * large images every fourth picture, small ones every thirty-second. */
static int tex_entry_clean(TexEntry *e)
{
    u32 now = dirty_seq();
    if (e->stale)
        return 0;
    if (s_tex_frame - e->check_frame >= (e->bytes >= 65536u ? 4u : 32u)) {
        BPTexture t;
        memset(&t, 0, sizeof t);
        t.address = e->addr; t.width = e->width; t.height = e->height; t.format = e->fmt;
        e->check_frame = s_tex_frame;
        if (tex_content_hash(&t) != e->chash) { e->stale = 1; return 0; }
    }
    if (now == e->clean_seq)
        return 1;
    g_tex_rescans++;
    g_tex_rescan_pages += (e->bytes + 4095u) >> 12;
    if (dirty_since(e->addr, e->bytes, e->clean_seq))
        return 0;
    e->clean_seq = now;
    return 1;
}

/* Large images that change while they are in use.
 *
 * NSMBW animates single tiles inside a sheet of 256 KB and more, in some
 * courses every picture. Such an image is compared row of blocks by row of
 * blocks, and only the rows that differ are decoded, in place. It has no mip
 * chain from its first change on. When most of it is new (a film, another
 * course) it still gets a new buffer, as the RSX is reading the old one. */
static int tex_paletted(unsigned fmt);
/* A sheet of 1024x1024 used to be decoded whole into main memory first: 4 MB in
 * one piece, which there may not be after hours of play. The sheet was then not
 * drawn at all. Now a few lines at a time go through this, and nothing has to be
 * free. Only the renderer's thread decodes. */
#define TEX_BAND_LINES 16u
static u32 s_band[1024u * TEX_BAND_LINES] __attribute__((aligned(128)));
/* Lines y to y+n of an image, `n` and `y` multiples of eight or the image's end;
 * dst is where line y goes. argb: as the copies of the screen have it. */
static int tex_decode_bands(unsigned fmt, u32 addr, u32 w, u32 y, u32 n, u8 *dst, u32 pitch, int argb,
                            const u16 *pal, unsigned pal_n, unsigned pal_fmt)
{
    const u32 bh = tex_block_height((GXTextureFormat)fmt);
    u32 row_bytes, row, k;
    if (!bh || !w || w > 1024u || y % bh) return -1;
    row_bytes = tex_image_bytes((GXTextureFormat)fmt, w, bh);
    while (n) {
        const u32 lines = n < TEX_BAND_LINES ? n : TEX_BAND_LINES, at = addr + y / bh * row_bytes;
        const int rc = pal ? tex_decode_paletted((GXTextureFormat)fmt, at, w, lines, s_band, pal, pal_n, pal_fmt)
                           : tex_decode((GXTextureFormat)fmt, at, w, lines, s_band);
        if (rc != 0) return rc;
        if (argb) for (k = 0; k < w * lines; k++) s_band[k] = s_band[k] >> 8 | s_band[k] << 24;
        for (row = 0; row < lines; row++, dst += pitch) memcpy(dst, s_band + (size_t)row * w, (size_t)w * 4u);
        y += lines; n -= lines;
    }
    return 0;
}
#define TEX_ROWS 256u
typedef struct {
    u32 addr, wh, fmt, used, made, since;      /* made: the decode the hashes are of */
    u32 bytes, n, bh, stamp;            /* bytes and lines of a row, rows     */
    u64 h[TEX_ROWS];
    u32 at[TEX_ROWS];                   /* stamp of the row's last change     */
} TexRows;
static TexRows s_rows[12];
static struct { u32 full, bright, dxt, painted, sheets, rows, worst, worst_wh, worst_fmt; u64 full_t, rows_t, sheet_t, worst_t; } s_texcost;
static u64 tex_clock(void) { u64 t; do __asm__ volatile("mftb %0" : "=r"(t)); while (!(t & 0xFFFFFFFFu)); return t; }

static TexRows *rows_find(u32 addr, u32 w, u32 h, u32 fmt)
{
    unsigned i;
    for (i = 0; i < 12u; i++)
        if (s_rows[i].n && s_rows[i].addr == addr && s_rows[i].wh == (w << 16 | h) && s_rows[i].fmt == fmt) {
            s_rows[i].used = s_tex_frame;
            return &s_rows[i];
        }
    return NULL;
}
static void rows_want(const TexEntry *e)
{
    const u32 bh = e->fmt == GX_TF_I4 || e->fmt == GX_TF_CMPR ? 8u : 4u;
    TexRows *r = &s_rows[0];
    unsigned i;
    if (e->bytes < 32768u || tex_paletted(e->fmt) || e->height % bh || e->height / bh > TEX_ROWS ||
        rows_find(e->addr, e->width, e->height, e->fmt))
        return;
    for (i = 1; i < 12u; i++) if (!s_rows[i].n || (r->n && s_rows[i].used < r->used)) r = &s_rows[i];
    memset(r, 0, sizeof *r);
    r->addr = e->addr; r->wh = (u32)e->width << 16 | e->height; r->fmt = e->fmt; r->used = r->since = s_tex_frame;
    r->bh = bh; r->n = e->height / bh;
    r->bytes = tex_image_bytes((GXTextureFormat)e->fmt, e->width, bh);
}
static u64 row_hash(const TexRows *r, u32 i)
{
    const u64 *p = (const u64 *)mem_ptr(r->addr + i * r->bytes);
    u64 h = 14695981039346656037ull;
    u32 n = r->bytes / 8u;
    if (!p) return 0;
    while (n--) { h = (h ^ *p++) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    return h;
}
/* The rows' hashes for an image just decoded in full. */
static void rows_made(const TexEntry *e)
{
    TexRows *r = rows_find(e->addr, e->width, e->height, e->fmt);
    u32 i;
    if (!r) return;
    for (i = 0; i < r->n; i++) r->h[i] = row_hash(r, i);
    r->made = e->made;
    r->stamp++;
}
/* Brings a changed image up to date row by row; 0 if it has to be decoded anew. */
static int rows_update(TexEntry *e)
{
    static u64 now[TEX_ROWS];
    static u8 differs[TEX_ROWS];
    TexRows *r = rows_find(e->addr, e->width, e->height, e->fmt);
    const u64 t0 = tex_clock();
    const u32 seq = dirty_seq();
    u32 i, k, x, changed = 0;
    BPTexture t;
    if (!r || r->made != e->made || !e->pitch || !e->pixels) return 0;
    for (i = 0; i < r->n; i++) {
        differs[i] = 0;
        if (!e->stale && !dirty_since(r->addr + i * r->bytes, r->bytes, e->clean_seq)) continue;
        now[i] = row_hash(r, i);
        if (now[i] != r->h[i]) { differs[i] = 1; changed++; }
    }
    if (changed > r->n / 2u) return 0;
    if (changed) {
        r->stamp++;
        for (i = 0; i < r->n; i = k) {
            for (k = i + 1u; k < r->n && differs[k] == differs[i]; k++) ;
            if (!differs[i]) continue;
            if (tex_decode_bands(e->fmt, r->addr, e->width, i * r->bh, (k - i) * r->bh,
                                 (u8 *)e->pixels + (size_t)(i * r->bh) * e->pitch, e->pitch, 0, NULL, 0, 0) != 0) return 0;
            for (x = i; x < k; x++) { r->h[x] = now[x]; r->at[x] = r->stamp; }
        }
        s_texcost.rows += changed;
        rsxInvalidateTextureCache(rsx_context(), GCM_INVALIDATE_TEXTURE);
    }
    memset(&t, 0, sizeof t);
    t.address = e->addr; t.width = e->width; t.height = e->height; t.format = e->fmt;
    e->chash = tex_content_hash(&t);
    e->clean_seq = seq; e->stale = 0; e->check_frame = s_tex_frame;
    s_texcost.rows_t += tex_clock() - t0;
    return 1;
}
/* What textures cost since the last time this was asked. */
void gx_render_texture_cost(char *out, unsigned n)
{
    snprintf(out, n, "%u decoded (%.1f ms; %u in one byte a texel, %u left compressed, %u with smaller levels painted), %u rows (%.1f ms), %u tile sheets (%.1f ms); most: %08x %ux%u format %u (%.1f ms)",
             (unsigned)s_texcost.full, (double)s_texcost.full_t / 79800.0, (unsigned)s_texcost.bright, (unsigned)s_texcost.dxt, (unsigned)s_texcost.painted, (unsigned)s_texcost.rows, (double)s_texcost.rows_t / 79800.0,
             (unsigned)s_texcost.sheets, (double)s_texcost.sheet_t / 79800.0, (unsigned)s_texcost.worst, (unsigned)(s_texcost.worst_wh >> 16),
             (unsigned)(s_texcost.worst_wh & 0xFFFFu), (unsigned)s_texcost.worst_fmt, (double)s_texcost.worst_t / 79800.0);
    memset(&s_texcost, 0, sizeof s_texcost);
}

static TexEntry *s_tex_last;
static u32 s_tex_last_addr, s_tex_last_fmt, s_tex_last_wh, s_tex_last_tlut;
static TexEntry *s_unit_e[8];
static u32 s_unit_mode0[8], s_unit_mode1[8], s_unit_frame[8];

static void tex_remember(TexEntry *e, const BPTexture *t)
{
    s_tex_last = e;
    s_tex_last_addr = t->address;
    s_tex_last_fmt = t->format;
    s_tex_last_wh = ((u32)t->width << 16) | (u32)t->height;
    s_tex_last_tlut = t->tlut;
}

/* Palette memory is shared: a title loads another palette into the same slot
 * and draws the same indices with it. So the palette's contents belong to the
 * texture's identity, not only where it sits. (NSMBW port.) */
u32 g_tlut_gen = 1;
static int tex_paletted(unsigned fmt) { return fmt == GX_TF_C4 || fmt == GX_TF_C8 || fmt == GX_TF_C14X2; }
static u32 tex_palette_hash(const BPTexture *t, const BPState *bp)
{
    static struct { u32 tlut, fmt, gen, hash; } seen[32];
    const u32 avail = (u32)(sizeof bp->tlut_mem / sizeof bp->tlut_mem[0]);
    u32 slot, off, n, h, i;
    if (!tex_paletted(t->format))
        return 0;
    slot = (t->tlut ^ (t->tlut >> 5) ^ t->format) & 31u;
    if (seen[slot].gen == g_tlut_gen && seen[slot].tlut == t->tlut && seen[slot].fmt == t->format)
        return seen[slot].hash;
    off = (t->tlut & 0x3FFu) << 4;
    n = t->format == GX_TF_C4 ? 16u : t->format == GX_TF_C8 ? 256u : 16384u;
    if (off >= avail) off = 0;
    if (n > avail - off) n = avail - off;
    for (h = 2166136261u, i = 0; i < n; i++) { h ^= bp->tlut_mem[off + i]; h *= 16777619u; }
    seen[slot].tlut = t->tlut; seen[slot].fmt = t->format; seen[slot].gen = g_tlut_gen; seen[slot].hash = h;
    return h;
}

/* Whether an image lies in the RSX's own order, where the sampler repeats it by
 * itself (tev_program.c) and reads it quickest: known before it is made, since
 * its pixel program depends on it. Not one that changes a few rows at a time;
 * one that begins to do so in this picture is still made as its program was. */
static int tex_native(const BPTexture *t)
{
    const u32 w = t->width, h = t->height;
    const TexRows *r;
    if (w < 8 || h < 8 || w > 1024 || h > 1024 || (w & (w - 1)) || (h & (h - 1))) return 0;
    r = rows_find(t->address, w, h, t->format);
    return !r || r->since == s_tex_frame;
}
/* The palette of a texture: TLUT register, bits 0..9 its place in 32-byte
 * units, bits 10..11 its format (0 IA8, 1 RGB565, 2 RGB5A3). C4 has 16
 * entries, C8 256, C14X2 16384. */
static const u16 *tex_palette(const BPTexture *t, const BPState *bp, unsigned *n, unsigned *fmt)
{
    const unsigned avail = (unsigned)(sizeof bp->tlut_mem / sizeof bp->tlut_mem[0]);
    unsigned off = (t->tlut & 0x3FFu) << 4;
    *fmt = (t->tlut >> 10) & 3u;
    *n = t->format == GX_TF_C4 ? 16u : t->format == GX_TF_C8 ? 256u : 16384u;
    if (off >= avail) off = 0;
    if (*n > avail - off) *n = avail - off;
    return bp->tlut_mem + off;
}
/* An image in the RSX's own order with the game's own smaller levels, as many as
 * it lets itself use, straight into graphics memory. NULL when there is no room
 * for it: then it is made in rows, without them. */
static u32 *tex_make_native(const BPTexture *t, const BPState *bp, TexEntry *e)
{
    static u8 few[8192];
    const GXTextureFormat f = (GXTextureFormat)t->format;
    const u32 span = mem_valid_span(t->address);
    const u8 *in = (const u8 *)mem_ptr(t->address);
    const int bright = (f == GX_TF_I4 || f == GX_TF_I8) && in && !((uintptr_t)in & 3u);
    u32 w = t->width, h = t->height, at = 0, n, y, size, *to, was[4] = {0}, is[4] = {0};
    unsigned levels = 1, l;
    u8 *tight, *out;

    if (!tex_native(t)) return NULL;
    if ((t->mode0 >> 5) & 3u) {
        const unsigned all = chain_levels(w, h), last = (((t->mode1 >> 8) & 255u) + 15u) >> 4;
        levels = last + 1u < all ? last + 1u : all;
        for (l = 0; l < levels; l++) {
            at += tex_image_bytes(f, w >> l ? w >> l : 1, h >> l ? h >> l : 1);
            if (at > span) { levels = l ? l : 1; break; }
        }
    }
    e->painted = 0;
    if (f == GX_TF_CMPR && in && !((uintptr_t)in & 3u) && span >= w * h / 2u && !chain_dxt_clear(in, w, h, levels)) {
        to = (u32 *)tex_memalign(128, chain_dxt_bytes(w, h, levels, 0));
        if (!to) return NULL;
        chain_dxt(in, w, h, levels, to);
        if (levels > 1) e->painted = (u8)chain_cmpr_painted(in, w, h);
        e->kept = TEX_DXT1; s_texcost.dxt++;
    } else {
        size = chain_texels(w, h, levels) * (bright ? 1u : 4u);
        tight = (u8 *)malloc(w * h * (bright ? 1u : 4u));
        to = tight ? (u32 *)tex_memalign(128, (size + 3u) & ~3u) : NULL;
        if (!to) { free(tight); return NULL; }
        for (l = 0, at = 0, out = (u8 *)to; l < levels; l++) {
            if (bright) {
                if (at + tex_image_bytes(f, w, h) > span) memset(tight, 0, w * h);
                else chain_bright_level(in + at, f == GX_TF_I4, w, h, tight, few);
                chain_put8(tight, w, h, out); out += w * h;
            } else {
                int rc;
                if (tex_paletted(f)) {
                    unsigned pn, pf; const u16 *pal = tex_palette(t, bp, &pn, &pf);
                    rc = tex_decode_paletted(f, t->address + at, w, h, (u32 *)tight, pal, pn, pf);
                } else rc = tex_decode(f, t->address + at, w, h, (u32 *)tight);
                if (rc != 0) { free(tight); rsxFree(to); return NULL; }
                if (!l && at + tex_image_bytes(f, w, h) <= span) e->pads = (u8)pad_pictures(in, f, w, h, (u32 *)tight, w * 4u);
                chain_put32((const u32 *)tight, w, h, (u32 *)out); out += w * h * 4u;
            }
            if (levels > 1 && l < 2) chain_sum(tight, bright ? 1 : 4, w, h, !l, l ? is : was);
            at += tex_image_bytes(f, w, h);
            w = w > 1 ? w >> 1 : 1; h = h > 1 ? h >> 1 : 1;
        }
        free(tight);
        if (levels > 1) {
            n = t->width / 2u < 16u ? t->width / 2u : 16u; y = t->height / 2u < 16u ? t->height / 2u : 16u;
            e->painted = (u8)chain_moved(was, is, bright ? 1 : 4, n * y);
        }
        e->kept = bright ? TEX_BRIGHT : TEX_FULL; s_texcost.bright += bright;
    }
    if (rsxAddressToOffset(to, &e->offset) != 0) { rsxFree(to); e->kept = TEX_FULL; return NULL; }
    e->mips = (u8)levels; s_texcost.painted += e->painted;
    return to;
}

static TexEntry *texcache_get(const BPTexture *t, const BPState *bp)
{
    const u32 pal = tex_palette_hash(t, bp);
    u32 h = (t->address >> 5) * 2654435761u ^ (t->format * 97u)
          ^ (t->width * 31u) ^ t->height ^ (t->tlut * 131u) ^ (pal * 2654435761u >> 7);
    unsigned probe, hole = 8;
    u32 wh;

    if (t->address == 0 || t->width == 0 || t->height == 0)
        return NULL;

    /* Consecutive draws in one frame almost always bind the same image.
     * The probe below is eight slots of cold cache lines; this is not. */
    wh = ((u32)t->width << 16) | (u32)t->height;
    if (s_tex_last && s_tex_last->valid &&
        s_tex_last->addr == t->address && s_tex_last->fmt == t->format &&
        s_tex_last->width == t->width && s_tex_last->height == t->height &&
        s_tex_last->tlut == t->tlut && s_tex_last->pal == pal &&
        s_tex_last_addr == t->address && s_tex_last_fmt == t->format &&
        s_tex_last_wh == wh && s_tex_last_tlut == t->tlut &&
        tex_entry_clean(s_tex_last)) {
        s_tex_last->hash_frame = s_tex_frame;
        g_tex_last_hits++;
        return s_tex_last;
    }
    g_tex_probes++;

    for (probe = 0; probe < 8; probe++) {
        TexEntry *e = &s_texcache[(h + probe) % TEXCACHE_SLOTS];
        if (e->valid && e->addr == t->address && e->fmt == t->format &&
            e->width == t->width && e->height == t->height &&
            e->tlut == t->tlut && e->pal == pal) {
            u32 ch;
            /* Revalidate the content AT MOST once per frame per entry. The
             * hash is 64 strided guest reads; at the race's ~15k binds/frame
             * hashing on every bind was ~1M guest reads a frame -- a fifth of
             * the whole frame time -- to catch rewrites (THP frames) that can
             * only happen between frames anyway. */
            extern u64 g_draw_frame_base;
            e->hash_frame = s_tex_frame;
            if (tex_entry_clean(e)) {
                tex_remember(e, t);
                return e;
            }
            /* Written since: the hash decides whether it actually changed
             * (a flush of a neighbouring buffer that shares the page does not
             * force a re-decode). Sample the sequence before reading. */
            if (rows_update(e)) {
                e->hd = -1;             /* one that changes is not the pack's */
                tex_remember(e, t);
                return e;
            }
            {   u32 seq = dirty_seq();
                g_tex_rehash++;
                ch = tex_content_hash(t);
                e->clean_seq = seq;
                e->stale = 0;
                e->check_frame = s_tex_frame;
            }
            if (ch == e->chash) {
                tex_remember(e, t);
                return e;
            }
            /* Content changed under the same key: quarantine the old buffer
             * so RSX VRAM is reclaimed after a few frames, then re-decode. */
            rows_want(e);
            tex_quarantine_push(e->pixels);
            e->pixels = NULL;
            e->valid = 0;
            g_gx_render.texture_evictions++;
            break;
        }
        if (!e->valid && hole == 8)
            hole = probe;               /* what was asked for may lie behind one let go */
    }
    if (probe == 8 && hole < 8)
        probe = hole;

    if (probe == 8) {
        /* All 8 probe slots are occupied: evict the least-recently-used slot
         * in this neighborhood so new scene textures are never permanently
         * blocked by stale boot/menu art. */
        unsigned best_p = 0, p;
        u32 best_age = 0;
        for (p = 0; p < 8; p++) {
            TexEntry *cand = &s_texcache[(h + p) % TEXCACHE_SLOTS];
            u32 age = s_tex_frame - cand->hash_frame;
            if (p == 0 || age > best_age) {
                best_age = age;
                best_p = p;
            }
        }
        probe = best_p;
        {
            TexEntry *ev = &s_texcache[(h + probe) % TEXCACHE_SLOTS];
            tex_quarantine_push(ev->pixels);
            ev->pixels = NULL;
            ev->valid = 0;
            g_gx_render.texture_evictions++;
        }
    }

    {
        TexEntry *e = &s_texcache[(h + probe) % TEXCACHE_SLOTS];
        if (!e->valid) {
            u32 seq0 = dirty_seq();     /* before the decode reads guest RAM */
            const u64 cost0 = tex_clock();
            u32 pitch = tex_pitch_for(t->width);
            u32 *pixels;
            e->kept = TEX_FULL; e->painted = 0; e->pads = 0;
            pixels = tex_make_native(t, bp, e);
            if (pixels) pitch = 0;
            else {
                /* in rows, a few lines at a time straight to their place */
                int drc;
                pixels = (u32 *)tex_memalign(128, pitch * t->height);
                if (!pixels) return NULL;
                if (tex_paletted(t->format)) {
                    unsigned pn, pf; const u16 *pal = tex_palette(t, bp, &pn, &pf);
                    drc = tex_decode_bands(t->format, t->address, t->width, 0, t->height, (u8 *)pixels, pitch, 0, pal, pn, pf);
                } else
                    drc = tex_decode_bands(t->format, t->address, t->width, 0, t->height, (u8 *)pixels, pitch, 0, NULL, 0, 0);
                /* Let go at once when it cannot be: the entry is not marked as
                 * holding anything, so every draw would come here again. */
                if (drc != 0 || rsxAddressToOffset(pixels, &e->offset) != 0) { rsxFree(pixels); return NULL; }
                if (mem_valid_span(t->address) >= tex_image_bytes((GXTextureFormat)t->format, t->width, t->height))
                    e->pads = (u8)pad_pictures((const u8 *)mem_ptr(t->address), t->format, t->width, t->height, pixels, pitch);
                e->mips = 1;
            }
            e->pitch = pitch;
            /* The RSX texture cache does not watch memory: without an
             * invalidate, the samplers keep serving whatever they cached
             * before this upload existed -- which rendered as a full screen
             * of flat white while the thumbnails (CPU reads of the same
             * pixels) showed perfect art. The known-good PSL1GHT sample
             * invalidates before every bind; once per new upload is the
             * cheap version of the same correctness. */
            rsxInvalidateTextureCache(rsx_context(), GCM_INVALIDATE_TEXTURE);
            e->pixels = pixels;
            e->chash  = tex_content_hash(t);
            e->hash_frame = s_tex_frame;
            e->clean_seq  = seq0;
            e->check_frame = s_tex_frame - (t->address >> 5 & 3u);
            e->stale = 0;
            {   static u32 made; e->made = ++made; }
            e->bytes      = tex_image_bytes((GXTextureFormat)t->format,
                                            t->width, t->height);
            e->tlut   = t->tlut;
            e->pal    = pal;
            e->addr   = t->address;
            e->fmt    = (u8)t->format;
            e->width  = (u16)t->width;
            e->height = (u16)t->height;
            e->valid  = 1;
            rows_made(e);
            e->hd = -1;
            if (!e->pads && t->width > 4 && t->height > 4 && !rows_find(e->addr, e->width, e->height, e->fmt)) {
                const int pal_n = t->format == GX_TF_C4 ? 16 : t->format == GX_TF_C8 ? 256 : t->format == GX_TF_C14X2 ? 16384 : 0;
                const unsigned at = (t->tlut & 0x3FFu) << 4, have = (unsigned)(sizeof bp->tlut_mem / sizeof bp->tlut_mem[0]);
                const unsigned entries = at >= have ? 0 : (unsigned)pal_n > have - at ? have - at : (unsigned)pal_n;
                if (mem_valid_span(t->address) >= e->bytes)
                    e->hd = hd_find(mem_ptr(t->address), e->bytes, t->format, t->width, t->height, ((t->mode0 >> 5) & 3u) != 0,
                                    entries ? bp->tlut_mem + at : NULL, entries * 2u);
            }
            {   const u64 took = tex_clock() - cost0;
                s_texcost.full++; s_texcost.full_t += took;
                if (took > s_texcost.worst_t) {
                    s_texcost.worst_t = took; s_texcost.worst = e->addr; s_texcost.worst_fmt = e->fmt;
                    s_texcost.worst_wh = (u32)e->width << 16 | e->height;
                }
            }
            g_gx_render.textures_decoded++;
            tex_remember(e, t);
            return e;
        }
    }
    return NULL;                    /* all probes busy: draw untextured */
}

/* Debug: blit up to `count` decoded textures as thumbnails into a CPU
 * framebuffer -- one glance at the screen says whether decode works. */
void gx_render_debug_textures(u32 *fb, int pitch_words, int y0, int thumb,
                              int count)
{
    int drawn = 0, i;
    for (i = 0; i < TEXCACHE_SLOTS && drawn < count; i++) {
        TexEntry *e = &s_texcache[i];
        int x, y;
        if (!e->valid || !e->pixels || !e->pitch) continue;
        for (y = 0; y < thumb; y++) {
            for (x = 0; x < thumb; x++) {
                u32 sx = (u32)x * e->width  / (u32)thumb;
                u32 sy = (u32)y * e->height / (u32)thumb;
                u32 px = *(const u32 *)((const u8 *)e->pixels
                                        + (size_t)sy * e->pitch + sx * 4u);
                /* decoded layout R,G,B,A (big-endian u32) -> frame ARGB */
                fb[(y0 + y) * pitch_words + drawn * (thumb + 4) + 8 + x] =
                    0xFF000000u | (px >> 8);
            }
        }
        drawn++;
    }
}

/* The EFB rectangle the title presents, learned from its own XFB copies. It is
 * the reference frame for every EFB-to-screen conversion: the guest viewport,
 * the guest scissor and the source rectangle of a copy are all in EFB pixels,
 * and the render target is the television. Mario Kart Wii presents 608x456;
 * 640x480 is the safe default until the first frame ends. */
static u32 s_efb_w = 640, s_efb_h = 480;

static float efb_sx(void) { return (float)g_rsx.width  / (float)s_efb_w; }
static float efb_sy(void) { return (float)g_rsx.height / (float)s_efb_h; }
/* The rows below the picture, where NSMBW draws its twenty light pictures, 32
 * columns each, side by side. With three pixels to a column (1080p) all that
 * lay past a picture's first 32 or 64 pixels came out black on copying, unless
 * it began at a high power of two. So these rows keep a whole power of two to
 * the column, at any size of the picture, as they had at 720p. */
static float efb_sx_at(int y) { return y < s_efb_h ? efb_sx() : g_rsx.height >= 720u ? 2.0f : 1.0f; }

/* ------------------------------------------------------------------ */
/* Viewport and scissor                                                 */
/*                                                                      */
/* Until now every draw was rasterised into the whole display buffer, which is  */
/* right for exactly one thing a title does -- render a full-screen frame --    */
/* and wrong for the other one: render a small image into a corner of the EFB   */
/* and copy it out as a texture. A 128x128 Mii head drawn with the viewport     */
/* ignored covers the television, and the copy that follows then takes the      */
/* top-left 128x128 EFB pixels of it, which is a magnified fragment of an ear.  */
/*                                                                              */
/* So the guest viewport and scissor are honoured, in EFB pixels scaled to the  */
/* render target. The measurement that says this is safe: over a complete       */
/* Mario Kart Wii boot (tools/efb_audit.sh), 174,186 of 174,282 draws ask for   */
/* a viewport that starts at the EFB origin and covers the whole presented      */
/* frame, with a scissor that does not cut into it -- and the frame the title   */
/* presents is 608x456, exactly the viewport those draws ask for, so the        */
/* mapping is arithmetically the identity and not one pixel moves. The 96 draws */
/* that are left are precisely the render-to-texture batches: viewport 608x448  */
/* with the scissor closed down to (0,0)-(127,127).                             */
/*                                                                              */
/* GX stores the viewport as scale/offset with the rasteriser's +342 bias in    */
/* the offset, and its y scale is negative because GX counts y downward from    */
/* the top of the EFB:                                                          */
/*     w =  2*scale.x            x = offset.x - 342 - scale.x                   */
/*     h = -2*scale.y            y = offset.y - 342 + scale.y                   */
/* ------------------------------------------------------------------ */

static struct {
    int valid;
    int ux, uy, uw, uh;         /* viewport transform (unclipped) */
    int vx, vy, vw, vh;         /* its clip rectangle             */
    int sx0, sy0, sw, sh;
    float z;                    /* depth every point gets, -1: its own */
} s_view;

/* Called whenever something else has written the viewport or the scissor, so
 * the next draw re-establishes its own. */
static void gx_view_state_dirty(void) { s_view.valid = 0; }

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

GxVpCensus g_vp_census[GX_VP_CENSUS_MAX];
unsigned   g_vp_census_n;
static int s_vp_cur = -1;   /* census slot the live rectangle belongs to */

/* Bumped once per frame. The constant caches below key on it as well as on
 * their own state, so nothing they hold can outlive a frame -- the flip
 * reinitialises the RSX context, and a cache that assumed otherwise would
 * serve constants the GPU no longer has. */
static u32 s_const_epoch;
/* The vertex attribute layout as last bound (see the draw): which memory it
 * reads, and the frame it was bound in. */
static u8  s_vb_loc = 0xFF;
static u32 s_vb_epoch;
static unsigned s_cmat_logged;

/* Z textures in their "replace" mode (BP F5): the last texture stage's texel
 * is the depth written, whatever the shape's own is. The MainLoopFramework
 * library clears the picture this way, with a shape at the NEAREST depth and a
 * 4x4 texture that is all FFFFFF; without it everything after is hidden. Only
 * textures that are one value throughout are done, by flattening the depth
 * range to that value. Returns -1 for an ordinary shape. */
static float ztexture_depth(const BPState *bp)
{
    static unsigned told;
    const u32 op = bp->raw[0xF5];
    const BPTevStage *ts;
    const BPTexture *t;
    const u8 *p;
    unsigned i, n = bp->genmode.num_tev_stages;
    u32 z;
    if (!(op & 0xCu))
        return -1.0f;
    if (n && n <= BP_MAX_TEV_STAGES && (op & 0xCu) == 8u && (op & 3u) == 2u) {
        ts = &bp->tev[n - 1u];
        t = &bp->tex[ts->tex_map & 7u];
        if (ts->tex_enable && t->width == 4u && t->height == 4u && t->format == 6u && t->address) {
            p = (const u8 *)mem_ptr(t->address);      /* sixteen times A R, then sixteen times G B */
            for (i = 1; i < 16u; i++)
                if (p[i * 2u + 1u] != p[1] || p[32u + i * 2u] != p[32] || p[33u + i * 2u] != p[33]) break;
            if (i == 16u) {
                z = ((u32)p[1] << 16 | (u32)p[32] << 8 | p[33]) + (bp->raw[0xF4] & 0xFFFFFFu);
                return (float)(z & 0xFFFFFFu) / 16777215.0f;
            }
        }
    }
    if (told++ < 8u) LOG_WARN(LOG_CORE, "a depth texture that is not done: %06x", (unsigned)(op & 0xFFFFFFu));
    return -1.0f;
}

static void apply_view_state(gcmContextData *c, const GXState *g)
{
    const XFState *xf = &g->xf;
    const BPState *bp = &g->bp;
    /* What all of this comes from. Nearly every shape has what the one before had, and then there is nothing to do. */
    static u32 from[11];
    const u32 *const v_ = xf->mem + XF_VIEWPORT, *const r_ = bp->raw;
    if (s_view.valid && !(r_[0xF5] & 0xCu) && from[0] == v_[0] && from[1] == v_[1] && from[2] == v_[3] && from[3] == v_[4] &&
        from[4] == r_[BP_SCISSOR_TL] && from[5] == r_[BP_SCISSOR_BR] && from[6] == r_[BP_SCISSOR_OFFSET] &&
        from[7] == (rsx_efb_width() << 16 | rsx_efb_height()) && from[8] == (g_rsx.width << 16 | g_rsx.height) &&
        from[9] == (s_efb_w << 16 | s_efb_h) && from[10] == (u32)g_gx_state_mask)
        return;
    #define VIEW_FROM() do { from[0] = v_[0]; from[1] = v_[1]; from[2] = v_[3]; from[3] = v_[4]; from[4] = r_[BP_SCISSOR_TL];      \
        from[5] = r_[BP_SCISSOR_BR]; from[6] = r_[BP_SCISSOR_OFFSET]; from[7] = rsx_efb_width() << 16 | rsx_efb_height();             \
        from[8] = g_rsx.width << 16 | g_rsx.height; from[9] = s_efb_w << 16 | s_efb_h; from[10] = (u32)g_gx_state_mask;              \
        if (r_[0xF5] & 0xCu) from[10] = ~from[10]; } while (0)       /* a depth out of a texture: work it out again */
    const float zt = ztexture_depth(&g->bp);
    float fw = xf->viewport_scale[0] * 2.0f;
    float fh = xf->viewport_scale[1] * -2.0f;
    /* The scissor offset moves the whole picture on its way into the EFB, the
     * viewport's place as much as the scissor's: a title that draws a small
     * picture as if at (0,0) puts it in the middle of the EFB this way. */
    float fx = xf->viewport_offset[0] - 342.0f - xf->viewport_scale[0] - (float)bp->scissor_offset_x;
    float fy = xf->viewport_offset[1] - 342.0f + xf->viewport_scale[1] - (float)bp->scissor_offset_y;
    float sx = efb_sx_at((int)(fy + 0.5f)), sy = efb_sy();
    int vx, vy, vw, vh, sx0, sy0, sw, sh;
    int ux, uy, uw, uh;             /* the unclipped viewport, surface px */

    /* Mask 0 is the "write no state at all" baseline, and that has to keep
     * meaning exactly what it meant: the frame-wide viewport and scissor
     * rsx_frame_begin set, untouched. */
    if (g_gx_state_mask == 0)
        return;

    /* A viewport that has never been written, or a degenerate one, means the
     * title is not asking for anything: leave the frame-wide setup in place
     * rather than rasterising into a zero-sized rectangle. */
    if (!(fw > 0.5f && fh > 0.5f))
        return;

    /* The transform comes from the viewport as the title set it; only the
     * clip rectangle is cut to the surface. Clamping the viewport itself and
     * deriving the transform from that squashes any viewport that hangs off
     * the EFB edge -- and MKWii's race post-process does exactly that: every
     * blur and depth-of-field pass draws through a 608x456 viewport placed at
     * (336,300) to reach the EFB's spare bottom-right corner, and rendered at
     * half size, so the final composite rebuilt a quarter of the picture. */
    ux = (int)(fx * sx + (fx >= 0.0f ? 0.5f : -0.5f));
    uy = (int)(fy * sy + (fy >= 0.0f ? 0.5f : -0.5f));
    uw = (int)(fw * sx + 0.5f);
    uh = (int)(fh * sy + 0.5f);
    vx = clampi(ux, 0, (int)rsx_efb_width());
    vy = clampi(uy, 0, (int)rsx_efb_height());
    vw = clampi(ux + uw, 0, (int)rsx_efb_width()) - vx;
    vh = clampi(uy + uh, 0, (int)rsx_efb_height()) - vy;
    if (vw < 1) vw = 1;
    if (vh < 1) vh = 1;

    /* The scissor offset register shifts the rasteriser origin; both it and
     * the scissor corners have already had the +342 bias removed by bp.c, so
     * the effective rectangle is one subtraction. Right/bottom are inclusive. */
    {
        int l = bp->scissor_left   - bp->scissor_offset_x;
        int t = bp->scissor_top    - bp->scissor_offset_y;
        int r = bp->scissor_right  - bp->scissor_offset_x;
        int b = bp->scissor_bottom - bp->scissor_offset_y;
        if (r < l || b < t) { l = t = 0; r = b = -1; }
        if (t >= s_efb_h) sx = efb_sx_at(t);
        sx0 = clampi((int)((float)l * sx + 0.5f), 0, (int)rsx_efb_width());
        sy0 = clampi((int)((float)t * sy + 0.5f), 0, (int)rsx_efb_height());
        sw  = clampi((int)((float)(r - l + 1) * sx + 0.5f), 0,
                     (int)rsx_efb_width() - sx0);
        sh  = clampi((int)((float)(b - t + 1) * sy + 0.5f), 0,
                     (int)rsx_efb_height() - sy0);
    }

    if (!(g_gx_state_mask & GX_STATE_VIEWPORT)) {
        vx = vy = 0; vw = (int)g_rsx.width; vh = (int)g_rsx.height;
        ux = vx; uy = vy; uw = vw; uh = vh;
    }
    if (!(g_gx_state_mask & GX_STATE_SCISSOR)) {
        sx0 = sy0 = 0; sw = (int)g_rsx.width; sh = (int)g_rsx.height;
    }

    if (s_view.valid && s_view.vx == vx && s_view.vy == vy &&
        s_view.vw == vw && s_view.vh == vh && s_view.sx0 == sx0 &&
        s_view.sy0 == sy0 && s_view.sw == sw && s_view.sh == sh &&
        s_view.ux == ux && s_view.uy == uy && s_view.uw == uw && s_view.uh == uh && s_view.z == zt) {
        VIEW_FROM();
        return;                     /* nothing changed: no command words */
    }

    {
        f32 scale[4], offset[4];
        scale[0]  =  (f32)uw * 0.5f;
        /* Still negated: the RSX's window origin is top-left and clip space is
         * bottom-up, exactly as in the frame-wide setup this replaces. */
        scale[1]  = -(f32)uh * 0.5f;
        scale[2]  =  zt >= 0.0f ? 0.0f : 0.5f;
        scale[3]  =  0.0f;
        offset[0] =  (f32)ux + (f32)uw * 0.5f;
        offset[1] =  (f32)uy + (f32)uh * 0.5f;
        offset[2] =  zt >= 0.0f ? zt : 0.5f;
        offset[3] =  0.0f;
        rsxSetViewport(c, (u16)vx, (u16)vy, (u16)vw, (u16)vh, 0.0f, 1.0f,
                       scale, offset);
        rsxSetScissor(c, (u16)sx0, (u16)sy0, (u16)sw, (u16)sh);
    }

    s_view.valid = 1; s_view.z = zt; VIEW_FROM();
    s_view.ux = ux; s_view.uy = uy; s_view.uw = uw; s_view.uh = uh;
    s_view.vx = vx; s_view.vy = vy; s_view.vw = vw; s_view.vh = vh;
    s_view.sx0 = sx0; s_view.sy0 = sy0; s_view.sw = sw; s_view.sh = sh;

    /* Census of the rectangles actually programmed. In-race the world renders
     * into a small corner of the EFB while the HUD draws at full size, and a
     * sampled log cannot tell whether that is the viewport, the scissor, or
     * the copy. This counts distinct rectangles with the draw count each one
     * received, which answers it directly. */
    {
        unsigned i;
        for (i = 0; i < g_vp_census_n; i++) {
            if (g_vp_census[i].vw == (u16)vw && g_vp_census[i].vh == (u16)vh &&
                g_vp_census[i].vx == (u16)vx && g_vp_census[i].vy == (u16)vy &&
                g_vp_census[i].sw == (u16)sw && g_vp_census[i].sh == (u16)sh) {
                g_vp_census[i].uses++;
                s_vp_cur = (int)i;
                return;
            }
        }
        if (g_vp_census_n < GX_VP_CENSUS_MAX) {
            i = g_vp_census_n++;
            g_vp_census[i].vx = (u16)vx; g_vp_census[i].vy = (u16)vy;
            g_vp_census[i].vw = (u16)vw; g_vp_census[i].vh = (u16)vh;
            g_vp_census[i].sx = (u16)sx0; g_vp_census[i].sy = (u16)sy0;
            g_vp_census[i].sw = (u16)sw; g_vp_census[i].sh = (u16)sh;
            g_vp_census[i].uses = 1;
            g_vp_census[i].raw_sc[0]  = xf->viewport_scale[0];
            g_vp_census[i].raw_sc[1]  = xf->viewport_scale[1];
            g_vp_census[i].raw_sc[2]  = xf->viewport_scale[2];
            g_vp_census[i].raw_off[0] = xf->viewport_offset[0];
            g_vp_census[i].raw_off[1] = xf->viewport_offset[1];
            g_vp_census[i].raw_off[2] = xf->viewport_offset[2];
            s_vp_cur = (int)i;
        }
    }
}

/* ------------------------------------------------------------------ */
/* EFB copies that become textures (render to texture)                  */
/*                                                                      */
/* A GX title renders a small thing -- a Mii head, a mirror, a shadow map --    */
/* into a corner of the embedded framebuffer and then copies that corner out    */
/* as a texture it samples a few draws later. Until now this backend acted on   */
/* the copies that end a frame and dropped the rest on the floor, so those      */
/* textures were sampled from guest memory that nothing had ever written: the   */
/* scan lines and garbage on Mario Kart Wii's licence-selection screen.         */
/*                                                                              */
/* WHY A BLIT AT COPY TIME rather than rendering into a texture surface.        */
/*                                                                              */
/* The other option is to point the RSX's colour surface at a texture           */
/* allocation for the draws that feed the copy. It cannot be done here, and     */
/* the reason is in the command stream rather than in the GPU: the copy         */
/* trigger arrives AFTER the draws it copies. Nothing in the FIFO announces     */
/* that a render-to-texture batch is starting, so the surface would have to be  */
/* retargeted on a guess -- and a guess that is wrong in the "yes" direction    */
/* sends a whole frame into a 128x128 buffer. Retargeting also means            */
/* re-establishing the surface, and with it the depth buffer and the tile and   */
/* zcull configuration, several times a frame, which is one of the more         */
/* expensive things this GPU can be asked to do.                                */
/*                                                                              */
/* The RSX's 2D engine, on the other hand, does exactly the operation the       */
/* pixel engine is performing: read a rectangle of one surface, scale it, write */
/* it to another. It is twenty-six command words (NV3089 scaled-image-from-     */
/* memory into an NV3062 2D surface), GDDR3 to GDDR3, with no shader, no        */
/* surface change and no disturbance to the 3D state -- and the scaling is not  */
/* an extra: because this backend renders at the television's resolution rather */
/* than the EFB's, every copy to a texture is inherently a downscale, and the   */
/* filter the 2D engine applies on the way is a fair analogue of GX's own copy  */
/* filter, which averages EFB rows into each destination row.                   */
/*                                                                              */
/* WHAT ONLY THE CONSOLE CAN CONFIRM: that the 2D engine reads the pixels the   */
/* 3D pipe has just written (the wait-for-idle below is there for exactly that  */
/* ordering), and that the resulting texture is the right way up and the right  */
/* colour. Everything above that -- which copies the game issues, what geometry */
/* they have, which draws resolve to them -- is checked off hardware by         */
/* tools/efb_audit.sh and tests/test_efbcopy.c.                                 */
/* ------------------------------------------------------------------ */

/* One resolved surface per registry slot. Allocated on first use and grown if
 * a later copy to that slot is bigger. A slot goes from one address to the next
 * as the game moves its buffers, so one that ever held the whole screen used to
 * keep 8 MB (1080 lines) for a copy of 32x32: after an hour of play there was
 * no graphics memory left. Now a slot that changes to a much smaller copy gets
 * a surface that fits, and those of copies that are gone are let go. */
typedef struct {
    void *mem;
    u32   offset;
    u32   pitch;
    u32   bytes;
    u32   serial;       /* the copy generation these pixels came from */
    u32   frame;        /* the picture it was made in */
    u32   used;         /* the picture it was last made or sampled in */
    u32   addr;         /* the copy it holds */
    u16   width, height;
    u16   store_w, store_h;   /* fb-density store size (see resolve)  */
    u32  small, small_at;    /* kept at a half (1) or a quarter (2) of its size, and since which picture */
} EfbSurface;

static EfbSurface s_efb_surf[EFB_COPY_TARGETS];

/* Surfaces that nothing can sample any more, and with an age also those not
 * made or sampled for that many pictures. The RSX may still read them: they
 * wait for its fence like the textures do. */
static unsigned efb_surf_let_go(u32 age)
{
    unsigned i, n = 0;
    for (i = 0; i < EFB_COPY_TARGETS; i++) {
        EfbSurface *sf = &s_efb_surf[i];
        EfbCopyTarget *t = efb_copy_entry(i);
        int gone;
        if (!sf->mem || s_tex_frame - sf->used < 60u)
            continue;
        gone = !efb_copy_alive(i) || t->serial != sf->serial;
        if (!gone && (!age || s_tex_frame - sf->used < age))
            continue;
        if (!gone)
            efb_copy_drop(t);
        tex_quarantine_push(sf->mem);
        memset(sf, 0, sizeof *sf);
        n++;
    }
    return n;
}

/* For the log: what the surfaces take, in KB. */
unsigned gx_copies_kb(unsigned *count)
{
    unsigned i, kb = 0, n = 0;
    for (i = 0; i < EFB_COPY_TARGETS; i++)
        if (s_efb_surf[i].mem) { kb += s_efb_surf[i].bytes >> 10; n++; }
    if (count) *count = n;
    return kb;
}
extern int g_light_report;
static unsigned s_lr_n;
static u32 s_copy_serial, s_lr_serial;

/* Resolve one EFB-to-texture copy into its slot's surface. */
int g_dshot_arm;

static void efb_clear_now(void);
static struct { int on, x, y, w, h, z_on, c_on, a_on; unsigned pf; u32 color, z; } s_clr;
static void efb_clear_channels(gcmContextData *c, int c_on, int a_on, unsigned pf, u32 argb);
static u32 efb_smaller(u32 n, u32 halvings) { n >>= halvings; return n ? n : 1u; }

static void efb_copy_resolve(const BPCopy *copy, u32 pe_control)
{
    gcmContextData *c = rsx_context();
    EfbCopyTarget *e;
    EfbSurface *sf;
    gcmTransferScale sc;
    gcmTransferSurface ds;
    float sx, sy;
    float src_x, src_y, src_w, src_h;
    u32 want_pitch, want_bytes, full_w, full_h;

    if (!c || !g_rsx.inited)
        return;

    e = efb_copy_note(copy);
    if (!e)
        return;                     /* geometry we cannot model; counted */

    /* PE pixel format Z24 makes the copy read the depth buffer instead of
     * colour (Dolphin: is_depth_copy). RGBA6_Z24 is the only format with an
     * alpha channel; without one the copy reads alpha as 255. */
    e->depth     = (u8)((pe_control & 7u) == 3u);
    e->efb_alpha = (u8)((pe_control & 7u) == 1u);

    sf = &s_efb_surf[efb_copy_index(e)];

    /* Store the copy at the RENDER TARGET's pixel density, not the EFB's.
     * Resolving fb-scale pixels DOWN to GX-native size and then drawing them
     * back UP resamples every render-to-texture twice per hop -- the title
     * screen art goes through such a copy, and the double LINEAR resample is
     * the blur. At fb density the blit is 1:1 and the later draw is 1:1. */
    {
        float sxd = efb_sx_at(copy->src_y), syd = efb_sy();
        u32 dw = (u32)((float)e->width  * sxd + 0.5f);
        u32 dh = (u32)((float)e->height * syd + 0.5f);
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
        if (dw > 2048) dw = 2048;
        if (dh > 2048) dh = 2048;
        full_w = dw; full_h = dh;
        /* There was no room for the whole of it a moment ago: look again later. */
        if (sf->small && (sf->addr != e->addr || s_tex_frame - sf->small_at >= 120u))
            sf->small = 0;
        sf->store_w = efb_smaller(dw, sf->small); sf->store_h = efb_smaller(dh, sf->small);
    }
    want_pitch = (sf->store_w * 4u + 63u) & ~63u;
    want_bytes = want_pitch * sf->store_h;
    want_bytes = (want_bytes + 0xFFFFu) & ~0xFFFFu;     /* no texture shares its pages */
    if (sf->mem && sf->addr != e->addr && sf->bytes > want_bytes + (512u << 10)) {
        void *m = rsxMemalign(65536, want_bytes);       /* none: the large one still does */
        u32 off;
        if (m && rsxAddressToOffset(m, &off) == 0) {
            tex_quarantine_push(sf->mem);
            sf->mem = m; sf->offset = off; sf->bytes = want_bytes;
        } else if (m) {
            rsxFree(m);
        }
    }
    if (!sf->mem || sf->bytes < want_bytes) {
        /* Grow rather than reallocate per copy: the same slot is written every
         * time the title re-renders that Mii, and an allocator round trip per
         * copy is how the texture cache used to bleed video memory. */
        void *m = tex_memalign(65536, want_bytes);
        u32 off;
        /* No room: a softer picture of it rather than none. The ground of whole
         * levels goes through such a copy. */
        while (!m && sf->small < 2u) {
            sf->small++; sf->small_at = s_tex_frame;
            sf->store_w = efb_smaller(full_w, sf->small); sf->store_h = efb_smaller(full_h, sf->small);
            want_pitch = (sf->store_w * 4u + 63u) & ~63u;
            want_bytes = (want_pitch * sf->store_h + 0xFFFFu) & ~0xFFFFu;
            if (sf->mem && sf->bytes >= want_bytes)
                break;
            m = rsxMemalign(65536, want_bytes);
        }
        if (!m && sf->mem && sf->bytes >= want_bytes)
            goto has_room;
        if (!m) {
            static unsigned refused;
            if (refused++ < 20) LOG_WARN(LOG_CORE, "efb_copy_resolve: rsxMemalign(%u) failed", want_bytes);
            e->valid = 0;
            return;
        }
        if (rsxAddressToOffset(m, &off) != 0)
            { LOG_WARN(LOG_CORE, "efb_copy_resolve: rsxAddressToOffset failed"); rsxFree(m); e->valid = 0; return; }
        if (sf->mem)
            tex_quarantine_push(sf->mem);
        sf->mem = m; sf->offset = off; sf->bytes = want_bytes;
    }
has_room:
    if (sf->small && sf->small_at == s_tex_frame) {
        static unsigned said;
        if (said++ < 20) LOG_INFO(LOG_CORE, "no room for a copy of the screen: kept at 1/%u of its size, %ux%u", 1u << sf->small, sf->store_w, sf->store_h);
    }
    sf->addr   = e->addr;
    sf->pitch  = want_pitch;
    sf->width  = sf->store_w;
    sf->height = sf->store_h;

    /* Source rectangle, EFB pixels -> render-target pixels. */
    sx = efb_sx_at(copy->src_y); sy = efb_sy();
    src_x = (float)copy->src_x * sx;
    src_y = (float)copy->src_y * sy;
    src_w = (float)copy->width  * sx;
    src_h = (float)copy->height * sy;
    if (src_x < 0.0f) src_x = 0.0f;
    if (src_y < 0.0f) src_y = 0.0f;
    if (src_x + src_w > (float)rsx_efb_width()) src_w = (float)rsx_efb_width() - src_x;
    if (src_y + src_h > (float)rsx_efb_height()) src_h = (float)rsx_efb_height() - src_y;
    if (copy->src_y >= 456 || copy->src_y + copy->height > 456) {
        extern u64 g_draw_frame_base;
        static unsigned n_below;
        if (n_below < 32) {
            n_below++;
            LOG_INFO(LOG_CORE,
                     "ECOPY_BELOW draw=%llu dst=%08x %ux%u fmt=%u from=(%u,%u) %ux%u half=%u clear=%u clr=%08x",
                     (unsigned long long)(g_gx_render.draws - g_draw_frame_base),
                     (unsigned)e->addr, (unsigned)e->width, (unsigned)e->height,
                     (unsigned)e->fmt,
                     (unsigned)copy->src_x, (unsigned)copy->src_y,
                     (unsigned)copy->width, (unsigned)copy->height,
                     (unsigned)copy->half_scale, (unsigned)copy->clear,
                     (unsigned)copy->clear_color);
        }
    }
    if (src_w <= 0.0f || src_h <= 0.0f)
        { e->valid = 0; return; }
    if (s_clr.on && src_x < (float)(s_clr.x + s_clr.w) && src_x + src_w > (float)s_clr.x &&
        src_y < (float)(s_clr.y + s_clr.h) && src_y + src_h > (float)s_clr.y)
        efb_clear_now();

    /* The 3D pipe is deeply pipelined and the 2D engine is a different object
     * on the same channel: without this, the blit is free to read the render
     * target before the draws that filled it have retired. It costs a drain,
     * which is why it is here and not in the draw path -- a title issues a
     * handful of these a frame, not hundreds. */
    /* No join with the SPUs: this only queues the copy, and every flush of the
     * queue joins first (rsx_flush_fenced). */
    rsxSetWaitForIdle(c);
    if (g_light_report == 2)
        LOG_INFO(LOG_CORE, "LCOPY %08x fmt %u from (%u,%u) %ux%u after material %u", (unsigned)e->addr, (unsigned)e->copy_fmt,
                 (unsigned)copy->src_x, (unsigned)copy->src_y, (unsigned)copy->width, (unsigned)copy->height, s_lr_n);

    memset(&sc, 0, sizeof sc);
    memset(&ds, 0, sizeof ds);

    ds.format = GCM_TRANSFER_SURFACE_FORMAT_A8R8G8B8;
    ds.pitch  = (u16)sf->pitch;
    ds.offset = sf->offset;

    sc.conversion = GCM_TRANSFER_CONVERSION_TRUNCATE;
    sc.format     = GCM_TRANSFER_SCALE_FORMAT_A8R8G8B8;
    sc.operation  = GCM_TRANSFER_OPERATION_SRCCOPY;
    sc.clipX = 0; sc.clipY = 0;
    sc.clipW = (u16)sf->store_w; sc.clipH = (u16)sf->store_h;
    sc.outX  = 0; sc.outY  = 0;
    sc.outW  = (u16)sf->store_w; sc.outH  = (u16)sf->store_h;
    sc.ratioX = rsxGetFixedSint32(src_w / (float)sf->store_w);
    sc.ratioY = rsxGetFixedSint32(src_h / (float)sf->store_h);
    sc.inW    = (u16)rsx_efb_width();
    sc.inH    = (u16)rsx_efb_height();
    sc.pitch  = (u16)g_rsx.pitch;
    sc.origin = GCM_TRANSFER_ORIGIN_CORNER;
    /* Linear, because this is always a downscale: point-sampling a 2x
     * reduction throws away three quarters of the pixels the title drew, and
     * the aliasing is exactly what a Mii head shows worst. */
    /* NEAREST when the blit is 1:1 (it is, now that surfaces store at fb
     * density). The title re-blits its own frame through this path EVERY
     * frame -- scene -> copy -> redraw -> copy -- and with LINEAR any
     * sub-texel phase error compounds per generation into a screen-wide blur
     * that Dolphin (pixel-exact copies) never shows. */
    sc.interp = (sf->store_w == (u32)(src_w + 0.5f) &&
                 sf->store_h == (u32)(src_h + 0.5f))
              ? GCM_TRANSFER_INTERPOLATOR_NEAREST
              : GCM_TRANSFER_INTERPOLATOR_LINEAR;
    /* Source is the surface being rendered into, which is the dedicated EFB
     * when one is bound and the display buffer otherwise. */
    sc.offset = rsx_render_target_offset();
    if (e->depth && g_dshot_arm) {
        /* devlink dshot: the depth surface's four byte lanes as it stands at
         * this depth copy, to settle the Z24S8 layout and value range. */
        unsigned lane, xx, yy;
        u32 w = g_rsx.width, h = rsx_efb_height();
        g_dshot_arm = 0;
        rsx_wait_idle();
        for (lane = 0; lane < 4; lane++) {
            char path[64];
            FILE *f;
            snprintf(path, sizeof path, "/dev_hdd0/game/NSMBPS301/USRDIR/debug/depth-%u.pgm", lane);
            f = fopen(path, "wb");
            if (!f) continue;
            fprintf(f, "P5\n%u %u\n255\n", (unsigned)w, (unsigned)h);
            for (yy = 0; yy < h; yy++)
                for (xx = 0; xx < w; xx++)
                    fputc(((const u8 *)g_rsx.depth)[yy * g_rsx.depth_pitch + xx * 4u + lane], f);
            fclose(f);
        }
        LOG_INFO(LOG_VIDEO, "dshot: depth lanes -> depth-0..3.pgm (%ux%u pitch %u)",
                 (unsigned)w, (unsigned)h, (unsigned)g_rsx.depth_pitch);
    }
    if (e->depth) {
        /* A depth copy blits the Z24S8 surface as 32-bit pixels: viewed as
         * A8R8G8B8 that is A,R,G = Z[23:16],Z[15:8],Z[7:0] and B = stencil,
         * which efb_surface_bind remaps to Dolphin's (Zhi, Zmid, Zlo, 1).
         * The depth tile is uncompressed for exactly this (rsx_video.c).
         * Nearest only: filtering would carry between the split bytes. */
        sc.offset = g_rsx.depth_offset;
        sc.pitch  = (u16)g_rsx.depth_pitch;
        sc.interp = GCM_TRANSFER_INTERPOLATOR_NEAREST;
    }
    sc.inX    = rsxGetFixedUint16(src_x);
    sc.inY    = rsxGetFixedUint16(src_y);

    {   /* Only the lines that are copied are named as the source. RPCS3 and ARMSX3
         * work out how much the copy covers from the source's height: with the
         * whole screen named, a copy of its first 456 lines was thought to be
         * larger than its place, and what lay behind that place (the fragment
         * programs, in this game) went back to what it had been before. */
        const u32 first = (u32)src_y;
        u32 lines = (u32)(src_y - (float)first + src_h + 0.999f);
        if (lines > (u32)sc.inH - first) lines = (u32)sc.inH - first;
        sc.offset += first * sc.pitch;
        sc.inY = rsxGetFixedUint16(src_y - (float)first);
        sc.inH = (u16)lines;
    }

    rsxSetTransferScaleMode(c, GCM_TRANSFER_LOCAL_TO_LOCAL, GCM_TRANSFER_SURFACE);
    rsxSetTransferScaleSurface(c, &sc, &ds);

    /* The sampler caches by address, not by content: without this the next
     * bind serves whatever it read before the blit existed. Same reason the
     * decode path invalidates after an upload. */
    rsxInvalidateTextureCache(c, GCM_INVALIDATE_TEXTURE);

    sf->serial = e->serial;
    sf->frame = sf->used = s_tex_frame;
    if (e->serial > s_copy_serial) s_copy_serial = e->serial;
    g_gx_render.efb_copies_resolved++;

    /* Once per new destination. A console has no debugger, and the one thing
     * worth knowing from the sofa is whether the copies the qemu audit
     * predicted are the copies the console sees -- address, size and format,
     * three numbers that identify the effect exactly. */
    if (e->copies == 1)
        LOG_INFO(LOG_CORE,
                 "efb copy -> texture: %08x %ux%u fmt %u stride %u "
                 "from EFB (%u,%u) %ux%u  clear=%u",
                 (unsigned)e->addr, (unsigned)e->width, (unsigned)e->height,
                 (unsigned)e->fmt, (unsigned)e->stride,
                 (unsigned)copy->src_x, (unsigned)copy->src_y,
                 (unsigned)copy->width, (unsigned)copy->height,
                 (unsigned)copy->clear);
    {
        extern int g_draw_info_arm;
        extern u64 g_draw_frame_base;
        static unsigned n_res_log;
        if (g_draw_info_arm && n_res_log < 64) {
            n_res_log++;
            LOG_INFO(LOG_CORE,
                     "ECOPY draw=%llu dst=%08x %ux%u fmt=%u from=(%u,%u) %ux%u clear=%u clr=%08x",
                     (unsigned long long)(g_gx_render.draws - g_draw_frame_base),
                     (unsigned)e->addr, (unsigned)e->width, (unsigned)e->height,
                     (unsigned)e->fmt,
                     (unsigned)copy->src_x, (unsigned)copy->src_y,
                     (unsigned)copy->width, (unsigned)copy->height,
                     (unsigned)copy->clear, (unsigned)copy->clear_color);
        }
    }
}

/* GX clears the EFB rectangle as part of a copy when the clear bit is set, and
 * it matters for more than tidiness. Mario Kart Wii's Mii render is bracketed
 * by two clearing copies; the first one is what puts the transparent
 * background under the head, so without it the copied texture comes out with
 * the frame's own opaque clear colour behind the face -- and the render-to-
 * texture pixels also stay in the frame the title is still building, as a
 * bright rectangle in the corner of the screen. */
/* Clear the channels the pixel engine's update masks allow. The caller has set
 * the scissor to the copy's rectangle, and the clear keeps to it. (mkwps3
 * stretches a one-row strip of colour over the rectangle with the 2D engine
 * instead; emulators round a source that thin away.)
 *
 * The masks matter: Mario Kart's first copy -- the whole scene to a half-size
 * texture -- clears with only ALPHA updates on, and the scene's colour must
 * survive. An EFB without alpha counts as all channels: it is never read. */
static void efb_clear_channels(gcmContextData *c, int c_on, int a_on, unsigned pf, u32 argb)
{
    u32 which = c_on ? (GCM_CLEAR_R | GCM_CLEAR_G | GCM_CLEAR_B) : 0u;
    if (a_on || pf != 1u) which |= GCM_CLEAR_A;
    rsxSetClearColor(c, argb);
    rsxClearSurface(c, which);
}

/* NSMBW copies its twenty light pictures out of one row and clears each. One
 * clear of the whole row, before anything else is drawn, is the same thing. */

static void efb_clear_now(void)
{
    gcmContextData *c = rsx_context();
    if (!s_clr.on) return;
    s_clr.on = 0;
    if (!c || !g_rsx.inited) return;
    rsxSetScissor(c, (u16)s_clr.x, (u16)s_clr.y, (u16)s_clr.w, (u16)s_clr.h);
    if (s_clr.z_on) {
        rsxSetClearDepthStencil(c, s_clr.z << 8);
        rsxSetDepthWriteEnable(c, GCM_TRUE);        /* or the clear is a no-op */
        rsxClearSurface(c, GCM_CLEAR_Z | GCM_CLEAR_S);
    }
    if ((g_rsx.efb || s_clr.y >= (int)g_rsx.height) && (s_clr.c_on || s_clr.a_on))
        efb_clear_channels(c, s_clr.c_on, s_clr.a_on, s_clr.pf, s_clr.color);
    pipeline_state_cache_invalidate();
    gx_view_state_dirty();
}

static void efb_copy_clear(const BPCopy *copy, const GXState *g)
{
    gcmContextData *c = rsx_context();
    float sx, sy;
    int x, y, w, h;

    if (!c || !g_rsx.inited)
        return;

    /* Rounded the way the scissor is (apply_view_state), so a clear and a
     * later draw into the same EFB rectangle cover the same pixels. Truncating
     * here cleared one column and row more than Mario Kart's restore of the
     * bloom scratch corner redraws, leaving a dark box edge on screen. */
    sx = efb_sx_at(copy->src_y); sy = efb_sy();
    x = (int)((float)copy->src_x * sx + 0.5f);
    y = (int)((float)copy->src_y * sy + 0.5f);
    w = (int)((float)copy->width  * sx + 0.5f);
    h = (int)((float)copy->height * sy + 0.5f);
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x + w > (int)rsx_efb_width()) w = (int)rsx_efb_width() - x;
    if (y + h > (int)rsx_efb_height()) h = (int)rsx_efb_height() - y;
    if (w <= 0 || h <= 0)
        return;

    /* What the clear touches follows the pixel engine's update masks, as on
     * hardware (Dolphin: ClearScreen): depth only with Z updates on, colour
     * only with colour or alpha updates on. */
    {
        const unsigned pf = g->bp.pe_control & 7u;
        const int z_on = g->bp.zmode.update_enable != 0;
        const int c_on = g->bp.blend.color_update != 0;
        const int a_on = g->bp.blend.alpha_update != 0 && pf == 1u;
        if (!z_on && !c_on && !a_on)
            return;
        if (s_clr.on && s_clr.y == y && s_clr.h == h && s_clr.x + s_clr.w == x && s_clr.pf == pf && s_clr.z_on == z_on &&
            s_clr.c_on == c_on && s_clr.a_on == a_on && s_clr.color == copy->clear_color && s_clr.z == copy->clear_z) {
            s_clr.w += w;
            return;
        }
        efb_clear_now();
        s_clr.on = 1; s_clr.x = x; s_clr.y = y; s_clr.w = w; s_clr.h = h; s_clr.pf = pf;
        s_clr.z_on = z_on; s_clr.c_on = c_on; s_clr.a_on = a_on; s_clr.color = copy->clear_color; s_clr.z = copy->clear_z;
    }
}

unsigned g_efb_bind_maxw;
int g_tex_force_clamp;
int g_tex_force_trilinear;
u32 g_draw_win_min, g_draw_win_max;
u32 g_draw_info_idx; int g_draw_info_arm; u32 g_draw_info_minv;
u32 g_draw_minverts;
u32 g_census_agg[4];
u64 g_addr_flips;
u64 g_draw_frame_base;

/* GX wrap: 0 clamp, 1 repeat, 2 mirror. */
static u8 gx_wrap_to_gcm(unsigned w)
{
    switch (w & 3u) {
    case 1:  return GCM_TEXTURE_REPEAT;
    case 2:  return GCM_TEXTURE_MIRRORED_REPEAT;
    default: return GCM_TEXTURE_CLAMP_TO_EDGE;
    }
}

/* Sampler state that is the same whichever memory the texels came from. */
/* Emit a texture binding only when it differs from what is already on the unit.
 *
 * All the validation above still runs -- the EFB-copy serial check, the
 * texcache probe -- so a surface that changed under the same address is still
 * caught. What is skipped is the COMMAND EMISSION: rsxLoadTexture writes a
 * descriptor into the ring and the sampler state follows it, and a title
 * sorted by material rebinds the same texture to the same unit across long
 * runs of draws.
 *
 * Bounded by the frame epoch for the same reason the constant caches are: the
 * flip reinitialises the RSX context, so nothing may be assumed to survive it.
 */
static gcmTexture s_unit_tex[8];
static u8         s_unit_valid[8];
static u32        s_unit_epoch[8];
static u8         s_unit_mips[8];

static u32 s_unit_smode0[8], s_unit_smode1[8];
static int tex_bind_unchanged(unsigned unit, const gcmTexture *gt, u8 mips, const BPTexture *t)
{
    if (unit >= 8) return 0;
    if (!s_unit_valid[unit] || s_unit_epoch[unit] != s_const_epoch) return 0;
    if (s_unit_mips[unit] != mips || s_unit_smode0[unit] != t->mode0 || s_unit_smode1[unit] != t->mode1) return 0;
    return memcmp(&s_unit_tex[unit], gt, sizeof *gt) == 0;
}

static void tex_bind_remember(unsigned unit, const gcmTexture *gt, u8 mips, const BPTexture *t)
{
    if (unit >= 8) return;
    s_unit_smode0[unit] = t->mode0; s_unit_smode1[unit] = t->mode1;
    s_unit_tex[unit]   = *gt;
    s_unit_valid[unit] = 1;
    s_unit_epoch[unit] = s_const_epoch;
    s_unit_mips[unit]  = mips;
}

static void tex_apply_sampler(gcmContextData *c, unsigned unit,
                              const BPTexture *t, unsigned mips, int painted)
{
    /* Where the smaller levels begin and end is the game's to say: mode0 bits
     * 9..16 move it, in 32nds of a level, and mode1 holds the first and last,
     * in 16ths; the RSX counts in 256ths. One whose smaller levels show
     * something else was drawn for the size of the Wii's picture, so with more
     * lines it has to change over at the same distance. */
    int shift = 0;
    if (mips > 1) {
        u32 last = ((t->mode1 >> 8) & 255u) << 4;
        if (last > (mips - 1u) << 8) last = (mips - 1u) << 8;
        shift = (int)(signed char)((t->mode0 >> 9) & 255u) * 8;
        if (painted) shift += g_rsx.height >= 1000 ? 318 : g_rsx.height >= 700 ? 169 : 0;
        rsxTextureControl(c, (u8)unit, GCM_TRUE, (u16)((t->mode1 & 255u) << 4), (u16)last, 0);
    } else
        rsxTextureControl(c, (u8)unit, GCM_TRUE, 0 << 8, (mips ? mips : 12u) << 8, 0);
    /* GX's filter fields, rather than linear unconditionally. A title that
     * asks for point sampling is usually asking because the art depends on it
     * -- a pixel-aligned UI element or a palette strip read as a lookup -- and
     * filtering it produces a soft edge exactly where the artist wanted a hard
     * one. Mip filtering is not selected here because only level 0 is
     * uploaded. */
    {   /* GX min_filter (mode0 bits 5..7): 0 near, 1 near_mip_near,
         * 2 near_mip_lin, 4 lin, 5 lin_mip_near, 6 lin_mip_lin. Mip variants
         * only when a chain was actually uploaded. */
        static const u8 k_min_mip[8] = {
            GCM_TEXTURE_NEAREST, GCM_TEXTURE_NEAREST_MIPMAP_NEAREST,
            GCM_TEXTURE_NEAREST_MIPMAP_LINEAR, GCM_TEXTURE_NEAREST,
            GCM_TEXTURE_LINEAR, GCM_TEXTURE_LINEAR_MIPMAP_NEAREST,
            GCM_TEXTURE_LINEAR_MIPMAP_LINEAR, GCM_TEXTURE_LINEAR };
        unsigned mf = (t->mode0 >> 5) & 7u;
        u8 minf = (mips > 1) ? k_min_mip[mf]
                 : ((mf >= 4u) ? GCM_TEXTURE_LINEAR : GCM_TEXTURE_NEAREST);
        {   /* Diagnostic (file-armed): trilinear on every mipped texture, to
             * separate "filter selection wrong" from "LOD/chain wrong". */
            extern int g_tex_force_trilinear;
u32 g_draw_win_min, g_draw_win_max;
u32 g_draw_info_idx; int g_draw_info_arm;
u64 g_draw_frame_base;
            if (g_tex_force_trilinear && mips > 1)
                minf = GCM_TEXTURE_LINEAR_MIPMAP_LINEAR;
        }
        rsxTextureFilter(c, (u8)unit, (u16)shift, minf,
                         ((t->mode0 >> 4) & 1u) ? GCM_TEXTURE_LINEAR
                                                : GCM_TEXTURE_NEAREST,
                         GCM_TEXTURE_CONVOLUTION_QUINCUNX);
    }
    {   /* Diagnostic override: force clamping on both axes.
         *
         * The background bands have a period that is CONSTANT in EFB space
         * (~16 rows, measured at 480p AND 720p output), and the cache holds a
         * 16x16 texture. A 16-tall image repeating with a smooth ramp and a
         * hard drop at each boundary is a tile edge. If clamping removes the
         * bands, the fault is the wrap mode or the coordinates feeding it; if
         * it does not, the repeat is what the title asked for and the bands
         * come from somewhere else. Either answer is worth having, and this
         * costs one file to find out. */
        extern int g_tex_force_clamp;
int g_tex_force_trilinear;
u32 g_draw_win_min, g_draw_win_max;
u32 g_draw_info_idx; int g_draw_info_arm;
u64 g_draw_frame_base;
        u8 ws = g_tex_force_clamp ? GCM_TEXTURE_CLAMP_TO_EDGE
                                  : gx_wrap_to_gcm(t->mode0 & 3u);
        u8 wt = g_tex_force_clamp ? GCM_TEXTURE_CLAMP_TO_EDGE
                                  : gx_wrap_to_gcm((t->mode0 >> 2) & 3u);
        rsxTextureWrapMode(c, (u8)unit, ws, wt,
                           GCM_TEXTURE_CLAMP_TO_EDGE, 0, 0, 0);
    }
}

/* Bind a resolved EFB copy. The pixels came out of the render target, so they
 * are already in the sampler's own A8R8G8B8 order -- no channel remap, unlike
 * the decode path, whose output is R,G,B,A in memory. */
static void efb_surface_bind(gcmContextData *c, unsigned unit,
                             const BPTexture *t, const EfbCopyTarget *e,
                             const EfbSurface *sf)
{
    gcmTexture gt;
    /* Which EFB channel feeds each sampled channel, per copy format -- the
     * mapping Dolphin's copy shader applies (TextureConverterShaderGen):
     * R4/R8 rrrr, RA4/RA8 rrra, A8 aaaa, G8 gggg, B8 bbbb, RG8 rrrg,
     * GB8 gggb, the colour formats rgba. The surface itself is the render
     * target blitted as it stands, so its channels are the EFB's own.
     * Treating every one-channel copy as red handed effects that extract
     * alpha or green a different image entirely. */
    /* lc[]: where the copy's logical r, g, b, a live in the surface; ~0u is
     * the constant one. A colour copy keeps the EFB's own channels (alpha is
     * one when the EFB has none); a depth copy holds Z24S8 viewed as
     * A8R8G8B8, so r,g,b = Z[23:16],Z[15:8],Z[7:0] sit in A,R,G and a = 1. */
    enum { LR, LG, LB, LA };
    static const unsigned pick[13][4] = {   /* per copy format: r g b a */
        { LR, LR, LR, LR }, { LR, LR, LR, LR }, { LR, LR, LR, LA }, { LR, LR, LR, LA },
        { LR, LG, LB, LA }, { LR, LG, LB, LA }, { LR, LG, LB, LA }, { LA, LA, LA, LA },
        { LR, LR, LR, LR }, { LG, LG, LG, LG }, { LB, LB, LB, LB }, { LR, LR, LR, LG },
        { LG, LG, LG, LB },
    };
    u32 lc[4];
    const unsigned *pk = pick[e->copy_fmt < 13 ? e->copy_fmt : 6];
    u32 src[4], typ[4];
    unsigned k;

    if (e->intensity && !e->depth && e->copy_fmt <= 3u) {
        /* Intensity copy: hand the program the EFB's RGB (and alpha) as they
         * are; it computes the luma (tev_program.c). */
        static const unsigned ident[4] = { LR, LG, LB, LA };
        pk = ident;
    }
    if (e->depth) {
        lc[LR] = GCM_TEXTURE_REMAP_COLOR_A; lc[LG] = GCM_TEXTURE_REMAP_COLOR_R;
        lc[LB] = GCM_TEXTURE_REMAP_COLOR_G; lc[LA] = ~0u;
    } else {
        lc[LR] = GCM_TEXTURE_REMAP_COLOR_R; lc[LG] = GCM_TEXTURE_REMAP_COLOR_G;
        lc[LB] = GCM_TEXTURE_REMAP_COLOR_B;
        lc[LA] = e->efb_alpha ? GCM_TEXTURE_REMAP_COLOR_A : ~0u;
        /* RGB565 carries no alpha whatever the EFB has. */
        if (!e->has_alpha && e->copy_fmt >= 4 && e->copy_fmt <= 6)
            lc[LA] = ~0u;
    }
    for (k = 0; k < 4; k++) {
        u32 l = lc[pk[k]];
        src[k] = (l == ~0u) ? GCM_TEXTURE_REMAP_COLOR_A : l;
        typ[k] = (l == ~0u) ? GCM_TEXTURE_REMAP_TYPE_ONE : GCM_TEXTURE_REMAP_TYPE_REMAP;
    }

    memset(&gt, 0, sizeof gt);
    gt.format    = GCM_TEXTURE_FORMAT_A8R8G8B8 | GCM_TEXTURE_FORMAT_LIN;
    gt.mipmap    = 1;
    gt.dimension = GCM_TEXTURE_DIMS_2D;
    gt.cubemap   = GCM_FALSE;
    gt.remap =
        (typ[2] << GCM_TEXTURE_REMAP_TYPE_B_SHIFT) |
        (typ[1] << GCM_TEXTURE_REMAP_TYPE_G_SHIFT) |
        (typ[0] << GCM_TEXTURE_REMAP_TYPE_R_SHIFT) |
        (typ[3] << GCM_TEXTURE_REMAP_TYPE_A_SHIFT) |
        (src[2] << GCM_TEXTURE_REMAP_COLOR_B_SHIFT) |
        (src[1] << GCM_TEXTURE_REMAP_COLOR_G_SHIFT) |
        (src[0] << GCM_TEXTURE_REMAP_COLOR_R_SHIFT) |
        (src[3] << GCM_TEXTURE_REMAP_COLOR_A_SHIFT);
    gt.width     = sf->width;
    gt.height    = sf->height;
    gt.depth     = 1;
    gt.location  = GCM_LOCATION_RSX;
    gt.pitch     = sf->pitch;
    gt.offset    = sf->offset;

    if (unit < 8) s_unit_e[unit] = NULL;    /* the unit no longer holds a decoded image */
    if (tex_bind_unchanged(unit, &gt, 1, t))
        return;
    tex_bind_remember(unit, &gt, 1, t);
    rsxLoadTexture(c, (u8)unit, &gt);
    tex_apply_sampler(c, unit, t, 1, 0);
    /* Same reasoning as the blit: a copy the same size as the framebuffer is
     * the title's own frame coming back; sample it point-exact or the
     * roundtrip blurs a little more every generation. */
    if (sf->width == (u16)g_rsx.width && sf->height == (u16)g_rsx.height)
        rsxTextureFilter(c, (u8)unit, 0, GCM_TEXTURE_NEAREST,
                         GCM_TEXTURE_NEAREST,
                         GCM_TEXTURE_CONVOLUTION_QUINCUNX);
}

/* One transparent texel. A gated EFB-copy bind uses this so the quad that
 * would have sampled the copy blends to nothing instead of to white. */
static void efb_bind_zero(gcmContextData *c, unsigned unit)
{
    gcmTexture gt;
    static u32 *pix;
    static u32 off;
    static int ready;

    if (!ready) {
        pix = rsxMemalign(128, 128);
        if (!pix)
            return;
        if (rsxAddressToOffset(pix, &off) != 0) {
            rsxFree(pix);
            pix = NULL;
            return;
        }
        pix[0] = 0;
        ready = 1;
    }
    memset(&gt, 0, sizeof gt);
    gt.format    = GCM_TEXTURE_FORMAT_A8R8G8B8 | GCM_TEXTURE_FORMAT_LIN;
    gt.mipmap    = 1;
    gt.dimension = GCM_TEXTURE_DIMS_2D;
    gt.remap =
        (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_B_SHIFT) |
        (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_G_SHIFT) |
        (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_R_SHIFT) |
        (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_A_SHIFT) |
        (GCM_TEXTURE_REMAP_COLOR_B << GCM_TEXTURE_REMAP_COLOR_B_SHIFT) |
        (GCM_TEXTURE_REMAP_COLOR_G << GCM_TEXTURE_REMAP_COLOR_G_SHIFT) |
        (GCM_TEXTURE_REMAP_COLOR_R << GCM_TEXTURE_REMAP_COLOR_R_SHIFT) |
        (GCM_TEXTURE_REMAP_COLOR_A << GCM_TEXTURE_REMAP_COLOR_A_SHIFT);
    gt.width    = 1;
    gt.height   = 1;
    gt.depth    = 1;
    gt.location = GCM_LOCATION_RSX;
    gt.pitch    = 64;
    gt.offset   = off;
    if (unit < 8)
        s_unit_valid[unit] = 0;   /* the real texture must reload next time */
    rsxLoadTexture(c, (u8)unit, &gt);
    rsxTextureControl(c, (u8)unit, GCM_TRUE, 0, 12u << 8, 0);
    rsxTextureFilter(c, (u8)unit, 0, GCM_TEXTURE_NEAREST, GCM_TEXTURE_NEAREST,
                     GCM_TEXTURE_CONVOLUTION_QUINCUNX);
    rsxTextureWrapMode(c, (u8)unit, GCM_TEXTURE_CLAMP_TO_EDGE,
                       GCM_TEXTURE_CLAMP_TO_EDGE, GCM_TEXTURE_CLAMP_TO_EDGE,
                       0, 0, 0);
}

/* What each texture unit was last given this frame, by register values. A
 * race frame issues ~17,000 binds and ~99% re-bind exactly what the unit
 * already holds; resolving each one through the EFB-copy lookup and the
 * texture-cache probe before discovering that cost ~0.7 us apiece. Same
 * registers, same frame, no change since to which addresses are EFB copies
 * (and no copy at all, for a unit holding a copy's surface), and the entry
 * still clean is the same bind. */
static struct {
    u32 addr, fmtwh, mode0, mode1, tlut, frame, cgen, ngen, pgen;
    TexEntry *e;                /* NULL: an EFB copy surface is bound */
    int valid;
} s_ufast[8];

static void ufast_note(unsigned unit, const BPTexture *t, TexEntry *e)
{
    if (unit >= 8) return;
    s_ufast[unit].addr  = t->address;
    s_ufast[unit].fmtwh = (t->format << 26) ^ ((u32)t->width << 13) ^ t->height;
    s_ufast[unit].mode0 = t->mode0;
    s_ufast[unit].mode1 = t->mode1;
    s_ufast[unit].tlut  = t->tlut;
    s_ufast[unit].frame = s_tex_frame;
    s_ufast[unit].cgen  = efb_copy_generation();
    s_ufast[unit].ngen  = efb_copy_note_generation();
    s_ufast[unit].pgen  = tex_paletted(t->format) ? g_tlut_gen : 0;
    s_ufast[unit].e     = e;
    s_ufast[unit].valid = 1;
}

/* The game draws its turning coins, ? blocks and bricks with the GPU and copies
 * each one into its place in a sheet of tiles. Those copies live in video
 * memory, so such a sheet gets a second image: the decoded tiles, with the
 * copies stamped over them by the 2D engine. */
typedef struct {
    u32 addr, made, serial, used, offset, *mem;
    u16 w, h;
    u32 have[EFB_COPY_TARGETS];
    u32 part;                           /* TexRows stamp it is up to date with */
    u32 swept;                          /* picture in which old copies were last looked for */
    u8  on[EFB_COPY_TARGETS];           /* copies stamped into it */
    u16 on_x[EFB_COPY_TARGETS], on_y[EFB_COPY_TARGETS], on_h[EFB_COPY_TARGETS];     /* and where */
} TileSheet;
/* The game draws every one of its turning tiles again in every picture, also
 * while it is paused. A copy older than this is of a course left since, whose
 * sheet lay in the same place: the belts of a tower showed up in the walls of
 * world 5. */
#define TILE_OLD 8u
static TileSheet s_sheet[4];
static u32 s_sheet_full;                        /* no memory for one: when that was */
u64 g_tile_stamps;

static int sheet_place(const TexEntry *e, const EfbCopyTarget *k, u32 *x, u32 *y)
{
    const u32 row = (u32)e->width * 8u;         /* four lines of two-byte texels */
    u32 off;
    if (!k || !k->valid || k->depth || k->fmt != e->fmt || k->stride != row || k->addr < e->addr || k->addr + 32u > e->addr + e->bytes)
        return 0;
    off = k->addr - e->addr;
    if (off & 31u) return 0;
    *x = off % row / 8u; *y = off / row * 4u;
    return *x + k->width <= e->width && *y + k->height <= e->height && k->width < e->width;
}

/* Memory is short: the sheets of courses left since. */
static unsigned sheets_let_go(u32 age)
{
    unsigned i, n = 0;
    for (i = 0; i < 4; i++)
        if (s_sheet[i].mem && s_tex_frame - s_sheet[i].used >= age) {
            tex_quarantine_push(s_sheet[i].mem);
            memset(&s_sheet[i], 0, sizeof s_sheet[i]);
            n++;
        }
    return n;
}

static TileSheet *sheet_for(gcmContextData *c, const TexEntry *e)
{
    TileSheet *s = NULL;
    unsigned i, any = 0;
    u32 x, y;
    if (e->width < 256 || e->height < 64 || e->width > 1024 || (e->fmt != GX_TF_RGB5A3 && e->fmt != GX_TF_RGB565 && e->fmt != GX_TF_IA8))
        return NULL;
    for (i = 0; i < 4; i++)
        if (s_sheet[i].mem && s_sheet[i].addr == e->addr && s_sheet[i].w == e->width && s_sheet[i].h == e->height) s = &s_sheet[i];
    if (!s) {
        void *m;
        if (s_sheet_full && s_tex_frame - s_sheet_full < 600u) return NULL;
        for (i = 0; i < EFB_COPY_TARGETS && !any; i++) any = (unsigned)sheet_place(e, efb_copy_entry(i), &x, &y);
        if (!any) return NULL;
        s = &s_sheet[0];
        for (i = 1; i < 4; i++) if (!s_sheet[i].mem || (s->mem && s_sheet[i].used < s->used)) s = &s_sheet[i];
        m = tex_memalign(128, (u32)e->width * e->height * 4u);
        if (!m) { s_sheet_full = s_tex_frame | 1u; return NULL; }
        if (s->mem) tex_quarantine_push(s->mem);
        memset(s, 0, sizeof *s);
        if (rsxAddressToOffset(m, &s->offset) != 0) { rsxFree(m); return NULL; }
        s->mem = (u32 *)m; s->addr = e->addr; s->w = e->width; s->h = e->height;
    }
    s->used = s_tex_frame;
    if (s->made == e->made) {
        const TexRows *r = rows_find(e->addr, e->width, e->height, e->fmt);
        if (r && s->part != r->stamp) {         /* a few rows of tiles are new */
            const u64 t0 = tex_clock();
            u32 q;
            for (q = 0; q < r->n; q++) {
                if ((s32)(r->at[q] - s->part) <= 0) continue;
                if (tex_decode_bands(e->fmt, r->addr, e->width, q * r->bh, r->bh, (u8 *)(s->mem + q * r->bh * e->width), e->width * 4u, 1, NULL, 0, 0) != 0) continue;
                for (i = 0; i < EFB_COPY_TARGETS; i++) {
                    const EfbCopyTarget *k = efb_copy_entry(i);
                    if (s->on[i] && sheet_place(e, k, &x, &y) && y < (q + 1u) * r->bh && y + k->height > q * r->bh) s->have[i] = 0;
                }
            }
            s->part = r->stamp;
            s->serial = s_copy_serial - 1u;
            rsxInvalidateTextureCache(c, GCM_INVALIDATE_TEXTURE);
            s_texcost.sheet_t += tex_clock() - t0;
        }
    }
    if (s->made == e->made && s->swept != s_tex_frame) {
        /* What the last course's copies cover comes back from the sheet, once
         * this one's own have begun to arrive. */
        unsigned fresh = 0, old = 0;
        s->swept = s_tex_frame;
        for (i = 0; i < EFB_COPY_TARGETS; i++) {
            const u32 age = s_tex_frame - s_efb_surf[i].frame;
            if (!sheet_place(e, efb_copy_entry(i), &x, &y)) { old += s->on[i]; continue; }
            if (s->on[i] && (x != s->on_x[i] || y != s->on_y[i])) old++;        /* its slot has another tile now */
            fresh += age <= 1u; old += s->on[i] && age > TILE_OLD;
        }
        for (i = 0; fresh && old && i < EFB_COPY_TARGETS; i++) {
            unsigned k;
            const u32 h = (s->on_h[i] + 3u) & ~3u;
            if (!s->on[i] || (s_tex_frame - s_efb_surf[i].frame <= TILE_OLD && sheet_place(e, efb_copy_entry(i), &x, &y) &&
                              x == s->on_x[i] && y == s->on_y[i])) continue;
            s->on[i] = 0;
            if (tex_decode_bands(e->fmt, e->addr, e->width, s->on_y[i], h, (u8 *)(s->mem + (u32)s->on_y[i] * e->width), e->width * 4u, 1, NULL, 0, 0) != 0) continue;
            for (k = 0; k < EFB_COPY_TARGETS; k++)
                if (s->on[k] && s->on_y[k] < s->on_y[i] + h && s->on_y[k] + s->on_h[k] > s->on_y[i]) s->have[k] = 0;
            s->serial = s_copy_serial - 1u;
            rsxInvalidateTextureCache(c, GCM_INVALIDATE_TEXTURE);
        }
    }
    if (s->made != e->made) {
        const u64 t0 = tex_clock();
        const TexRows *r = rows_find(e->addr, e->width, e->height, e->fmt);
        const u32 n = (u32)e->width * e->height;
        if (s->made) {
            /* pictures under way may still read the old one */
            void *m = rsxMemalign(128, n * 4u);
            u32 o;
            if (m && rsxAddressToOffset(m, &o) == 0) { tex_quarantine_push(s->mem); s->mem = (u32 *)m; s->offset = o; }
            else if (m) rsxFree(m);
        }
        if (tex_decode_bands(e->fmt, e->addr, e->width, 0, e->height, (u8 *)s->mem, e->width * 4u, 1, NULL, 0, 0) != 0) return NULL;
        memset(s->have, 0, sizeof s->have);
        if (s->made) s->serial = s_copy_serial;                 /* the last course's tiles stay out of this one */
        for (i = 0; s->made && i < EFB_COPY_TARGETS; i++) s->have[i] = s_efb_surf[i].serial;
        s->made = e->made;
        s->serial = s->serial ? s->serial - 1u : 0u;
        s->part = r ? r->stamp : 0;
        memset(s->on, 0, sizeof s->on);
        s_texcost.sheets++; s_texcost.sheet_t += tex_clock() - t0;
        rsxInvalidateTextureCache(c, GCM_INVALIDATE_TEXTURE);
    }
    if (s->serial != s_copy_serial) {
        int waited = 0;
        s->serial = s_copy_serial;
        for (i = 0; i < EFB_COPY_TARGETS; i++) {
            const EfbCopyTarget *k = efb_copy_entry(i);
            const EfbSurface *sf = &s_efb_surf[i];
            gcmTransferScale sc;
            gcmTransferSurface ds;
            if (!sf->mem || !k || sf->serial != k->serial || s->have[i] == sf->serial || !sheet_place(e, k, &x, &y)) continue;
            s->have[i] = sf->serial;
            if (s_tex_frame - sf->frame > TILE_OLD) continue;
            s->on[i] = 1; s->on_x[i] = (u16)x; s->on_y[i] = (u16)y; s->on_h[i] = k->height;
            if (!waited) { waited = 1; rsxSetWaitForIdle(c); }
            memset(&sc, 0, sizeof sc); memset(&ds, 0, sizeof ds);
            ds.format = GCM_TRANSFER_SURFACE_FORMAT_A8R8G8B8; ds.pitch = (u16)(e->width * 4u); ds.offset = s->offset;
            sc.conversion = GCM_TRANSFER_CONVERSION_TRUNCATE; sc.format = GCM_TRANSFER_SCALE_FORMAT_A8R8G8B8; sc.operation = GCM_TRANSFER_OPERATION_SRCCOPY;
            sc.clipX = sc.outX = (s16)x; sc.clipY = sc.outY = (s16)y;
            sc.clipW = sc.outW = k->width; sc.clipH = sc.outH = k->height;
            sc.ratioX = rsxGetFixedSint32((float)sf->width / (float)k->width); sc.ratioY = rsxGetFixedSint32((float)sf->height / (float)k->height);
            sc.inW = (u16)(sf->width & ~1u); sc.inH = (u16)sf->height; sc.pitch = (u16)sf->pitch;
            sc.origin = GCM_TRANSFER_ORIGIN_CORNER; sc.interp = GCM_TRANSFER_INTERPOLATOR_LINEAR; sc.offset = sf->offset;
            rsxSetTransferScaleMode(c, GCM_TRANSFER_LOCAL_TO_LOCAL, GCM_TRANSFER_SURFACE);
            rsxSetTransferScaleSurface(c, &sc, &ds);
            g_tile_stamps++;
        }
        if (waited) { rsxSetWaitForIdle(c); rsxInvalidateTextureCache(c, GCM_INVALIDATE_TEXTURE); }
    }
    return s;
}

static void texcache_bind(gcmContextData *c, unsigned unit, const BPTexture *t,
                          const BPState *bp)
{
    TexEntry *e;
    gcmTexture gt;

    if (unit < 8 && s_ufast[unit].valid && s_ufast[unit].frame == s_tex_frame &&
        s_ufast[unit].addr == t->address && s_ufast[unit].mode0 == t->mode0 &&
        s_ufast[unit].mode1 == t->mode1 && s_ufast[unit].tlut == t->tlut &&
        s_ufast[unit].fmtwh == ((t->format << 26) ^ ((u32)t->width << 13) ^ t->height) &&
        s_ufast[unit].cgen == efb_copy_generation() &&
        s_ufast[unit].pgen == (tex_paletted(t->format) ? g_tlut_gen : 0) &&
        (s_ufast[unit].e ? tex_entry_clean(s_ufast[unit].e)
                         : s_ufast[unit].ngen == efb_copy_note_generation())) {
        g_tex_binds++;
        g_tex_unit_skips++;
        return;
    }
    if (unit < 8)
        s_ufast[unit].valid = 0;

    /* A texture whose address is an EFB copy destination must come from the
     * copy, not from a decode: the guest bytes at that address are whatever
     * was there before the title ever rendered into it, because the copy
     * happened on the GPU and never touched guest memory. Decoding them is how
     * the licence screen ends up drawing scan lines. */
    if (g_gx_state_mask & GX_STATE_EFB_COPY) {
        EfbCopyTarget *ct = efb_copy_find(t->address, t->width, t->height,
                                          t->format);
        if (ct) {
            /* A full-frame copy drawn back over the scene is the race's tan
             * sheet. Widths above this are resolved but not bound, so the
             * sampler falls through to "no texture" the way EFB_COPY-off
             * does. 0 disables the gate. */
            extern unsigned g_efb_bind_maxw;
            if (g_efb_bind_maxw && ct->width > g_efb_bind_maxw) {
                /* Disabling the unit makes the sampler return white, so the
                 * post-process quad still paints a blob over the course.
                 * A zero texel blends out (src-alpha draws nothing, an add
                 * of black changes nothing) and the scene underneath shows. */
                efb_bind_zero(c, unit);
                if (unit < 8) s_unit_e[unit] = NULL;
                return;
            }
            EfbSurface *sf = &s_efb_surf[efb_copy_index(ct)];
            if (sf->mem && sf->serial == ct->serial) {
                sf->used = s_tex_frame;
                efb_surface_bind(c, unit, t, ct, sf);
                ufast_note(unit, t, NULL);
                ct->binds++;
                g_efb_copy.binds_resolved++;
                if (ct->width != t->width || ct->height != t->height)
                    g_gx_render.efb_bind_resized++;
                return;
            }
            /* The address is a copy destination but no surface backs it -- the
             * allocation failed, or the copy could not be modelled. Fall
             * through to the decode, which is wrong, and say so. */
            g_efb_copy.binds_stale++;
        }
    }

    g_tex_binds++;
    e = texcache_get(t, bp);
    if (!e) {
        rsxTextureControl(c, (u8)unit, GCM_FALSE, 0, 0, 0);
        return;
    }

    if (g_gx_state_mask & GX_STATE_EFB_COPY) {
        const TileSheet *s = sheet_for(c, e);
        if (s) {
            memset(&gt, 0, sizeof gt);
            gt.format = GCM_TEXTURE_FORMAT_A8R8G8B8 | GCM_TEXTURE_FORMAT_LIN;
            gt.mipmap = 1; gt.dimension = GCM_TEXTURE_DIMS_2D; gt.cubemap = GCM_FALSE;
            gt.remap = (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_B_SHIFT) | (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_G_SHIFT) |
                       (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_R_SHIFT) | (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_A_SHIFT) |
                       (GCM_TEXTURE_REMAP_COLOR_B << GCM_TEXTURE_REMAP_COLOR_B_SHIFT) | (GCM_TEXTURE_REMAP_COLOR_G << GCM_TEXTURE_REMAP_COLOR_G_SHIFT) |
                       (GCM_TEXTURE_REMAP_COLOR_R << GCM_TEXTURE_REMAP_COLOR_R_SHIFT) | (GCM_TEXTURE_REMAP_COLOR_A << GCM_TEXTURE_REMAP_COLOR_A_SHIFT);
            gt.width = s->w; gt.height = s->h; gt.depth = 1; gt.location = GCM_LOCATION_RSX;
            gt.pitch = (u32)s->w * 4u; gt.offset = s->offset;
            if (unit < 8) s_unit_e[unit] = NULL;
            if (tex_bind_unchanged(unit, &gt, 1, t)) return;
            tex_bind_remember(unit, &gt, 1, t);
            g_tex_loads++;
            rsxLoadTexture(c, (u8)unit, &gt);
            tex_apply_sampler(c, unit, t, 1, 0);
            return;
        }
    }

    /* Same image, same sampler, already loaded on this unit this frame.
     * Building and memcmp'ing the gcmTexture was most of a repeat bind. */
    if (unit < 8 && s_unit_e[unit] == e && s_unit_frame[unit] == s_tex_frame &&
        s_unit_mode0[unit] == t->mode0 && s_unit_mode1[unit] == t->mode1) {
        g_tex_unit_skips++;
        ufast_note(unit, t, e);
        return;
    }

    memset(&gt, 0, sizeof gt);
    gt.format    = GCM_TEXTURE_FORMAT_A8R8G8B8 |
                   (e->pitch ? GCM_TEXTURE_FORMAT_LIN : 0u);
    gt.mipmap    = (e->mips > 1) ? e->mips : 1;
    gt.dimension = GCM_TEXTURE_DIMS_2D;
    gt.cubemap   = GCM_FALSE;
    /* Memory holds R,G,B,A; the A8R8G8B8 sampler reads byte0 as A. Remap each
     * output back to the true component. */
    gt.remap =
        (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_B_SHIFT) |
        (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_G_SHIFT) |
        (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_R_SHIFT) |
        (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_A_SHIFT) |
        (GCM_TEXTURE_REMAP_COLOR_G << GCM_TEXTURE_REMAP_COLOR_B_SHIFT) |
        (GCM_TEXTURE_REMAP_COLOR_R << GCM_TEXTURE_REMAP_COLOR_G_SHIFT) |
        (GCM_TEXTURE_REMAP_COLOR_A << GCM_TEXTURE_REMAP_COLOR_R_SHIFT) |
        (GCM_TEXTURE_REMAP_COLOR_B << GCM_TEXTURE_REMAP_COLOR_A_SHIFT);
    gt.width     = e->width;
    gt.height    = e->height;
    gt.depth     = 1;
    gt.location  = GCM_LOCATION_RSX;
    gt.pitch     = e->pitch;
    gt.offset    = e->offset;
    if (e->kept != TEX_FULL) {
        /* DXT1 answers with its colours in their places; B8 with its one value
         * in blue, which is what every channel of such a texture is. */
        const int dxt = e->kept == TEX_DXT1;
        gt.format = dxt ? 0x86 : 0x81;                  /* DXT1, B8; neither in rows */
        gt.remap =
            (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_B_SHIFT) |
            (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_G_SHIFT) |
            (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_R_SHIFT) |
            (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_A_SHIFT) |
            (GCM_TEXTURE_REMAP_COLOR_B << GCM_TEXTURE_REMAP_COLOR_B_SHIFT) |
            ((dxt ? GCM_TEXTURE_REMAP_COLOR_G : GCM_TEXTURE_REMAP_COLOR_B) << GCM_TEXTURE_REMAP_COLOR_G_SHIFT) |
            ((dxt ? GCM_TEXTURE_REMAP_COLOR_R : GCM_TEXTURE_REMAP_COLOR_B) << GCM_TEXTURE_REMAP_COLOR_R_SHIFT) |
            ((dxt ? GCM_TEXTURE_REMAP_COLOR_A : GCM_TEXTURE_REMAP_COLOR_B) << GCM_TEXTURE_REMAP_COLOR_A_SHIFT);
    }

    HdView hv;
    const int hd = e->hd >= 0 && hd_view(e->hd, e->width, e->height, &hv);
    if (hd) {
        gt.format = (hv.dxt5 ? 0x88 : 0x86) | (hv.linear ? GCM_TEXTURE_FORMAT_LIN : 0);   /* DXT5, DXT1 */
        gt.mipmap = hv.levels;
        gt.remap =
            (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_B_SHIFT) |
            (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_G_SHIFT) |
            (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_R_SHIFT) |
            (GCM_TEXTURE_REMAP_TYPE_REMAP << GCM_TEXTURE_REMAP_TYPE_A_SHIFT) |
            (GCM_TEXTURE_REMAP_COLOR_B << GCM_TEXTURE_REMAP_COLOR_B_SHIFT) |
            (GCM_TEXTURE_REMAP_COLOR_G << GCM_TEXTURE_REMAP_COLOR_G_SHIFT) |
            (GCM_TEXTURE_REMAP_COLOR_R << GCM_TEXTURE_REMAP_COLOR_R_SHIFT) |
            (GCM_TEXTURE_REMAP_COLOR_A << GCM_TEXTURE_REMAP_COLOR_A_SHIFT);
        gt.width = hv.w; gt.height = hv.h; gt.pitch = hv.pitch; gt.offset = hv.offset;
    }

    if (unit < 8) {
        s_unit_e[unit] = e;
        s_unit_frame[unit] = s_tex_frame;
        s_unit_mode0[unit] = t->mode0;
        s_unit_mode1[unit] = t->mode1;
    }
    ufast_note(unit, t, e);
    if (tex_bind_unchanged(unit, &gt, (u8)gt.mipmap, t))
        return;
    tex_bind_remember(unit, &gt, (u8)gt.mipmap, t);
    g_tex_loads++;
    rsxLoadTexture(c, (u8)unit, &gt);
    if (hd) {
        /* The smaller levels start as much later as the picture is larger; an
         * original without any uses the pack's down to its own size, which
         * keeps a fine picture from shimmering. */
        const unsigned mf = (t->mode0 >> 5) & 7u;
        u32 most = hv.levels - 1u, minf = mf >= 4u ? GCM_TEXTURE_LINEAR : GCM_TEXTURE_NEAREST;
        tex_apply_sampler(c, unit, t, hv.levels, 0);
        if (hv.levels > 1 && !(mf & 3u)) {
            if (most > hv.scale) most = hv.scale;
            if (most) minf = mf >= 4u ? GCM_TEXTURE_LINEAR_MIPMAP_LINEAR : GCM_TEXTURE_NEAREST_MIPMAP_NEAREST;
        } else if (hv.levels > 1)
            return;
        rsxTextureControl(c, (u8)unit, GCM_TRUE, 0, (u16)(most << 8), 0);
        rsxTextureFilter(c, (u8)unit, 0, (u8)minf,
                         ((t->mode0 >> 4) & 1u) ? GCM_TEXTURE_LINEAR : GCM_TEXTURE_NEAREST,
                         GCM_TEXTURE_CONVOLUTION_QUINCUNX);
        return;
    }
    if (t->width <= 4 || t->height <= 4) {
        /* a strip of values, looked up by number: never an average of them */
        tex_apply_sampler(c, unit, t, 1, 0);
        rsxTextureControl(c, (u8)unit, GCM_TRUE, 0, 0, 0);
    } else
        tex_apply_sampler(c, unit, t, e->mips, e->painted);
}

/* ------------------------------------------------------------------ */
/* Vertex arena                                                         */
/*                                                                      */
/* Decoded vertices are written into one RSX-visible arena per frame and drawn  */
/* from it. A bump allocator rather than a buffer per draw: a Wii frame issues  */
/* hundreds of small draws, and an allocation per draw would cost more than the */
/* drawing. It resets at frame start, which is safe because the RSX has been    */
/* waited on by the flip.                                                       */
/* ------------------------------------------------------------------ */

/* Position, normal, colour and four texture coordinates -- the shape every
 * generated program agrees on. Fixed layout so the attribute binding is
 * constant.
 *
 * The normal and the third and fourth coordinates are what a 3D scene needs and
 * a menu does not. Both were measured before they were added: of the 396 course
 * and kart materials read off the disc, 167 texgens take the *normal* as their
 * source row (that is what an environment map is), and 70 materials configure
 * more than two coordinates. Four rather than GX's eight because no material in
 * six courses and two karts asks for more than four.
 *
 * 64 bytes, down from 88: the colour is RGBA8 (GX colours are 8-bit or less
 * per channel; the RSX normalises them back to 0..1) and a texture coordinate
 * is (s, t) only. Its third texgen input is always 1, so the vertex programs
 * supply it (xf_program.c, emit_texgen) instead of every vertex carrying it.
 * A race frame is ~90k vertices, so this is ~2 MB a frame less to write from
 * the SPUs, to hold in the arena and for the RSX to fetch. Two vertices are
 * 128 bytes, so a vertex pair stays a whole number of 16-byte DMA units. */
typedef struct {
    f32 pos[3];
    u8  col[4];
    f32 nrm[3];
    u32 pad;
    f32 tex[4][2];
} RenderVertex;

#define RENDER_VERTEX_TEXCOORDS 4
_Static_assert(sizeof(RenderVertex) == SPU_RV_BYTES, "the SPU writes this layout");

#define ATTR_POS  0
#define ATTR_NRM  2
#define ATTR_COL  3
#define ATTR_TEX(n) (8 + (n))

/* Port mode pays 45 MiB for the translated game before this is asked for, so
 * the emulator's worst-case headroom does not fit alongside it. 24 MiB is
 * still three times the measured in-race working set; the sizing loop below
 * falls back further if even that is unavailable. */
extern int g_wc_running;

#define VERTEX_ARENA_BYTES (g_wc_running ? (16 * 1024 * 1024) : (48 * 1024 * 1024)) /* 7MB = 83K verts/frame overflowed in-race (overflow=110417): the whole track scene was dropped after the arena filled -- black 3D world, HUD only */

static RenderVertex *s_arena;
static u32           s_arena_offset;
static u32           s_arena_used;      /* in vertices */
static u32           s_arena_capacity;

/* ------------------------------------------------------------------ */
/* Shader cache                                                         */
/* ------------------------------------------------------------------ */

/* 1024 slots. At 64 a race rebuilt ~120 programs a frame (~100 us each, 12 ms
 * of the device thread): the TEV register and konst colours are compiled into
 * the fragment program, so every distinct material colour is its own program
 * and the race's working set is several hundred of them. */
/* Set-associative: a race uses a few hundred distinct programs, and with one
 * slot per hash two of them sharing a slot evicted each other every frame --
 * 175k program builds in a few minutes of racing, ~10 ms a frame.
 *
 * Vertex and fragment programs are cached apart. The vertex program follows
 * the XF state and the fragment program the TEV state, and a race changes the
 * second far more often: every animated material colour is a new fragment
 * program. Kept as pairs, each of those rebuilt the vertex program too, and
 * the pairs multiplied until 4096 slots thrashed (~10 builds a frame). */
#define VP_CACHE_SIZE 1024
#define FP_CACHE_SIZE 4096
#define SHADER_CACHE_WAYS 8
/* Sized for the longest program the generators can now emit, not for the
 * longest one the title screen needs. A menu's vertex program is nine
 * instructions; a channel lit by eight lights is twenty-two instructions per
 * light, and GX allows eight lights on each of two colour channels and their
 * two alpha channels independently. Overflow is not a wrong picture -- the
 * draw is dropped and `programs_failed` counts it -- but it is a whole object
 * missing, and 512 words was two lights away from that.
 *
 * 2048 words is 512 instructions, which is about where NV4x's own vertex
 * program limit sits: a configuration that does not fit here would not fit in
 * the hardware either, so this is the right place for the cap rather than an
 * arbitrary one. Measured: nine instructions for a menu draw, twenty for an
 * environment-mapped texgen, sixty-three for a channel lit by one spot light
 * on both its colour and its alpha. */
#define VP_WORDS_MAX 2048
#define FP_WORDS_MAX 2048

typedef struct {
    int  used;                  /* its key is in the set (ShaderSet) */
    RsxVertProgram vp;
    u32 *vp_code;               /* exactly the program's words (malloc) */
    /* What the generated vertex program reads out of the constant file. The
     * uploads below are driven from this rather than from the live state, so a
     * program and its constants can never disagree about, say, whether a
     * post-transform matrix is in play. */
    XFProgramInfo xinfo;
} VpEntry;

typedef struct {
    int  used;
    RsxFragProgram fp;
} FpEntry;

/* What a draw binds. Valid until the next lookup. */
typedef struct {
    const RsxVertProgram *vp;
    const RsxFragProgram *fp;
    const XFProgramInfo  *xinfo;
} ShaderEntry;

static VpEntry s_vcache[VP_CACHE_SIZE];
static FpEntry s_fcache[FP_CACHE_SIZE];

/* The keys of a set's ways and when each was last used, in one line of a PS3's
 * cache: they were in the entries, and a lookup waited for up to eight lines. */
typedef struct {
    u64 key[SHADER_CACHE_WAYS];
    u32 last[SHADER_CACHE_WAYS];
    u8  used[SHADER_CACHE_WAYS];
} __attribute__((aligned(128))) ShaderSet;
static ShaderSet s_vsets[VP_CACHE_SIZE / SHADER_CACHE_WAYS];
static ShaderSet s_fsets[FP_CACHE_SIZE / SHADER_CACHE_WAYS];

static void shader_caches_clear(void)
{
    unsigned i;
    for (i = 0; i < FP_CACHE_SIZE; i++)
        if (s_fcache[i].used) rsx_fp_destroy(&s_fcache[i].fp);
    for (i = 0; i < VP_CACHE_SIZE; i++)
        free(s_vcache[i].vp_code);
    memset(s_vcache, 0, sizeof s_vcache);
    memset(s_fcache, 0, sizeof s_fcache);
    memset(s_vsets, 0, sizeof s_vsets);
    memset(s_fsets, 0, sizeof s_fsets);
}

static unsigned shader_entries_used(void)
{
    unsigned i, n = 0;
    for (i = 0; i < FP_CACHE_SIZE; i++)
        if (s_fcache[i].used) n++;
    return n;
}


/* One-line renderer statistics for the on-screen overlay. Deltas between
 * successive prints are what matter: a growing texture-cache occupancy or a
 * shader-cache miss count that never settles is the signature of the cache
 * thrash and video-memory leak that made the frame rate sag over minutes. */
/* Publish cache occupancy into the shared statistics block.
 *
 * texture_entries, program_entries and texture_bytes_live were declared but
 * never assigned, so every benchmark record reported zero for all three while
 * the same run showed textures decoded and hundreds of shader-cache HITS -- a
 * cache with no entries cannot serve hits, so the zeros were a reporting gap,
 * not a finding. They are the counters that say whether a washed-out frame is
 * textures failing to bind, which makes them worth having right. */
/* List the live texture cache: address, size, format and wrap mode.
 *
 * The background bands have a period that is CONSTANT in EFB space (~16 rows,
 * measured at both 480p and 720p output), which means a 16-texel-tall image is
 * repeating where it should be stretched. That is either a texture whose
 * height we decoded wrongly or one sampled with REPEAT where the title asked
 * for CLAMP -- and both are visible from here. */
void gx_render_dump_textures(void (*out)(const char *))
{
    unsigned i, n = 0;
    char line[160];
    for (i = 0; i < TEXCACHE_SLOTS && n < 40; i++) {
        TexEntry *e = &s_texcache[i];
        if (!e->valid) continue;
        n++;
        snprintf(line, sizeof line,
                 "  tex[%02u] addr=%08x %ux%u fmt=%u pitch=%u mips=%u",
                 i, (unsigned)e->addr, (unsigned)e->width, (unsigned)e->height,
                 (unsigned)e->fmt, (unsigned)e->pitch, (unsigned)e->mips);
        out(line);
    }
    snprintf(line, sizeof line, "  %u live texture(s)", n);
    out(line);
}

void gx_render_sample_caches(void)
{
    unsigned i, tex = 0, shd = 0;
    u32 bytes = 0;
    for (i = 0; i < TEXCACHE_SLOTS; i++)
        if (s_texcache[i].valid) {
            tex++;
            bytes += s_texcache[i].pitch * s_texcache[i].height;
        }
    shd = shader_entries_used();
    g_gx_render.texture_entries   = tex;
    g_gx_render.program_entries   = shd;
    g_gx_render.texture_bytes_live = bytes;
}

char *gx_render_stats_line(char *buf, unsigned len)
{
    unsigned i, tex = 0;
    for (i = 0; i < TEXCACHE_SLOTS; i++)
        if (s_texcache[i].valid) tex++;
    {
        unsigned shd = shader_entries_used();
        unsigned efb = 0, m;
        for (m = 0; m < EFB_COPY_TARGETS; m++) {
            EfbCopyTarget *ct = efb_copy_entry(m);
            if (ct && ct->valid) efb++;
        }
        snprintf(buf, len,
                 "TEX %u/%u  SHD %u/%u  DRAW %u  RTT %u/%u %llu/%llu  GEN!%llu",
                 tex, (unsigned)TEXCACHE_SLOTS,
                 shd, (unsigned)FP_CACHE_SIZE,
                 (unsigned)g_gx_render.draws,
                 efb, (unsigned)EFB_COPY_TARGETS,
                 (unsigned long long)g_gx_render.efb_copies_resolved,
                 (unsigned long long)g_efb_copy.binds_resolved,
                 (unsigned long long)g_gx_render.programs_failed);
        /* Only while Zcull is actually running, so the line is unchanged on a
         * build with the tiling group switched off. */
        if (rsx_zcull_active()) {
            size_t ln = strlen(buf);
            if (ln < len)
                snprintf(buf + ln, len - ln, "  ZK%llu",
                         (unsigned long long)g_gx_render.zcull_invalidating);
        }
    }
    return buf;
}

int gx_render_init(void)
{
    memset(&g_gx_render, 0, sizeof g_gx_render);
    memset(s_vcache, 0, sizeof s_vcache);
    memset(s_fcache, 0, sizeof s_fcache);
    memset(s_vsets, 0, sizeof s_vsets);
    memset(s_fsets, 0, sizeof s_fsets);
    memset(s_efb_surf, 0, sizeof s_efb_surf);
    efb_copy_reset();

    /* Take the largest arena RSX memory will give us, rather than demanding
     * one size and failing.
     *
     * This asked for 48 MiB and, when that allocation failed, returned -1 --
     * which leaves `s_arena` NULL, and the very first test in the draw path is
     * `if (!c || !s_arena || ...) return;`. So a failed allocation did not
     * degrade the renderer, it silently disabled it: every GX draw returned
     * immediately, the counters read "0 draws, 0 vertices, 0 programs", and
     * the console showed a black 3D world. That is the same picture the arena
     * was enlarged to fix, arrived at from the opposite direction.
     *
     * A smaller arena overflows in heavy scenes and drops the draws that do
     * not fit, which is bad; no arena drops all of them, which is worse. So
     * walk down until something succeeds and say which size won. */
    {
        static const size_t k_try[] = {
            24u << 20, 16u << 20, 8u << 20, 4u << 20
        };
        size_t i;
        /* Release the previous session's arena first. The main loop restarts
         * sessions in place, and this used to just overwrite the pointer: five
         * restarts leaked 48 MiB apiece until the allocator had nothing left
         * and the renderer came up disabled -- "NO vertex arena at any size"
         * on a console with a perfectly healthy 256 MiB of RSX memory. */
        if (s_arena) { rsxFree(s_arena); s_arena = NULL; s_arena_capacity = 0; }
        for (i = 0; i < sizeof k_try / sizeof k_try[0]; i++) {
            s_arena = (RenderVertex *)rsxMemalign(128, k_try[i]);
            if (!s_arena)
                continue;
            if (rsxAddressToOffset(s_arena, &s_arena_offset) != 0) {
                rsxFree(s_arena);
                s_arena = NULL;
                continue;
            }
            s_arena_capacity = k_try[i] / sizeof(RenderVertex);
            LOG_INFO(LOG_CORE, "gx_render: vertex arena %u MiB (%u verts)",
                     (unsigned)(k_try[i] >> 20), (unsigned)s_arena_capacity);
            break;
        }
        if (!s_arena) {
            LOG_ERROR(LOG_VIDEO, "gx_render: NO vertex arena at any size");
            return -1;
        }
    }
    s_arena_used = 0;
    return 0;
}

void gx_render_shutdown(void)
{
    unsigned i;
    shader_caches_clear();
    tex_quarantine_reap(s_tex_frame, 1);
    for (i = 0; i < TEXCACHE_SLOTS; i++) {
        if (s_texcache[i].pixels) {
            rsxFree(s_texcache[i].pixels);
            s_texcache[i].pixels = NULL;
        }
        s_texcache[i].valid = 0;
    }
    {
        unsigned k;
        for (k = 0; k < EFB_COPY_TARGETS; k++)
            if (s_efb_surf[k].mem) { rsxFree(s_efb_surf[k].mem);
                                     s_efb_surf[k].mem = NULL; }
    }
    efb_copy_reset();
    if (s_arena) { rsxFree(s_arena); s_arena = NULL; }
}

/* Dump one EFB copy target's surface (devlink "cshot <index>"): colour as a
 * PPM and alpha as a PGM in /dev_hdd0/tmp, raw, before any bind remap -- the
 * pixels the RSX blitted. For checking the post-process chain one link at a
 * time instead of only seeing its end. */
int gx_render_dump_copy(unsigned idx, void (*say)(const char *, ...))
{
    EfbSurface *sf;
    char path[96];
    FILE *f;
    u32 x, y;
    if (idx >= EFB_COPY_TARGETS) return -1;
    sf = &s_efb_surf[idx];
    if (!sf->mem || !sf->width || !sf->height) { say("cshot: copy%u has no surface", idx); return -1; }
    rsx_wait_idle();
    snprintf(path, sizeof path, "/dev_hdd0/game/NSMBPS301/USRDIR/debug/copy-%u.ppm", idx);
    f = fopen(path, "wb");
    if (!f) return -1;
    fprintf(f, "P6\n%u %u\n255\n", (unsigned)sf->width, (unsigned)sf->height);
    for (y = 0; y < sf->height; y++)
        for (x = 0; x < sf->width; x++) {
            const u8 *px = (const u8 *)sf->mem + y * sf->pitch + x * 4u;
            fputc(px[1], f); fputc(px[2], f); fputc(px[3], f);   /* A R G B */
        }
    fclose(f);
    snprintf(path, sizeof path, "/dev_hdd0/game/NSMBPS301/USRDIR/debug/copy-%u-a.pgm", idx);
    f = fopen(path, "wb");
    if (!f) return -1;
    fprintf(f, "P5\n%u %u\n255\n", (unsigned)sf->width, (unsigned)sf->height);
    for (y = 0; y < sf->height; y++)
        for (x = 0; x < sf->width; x++)
            fputc(((const u8 *)sf->mem)[y * sf->pitch + x * 4u], f);
    fclose(f);
    say("cshot: copy%u %ux%u -> copy-%u.ppm / -a.pgm", idx,
        (unsigned)sf->width, (unsigned)sf->height, idx);
    return 0;
}

/* ------------------------------------------------------------------ */
/* One-frame trace (devlink "ftrace")                                    */
/*                                                                      */
/* Every draw and EFB copy of one whole frame as fixed-size records in   */
/* /dev_hdd0/tmp/ftrace.bin (tools/ftrace.py decodes it). The race's     */
/* post-process composite is a sequence of copies and full-screen quads  */
/* that only makes sense in order; a single-draw dump cannot show which  */
/* step loses the scene.                                                 */
/* ------------------------------------------------------------------ */
typedef struct {
    u8  kind;           /* 1 draw, 2 EFB copy */
    u8  prim, ortho, tev;
    u16 nverts, ind;    /* vertex count, indirect stages */
    u32 idx;            /* draws issued so far this frame */
    u32 bp[8];          /* draws: BP 00 41 42 40 F3 20 21 59;
                         * copies: clear colour, clear z, PE control */
    f32 vp[6];          /* viewport scale xyz, offset xyz */
    u32 tex[2];         /* textures TEV stages 0/1 sample (address, 0 = none) */
    u32 texwh[2];       /* width << 16 | height */
    s16 copy[2];        /* EFB copy target backing them, -1 = none */
    u32 extra[4];       /* copies: src x<<16|y, w<<16|h, dest, flags/format */
} FtRec;

#define FT_MAX 12288u
int g_ftrace_arm;                    /* devlink sets 1; frame_begin runs it */
static FtRec *s_ft;
static unsigned s_ft_n;
static int s_ft_on;

/* Alongside the frame trace: every orthographic draw's whole BP register
 * file (bpdump.bin), and that of all the others. The post-process passes are
 * all orthographic, and what a TEV pass computes is a fact in these
 * registers -- stage combiners, swap tables, konst selections, colours. */
#define BPD_MAX 700
typedef struct {
    u32 idx;                    /* within-frame draw index (ftrace's @n) */
    u32 nverts;
    u32 raw[256];
    u32 xf[13];                 /* XF 0x101A..0x1026: viewport, projection */
    u32 posmtx;                 /* MATRIXINDEX_A position-matrix index      */
    f32 pos[4][3];              /* the first four vertices' positions        */
    u32 pmraw[12];              /* that position matrix, 3 rows of 4         */
    u32 cp[6];                  /* vertex descriptor low, high, format number, address, primitive, 0 */
    u32 xfr[0x58];              /* XF registers 0x1000..0x1057 */
    f32 reg[4][4], konst[4][4]; /* the combiner's registers and constants */
    u32 light[128];             /* XF 0x600: the eight lights */
    u32 prog[6];                /* the pair it was drawn with: serials, offset, words, registers, coordinates */
    u32 code[256];              /* the start of the fragment program, as it lies in graphics memory */
} BpdRec;
static BpdRec  *s_bpd;
static unsigned s_bpd_n;

static void ftrace_frame_edge(void)
{
    if (s_ft_on) {
        FILE *f = fopen("/dev_hdd0/game/NSMBPS301/USRDIR/debug/ftrace.bin", "wb");
        if (f) {
            u32 hdr[4] = { 0x46545231u, s_ft_n, (u32)sizeof(FtRec), 0 };
            fwrite(hdr, sizeof hdr, 1, f);
            fwrite(s_ft, sizeof(FtRec), s_ft_n, f);
            fclose(f);
        }
        f = s_bpd ? fopen("/dev_hdd0/game/NSMBPS301/USRDIR/debug/bpdump.bin", "wb") : NULL;
        if (f) {
            u32 hdr[4] = { 0x42504431u, s_bpd_n, (u32)sizeof(BpdRec), 0 };
            fwrite(hdr, sizeof hdr, 1, f);
            fwrite(s_bpd, sizeof(BpdRec), s_bpd_n, f);
            fclose(f);
        }
        LOG_INFO(LOG_VIDEO, "ftrace: %u records written", s_ft_n);
        s_ft_on = 0;
        g_ftrace_arm = 0;
        return;
    }
    if (g_ftrace_arm == 1) {
        if (!s_ft)
            s_ft = (FtRec *)malloc(FT_MAX * sizeof(FtRec));
        if (!s_bpd)
            s_bpd = (BpdRec *)malloc(BPD_MAX * sizeof(BpdRec));
        s_bpd_n = 0;
        s_ft_n = 0;
        s_ft_on = s_ft != NULL;
        g_ftrace_arm = 2;
    }
}

u32 g_ftrace_from;                   /* first within-frame draw recorded */

static void ftrace_draw(const GXState *g, GXPrimitive prim, u16 nverts, u64 idx,
                        unsigned vat, u32 data_addr)
{
    FtRec *r;
    unsigned st, k = 0;
    if (idx < g_ftrace_from)
        return;
    if (s_bpd && s_bpd_n < BPD_MAX) {
        BpdRec *b = &s_bpd[s_bpd_n++];
        unsigned v;
        u32 a = data_addr;
        memset(b, 0, sizeof *b);
        b->idx = (u32)idx;
        b->nverts = nverts;
        memcpy(b->raw, g->bp.raw, sizeof b->raw);
        b->cp[0] = g->parser.cp.vcd_lo; b->cp[1] = g->parser.cp.vcd_hi; b->cp[2] = vat; b->cp[3] = data_addr; b->cp[4] = (u32)prim;
        memcpy(b->xfr, &g->xf.mem[0x1000], sizeof b->xfr);
        memcpy(b->light, &g->xf.mem[0x600], sizeof b->light);
        for (v = 0; v < 4u; v++) { memcpy(b->reg[v], g->bp.tev_reg[v], 16); memcpy(b->konst[v], g->bp.tev_konst[v], 16); }
        memcpy(b->xf, &g->xf.mem[0x101A], sizeof b->xf);
        b->posmtx = g->xf.mem[0x1018] & 0x3Fu;
        memcpy(b->pmraw, &g->xf.mem[b->posmtx * 4u], sizeof b->pmraw);
        for (v = 0; v < 4u && v < nverts; v++) {
            VtxAttributes va;
            u32 used = vtx_decode(&g->parser.cp, vat, a, &va);
            if (!used)
                break;
            a += used;
            b->pos[v][0] = va.position[0];
            b->pos[v][1] = va.position[1];
            b->pos[v][2] = va.position_count >= 3 ? va.position[2] : 0.0f;
        }
    }
    if (s_ft_n >= FT_MAX) return;
    r = &s_ft[s_ft_n++];
    memset(r, 0, sizeof *r);
    r->kind = 1;
    r->prim = (u8)prim;
    r->ortho = (u8)(g->xf.projection_orthographic | ((g->parser.cp.vcd_lo & 1u) << 1));   /* bit 1: skinned */
    r->tev = (u8)g->bp.genmode.num_tev_stages;
    r->ind = (u16)g->bp.genmode.num_indstages;
    r->nverts = nverts;
    r->idx = (u32)idx;
    r->bp[0] = g->bp.raw[0x00]; r->bp[1] = g->bp.raw[0x41];
    r->bp[2] = g->bp.raw[0x42]; r->bp[3] = g->bp.raw[0x40];
    r->bp[4] = g->bp.raw[0xF3]; r->bp[5] = g->bp.raw[0x20];
    r->bp[6] = g->bp.raw[0x21]; r->bp[7] = g->bp.raw[0x59];
    memcpy(r->vp, g->xf.viewport_scale, 3 * sizeof(f32));
    memcpy(r->vp + 3, g->xf.viewport_offset, 3 * sizeof(f32));
    r->copy[0] = r->copy[1] = -1;
    for (st = 0; st < g->bp.genmode.num_tev_stages && st < BP_MAX_TEV_STAGES && k < 2; st++) {
        const BPTevStage *ts = &g->bp.tev[st];
        const BPTexture *t;
        EfbCopyTarget *ct;
        if (!ts->tex_enable) continue;
        t = &g->bp.tex[ts->tex_map & 7u];
        r->tex[k] = t->address;
        r->texwh[k] = ((u32)t->width << 16) | (u32)t->height;
        ct = efb_copy_find(t->address, t->width, t->height, t->format);
        if (ct) r->copy[k] = (s16)efb_copy_index(ct);
        k++;
    }
}

static void ftrace_copy(const BPCopy *cp, const GXState *g, u64 idx)
{
    u32 pe_control = g->bp.pe_control;
    FtRec *r;
    if (!s_ft_on || s_ft_n >= FT_MAX) return;
    r = &s_ft[s_ft_n++];
    memset(r, 0, sizeof *r);
    r->kind = 2;
    r->idx = (u32)idx;
    r->bp[0] = cp->clear_color;
    r->bp[1] = cp->clear_z;
    r->bp[2] = pe_control;          /* pixel format 3 = Z24: a depth copy */
    r->extra[0] = (cp->src_x << 16) | (cp->src_y & 0xFFFFu);
    r->extra[1] = (cp->width << 16) | (cp->height & 0xFFFFu);
    r->extra[2] = cp->dest_addr;
    r->extra[3] = (cp->clear << 31) | (cp->half_scale << 30) | (cp->to_xfb << 29) |
                  (cp->intensity << 28) | (cp->format & 0xFFu) |
                  /* the update masks the copy's clear obeys */
                  ((u32)(g->bp.zmode.update_enable != 0) << 26) |
                  ((u32)(g->bp.blend.color_update != 0) << 25) |
                  ((u32)(g->bp.blend.alpha_update != 0) << 24);
}

static u8 *s_spu_dst;     /* where the SPUs put the last single draw */
static int s_dinfo_vtx;   /* dinfo: log this draw's decoded vertices too */
u32 g_draw_skip_min, g_draw_skip_max;

/* dinfo: the draw's whole transform state, for tests/renderer/vpdump to rebuild
 * its vertex program on a desktop. Big-endian u32s throughout. */
static void dinfo_write_state(const GXState *g, unsigned vat)
{
    extern unsigned g_gx_state_mask;
    extern int g_xf_mirror;
    FILE *f = fopen("/dev_hdd0/game/NSMBPS301/USRDIR/debug/dinfo-state.bin", "wb");
    const GXCPRegs *cp = &g->parser.cp;
    u32 hdr[6];
    unsigned r;
    if (!f)
        return;
    hdr[0] = 0x58465331u; hdr[1] = XF_MEM_SIZE; hdr[2] = g_gx_state_mask;
    hdr[3] = (u32)g_xf_mirror; hdr[4] = vat; hdr[5] = 0;
    fwrite(hdr, sizeof hdr, 1, f);
    fwrite(g->xf.mem, sizeof(u32), XF_MEM_SIZE, f);
    fwrite(g->bp.raw, sizeof(u32), 256, f);
    fwrite(cp, sizeof *cp, 1, f);
    for (r = 0; r < 4; r++) {
        fwrite(g->bp.tev_reg[r], sizeof(f32), 4, f);
        fwrite(g->bp.tev_konst[r], sizeof(f32), 4, f);
    }
    fclose(f);
}

/* dinfo by texture: does this draw sample the texture at `addr` on any stage? */
u32 g_draw_info_tex;
static int draw_samples_texture(const GXState *g, u32 addr)
{
    u32 maps = tev_texmap_mask(&g->bp);
    unsigned m;
    for (m = 0; m < 8u; m++)
        if ((maps & (1u << m)) && g->bp.tex[m].address == addr)
            return 1;
    return 0;
}

static void batch_flush(void);   /* draw batching, below */
static void light_report_edge(void);
static void pixel_report_edge(void);
extern int g_pixel_report;

void gx_render_frame_begin(void)
{
    batch_flush();
    ftrace_frame_edge();
    light_report_edge();
    pixel_report_edge();
    /* Frame s_tex_frame's draws are all queued: fence them (see
     * tex_quarantine_reap), then reap what earlier fences released. */
    rsx_fence_emit(s_tex_frame + 1u);
    s_tex_frame++;
    tex_quarantine_reap(s_tex_frame, 0);
    if (s_tex_frame % 64u == 0)
        efb_surf_let_go(0);
    {   /* other buttons do these things now: the pictures that show them are made again */
        static u32 asked; unsigned i;
        if (g_pad_pictures_asked != asked) {
            asked = g_pad_pictures_asked;
            for (i = 0; i < TEXCACHE_SLOTS; i++) {
                TexEntry *e = &s_texcache[i];
                if (!e->valid || !e->pads) continue;
                tex_quarantine_push(e->pixels); e->pixels = NULL; e->valid = 0;
            }
        }
    }
    if (s_tex_frame % 600u == 0) {      /* for tests: debug/full.txt, the KB of graphics memory to leave */
        FILE *f = fopen("/dev_hdd0/game/NSMBPS301/USRDIR/debug/full.txt", "r");
        unsigned leave = 0, took = 0, size, old = 0, i;
        if (f) {
            if (fscanf(f, "%u %u", &leave, &old) >= 1) {
                void *kept = rsxMemalign(65536, leave * 1024u);
                /* with a 1 after it: by textures of a course left long ago, as after an hour of play */
                for (i = 0; old && kept && i < TEXCACHE_SLOTS; i++) {
                    TexEntry *e = &s_texcache[i * 5u % TEXCACHE_SLOTS];
                    void *m;
                    if (e->valid || e->pixels) continue;
                    if (!(m = rsxMemalign(128, 87552u + i % 7u * 32768u))) break;
                    memset(e, 0, sizeof *e);
                    e->pixels = (u32 *)m; e->valid = 1; e->hash_frame = s_tex_frame - 4000u - i;
                    took += (87552u + i % 7u * 32768u) >> 10;
                }
                if (!old)
                for (size = 1u << 20; kept && size >= 65536u; size >>= 1)
                    while (rsxMemalign(65536, size)) took += size >> 10;
                if (kept) rsxFree(kept);
                LOG_INFO(LOG_CORE, "for a test: %u KB of graphics memory taken", took);
            }
            fclose(f);
        }
    }
    if (hd_tick(s_tex_frame))
        rsxInvalidateTextureCache(rsx_context(), GCM_INVALIDATE_TEXTURE);
#ifdef __PS3__
    {   extern void spu_vtx_frame_mark(u32 serial);
        extern void spu_vtx_join(void);
        spu_vtx_join();          /* prior frame fully decoded */
        spu_vtx_frame_mark(s_tex_frame);   /* its arena space frees at the fence above */
    }
#endif
    pipeline_state_cache_invalidate();   /* one full emit per frame: self-heals
                                          * any out-of-band RSX state pokes */
    gcmContextData *c = rsx_context();

    prof_enter(PH_CMD);                 /* PHASE PROFILE */
    /* The arenas are rewritten from the start every frame; the RSX must not
     * serve last frame's vertices from its cache at the same addresses. */
    if (c)
        rsxInvalidateVertexCache(c);
    s_arena_used = 0;
    s_const_epoch++;                    /* invalidate the constant caches */
    {   extern void rsx_shader_new_frame(void);
        rsx_shader_new_frame();         /* and the program binding */
    }
    /* rsx_frame_begin has just written a frame-wide viewport and scissor, so
     * whatever the per-draw cache thinks is in the GPU is no longer true. */
    gx_view_state_dirty();

    /* Start every *title* frame with a fresh depth buffer.
     *
     * The platform only re-establishes the surface (and clears) on the frames
     * it actually presents, which at a reduced present rate is one title frame
     * in several. Colour survives that happily -- the next frame paints over
     * it -- but depth does not: now that the depth test is honoured, a stale
     * buffer from the previous title frame rejects the new frame's geometry
     * wherever it happens to sit further away. Clearing here rather than in
     * the present path ties the reset to the thing it belongs to, which is the
     * guest's frame rather than the display's. */
    if (c) {
        /* The scissor bounds the clear, and draws now set their own -- a
         * render-to-texture batch leaves it closed down to a 128x128 corner.
         * Without reopening it here the depth clear silently applies to that
         * corner only, on every title frame the platform does not present (it
         * re-establishes the surface only on the frames it flips). Cheap, once
         * per title frame, and the per-draw cache is told the GPU moved. */
        rsxSetScissor(c, 0, 0, (u16)rsx_efb_width(), (u16)rsx_efb_height());
        gx_view_state_dirty();
        rsxSetClearDepthStencil(c, 0xffffff00u);
        rsxSetDepthWriteEnable(c, GCM_TRUE);   /* or the clear is a no-op */
        rsxClearSurface(c, GCM_CLEAR_Z | GCM_CLEAR_S);
        /* This clear is also what makes the Zcull region valid again, so the
         * Zcull surface is cleared and the unit re-enabled on the back of it.
         * It has to happen here and not only in rsx_clear: the platform
         * re-establishes the surface once per PRESENTED frame while this runs
         * once per TITLE frame, so at a reduced present rate most title frames
         * reach the guest's geometry through this path alone -- and a Zcull
         * region that is never revalidated after a depth clear rejects
         * fragments against the previous frame's depth bounds.
         *
         * The control registers this pairs with are emitted in
         * rsx_frame_begin. They survive from there to here because only a flip
         * resets the RSX context, and a flip is always followed by
         * rsx_frame_begin before anything else draws. */
        rsx_zcull_after_depth_clear();
    }
    prof_exit();                        /* PHASE PROFILE */
}
void gx_render_frame_end(void)   { }

/* ------------------------------------------------------------------ */
/* Shader generation                                                    */
/* ------------------------------------------------------------------ */

/* Build (or find) the program pair for the current GX state. Returns NULL if
 * the pair could not be produced, in which case the draw is skipped rather
 * than rendered wrongly. */
int g_shader_flush_req;
int g_fp_dump_req;

static ShaderEntry *shaders_for_state_impl(const GXState *g);
/* Where a shader build's time goes: evicting the slot, the vertex program,
 * the fragment program, the uploads. Timebase ticks, cumulative. */
u64 g_sg_ticks[4], g_sg_count, g_fp_recolored;

static ShaderEntry *shaders_for_state(const GXState *g)
{
    const int depth = g_prof.depth;
    ShaderEntry *e = shaders_for_state_impl(g);
    if (g_prof.depth > depth)
        prof_exit();                    /* the generation region, on any return */
    return e;
}

/* The way a set-associative lookup picks its slot: the one already holding
 * `key` (*hit), else the free or least recently used way. */
static unsigned shader_way(ShaderSet *s, u64 key, u32 clock, int *hit)
{
    unsigned w, victim = 0;
    for (w = 0; w < SHADER_CACHE_WAYS; w++) {
        if (s->used[w] && s->key[w] == key) { s->last[w] = clock; *hit = 1; return w; }
        if (!s->used[w] || (s->used[victim] && s->last[w] < s->last[victim])) victim = w;
    }
    *hit = 0;
    return victim;
}

static VpEntry *vertex_program_for_state(const GXState *g, u32 clock)
{
    static u32 vp_code[VP_WORDS_MAX];
    const u64 key = xf_state_hash(g);
    VpEntry *e, *victim;
    VPEmitter ve;
    XFProgramInfo xinfo;
    u64 t0, t1;

    ShaderSet *const set = &s_vsets[(unsigned)(key % (VP_CACHE_SIZE / SHADER_CACHE_WAYS))];
    int hit;
    const unsigned way = shader_way(set, key, clock, &hit);
    victim = &s_vcache[(unsigned)(set - s_vsets) * SHADER_CACHE_WAYS + way];
    if (hit) {
        __builtin_prefetch(victim);     /* read after the pixel program is found */
        return victim;
    }

    if (g_prof.depth == 0 || g_prof.stack[g_prof.depth] != PH_SHGEN)
        prof_enter(PH_SHGEN);
    t0 = prof_tb();
    e = victim;
    set->used[way] = 0;                 /* until it is made */
    free(e->vp_code);       /* uploaded through the ring at bind: nothing
                             * queued still reads this copy */
    memset(e, 0, sizeof *e);
    vp_init(&ve, vp_code, VP_WORDS_MAX);
    if (xf_generate(g, &ve, &xinfo) != 0 || ve.overflow || xinfo.truncated) {
        /* Counted, not only logged: a program that does not fit means the
         * draw is skipped, and a missing object with a warning buried in a
         * log the console cannot show is indistinguishable from geometry
         * that was never submitted. */
        g_gx_render.programs_failed++;
        LOG_WARN(LOG_VIDEO, "gx_render: vertex program generation failed");
        return NULL;
    }
    e->vp_code = (u32 *)malloc(ve.used * sizeof(u32));
    if (!e->vp_code)
        return NULL;
    memcpy(e->vp_code, vp_code, ve.used * sizeof(u32));
    rsx_vp_create(&e->vp, e->vp_code, ve.used, ve.used / 4,
                  ve.input_mask, ve.output_mask);
    e->xinfo = xinfo;
    set->key[way] = key; set->last[way] = clock; set->used[way] = 1;
    e->used = 1;
    t1 = prof_tb();
    g_sg_ticks[1] += t1 - t0;                /* vertex program */
    g_sg_count++;
    g_gx_render.programs_built++;
    return e;
}

static FpEntry *fragment_program_for_state(const GXState *g, u32 clock)
{
    static u32 fp_code[FP_WORDS_MAX];
    const u64 key = tev_state_hash(&g->bp);
    FpEntry *e, *victim;
    FPEmitter fe;
    TevProgramInfo tinfo;
    u64 t0, t1, t2;

    ShaderSet *const set = &s_fsets[(unsigned)(key % (FP_CACHE_SIZE / SHADER_CACHE_WAYS))];
    int hit;
    const unsigned way = shader_way(set, key, clock, &hit);
    victim = &s_fcache[(unsigned)(set - s_fsets) * SHADER_CACHE_WAYS + way];
    if (hit) {
        __builtin_prefetch(victim);
        return victim;
    }

    if (g_prof.depth == 0 || g_prof.stack[g_prof.depth] != PH_SHGEN)
        prof_enter(PH_SHGEN);
    t0 = prof_tb();
    e = victim;
    set->used[way] = 0;                 /* until it is made */
    if (e->used)
        rsx_fp_destroy(&e->fp);
    memset(e, 0, sizeof *e);
    t1 = prof_tb();
    g_sg_ticks[0] += t1 - t0;                /* evict */
    fp_init(&fe, fp_code, FP_WORDS_MAX);
    if (tev_generate(&g->bp, &fe, &tinfo) != 0 || fe.overflow ||
        tinfo.truncated) {
        g_gx_render.programs_failed++;
        LOG_WARN(LOG_VIDEO, "gx_render: fragment program generation failed");
        return NULL;
    }
    {   /* Fewer steps and registers for every pixel. */
        int regs = (int)tinfo.temps_used, left = fp_tidy(fp_code, (int)fe.used, NULL, NULL, 0, &regs);
        if (left) { fe.used = (u32)left; tinfo.temps_used = (u32)regs; }
    }
    {   /* built before with other colours? */
        extern u64 g_tev_shape; extern u64 g_fp_recolored;
        static u32 shapes[1024];
        const u32 s = (u32)(g_tev_shape >> 32) ^ (u32)g_tev_shape, at = (u32)(g_tev_shape >> 7) & 1023u;
        if (shapes[at] == s) g_fp_recolored++;
        shapes[at] = s;
    }
    t2 = prof_tb();
    g_sg_ticks[2] += t2 - t1;                /* fragment program */
    /* Every coordinate the generated TEV program reads is declared -- an
     * undeclared coordinate interpolates only its first two components,
     * which is how the fog coordinate would arrive frozen. */
    if (rsx_fp_create(&e->fp, fp_code, fe.used, tinfo.temps_used,
                      tev_texcoord_mask(&g->bp) | (g_tev_carry ? 1u << TEV_CARRY_COORD : 0u)) != 0)
        return NULL;
    g_sg_ticks[3] += prof_tb() - t2;         /* upload */
    set->key[way] = key; set->last[way] = clock; set->used[way] = 1;
    e->used = 1;
    g_sg_count++;
    g_gx_render.programs_built++;
    return e;
}

/* Where a picture's pixels go (debug/pixels.txt, gx_front.cpp): for one picture as it is, and one whose depth test lets
 * everything through, how many pixels each colour program worked on, how long the program is, and when the RSX was
 * through with it. On a real PS3 the times are what counts; an emulator can only show the pixels. */
int g_pixel_report;                 /* 1 asked for, 2 a picture as it is, 3 one without the depth test */
#define PX_MOST 2040u
static struct { u32 serial, shapes; u16 words, regs; u8 maps, blend, ztest, zwrite, atest; } s_px[PX_MOST];
static unsigned s_px_n;
static u64 s_px_corners, s_px_vwork, s_px_listed;     /* corners the RSX reads, times the vertex program's length, and named by index lists */

static void pixel_mark(const RsxFragProgram *fp, const BPState *bp)
{
    gcmContextData *c = rsx_context();
    if (s_px_n >= PX_MOST) return;
    rsxSetZCullEnable(c, GCM_TRUE, GCM_FALSE);      /* an emulator counts only while this unit is on; no region is bound */
    if (s_px_n && s_px[s_px_n - 1].serial == fp->serial && s_px[s_px_n - 1].blend == bp->blend.blend_enable &&
        s_px[s_px_n - 1].ztest == bp->zmode.enable) { s_px[s_px_n - 1].shapes++; return; }
    if (s_px_n) rsxSetReport(c, GCM_ZPASS_PIXEL_CNT, s_px_n);
    else { rsxSetClearReport(c, GCM_ZPASS_PIXEL_CNT); rsxSetZPixelCountEnable(c, GCM_TRUE); rsxSetReport(c, GCM_ZPASS_PIXEL_CNT, 0); }
    memset(&s_px[s_px_n], 0, sizeof s_px[0]);
    s_px[s_px_n].serial = fp->serial; s_px[s_px_n].words = (u16)fp->words; s_px[s_px_n].regs = (u16)fp->num_regs;
    s_px[s_px_n].maps = (u8)__builtin_popcount(tev_texmap_mask(bp));
    s_px[s_px_n].blend = bp->blend.blend_enable; s_px[s_px_n].ztest = bp->zmode.enable; s_px[s_px_n].zwrite = bp->zmode.update_enable;
    s_px[s_px_n].atest = bp->alpha_test.comp0 != 7 || bp->alpha_test.comp1 != 7; s_px[s_px_n].shapes = 1;
    s_px_n++;
}

static void pixel_report_edge(void)
{
    if (!g_pixel_report) return;
    if (g_pixel_report >= 2 && s_px_n) {
        static struct { u32 serial; u16 words, regs; u8 maps, blend, atest; u32 shapes; u64 pixels, ns; } sum[256];
        unsigned i, k, n = 0; u64 pixels = 0, work = 0, first, last;
        gcmContextData *c = rsx_context();
        rsxSetReport(c, GCM_ZPASS_PIXEL_CNT, s_px_n); rsxSetZPixelCountEnable(c, GCM_FALSE); rsxSetZCullEnable(c, GCM_FALSE, GCM_FALSE);
        rsx_wait_idle();
        first = gcmGetReportDataAddress(0)->timer; last = gcmGetReportDataAddress(s_px_n)->timer;
        memset(sum, 0, sizeof sum);
        for (i = 0; i < s_px_n; i++) {
            const u32 a = gcmGetReportDataAddress(i)->value, b = gcmGetReportDataAddress(i + 1)->value;
            const u64 t = gcmGetReportDataAddress(i + 1)->timer - gcmGetReportDataAddress(i)->timer;
            for (k = 0; k < n && !(sum[k].serial == s_px[i].serial && sum[k].blend == s_px[i].blend); k++) { }
            if (k == 256) continue;
            if (k == n) { n++; sum[k].serial = s_px[i].serial; sum[k].words = s_px[i].words; sum[k].regs = s_px[i].regs; sum[k].maps = s_px[i].maps; sum[k].blend = s_px[i].blend; sum[k].atest = s_px[i].atest; }
            sum[k].pixels += b - a; sum[k].shapes += s_px[i].shapes; sum[k].ns += t; pixels += b - a; work += (u64)(b - a) * (s_px[i].words / 4u);
        }
        LOG_INFO(LOG_CORE, "PIXELS %s: %u K pixels, %u K steps, %u programs, %u changes, %u x %u, %u us", g_pixel_report == 2 ? "as it is" : "without depth",
                 (unsigned)(pixels / 1000u), (unsigned)(work / 1000u), n, s_px_n, (unsigned)rsx_efb_width(), (unsigned)rsx_efb_height(), (unsigned)((last - first) / 1000u));
        LOG_INFO(LOG_CORE, "PIXELS   corners: %u, vertex program steps: %u K, in lists: %u", (unsigned)s_px_corners, (unsigned)(s_px_vwork / 1000u), (unsigned)s_px_listed);
        for (i = 0; i < n && i < 40u; i++) {
            unsigned best = i;
            for (k = i + 1; k < n; k++) if (sum[k].pixels * sum[k].words > sum[best].pixels * sum[best].words) best = k;
            { __typeof__(sum[0]) t = sum[i]; sum[i] = sum[best]; sum[best] = t; }
            LOG_INFO(LOG_CORE, "PIXELS   program %u: %u K pixels x %u steps, %u registers, %u textures%s%s, %u shapes, %u us", (unsigned)sum[i].serial, (unsigned)(sum[i].pixels / 1000u),
                     sum[i].words / 4u, sum[i].regs, sum[i].maps, sum[i].blend ? ", blended" : "", sum[i].atest ? ", cut out" : "", (unsigned)sum[i].shapes, (unsigned)(sum[i].ns / 1000u));
        }
    }
    s_px_n = 0; s_px_corners = s_px_vwork = s_px_listed = 0;
    {   /* as it is, without depth, as it is again: an emulator's first count comes out empty */
        static int round;
        if (g_pixel_report == 3) { g_pixel_report = round ? 0 : 2; round = !round; }
        else if (g_pixel_report == 2 && round) { g_pixel_report = 0; round = 0; }
        else g_pixel_report++;
    }
}

/* One picture's lighting in words (debug/light.txt, gx_front.cpp): every kind
 * of material the picture draws, once, with the lights it reads, its texture
 * coordinates, its combiner and where its textures come from. */
int g_light_report;                 /* 1 asked for, 2 this picture */
static u64 s_lr_seen[160];

static void light_say(const char *fmt, ...)
{
    char text[160];
    va_list ap;
    va_start(ap, fmt); vsnprintf(text, sizeof text, fmt, ap); va_end(ap);
    LOG_INFO(LOG_CORE, "%s", text);
}

static void light_report_edge(void)
{
    if (g_light_report == 1) { g_light_report = 2; s_lr_n = 0; s_lr_serial = s_copy_serial; LOG_INFO(LOG_CORE, "LIGHT begin"); return; }
    if (g_light_report == 2) {
        unsigned i, n = 0;
        g_light_report = 0;
        rsx_wait_idle();
        LOG_INFO(LOG_CORE, "LIGHT end, %u materials", s_lr_n);
        for (i = 0; i < EFB_COPY_TARGETS && n < 24; i++) {
            const EfbCopyTarget *t = efb_copy_entry(i);
            if (!t || !t->valid || t->width < 32 || s_efb_surf[i].serial <= s_lr_serial) continue;
            LOG_INFO(LOG_CORE, "LIGHT copy %u = %08x fmt %u", i, (unsigned)t->addr, (unsigned)t->fmt);
            gx_render_dump_copy(i, light_say); n++;
        }
    }
}

static void light_report(const GXState *g)
{
    const u32 *x = g->xf.mem;
    const BPState *bp = &g->bp;
    const unsigned stages = bp_tev_stage_count(bp);
    u64 h = xf_state_hash(g) * 31u + tev_state_hash(bp);
    unsigned i, k, lm = 0;
    h = h * 31u + bp->tex[bp->tev[0].tex_map & 7u].address;
    for (i = 0; i < 4; i++) h = h * 31u + x[0x100Au + i];
    if (bp->genmode.num_indstages) h = h * 31u + g_gx_render.draws;     /* the light pictures: every one */
    for (i = 0; i < s_lr_n; i++) if (s_lr_seen[i] == h) return;
    if (s_lr_n >= sizeof s_lr_seen / sizeof s_lr_seen[0]) return;
    if (!bp->genmode.num_indstages && s_lr_n >= 100u) return;
    s_lr_seen[s_lr_n++] = h;
    LOG_INFO(LOG_CORE, "LMAT %u ortho=%u vcd=%08x/%08x mtx=%08x/%08x nchan=%u c0=%08x a0=%08x c1=%08x a1=%08x amb=%08x,%08x mat=%08x,%08x blend=%06x alpha=%06x",
             s_lr_n, g->xf.projection_orthographic, g->parser.cp.vcd_lo, g->parser.cp.vcd_hi, x[0x1018], x[0x1019],
             g->xf.num_colorchans, x[0x100E], x[0x1010], x[0x100F], x[0x1011],
             x[0x100A], x[0x100B], x[0x100C], x[0x100D], bp->raw[0x41], bp->raw[0xF3]);
    for (i = 0; i < g->xf.num_colorchans && i < 2u; i++) {
        const u32 c = x[0x100E + i], a = x[0x1010 + i];
        if (c & 2u) lm |= ((c >> 2) & 15u) | (((c >> 11) & 15u) << 4);
        if (a & 2u) lm |= ((a >> 2) & 15u) | (((a >> 11) & 15u) << 4);
    }
    for (i = 0; i < 8u; i++)
        if (lm >> i & 1u) {
            f32 L[20];
            xf_light_constants(&g->xf, i, L);
            LOG_INFO(LOG_CORE, "  light %u col=%08x cos={%g %g %g} dist={%g %g %g} pos={%g %g %g} dir={%g %g %g}", i,
                     x[0x603 + i * 16], L[4], L[5], L[6], L[8], L[9], L[10], L[12], L[13], L[14], L[16], L[17], L[18]);
        }
    if (lm) {
        f32 N[12];
        xf_normal_matrix(&g->xf, x[0x1018] & 0x3Fu, N);
        LOG_INFO(LOG_CORE, "  nrm {%g %g %g} {%g %g %g} {%g %g %g}", N[0], N[1], N[2], N[4], N[5], N[6], N[8], N[9], N[10]);
    }
    for (i = 0; i < g->xf.num_texgens && i < 8u; i++) {
        const u32 mi = x[i < 4u ? 0x1018 : 0x1019] >> (i < 4u ? 6u + 6u * i : 6u * (i - 4u)) & 0x3Fu;
        const u32 *r = &x[mi * 4u];
        f32 v[12];
        for (k = 0; k < 12u; k++) { union { u32 u; f32 f; } c; c.u = r[k]; v[k] = c.f; }
        LOG_INFO(LOG_CORE, "  texgen %u %08x post=%08x dual=%u row %u {%g %g %g %g} {%g %g %g %g} {%g %g %g %g}", i, x[0x1040 + i], x[0x1050 + i],
                 x[0x1012] & 1u, (unsigned)mi, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11]);
    }
    for (i = 0; i < stages && i < 16u; i++) {
        const BPTevStage *s = &bp->tev[i];
        const BPTexture *t = &bp->tex[s->tex_map & 7u];
        const EfbCopyTarget *ct = s->tex_enable ? efb_copy_find(t->address, t->width, t->height, t->format) : NULL;
        LOG_INFO(LOG_CORE, "  stage %u c=%06x a=%06x ras=%u k=%u,%u ind=%06x tex=%d coord=%u %08x %ux%u fmt=%u copy=%d", i,
                 s->color_env, s->alpha_env, (unsigned)s->ras_channel, (unsigned)s->konst_color, (unsigned)s->konst_alpha,
                 (unsigned)bp->tevind[i].raw, s->tex_enable ? (int)(s->tex_map & 7u) : -1, (unsigned)s->tex_coord,
                 (unsigned)t->address, (unsigned)t->width, (unsigned)t->height, (unsigned)t->format, ct != NULL);
        if (s->tex_enable && t->height == 4 && t->width == 64) {
            /* a brightness strip: its bytes, and what we made of them */
            char a[140]; unsigned p, m = 0; TexEntry *e = NULL;
            for (p = 0; p < TEXCACHE_SLOTS; p++)
                if (s_texcache[p].valid && s_texcache[p].addr == t->address && s_texcache[p].width == 64) e = &s_texcache[p];
            for (p = 0; p < 64; p += 2) m += (unsigned)snprintf(a + m, sizeof a - m, "%02x", (unsigned)(mem_read32(t->address + p / 8 * 32 + (p & 4)) >> (24 - 8 * (p & 3)) & 255u));
            LOG_INFO(LOG_CORE, "  strip %u mode=%08x/%08x mips=%u bytes %s", i, t->mode0, t->mode1, e ? (unsigned)e->mips : 0u, a);
            for (p = 0, m = 0; e && p < 64; p += 2) m += (unsigned)snprintf(a + m, sizeof a - m, "%02x", (unsigned)(e->pixels[p] >> 24));
            LOG_INFO(LOG_CORE, "  strip %u ours %s", i, e ? a : "none");
        }
    }
    for (i = 0; i < 4u; i++)
        LOG_INFO(LOG_CORE, "  reg%u {%g %g %g %g} k%u {%g %g %g %g}", i, bp->tev_reg[i][0], bp->tev_reg[i][1], bp->tev_reg[i][2], bp->tev_reg[i][3],
                 i, bp->tev_konst[i][0], bp->tev_konst[i][1], bp->tev_konst[i][2], bp->tev_konst[i][3]);
    for (i = 0; i < bp->genmode.num_indstages && i < 4u; i++) {
        const BPTexture *t = &bp->tex[bp->ind_stage[i].map & 7u];
        const EfbCopyTarget *ct = efb_copy_find(t->address, t->width, t->height, t->format);
        LOG_INFO(LOG_CORE, "  wave %u map=%u coord=%u scale=%u,%u %08x %ux%u fmt=%u mode=%08x/%08x copy=%d fmt %u intensity %u: %08x %08x", i,
                 (unsigned)bp->ind_stage[i].map, (unsigned)bp->ind_stage[i].coord, (unsigned)bp->ind_stage[i].scale_s, (unsigned)bp->ind_stage[i].scale_t,
                 (unsigned)t->address, (unsigned)t->width, (unsigned)t->height, (unsigned)t->format, t->mode0, t->mode1, ct ? (int)(ct - efb_copy_entry(0)) : -1,
                 ct ? (unsigned)ct->copy_fmt : 0u, ct ? (unsigned)ct->intensity : 0u, mem_read32(t->address), mem_read32(t->address + t->width * t->height / 2u));
    }
    if (bp->genmode.num_indstages)
        for (i = 0; i < 3u; i++)
            LOG_INFO(LOG_CORE, "  ind%u {%d %d %d} {%d %d %d} scale=%u map=%u", i, (int)bp->ind_mtx[i].m[0][0], (int)bp->ind_mtx[i].m[0][1],
                     (int)bp->ind_mtx[i].m[0][2], (int)bp->ind_mtx[i].m[1][0], (int)bp->ind_mtx[i].m[1][1], (int)bp->ind_mtx[i].m[1][2],
                     (unsigned)bp->ind_mtx[i].scale, (unsigned)bp->ind_stage[0].map);
}

extern unsigned g_xf_mat_carry;             /* xf_program.c */
extern int xf_can_carry_mat(const GXState *g);

static ShaderEntry *shaders_for_state_impl(const GXState *g)
{
    if (g_light_report == 2) light_report(g);
    static ShaderEntry pair;
    static int pair_valid;
    static u32 s_clock;
    VpEntry *v;
    FpEntry *f;
    /* Matrix loads bump g_xf_generation on every draw. The program itself
     * changes far less often; g_prog_generation tracks only that. */
    extern u32 g_prog_generation;
    static u32 last_prog;

    if (g_shader_flush_req) {
        g_shader_flush_req = 0;
        shader_caches_clear();
        pair_valid = 0;
        LOG_INFO(LOG_CORE, "shader cache flushed by request");
    }
    /* A run of draws that share a material is one compare. Texture changes
     * do not bump the program generation, so the intensity-copy maps (which
     * do change the program) are compared too. */
    {
        extern unsigned g_tev_intensity_maps;
        static unsigned last_imaps, last_carry, last_mat;
        if (pair_valid && last_prog == g_prog_generation &&
            last_imaps == g_tev_intensity_maps && last_carry == g_tev_carry && last_mat == g_xf_mat_carry) {
            g_gx_render.program_hits++;
            return &pair;
        }
        last_prog = g_prog_generation;
        last_imaps = g_tev_intensity_maps;
        last_carry = g_tev_carry;
        last_mat = g_xf_mat_carry;
        pair_valid = 0;
    }

    s_clock++;
    v = vertex_program_for_state(g, s_clock);
    if (!v)
        return NULL;
    {   extern unsigned g_tev_proj_coords; extern unsigned xf_projected_coords(const GXState *g);
        g_tev_proj_coords = xf_projected_coords(g);
    }
    f = fragment_program_for_state(g, s_clock);
    if (!f)
        return NULL;
    g_gx_render.program_hits++;
    if (pair.vp != &v->vp) {            /* loading it copies all of it into the ring */
        const char *code = (const char *)v->vp.ucode;
        u32 k;
        for (k = 0; k < v->vp.words * 4u && k < 1024u; k += 128u) __builtin_prefetch(code + k);
    }
    pair.vp = &v->vp;
    pair.fp = &f->fp;
    pair.xinfo = &v->xinfo;
    pair_valid = 1;
    return &pair;
}

/* ------------------------------------------------------------------ */
/* Pipeline state                                                       */
/*                                                                      */
/* Everything below is state the pixel engine holds in BP registers and the RSX */
/* holds in its own. Until this existed the RSX simply kept whatever the        */
/* previous owner of the GPU had left: no blending, no alpha test, no depth     */
/* test. That is not a subtle difference. Measured over a real Mario Kart Wii   */
/* title screen, 267065 draws in 268362 ask for GX_BM_BLEND with               */
/* (SRC_ALPHA, INV_SRC_ALPHA) and 31705 ask for an alpha test -- so essentially */
/* every transparent thing on the screen was being composited as though it were */
/* opaque, and every cut-out texel was being written instead of discarded.      */
/*                                                                              */
/* The state is written per draw rather than tracked and diffed. A Wii frame is */
/* a few hundred draws and these are two-word methods; the bookkeeping to skip  */
/* the redundant ones would cost more than the words it saved, and a cache that */
/* goes stale is a class of bug this file does not need.                        */
/* ------------------------------------------------------------------ */

/* GX's compare functions are numbered exactly as OpenGL's, and GCM's constants
 * are the OpenGL enumerants. So the mapping is arithmetic rather than a table
 * -- but it is asserted rather than assumed, because a table that happens to be
 * the identity is indistinguishable from one that was never checked. */
static u32 gx_compare_to_gcm(unsigned func)
{
    static const u32 k[8] = {
        GCM_NEVER, GCM_LESS, GCM_EQUAL, GCM_LEQUAL,
        GCM_GREATER, GCM_NOTEQUAL, GCM_GEQUAL, GCM_ALWAYS
    };
    return k[func & 7u];
}

/* The source and destination factor fields are *different enumerations* that
 * share their first two and last four entries: at index 2 and 3 a source
 * factor means the destination colour and a destination factor means the
 * source colour. One table for both would be wrong for exactly the two entries
 * a menu is least likely to use, which is the worst place for it to be wrong. */
static u16 gx_src_factor_to_gcm(unsigned f)
{
    static const u16 k[8] = {
        GCM_ZERO, GCM_ONE, GCM_DST_COLOR, GCM_ONE_MINUS_DST_COLOR,
        GCM_SRC_ALPHA, GCM_ONE_MINUS_SRC_ALPHA,
        GCM_DST_ALPHA, GCM_ONE_MINUS_DST_ALPHA
    };
    return k[f & 7u];
}

static u16 gx_dst_factor_to_gcm(unsigned f)
{
    static const u16 k[8] = {
        GCM_ZERO, GCM_ONE, GCM_SRC_COLOR, GCM_ONE_MINUS_SRC_COLOR,
        GCM_SRC_ALPHA, GCM_ONE_MINUS_SRC_ALPHA,
        GCM_DST_ALPHA, GCM_ONE_MINUS_DST_ALPHA
    };
    return k[f & 7u];
}

/* For the alpha channel a colour factor and the matching alpha factor are the
 * same number, so the colour forms are folded onto the alpha forms. Dolphin
 * does the same substitution and for the same reason: it lets one blend unit
 * serve both channels. */
static unsigned src_factor_alpha(unsigned f)
{
    if (f == 2) return 6;       /* dst colour -> dst alpha      */
    if (f == 3) return 7;       /* 1-dst colour -> 1-dst alpha  */
    return f;
}

static unsigned dst_factor_alpha(unsigned f)
{
    if (f == 2) return 4;       /* src colour -> src alpha      */
    if (f == 3) return 5;       /* 1-src colour -> 1-src alpha  */
    return f;
}

/* A destination-alpha factor only means anything if the framebuffer format the
 * title selected actually has alpha. GX_PF_RGB8_Z24 has none, and reading it
 * back gives 1.0 -- so the factors degenerate rather than sampling garbage. */
static unsigned remove_dst_alpha(unsigned f)
{
    if (f == 6) return 1;       /* dst alpha   -> one   */
    if (f == 7) return 0;       /* 1-dst alpha -> zero  */
    return f;
}

/* GX's alpha test is two comparisons combined by a logic op; the RSX has one.
 * Rather than approximate, the cases that *are* one comparison are reduced to
 * it exactly and everything else is left disabled and counted -- a test that is
 * not applied shows too much, which is recoverable and visible, where a test
 * applied wrongly shows too little and looks like missing geometry.
 *
 * On the Mario Kart Wii title screen every configuration reduces: 31608 draws
 * ask for (GREATER ref) AND ALWAYS, 97 for (GREATER ref) OR NEVER, and the
 * rest are ALWAYS/ALWAYS. */
static int alpha_test_to_gcm(const BPAlphaTest *at, u32 *func, u32 *ref)
{
    unsigned c0 = at->comp0 & 7u, c1 = at->comp1 & 7u;
    unsigned r0 = at->ref0 & 0xFFu, r1 = at->ref1 & 0xFFu;
    unsigned logic = at->logic & 3u;

    /* Alpha runs from 0 to 255, so "at most 255" and "at least 0" are ALWAYS,
     * "below 0" and "above 255" NEVER. another game asks for (GEQUAL 128) AND
     * (LEQUAL 255) for everything cut out: leaves, flowers, grass. */
    if ((c0 == 3 && r0 == 255) || (c0 == 6 && r0 == 0)) c0 = 7;
    if ((c0 == 1 && r0 == 0) || (c0 == 4 && r0 == 255)) c0 = 0;
    if ((c1 == 3 && r1 == 255) || (c1 == 6 && r1 == 0)) c1 = 7;
    if ((c1 == 1 && r1 == 0) || (c1 == 4 && r1 == 255)) c1 = 0;

    /* AND: an ALWAYS operand contributes nothing, a NEVER operand decides. */
    if (logic == 0) {
        if (c0 == 7 && c1 == 7) return 0;              /* always passes  */
        if (c0 == 0 || c1 == 0) { *func = GCM_NEVER; *ref = 0; return 1; }
        if (c1 == 7) { *func = gx_compare_to_gcm(c0); *ref = r0; return 1; }
        if (c0 == 7) { *func = gx_compare_to_gcm(c1); *ref = r1; return 1; }
    }
    /* OR: a NEVER operand contributes nothing, an ALWAYS operand decides. */
    if (logic == 1) {
        if (c0 == 7 || c1 == 7) return 0;              /* always passes  */
        if (c0 == 0 && c1 == 0) { *func = GCM_NEVER; *ref = 0; return 1; }
        if (c1 == 0) { *func = gx_compare_to_gcm(c0); *ref = r0; return 1; }
        if (c0 == 0) { *func = gx_compare_to_gcm(c1); *ref = r1; return 1; }
    }
    /* Both halves identical: the logic op cannot change the answer. */
    if (c0 == c1 && r0 == r1 && logic <= 1) {
        *func = gx_compare_to_gcm(c0); *ref = r0; return 1;
    }
    g_gx_render.alpha_test_unmapped++;
    return 0;
}

/* Runtime-selectable pipeline-state groups. Writing GX render state to the
 * RSX is correct in principle -- 99.5% of title-screen draws ask for alpha
 * blending -- but it regressed the console (blurred image, scan lines, half
 * the frame rate), and the console is the only oracle. Rather than spend the
 * user's launches on guesses, each group is switchable from the pad at run
 * time: mask 0 reproduces the previously-good build exactly, and stepping up
 * adds one group at a time so a single session names the offender.
 *   bit0 blend   bit1 alpha test   bit2 depth   bit3 masks/cull/logic
 *   bit4 viewport   bit5 scissor   bit6 EFB copy to texture   bit7 copy clear
 *
 * The four render-to-texture groups are on by default, because the first two
 * are the identity for every full-screen draw (174,186 of the 174,282 draws in
 * a complete Mario Kart Wii boot -- see the viewport section) and the last two
 * only act on copies this backend previously ignored altogether. If hardware
 * disagrees, the pad steps them off one at a time exactly as it did for the
 * depth test. */
/* Hardware verdict: blending is REQUIRED (mask 0 draws opaque white blocks
 * over the title screen; mask 1 renders the "Press the A Button" text
 * correctly), and DEPTH TESTING is what produced the scan lines and blurred
 * image -- every mask including bit2 broke the picture, every mask without it
 * was clean. Default to blend + alpha test; depth stays off until the depth
 * buffer is set up and cleared properly.
 *
 * UPDATE: both depth defects are now fixed -- the window mapping was putting
 * the NEAR plane at the maximum depth value (so GX_LEQUAL kept the FARTHEST
 * fragment of every pixel), and the per-frame Z clear was silently gated off
 * by the depth write mask left behind by the previous frame's blended UI
 * draws. Depth is therefore ON by default now; it is required for any 3D
 * scene, and L2 still steps the groups back if hardware disagrees. */
/* The mask itself is defined in gx_features.c, so the shader generators can
 * read it without linking any of the RSX. */

/* Everything apply_pipeline_state emits is a pure function of these raw BP
 * registers plus the debug toggles. At the race's ~11k draws/frame the
 * pipeline state barely changes between consecutive draws, so re-emitting the
 * full blend/depth/cull/alpha block per draw was pure command-buffer and CPU
 * overhead. The key is compared per draw; the block is emitted only when it
 * actually changed. Anything that pokes the RSX state OUTSIDE this function
 * (the copy-clear path, session restarts) must call
 * pipeline_state_cache_invalidate(). */
static u32 s_pipe_key[8];
static int s_pipe_key_valid;
void pipeline_state_cache_invalidate(void) { s_pipe_key_valid = 0; }

/* GXSetDstAlpha: the EFB keeps a constant alpha instead of the fragment's. The
 * shader cannot simply output the constant, because the alpha test and source-
 * alpha blending still need the real one, so the blender writes it: alpha
 * factors ZERO/ZERO store 0 exactly, and ONE/ZERO store what the program output
 * when it is the one carrying the constant (tev_writes_const_alpha). Colour
 * blending is left as the draw asked (pass-through when it does not blend).
 * Mario Kart Wii's karts set alpha 0 this way; storing their own alpha instead
 * left a value the later shadow pass blends by, and it painted them dark. */
static void apply_const_dst_alpha(gcmContextData *c, const BPState *bp, int has_dst_alpha,
                                  u32 color_src, u32 color_dst)
{
    unsigned k;
    if (!has_dst_alpha || !bp->blend.alpha_update || bp->blend.subtract || bp->blend.logic_enable)
        return;
    if (tev_writes_const_alpha(bp, &k)) {
        rsxSetBlendEnable(c, GCM_TRUE);
        rsxSetBlendFunc(c, color_src, color_dst, GCM_ONE, GCM_ZERO);
        rsxSetBlendEquation(c, GCM_FUNC_ADD, GCM_FUNC_ADD);
    } else if (tev_const_dst_alpha(bp, &k) && k == 0u) {
        rsxSetBlendEnable(c, GCM_TRUE);
        rsxSetBlendFunc(c, color_src, color_dst, GCM_ZERO, GCM_ZERO);
        rsxSetBlendEquation(c, GCM_FUNC_ADD, GCM_FUNC_ADD);
    }
}

static void apply_pipeline_state(gcmContextData *c, const BPState *bp)
{
    if (g_gx_state_mask == 0) return;   /* known-good baseline */
    {
        extern int g_tev_show_alpha; extern int g_tev_show_red;
        u32 key[8];
        key[0] = bp->raw[0x40]; key[1] = bp->raw[0x41];
        key[2] = bp->raw[0x42]; key[3] = bp->raw[BP_ZCOMPARE];
        key[4] = bp->raw[0xF3];              /* alpha test func/refs */
        key[5] = bp->raw[0x00];              /* genmode: cull mode   */
        key[6] = g_gx_state_mask ^ (g_pixel_report == 3 ? 0x80000000u : 0);
        key[7] = ((u32)(g_tev_show_alpha & 1) << 1) | (u32)(g_tev_show_red & 1);
        if (s_pipe_key_valid && memcmp(key, s_pipe_key, sizeof key) == 0)
            return;
        memcpy(s_pipe_key, key, sizeof key);
        s_pipe_key_valid = 1;
    }
    /* GX_PF_RGBA6_Z24 is the only pixel format with a destination alpha
     * channel; the field is BP 0x43 bits 0-2. */
    int has_dst_alpha = ((bp->raw[BP_ZCOMPARE] & 7u) == 1u);
    u32 afunc, aref;

    /* --- blending -------------------------------------------------- */
    {   /* Alpha-view debugging writes the fragment alpha as colour; blending
         * must be off or the view is composited into uselessness. */
        extern int g_tev_show_alpha;
        if (g_tev_show_alpha) {
            rsxSetBlendEnable(c, GCM_FALSE);
            rsxSetLogicOpEnable(c, GCM_FALSE);
            goto after_blend;
        }
    }
    if (bp->blend.blend_enable) {
        unsigned s = bp->blend.src_factor, d = bp->blend.dst_factor;
        /* When constant destination alpha (BP_DSTALPHA, 0x42 bit 8) is active
         * with alpha = 0xFF AND the guest has not rendered a per-pixel alpha
         * mask into the EFB (e.g. a full-screen fade quad with src=DSTALPHA
         * and dst=INVDSTALPHA while constant dstalpha=0xFF), only override when
         * there is no dedicated EFB surface. With g_rsx.efb enabled, EFB copy
         * clears reset EFB alpha to 0x00 and alpha_update=1 draws write the
         * exact per-pixel alpha mask into the EFB surface. */
        if (!g_rsx.efb && has_dst_alpha &&
            (s == 6u || d == 7u || s == 7u || d == 6u)) {
            if (s == 6u) s = 0u;      /* DSTALPHA -> ZERO */
            else if (s == 7u) s = 1u; /* INVDSTALPHA -> ONE */
            if (d == 6u) d = 0u;      /* DSTALPHA -> ZERO */
            else if (d == 7u) d = 1u; /* INVDSTALPHA -> ONE */
        }
        if (bp->blend.subtract) {
            /* GX's subtract mode ignores the factor fields entirely and
             * computes dst - src. Feeding the factors through anyway would
             * scale a subtraction that the hardware does not scale. */
            if (!(g_gx_state_mask & 1)) return;
            rsxSetBlendEnable(c, GCM_TRUE);
            rsxSetBlendFunc(c, GCM_ONE, GCM_ONE, GCM_ONE, GCM_ONE);
            rsxSetBlendEquation(c, GCM_FUNC_REVERSE_SUBTRACT,
                                GCM_FUNC_REVERSE_SUBTRACT);
        } else {
            if (!has_dst_alpha) {
                s = remove_dst_alpha(s);
                d = remove_dst_alpha(d);
            }
            rsxSetBlendEnable(c, GCM_TRUE);
            rsxSetBlendFunc(c, gx_src_factor_to_gcm(s), gx_dst_factor_to_gcm(d),
                            gx_src_factor_to_gcm(src_factor_alpha(s)),
                            gx_dst_factor_to_gcm(dst_factor_alpha(d)));
            rsxSetBlendEquation(c, GCM_FUNC_ADD, GCM_FUNC_ADD);
        }
        rsxSetLogicOpEnable(c, GCM_FALSE);
        apply_const_dst_alpha(c, bp, has_dst_alpha, gx_src_factor_to_gcm(s), gx_dst_factor_to_gcm(d));
    } else if (bp->blend.logic_enable) {
        /* On GX the logic op replaces blending rather than following it, so
         * the two are never both live. GX numbers its sixteen operations the
         * way OpenGL does, and GCM takes the OpenGL enumerants. */
        rsxSetBlendEnable(c, GCM_FALSE);
        rsxSetLogicOp(c, 0x1500u + (bp->blend.logic_op & 15u));
        rsxSetLogicOpEnable(c, GCM_TRUE);
    } else {
        rsxSetBlendEnable(c, GCM_FALSE);
        rsxSetLogicOpEnable(c, GCM_FALSE);
        apply_const_dst_alpha(c, bp, has_dst_alpha, GCM_ONE, GCM_ZERO);
    }

after_blend:
    /* --- alpha test ------------------------------------------------ */
    if (alpha_test_to_gcm(&bp->alpha_test, &afunc, &aref)) {
        rsxSetAlphaFunc(c, afunc, aref);
        if (g_gx_state_mask & 2) rsxSetAlphaTestEnable(c, GCM_TRUE);
    } else {
        if (g_gx_state_mask & 2) rsxSetAlphaTestEnable(c, GCM_FALSE);
    }

    /* --- depth ----------------------------------------------------- */
    /* The bit has to mean off, not "leave the last draw's test in place".
     * Skipping the write left a live LEQUAL test under a mask that claimed
     * depth was disabled, so the race-world bisect never actually ran. */
    if (g_gx_state_mask & 4) {
        rsxSetDepthFunc(c, g_pixel_report == 3 ? GCM_ALWAYS : gx_compare_to_gcm(bp->zmode.func));
        rsxSetDepthTestEnable(c, bp->zmode.enable ? GCM_TRUE : GCM_FALSE);
        rsxSetDepthWriteEnable(c, bp->zmode.update_enable ? GCM_TRUE : GCM_FALSE);
    } else {
        rsxSetDepthTestEnable(c, GCM_FALSE);
        rsxSetZCullEnable(c, GCM_FALSE, GCM_FALSE);
    }
    /* Counted, not prevented. The depth function is the guest's and cannot be
     * overridden without rendering the wrong picture; what a count buys is the
     * ability to tell "Zcull is configured and rejecting nothing" apart from
     * "Zcull is configured and there is nothing to reject". GX compare codes:
     * 4 GREATER, 5 NOTEQUAL, 6 GEQUAL, 7 ALWAYS -- all on the far side of a
     * LESS-direction Zcull, which permits only NEVER, LESS, EQUAL and LEQUAL
     * (codes 0..3). A draw with the depth TEST off and depth writes on counts
     * too: the hardware then writes depth unconditionally, which is ALWAYS by
     * another name. */
    if (bp->zmode.update_enable &&
        (!bp->zmode.enable || (bp->zmode.func & 7u) >= 4u))
        g_gx_render.zcull_invalidating++;

    /* --- write masks ----------------------------------------------- */
    {
        u32 mask = 0;
        if (bp->blend.color_update)
            mask |= GCM_COLOR_MASK_R | GCM_COLOR_MASK_G | GCM_COLOR_MASK_B;
        if (bp->blend.alpha_update && has_dst_alpha)
            mask |= GCM_COLOR_MASK_A;
        if (g_gx_state_mask & 8) rsxSetColorMask(c, mask);
    }

    /* --- culling ---------------------------------------------------- */
    /* GX's rule is known exactly. Dolphin's software clipper calls a triangle
     * front-facing when the signed area of its clip-space projection is
     * positive, and this backend's clip-to-window mapping is bit-for-bit GX's
     * (both put y_ndc = +1 at the top of the viewport), so a triangle that is
     * front-facing on the Wii is front-facing here in exactly the same sense.
     *
     * What is *not* known off the console is which of GCM's two winding names
     * describes that sense once the viewport's negative y scale has reversed
     * the orientation: NV4x states its rule against its own raster space and
     * nothing here says which handedness that is. So both answers are
     * reachable -- GX_STATE_CULL alone, and GX_STATE_CULL|GX_STATE_CULL_FLIP
     * -- and one console launch settles it. Getting it backwards shows the
     * inside of every kart, which is obvious and recoverable; it is not a
     * black screen, because GX_CULL_ALL is handled in the draw path and never
     * reaches the rasteriser.
     *
     * And the title screen is a stronger test than a race would be, which is
     * the reason this group is off by default rather than on: 173,061 of the
     * 174,282 draws in a complete boot ask for GX_CULL_BACK and only 1,221 ask
     * for nothing, so the winding is not a subtlety that shows up later -- it
     * decides whether the screen the console already renders survives. */
    if (g_gx_state_mask & GX_STATE_CULL) {
        /* Settled from the RSX Users Manual rather than by experiment. The
         * hardware screen space has its ORIGIN AT THE UPPER LEFT with +y
         * DOWNWARD (3.2.1), and the facing test is applied AFTER the viewport
         * transform (3.3.1-3.3.2); the manual notes explicitly that a
         * lower-left-origin API must negate scale.y and that doing so INVERTS
         * front and back faces. Our NDC has y = +1 at the top and rsx_video.c
         * negates scale.y, so a triangle the guest treats as front-facing
         * arrives counter-clockwise in raster space: CCW is the correct
         * default, and CULL_FLIP now selects the disproved answer. */
        unsigned front = (g_gx_state_mask & GX_STATE_CULL_FLIP)
                       ? GCM_FRONTFACE_CW : GCM_FRONTFACE_CCW;
        switch (bp->genmode.cull) {
        case BP_CULL_BACK:
            rsxSetFrontFace(c, front);
            rsxSetCullFace(c, GCM_CULL_BACK);
            rsxSetCullFaceEnable(c, GCM_TRUE);
            break;
        case BP_CULL_FRONT:
            rsxSetFrontFace(c, front);
            rsxSetCullFace(c, GCM_CULL_FRONT);
            rsxSetCullFaceEnable(c, GCM_TRUE);
            break;
        case BP_CULL_ALL:       /* the draw path already dropped it */
        case BP_CULL_NONE:
        default:
            rsxSetCullFaceEnable(c, GCM_FALSE);
            break;
        }
    } else {
        if (bp->genmode.cull != BP_CULL_NONE)
            g_gx_render.cull_unmapped++;
        /* The bit has to mean off. Gating this on MASKS left the previous
         * draw's back-face test in place, so a "cull off" mask never was. */
        rsxSetCullFaceEnable(c, GCM_FALSE);
    }

    /* --- what is still missing ------------------------------------- */
    /* Indirect texturing is generated into the fragment program now, so this
     * only counts what the feature mask is *refusing* to generate. */
    if (bp->genmode.num_indstages && !(g_gx_state_mask & GX_STATE_INDIRECT))
        g_gx_render.indirect_unmapped++;
    if (bp->genmode.num_texgens > RENDER_VERTEX_TEXCOORDS)
        g_gx_render.texcoords_unmapped++;
    if (bp->fog.fsel && bp->fog.range_enable)
        g_gx_render.fog_range_unmapped++;
}

/* GX stores six projection parameters, not a matrix: the hardware expands them
 * on the fly, and the two cases put the same six numbers in different places.
 * Row-major, because the generated vertex program transforms with one DP4 per
 * row. Getting the perspective w-row wrong (it is -1, not 1) yields geometry
 * that is present, correctly shaped, and never visible -- so it is written out
 * explicitly rather than left to a memset. */
static void gx_projection_matrix(const XFState *xf, f32 m[16])
{
    const float *r = xf->projection;
    unsigned i;
    for (i = 0; i < 16; i++) m[i] = 0.0f;

    if (xf->projection_orthographic) {
        m[0]  = r[0];  m[3]  = r[1];
        m[5]  = r[2];  m[7]  = r[3];
        m[10] = r[4];  m[11] = r[5];
        m[15] = 1.0f;
    } else {
        m[0]  = r[0];  m[2]  = r[1];
        m[5]  = r[2];  m[6]  = r[3];
        m[10] = r[4];  m[11] = r[5];
        m[14] = -1.0f;
    }

    /* Depth, and the direction of it.
     *
     * Gekko's clip space puts z in [-w, 0]: the near plane is 0 and the far
     * plane is -w. Every GPU since maps [0, w] (or [-w, w]) instead, so the
     * projection above hands the rasteriser a depth that runs *backwards* --
     * near geometry ends up with the larger depth value. That is invisible
     * while nothing tests depth, which is exactly how it survived: the frame
     * looks right and the buffer is upside down. Turn GX_LEQUAL on top of it
     * and the pipeline keeps the furthest fragment of every pixel, which is
     * the whole frame drawn back to front.
     *
     * The fix is one negation, folded into the matrix rather than the viewport
     * so it is independent of which normalised-device convention the RSX is
     * configured for -- either way the result is monotonic in Gekko's depth and
     * inside the buffer's range. The transform is Dolphin's:
     *
     *     z' = w * (1 - farZ/2^24) - z * (zRange/2^24)
     *
     * with the viewport's own depth range folded in. GX_SetViewport's defaults
     * give zRange = farZ = 2^24 - 1, which reduces to a plain z' = -z. */
    {
        /* Direct GX semantics, measured on hardware rather than derived:
         *
         *   screenZ/2^24 = vo2/2^24 + (vs2/2^24) * z_clip,  z_clip in [-1,0]
         *
         * (smaller screenZ = nearer; GX clears to far and compares LEQUAL).
         * The previous fold used far_n = 1 - vo2/2^24 with a negated range --
         * for the title screen's viewport (vs2=0.1*2^24, vo2=0.11*2^24) that
         * REVERSED near and far, the frame-composite quads landed in front of
         * the scene, and every later draw failed the depth test: the whole
         * screen showed the previous frame's blurred copy. Depth off produced
         * a pixel-perfect title screen, which is what pinned it here.
         *
         * The RSX rasterises ndc z through its own 0.5/0.5 window transform,
         * so the matrix must hand it ndc = 2*screen - 1.
         *
         * apply_view_state installs that 0.5/0.5 window on every draw that
         * has a viewport, replacing the inverted scale the frame setup wrote.
         * The same affine map therefore serves both projections:
         *   z' = (2*far - 1)*w + 2*range*z
         * On a perspective w row of (0, 0, -1, 0) this is still an affine
         * function of the original ndc (z_clip in [-1, 0] lands in [-1, 1]),
         * not a 1/z that runs off the clip volume. The previous perspective
         * branch targeted the inverted frame window, so a Luigi Circuit
         * vertex at ndc ≈ 0 was depth-tested at the wrong end of the buffer. */
        {
            const float k_max = 16777215.0f;
            float range2 = xf->viewport_scale[2] / k_max;
            float far2   = xf->viewport_offset[2] / k_max;
            unsigned c;
            /* GX's far offset is often exactly 2^24, which is one ulp over
             * k_max. Replacing both coefficients with 1 in that case pinned
             * near geometry to ndc z = 1, the clip boundary. Clamp far and
             * keep the real range. */
            if (!(range2 > 0.0009765625f && range2 <= 1.0f))
                range2 = 1.0f;
            if (far2 < 0.0f) far2 = 0.0f;
            if (far2 > 1.0f) far2 = 1.0f;
            for (c = 0; c < 4; c++)
                m[8 + c] = (2.0f * far2 - 1.0f) * m[12 + c]
                         + 2.0f * range2 * m[8 + c];
        }
    }
}

/* ------------------------------------------------------------------ */
/* The XF mirror (xf_program.h)                                         */
/*                                                                      */
/* XF matrix memory lives in vertex constants and is uploaded when the title    */
/* writes it; a draw only supplies its indices. Off by default until it has     */
/* been compared on hardware: devlink "xfm 1" or dolphin-xfm.txt turns it on.   */
/* ------------------------------------------------------------------ */

/* Upload the runs of set bits in `dirty` (rows of `words_per_row` words from
 * XF address `xf_base`) to constants starting at `cbase`. */
static void xfm_upload_runs(const XFState *xf, u64 dirty, unsigned rows,
                            u32 xf_base, unsigned cbase)
{
    unsigned a = 0;
    while (a < rows) {
        unsigned b;
        if (!((dirty >> a) & 1u)) { a++; continue; }
        b = a;
        while (b < rows && ((dirty >> b) & 1u)) b++;
        rsx_vp_constants(cbase + a, b - a, (const f32 *)&xf->mem[xf_base + a * 4u]);
        a = b;
    }
}

static void xfm_flush_rows(GXState *g)
{
    XFState *xf = &g->xf;
    if (xf->mirror_dirty_pos) {
        xfm_upload_runs(xf, xf->mirror_dirty_pos, 64, 0x000u, XFM_POS);
        xf->mirror_dirty_pos = 0;
    }
    if (xf->mirror_dirty_post) {
        xfm_upload_runs(xf, xf->mirror_dirty_post, 64, 0x500u, XFM_POST);
        xf->mirror_dirty_post = 0;
    }
    if (xf->mirror_dirty_nrm) {
        /* Normal memory is rows of THREE words; each becomes a constant row
         * with w = 0, so a DP4 against a homogeneous normal ignores w. */
        u32 d = xf->mirror_dirty_nrm;
        unsigned a = 0;
        while (a < 32) {
            f32 buf[32 * 4];
            unsigned b, r;
            if (!((d >> a) & 1u)) { a++; continue; }
            b = a;
            while (b < 32 && ((d >> b) & 1u)) b++;
            for (r = a; r < b; r++) {
                const u32 *src = &xf->mem[0x400u + r * 3u];
                union { u32 u; f32 f; } cv;
                cv.u = src[0]; buf[(r - a) * 4 + 0] = cv.f;
                cv.u = src[1]; buf[(r - a) * 4 + 1] = cv.f;
                cv.u = src[2]; buf[(r - a) * 4 + 2] = cv.f;
                buf[(r - a) * 4 + 3] = 0.0f;
            }
            rsx_vp_constants(XFM_NRM + a, b - a, buf);
            a = b;
        }
        xf->mirror_dirty_nrm = 0;
    }
}

/* Everything a mirror-addressed program reads that is not shared with the
 * fixed layout: the dirty matrix rows, identity rows, the projection and the
 * draw's row offsets. The constant shadow makes the unchanged ones free. */
static void xfm_upload_draw(const GXState *gc, u32 posmtx_idx,
                            const u32 *texmtx_idx, unsigned texgens,
                            u32 data_addr)
{
    GXState *g = (GXState *)gc;     /* the dirty bits are renderer bookkeeping */
    static const f32 k_ident[16] = { 1, 0, 0, 0,  0, 1, 0, 0,
                                     0, 0, 1, 0,  0, 0, 0, 1 };
    f32 P[16], I[12];
    unsigned n;

    xfm_flush_rows(g);
    rsx_vp_constants(XFM_IDENT, 4, k_ident);
    gx_projection_matrix(&g->xf, P);
    rsx_vp_constants(XFM_PROJ, 4, P);

    if (posmtx_idx == 0xFFu) {
        /* Pre-transformed (per-vertex matrix) draw: positions and normals
         * are already in view space. */
        I[0] = (f32)XFM_IDENT_POS;
        I[1] = (f32)XFM_IDENT_NRM;
    } else {
        I[0] = (f32)posmtx_idx;
        I[1] = (f32)(posmtx_idx & 31u);
    }
    for (n = 0; n < GX_NUM_TEXCOORD; n++) {
        u32 t = texmtx_idx[n];
        /* Same rule as the fixed path: a pre-transformed draw whose texgen
         * reads the position or normal through the matrix that already
         * transformed them must not apply it twice. */
        if (posmtx_idx == 0xFFu && n < texgens) {
            unsigned srcrow = (g->xf.mem[0x1040 + n] >> 7) & 0x1Fu;
            if ((srcrow == 0 || srcrow == 1) &&
                t == (mem_read8(data_addr) & 0x3Fu))
                t = XFM_IDENT_POS;
        }
        I[2 + n] = (f32)t;
    }
    I[10] = 0.0f; I[11] = 0.0f;
    rsx_vp_constants(XFM_IDX, 3, I);
}

/* Switch the mirror on or off at run time. Programs are keyed on the mode,
 * so the shader lookup has to start over. */
void gx_render_set_xf_mirror(int on)
{
    extern int g_shader_flush_req;
    extern u32 g_prog_generation;
    g_xf_mirror = on ? 1 : 0;
    g_prog_generation++;
    g_shader_flush_req = 1;
}

/* ------------------------------------------------------------------ */
/* Draw                                                                 */
/* ------------------------------------------------------------------ */

static u32 rsx_primitive(GXPrimitive p)
{
    switch (p) {
    case GX_POINTS:         return GCM_TYPE_POINTS;
    case GX_LINES:          return GCM_TYPE_LINES;
    case GX_LINE_STRIP:     return GCM_TYPE_LINE_STRIP;
    case GX_TRIANGLES:      return GCM_TYPE_TRIANGLES;
    case GX_TRIANGLE_STRIP: return GCM_TYPE_TRIANGLE_STRIP;
    case GX_TRIANGLE_FAN:   return GCM_TYPE_TRIANGLE_FAN;
    /* The Wii's quads have no RSX equivalent, but a quad list is exactly a
     * triangle fan per four vertices; RSX QUADS does the same decomposition. */
    case GX_QUADS:
    case GX_QUADS_2:        return GCM_TYPE_QUADS;
    default:                return GCM_TYPE_TRIANGLES;
    }
}

u64 g_ppu_draws, g_ppu_verts;       /* what the SPUs did not take */
/* Which formats those have, most points first: for the log, and begun again with each line */
static struct { u32 lo, hi, a, draws, verts; } s_left[12];
static void left_note(const GXCPRegs *cp, unsigned vat, u32 n)
{
    unsigned i, least = 0;
    for (i = 0; i < 12u; i++) {
        if (s_left[i].draws && s_left[i].lo == cp->vcd_lo && s_left[i].hi == cp->vcd_hi && s_left[i].a == cp->vat_a[vat]) break;
        if (s_left[i].verts < s_left[least].verts) least = i;
    }
    if (i == 12u) { i = least; s_left[i].lo = cp->vcd_lo; s_left[i].hi = cp->vcd_hi; s_left[i].a = cp->vat_a[vat]; s_left[i].draws = s_left[i].verts = 0; }
    s_left[i].draws++; s_left[i].verts += n;
}
void gx_render_left(char *to, unsigned size)
{
    unsigned k, i, at = 0; to[0] = 0;
    for (k = 0; k < 4u; k++) {
        unsigned best = 0;
        for (i = 1; i < 12u; i++) if (s_left[i].verts > s_left[best].verts) best = i;
        if (!s_left[best].verts || at + 80u > size) break;
        at += (unsigned)snprintf(to + at, size - at, " %08x/%08x/%08x: %u with %u;", (unsigned)s_left[best].lo, (unsigned)s_left[best].hi, (unsigned)s_left[best].a, (unsigned)s_left[best].draws, (unsigned)s_left[best].verts);
        s_left[best].verts = 0;
    }
    memset(s_left, 0, sizeof s_left);
}
/* Decode one primitive's vertices on the PPU into `out`. When the first
 * vertex carries matrix indices they replace *posmtx_idx and texmtx_idx, the
 * way the per-draw constant upload expects. 0 on success; -1 when the draw
 * must be dropped (stride disagreement, no position). */
static int ppu_decode_vertices(const GXState *g, unsigned vat, u32 addr,
                               u16 vertex_count, u32 vertex_size,
                               RenderVertex *out, u32 *posmtx_idx,
                               u32 *texmtx_idx)
{
    unsigned i, t;

    g_ppu_draws++; g_ppu_verts += vertex_count; left_note(&g->parser.cp, vat, vertex_count);
    for (i = 0; i < vertex_count; i++) {
        VtxAttributes a;
        u32 consumed = vtx_decode(&g->parser.cp, vat, addr, &a);

        /* The decoder and gx_vertex_size compute the stride independently. If
         * they disagree the stream is being walked wrongly, and continuing
         * would render garbage from misaligned data -- better to stop the draw
         * than to draw nonsense. */
        if (consumed != vertex_size) {
            LOG_WARN(LOG_VIDEO,
                     "gx_render: vertex stride %u != expected %u; draw dropped",
                     (unsigned)consumed, (unsigned)vertex_size);
            return -1;
        }
        addr += consumed;

        if (a.position_count == 0) {
            g_gx_render.skipped_no_pos++;
            return -1;
        }

        /* Per-vertex matrix selection: when VCD_POS_MAT_IDX is present,
         * pre-transform position and normal by this vertex's own bone matrix
         * into view space, and set M = Identity (posmtx_idx = 0xFF sentinel)
         * in the constant upload below so multi-bone strips never stretch. */
        if (i == 0 && a.has_pos_matrix_index) {
            unsigned k;
            *posmtx_idx = 0xFFu;
            for (k = 0; k < GX_NUM_TEXCOORD; k++)
                texmtx_idx[k] = a.tex_matrix_index[k] & 0x3Fu;
        }

        {
            f32 px = a.position[0];
            f32 py = a.position[1];
            f32 pz = (a.position_count >= 3) ? a.position[2] : 0.0f;
            f32 nx = (a.normal_count >= 3) ? a.normal[0] : 0.0f;
            f32 ny = (a.normal_count >= 3) ? a.normal[1] : 0.0f;
            f32 nz = (a.normal_count >= 3) ? a.normal[2] : 1.0f;

            if (a.has_pos_matrix_index) {
                u32 v_pidx = a.pos_matrix_index & 0x3Fu;
                const u32 *mraw = &g->xf.mem[v_pidx * 4u];
                const u32 *nraw = &g->xf.mem[0x0400u + 3u * (v_pidx & 31u)];
                union { u32 u; f32 f; } c0, c1, c2, c3;
                f32 ox, oy, oz;
                c0.u = mraw[0]; c1.u = mraw[1]; c2.u = mraw[2]; c3.u = mraw[3];
                ox = c0.f * px + c1.f * py + c2.f * pz + c3.f;
                c0.u = mraw[4]; c1.u = mraw[5]; c2.u = mraw[6]; c3.u = mraw[7];
                oy = c0.f * px + c1.f * py + c2.f * pz + c3.f;
                c0.u = mraw[8]; c1.u = mraw[9]; c2.u = mraw[10]; c3.u = mraw[11];
                oz = c0.f * px + c1.f * py + c2.f * pz + c3.f;
                px = ox; py = oy; pz = oz;

                if (a.normal_count >= 3) {
                    c0.u = nraw[0]; c1.u = nraw[1]; c2.u = nraw[2];
                    ox = c0.f * nx + c1.f * ny + c2.f * nz;
                    c0.u = nraw[3]; c1.u = nraw[4]; c2.u = nraw[5];
                    oy = c0.f * nx + c1.f * ny + c2.f * nz;
                    c0.u = nraw[6]; c1.u = nraw[7]; c2.u = nraw[8];
                    oz = c0.f * nx + c1.f * ny + c2.f * nz;
                    nx = ox; ny = oy; nz = oz;
                }
            }

            out[i].pos[0] = px;
            out[i].pos[1] = py;
            out[i].pos[2] = pz;
            out[i].nrm[0] = nx;
            out[i].nrm[1] = ny;
            out[i].nrm[2] = nz;
        }

        out[i].pad = 0;
        if (a.color_present[0]) {
            unsigned ch;
            for (ch = 0; ch < 4; ch++) {
                f32 v = a.color[0][ch] * 255.0f + 0.5f;
                out[i].col[ch] = (u8)(v <= 0.0f ? 0 : v >= 255.0f ? 255 : (int)v);
            }
        } else {
            out[i].col[0] = out[i].col[1] = out[i].col[2] = out[i].col[3] = 255;
        }

        for (t = 0; t < RENDER_VERTEX_TEXCOORDS; t++) {
            if (a.texcoord_count[t] >= 1) {
                out[i].tex[t][0] = a.texcoord[t][0];
                out[i].tex[t][1] = (a.texcoord_count[t] >= 2)
                                 ? a.texcoord[t][1] : 0.0f;
            } else {
                out[i].tex[t][0] = out[i].tex[t][1] = 0.0f;
            }
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Draw batching                                                        */
/*                                                                      */
/* A Mario Kart race frame is ~11,000 GX primitives, 97% of them        */
/* triangle strips of four to nine vertices, and ~95% follow a          */
/* primitive with exactly the same state: a display list sets a         */
/* material and then walks many short strips. Each one used to be its   */
/* own RSX draw and paid the whole per-draw path -- shader lookup,      */
/* state, texture binds, constants, a draw method -- 11,000 times a     */
/* frame. This does what Dolphin's vertex manager does: while nothing a */
/* draw depends on has been written (BP, XF and CP generations          */
/* unchanged, same VAT), the next primitive's vertices are decoded      */
/* behind the last ones and its triangles appended as indices. The draw */
/* is issued once, when the state moves or something else needs the     */
/* GPU (an EFB copy, a frame edge: g_rsx_batch_flush).                  */
/*                                                                      */
/* A primitive left alone is still issued as the plain array draw it    */
/* always was; only a batch of two or more becomes an indexed triangle  */
/* list, with the indices inline in the command ring.                   */
/* ------------------------------------------------------------------ */
#define BATCH_MAX_IDX 6144u     /* inline indices per batch: 12 KiB of ring */

int g_batch_enable = 1;
u64 g_batch_draws, g_batch_joined;

static struct {
    int open;
    int spu;                    /* vertices in the SPU arena (main memory)  */
    int mat; u32 mat_gen;       /* the channel's colour goes with the corners (g_xf_mat_carry) */
    int small;                  /* and put in their place here (small_put)  */
    int carry;                  /* with colour register c0 in the corners   */
    u32 xf_rest, bp_rest;       /* XF but for the matrices that place it, BP but for c0 */
    GXPrimitive prim;           /* the first primitive, while it is alone   */
    u16 first_n;                /* its vertex count                         */
    u32 nidx;                   /* indices so far; 0 = still one plain draw */
    u32 bp_gen, xf_gen, cp_gen, epoch;
    unsigned vat;
    u32 base_off;               /* SPU: io offset of batch vertex 0         */
    u32 base_vertex;            /* PPU: arena index of batch vertex 0       */
    u8  mkey[9];                /* the first vertex's matrix-index bytes    */
    u8  mkey_n;
} s_batch;
static u16 s_bidx[BATCH_MAX_IDX];

/* A run of primitives being issued as one draw (on_draw_run): its SPU job is
 * already submitted, and on_draw only sets state and issues the triangle list
 * the SPU is writing. */
static struct {
    int active;
    u32 io_off;                 /* the run's vertices                       */
    u32 idx_off;                /* its triangle list                        */
    u32 nidx;
} s_run;
u64 g_run_draws, g_run_prims, g_run_splits, g_run_fallbacks, g_run_calls, g_run_singly;
u64 g_split_skinned, g_split_tm_pn30, g_split_tm_eq;
u32 g_split_last_pn, g_split_last_tm;

/* The matrix-index bytes that lead the first vertex (PNMTXIDX, TEX0..7MTXIDX,
 * one byte each in that order). The per-draw constants are chosen from them,
 * so two primitives can share a draw only if they agree. */
static unsigned batch_mkey(const GXState *g, u32 data_addr, u8 *k)
{
    u32 bits = g->parser.cp.vcd_lo & 0x1FFu;
    unsigned n = 0;
    for (; bits; bits &= bits - 1u, n++)
        k[n] = mem_read8(data_addr + n);
    return n;
}

static int batch_joinable(GXPrimitive p)
{
    return p == GX_TRIANGLES || p == GX_TRIANGLE_STRIP ||
           p == GX_TRIANGLE_FAN || p == GX_QUADS || p == GX_QUADS_2;
}

/* Indices a primitive of n vertices becomes as a triangle list. */
static u32 batch_index_count(GXPrimitive p, u32 n)
{
    switch (p) {
    case GX_TRIANGLES:      return n / 3u * 3u;
    case GX_TRIANGLE_STRIP:
    case GX_TRIANGLE_FAN:   return n >= 3u ? (n - 2u) * 3u : 0u;
    case GX_QUADS:
    case GX_QUADS_2:        return n / 4u * 6u;
    default:                return 0u;
    }
}

static u16 *batch_indices(GXPrimitive p, u32 first, u32 n, u16 *o)
{
    u32 k;
    switch (p) {
    case GX_TRIANGLES:
        for (k = 0; k + 2u < n; k += 3u, o += 3) {
            o[0] = (u16)(first + k); o[1] = (u16)(first + k + 1u);
            o[2] = (u16)(first + k + 2u);
        }
        break;
    case GX_TRIANGLE_STRIP:
        /* Odd triangles swap their first two vertices, as the strip itself
         * alternates, so every triangle keeps the strip's winding. */
        for (k = 0; k + 2u < n; k++, o += 3) {
            o[0] = (u16)(first + k + (k & 1u));
            o[1] = (u16)(first + k + 1u - (k & 1u));
            o[2] = (u16)(first + k + 2u);
        }
        break;
    case GX_TRIANGLE_FAN:
        for (k = 1; k + 1u < n; k++, o += 3) {
            o[0] = (u16)first; o[1] = (u16)(first + k);
            o[2] = (u16)(first + k + 1u);
        }
        break;
    case GX_QUADS:
    case GX_QUADS_2:
        for (k = 0; k + 3u < n; k += 4u, o += 6) {
            o[0] = (u16)(first + k);      o[1] = (u16)(first + k + 1u);
            o[2] = (u16)(first + k + 2u); o[3] = (u16)(first + k);
            o[4] = (u16)(first + k + 2u); o[5] = (u16)(first + k + 3u);
        }
        break;
    default:
        break;
    }
    return o;
}

static u32 rsx_primitive(GXPrimitive p);
#define GAME_MEMORY_END 0x94000000u                 /* behind it lies the ring the game writes its commands to */
#ifdef __PS3__
static int kept_single(const GXState *g, unsigned vat, u32 data_addr, u32 n, u32 vsize, u32 *io_off);
#endif

/* ---- Small shapes, each in a place of its own ----------------------------
 *
 * Sparkles, dust and the panes of a menu are four corners each
 * behind a position matrix of their own. As a job for an SPU and a draw for
 * the RSX, with its constants, one costs the PPE as much as a whole tree, and
 * another game has 400 to 600 in every picture. Their corners are cheaper to
 * place right here, eight or so vector operations each, and then all that
 * follow each other with the same material are one draw. */
#define SMALL_CORNERS 12u
typedef struct { u8 kind, mode, fmt, pick; u16 off, stride; const u8 *base; vector float scale; } SmallAttr;
static struct { int valid, ok; u32 cp_gen; unsigned vat, n; SmallAttr a[SPU_VTX_MAX_ATTRS]; } s_small;
u64 g_small_joined, g_small_begun, g_small_cut[6];
u64 g_small_no[2][5];                      /* small shapes that go to an SPU after all, out of a list and out of the ring: what they are, their joints, texture places from corners, from directions, format */
struct { u32 at, n; } g_small_xf[24];      /* the matrix memory whose change ended a shared draw, for the log */

static int small_format(const GXState *g, unsigned vat, u32 addr, u32 vsize)
{
    extern u32 g_cp_generation;
    SpuVtxJob job;
    unsigned i, off = 0;
    if (s_small.valid && s_small.cp_gen == g_cp_generation && s_small.vat == vat)
        return s_small.ok;
    s_small.valid = 1; s_small.ok = 0; s_small.cp_gen = g_cp_generation; s_small.vat = vat; s_small.n = 0;
    if ((g->parser.cp.vcd_lo & 0x1FFu) || vtx_build_spu_job(&g->parser.cp, vat, addr, 1, 0, &job) != 0)
        return 0;
    for (i = 0; i < job.nattrs && i < SPU_VTX_MAX_ATTRS; i++) {
        const SpuVtxAttr *t = &job.attr[i];
        SmallAttr *s = &s_small.a[s_small.n];
        unsigned bytes;
        union { f32 f[4]; vector float v; } k;
        if (t->kind == SVA_END) break;
        s->kind = t->kind; s->mode = t->mode; s->fmt = t->fmt; s->off = (u16)off; s->stride = t->stride;
        s->pick = t->fmt == SVF_F32 && t->count < 3u ? (u8)(7u - t->count) : t->fmt; s->base = (const u8 *)(uintptr_t)t->array_ea;
        if (t->mode != SVM_DIRECT && !(job.flags & SPU_JOB_SCAN)) return 0;
        if (t->kind == SVA_COL0 || t->kind == SVA_COL1) {
            bytes = t->fmt == SVC_RGB565 || t->fmt == SVC_RGBA4 ? 2u : t->fmt == SVC_RGB8 || t->fmt == SVC_RGBA6 ? 3u : 4u;
            if (t->kind == SVA_COL0 && t->fmt != SVC_RGBA8 && t->fmt != SVC_RGB8 && t->fmt != SVC_RGBX8) return 0;
        } else {
            f32 v = 1.0f / (f32)(1u << (t->frac & 31u));
            bytes = t->count * (t->fmt <= SVF_S8 ? 1u : t->fmt <= SVF_S16 ? 2u : 4u);
            if (t->fmt == SVF_S16) v /= 65536.0f;
            if (t->fmt == SVF_S8) v /= 16777216.0f;
            /* two of them, or one: the others are 0 */
            k.f[0] = v; k.f[1] = t->count > 1u ? v : 0.0f; k.f[2] = t->count > 2u ? v : 0.0f; k.f[3] = 0.0f;
            if (t->fmt == SVF_F32) { k.f[0] = 1.0f; k.f[1] = t->count > 1u ? 1.0f : 0.0f; k.f[2] = t->count > 2u ? 1.0f : 0.0f; }
            s->scale = k.v;
        }
        off += t->mode == SVM_DIRECT ? bytes : t->mode == SVM_IDX8 ? 1u : 2u;
        if (t->kind == SVA_COL1 || t->kind == SVA_NRM || t->kind > SVA_TEX0 + 3) continue;   /* stepped over */
        s_small.n++;
    }
    s_small.ok = off == vsize && s_small.n != 0 && s_small.a[0].kind == SVA_POS;
    return s_small.ok;
}

/* Puts n corners where position matrix pn has them. */
static int small_put(const GXState *g, u32 addr, u32 n, u32 vsize, u32 carried, const u32 *mat, RenderVertex *out)
{
    static const vector unsigned char pick[7] = {
        {16,16,16,0, 16,16,16,1, 16,16,16,2, 16,16,16,16},      /* u8  */
        {0,16,16,16, 1,16,16,16, 2,16,16,16, 16,16,16,16},      /* s8  */
        {16,16,0,1, 16,16,2,3, 16,16,4,5, 16,16,16,16},         /* u16 */
        {0,1,16,16, 2,3,16,16, 4,5,16,16, 16,16,16,16},         /* s16 */
        {0,1,2,3, 4,5,6,7, 8,9,10,11, 16,16,16,16},
        {0,1,2,3, 4,5,6,7, 16,16,16,16, 16,16,16,16},           /* two floats, one float: what lies behind may be no number */
        {0,1,2,3, 16,16,16,16, 16,16,16,16, 16,16,16,16} };
    static const vector unsigned char rgba = {16,16,16,16, 16,16,16,16, 16,16,16,16, 0,1,2,3}, pair = {0,1,2,3,4,5,6,7, 16,17,18,19,20,21,22,23};
    const vector float zero = (vector float){0.0f, 0.0f, 0.0f, 0.0f};
    const vector unsigned int last = (vector unsigned int){0u, 0u, 0u, ~0u}, solid = (vector unsigned int){0u, 0u, 0u, 0xFFu};
    const u32 *raw = &g->xf.mem[(g->xf.mem[0x1018] & 0x3Fu) * 4u];
    const vector float r0 = vld_u(raw), r1 = vld_u(raw + 4), r2 = vld_u(raw + 8);
    const vector float a0 = vec_mergeh(r0, r2), a1 = vec_mergeh(r1, zero), b0 = vec_mergel(r0, r2), b1 = vec_mergel(r1, zero);
    const vector float c0 = vec_mergeh(a0, a1), c1 = vec_mergel(a0, a1), c2 = vec_mergeh(b0, b1), c3 = vec_mergel(b0, b1);
    const u8 *p = (const u8 *)mem_ptr(addr);
    union { u32 u[4]; vector float v; } behind;         /* no normal, and the colour that goes along */
    u32 i, k;
    union { u32 u[4]; vector unsigned int v; } own;     /* the shape's one colour (g_xf_mat_carry), or white */
    if (!p) return 0;
    own.u[0] = own.u[1] = own.u[2] = 0; own.u[3] = mat ? *mat : ~0u;
    behind.u[0] = behind.u[1] = 0; behind.u[2] = 0x3F800000u; behind.u[3] = carried;
    for (i = 0; i < n; i++, p += vsize) {
        vector float at = zero, tex[4] = { zero, zero, zero, zero };
        vector unsigned int col = own.v;
        for (k = 0; k < s_small.n; k++) {
            const SmallAttr *s = &s_small.a[k];
            const u8 *from = p + s->off;
            vector unsigned char q;
            if (s->mode != SVM_DIRECT) from = s->base + (s->mode == SVM_IDX8 ? (u32)from[0] : (u32)from[0] << 8 | from[1]) * s->stride;
            q = vec_perm(vec_ld(0, from), vec_ld(15, from), vec_lvsl(0, from));
            if (s->kind == SVA_COL0) {
                if (mat) continue;
                col = (vector unsigned int)vec_perm(q, (vector unsigned char)zero, rgba);
                if (s->fmt != SVC_RGBA8) col = vec_or(col, solid);
            } else {
                vector float v = (vector float)vec_perm(q, (vector unsigned char)zero, pick[s->pick]);
                if (s->fmt != SVF_F32) v = vec_ctf((vector signed int)v, 0);
                v = vec_madd(v, s->scale, zero);
                if (s->kind == SVA_POS) at = v; else tex[s->kind - SVA_TEX0] = v;
            }
        }
        at = vec_madd(VSPLAT(at, 0), c0, vec_madd(VSPLAT(at, 1), c1, vec_madd(VSPLAT(at, 2), c2, c3)));
        vec_st(vec_sel(at, (vector float)col, last), 0, (f32 *)&out[i]);
        vec_st(behind.v, 16, (f32 *)&out[i]);
        vec_st(vec_perm(tex[0], tex[1], pair), 32, (f32 *)&out[i]);
        vec_st(vec_perm(tex[2], tex[3], pair), 48, (f32 *)&out[i]);
    }
    return 1;
}

/* Nothing in the program may ask for the corner as it was in the model. */
static int small_fits(const GXState *g, const XFProgramInfo *info, GXPrimitive prim, u32 n)
{
    unsigned k;
    if (n > SMALL_CORNERS || !batch_joinable(prim) || info->uses_posmtx || g_xf_mirror || !g_batch_enable) return 0;
    for (k = 0; k < info->texgens && k < GX_NUM_TEXCOORD; k++)
        if ((g->xf.mem[0x1040 + k] >> 7 & 0x1Fu) <= 1u) return 0;
    return 1;
}

/* Issue the open batch, if any. Everything that puts other commands in the
 * ring or waits on the GPU calls this first. */
static void batch_flush(void)
{
    gcmContextData *c;
    if (!s_batch.open)
        return;
    s_batch.open = 0;           /* first: the ring-wrap path can come back here */
    c = rsx_context();
    if (!c)
        return;
    prof_enter(PH_CMD);                 /* PHASE PROFILE */
    if (s_batch.nidx == 0)
        rsxDrawVertexArray(c, rsx_primitive(s_batch.prim), 0, s_batch.first_n);
    else
        rsxDrawInlineIndexArray16(c, GCM_TYPE_TRIANGLES, 0, s_batch.nidx, s_bidx);
    prof_exit();
    g_batch_draws++;
}

/* The draw just set up becomes the open batch instead of being issued. */
static void batch_open(const GXState *g, GXPrimitive prim, unsigned vat,
                       u16 n, u32 data_addr, int spu, u32 off, u32 base_vertex, int small)
{
    extern u32 g_bp_generation, g_xf_generation, g_cp_generation, g_xf_rest_generation;
    s_batch.small       = small;
    s_batch.carry       = small && g_tev_carry;
    s_batch.mat         = small && g_xf_mat_carry;
    { extern u32 g_xf_mat_generation; s_batch.mat_gen = g_xf_mat_generation; }
    { extern u32 g_bp_rest_generation; s_batch.bp_rest = g_bp_rest_generation; }
    s_batch.xf_rest     = g_xf_rest_generation;
    s_batch.open        = 1;
    s_batch.spu         = spu;
    s_batch.prim        = prim;
    s_batch.first_n     = n;
    s_batch.nidx        = 0;
    s_batch.bp_gen      = g_bp_generation;
    s_batch.xf_gen      = g_xf_generation;
    s_batch.cp_gen      = g_cp_generation;
    s_batch.epoch       = s_const_epoch;
    s_batch.vat         = vat;
    s_batch.base_off    = off;
    s_batch.base_vertex = base_vertex;
    s_batch.mkey_n      = (u8)batch_mkey(g, data_addr, s_batch.mkey);
}

/* Join this primitive to the open batch if nothing it depends on differs.
 * 1: joined (its vertices are decoding behind the batch's, its triangles are
 * in the index list); 0: it needs a draw of its own. */
static int batch_append(const GXState *g, GXPrimitive prim, unsigned vat,
                        u16 n, u32 data_addr, u32 vertex_size)
{
    extern u32 g_bp_generation, g_xf_generation, g_cp_generation;
    extern u32 g_draw_win_max, g_draw_minverts;
    u8 key[9];
    u32 first, need, carried = 0;

    if (!s_batch.open)
        return 0;
    if (s_batch.small) {
        /* The matrix that places it may be another one. */
        extern u32 g_xf_rest_generation;
        extern u32 g_bp_rest_generation, g_xf_mat_generation;
        const int other = s_batch.carry ? s_batch.bp_rest != g_bp_rest_generation || !tev_carried_value(&g->bp, &carried) : s_batch.bp_gen != g_bp_generation;
        const int why = other ? 0 : s_batch.xf_rest != g_xf_rest_generation || (!s_batch.mat && s_batch.mat_gen != g_xf_mat_generation) ? 1 : s_batch.cp_gen != g_cp_generation || s_batch.vat != vat ? 2
                      : n > SMALL_CORNERS ? 3 : s_batch.epoch != s_const_epoch || !batch_joinable(prim) ? 4 : -1;
        if (why == 1) {
            extern u32 g_xf_rest_last;
            u32 k = 0;
            while (k < 23u && g_small_xf[k].n && g_small_xf[k].at != g_xf_rest_last) k++;
            g_small_xf[k].at = g_xf_rest_last; g_small_xf[k].n++;
        }
        if (why >= 0) { g_small_cut[why]++; return 0; }
    } else
    if (s_batch.bp_gen != g_bp_generation || s_batch.xf_gen != g_xf_generation ||
        s_batch.cp_gen != g_cp_generation || s_batch.epoch != s_const_epoch ||
        s_batch.vat != vat)
        return 0;
    if (!batch_joinable(prim) || !batch_joinable(s_batch.prim))
        return 0;
    /* Per-draw debug tools (draw windows, size filters) and the XF mirror,
     * which uploads per draw from the vertex address, keep draws separate. */
    if (g_xf_mirror || g_draw_win_max || g_draw_minverts)
        return 0;
    need = batch_index_count(prim, n);
    if (s_batch.nidx == 0)
        need += batch_index_count(s_batch.prim, s_batch.first_n);
    if (s_batch.nidx + need > BATCH_MAX_IDX)
        return 0;
    if (batch_mkey(g, data_addr, key) != s_batch.mkey_n ||
        memcmp(key, s_batch.mkey, s_batch.mkey_n) != 0)
        return 0;

#ifdef __PS3__
    if (s_batch.spu) {
        extern int  spu_vtx_active(void);
        extern u8  *spu_vtx_reserve(u32 cnt, u32 *io_off);
        extern int  spu_vtx_submit(const SpuVtxJob *j);
        extern uint64_t spu_vtx_skin_store(const void *src, unsigned bytes, u32 gen);
        SpuVtxJob job;
        u32 io_off;
        u8 *dst;
        int ok;
        if (!spu_vtx_active() || n > SPU_VTX_MAX_VERTS)
            return 0;
        dst = spu_vtx_reserve(n, &io_off);
        if (!dst || (io_off - s_batch.base_off) % SPU_RV_BYTES != 0)
            return 0;
        first = (io_off - s_batch.base_off) / SPU_RV_BYTES;
        if (first + n > 0xFFFFu)
            return 0;
        if (s_batch.small) {
            if (!small_put(g, data_addr, n, vertex_size, carried, s_batch.mat ? &g->xf.mem[0x100C] : NULL, (RenderVertex *)dst)) return 0;
            s_batch.xf_gen = g_xf_generation;
            g_small_joined++;
            goto joined;
        }
        prof_enter(PH_SPUJOB);
        ok = vtx_build_spu_job(&g->parser.cp, vat, data_addr, n,
                               (u64)(uintptr_t)dst, &job) == 0;
        if (ok && (g->parser.cp.vcd_lo & 1u)) {
            job.skin_ea = spu_vtx_skin_store(g->xf.mem, SPU_SKIN_BYTES, g_xf_generation);
            ok = job.skin_ea != 0;
        }
        prof_exit();
        if (!ok || spu_vtx_submit(&job) != 0)
            return 0;
    } else
#endif
    {
        u32 posmtx = 0, tm[GX_NUM_TEXCOORD];
        if (s_arena_used + n > s_arena_capacity)
            return 0;
        first = s_arena_used - s_batch.base_vertex;
        if (first + n > 0xFFFFu)
            return 0;
        prof_enter(PH_VTX);
        if (ppu_decode_vertices(g, vat, data_addr, n, vertex_size,
                                &s_arena[s_arena_used], &posmtx, tm) != 0) {
            prof_exit();
            return 0;
        }
        prof_exit();
        s_arena_used += n;
    }

#ifdef __PS3__
joined:
#endif
    if (s_batch.nidx == 0)
        s_batch.nidx = (u32)(batch_indices(s_batch.prim, 0, s_batch.first_n,
                                           s_bidx) - s_bidx);
    s_batch.nidx = (u32)(batch_indices(prim, first, n, s_bidx + s_batch.nidx) -
                         s_bidx);
    g_gx_render.vertices += n;
    g_batch_joined++;
    return 1;
}

static void on_draw_impl(void *ctx, const struct GXState *state, GXPrimitive prim,
                         unsigned vat, u16 vertex_count, u32 data_addr,
                         u32 vertex_size);

/* Texture coordinates made from the position or the normal of a skinned vertex.
 *
 * The vertex reaches the RSX with its joint's matrix already applied, but the
 * texture matrix the title chose for that joint expects it as it was in the
 * model. NW4R loads each joint's normal matrix a second time as a texture
 * matrix, 30 rows further on, to look up light by the direction a surface
 * faces; applying that on top turned every normal twice and the light came
 * from the wrong place, mostly the black rim. What remains to be applied is
 * the texture matrix times the inverse of the joint's own: the identity in that
 * case, and the same for every joint of a shape. (NSMBW port.) */
static void texmtx_after_skin(const XFState *xf, unsigned pn, unsigned tn, unsigned row, f32 out[12])
{
    union { u32 u; f32 f; } cv;
    f32 t[3][4], m[3][3], at[3] = {0.0f, 0.0f, 0.0f}, inv[3][3], det;
    unsigned i, k;
    for (i = 0; i < 3; i++) {
        for (k = 0; k < 4; k++) { cv.u = xf->mem[tn * 4u + i * 4u + k]; t[i][k] = cv.f; }
        for (k = 0; k < 3; k++) {
            cv.u = row ? xf->mem[0x400u + 3u * (pn & 31u) + i * 3u + k] : xf->mem[pn * 4u + i * 4u + k];
            m[i][k] = cv.f;
        }
        if (!row) { cv.u = xf->mem[pn * 4u + i * 4u + 3u]; at[i] = cv.f; }
    }
    for (i = 0; i < 3; i++)
        for (k = 0; k < 3; k++) {
            const unsigned a = (k + 1u) % 3u, b = (k + 2u) % 3u, c = (i + 1u) % 3u, d = (i + 2u) % 3u;
            inv[i][k] = m[a][c] * m[b][d] - m[a][d] * m[b][c];
        }
    det = m[0][0] * inv[0][0] + m[0][1] * inv[1][0] + m[0][2] * inv[2][0];
    if (det == 0.0f) {
        for (i = 0; i < 12; i++) out[i] = t[i / 4u][i % 4u];
        return;
    }
    for (i = 0; i < 3; i++) {
        for (k = 0; k < 3; k++)
            out[i * 4 + k] = (t[i][0] * inv[0][k] + t[i][1] * inv[1][k] + t[i][2] * inv[2][k]) / det;
        out[i * 4 + 3] = t[i][3] - out[i * 4] * at[0] - out[i * 4 + 1] * at[1] - out[i * 4 + 2] * at[2];
    }
}

/* The draw path, with its head (debug filters, culling, the batching
 * decision) timed as dd_pre; the wrapper keeps the region stack balanced
 * whichever way the path returns. */
static void on_draw(void *ctx, const struct GXState *state, GXPrimitive prim,
                    unsigned vat, u16 vertex_count, u32 data_addr,
                    u32 vertex_size)
{
    const int depth = g_prof.depth;
    prof_enter(PH_DDPRE);
    on_draw_impl(ctx, state, prim, vat, vertex_count, data_addr, vertex_size);
    while (g_prof.depth > depth && prof_thread() == g_prof.owner && g_prof.enabled)
        prof_exit();
}

static void on_draw_impl(void *ctx, const struct GXState *state, GXPrimitive prim,
                         unsigned vat, u16 vertex_count, u32 data_addr,
                         u32 vertex_size)
{
    u32 carried = 0;            /* c0 as it goes along with a small shape */
    const GXState *g = state;
    gcmContextData *c = rsx_context();
    ShaderEntry *sh;
    RenderVertex *out;
    u32 base_vertex, addr;
    unsigned i, t;

    (void)ctx;
    g_gx_render.draws++;

    {   /* Draw-window bisect (devlink "dwin <min> <max>"): render only draws
         * whose within-frame index lies in [min,max). Identifying WHICH draw
         * paints an artefact beats theorising about it; the counter resets in
         * rsx_frame_begin via g_draw_frame_base. */
        extern u32 g_draw_win_min, g_draw_win_max;
extern u32 g_draw_info_idx; extern int g_draw_info_arm; extern u32 g_draw_info_minv;
        extern u64 g_draw_frame_base;
        if (g_draw_win_max) {
            u64 idx = g_gx_render.draws - 1 - g_draw_frame_base;
            if (idx < (u64)g_draw_win_min || idx >= (u64)g_draw_win_max)
                return;
        }
        {   /* control port `dskip <min> <max>`: leave out the draws in [min,max) */
            extern u32 g_draw_skip_min, g_draw_skip_max;
            u64 idx = g_gx_render.draws - 1 - g_draw_frame_base;
            if (g_draw_skip_max && idx >= (u64)g_draw_skip_min && idx < (u64)g_draw_skip_max)
                return;
        }
        if (s_ft_on)
            ftrace_draw(g, prim, vertex_count,
                        g_gx_render.draws - 1 - g_draw_frame_base, vat, data_addr);
        {   /* One-shot state dump for a chosen within-frame draw index
             * (devlink "dinfo <n>"). What blend, TEV count and texture a draw
             * uses is a fact, not a debate. */
            extern u32 g_draw_info_idx; extern int g_draw_info_arm;
            u64 idx = g_gx_render.draws - 1 - g_draw_frame_base;
            extern u32 g_draw_info_minv;
            extern u32 g_census_agg[4];   /* draws, verts, in-frustum, wneg */
            extern u32 g_draw_info_tex;
            int hit = g_draw_info_arm &&
                      (g_draw_info_minv ? (vertex_count >= g_draw_info_minv)
                       : g_draw_info_tex >= 0xFFFFFF00u
                             ? ((g->parser.cp.vcd_lo & 1u) &&
                                g->bp.genmode.num_tev_stages == (g_draw_info_tex & 0xFFu))
                       : g_draw_info_tex ? draw_samples_texture(g, g_draw_info_tex)
                                         : (idx == (u64)g_draw_info_idx));
            /* Aggregate mode: minv armed counts EVERY matching draw's frustum
             * stats for one frame instead of dumping the first. */
            if (g_draw_info_arm && g_draw_info_minv && vertex_count >= g_draw_info_minv) {
                unsigned inf9 = 0, wn9 = 0, n9c = 0, v9c;
                f32 P9[16];
                union { u32 u; f32 f; } cv9;
                u32 a10 = data_addr;
                gx_projection_matrix(&g->xf, P9);
                for (v9c = 0; v9c < vertex_count && v9c < 16; v9c++) {
                    VtxAttributes vh; f32 M9[16], cl[4], in9[4], ey[4];
                    unsigned rr, cc9;
                    u32 c10 = vtx_decode(&g->parser.cp, vat, a10, &vh);
                    u32 pidx = vh.has_pos_matrix_index
                             ? (vh.pos_matrix_index & 0x3Fu)
                             : (g->xf.mem[0x1018] & 0x3Fu);
                    if (!c10) break;
                    a10 += c10; n9c++;
                    for (rr = 0; rr < 3; rr++)
                        for (cc9 = 0; cc9 < 4; cc9++) {
                            cv9.u = g->xf.mem[pidx*4u + rr*4 + cc9];
                            M9[rr*4+cc9] = cv9.f;
                        }
                    in9[0]=vh.position[0]; in9[1]=vh.position[1];
                    in9[2]=(vh.position_count>=3)?vh.position[2]:0.0f;
                    for (rr = 0; rr < 3; rr++)
                        ey[rr] = M9[rr*4]*in9[0]+M9[rr*4+1]*in9[1]
                               + M9[rr*4+2]*in9[2]+M9[rr*4+3];
                    ey[3]=1.0f;
                    for (rr = 0; rr < 4; rr++)
                        cl[rr] = P9[rr*4]*ey[0]+P9[rr*4+1]*ey[1]
                               + P9[rr*4+2]*ey[2]+P9[rr*4+3]*ey[3];
                    if (cl[3] <= 0.0f) { wn9++; continue; }
                    if (cl[0] >= -cl[3] && cl[0] <= cl[3] &&
                        cl[1] >= -cl[3] && cl[1] <= cl[3]) inf9++;
                }
                g_census_agg[0]++; g_census_agg[1]+=n9c;
                g_census_agg[2]+=inf9; g_census_agg[3]+=wn9;
                if (g_census_agg[0] >= 40) {
                    LOG_INFO(LOG_CORE, "DAGG draws=%u verts=%u infrustum=%u wneg=%u",
                             g_census_agg[0], g_census_agg[1],
                             g_census_agg[2], g_census_agg[3]);
                    g_draw_info_arm = 0; g_draw_info_minv = 0;
                    g_census_agg[0]=g_census_agg[1]=g_census_agg[2]=g_census_agg[3]=0;
                }
                hit = 0;
            }
            if (hit) {
                const BPTexture *t0 = &g->bp.tex[g->bp.tev[0].tex_map & 7u];
                g_draw_info_arm = 0;
                s_dinfo_vtx = 1;
                dinfo_write_state(g, vat);
                LOG_INFO(LOG_CORE, "DVCD lo=%08x hi=%08x vat=%u", (unsigned)g->parser.cp.vcd_lo,
                         (unsigned)g->parser.cp.vcd_hi, vat);
                LOG_INFO(LOG_CORE, "DINFO draw=%llu prim=%u pnmtx=%u verts=%u stages=%u "
                         "blend=%u sub=%u src=%u dst=%u dither=%u "
                         "tex0=%08x %ux%u fmt=%u mode0=%06x logic=%u",
                         (unsigned long long)idx, (unsigned)prim,
                         (unsigned)(g->parser.cp.vcd_lo & 1u),
                         (unsigned)vertex_count,
                         g->bp.genmode.num_tev_stages,
                         g->bp.blend.blend_enable, g->bp.blend.subtract,
                         g->bp.blend.src_factor, g->bp.blend.dst_factor,
                         g->bp.blend.dither,
                         (unsigned)t0->address, t0->width, t0->height,
                         t0->format, (unsigned)t0->mode0,
                         g->bp.blend.logic_enable);
                {
                    unsigned r6;
                    for (r6 = 0; r6 < 4; r6++)
                        LOG_INFO(LOG_CORE,
                            "DTEV reg%u std={%.3f %.3f %.3f %.3f} "
                            "konst={%.3f %.3f %.3f %.3f}", r6,
                            g->bp.tev_reg[r6][0], g->bp.tev_reg[r6][1],
                            g->bp.tev_reg[r6][2], g->bp.tev_reg[r6][3],
                            g->bp.tev_konst[r6][0], g->bp.tev_konst[r6][1],
                            g->bp.tev_konst[r6][2], g->bp.tev_konst[r6][3]);
                }
                {
                    u32 mi = g->xf.mem[0x1018];
                    u32 ti = (mi >> 6) & 0x3Fu;
                    const u32 *tr = &g->xf.mem[ti * 4u];
                    union { u32 u; float f; } c9;
                    float row0[4], row1[4]; unsigned q9;
                    for (q9 = 0; q9 < 4; q9++) { c9.u = tr[q9]; row0[q9]=c9.f; }
                    for (q9 = 0; q9 < 4; q9++) { c9.u = tr[4+q9]; row1[q9]=c9.f; }
                    {
                        const u32 *pq = &g->xf.mem[0x0500u + 61u * 4u];
                        union { u32 u; float f; } c8;
                        float p0[4]; unsigned q8;
                        for (q8 = 0; q8 < 4; q8++) { c8.u = pq[q8]; p0[q8]=c8.f; }
                        LOG_INFO(LOG_CORE, "DVPXY vp={%g %g %g %g} sc={%d %d %d %d}",
                             g->xf.viewport_scale[0], g->xf.viewport_scale[1],
                             g->xf.viewport_offset[0], g->xf.viewport_offset[1],
                             g->bp.scissor_left, g->bp.scissor_top,
                             g->bp.scissor_right, g->bp.scissor_bottom);
                        LOG_INFO(LOG_CORE, "DVP vs2=%g vo2=%g zmode_raw=%06x "
                             "ortho=%u proj={%g %g %g %g %g %g}",
                             g->xf.viewport_scale[2], g->xf.viewport_offset[2],
                             g->bp.raw[0x40], g->xf.projection_orthographic,
                             g->xf.projection[0], g->xf.projection[1],
                             g->xf.projection[2], g->xf.projection[3],
                             g->xf.projection[4], g->xf.projection[5]);
                        {   /* The full combined-matrix z and w rows AFTER the
                             * depth fold -- the numbers the RSX actually
                             * rasterises. For perspective the w row is not
                             * constant, so this is where a wrong depth fold
                             * shows up as z that clips or inverts. */
                            f32 mm[16];
                            gx_projection_matrix(&g->xf, mm);
                            LOG_INFO(LOG_CORE, "DMZ z={%g %g %g %g} w={%g %g %g %g}",
                                     mm[8],mm[9],mm[10],mm[11],
                                     mm[12],mm[13],mm[14],mm[15]);
                        }
                    LOG_INFO(LOG_CORE, "DTG2 dualflag=%u post61r0={%g %g %g %g}",
                                 g->xf.mem[0x1012] & 1u, p0[0], p0[1], p0[2], p0[3]);
                    }
                    LOG_INFO(LOG_CORE, "DTG spec=%08x dual=%08x mtxA=%08x "
                             "ti=%u r0={%g %g %g %g} r1={%g %g %g %g}",
                             g->xf.mem[0x1040], g->xf.mem[0x1050], mi, ti,
                             row0[0],row0[1],row0[2],row0[3],
                             row1[0],row1[1],row1[2],row1[3]);
                }
                {   /* All four vertices' raw UV0 and position: the flat
                     * Dolphin output means its sampled coordinate is constant,
                     * so if OUR decoded UVs vary across these verts the fault
                     * is the vertex decode; if they match, it is the texgen
                     * (post-matrix) path. */
                    u32 a9 = data_addr; unsigned v9;
                    for (v9 = 0; v9 < vertex_count && v9 < 4; v9++) {
                        VtxAttributes va9;
                        u32 c9 = vtx_decode(&g->parser.cp, vat, a9, &va9);
                        LOG_INFO(LOG_CORE, "DVTX%u tc0={%g %g}(n=%u) "
                                 "pos={%g %g %g} col0=%u{%g %g %g %g} nrm%u={%g %g %g}", v9,
                                 va9.texcoord[0][0], va9.texcoord[0][1],
                                 va9.texcoord_count[0],
                                 va9.position[0], va9.position[1],
                                 va9.position[2], va9.color_present[0],
                                 va9.color[0][0], va9.color[0][1], va9.color[0][2], va9.color[0][3],
                                 va9.normal_count, va9.normal[0], va9.normal[1], va9.normal[2]);
                        if (!c9) break;
                        a9 += c9;
                    }
                }
                {   /* Frustum census: run up to 32 vertices through the
                     * combined matrix, EACH WITH ITS OWN pos-matrix index
                     * (skinned models select per-vertex). Prints how many land
                     * in-frustum -- the direct answer to "should this draw be
                     * visible", per vertex rather than per draw. */
                    unsigned inf = 0, wneg = 0, n9 = 0, v9c;
                    f32 P9[16];
                    union { u32 u; f32 f; } cv9;
                    u32 a10 = data_addr;
                    gx_projection_matrix(&g->xf, P9);
                    for (v9c = 0; v9c < vertex_count && v9c < 32; v9c++) {
                        VtxAttributes vh; f32 M9[16], cl[4], in9[4];
                        unsigned rr, cc9, kk;
                        u32 c10 = vtx_decode(&g->parser.cp, vat, a10, &vh);
                        u32 pidx = vh.has_pos_matrix_index
                                 ? (vh.pos_matrix_index & 0x3Fu)
                                 : (g->xf.mem[0x1018] & 0x3Fu);
                        if (!c10) break;
                        a10 += c10; n9++;
                        for (rr = 0; rr < 3; rr++)
                            for (cc9 = 0; cc9 < 4; cc9++) {
                                cv9.u = g->xf.mem[pidx * 4u + rr * 4 + cc9];
                                M9[rr * 4 + cc9] = cv9.f;
                            }
                        in9[0]=vh.position[0]; in9[1]=vh.position[1];
                        in9[2]=(vh.position_count>=3)?vh.position[2]:0.0f;
                        in9[3]=1.0f;
                        {   f32 ey[4];
                            for (rr = 0; rr < 3; rr++)
                                ey[rr] = M9[rr*4+0]*in9[0]+M9[rr*4+1]*in9[1]
                                       + M9[rr*4+2]*in9[2]+M9[rr*4+3];
                            ey[3]=1.0f;
                            for (rr = 0; rr < 4; rr++)
                                cl[rr] = P9[rr*4+0]*ey[0]+P9[rr*4+1]*ey[1]
                                       + P9[rr*4+2]*ey[2]+P9[rr*4+3]*ey[3];
                        }
                        if (v9c < 2) {
                            LOG_INFO(LOG_CORE, "DCLIP v%u pidx=%u pos={%g %g %g} clip={%g %g %g %g}",
                                     v9c, pidx, in9[0], in9[1], in9[2],
                                     cl[0], cl[1], cl[2], cl[3]);
                            if (v9c == 0)
                                LOG_INFO(LOG_CORE,
                                    "DM r0={%g %g %g %g} r1={%g %g %g %g} r2={%g %g %g %g}",
                                    M9[0],M9[1],M9[2],M9[3],
                                    M9[4],M9[5],M9[6],M9[7],
                                    M9[8],M9[9],M9[10],M9[11]);
                        }
                        if (cl[3] <= 0.0f) { wneg++; continue; }
                        if (cl[0] >= -cl[3] && cl[0] <= cl[3] &&
                            cl[1] >= -cl[3] && cl[1] <= cl[3])
                            inf++;
                    }
                    LOG_INFO(LOG_CORE, "DCENSUS %u/%u in-frustum, %u w<=0",
                             inf, n9, wneg);
                }
                {   unsigned l9, s9;
                    const u32 *x9 = g->xf.mem;
                    /* Lights any channel uses: bits 2-5 are lights 0-3, bits 11-14 lights 4-7. */
                    const u32 ch9 = x9[0x100E] | x9[0x1010] | x9[0x100F] | x9[0x1011];
                    const u32 lm9 = ((ch9 >> 2) & 0xFu) | (((ch9 >> 11) & 0xFu) << 4);
                    LOG_INFO(LOG_CORE, "DLIT nchan=%u ccol0=%08x calp0=%08x ccol1=%08x calp1=%08x amb0=%08x amb1=%08x mat0=%08x mat1=%08x",
                             x9[0x1009], x9[0x100E], x9[0x1010], x9[0x100F], x9[0x1011],
                             x9[0x100A], x9[0x100B], x9[0x100C], x9[0x100D]);
                    for (l9 = 0; l9 < 8; l9++)
                        if ((lm9 >> l9) & 1u) {
                            const u32 *L = &x9[0x600 + l9 * 16];
                            union { u32 u; f32 f; } c[12];
                            unsigned q;
                            for (q = 0; q < 12; q++) c[q].u = L[4 + q];
                            LOG_INFO(LOG_CORE, "DLIGHT %u col=%08x cos={%g %g %g} dist={%g %g %g} pos={%g %g %g} dir={%g %g %g}",
                                     l9, L[3], c[0].f, c[1].f, c[2].f, c[3].f, c[4].f, c[5].f,
                                     c[6].f, c[7].f, c[8].f, c[9].f, c[10].f, c[11].f);
                        }
                    for (s9 = 0; s9 < g->bp.genmode.num_tev_stages && s9 < 16; s9++)
                        LOG_INFO(LOG_CORE, "DSTAGE %u cenv=%06x aenv=%06x ras=%u tex=%u map=%u coord=%u",
                                 s9, g->bp.tev[s9].color_env, g->bp.tev[s9].alpha_env,
                                 (unsigned)g->bp.tev[s9].ras_channel, (unsigned)g->bp.tev[s9].tex_enable,
                                 (unsigned)g->bp.tev[s9].tex_map, (unsigned)g->bp.tev[s9].tex_coord);
                }
                {   unsigned r9;
                    for (r9 = 0; r9 < 4; r9++)
                        LOG_INFO(LOG_CORE, "DTEVREG %u reg={%g %g %g %g} konst={%g %g %g %g}", r9,
                                 g->bp.tev_reg[r9][0], g->bp.tev_reg[r9][1], g->bp.tev_reg[r9][2], g->bp.tev_reg[r9][3],
                                 g->bp.tev_konst[r9][0], g->bp.tev_konst[r9][1], g->bp.tev_konst[r9][2], g->bp.tev_konst[r9][3]);
                    for (r9 = 0; r9 < 4; r9++)
                        LOG_INFO(LOG_CORE, "DKSEL stage %u kc=%u ka=%u", r9,
                                 (unsigned)g->bp.tev[r9].konst_color, (unsigned)g->bp.tev[r9].konst_alpha);
                }
                LOG_INFO(LOG_CORE, "DINFO2 pe_control=%06x aup=%u cup=%u",
                         g->bp.pe_control, g->bp.blend.alpha_update,
                         g->bp.blend.color_update);
                {   /* Full nonzero BP register dump: everything needed to
                     * hand-execute the TEV offline against Dolphin's decode. */
                    unsigned r;
                    for (r = 0; r < 256; r += 4) {
                        u32 a4=g->bp.raw[r],b4=g->bp.raw[r+1],
                            c4=g->bp.raw[r+2],d4=g->bp.raw[r+3];
                        if (a4|b4|c4|d4)
                            LOG_INFO(LOG_CORE,
                                     "DREG %02x: %06x %06x %06x %06x",
                                     r, a4, b4, c4, d4);
                    }
                }
            }
        }
    }

    if (!c || !s_arena || vertex_count == 0)
        return;

    /* GX_CULL_ALL discards both faces, which is a title's way of saying "draw
     * nothing" without unbuilding the display list. It is the one culling mode
     * whose meaning does not depend on a winding convention, so it is the one
     * this backend can honour exactly. */
    if (g->bp.genmode.cull == BP_CULL_ALL) {
        g_gx_render.cull_unmapped++;
        return;
    }

    {   /* Draw-size filter: render ONLY draws with >= g_draw_minverts
         * vertices (devlink `dbig N`). Isolates the 3D models from the UI
         * unambiguously -- index windows drift with per-frame draw counts. */
        extern u32 g_draw_minverts;
        if (g_draw_minverts && vertex_count < g_draw_minverts)
            return;
    }
    if (s_arena_used + vertex_count > s_arena_capacity) {
        g_gx_render.overflow++;
        return;
    }

    prof_exit();                        /* dd_pre */
    if (g_batch_enable && !s_run.active &&
        batch_append(g, prim, vat, vertex_count, data_addr, vertex_size))
        return;
    batch_flush();                      /* this draw's state goes in after it */

    prof_enter(PH_SHADER);              /* PHASE PROFILE */
    {   /* Which sampled maps are intensity EFB copies: the program converts
         * those to luma (tev_program.c), so it is part of the program key. */
        extern unsigned g_tev_intensity_maps;
        unsigned im = 0, st2, n2 = bp_tev_stage_count(&g->bp);
        const int copies = (g_gx_state_mask & GX_STATE_EFB_COPY) != 0;
            for (st2 = 0; st2 < n2 && st2 < BP_MAX_TEV_STAGES; st2++) {
                const BPTevStage *ts = &g->bp.tev[st2];
                const BPTexture *t;
                EfbCopyTarget *ct = NULL;
                unsigned m;
                if (!ts->tex_enable) continue;
                m = ts->tex_map & 7u;
                t = &g->bp.tex[m];
                if (copies) ct = efb_copy_find(t->address, t->width, t->height, t->format);
                /* bits 16 on: the sampler repeats it by itself. Not what is in
                 * rows: a copy, or a sheet that copies are put into (sheet_for) */
                if (((t->mode0 & 3u) == 1u || (t->mode0 >> 2 & 3u) == 1u) && !ct && !(im >> (16u + m) & 1u) && tex_native(t) &&
                    !(t->width >= 256 && t->height >= 64 && (t->format == GX_TF_RGB5A3 || t->format == GX_TF_RGB565 || t->format == GX_TF_IA8)))
                    im |= 1u << (16u + m);
                if (ct && ct->intensity && !ct->depth && ct->copy_fmt <= 3u) {
                    im |= 1u << m;
                    if (ct->copy_fmt >= 2u) im |= 1u << (8u + m);   /* IA: keeps alpha */
                }
            }
        g_tev_intensity_maps = im;
    }
    {
        const int may = !s_run.active && vertex_count <= SMALL_CORNERS && batch_joinable(prim) && !g_xf_mirror && g_batch_enable;
        g_tev_carry = may && tev_carried_value(&g->bp, &carried) && tev_can_carry(&g->bp) && small_format(g, vat, data_addr, vertex_size);
        g_xf_mat_carry = may && xf_can_carry_mat(g) && small_format(g, vat, data_addr, vertex_size);
    }
    sh = shaders_for_state(g);
    if (sh && (g_tev_carry || g_xf_mat_carry) && !small_fits(g, sh->xinfo, prim, vertex_count)) {
        g_tev_carry = g_xf_mat_carry = 0;
        sh = shaders_for_state(g);
    }
    prof_exit();
    if (!sh)
        return;

    prof_enter(PH_CMD);                 /* PHASE PROFILE */
    apply_pipeline_state(c, &g->bp);
    if (s_clr.on) efb_clear_now();
    apply_view_state(c, g);
    if (g_pixel_report >= 2) { pixel_mark(sh->fp, &g->bp); s_px_corners += vertex_count; s_px_vwork += (u64)vertex_count * sh->vp->instructions; s_px_listed += s_run.active ? s_run.nidx : 0; }
    prof_exit();

    /* Attribute this draw to the rectangle it rendered under, and note
     * whether it is a perspective (world) draw or an orthographic (UI) one.
     * This is what separates "the world was never drawn" from "the world was
     * drawn into a rectangle nothing presents". */
    if (s_vp_cur >= 0 && (unsigned)s_vp_cur < g_vp_census_n) {
        g_vp_census[s_vp_cur].draws++;
        if (!g->xf.projection_orthographic)
            g_vp_census[s_vp_cur].draws_persp++;
    }

    prof_enter(PH_TEX);                 /* PHASE PROFILE: bind + any decode */
    {
        /* Bind every texture the generated program samples, including the
         * indirect lookups' maps: those are read by no TEV stage, and left
         * unbound they read whatever the unit held from an earlier draw. */
        u32 maps = tev_texmap_mask(&g->bp);
        unsigned m;
        for (m = 0; m < 8u; m++)
            if (maps & (1u << m))
                texcache_bind(c, m, &g->bp.tex[m], &g->bp);
    }
    prof_exit();

    base_vertex = s_arena_used;
    out  = &s_arena[base_vertex];
    addr = data_addr;
    {   /* SPU fast-path bookkeeping (harmless on host builds) */
    }
    u32 spu_draw_io_off = 0;
    int spu_draw_active = 0;
    int small = 0;

    u32 posmtx_idx = (g->xf.mem[0x1018] & 0x3Fu);   /* global default */
    /* Texture-coordinate matrix indices. MATRIXINDEX_A carries the position
     * matrix and coordinates 0..3 in six-bit fields; MATRIXINDEX_B carries
     * 4..7. Reading only A -- which is what this did while the vertex carried
     * two coordinates -- silently gives coordinates 4..7 the position matrix. */
    u32 texmtx_idx[GX_NUM_TEXCOORD];
    {
        unsigned k;
        for (k = 0; k < 4; k++)
            texmtx_idx[k] = (g->xf.mem[0x1018] >> (6 + k * 6)) & 0x3Fu;
        for (k = 4; k < GX_NUM_TEXCOORD; k++)
            texmtx_idx[k] = (g->xf.mem[0x1019] >> ((k - 4) * 6)) & 0x3Fu;
    }

#ifdef __PS3__
    /* --- SPU fast path -------------------------------------------------
     * If the SPU pipeline is up and the draw's format is expressible, hand
     * the whole vertex decode to the SPU and skip the PPU loop entirely.
     * The RSX then fetches this draw's vertices from the SPU's main-memory
     * arena (GCM_LOCATION_CELL) instead of the local-memory arena. */
    {
        extern int  spu_vtx_active(void);
        extern u8  *spu_vtx_reserve_sure(u32 cnt, u32 *io_off);
        extern int  spu_vtx_submit(const SpuVtxJob *j);
        extern u64  g_spu_fallbacks;
        extern u64  g_spu_too_big;
        /* A draw with more vertices than one job can carry never even reaches
         * the recipe builder, so it was invisible in the fallback count while
         * still costing a full PPU decode. Count it separately. */
        /* Per-vertex position-matrix indices used to keep the whole draw
         * on the PPU, because one SPU job had one matrix. The job now carries
         * a snapshot of xf.mem and the SPU skins each vertex by its own index,
         * which is what the title-screen characters and in-race karts are. */
        int has_pnmtxidx = (g->parser.cp.vcd_lo & 1u) != 0;
        if (s_run.active) {
            /* The job is in flight already. The first vertex's texture
             * matrix indices pick the constants, as for a single draw;
             * on_draw_run split the run wherever they change. */
            u32 mp = data_addr;
            unsigned k9;
            if (has_pnmtxidx) {
                posmtx_idx = 0xFFu;
                mp += 1;
            }
            for (k9 = 0; k9 < GX_NUM_TEXCOORD; k9++)
                if ((g->parser.cp.vcd_lo >> (1 + k9)) & 1u) {
                    texmtx_idx[k9] = mem_read8(mp) & 0x3Fu;
                    mp += 1;
                }
            spu_draw_io_off = s_run.io_off;
            s_spu_dst = NULL;
            spu_draw_active = 1;
            goto decode_done;
        }
        if (vertex_count <= SMALL_CORNERS && small_fits(g, sh->xinfo, prim, vertex_count) && small_format(g, vat, data_addr, vertex_size)) {
            u32 io_off;
            u8 *dst = spu_vtx_reserve_sure(vertex_count, &io_off);
            if (dst && small_put(g, data_addr, vertex_count, vertex_size, carried, g_xf_mat_carry ? &g->xf.mem[0x100C] : NULL, (RenderVertex *)dst)) {
                posmtx_idx = 0xFFu;
                spu_draw_io_off = io_off;
                s_spu_dst = dst;
                spu_draw_active = small = 1;
                g_small_begun++;
                goto decode_done;
            }
        }
        if (vertex_count <= SMALL_CORNERS) {                /* why it goes alone, for the log */
            const XFProgramInfo *info = sh->xinfo;
            unsigned why = !batch_joinable(prim) ? 0 : info->uses_posmtx ? 1 : 4, k9;
            for (k9 = 0; why == 4 && k9 < info->texgens && k9 < GX_NUM_TEXCOORD; k9++) {
                const u32 row = g->xf.mem[0x1040 + k9] >> 7 & 0x1Fu;
                if (row <= 1u) why = 2u + row;
            }
            g_small_no[data_addr >= GAME_MEMORY_END][why]++;
        }
        if (g_tev_carry || g_xf_mat_carry) return;        /* no memory for four corners: there is none for anything */
        if (!has_pnmtxidx && spu_vtx_active() && kept_single(g, vat, data_addr, vertex_count, vertex_size, &spu_draw_io_off)) {
            u32 mp = data_addr;
            unsigned k9;
            for (k9 = 0; k9 < GX_NUM_TEXCOORD; k9++)
                if ((g->parser.cp.vcd_lo >> (1 + k9)) & 1u)
                    texmtx_idx[k9] = mem_read8(mp++) & 0x3Fu;
            s_spu_dst = NULL;
            spu_draw_active = 1;
            goto decode_done;
        }
        if (spu_vtx_active() && vertex_count > SPU_VTX_MAX_VERTS)
            g_spu_too_big++;
        if (spu_vtx_active()) {
            /* NSMBW draws a course's blocks as one list of quads, thousands of
             * vertices long. More than one job can carry goes out as several,
             * whose vertices end up side by side. */
            SpuVtxJob job; u32 io_off, at;
            u8 *dst = spu_vtx_reserve_sure(vertex_count, &io_off);
            int jb = dst != NULL && vertex_count != 0;
            prof_enter(PH_SPUJOB);
            for (at = 0; jb && at < vertex_count; at += SPU_VTX_MAX_VERTS) {
                const u32 part = vertex_count - at < SPU_VTX_MAX_VERTS ? vertex_count - at : SPU_VTX_MAX_VERTS;
                jb = vtx_build_spu_job(&g->parser.cp, vat, data_addr + at * vertex_size, part,
                                       (u64)(uintptr_t)(dst + (size_t)at * SPU_RV_BYTES), &job) == 0;
                if (jb && has_pnmtxidx) {
                    extern uint64_t spu_vtx_skin_store(const void *src, unsigned bytes, u32 gen);
                    extern u32 g_xf_generation;
                    job.skin_ea = spu_vtx_skin_store(g->xf.mem, SPU_SKIN_BYTES, g_xf_generation);
                    if (!job.skin_ea) jb = 0;
                }
                if (jb && spu_vtx_submit(&job) != 0) jb = 0;    /* what was sent only fills unused space */
            }
            prof_exit();
            if (jb) {
                /* First vertex's matrix indices: the PPU still needs the
                 * texture ones for the constant uploads. A skinned draw's
                 * positions are already in view space, so the position slot
                 * uploaded below is identity (0xFF), matching the PPU loop. */
                u32 mp = data_addr;
                if (g->parser.cp.vcd_lo & 1u) {   /* VCD_POS_MAT_IDX */
                    posmtx_idx = has_pnmtxidx ? 0xFFu
                                              : (mem_read8(mp) & 0x3Fu);
                    mp += 1;
                }
                {   unsigned k9;
                    for (k9 = 0; k9 < GX_NUM_TEXCOORD; k9++)
                        if ((g->parser.cp.vcd_lo >> (1 + k9)) & 1u) {
                            texmtx_idx[k9] = mem_read8(mp) & 0x3Fu;
                            mp += 1;
                        }
                }
                spu_draw_io_off = io_off;
                s_spu_dst = dst;
                spu_draw_active = 1;
                goto decode_done;
            }
            g_spu_fallbacks++;
        }
    }
#endif
    prof_enter(PH_VTX);                 /* PHASE PROFILE: decode */
    if (ppu_decode_vertices(g, vat, addr, vertex_count, vertex_size, out,
                            &posmtx_idx, texmtx_idx) != 0) {
        prof_exit();                    /* PHASE PROFILE: keep the stack even */
        return;
    }
    prof_exit();                        /* PHASE PROFILE: end decode */

#ifdef __PS3__
decode_done:
#endif
    if (s_dinfo_vtx) {   /* dinfo: what the draw path itself wrote, as the RSX will read it */
        s_dinfo_vtx = 0;
#ifdef __PS3__
        if (spu_draw_active && s_spu_dst) {
            extern void spu_vtx_join(void);
            spu_vtx_join();
            out = (RenderVertex *)s_spu_dst;
        }
#endif
        if (!spu_draw_active || (void *)out == (void *)s_spu_dst) {
            unsigned v8;
            for (v8 = 0; v8 < 4u && v8 < vertex_count; v8++)
                LOG_INFO(LOG_CORE, "DOUT%u pos={%g %g %g} col=%02x%02x%02x%02x nrm={%g %g %g} tc0={%g %g}", v8,
                         out[v8].pos[0], out[v8].pos[1], out[v8].pos[2],
                         out[v8].col[0], out[v8].col[1], out[v8].col[2], out[v8].col[3],
                         out[v8].nrm[0], out[v8].nrm[1], out[v8].nrm[2], out[v8].tex[0][0], out[v8].tex[0][1]);
        } else
            LOG_INFO(LOG_CORE, "DOUT: decoded on the SPU, in a run");
    }
    if (!spu_draw_active)
        s_arena_used += vertex_count;
    g_gx_render.vertices += vertex_count;

    prof_enter(PH_CMD);                 /* PHASE PROFILE */
    rsx_bind_programs(sh->vp, sh->fp);
    if (s_ft_on && s_bpd && s_bpd_n && s_bpd[s_bpd_n - 1u].idx == (u32)(g_gx_render.draws - 1 - g_draw_frame_base)) {
        BpdRec *b = &s_bpd[s_bpd_n - 1u];
        b->prog[0] = sh->vp->serial; b->prog[1] = sh->fp->serial; b->prog[2] = sh->fp->offset;
        b->prog[3] = sh->fp->words; b->prog[4] = sh->fp->num_regs; b->prog[5] = sh->fp->texcoords;
        rsx_fp_readback(sh->fp, b->code, 256);
    }
    prof_exit();

    /* PHASE PROFILE: transform maths.  The three rsx_vp_constants uploads in
     * here are twelve command words and are counted with it rather than with
     * PH_CMD -- they are the transform's output, not general state. */
    prof_enter(PH_VTX);
    prof_enter(PH_CONSTS);
    /* The projection is uploaded as the 4x4 matrix the generated program
     * reads. GX stores six parameters rather than a matrix -- the same
     * frustum/ortho values the hardware expands -- so it is expanded here,
     * once per draw, into the fixed constant slots xf_program.h defines. */
    {
        /* The slot's name has always said "combined projection x position";
         * this is the multiply it promised. Skipping the position (modelview)
         * matrix worked for bring-up scenes whose vertices were authored in
         * viewport space -- and made every real scene transform to nowhere:
         * MKWii's menus put vertices at +-750 in model space, and projection
         * alone maps those far off screen. Black screen, healthy counters.
         *
         * The position matrix is 3 rows of 4 in XF memory, at the index the
         * draw selected (per-vertex attribute, or the MATRIXINDEX_A register);
         * the fourth row is implicit {0,0,0,1}. */
        /* 16-byte aligned: the combine below is done with VMX, and vec_ld
             * ignores the low four address bits. */
        f32 P[16] __attribute__((aligned(16)));
        f32 M[16] __attribute__((aligned(16)));
        f32 C[16] __attribute__((aligned(16)));
        const u32 *raw = &g->xf.mem[posmtx_idx * 4u];
        unsigned r2, c2, k2;
        union { u32 u; f32 f; } cv;

        if (g_xf_mirror) {
            xfm_upload_draw(g, posmtx_idx, texmtx_idx, sh->xinfo->texgens,
                            data_addr);
            /* With the texgen group switched off (a debug mask), programs
             * still read the fixed texture-matrix slots: fall through. */
            if (g_gx_state_mask & GX_STATE_TEXGEN)
                goto matrices_done;
        }

        /* Matrix-upload cache: the combined matrix, the texgen matrices and
         * the pos/normal pair are pure functions of XF memory (generation-
         * counted), the selected indices and the viewport depth fold inputs.
         * At ~11k draws/frame most consecutive draws share all of it; the
         * constant uploads (100-200 bytes of inline transfer each) were a
         * measurable slice of the frame. */
        {
            extern u32 g_xf_generation;
            static u32 lk[8]; static int lk_valid;
            u32 k2v[8];             /* compared word by word: they stay in registers, memcmp would read back what was just stored */
            k2v[0]=g_xf_generation ^ (s_const_epoch << 16); k2v[1]=posmtx_idx;
            k2v[2]=texmtx_idx[0] | (texmtx_idx[1]<<8) |
                   (texmtx_idx[2]<<16) | (texmtx_idx[3]<<24);
            k2v[3]=texmtx_idx[4] | (texmtx_idx[5]<<8) |
                   (texmtx_idx[6]<<16) | (texmtx_idx[7]<<24);
            k2v[4]=sh->xinfo->texgens | ((u32)sh->xinfo->uses_posmtx<<8);
            k2v[5]=g->xf.mem[0x101A]; /* viewport z scale raw */
            k2v[6]=g->xf.mem[0x101D]; /* viewport z offset raw */
            k2v[7]=posmtx_idx == 0xFFu ? mem_read8(data_addr) & 0x3Fu : 0;
            if (lk_valid && !((k2v[0] ^ lk[0]) | (k2v[1] ^ lk[1]) | (k2v[2] ^ lk[2]) | (k2v[3] ^ lk[3]) |
                              (k2v[4] ^ lk[4]) | (k2v[5] ^ lk[5]) | (k2v[6] ^ lk[6]) | (k2v[7] ^ lk[7])))
                goto matrices_done;
            lk[0] = k2v[0]; lk[1] = k2v[1]; lk[2] = k2v[2]; lk[3] = k2v[3]; lk[4] = k2v[4]; lk[5] = k2v[5]; lk[6] = k2v[6]; lk[7] = k2v[7];
            lk_valid = 1;
        }

        {
            /* All in vector registers: rows are loaded straight from XF
             * memory, the projection is cached until its registers change,
             * and rsx_vpc_rows compares and uploads without a store/load
             * round trip (rsx_shader.h). */
            static vector float s_P[4];
            static u32 s_pkey[12];
            static int s_pkey_valid;
            const vector float zero = (vector float){0.0f, 0.0f, 0.0f, 0.0f};
            const vector float w1 = (vector float){0.0f, 0.0f, 0.0f, 1.0f};
            vector float m0, m1, m2, c0, c1, c2, c3;
            {
                const u32 *const pf = (const u32 *)g->xf.projection;    /* its bits, where they lie */
                const u32 p0 = pf[0], p1 = pf[1], p2 = pf[2], p3 = pf[3], p4 = pf[4], p5 = pf[5], p6 = g->xf.projection_orthographic,
                          p7 = g->xf.mem[0x101A], p8 = g->xf.mem[0x101D], p9 = g->xf.mem[0x1019], p10 = g->xf.mem[0x101C], p11 = (u32)g_gx_state_mask;
                if (!s_pkey_valid || ((p0 ^ s_pkey[0]) | (p1 ^ s_pkey[1]) | (p2 ^ s_pkey[2]) | (p3 ^ s_pkey[3]) | (p4 ^ s_pkey[4]) | (p5 ^ s_pkey[5]) |
                                      (p6 ^ s_pkey[6]) | (p7 ^ s_pkey[7]) | (p8 ^ s_pkey[8]) | (p9 ^ s_pkey[9]) | (p10 ^ s_pkey[10]) | (p11 ^ s_pkey[11]))) {
                    gx_projection_matrix(&g->xf, P);
                    s_P[0] = vec_ld(0, P);  s_P[1] = vec_ld(16, P);
                    s_P[2] = vec_ld(32, P); s_P[3] = vec_ld(48, P);
                    s_pkey[0] = p0; s_pkey[1] = p1; s_pkey[2] = p2; s_pkey[3] = p3; s_pkey[4] = p4; s_pkey[5] = p5;
                    s_pkey[6] = p6; s_pkey[7] = p7; s_pkey[8] = p8; s_pkey[9] = p9; s_pkey[10] = p10; s_pkey[11] = p11;
                    s_pkey_valid = 1;
                }
            }
            if (posmtx_idx == 0xFFu) {
                /* Vertices were already pre-transformed by their per-vertex
                 * matrices (the SPU skinned them). */
                m0 = (vector float){1.0f, 0.0f, 0.0f, 0.0f};
                m1 = (vector float){0.0f, 1.0f, 0.0f, 0.0f};
                m2 = (vector float){0.0f, 0.0f, 1.0f, 0.0f};
            } else {
                m0 = vld_u(raw);
                m1 = vld_u(raw + 4);
                m2 = vld_u(raw + 8);
            }
#define CROW(p) vec_madd(VSPLAT(p, 0), m0, vec_madd(VSPLAT(p, 1), m1, \
                    vec_madd(VSPLAT(p, 2), m2, vec_madd(VSPLAT(p, 3), w1, zero))))
            c0 = CROW(s_P[0]); c1 = CROW(s_P[1]); c2 = CROW(s_P[2]); c3 = CROW(s_P[3]);
#undef CROW
            rsx_vpc_rows(XF_CONST_PROJ, 4, c0, c1, c2, c3);

            /* Texture-coordinate matrices: same story as the position matrix. */
            for (r2 = 0; r2 < sh->xinfo->texgens && r2 < GX_NUM_TEXCOORD; r2++) {
                u32 info_tg = g->xf.mem[0x1040 + r2];
                unsigned srcrow_tg = (info_tg >> 7) & 0x1Fu;
                if (posmtx_idx == 0xFFu && (srcrow_tg == 0 || srcrow_tg == 1) &&
                    texmtx_idx[r2] == (mem_read8(data_addr) & 0x3Fu)) {
                    /* Vertices and normals are already in view space and the
                     * texgen names the same matrix: identity. */
                    rsx_vpc_rows(XF_CONST_TEXMTX(r2), 4,
                                 (vector float){1.0f, 0.0f, 0.0f, 0.0f},
                                 (vector float){0.0f, 1.0f, 0.0f, 0.0f},
                                 (vector float){0.0f, 0.0f, 1.0f, 0.0f}, w1);
                } else if (posmtx_idx == 0xFFu && (srcrow_tg == 0 || srcrow_tg == 1)) {
                    f32 rest[12] __attribute__((aligned(16)));
                    texmtx_after_skin(&g->xf, mem_read8(data_addr) & 0x3Fu, texmtx_idx[r2], srcrow_tg, rest);
                    rsx_vpc_rows(XF_CONST_TEXMTX(r2), 4, vec_ld(0, rest), vec_ld(16, rest),
                                 vec_ld(32, rest), w1);
                } else {
                    const u32 *traw = &g->xf.mem[texmtx_idx[r2] * 4u];
                    rsx_vpc_rows(XF_CONST_TEXMTX(r2), 4, vld_u(traw), vld_u(traw + 4),
                                 vld_u(traw + 8), w1);
                }
            }

            /* The model-view matrix on its own, and the normal matrix, for
             * programs that light or generate from the normal. */
            if (sh->xinfo->uses_posmtx) {
                rsx_vpc_rows(XF_CONST_POSMTX, 3, m0, m1, m2, zero);
                if (posmtx_idx == 0xFFu) {
                    rsx_vpc_rows(XF_CONST_NRMMTX, 3, m0, m1, m2, zero);
                } else {
                    /* Three packed rows of three (xf_normal_matrix). */
                    const u32 *nraw = &g->xf.mem[0x0400u + 3u * (posmtx_idx & 31u)];
                    const vector unsigned int xyz = (vector unsigned int){~0u, ~0u, ~0u, 0u};
                    rsx_vpc_rows(XF_CONST_NRMMTX, 3,
                                 vec_and(vld_u(nraw), (vector float)xyz),
                                 vec_and(vld_u(nraw + 3), (vector float)xyz),
                                 vec_and(vld_u(nraw + 6), (vector float)xyz), zero);
                }
            }
            (void)M; (void)C; (void)c2; (void)k2; (void)cv;
        }
    matrices_done: ;
        prof_exit();
        prof_enter(PH_LIGHTS);

        /* Lights, material and the post-transform matrices all come out of XF
         * memory, and g_xf_generation already tracks every write to it. They
         * were being re-uploaded on EVERY draw regardless -- up to eight
         * lights at five rows each, plus material and ambient -- because they
         * sit past the matrix cache's `goto`, whose key includes the position
         * and texture matrix indices and therefore misses constantly while the
         * lighting has not changed at all.
         *
         * Keyed on the XF generation and on which of them the generated
         * program actually reads, so a draw that changes only its object
         * matrix no longer re-sends the scene's lighting. */
        {
            extern u32 g_xf_light_generation, g_xf_post_generation;
            static u32 lk3[4]; static int lk3_valid;
            u32 k3[4];
            k3[0] = (g_xf_light_generation * 0x9E3779B1u) ^ g_xf_post_generation ^ (s_const_epoch << 16);
            k3[1] = sh->xinfo->lights_used;
            k3[2] = sh->xinfo->uses_channels;
            k3[3] = sh->xinfo->post_used;
            if (lk3_valid && !((k3[0] ^ lk3[0]) | (k3[1] ^ lk3[1]) | (k3[2] ^ lk3[2]) | (k3[3] ^ lk3[3])))
                goto lights_done;
            lk3[0] = k3[0]; lk3[1] = k3[1]; lk3[2] = k3[2]; lk3[3] = k3[3]; lk3_valid = 1;
        }

        /* Post-transform ("dual") matrices, for the texgens that select one.
         * Three rows of four out of the post-matrix memory at 0x0500. */
        if (sh->xinfo->post_used && !g_xf_mirror) {   /* mirror: XFM_POST */
            unsigned n2;
            for (n2 = 0; n2 < RENDER_VERTEX_TEXCOORDS; n2++) {
                f32 Q[12];
                unsigned idx, rr, cc4;
                const u32 *praw;
                if (!(sh->xinfo->post_used & (1u << n2)))
                    continue;
                idx = g->xf.mem[0x1050 + n2] & 0x3Fu;
                praw = &g->xf.mem[0x0500u + idx * 4u];
                for (rr = 0; rr < 3; rr++)
                    for (cc4 = 0; cc4 < 4; cc4++) {
                        cv.u = praw[rr * 4 + cc4];
                        Q[rr * 4 + cc4] = cv.f;
                    }
                rsx_vp_constants(XF_CONST_POSTMTX(n2), 3, Q);
            }
        }

        /* Lights, for the ones the generated program actually reads. */
        if (sh->xinfo->lights_used) {
            unsigned li;
            for (li = 0; li < 8; li++) {
                f32 L[20];
                if (!(sh->xinfo->lights_used & (1u << li)))
                    continue;
                xf_light_constants(&g->xf, li, L);
                rsx_vp_constants(XF_CONST_LIGHT(li), 5, L);
            }
        }
        if (sh->xinfo->uses_channels) {
            f32 MC[8], AC[8];
            xf_material_constants(&g->xf, MC, AC);
            rsx_vp_constants(XF_CONST_MATERIAL(0), 2, MC);
            rsx_vp_constants(XF_CONST_AMBIENT(0), 2, AC);
        }

    lights_done: ;

        /* The small-numbers register the generated code reaches for whenever
         * it needs a plain 0 or 1. It is four literal constants and it was
         * being re-sent on every draw; it cannot change, so it goes once. */
        {
            static u32 one_epoch;
            if (one_epoch != s_const_epoch + 1u) {
                f32 K[4];
                K[0] = 0.0f; K[1] = 1.0f; K[2] = 0.5f; K[3] = 2.0f;
                rsx_vp_constants(XF_CONST_ONE, 1, K);
                one_epoch = s_const_epoch + 1u;
            }
        }
        if (sh->xinfo->fog) {
            f32 F[4];
            xf_fog_constants(&g->bp, F);
            rsx_vp_constants(XF_CONST_FOG, 1, F);
        }
    }

    prof_exit();                        /* lights */
    prof_exit();                        /* PHASE PROFILE: end transform */

#ifdef __PS3__
    /* NO join here any more.
     *
     * The RSX must not fetch vertices the SPU has not finished writing -- but
     * "has not finished" only matters at the moment the RSX actually starts
     * reading, and that is the flush, not the point where we write the draw
     * method into the command buffer. Joining per draw made the PPU wait on
     * SPU latency 94.9% of the time (~1130 spin iterations a draw) for an
     * ordering guarantee it did not need yet.
     *
     * The fence now lives at every point where the RSX can begin consuming:
     * every rsxFlushBuffer (see rsx_flush_fenced in rsx_video.c), the ring-wrap
     * callback that flushes when the command buffer fills mid-frame, the
     * WaitForIdle before an EFB blit, and the start of the next frame before
     * the vertex arena is reused. Between those the SPU runs freely, up to the
     * ring's 64 jobs ahead of the PPU.
     *
     * Still checked: a dead SPU. Its data will never land, so the draw would
     * read stale arena contents. */
    if (spu_draw_active) {
        extern int spu_vtx_active(void);
        extern int g_spu_fence_per_draw;
        extern int rsx_ring_low(void);
        if (g_spu_fence_per_draw) {
            extern void spu_vtx_join(void);
            /* Opt-in only (dolphin-fenceperdraw.txt). The per-draw join is
             * redundant, and it was expensive: measured in-race it ran once
             * per draw -- 7,059 joins a frame, 93% of them actually blocking,
             * ~600 spin iterations each, 10.3% of the frame asleep -- while
             * the SPU sat idle 71 us for every 3.45 us of work, because the
             * PPE dispatched a job and immediately waited on it.
             *
             * It is redundant because the RSX cannot observe a command until
             * that command is FLUSHED, and every flush goes through
             * rsx_flush_fenced(), which joins the SPUs first. The vertex arena
             * is reset per frame and drops on overflow rather than wrapping,
             * so nothing is overwritten mid-frame either. The flush fence is
             * therefore the whole guarantee, and this only re-proved it.
             *
             * The old condition also tested rsx_ring_low(), which turned out
             * to be degenerate: 4,209,552 of 4,209,552 tests fired, minimum
             * headroom 0 KiB, because end-current is not the free space in
             * this context. That is what kept the join firing every draw even
             * after the per-draw flag was cleared. */
            spu_vtx_join();
        }
        if (!spu_vtx_active())
            return;
    }
#endif
    prof_enter(PH_BINDS);               /* PHASE PROFILE: binds + the draw */
    {
        u32 off = spu_draw_active ? spu_draw_io_off
                : s_arena_offset + base_vertex * sizeof(RenderVertex);
        u8  loc = spu_draw_active ? GCM_LOCATION_CELL : GCM_LOCATION_RSX;
        unsigned n3;
        /* The attribute layout never changes, only where this draw's vertices
         * start. So bind it once (per frame, and whenever the arena's memory
         * changes between main memory and RSX local), with offsets relative
         * to zero, and give each draw its start through the vertex-data base
         * offset: one method where there were seven binds of two. */
        if (s_vb_loc != loc || s_vb_epoch != s_const_epoch) {
            /* Offsets taken from the struct rather than written out, because
             * the layout has changed once already and a hand-counted offset
             * that is twelve bytes stale reads the next field as a position. */
            rsxBindVertexArrayAttrib(c, ATTR_POS, 0,
                                     (u32)offsetof(RenderVertex, pos),
                                     sizeof(RenderVertex), 3,
                                     GCM_VERTEX_DATA_TYPE_F32, loc);
            rsxBindVertexArrayAttrib(c, ATTR_NRM, 0,
                                     (u32)offsetof(RenderVertex, nrm),
                                     sizeof(RenderVertex), 3,
                                     GCM_VERTEX_DATA_TYPE_F32, loc);
            rsxBindVertexArrayAttrib(c, ATTR_COL, 0,
                                     (u32)offsetof(RenderVertex, col),
                                     sizeof(RenderVertex), 4,
                                     GCM_VERTEX_DATA_TYPE_U8, loc);
            for (n3 = 0; n3 < RENDER_VERTEX_TEXCOORDS; n3++)
                rsxBindVertexArrayAttrib(c, ATTR_TEX(n3), 0,
                                         (u32)offsetof(RenderVertex, tex) +
                                         (u32)(n3 * sizeof ((RenderVertex *)0)->tex[0]),
                                         sizeof(RenderVertex), 2,
                                         GCM_VERTEX_DATA_TYPE_F32, loc);
            rsxBindVertexArrayAttrib(c, ATTR_TEX(TEV_CARRY_COORD), 0, (u32)offsetof(RenderVertex, pad),
                                     sizeof(RenderVertex), 4, GCM_VERTEX_DATA_TYPE_U8, loc);
            s_vb_loc = loc;
            s_vb_epoch = s_const_epoch;
        }
        rsx_set_vertex_base(c, off);

        if (s_run.active) {
            rsxDrawIndexArray(c, GCM_TYPE_TRIANGLES, s_run.idx_off, s_run.nidx,
                              GCM_INDEX_TYPE_16B, GCM_LOCATION_CELL);
            g_run_draws++;
        } else if (g_batch_enable)
            batch_open(g, prim, vat, vertex_count, data_addr,
                       spu_draw_active, off, base_vertex, small);
        else
            rsxDrawVertexArray(c, rsx_primitive(prim), 0, vertex_count);
    }
    prof_exit();                        /* PHASE PROFILE */
}

/* The state tracker already owns the parser and applies every CP/XF/BP write,
 * so the backend only has to render. That is the whole point of the split: the
 * front end is useful (and testable) with no backend attached at all. */
/* ------------------------------------------------------------------ */
/* Primitive runs                                                       */
/*                                                                      */
/* The parser hands over the consecutive strips of a shape together     */
/* (gx_state.h, draw_run). Batching already merged them into one RSX    */
/* draw, but each strip still paid its own trip through on_draw, its    */
/* own SPU job and its indices built here. A run is one SPU job that    */
/* decodes every vertex and writes the triangle list itself, and one    */
/* pass through the draw path.                                          */
/* ------------------------------------------------------------------ */

/* Next primitive command at or after *pos (NOP padding skipped). */
static int run_next(u32 cmd_addr, u32 cmd_bytes, u32 vsize, u32 *pos,
                    u8 *op, u32 *n)
{
    while (*pos < cmd_bytes && mem_read8(cmd_addr + *pos) == 0)
        (*pos)++;
    if (*pos + 3u > cmd_bytes)
        return 0;
    *op = mem_read8(cmd_addr + *pos);
    *n  = mem_read16(cmd_addr + *pos + 1u);
    {   /* Every strip's head lies in a line of its own, and strips of a shape are
         * much the same length: the next two are asked for now. */
        const u32 size = 3u + *n * vsize, next = cmd_addr + *pos + size;
        if (*pos + size + 3u < cmd_bytes) { __builtin_prefetch(mem_ptr(next)); if (size > 64u && *pos + 2u * size < cmd_bytes) __builtin_prefetch(mem_ptr(next + size)); }
    }
    return 1;
}

/* One primitive at a time, the way they arrived before runs existed. */
static void run_singly(void *ctx, const GXState *g, unsigned vat, u32 cmd_addr,
                       u32 cmd_bytes, u32 vsize)
{
    u32 pos = 0, n;
    u8 op;
    g_run_singly++;
    while (run_next(cmd_addr, cmd_bytes, vsize, &pos, &op, &n)) {
        on_draw(ctx, g, (GXPrimitive)(op & 0xF8u), vat, (u16)n,
                cmd_addr + pos + 3u, vsize);
        pos += 3u + n * vsize;
    }
}

/* A run is decoded as several jobs, about RUN_CHUNK_VERTS vertices each, so
 * the consumers share it: the jobs land on consecutive ring slots and so on
 * different SPUs. One job per run put a whole shape on one SPU, and every
 * command-buffer segment wrap then waited for the slowest of them.
 *
 * Chunks are cut at primitive boundaries. Each one's vertices start on an
 * even vertex (the SPU rounds its put to 16 bytes, 88-byte vertices are
 * 16-aligned in pairs) and its indices on a multiple of 24 (16-byte aligned
 * and whole triangles), padded with degenerate triangles; the gaps are never
 * referenced. */
#define RUN_CHUNK_VERTS 256u
#define RUN_MAX_CHUNKS  48u

/* Converted shapes that are kept.
 *
 * Most of a picture is shapes that were in the last one too, out of the same
 * memory: on the world map converting them again took four SPUs half their
 * time. A shape that has been drawn from unchanged memory is converted into
 * room of its own once, and drawn from there until its memory changes.
 *
 * What says it changed: the game's cache flushes and DMA (dirty_since) over
 * the shape's commands and exactly the array elements it uses; one of eight
 * sample words, a different one each picture; and, in case something slips
 * past both, a fresh conversion about once a second. A shape that keeps
 * changing is left alone for longer each time. Jointed shapes are never kept:
 * their corners depend on the matrices. */
#define KEPT_MAX    4096u
#define KEPT_PROBES 8u
#define KEPT_RANGES (SPU_VTX_MAX_ATTRS + 1u)
#define KEPT_VERTS_A_PICTURE 16384u
/* The first picture of a level shows everything at once, none of it kept yet. All of that at once is more than the
 * passing room holds for the pictures under way, and the main processor read the rest corner by corner: 40 to 100 ms
 * and more. So once a picture has taken this much, what is new goes where it will stay at once. */
#define KEPT_CROWDED (1536u << 10)
/* Finding out which memory a shape is made of means reading all its commands. For a whole level in one picture that took
 * 8 ms, so it is done for so many corners a picture; `seq` is from before the conversion, so nothing is missed by it. */
#define KEPT_LOOKED_A_PICTURE 16384u
typedef struct {
    u32 cmd, bytes, sig;        /* cmd 0: free */
    u32 used, made, retry, seq;
    u8 *dst, *idx;
    u32 io_off, idx_off, room_v, room_i;
    u32 vtot, itot, first_pos;
    u8  first_op, ready, fails, nr;
    struct { u32 a, len; } r[KEPT_RANGES];
    u32 at[8], word[8];
} RunKept;
static RunKept s_kept[KEPT_MAX];
static u32 s_kept_frame, s_kept_verts;      /* converted to keep this picture  */
static u32 s_kept_looked;                   /* corners looked through for their memory, this picture */
static u32 s_kept_reset;                    /* picture the room was given back */
static int s_kept_waiting;
u64 g_kept_hits, g_kept_made, g_kept_changed, g_kept_full;

/* What is converted although shapes are kept, and why: jobs and corners since the last line of the log. */
enum { WHY_JOINTS, WHY_NO_PLACE, WHY_WAITS, WHY_NO_ROOM, WHY_KEPT_NOW, WHY_SINGLE, WHY_N };
static u32 s_why_runs[WHY_N], s_why_verts[WHY_N];
static u64 s_sent_idx;
void gx_render_why(char *to, unsigned size, double pictures)
{
    static const char *const name[WHY_N] = { "jointed", "no place in the list", "new or changing", "no room", "being kept", "single" };
    unsigned i, at = 0;
    for (i = 0; i < WHY_N; i++) {
        if (at < size) at += (unsigned)snprintf(to + at, size - at, "%s%s %.1f with %.0f corners", i ? ", " : "", name[i], (double)s_why_runs[i] / pictures, (double)s_why_verts[i] / pictures);
        s_why_runs[i] = s_why_verts[i] = 0;
    }
    if (at < size) snprintf(to + at, size - at, "; triangles sent %.0f", (double)s_sent_idx / 3.0 / pictures);
    s_sent_idx = 0;
}

static u32 kept_sig(const GXCPRegs *cp, unsigned vat)
{
    u32 h = 2166136261u, i;
#define KMIX(v) (h = (h ^ (u32)(v)) * 16777619u, h ^= h >> 13)
    KMIX(vat); KMIX(cp->vcd_lo); KMIX(cp->vcd_hi);
    KMIX(cp->vat_a[vat]); KMIX(cp->vat_b[vat]); KMIX(cp->vat_c[vat]);
    for (i = 0; i < 12u; i++) {
        const u32 m = i < 4u ? cp->vcd_lo >> (9u + 2u * i) & 3u : cp->vcd_hi >> (2u * (i - 4u)) & 3u;
        if (m >= 2u) { KMIX(cp->array_base[i]); KMIX(cp->array_stride[i]); }
    }
#undef KMIX
    return h;
}

static RunKept *kept_find(u32 cmd, u32 bytes, u32 sig)
{
    u32 i, h = (cmd >> 5) * 2654435761u ^ sig;
    RunKept *old = NULL;
    for (i = 0; i < KEPT_PROBES; i++) {
        RunKept *e = &s_kept[(h + i) & (KEPT_MAX - 1u)];
        if (e->cmd == cmd && e->bytes == bytes && e->sig == sig) { e->used = s_tex_frame; return e; }
        if (!e->cmd) { old = e; break; }
        if (s_tex_frame - e->used > 120u && (!old || e->used < old->used)) old = e;
    }
    if (!old) return NULL;
    memset(old, 0, sizeof *old);            /* its room comes back with the rest */
    old->cmd = cmd; old->bytes = bytes; old->sig = sig;
    old->used = s_tex_frame;
    old->retry = s_tex_frame + 2u;          /* seen again first: many are drawn once */
    return old;
}

static int kept_clean(RunKept *e)
{
    const u32 now = dirty_seq(), k = s_tex_frame & 7u;
    u32 i;
    if (e->at[k] && mem_read32(e->at[k]) != e->word[k]) return 0;
    if (e->seq == now) return 1;
    for (i = 0; i < e->nr; i++)
        if (dirty_since(e->r[i].a, e->r[i].len, e->seq)) return 0;
    e->seq = now;
    return 1;
}

static void kept_forget(void)
{
    extern void spu_vtx_keep_reset(void);
    spu_vtx_keep_reset();
    g_kept_full++;
    memset(s_kept, 0, sizeof s_kept);
    s_kept_reset = s_tex_frame;
    s_kept_waiting = 1;
}

/* Between two levels hardly any of what is kept is still drawn. That is the time to give the room back, not the first
 * picture of the next level, which needs all of it at once. */
static u32 s_kept_live, s_kept_idle;        /* corners drawn from the store this picture; pictures in a row with few */
int g_kept_forget;                          /* debug/forget.txt: now, whatever is drawn */
/* A scene that finds the store full of another one's shapes is converted anew for every picture, and past the passing
 * room it falls to the main processor. Then the store is begun again at once: 900 pictures are minutes at the speed that
 * is left. If that comes round again soon the scene is larger than the store, and each time it waits twice as long. */
#define KEPT_SHORT 40000u                   /* corners a picture */
static u32 s_kept_short, s_kept_gap = 30u;  /* corners without room this picture; pictures from one beginning to the next */
static int kept_too_short(void)
{
    const u32 since = s_tex_frame - s_kept_reset;
    const int is = s_kept_short > KEPT_SHORT;
    s_kept_short = 0;
    if (!is || s_kept_waiting || since < s_kept_gap) return 0;
    s_kept_gap = since >= s_kept_gap * 2u ? 30u : s_kept_gap < 450u ? s_kept_gap * 2u : 900u;
    return 1;
}
static void kept_picture(void)
{
    extern u32 g_keep_used;
    if (kept_too_short()) { s_kept_idle = s_kept_live = 0; kept_forget(); return; }
    s_kept_idle = g_keep_used > 6u << 20 && s_kept_live < g_keep_used / (SPU_RV_BYTES * 12u) ? s_kept_idle + 1u : 0u;
    s_kept_live = 0;
    if (g_kept_forget && !s_kept_waiting) { g_kept_forget = 0; kept_forget(); return; }
    if (s_kept_idle < 60u || s_kept_waiting || s_tex_frame - s_kept_reset <= 900u) return;
    s_kept_idle = 0;
    kept_forget();
}

/* Room in the store for `e`; 0 if there is none now. */
static int kept_room(RunKept *e, u32 vtot, u32 itot)
{
    extern u8 *spu_vtx_keep_alloc(u32 bytes, u32 *io_off, int again);
    extern u32 rsx_fence_done(void);
    if (s_kept_waiting && (s32)(rsx_fence_done() - (s_kept_reset + 1u)) >= 0)
        s_kept_waiting = 0;                 /* until then the RSX may still be reading the old ones */
    if (e->dst && e->room_v >= vtot && e->room_i >= itot) return 1;
    e->dst = spu_vtx_keep_alloc(vtot * SPU_RV_BYTES, &e->io_off, !s_kept_waiting);
    e->idx = e->dst ? spu_vtx_keep_alloc(itot * 2u + 16u, &e->idx_off, !s_kept_waiting) : NULL;
    if (e->idx) { e->room_v = vtot; e->room_i = itot; return 1; }
    e->dst = NULL;
    s_kept_short += vtot;
    if (s_kept_waiting) return 0;
    e->retry = s_tex_frame + 60u;
    if (s_tex_frame - s_kept_reset > 900u) {    /* a new place: begin again */
        kept_forget();
    }
    return 0;
}

/* Which memory the shape is made of: its commands and, for each array, the
 * elements between the lowest and the highest index in them. */
static void kept_ranges(RunKept *e, const SpuVtxJob *j, u32 vsize)
{
    u32 off[SPU_VTX_MAX_ATTRS], mn[SPU_VTX_MAX_ATTRS], mx[SPU_VTX_MAX_ATTRS];
    u32 a, at = 0, pos = 0, n, v, i, na = 0;
    u8 op;
    for (a = 0; a < j->nattrs && a < SPU_VTX_MAX_ATTRS; a++) {
        const SpuVtxAttr *t = &j->attr[a];
        if (t->kind == SVA_END) break;
        off[a] = at; mn[a] = 0xFFFFFFFFu; mx[a] = 0; na = a + 1u;
        if (t->kind == SVA_PNMTXIDX || t->kind == SVA_TEXMTXIDX) at += 1;
        else if (t->mode != SVM_DIRECT) at += t->mode == SVM_IDX8 ? 1u : 2u;
        else if (t->kind == SVA_COL0 || t->kind == SVA_COL1)
            at += t->fmt == SVC_RGB565 || t->fmt == SVC_RGBA4 ? 2u : t->fmt == SVC_RGB8 || t->fmt == SVC_RGBA6 ? 3u : 4u;
        else at += (u32)t->count * (t->fmt <= SVF_S8 ? 1u : t->fmt <= SVF_S16 ? 2u : 4u);
    }
    while (run_next(e->cmd, e->bytes, vsize, &pos, &op, &n)) {
        for (a = 0; a < na; a++) {
            const SpuVtxAttr *t = &j->attr[a];
            u32 p = e->cmd + pos + 3u + off[a];
            if (t->mode == SVM_DIRECT || t->kind == SVA_PNMTXIDX || t->kind == SVA_TEXMTXIDX) continue;
            for (v = 0; v < n; v++, p += vsize) {
                const u32 x = t->mode == SVM_IDX8 ? mem_read8(p) : mem_read16(p);
                if (x < mn[a]) mn[a] = x;
                if (x > mx[a]) mx[a] = x;
            }
        }
        pos += 3u + n * vsize;
    }
    e->nr = 0;
    e->r[e->nr].a = e->cmd; e->r[e->nr++].len = e->bytes;
    for (a = 0; a < na; a++) {
        const SpuVtxAttr *t = &j->attr[a];
        if (t->mode == SVM_DIRECT || t->kind == SVA_PNMTXIDX || t->kind == SVA_TEXMTXIDX || mn[a] > mx[a]) continue;
        e->r[e->nr].a = (u32)t->array_ea + mn[a] * t->stride;
        e->r[e->nr++].len = (mx[a] - mn[a] + 1u) * t->stride;
    }
    for (i = 0; i < 8u; i++) {
        const u32 k = i % e->nr, len = e->r[k].len;
        e->at[i] = len < 8u ? 0u : (e->r[k].a + (len - 8u) / 8u * i + 3u) & ~3u;
        if (e->at[i]) e->word[i] = mem_read32(e->at[i]);
    }
}

static void kept_begin(void)
{
    if (s_kept_frame == s_tex_frame) return;
    s_kept_frame = s_tex_frame;
    s_kept_verts = s_kept_looked = 0;
    kept_picture();
}

#ifdef __PS3__
/* One shape alone, out of a list in the game's memory. Many of these are parts of an object that stands in the level a
 * dozen times: the same list each time behind another matrix, and what is converted does not depend on that. 0: it is
 * not kept, and goes the usual way. */
u64 g_kept_single;
static int kept_single(const GXState *g, unsigned vat, u32 data_addr, u32 n, u32 vsize, u32 *io_off)
{
    extern int spu_vtx_submit(const SpuVtxJob *j);
    const u32 cmd = data_addr - 3u, bytes = 3u + n * vsize;
    SpuVtxJob job;
    RunKept *e;
    if (data_addr >= GAME_MEMORY_END || !n || n > SPU_VTX_MAX_VERTS) return 0;
    kept_begin();
    e = kept_find(cmd, bytes, kept_sig(&g->parser.cp, vat));
    if (!e) return 0;
    if (e->ready && !e->nr && s_kept_looked < KEPT_LOOKED_A_PICTURE && vtx_build_spu_job(&g->parser.cp, vat, data_addr, 1, 0, &job) == 0) {
        s_kept_looked += n;
        kept_ranges(e, &job, vsize);
    }
    if (e->ready) {
        if (e->nr && !kept_clean(e)) {
            g_kept_changed++;
            e->ready = 0;
            e->retry = s_tex_frame + (8u << (e->fails < 7u ? e->fails++ : 7u));
        } else if (s_tex_frame - e->made < 64u + (e->sig & 31u) || s_kept_verts >= KEPT_VERTS_A_PICTURE) {
            g_kept_hits++; g_kept_single++;
            s_kept_live += n;
            *io_off = e->io_off;
            return 1;
        }
    }
    if (!e->ready && ((s32)(s_tex_frame - e->retry) < 0 || s_kept_verts >= KEPT_VERTS_A_PICTURE)) return 0;
    if (!kept_room(e, n, 0)) return 0;
    e->ready = 0;
    e->seq = dirty_seq();                   /* before anyone reads the memory */
    if (vtx_build_spu_job(&g->parser.cp, vat, data_addr, n, (u64)(uintptr_t)e->dst, &job) != 0 || spu_vtx_submit(&job) != 0) {
        e->retry = s_tex_frame + 600u;
        return 0;
    }
    s_kept_verts += n;
    e->nr = 0;
    memset(e->at, 0, sizeof e->at);
    if (s_kept_looked < KEPT_LOOKED_A_PICTURE) { s_kept_looked += n; kept_ranges(e, &job, vsize); }
    e->vtot = n; e->itot = 0; e->first_pos = 0;
    e->made = s_tex_frame;
    e->ready = 1;
    g_kept_made++;
    *io_off = e->io_off;
    return 1;
}
#endif

/* How a shape was cut into jobs. To find that every strip's head has to be read, and on a PS3 each lies in a line of
 * memory of its own; a jointed body is converted for every picture, yet its strips are the same ones for as long as
 * its list is. Good for as long as the reader's own table of ends (gx_front.cpp: Kept). */
#define CUTS_BITS 10
#define CUTS_MOST 8u
typedef struct { u32 addr, bytes, seq, made, used, prims, verts, nidx; u16 vsize, first_pos; u8 first_op, nch; struct { u16 pos, end, prims, verts, nidx; } at[CUTS_MOST]; } __attribute__((aligned(128))) RunCuts;
static RunCuts s_cuts[2u << CUTS_BITS];
u32 g_cuts_known, g_cuts_made;

static void run_issue(void *ctx, const GXState *g, unsigned vat, u32 cmd_addr,
                      u32 cmd_bytes, u32 prims, u32 verts, u32 nidx, u32 vsize)
{
#ifdef __PS3__
    extern u8 *spu_vtx_reserve(u32 cnt, u32 *io_off);
    extern u8 *spu_vtx_reserve_sure(u32 cnt, u32 *io_off);
    extern u8 *spu_vtx_reserve_idx(u32 count, u32 *io_off);
    extern int spu_vtx_submit(const SpuVtxJob *j);
    extern u32 spu_vtx_passing(void);
    extern uint64_t spu_vtx_skin_store(const void *src, unsigned bytes, u32 gen);
    extern int vtx_build_spu_run_job(const GXCPRegs *cp, unsigned vat, u32 first_vertex,
                                     u32 cmd_addr, u32 cmd_bytes, unsigned prims,
                                     unsigned verts, unsigned nidx, u64 dest_ea,
                                     u64 idx_ea, SpuVtxJob *job);
    extern u32 g_xf_generation;
    struct { u32 pos, end, prims, verts, nidx; } ch[RUN_MAX_CHUNKS];
    SpuVtxJob job;
    u32 io_off, idx_off, pos = 0, n, nch = 0, vtot = 0, itot = 0, vfirst, ifirst, k;
    u64 skin = 0;
    u8 *dst, *idx, op, first_op = 0;
    u32 first_pos = 0, why = WHY_JOINTS;
    RunKept *kept = NULL;

    (void)verts; (void)nidx;
    if (prims < 2)
        goto singly;                        /* it may stay converted too: kept_single */
    kept_begin();
    if (!(g->parser.cp.vcd_lo & 1u) && (why = WHY_NO_PLACE, kept = kept_find(cmd_addr, cmd_bytes, kept_sig(&g->parser.cp, vat))) != NULL) {
        if (kept->ready && !kept->nr && s_kept_looked < KEPT_LOOKED_A_PICTURE &&
            vtx_build_spu_job(&g->parser.cp, vat, cmd_addr + kept->first_pos + 3u, 1, 0, &job) == 0) {
            s_kept_looked += kept->vtot;
            kept_ranges(kept, &job, vsize);
        }
        if (kept->ready) {
            if (kept->nr && !kept_clean(kept)) {
                /* Left alone long enough that the RSX is done with the old one. */
                g_kept_changed++;
                kept->ready = 0;
                kept->retry = s_tex_frame + (8u << (kept->fails < 7u ? kept->fails++ : 7u));
            } else if (s_tex_frame - kept->made < 64u + (kept->sig & 31u) || s_kept_verts >= KEPT_VERTS_A_PICTURE) {
                g_kept_hits++;
                s_kept_live += kept->vtot;
                io_off = kept->io_off; idx_off = kept->idx_off;
                vtot = kept->vtot; itot = kept->itot;
                first_op = kept->first_op; first_pos = kept->first_pos;
                goto issue;
            }
        }
        if (!kept->ready && ((s32)(s_tex_frame - kept->retry) < 0 || s_kept_verts >= KEPT_VERTS_A_PICTURE) &&
            (kept->dst || kept->fails || spu_vtx_passing() < KEPT_CROWDED)) { kept = NULL; why = WHY_WAITS; }   /* with a place already, the RSX may be reading it */
    }
    {
    /* Where it was cut the last time, if its memory is as it was and the numbers are the same. */
    RunCuts *cuts = &s_cuts[((cmd_addr >> 3) * 2654435761u >> (32 - CUTS_BITS)) * 2u];
    if (cuts->addr != cmd_addr && (cuts[1].addr == cmd_addr || (s32)(cuts[1].used - cuts->used) < 0)) cuts++;     /* two places, the older one goes */
    cuts->used = s_tex_frame;
    const u32 now = dirty_seq();
    int right = cuts->addr == cmd_addr && cuts->bytes == cmd_bytes && cuts->vsize == vsize && cuts->prims == prims &&
                cuts->verts == verts && cuts->nidx == nidx && s_tex_frame - cuts->made < 256u + (cmd_addr >> 5 & 63u);
    if (right && cuts->seq != now) { if (dirty_since(cmd_addr, cmd_bytes, cuts->seq)) right = 0; else cuts->seq = now; }
    if (right) {
        g_cuts_known++;
        nch = cuts->nch; first_op = cuts->first_op; first_pos = cuts->first_pos;
        for (k = 0; k < nch; k++) {
            ch[k].pos = cuts->at[k].pos; ch[k].end = cuts->at[k].end; ch[k].prims = cuts->at[k].prims;
            ch[k].verts = cuts->at[k].verts; ch[k].nidx = cuts->at[k].nidx;
        }
    } else {
    while (run_next(cmd_addr, cmd_bytes, vsize, &pos, &op, &n)) {
        if (nch == 0) { first_op = op; first_pos = pos; }
        if (nch == 0 || (ch[nch - 1].verts && ch[nch - 1].verts + n > RUN_CHUNK_VERTS)) {
            if (nch == RUN_MAX_CHUNKS)
                goto singly;
            ch[nch].pos = pos;
            ch[nch].prims = ch[nch].verts = ch[nch].nidx = 0;
            nch++;
        }
        ch[nch - 1].prims++;
        ch[nch - 1].verts += n;
        ch[nch - 1].nidx  += batch_index_count((GXPrimitive)(op & 0xF8u), n);
        pos += 3u + n * vsize;
        ch[nch - 1].end = pos;
    }
    g_cuts_made++;
    cuts->addr = 0;
    if (nch && nch <= CUTS_MOST && cmd_bytes < 0x10000u && first_pos < 0x10000u && vsize < 0x10000u) {
        for (k = 0; k < nch && ch[k].verts < 0x10000u && ch[k].nidx < 0x10000u; k++) {
            cuts->at[k].pos = (u16)ch[k].pos; cuts->at[k].end = (u16)ch[k].end; cuts->at[k].prims = (u16)ch[k].prims;
            cuts->at[k].verts = (u16)ch[k].verts; cuts->at[k].nidx = (u16)ch[k].nidx;
        }
        if (k == nch) {
            cuts->addr = cmd_addr; cuts->bytes = cmd_bytes; cuts->seq = now; cuts->made = s_tex_frame;
            cuts->prims = prims; cuts->verts = verts; cuts->nidx = nidx; cuts->vsize = (u16)vsize;
            cuts->first_pos = (u16)first_pos; cuts->first_op = first_op; cuts->nch = (u8)nch;
        }
    }
    }
    }
    for (k = 0; k < nch; k++) {
        vtot += (ch[k].verts + 1u) & ~1u;
        itot += (ch[k].nidx + 23u) / 24u * 24u;
    }
    if (!nch || itot == 0 || vtot > 0xFFFFu)
        goto singly;
    if (kept) why = WHY_KEPT_NOW;
    if (kept && !kept_room(kept, vtot, itot)) {
        kept = NULL; why = WHY_NO_ROOM;
    }
    s_why_runs[why]++; s_why_verts[why] += vtot;
    if (kept) {
        kept->ready = 0;
        kept->seq = dirty_seq();            /* before anyone reads the memory */
        dst = kept->dst; io_off = kept->io_off;
        idx = kept->idx; idx_off = kept->idx_off;
        s_kept_verts += vtot;
    } else {
        dst = spu_vtx_reserve(vtot, &io_off);
        idx = dst ? spu_vtx_reserve_idx(itot, &idx_off) : NULL;
        if (!idx) {                         /* both in one, so that both are there or neither */
            const u32 both = vtot + (itot * 2u + SPU_RV_BYTES * 2u - 1u) / (SPU_RV_BYTES * 2u) * 2u;
            dst = spu_vtx_reserve_sure(both, &io_off);
            idx = dst ? dst + (size_t)vtot * SPU_RV_BYTES : NULL; idx_off = io_off + vtot * SPU_RV_BYTES;
        }
    }
    if (!idx)
        goto singly;
    prof_enter(PH_SPUJOB);
    if (g->parser.cp.vcd_lo & 1u) {
        skin = spu_vtx_skin_store(g->xf.mem, SPU_SKIN_BYTES, g_xf_generation);
        if (!skin) { prof_exit(); goto singly; }
    }
    vfirst = ifirst = 0;
    for (k = 0; k < nch; k++) {
        const u32 cn = (ch[k].nidx + 23u) / 24u * 24u;
        if (ch[k].verts) {
            if (vtx_build_spu_run_job(&g->parser.cp, vat, cmd_addr + ch[k].pos + 3u,
                                      cmd_addr + ch[k].pos, ch[k].end - ch[k].pos,
                                      ch[k].prims, ch[k].verts, cn,
                                      (u64)(uintptr_t)(dst + (size_t)vfirst * SPU_RV_BYTES),
                                      (u64)(uintptr_t)(idx + (size_t)ifirst * 2u),
                                      &job) != 0) {
                prof_exit();
                goto singly;   /* the jobs already sent only fill unused space */
            }
            job.idx_first = vfirst;
            job.skin_ea = skin;
            if (spu_vtx_submit(&job) != 0) {
                prof_exit();
                goto singly;
            }
        }
        vfirst += (ch[k].verts + 1u) & ~1u;
        ifirst += cn;
    }
    if (kept) {
        kept->nr = 0;                       /* its memory is not known yet */
        memset(kept->at, 0, sizeof kept->at);
        if (s_kept_looked < KEPT_LOOKED_A_PICTURE) { s_kept_looked += vtot; kept_ranges(kept, &job, vsize); }
        kept->vtot = vtot; kept->itot = itot;
        kept->first_op = first_op; kept->first_pos = first_pos;
        kept->made = s_tex_frame;
        kept->ready = 1;
        g_kept_made++;
    }
    prof_exit();
issue:
    s_run.active  = 1;
    s_run.io_off  = io_off;
    s_run.idx_off = idx_off;
    s_run.nidx    = itot;
    s_sent_idx   += itot;
    g_run_prims  += prims;
    on_draw(ctx, g, (GXPrimitive)(first_op & 0xF8u), vat, (u16)vtot,
            cmd_addr + first_pos + 3u, vsize);
    s_run.active  = 0;
    return;
singly:
    s_why_runs[WHY_SINGLE]++; s_why_verts[WHY_SINGLE] += verts;
#endif
    g_run_fallbacks++;
    run_singly(ctx, g, vat, cmd_addr, cmd_bytes, vsize);
}

static void on_draw_run(void *ctx, const GXState *g, unsigned vat, u32 cmd_addr,
                        u32 cmd_bytes, u32 prims, u32 verts, u32 nidx, u32 vsize)
{
    extern u32 g_draw_win_max, g_draw_minverts;
    extern int g_spu_scan_on;
    extern int spu_vtx_active(void);
    const u32 lo = g->parser.cp.vcd_lo;
    const u32 skip = lo & 1u;                       /* PNMTXIDX byte */
    const u32 keyn = (u32)__builtin_popcount((lo >> 1) & 0xFFu);
    u8 key[8], rel[8];
    u32 pos = 0, n, seg_pos, seg_prims, seg_verts, seg_nidx, k;
    u8 op;

    g_run_calls++;
    if (!g_batch_enable || g_xf_mirror || g_draw_win_max || g_draw_skip_max || g_draw_minverts ||
        !g_spu_scan_on || s_ft_on || !spu_vtx_active()) {
        run_singly(ctx, g, vat, cmd_addr, cmd_bytes, vsize);
        return;
    }
    /* Only the textures in use count. Bodies made for a light map name its
     * matrix in every corner also when they are drawn without it. */
    const u32 made = g->xf.num_texgens > g->bp.genmode.num_texgens ? g->xf.num_texgens : g->bp.genmode.num_texgens;
    const u32 used = made >= 8u ? 0xFFu : (1u << made) - 1u;
    if (((lo >> 1) & used) == 0) {
        run_issue(ctx, g, vat, cmd_addr, cmd_bytes, prims, verts, nidx, vsize);
        return;
    }

    /* Texture-matrix indices are per-draw constants taken from the first
     * vertex, so the run is cut wherever a primitive's first vertex names
     * different ones. */
    if (!run_next(cmd_addr, cmd_bytes, vsize, &pos, &op, &n))
        return;
    /* A jointed shape names a texture matrix per joint, alongside its position
     * matrix. What is left to do after skinning is the same for all of them
     * (texmtx_after_skin), so only the distance between the two counts. */
    for (k = 0, n = 0; k < 8u; k++)
        if (lo >> (1 + k) & 1u) {
            const unsigned row = (g->xf.mem[0x1040 + k] >> 7) & 0x1Fu;
            rel[n++] = !(used >> k & 1u) ? 2u : skip && row <= 1u;
        }
#define RUN_KEY(at, k) (rel[k] == 2u ? (u8)0 : (u8)(mem_read8((at) + 3u + skip + (k)) - (rel[k] ? mem_read8((at) + 3u) : 0u)))
    for (k = 0; k < keyn; k++)
        key[k] = RUN_KEY(cmd_addr + pos, k);
    seg_pos = pos; seg_prims = 0; seg_verts = 0; seg_nidx = 0;
    while (run_next(cmd_addr, cmd_bytes, vsize, &pos, &op, &n)) {
        u32 pi = batch_index_count((GXPrimitive)(op & 0xF8u), n);
        int same = 1;
        if (n)
            for (k = 0; k < keyn; k++)
                if (RUN_KEY(cmd_addr + pos, k) != key[k]) { same = 0; break; }
        if (!same) {
            g_run_splits++;
            if (skip) {
                /* Skinned: how the first texture-matrix index relates to the
                 * position-matrix index of the vertex that changed it. */
                u8 pn = mem_read8(cmd_addr + pos + 3u);
                u8 tm = mem_read8(cmd_addr + pos + 3u + skip);
                g_split_skinned++;
                if (tm == (u8)(pn + 30u)) g_split_tm_pn30++;
                else if (tm == pn) g_split_tm_eq++;
                g_split_last_pn = pn;
                g_split_last_tm = tm;
            }
            run_issue(ctx, g, vat, cmd_addr + seg_pos, pos - seg_pos, seg_prims,
                      seg_verts, seg_nidx, vsize);
            for (k = 0; k < keyn; k++)
                key[k] = RUN_KEY(cmd_addr + pos, k);
            seg_pos = pos; seg_prims = 0; seg_verts = 0; seg_nidx = 0;
        }
        seg_prims++; seg_verts += n; seg_nidx += pi;
        pos += 3u + n * vsize;
    }
    if (seg_prims)
        run_issue(ctx, g, vat, cmd_addr + seg_pos, pos - seg_pos, seg_prims,
                  seg_verts, seg_nidx, vsize);
}

static void (*s_frame_fn)(void *ctx);
static void  *s_frame_ctx;

void gx_render_set_frame_handler(void (*fn)(void *ctx), void *ctx)
{
    s_frame_fn  = fn;
    s_frame_ctx = ctx;
}

/* The EFB copy is the only moment pixels leave the embedded framebuffer, and
 * it has two entirely different jobs depending on one bit.
 *
 * to_xfb: the title has finished a frame and the video interface is about to
 * scan it out. Here that maps to a flip -- present what the RSX drew and start
 * the next frame. The copy's rectangle is also the best available statement of
 * how big the title's EFB is (Mario Kart Wii: 608x456), which is what every
 * EFB-to-screen conversion in this file is scaled by.
 *
 * Everything else: the title has rendered something into a corner of the EFB
 * and wants it back as a texture. That is resolved into a surface of its own
 * and registered under the destination address, so the next draw that samples
 * that address gets the pixels rather than a decode of untouched memory. */
GxCpCensus g_cp_census[GX_CP_CENSUS_MAX];
unsigned   g_cp_census_n;

static void on_efb_copy(void *ctx, const struct GXState *state,
                        const BPCopy *copy)
{
    (void)ctx; (void)state;

    batch_flush();                      /* the copy reads what it drew */

    {   extern u64 g_draw_frame_base;
        ftrace_copy(copy, state, g_gx_render.draws - g_draw_frame_base);
    }

    {   /* In-race MKWii presents with the to_xfb BIT CLEAR: the copy is a
         * plain EFB copy whose DESTINATION is the framebuffer the VI is
         * scanning. Menus set bit14; races do not -- flips froze the moment a
         * race started (counter pinned at 3840 while the game ran on). Treat
         * "destination == the VI's current XFB base" as a present regardless
         * of the bit. */
        extern u32 vi_current_xfb(void);
        static u32 s_vi_bases[2];
        u32 vixfb = vi_current_xfb() & 0x1FFFFFFFu;
        u32 dst = copy->dest_addr & 0x1FFFFFFFu;
        if (vixfb && vixfb != s_vi_bases[0]) {
            /* Double-buffered XFBs: the copy lands in the buffer the VI is
             * NOT scanning, so remember the last two bases and match either. */
            s_vi_bases[1] = s_vi_bases[0];
            s_vi_bases[0] = vixfb;
        }
        {   /* Diagnostic: name the copies the presenter sees, so the race's
             * actual present mechanism stops being guesswork. */
            static unsigned n_cp;
            if (n_cp < 24 || (n_cp & 0x1FFu) == 0)
                LOG_INFO(LOG_CORE, "COPY dst=%08x %ux%u xfbbit=%u clear=%u clr=%08x "
                         "vi=%08x/%08x", dst, copy->width, copy->height,
                         copy->to_xfb, copy->clear, (unsigned)copy->clear_color,
                         s_vi_bases[0], s_vi_bases[1]);
            n_cp++;
        }
        {   /* Same census for copies: size, to_xfb bit, and whether the
             * destination matched a VI base (i.e. whether we treated it as a
             * present). A sampled log cannot show the distribution. */
            unsigned i;
            int matched = (vixfb && (dst == s_vi_bases[0] ||
                                     dst == s_vi_bases[1])) ? 1 : 0;
            for (i = 0; i < g_cp_census_n; i++)
                if (g_cp_census[i].w == copy->width &&
                    g_cp_census[i].h == copy->height &&
                    g_cp_census[i].to_xfb == copy->to_xfb &&
                    g_cp_census[i].matched == matched) break;
            if (i == g_cp_census_n && g_cp_census_n < GX_CP_CENSUS_MAX) {
                g_cp_census_n++;
                g_cp_census[i].w = (u16)copy->width;
                g_cp_census[i].h = (u16)copy->height;
                g_cp_census[i].src_x = (u16)copy->src_x;
                g_cp_census[i].src_y = (u16)copy->src_y;
                g_cp_census[i].to_xfb = (u8)copy->to_xfb;
                g_cp_census[i].matched = (u8)matched;
                g_cp_census[i].uses = 0;
            }
            if (i < GX_CP_CENSUS_MAX) g_cp_census[i].uses++;
        }
        if (!copy->to_xfb && vixfb &&
            (dst == s_vi_bases[0] || dst == s_vi_bases[1])) {
            extern u64 g_addr_flips; g_addr_flips++;
            g_gx_render.efb_copies_xfb++;
            if (copy->width >= 320 && copy->width <= 1024 &&
                copy->height >= 200 && copy->height <= 1024) {
                s_efb_w = copy->width;
                s_efb_h = copy->height;
            }
            if (s_frame_fn) {
#ifdef __PS3__
                extern void spu_vtx_join(void);
                spu_vtx_join();
#endif
                efb_clear_now();
                rsx_efb_to_display();   /* EFB -> display buffer, then flip */
                s_frame_fn(s_frame_ctx);
            }
            if (copy->clear && (g_gx_state_mask & GX_STATE_EFB_CLEAR))
                efb_copy_clear(copy, state);
            return;
        }
    }
    if (copy->to_xfb) {
        /* Count it. A to_xfb copy is the title saying "this frame was RENDERED
         * by GX"; video played from a THP stream reaches the XFB by a
         * completely different route (the CPU writes decoded YUV straight into
         * it) and produces no copy at all. That distinction is what tells the
         * presenter which of the two it is looking at. */
        g_gx_render.efb_copies_xfb++;
        /* Ignore an implausible rectangle rather than rescaling the whole
         * frame from it: a half-height field copy or a stray trigger would
         * otherwise double every coordinate on screen. */
        if (copy->width >= 320 && copy->width <= 1024 &&
            copy->height >= 200 && copy->height <= 1024) {
            s_efb_w = copy->width;
            s_efb_h = copy->height;
        }
        if (s_frame_fn) {
#ifdef __PS3__
            extern void spu_vtx_join(void);
            spu_vtx_join();     /* every queued vertex must land before the
                                 * frame's commands reach the GPU */
#endif
            efb_clear_now();
            rsx_efb_to_display();   /* EFB -> display buffer, then flip */
            s_frame_fn(s_frame_ctx);
        }
        if (copy->clear && (g_gx_state_mask & GX_STATE_EFB_CLEAR))
            efb_copy_clear(copy, state);
        return;
    }

    g_gx_render.efb_copies_texture++;
    if (!(g_gx_state_mask & GX_STATE_EFB_COPY))
        return;

    prof_enter(PH_TEX);                 /* PHASE PROFILE: with the textures */
    efb_copy_resolve(copy, state->bp.pe_control);
    if (copy->clear && (g_gx_state_mask & GX_STATE_EFB_CLEAR))
        efb_copy_clear(copy, state);
    prof_exit();
}

void gx_render_bind(GXBackend *backend)
{
    extern void (*g_rsx_batch_flush)(void);
    g_rsx_batch_flush = batch_flush;
    g_rsx_fp_release = tex_quarantine_push;   /* freed after the frame fence */
    memset(backend, 0, sizeof *backend);
    backend->ctx      = NULL;
    backend->draw     = on_draw;
    backend->draw_run = on_draw_run;
    backend->efb_copy = on_efb_copy;
}
