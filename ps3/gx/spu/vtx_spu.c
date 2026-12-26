/* vtx_spu.c — SPU vertex decoder.
 *
 * Decodes GX vertex streams into RenderVertex records, replacing the PPU's
 * per-vertex C loop (measured at 26-35% of an in-race frame). One SPU thread
 * polls the job ring in main memory, DMAs in the stream (and, for indexed
 * attributes, a bounded window of the array), decodes into LS, and DMAs
 * RenderVertex records back out to the RSX-mapped arena.
 *
 * Every PPU<->SPU field lives on its own 128-byte line (see
 * spu_vtx_shared.h): whole-line DMAs are MFC-legal at any size and the two
 * processors never contend for a line.
 *
 * LS budget (256KB total): 62K stream + 64K window + 32K pieces of far arrays
 * + 16K output + 16K indices + ~40K other tables and code; the rest is stack. */
#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <sys/spu_thread.h>
#include <stdint.h>
#include "src/video/rsx/spu_vtx_shared.h"

#define TAG_IN   0
#define TAG_OUT  1
#define TAG_DONE 2
#define TAG_NEXT 3

/* Corners at a time: the PPU cuts runs at 256 (RUN_CHUNK_VERTS), so nearly every job is one. */
#define CHUNK 256u

static uint8_t  line_in[SPU_LINE]   __attribute__((aligned(128)));
static uint8_t  line_out[SPU_LINE]  __attribute__((aligned(128)));
static SpuVtxJobSlot jobslot[2]     __attribute__((aligned(128)));   /* the job at work, and the one after it */
static uint8_t  stream_buf[62*1024] __attribute__((aligned(128)));
static uint8_t  window_buf[SPU_VTX_MAX_WINDOW] __attribute__((aligned(128)));
static float    out_buf[(CHUNK + 4) * SPU_RV_FLOATS] __attribute__((aligned(128)));
static uint32_t skin_buf[SPU_SKIN_U32S] __attribute__((aligned(128)));

static uint64_t g_ring;

#define SPIN_TICKS 4000u     /* 50 us without work, then sleep */

/* ---------------- self-measurement ----------------------------------
 *
 * The PPU could see only that it waited; it could not see what for. The SPU
 * decrementer counts down at the 79.8 MHz timebase (12.5 ns a tick), which is
 * ample for per-job accounting and costs a single channel read. Deltas are
 * taken modulo 2^32 because it counts DOWN and wraps. */
static uint32_t st_jobs;    /* jobs in THIS window (reset each publish) */
static uint32_t st_poll;    /* ticks spent looking for work             */
static uint32_t st_work;    /* ticks inside the job path                */
static uint32_t st_dma;     /* ticks blocked in dma_wait, ALL contexts  */
static uint32_t st_workdma; /* ticks blocked in dma_wait inside a job   */
static uint32_t st_total;   /* jobs since boot, for a sanity check      */
static uint32_t st_gather;  /* elements fetched one DMA at a time       */
static uint32_t st_gjobs;   /* jobs with any attribute in gather mode   */
static uint8_t  stat_out[SPU_LINE] __attribute__((aligned(128)));

static inline uint32_t dec_now(void) { return spu_read_decrementer(); }
static inline uint32_t dec_since(uint32_t t0) { return (t0 - dec_now()) & 0xFFFFFFFFu; }

/* A transfer the MFC does not take stops all SPUs of the group for good, so
 * none is sent: it is left out, counted, and the first one goes to the log. */
static uint32_t st_bad, st_bad_first[4], st_gather_all, st_gather_odd;
static __attribute__((noinline)) void dma_bad(const void *ls, uint64_t ea, uint32_t size, uint32_t put)
{
    if (!st_bad++) {
        st_bad_first[0] = put; st_bad_first[1] = (uint32_t)(uintptr_t)ls;
        st_bad_first[2] = (uint32_t)ea; st_bad_first[3] = size;
    }
}
static inline int dma_legal(const void *ls, uint64_t ea, uint32_t size)
{
    const uint32_t l = (uint32_t)(uintptr_t)ls, e = (uint32_t)ea;
    return !(((l | e | size) & 15u) | (uint32_t)(ea >> 32) | (e < 0x10000u) | (e + size < e) | (l + size > 0x40000u));
}
static __attribute__((noinline)) void dma_pieces(void *ls, uint64_t ea, uint32_t size, int tag, int put)
{
    uint8_t *p = (uint8_t *)ls;
    if (!size) return;
    if (!dma_legal(ls, ea, size)) { dma_bad(ls, ea, size, (uint32_t)put); return; }
    while (size) {
        uint32_t n = size > 16384u ? 16384u : size;
        if (put) mfc_put(p, ea, n, tag, 0, 0); else mfc_get(p, ea, n, tag, 0, 0);
        p += n; ea += n; size -= n;
    }
}
/* Nearly every transfer is legal and goes over in one piece. */
static inline void dma_get(void *ls, uint64_t ea, uint32_t size, int tag)
{
    if (__builtin_expect(size - 1u < 16384u && dma_legal(ls, ea, size), 1)) mfc_get(ls, ea, size, tag, 0, 0);
    else dma_pieces(ls, ea, size, tag, 0);
}
static inline void dma_put(void *ls, uint64_t ea, uint32_t size, int tag)
{
    if (__builtin_expect(size - 1u < 16384u && dma_legal(ls, ea, size), 1)) mfc_put(ls, ea, size, tag, 0, 0);
    else dma_pieces(ls, ea, size, tag, 1);
}
static void dma_wait(int tag)
{
    uint32_t t0 = dec_now();
    mfc_write_tag_mask(1u << tag);
    mfc_read_tag_status_all();
    st_dma += dec_since(t0);
}

/* Fetch [ea, ea+size) into a 128-byte-aligned LS buffer, returning the offset
 * within that buffer where the requested bytes begin.
 *
 * The MFC accepts sizes of 1/2/4/8 or a MULTIPLE OF 16 only, and wants the EA
 * and LS address to share alignment (SPU MFC manual 3.1: "transfer sizes of
 * 1, 2, 4, 8, and multiples of 16-bytes ... peak performance ... both the EA
 * and LA are 128-byte aligned"). Guest vertex streams sit at arbitrary
 * addresses with arbitrary lengths, so issuing them raw is an ILLEGAL
 * transfer that silently wedges the MFC queue -- which is precisely how the
 * first working SPU build still failed to retire a single job. Rounding the
 * EA down and the length up to whole 128-byte lines makes every transfer
 * both legal and the hardware's fast case. */
static uint32_t dma_get_window(void *ls_base, uint64_t ea, uint32_t size,
                               int tag)
{
    uint32_t skew  = (uint32_t)(ea & 127u);
    uint32_t total = (skew + size + 127u) & ~127u;
    dma_get(ls_base, ea - skew, total, tag);
    return skew;
}
/* Publish one u32 by writing its whole (SPU-owned) line. */
static void publish(uint32_t off, uint32_t val)
{
    *(uint32_t *)line_out = val;
    dma_put(line_out, g_ring + off, SPU_LINE, TAG_OUT);
    dma_wait(TAG_OUT);
}
static uint32_t fetch(uint32_t off)
{
    dma_get(line_in, g_ring + off, SPU_LINE, TAG_IN);
    dma_wait(TAG_IN);
    return *(uint32_t *)line_in;
}

