/* vram.c — graphics memory, handed out by a list in main memory.
 *
 * PSL1GHT's heap keeps its list inside graphics memory, between the pictures:
 * every step of a search is a read the PPU waits very long for, and the list
 * was found going round in a circle once (a level of 200 textures was loading;
 * the next allocation never came back). Here one big block is taken from that
 * heap at the start and the list of its pieces lives in main memory. A pointer
 * that is given back twice, or never came from here, is refused and told of. */
#define VRAM_ITSELF
#include "vram.h"
#include <rsx/rsx.h>
#include <sys/thread.h>
#include <string.h>
#include "src/common/log.h"

#define PIECES  8192u                   /* used and free ones together */
#define TABLE   16384u                  /* pointer -> piece, a power of two */
#define GRAIN   128u
#define NONE    0xFFFFu

typedef struct {
    uint32_t at, size;                  /* in GRAINs, from the start of the block */
    uint16_t before, after;             /* its neighbours in memory */
    uint16_t fprev, fnext;              /* the list of free pieces; fnext: of spare records too */
    uint8_t  used;
} Piece;

static Piece    s_p[PIECES];
static uint16_t s_table[TABLE], s_free = NONE, s_spare = NONE;
static uint8_t *s_base;
static uint32_t s_grains, s_used, s_n;
static int      s_ready;                /* 1 working, -1 no memory at all */
static volatile int s_lock;

static void lock(void)   { while (__sync_lock_test_and_set(&s_lock, 1)) sysThreadYield(); }
static void unlock(void) { __sync_lock_release(&s_lock); }

static void free_link(uint16_t i)
{
    s_p[i].used = 0; s_p[i].fprev = NONE; s_p[i].fnext = s_free;
    if (s_free != NONE) s_p[s_free].fprev = i;
    s_free = i;
}
static void free_unlink(uint16_t i)
{
    if (s_p[i].fprev != NONE) s_p[s_p[i].fprev].fnext = s_p[i].fnext; else s_free = s_p[i].fnext;
    if (s_p[i].fnext != NONE) s_p[s_p[i].fnext].fprev = s_p[i].fprev;
}
static uint16_t record(void) { uint16_t i = s_spare; if (i != NONE) s_spare = s_p[i].fnext; return i; }
static void record_back(uint16_t i) { s_p[i].fnext = s_spare; s_spare = i; }

/* The table is open: a hole ends a search, so taking one out moves the rest up. */
static uint32_t slot_of(uint32_t at) { return (at * 2654435761u) >> 18; }
static void table_put(uint16_t i) { uint32_t s = slot_of(s_p[i].at); while (s_table[s] != NONE) s = (s + 1u) & (TABLE - 1u); s_table[s] = i; }
static uint16_t table_take(uint32_t at)
{
    uint32_t s = slot_of(at), hole, k;
    uint16_t i;
    while ((i = s_table[s]) != NONE && s_p[i].at != at) s = (s + 1u) & (TABLE - 1u);
    if (i == NONE) return NONE;
    for (hole = s, k = (s + 1u) & (TABLE - 1u); s_table[k] != NONE; k = (k + 1u) & (TABLE - 1u)) {
        const uint32_t home = slot_of(s_p[s_table[k]].at);
        if (((k - home) & (TABLE - 1u)) >= ((k - hole) & (TABLE - 1u))) { s_table[hole] = s_table[k]; hole = k; }
    }
    s_table[hole] = NONE;
    return i;
}

static int begin(void)
{
    uint32_t mb, i;
    for (mb = 255; mb >= 64u && !s_base; mb--) s_base = (uint8_t *)rsxMemalign(1024u * 1024u, mb << 20);
    if (!s_base) { LOG_WARN(LOG_CORE, "vram: no block of graphics memory"); return s_ready = -1; }
    s_grains = ((mb + 1u) << 20) / GRAIN;
    memset(s_table, 0xFF, sizeof s_table);
    for (i = PIECES; i-- > 1u;) record_back((uint16_t)i);
    s_p[0].at = 0; s_p[0].size = s_grains; s_p[0].before = s_p[0].after = NONE;
    free_link(0);
    LOG_INFO(LOG_CORE, "vram: %u MB", (unsigned)(mb + 1u));
    return s_ready = 1;
}

