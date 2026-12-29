// again.c: how many pictures a new scene waits for room when the store is full of the last one's shapes (the functions are gx_render.c's and spu_vtx.c's own)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned char u8; typedef unsigned int u32; typedef int s32; typedef unsigned long long u64;
#define SPU_RV_BYTES 64
typedef struct { u32 room_v, room_i, io_off, idx_off, retry; u8 *dst, *idx; int ready; } RunKept;
static RunKept s_kept[4096]; static u32 s_tex_frame = 2000, s_kept_reset; static int s_kept_waiting; static u64 g_kept_full;
static u8 *s_keep; static u32 s_keep_off, s_keep_bytes; u32 g_keep_used;
u32 rsx_fence_done(void) { return s_tex_frame - 2u; }
#include "store.inc"
#include "again.inc"
// a picture of `n` shapes of `v` corners: how many corners had no room. As in run_issue: seen again first, then kept, no more than 16384 corners a picture
static u32 picture(u32 n, u32 v) {
    u32 none = 0, made = 0; s_tex_frame++; kept_picture();
    for (u32 i = 0; i < n; i++) {
        RunKept *e = &s_kept[i];
        if (e->ready) { s_kept_live += v; continue; }
        if (made >= 16384u && !s_kept_waiting) continue;
        if (kept_room(e, v, v)) { e->ready = 1; made += v; } else none += v;
    }
    return none;
}
int main(void) {
    s_keep = malloc(32u << 20); s_keep_end = s_keep_bytes = 32u << 20; s_kept_reset = s_tex_frame;
    for (int i = 0; i < 1000; i++) picture(330, 1400);              // fills the store
    u32 before = (u32)g_kept_full; memset(s_kept, 0, sizeof s_kept);          // another scene: none of it is kept
    s_kept_reset = s_tex_frame - 200u;                              // the store was begun 200 pictures ago, as in the log
    int slow = 0; for (int i = 0; i < 1500; i++) slow += picture(250, 1400) > 100000u;
    printf("a new scene of 350000 corners with the store full: %d slow pictures, begun again %u times\n", slow, (u32)g_kept_full - before);
    u32 b2 = (u32)g_kept_full; for (int i = 0; i < 9000; i++) picture(700, 1400);
    printf("a scene twice as large as the store, 9000 pictures: begun again %u times\n", (u32)g_kept_full - b2);
    return slow > 10 || (u32)g_kept_full - b2 > 20;
}