/* The PPU-written half of the ring header in ONE transfer.
 *
 * HEAD and QUIT sit on separate 128-byte lines (deliberately -- they must not
 * share a line with anything the SPU writes), so reading them with two
 * `fetch` calls cost two full round trips to main memory on EVERY pass of the
 * idle loop, just to ask whether there was work. One 384-byte get covers
 * HEAD, DONE and QUIT together for the price of one. */
static uint8_t hdr_in[384] __attribute__((aligned(128)));
static void fetch_hdr(void)
{
    dma_get(hdr_in, g_ring, 384u, TAG_IN);
    dma_wait(TAG_IN);
}

/* This consumer's identity. Jobs are partitioned statically: this SPU takes
 * every ring index congruent to g_id modulo g_nspu, so several SPUs share the
 * ring without an atomic or a lock between them. */
static uint32_t g_id, g_nspu = 1;
#define HDR_U32(off) (*(uint32_t *)(hdr_in + (off)))

/* DONE without waiting for it to land.
 *
 * run_job has already waited for the vertex data put, so the data is in
 * memory before this is even issued and the PPU cannot observe DONE early.
 * Waiting here added a full round trip to the critical path of every job --
 * and that path is exactly what the PPU is spinning on. */
static uint8_t done_out[SPU_LINE] __attribute__((aligned(128)));
static void publish_done(uint32_t val)
{
    mfc_write_tag_mask(1u << TAG_DONE);
    mfc_read_tag_status_all();          /* the PREVIOUS one; long since done */
    *(uint32_t *)done_out = val;
    mfc_put(done_out, g_ring + SPU_OFF_DONE + g_id * SPU_LINE,
            SPU_LINE, TAG_DONE, 0, 0);
}

static void publish_stats(void)
{
    uint32_t *w = (uint32_t *)stat_out;
    w[0] = 0xC0DE0001u;                 /* heartbeat, unchanged */
    w[1] = st_jobs; w[2] = st_poll; w[3] = st_work; w[4] = st_workdma;
    w[5] = st_total;
    w[6] = st_gather; w[7] = st_gjobs;
    w[8] = st_bad; w[9] = st_bad_first[0]; w[10] = st_bad_first[1]; w[11] = st_bad_first[2]; w[12] = st_bad_first[3];
    w[13] = st_gather_all; w[14] = st_gather_odd;
    dma_put(stat_out, g_ring + SPU_OFF_HB + g_id * SPU_LINE, SPU_LINE, TAG_OUT);
    dma_wait(TAG_OUT);
    /* Per-window, not cumulative: a running total divided by a running job
     * count is dominated by however long the SPU sat idle in a menu, which
     * says nothing about what a job costs. */
    st_jobs = st_poll = st_work = st_workdma = 0;
    st_gather = st_gjobs = 0;
}

/* Wide reads without byte-by-byte assembly.
 *
 * The SPU has no byte load: `p[0]` is a quadword load, a rotate and a mask, so
 * building a 32-bit field out of four of them runs to twenty-odd instructions
 * -- for a value whose bytes were already adjacent and already in the right
 * order, guest and SPE both being big-endian. Measured cost of the old form:
 * ~2.0 us of pure compute per six-vertex job, which the PPU then sat and span
 * on. The packed struct states the unaligned access and lets the compiler
 * pick its own sequence. */
struct un16 { uint16_t v; } __attribute__((packed));
static inline uint16_t rd16(const uint8_t *p)
{ return ((const struct un16 *)p)->v; }
/* Every scale is an exact power of two, so the table is bit-identical to the
 * division it replaces -- and the division ran once per COMPONENT per vertex
 * on a processor with no divide instruction. */
static float frac_scale(unsigned frac)
{
    static const float k[32] = {
        1.0f/(1u<<0),  1.0f/(1u<<1),  1.0f/(1u<<2),  1.0f/(1u<<3),
        1.0f/(1u<<4),  1.0f/(1u<<5),  1.0f/(1u<<6),  1.0f/(1u<<7),
        1.0f/(1u<<8),  1.0f/(1u<<9),  1.0f/(1u<<10), 1.0f/(1u<<11),
        1.0f/(1u<<12), 1.0f/(1u<<13), 1.0f/(1u<<14), 1.0f/(1u<<15),
        1.0f/(1u<<16), 1.0f/(1u<<17), 1.0f/(1u<<18), 1.0f/(1u<<19),
        1.0f/(1u<<20), 1.0f/(1u<<21), 1.0f/(1u<<22), 1.0f/(1u<<23),
        1.0f/(1u<<24), 1.0f/(1u<<25), 1.0f/(1u<<26), 1.0f/(1u<<27),
        1.0f/(1u<<28), 1.0f/(1u<<29), 1.0f/(1u<<30), 1.0f/(1u<<31)
    };
    return k[frac & 31u];
}

static unsigned fmt_bytes(unsigned fmt)
{ return fmt <= SVF_S8 ? 1u : fmt <= SVF_S16 ? 2u : 4u; }

static void col_decode(const uint8_t *p, unsigned fmt, float *rgba)
{
    switch (fmt) {
    case SVC_RGB565: { uint16_t v = rd16(p);
        rgba[0]=(float)((v>>11)&31)/31.0f; rgba[1]=(float)((v>>5)&63)/63.0f;
        rgba[2]=(float)(v&31)/31.0f; rgba[3]=1.0f; break; }
    case SVC_RGB8: case SVC_RGBX8:
        rgba[0]=p[0]/255.0f; rgba[1]=p[1]/255.0f; rgba[2]=p[2]/255.0f;
        rgba[3]=1.0f; break;
    case SVC_RGBA4: { uint16_t v = rd16(p);
        rgba[0]=(float)((v>>12)&15)/15.0f; rgba[1]=(float)((v>>8)&15)/15.0f;
        rgba[2]=(float)((v>>4)&15)/15.0f;  rgba[3]=(float)(v&15)/15.0f; break; }
    case SVC_RGBA6: { uint32_t v=((uint32_t)p[0]<<16)|((uint32_t)p[1]<<8)|p[2];
        rgba[0]=(float)((v>>18)&63)/63.0f; rgba[1]=(float)((v>>12)&63)/63.0f;
        rgba[2]=(float)((v>>6)&63)/63.0f;  rgba[3]=(float)(v&63)/63.0f; break; }
    default:
        rgba[0]=p[0]/255.0f; rgba[1]=p[1]/255.0f;
        rgba[2]=p[2]/255.0f; rgba[3]=p[3]/255.0f; break;
    }
}
static unsigned col_bytes(unsigned fmt)
{
    switch (fmt) {
    case SVC_RGB565: case SVC_RGBA4: return 2u;
    case SVC_RGB8:   case SVC_RGBA6: return 3u;
    default:                         return 4u;
    }
}


/* Staging for the one-element fallback above; 128-aligned for the MFC. */
/* What a shape needs of an array can lie too far apart for the window: then the
 * array is read in pieces of up to 384 bytes, and the last 64 pieces are kept.
 * One element at a time was one transfer for each corner's position, normal and
 * so on, and a strip's neighbours are neighbours in the arrays too. */