/* Cut piece `i` after `size` grains; the rest becomes a free piece. */
static int cut(uint16_t i, uint32_t size)
{
    const uint16_t r = record();
    if (r == NONE) return 0;
    s_p[r].at = s_p[i].at + size; s_p[r].size = s_p[i].size - size;
    s_p[r].before = i; s_p[r].after = s_p[i].after;
    if (s_p[r].after != NONE) s_p[s_p[r].after].before = r;
    s_p[i].after = r; s_p[i].size = size;
    free_link(r);
    return 1;
}

void *vram_memalign(uint32_t align, uint32_t bytes)
{
    const uint32_t need = bytes / GRAIN + (bytes % GRAIN != 0);
    const uint32_t step = align > GRAIN ? align / GRAIN : 1u;
    uint32_t best_left = 0xFFFFFFFFu, best_skip = 0;
    uint16_t i, best = NONE;
    void *out = NULL;
    if (!need) return NULL;
    lock();
    if (!s_ready) begin();
    if (s_ready > 0) {
        /* The piece that fits closest. The block begins at a whole megabyte. */
        for (i = s_free; i != NONE; i = s_p[i].fnext) {
            const uint32_t skip = (step - s_p[i].at % step) % step;
            if (s_p[i].size >= need && s_p[i].size - need >= skip && s_p[i].size - need < best_left) {
                best = i; best_skip = skip; best_left = s_p[i].size - need;
                if (!best_left) break;
            }
        }
        if (best != NONE && best_skip) {
            if (cut(best, best_skip)) best = s_p[best].after;   /* what is skipped stays free */
            else best = NONE;
        }
        if (best != NONE) {
            if (s_p[best].size > need) (void)cut(best, need);   /* no record left: it gets the lot */
            free_unlink(best);
            s_p[best].used = 1;
            table_put(best);
            s_used += s_p[best].size; s_n++;
            out = s_base + (size_t)s_p[best].at * GRAIN;
        }
    }
    unlock();
    return out;
}

void vram_free(void *ptr)
{
    static unsigned said;
    uint32_t off;
    uint16_t i, k;
    if (!ptr) return;
    lock();
    off = (uint32_t)((uint8_t *)ptr - s_base);
    i = s_ready > 0 && off % GRAIN == 0 && off / GRAIN < s_grains ? table_take(off / GRAIN) : NONE;
    if (i == NONE) {
        unlock();
        if (said < 20u) { said++; LOG_WARN(LOG_CORE, "vram: %p was given back but is not in use (from %p)", ptr, __builtin_return_address(0)); }
        return;
    }
    s_used -= s_p[i].size; s_n--;
    k = s_p[i].after;
    if (k != NONE && !s_p[k].used) {
        free_unlink(k);
        s_p[i].size += s_p[k].size; s_p[i].after = s_p[k].after;
        if (s_p[i].after != NONE) s_p[s_p[i].after].before = i;
        record_back(k);
    }
    k = s_p[i].before;
    if (k != NONE && !s_p[k].used) {
        s_p[k].size += s_p[i].size; s_p[k].after = s_p[i].after;
        if (s_p[k].after != NONE) s_p[s_p[k].after].before = k;
        record_back(i);
    } else {
        free_link(i);
    }
    unlock();
}

void vram_state(uint32_t out[4])
{
    uint32_t most = 0;
    uint16_t i;
    lock();
    for (i = s_free; i != NONE; i = s_p[i].fnext) if (s_p[i].size > most) most = s_p[i].size;
    out[0] = s_used / 8u; out[1] = (s_grains - s_used) / 8u; out[2] = most / 8u; out[3] = s_n;
    unlock();
}