#define PIECES      64u
#define PIECE_BYTES 512u
static uint8_t  piece_buf[PIECES][PIECE_BYTES] __attribute__((aligned(128)));
static uint32_t piece_tag[PIECES] __attribute__((aligned(16)));                  /* attribute and piece, 0: nothing */
static uint16_t piece_skew[PIECES];
static const uint8_t piece_none[32] __attribute__((aligned(16)));

/* ---------------- the work, an attribute at a time ------------------
 *
 * A corner at a time meant a switch and a few badly guessed branches for each
 * attribute of each corner: 280 cycles a corner in long shapes, and thousands
 * in short ones. Now a job goes through in steps, each a short loop without a
 * branch over up to 256 corners: where every corner's record is (vptr), what
 * its indices are, where the attribute lies (sptr), and the attribute itself,
 * converted by one shuffle. Everything goes in groups of eight; the last four
 * repeat the last corner, and what is written too much is overwritten or never
 * sent. tools/spu_time.cpp says what a picture costs, and whether two builds
 * of this program write the same. */

typedef struct {
    vec_float4 scale;
    uint32_t base;         /* indexed: where element 0 would be */
    uint16_t soff, stride; /* its place in a corner's record; the array's step */
    uint8_t  kind, mode, fmt, count;
    uint8_t  far, attr, slot;
} PlanAttr;

static PlanAttr plan[SPU_VTX_MAX_ATTRS];
static unsigned plan_n;
static int      plan_joint;                     /* where the joint's number is, -1: none */

static vec_uint4   vptr[CHUNK / 4u + 4u];
static vec_uint4   sptr[CHUNK / 4u + 4u];
static vec_uint4   idx_of[7][CHUNK / 4u + 4u];  /* position, normal, colour, four texture coordinates */
static vec_uchar16 rec[CHUNK + 8u];             /* 16 bytes of each corner's record, from rec_off on */
static uint32_t    rec_off;
static vec_uchar16 far_copy[CHUNK + 4u];

static const vec_uchar16 k_id  = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
static const vec_uint4   k_0123 = {0, 1, 2, 3};
#define Z 0x80
/* the components at the top of their words, by bytes in one and by how many */
static const vec_uchar16 k_place[3][4] = {
    {{Z,Z,Z,Z, Z,Z,Z,Z, Z,Z,Z,Z, Z,Z,Z,Z}, {0,Z,Z,Z, Z,Z,Z,Z, Z,Z,Z,Z, Z,Z,Z,Z}, {0,Z,Z,Z, 1,Z,Z,Z, Z,Z,Z,Z, Z,Z,Z,Z}, {0,Z,Z,Z, 1,Z,Z,Z, 2,Z,Z,Z, Z,Z,Z,Z}},
    {{Z,Z,Z,Z, Z,Z,Z,Z, Z,Z,Z,Z, Z,Z,Z,Z}, {0,1,Z,Z, Z,Z,Z,Z, Z,Z,Z,Z, Z,Z,Z,Z}, {0,1,Z,Z, 2,3,Z,Z, Z,Z,Z,Z, Z,Z,Z,Z}, {0,1,Z,Z, 2,3,Z,Z, 4,5,Z,Z, Z,Z,Z,Z}},
    {{Z,Z,Z,Z, Z,Z,Z,Z, Z,Z,Z,Z, Z,Z,Z,Z}, {0,1,2,3, Z,Z,Z,Z, Z,Z,Z,Z, Z,Z,Z,Z}, {0,1,2,3, 4,5,6,7, Z,Z,Z,Z, Z,Z,Z,Z}, {0,1,2,3, 4,5,6,7, 8,9,10,11, Z,Z,Z,Z}}};
static const vec_uint4 k_white_w = {0, 0, 0, 0xFFFFFFFFu};

static inline vec_uchar16 ldu(const uint8_t *p)
{
    const qword q = si_from_uint((uint32_t)(uintptr_t)p);
    const vec_uchar16 pat = (vec_uchar16)spu_add((vec_uint4)k_id, spu_splats(((uint32_t)(uintptr_t)p & 15u) * 0x01010101u));
    return spu_shuffle((vec_uchar16)si_lqd(q, 0), (vec_uchar16)si_lqd(q, 16), pat);
}

/* The bytes `place` names, counted from each of the eight addresses in P0 and
 * P1. A place of 0x80 stays a zero and one of 0xC0 an 0xFF: the offset is
 * below 16. Everything is loaded before anything is stored, so that no corner
 * waits for the one before it. */
#define ADDR(P, i) si_rotqbyi((qword)(P), (i) * 4)
#define OFFS(P, i) (vec_uchar16)spu_add((vec_uint4)place, (vec_uint4)spu_and(spu_shuffle((vec_uchar16)(P), (vec_uchar16)(P), k_byte[i]), 15))
#define EIGHT(D) D(0, P0, 0) D(1, P0, 1) D(2, P0, 2) D(3, P0, 3) D(4, P1, 0) D(5, P1, 1) D(6, P1, 2) D(7, P1, 3)
#define LOAD_ONE(k, P, i) const qword a##k = ADDR(P, i); const vec_uchar16 x##k = (vec_uchar16)si_lqd(a##k, 0), y##k = (vec_uchar16)si_lqd(a##k, 16), s##k = OFFS(P, i);
#define PLACE_ONE(k, P, i) const vec_uchar16 q##k = spu_shuffle(x##k, y##k, s##k);
static const vec_uchar16 k_byte[4] = {{3,3,3,3,3,3,3,3,3,3,3,3,3,3,3,3}, {7,7,7,7,7,7,7,7,7,7,7,7,7,7,7,7},
                                      {11,11,11,11,11,11,11,11,11,11,11,11,11,11,11,11}, {15,15,15,15,15,15,15,15,15,15,15,15,15,15,15,15}};

enum { AS_IS, SIGNED, UNSIGNED };
static inline __attribute__((always_inline)) void convert(vec_float4 *restrict o, unsigned eights, vec_uchar16 place, vec_float4 scale,
                                                          vec_uint4 with, const int how, const int add)
{
    const vec_uint4 *restrict p = sptr;
    do {
        const vec_uint4 P0 = p[0], P1 = p[1];
        EIGHT(LOAD_ONE)
#define OLD_ONE(k, P, i) const vec_uint4 w##k = add ? (vec_uint4)o[4 * (k)] : with;
        EIGHT(OLD_ONE)
        EIGHT(PLACE_ONE)
#define TURN_ONE(k, P, i) const vec_uint4 f##k = how == AS_IS ? (vec_uint4)q##k : how == SIGNED ? (vec_uint4)spu_convtf((vec_int4)q##k, 0) : (vec_uint4)spu_convtf((vec_uint4)q##k, 0);
        EIGHT(TURN_ONE)
#define SCALE_ONE(k, P, i) const vec_uint4 g##k = spu_or(how == AS_IS ? f##k : (vec_uint4)spu_mul((vec_float4)f##k, scale), w##k);
        EIGHT(SCALE_ONE)
#define STORE_ONE(k, P, i) o[4 * (k)] = (vec_float4)g##k;
        EIGHT(STORE_ONE)
        p += 2; o += 32;
    } while (--eights);
}
static void convert_attr(vec_float4 *o, unsigned eights, const PlanAttr *pa, vec_uint4 with, int shift, int add)
{
    unsigned n = pa->count > 3u ? 3u : pa->count;
    vec_uchar16 place;
    if (pa->kind >= SVA_TEX0 && n > 2u) n = 2u;
    place = k_place[pa->fmt == SVF_F32 ? 2 : pa->fmt >= SVF_U16 ? 1 : 0][n];
    if (shift) place = spu_shuffle(place, place, ((vec_uchar16){8,9,10,11,12,13,14,15, 0,1,2,3,4,5,6,7}));
    if (pa->fmt == SVF_F32) {
        if (add) convert(o, eights, place, pa->scale, with, AS_IS, 1); else convert(o, eights, place, pa->scale, with, AS_IS, 0);
    } else if (pa->fmt == SVF_S16 || pa->fmt == SVF_S8) {
        if (add) convert(o, eights, place, pa->scale, with, SIGNED, 1); else convert(o, eights, place, pa->scale, with, SIGNED, 0);
    } else {
        if (add) convert(o, eights, place, pa->scale, with, UNSIGNED, 1); else convert(o, eights, place, pa->scale, with, UNSIGNED, 0);
    }
}

static void fill(vec_float4 *o, unsigned n, vec_float4 v)
{
    unsigned i;
    for (i = 0; i < n; i += 8u, o += 32) { o[0] = v; o[4] = v; o[8] = v; o[12] = v; o[16] = v; o[20] = v; o[24] = v; o[28] = v; }
}

/* The colour goes into the position's last word. */
static void colours(vec_float4 *restrict o, unsigned n, unsigned fmt)
{
    static const vec_uchar16 whole = {Z,Z,Z,Z, Z,Z,Z,Z, Z,Z,Z,Z, 0,1,2,3}, solid = {Z,Z,Z,Z, Z,Z,Z,Z, Z,Z,Z,Z, 0,1,2,0xC0};
    unsigned v;
    if (fmt == SVC_RGBA8 || fmt == SVC_RGBX8 || fmt == SVC_RGB8) {
        const vec_uchar16 place = fmt == SVC_RGBA8 ? whole : solid;
        const vec_uint4 *restrict p = sptr;
        for (v = 0; v < n; v += 8u, o += 32, p += 2) {
            const vec_uint4 P0 = p[0], P1 = p[1];
            EIGHT(LOAD_ONE)
#define WAS_ONE(k, P, i) const vec_uint4 w##k = (vec_uint4)o[4 * (k)];
            EIGHT(WAS_ONE)
            EIGHT(PLACE_ONE)
#define PUT_ONE(k, P, i) o[4 * (k)] = (vec_float4)spu_sel(w##k, (vec_uint4)q##k, k_white_w);
            EIGHT(PUT_ONE)
        }
        return;
    }
    for (v = 0; v < n; v++) {
        float c[4];
        uint32_t packed = 0;
        unsigned k;
        col_decode((const uint8_t *)(uintptr_t)((const uint32_t *)sptr)[v], fmt, c);
        for (k = 0; k < 4; k++) {
            const float f = c[k] * 255.0f + 0.5f;
            packed = (packed << 8) | (f <= 0.0f ? 0u : f >= 255.0f ? 255u : (uint32_t)f);
        }
        ((uint32_t *)(o + v * 4u))[3] = packed;
    }
}

/* 16 bytes of every corner's record from `off` on: an index is then one
 * shuffle away, and most records are no longer than that. */
static void load_records(uint32_t off, unsigned n)
{
    const vec_uint4 *restrict p = vptr;
    const vec_uint4 add = spu_splats(off);
    vec_uchar16 *restrict o = rec;
    unsigned v;
    if (rec_off == off) return;
    rec_off = off;
    {
        const vec_uchar16 place = k_id;
        for (v = 0; v < n; v += 8u, o += 8, p += 2) {
            const vec_uint4 P0 = spu_add(p[0], add), P1 = spu_add(p[1], add);
            EIGHT(LOAD_ONE)
            EIGHT(PLACE_ONE)
#define KEEP_ONE(k, P, i) o[k] = q##k;
            EIGHT(KEEP_ONE)
        }
    }
}
static void read_indices(vec_uint4 *restrict o, uint32_t soff, unsigned mode, unsigned n, vec_uint4 *low, vec_uint4 *high)
{
    const vec_uchar16 *restrict r = rec;
    vec_uint4 mn = *low, mx = *high;
    vec_uchar16 two, four = {0,1,2,3, 4,5,6,7, 16,17,18,19, 20,21,22,23};
    unsigned v, b;
    if (rec_off > soff || soff + 2u > rec_off + 16u) load_records(soff, n);
    b = soff - rec_off;
    two = mode == SVM_IDX8 ? (vec_uchar16){Z,Z,Z,b, Z,Z,Z,b + 16u, Z,Z,Z,Z, Z,Z,Z,Z} : (vec_uchar16){Z,Z,b,b + 1u, Z,Z,b + 16u,b + 17u, Z,Z,Z,Z, Z,Z,Z,Z};
    for (v = 0; v < n; v += 8u, r += 8, o += 2) {
        const vec_uchar16 r0 = r[0], r1 = r[1], r2 = r[2], r3 = r[3], r4 = r[4], r5 = r[5], r6 = r[6], r7 = r[7];
        const vec_uchar16 a = spu_shuffle(r0, r1, two), b_ = spu_shuffle(r2, r3, two), c = spu_shuffle(r4, r5, two), d = spu_shuffle(r6, r7, two);
        const vec_uint4 x = (vec_uint4)spu_shuffle(a, b_, four), z = (vec_uint4)spu_shuffle(c, d, four);
        const vec_uint4 y = v + 4u < n ? z : x;         /* what is behind the last group is nobody's */
        const vec_uint4 g = spu_cmpgt(x, y), lo = spu_sel(x, y, g), hi = spu_sel(y, x, g);
        o[0] = x; o[1] = z;
        mn = spu_sel(lo, mn, spu_cmpgt(lo, mn));
        mx = spu_sel(mx, hi, spu_cmpgt(hi, mx));
    }
    *low = mn; *high = mx;
}

/* An array too spread for the window: the pieces the corners need are asked
 * for together, and each element is copied out before its piece can go. */
static void far_elements(const SpuVtxJob *j, const PlanAttr *pa, unsigned n)
{
    static uint8_t batch_of[PIECES];
    const SpuVtxAttr *at = &j->attr[pa->attr];
    const uint32_t *ix = (const uint32_t *)idx_of[pa->slot];
    uint32_t *from = (uint32_t *)sptr;
    const uint32_t stride = at->stride, known = j->window_len[pa->attr];
    const uint32_t sh = stride <= 24u ? 4u : stride <= 48u ? 3u : stride <= 96u ? 2u : stride <= 192u ? 1u : 0u;
    unsigned v = 0, k, batch = 0;
    for (k = 0; k < PIECES; k += 16u) *(vec_uchar16 *)(batch_of + k) = spu_splats((unsigned char)0);
    while (v < n) {
        unsigned asked = 0;
        const unsigned first = v;
        if (++batch == 256u) { batch = 1; for (k = 0; k < PIECES; k += 16u) *(vec_uchar16 *)(batch_of + k) = spu_splats((unsigned char)0); }
        for (; v < n; v++) {
            const uint32_t idx = ix[v], piece = idx >> sh, tag = (pa->attr + 1u) << 24 | piece, off = (piece << sh) * stride;
            const uint32_t set = (piece + pa->attr * 21u) & (PIECES - 1u);
            if (__builtin_expect(piece_tag[set] != tag, 0)) {
                uint32_t len = stride << sh;
                if (off >= known) { from[v] = (uint32_t)(uintptr_t)piece_none; continue; }
                if (batch_of[set] == batch) break;          /* still needed: these first */
                if (len > known - off) len = known - off;
                piece_skew[set] = (uint16_t)dma_get_window(piece_buf[set], at->array_ea + off, len, TAG_IN);
                piece_tag[set] = tag; asked = 1;
                st_gather++; st_gather_all++; st_gather_odd += ((uint32_t)(at->array_ea + off) & 15u) != 0;
            }
            batch_of[set] = (uint8_t)batch;
            from[v] = (uint32_t)(uintptr_t)(piece_buf[set] + piece_skew[set]) + (idx - (piece << sh)) * stride;
        }
        if (asked) dma_wait(TAG_IN);
        for (k = first; k < v; k++) far_copy[k] = ldu((const uint8_t *)(uintptr_t)from[k]);
    }
    {
        vec_uint4 P = spu_add(spu_splats((uint32_t)(uintptr_t)far_copy), spu_sl(k_0123, 4));
        for (k = 0; k < n; k += 4u) { sptr[k / 4u] = P; P = spu_add(P, spu_splats(64u)); }
    }
}

/* Where attribute `pa` of every corner lies. */
static void find_elements(const SpuVtxJob *j, const PlanAttr *pa, unsigned n)
{
    vec_uint4 *restrict o = sptr;
    unsigned v;
    if (pa->mode == SVM_DIRECT) {
        const vec_uint4 *restrict p = vptr;
        const vec_uint4 add = spu_splats((uint32_t)pa->soff);
        for (v = 0; v < n; v += 16u, p += 4, o += 4) { const vec_uint4 a = p[0], b = p[1], c = p[2], d = p[3]; o[0] = spu_add(a, add); o[1] = spu_add(b, add); o[2] = spu_add(c, add); o[3] = spu_add(d, add); }
    } else if (pa->far) {
        far_elements(j, pa, n);
    } else {
        const vec_uint4 *restrict p = idx_of[pa->slot];
        const vec_uint4 base = spu_splats(pa->base);
        const vec_ushort8 step = (vec_ushort8)spu_splats((uint32_t)pa->stride);
        for (v = 0; v < n; v += 16u, p += 4, o += 4) {
            const vec_uint4 a = spu_mulo((vec_ushort8)p[0], step), b = spu_mulo((vec_ushort8)p[1], step), c = spu_mulo((vec_ushort8)p[2], step), d = spu_mulo((vec_ushort8)p[3], step);
            o[0] = spu_add(a, base); o[1] = spu_add(b, base); o[2] = spu_add(c, base); o[3] = spu_add(d, base);
        }
    }
}

/* Skinning matrices, turned on first use in a job: columns let a corner be
 * three multiply-adds instead of three dot products. */
static vec_float4 skin_pos_cols[64][4];
static vec_float4 skin_nrm_cols[32][3];
static uint8_t    skin_ok[96] __attribute__((aligned(16)));     /* 64 for positions, 32 for normals */

static const vec_uchar16 k_col0 = {0,1,2,3, 16,17,18,19, Z,Z,Z,Z, Z,Z,Z,Z};
static const vec_uchar16 k_col1 = {4,5,6,7, 20,21,22,23, Z,Z,Z,Z, Z,Z,Z,Z};
static const vec_uchar16 k_col2 = {8,9,10,11, 24,25,26,27, Z,Z,Z,Z, Z,Z,Z,Z};
static const vec_uchar16 k_col3 = {12,13,14,15, 28,29,30,31, Z,Z,Z,Z, Z,Z,Z,Z};
static const vec_uchar16 k_put2_0 = {0,1,2,3, 4,5,6,7, 16,17,18,19, Z,Z,Z,Z};
static const vec_uchar16 k_put2_1 = {0,1,2,3, 4,5,6,7, 20,21,22,23, Z,Z,Z,Z};
static const vec_uchar16 k_put2_2 = {0,1,2,3, 4,5,6,7, 24,25,26,27, Z,Z,Z,Z};
static const vec_uchar16 k_put2_3 = {0,1,2,3, 4,5,6,7, 28,29,30,31, Z,Z,Z,Z};

static void transpose3(vec_float4 r0, vec_float4 r1, vec_float4 r2, vec_float4 *c, unsigned ncols)
{
    c[0] = spu_shuffle(spu_shuffle(r0, r1, k_col0), r2, k_put2_0);
    c[1] = spu_shuffle(spu_shuffle(r0, r1, k_col1), r2, k_put2_1);
    c[2] = spu_shuffle(spu_shuffle(r0, r1, k_col2), r2, k_put2_2);
    if (ncols > 3)
        c[3] = spu_shuffle(spu_shuffle(r0, r1, k_col3), r2, k_put2_3);
}
#define LANE(v, i) spu_shuffle(v, v, ((vec_uchar16){(i)*4,(i)*4+1,(i)*4+2,(i)*4+3, (i)*4,(i)*4+1,(i)*4+2,(i)*4+3, (i)*4,(i)*4+1,(i)*4+2,(i)*4+3, (i)*4,(i)*4+1,(i)*4+2,(i)*4+3}))
static void skin(vec_float4 *restrict o, unsigned n, int nrm)
{
    unsigned v;
    if (rec_off > (unsigned)plan_joint || (unsigned)plan_joint >= rec_off + 16u) load_records((unsigned)plan_joint, n);
    for (v = 0; v < n; v++, o += 4) {
        const unsigned i = spu_extract(rec[v], (unsigned)plan_joint - rec_off) & 63u;
        const vec_float4 *c = skin_pos_cols[i];
        const vec_float4 p = o[0];
        if (__builtin_expect(!skin_ok[i], 0)) {
            const vec_float4 *r = (const vec_float4 *)(skin_buf + i * 4u);
            transpose3(r[0], r[1], r[2], skin_pos_cols[i], 4);
            skin_ok[i] = 1;
        }
        o[0] = spu_sel(spu_madd(c[2], LANE(p, 2), spu_madd(c[1], LANE(p, 1), spu_madd(c[0], LANE(p, 0), c[3]))), p, k_white_w);
    }
    if (!nrm) return;
    o -= n * 4u;
    for (v = 0; v < n; v++, o += 4) {
        const unsigned i = spu_extract(rec[v], (unsigned)plan_joint - rec_off) & 31u;
        const vec_float4 *c = skin_nrm_cols[i];
        const vec_float4 p = o[1];
        if (__builtin_expect(!skin_ok[64u + i], 0)) {
            const uint8_t *b = (const uint8_t *)(skin_buf + 0x400u + 3u * i);
            transpose3((vec_float4)ldu(b), (vec_float4)ldu(b + 12), (vec_float4)ldu(b + 24), skin_nrm_cols[i], 3);
            skin_ok[64u + i] = 1;
        }
        o[1] = spu_andc(spu_madd(c[2], LANE(p, 2), spu_madd(c[1], LANE(p, 1), spu_mul(c[0], LANE(p, 0)))), (vec_float4)k_white_w);
    }
}

/* The attributes the corner's record holds, in its order, and what of them is
 * wanted at all. */
static void plan_job(const SpuVtxJob *j)
{
    uint32_t off = 0;
    unsigned a;
    plan_n = 0; plan_joint = -1;
    for (a = 0; a < j->nattrs && j->attr[a].kind != SVA_END; a++) {
        const SpuVtxAttr *at = &j->attr[a];
        PlanAttr *pa = &plan[plan_n];
        const unsigned kind = at->kind;
        if (kind == SVA_PNMTXIDX || kind == SVA_TEXMTXIDX) {
            if (kind == SVA_PNMTXIDX && j->skin_ea) plan_joint = (int)off;
            off += 1u;
            continue;
        }
        if (kind != SVA_COL1 && kind < SVA_TEX0 + 4) {
            pa->kind = (uint8_t)kind; pa->mode = at->mode; pa->fmt = at->fmt; pa->count = at->count;
            pa->soff = (uint16_t)off; pa->stride = at->stride; pa->attr = (uint8_t)a; pa->far = 0;
            pa->slot = (uint8_t)(kind == SVA_POS ? 0 : kind == SVA_NRM ? 1 : kind == SVA_COL0 ? 2 : 3 + kind - SVA_TEX0);
            /* the components are converted from the top of their words */
            pa->scale = spu_splats(frac_scale(at->frac + (at->fmt <= SVF_S8 ? 24u : 16u)));
            if (at->frac + 24u > 31u && at->fmt <= SVF_S16)
                pa->scale = spu_splats(frac_scale(at->frac) * (at->fmt <= SVF_S8 ? 1.0f / 16777216.0f : 1.0f / 65536.0f));
            plan_n++;
        }
        if (at->mode != SVM_DIRECT) off += at->mode == SVM_IDX8 ? 1u : 2u;
        else if (kind == SVA_COL0 || kind == SVA_COL1) off += col_bytes(at->fmt);
        else off += (uint32_t)at->count * fmt_bytes(at->fmt);
    }
}

/* The triangle list a primitive becomes, numbered from `first`. Must match
 * batch_indices (gx_render.c) and batch_index_count exactly: the PPU sizes
 * the draw from the latter before this runs. Each kind repeats after 24
 * numbers but for a step, so three quadwords and three steps say it all;
 * what is written past the end belongs to the next primitive. */
static vec_ushort8 idx_buf[SPU_RUN_MAX_IDX / 8u + 4u] __attribute__((aligned(128)));

static uint32_t emit_indices(uint8_t op, uint32_t first, uint32_t n, uint32_t at)
{
    static const vec_ushort8 base[4][3] = {
        {{0,1,2,3,4,5,6,7}, {8,9,10,11,12,13,14,15}, {16,17,18,19,20,21,22,23}},                /* triangles */
        {{0,1,2, 2,1,3, 2,3}, {4, 4,3,5, 4,5,6, 6}, {5,7, 6,7,8, 8,7,9}},                       /* strip */
        {{0,1,2, 0,2,3, 0,3}, {4, 0,4,5, 0,5,6, 0}, {6,7, 0,7,8, 0,8,9}},                       /* fan */
        {{0,1,2,0,2,3, 4,5}, {6,4,6,7, 8,9,10,8}, {10,11, 12,13,14,12,14,15}}};                 /* quads */
    static const vec_ushort8 step[4][3] = {
        {{24,24,24,24,24,24,24,24}, {24,24,24,24,24,24,24,24}, {24,24,24,24,24,24,24,24}},
        {{8,8,8,8,8,8,8,8}, {8,8,8,8,8,8,8,8}, {8,8,8,8,8,8,8,8}},
        {{0,8,8,0,8,8,0,8}, {8,0,8,8,0,8,8,0}, {8,8,0,8,8,0,8,8}},
        {{16,16,16,16,16,16,16,16}, {16,16,16,16,16,16,16,16}, {16,16,16,16,16,16,16,16}}};
    const vec_ushort8 *b, *st;
    vec_ushort8 *o = idx_buf + (at >> 3), q0, q1, q2, s0, s1, s2, last;
    const int m = -(int)((at & 7u) * 2u);
    const vec_ushort8 keep = (vec_ushort8)spu_rlmaskqwbyte(spu_splats(0xFFFFFFFFu), m);     /* from where on it is ours */
    uint32_t need, left;
    unsigned kind;
    switch (op & 0xF8u) {
    case 0x90: need = n / 3u * 3u; kind = 0; break;
    case 0x98: need = n >= 3u ? (n - 2u) * 3u : 0u; kind = 1; break;
    case 0xA0: need = n >= 3u ? (n - 2u) * 3u : 0u; kind = 2; break;
    case 0x80: case 0x88: need = n / 4u * 6u; kind = 3; break;
    default: return at;
    }
    if (!need || at + need > SPU_RUN_MAX_IDX)
        return at;
    b = base[kind]; st = step[kind];
    q0 = spu_add(b[0], spu_splats((unsigned short)first)); q1 = spu_add(b[1], spu_splats((unsigned short)first)); q2 = spu_add(b[2], spu_splats((unsigned short)first));
    s0 = st[0]; s1 = st[1]; s2 = st[2];
    last = *o;
    for (left = need + 23u; left >= 24u; left -= 24u) {
        const vec_ushort8 r0 = spu_rlqwbyte(q0, m), r1 = spu_rlqwbyte(q1, m), r2 = spu_rlqwbyte(q2, m);
        o[0] = spu_sel(last, r0, keep); o[1] = spu_sel(r0, r1, keep); o[2] = spu_sel(r1, r2, keep);
        last = r2; o += 3;
        q0 = spu_add(q0, s0); q1 = spu_add(q1, s1); q2 = spu_add(q2, s2);
    }
    *o = last;
    return at + need;
}

/* A job's primitives in stream order: one headerless primitive for a plain
 * job, `prims` commands for a run. NOP padding between commands is skipped. */
typedef struct {
    const uint8_t *sb, *vp;
    uint32_t pos, bytes, left, n, vsize, run;
    uint8_t  op;
} PrimWalk;

static void walk_init(PrimWalk *w, const SpuVtxJob *j, const uint8_t *sb)
{
    w->sb = sb; w->pos = 0; w->n = 0; w->vsize = j->vert_size;
    w->run = (j->flags & SPU_JOB_RUN) != 0;
    w->bytes = j->stream_bytes; w->left = w->run ? j->prims : 1u;
}
static int walk_next(PrimWalk *w, const SpuVtxJob *j)
{
    if (!w->left) return 0;
    w->left--;
    if (!w->run) { w->vp = w->sb; w->n = j->vert_count; w->op = 0; return 1; }
    while (w->pos < w->bytes && w->sb[w->pos] == 0) w->pos++;
    if (w->pos + 3u > w->bytes) { w->left = 0; return 0; }
    w->op = w->sb[w->pos];
    w->n  = rd16(w->sb + w->pos + 1);
    w->vp = w->sb + w->pos + 3;
    w->pos += 3u + w->n * w->vsize;
    if (w->pos > w->bytes) { w->left = 0; w->n = 0; return 0; }
    return 1;
}

/* The addresses of the next corners' records, at most CHUNK. With `list` the
 * triangle list too. Never more corners than the PPU reserved, whatever the
 * stream says by the time it is read: the indices stay inside the draw and
 * the output inside its reservation. */
static uint32_t s_nidx;
static unsigned walk_corners(PrimWalk *w, const SpuVtxJob *j, uint32_t done, int list)
{
    const uint32_t most = j->vert_count - done < CHUNK ? j->vert_count - done : CHUNK;
    const vec_uint4 four = spu_splats((uint32_t)j->vert_size * 4u);
    const vec_uint4 ramp = spu_mulo((vec_ushort8)k_0123, (vec_ushort8)spu_splats((uint32_t)j->vert_size));
    uint32_t at = 0;
    while (at < most) {
        uint32_t n, k;
        if (!w->n) {
            if (!walk_next(w, j)) break;
            if (w->n > j->vert_count - done - at) w->n = j->vert_count - done - at;
            if (list && w->run) s_nidx = emit_indices(w->op, j->idx_first + done + at, w->n, s_nidx);
            if (!w->n) continue;
        }
        n = w->n < most - at ? w->n : most - at;
        {
            const int m = -(int)((at & 3u) * 4u);
            const vec_uint4 keep = spu_rlmaskqwbyte(spu_splats(0xFFFFFFFFu), m);
            vec_uint4 *o = vptr + (at >> 2), q = spu_add(spu_splats((uint32_t)(uintptr_t)w->vp), ramp), last = *o;
            for (k = n + 3u; k >= 4u; k -= 4u) {
                const vec_uint4 r = spu_rlqwbyte(q, m);
                *o++ = spu_sel(last, r, keep);
                last = r; q = spu_add(q, four);
            }
            if (at & 3u) *o = last;
        }
        w->vp += n * w->vsize; w->n -= n; at += n;
    }
    if (at & 3u) {                      /* the last group is filled up with the last corner */
        const vec_uint4 q = vptr[at >> 2];
        const vec_uint4 rest = spu_rlmaskqwbyte(spu_splats(0xFFFFFFFFu), -(int)((at & 3u) * 4u));
        vptr[at >> 2] = spu_sel(q, spu_splats(((const uint32_t *)vptr)[at - 1u]), rest);
    }
    rec_off = ~0u;
    return at;
}
/* Every index of these corners; the lowest and highest of each attribute. */
static vec_uint4 s_low[7], s_high[7];
static void walk_indices(unsigned n)
{
    unsigned a;
    if (plan_joint >= 0 || (plan_n && plan[0].mode != SVM_DIRECT)) load_records(0, n);
    for (a = 0; a < plan_n; a++)
        if (plan[a].mode != SVM_DIRECT)
            read_indices(idx_of[plan[a].slot], plan[a].soff, plan[a].mode, n, &s_low[plan[a].slot], &s_high[plan[a].slot]);
}

static void do_corners(const SpuVtxJob *j, vec_float4 *o, unsigned n)
{
    const unsigned eights = (n + 7u) / 8u;
    const vec_uint4 none = spu_splats(0u);
    unsigned a, have = 0;
    for (a = 0; a < plan_n; a++) {
        const PlanAttr *pa = &plan[a];
        find_elements(j, pa, n);
        switch (pa->slot) {
        case 0: convert_attr(o, eights, pa, k_white_w, 0, 0); break;
        case 1: convert_attr(o + 1, eights, pa, none, 0, 0); break;
        case 2:
            if (!(have & 1u)) { fill(o, n, (vec_float4)k_white_w); have |= 1u; }
            colours(o, n, pa->fmt); break;
        case 3: convert_attr(o + 2, eights, pa, none, 0, (have & 16u) != 0); break;
        case 4: convert_attr(o + 2, eights, pa, none, 1, (have & 8u) != 0); break;
        case 5: convert_attr(o + 3, eights, pa, none, 0, (have & 64u) != 0); break;
        default: convert_attr(o + 3, eights, pa, none, 1, (have & 32u) != 0); break;
        }
        have |= 1u << pa->slot;
    }
    if (!(have & 1u)) fill(o, n, (vec_float4)k_white_w);
    if (!(have & 2u)) fill(o + 1, n, ((vec_float4){0.0f, 0.0f, 1.0f, 0.0f}));
    if (!(have & 24u)) fill(o + 2, n, (vec_float4)none);
    if (!(have & 96u)) fill(o + 3, n, (vec_float4)none);
    if (plan_joint >= 0) skin(o, n, (have & 2u) != 0);
}

static void run_job(const SpuVtxJob *j)
{
    const int run = (j->flags & SPU_JOB_RUN) != 0;
    const int scan = (j->flags & SPU_JOB_SCAN) != 0;
    uint32_t win_used = 0, stream_skew, stream_len, done = 0;
    unsigned a, n, far = 0, off_;
    PrimWalk w;

    stream_len = run ? j->stream_bytes : (uint32_t)j->vert_count * j->vert_size;
    if (stream_len > sizeof stream_buf - 128u)
        stream_len = sizeof stream_buf - 128u;
    stream_skew = dma_get_window(stream_buf, j->stream_ea, stream_len, TAG_IN);
    if (j->skin_ea)
        dma_get(skin_buf, j->skin_ea, SPU_SKIN_BYTES, TAG_IN);
    plan_job(j);
    for (a = 0; a < 7u; a++) { s_low[a] = spu_splats(0xFFFFFFFFu); s_high[a] = spu_splats(0u); }
    for (a = 0; a < 96u; a += 16u) *(vec_uchar16 *)(skin_ok + a) = spu_splats((unsigned char)0);

    /* The indices live in the vertex stream, so that has to land first. Which
     * elements of each array they reach is worked out here, not by the PPE,
     * which is the side that is short of time. */
    dma_wait(TAG_IN);
    walk_init(&w, j, stream_buf + stream_skew);
    s_nidx = 0;
    n = walk_corners(&w, j, 0, 1);
    if (n) walk_indices(n);
    if (scan && j->vert_count > CHUNK) {        /* the rest of a long one, to look only */
        PrimWalk l = w;
        uint32_t at = n, more;
        while (at < j->vert_count && (more = walk_corners(&l, j, at, 0)) != 0) { walk_indices(more); at += more; }
        walk_init(&w, j, stream_buf + stream_skew);
        s_nidx = 0;
        n = walk_corners(&w, j, 0, 1);
        walk_indices(n);
    }
    for (a = 0; a < plan_n; a++) {
        PlanAttr *pa = &plan[a];
        const SpuVtxAttr *at = &j->attr[pa->attr];
        uint32_t mn, span, need, off, skew;
        if (pa->mode == SVM_DIRECT) continue;
        if (scan) {
            const uint32_t *lo = (const uint32_t *)&s_low[pa->slot], *hi = (const uint32_t *)&s_high[pa->slot];
            uint32_t mx = hi[0], k;
            mn = lo[0];
            for (k = 1; k < 4u; k++) { if (lo[k] < mn) mn = lo[k]; if (hi[k] > mx) mx = hi[k]; }
            if (mn > mx) continue;              /* no corners at all */
            span = (mx - mn + 1u) * at->stride;
            off  = mn * at->stride;
        } else { mn = at->base_idx; span = j->window_len[pa->attr]; off = 0; }
        need = ((uint32_t)((at->array_ea + off) & 127u) + span + 127u) & ~127u;
        /* Only fetch what the PPU vouched for, and only if it fits. */
        if (off + span > j->window_len[pa->attr] || win_used + need > SPU_VTX_MAX_WINDOW) {
            pa->far = 1; st_gjobs++;
            if (!far++) for (off = 0; off < PIECES; off += 4u) *(vec_uint4 *)(piece_tag + off) = spu_splats(0u);
            continue;
        }
        skew = dma_get_window(window_buf + win_used, at->array_ea + off, span, TAG_IN);
        pa->base = (uint32_t)(uintptr_t)window_buf + win_used + skew - mn * at->stride;
        win_used += need;
    }
    if (win_used) dma_wait(TAG_IN);

    /* Output goes out in chunks: 256 corners are a multiple of 128 bytes, so
     * every chunk after the first starts DMA-aligned. dest_ea is 16-aligned
     * and its reservation a whole number of vertex PAIRS (spu_vtx_reserve). */
    while (n) {
        do_corners(j, (vec_float4 *)out_buf, n);
        dma_put(out_buf, j->dest_ea + (uint64_t)done * SPU_RV_BYTES, n * SPU_RV_BYTES, TAG_OUT);
        done += n;
        if (done >= j->vert_count) break;
        dma_wait(TAG_OUT);
        n = walk_corners(&w, j, done, 1);
        if (n) walk_indices(n);
    }
    if (run) {
        /* A short list is padded with degenerate triangles up to what
         * the PPU already told the RSX to draw. */
        const uint32_t want = j->nidx < SPU_RUN_MAX_IDX ? j->nidx : SPU_RUN_MAX_IDX;
        if (s_nidx < want) {
            const vec_ushort8 v = spu_splats((unsigned short)j->idx_first);   /* degenerate */
            vec_ushort8 *o = idx_buf + (s_nidx >> 3);
            *o = spu_sel(*o, v, (vec_ushort8)spu_rlmaskqwbyte(spu_splats(0xFFFFFFFFu), -(int)((s_nidx & 7u) * 2u)));
            for (off_ = (s_nidx >> 3) + 1u; off_ < (want + 7u) >> 3; off_++) idx_buf[off_] = v;
        }
        s_nidx = want;                /* the reservation's size */
        if (s_nidx)
            dma_put(idx_buf, j->idx_ea, (s_nidx * 2u + 15u) & ~15u, TAG_OUT);
    }
    dma_wait(TAG_OUT);
}

int main(uint64_t arg1, uint64_t arg2, uint64_t arg3, uint64_t arg4)
{
    uint32_t next, sleeps = 0, idle_from, told_bad = 0;
    (void)arg3; (void)arg4;
    g_ring = arg1;                     /* sysSpuThreadArgument.arg0 */
    g_id   = (uint32_t)arg2;           /* consumer index, 0..nspu-1        */

    spu_write_decrementer(0xFFFFFFFFu); /* free-running, for the accounting */

    /* The consumer count is written by the PPU before the group starts, so a
     * single image serves any number of SPUs and the count stays a runtime
     * choice. Clamp: a zero here would make the stride zero and spin forever
     * on one job. */
    g_nspu = fetch(SPU_OFF_NSPU);
    if (g_nspu == 0 || g_nspu > SPU_VTX_MAX_SPU) g_nspu = 1;
    if (g_id >= g_nspu) g_id = 0;
    next = g_id;                       /* first job that belongs to me */

    /* Publish my starting position BEFORE the heartbeat.
     *
     * DONE means "the lowest job index I have not finished", so at startup it
     * is my id. Without this it stayed at the memset zero, and a consumer that
     * had not yet been handed any work pinned the PPU's minimum at 0 -- so
     * spu_vtx_join waited for a job that did not exist and burned the whole
     * spin limit (measured: one join, 20,000,001 iterations). Publishing here,
     * before the heartbeat the PPU waits on, means the PPU never observes an
     * unpublished DONE. */
    publish(SPU_OFF_DONE + g_id * SPU_LINE, next);
    publish(SPU_OFF_HB   + g_id * SPU_LINE, 0xC0DE0001u);

    /* HEAD as last read: jobs below it are there to take, and the ring's
     * header need not come over again for each of them. */
    uint32_t head = next, slot = 0, ahead = 0;
    idle_from = dec_now();
    for (;;) {
        uint32_t t_poll = dec_now();
        /* Unsigned compare, so a HEAD that has not yet reached my next slot
         * means idle. HEAD only grows. */
        if ((int32_t)(head - next) <= 0) {
            fetch_hdr();
            if (HDR_U32(SPU_OFF_QUIT)) break;
            head = HDR_U32(SPU_OFF_HEAD);
        }
        if ((int32_t)(head - next) <= 0) {
            st_poll += dec_since(t_poll);
            if (dec_since(idle_from) < SPIN_TICKS) continue;
            /* Say so, make sure the PPU can see it, look once more, sleep.
             * The PPU stores HEAD, syncs and then reads the number, so one of
             * the two always sees the other. A signal that comes after the
             * second look found work only costs one extra look later. */
            *(uint32_t *)line_out = ++sleeps;
            dma_put(line_out, g_ring + SPU_OFF_SLEEP + g_id * SPU_LINE, SPU_LINE, TAG_OUT);
            mfc_sync(TAG_OUT);
            dma_wait(TAG_OUT);
            spu_dsync();
            fetch_hdr();
            head = HDR_U32(SPU_OFF_HEAD);
            if (!HDR_U32(SPU_OFF_QUIT) && (int32_t)(head - next) <= 0)
                (void)spu_read_signal1();
            idle_from = dec_now();
            continue;
        }
        st_poll += dec_since(t_poll);

        {
            uint32_t t_work = dec_now();
            uint32_t d0 = st_dma;
            /* The slot of the job after this one comes over while this one is
             * at work: it was complete before HEAD went past it. */
            if (!ahead)
                dma_get(&jobslot[slot], g_ring + SPU_OFF_SLOTS +
                        (uint64_t)(next & (SPU_VTX_RING - 1u)) * sizeof(SpuVtxJobSlot),
                        sizeof(SpuVtxJobSlot), TAG_NEXT);
            dma_wait(TAG_NEXT);
            ahead = (int32_t)(head - (next + g_nspu)) > 0;
            if (ahead)
                dma_get(&jobslot[slot ^ 1u], g_ring + SPU_OFF_SLOTS +
                        (uint64_t)((next + g_nspu) & (SPU_VTX_RING - 1u)) * sizeof(SpuVtxJobSlot),
                        sizeof(SpuVtxJobSlot), TAG_NEXT);
            run_job(&jobslot[slot].job);
            slot ^= 1u;
            next += g_nspu;            /* skip the slots my peers own */
            publish_done(next);
            st_work += dec_since(t_work);
            st_workdma += st_dma - d0;
        }
        /* Every 256 jobs, not every job: the stats put is itself a round trip
         * and must not become part of what it is measuring. */
        st_jobs++; st_total++;
        if (st_jobs >= 256u || (st_bad && !told_bad)) { told_bad = st_bad; publish_stats(); }
        idle_from = dec_now();
    }
    publish(SPU_OFF_HB + g_id * SPU_LINE, 0xC0DEDEADu);
    spu_thread_exit(0);
    return 0;
}
