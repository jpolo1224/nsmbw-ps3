#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned char u8; typedef unsigned int u32;
static u8 *s_keep; static u32 s_keep_off = 0xc00000, s_keep_bytes = 32u << 20; u32 g_keep_used;
#include "keep.inc"
#define G (32u << 20 >> 7)
static u32 gen[G];
int main(void) {
    u32 got = 0, seed, bad = 0, runs = 0, lo = ~0u, hi = 0, wrong = 0; s_keep = malloc(s_keep_bytes); s_keep_end = s_keep_bytes; u32 lot = 5;
    for (seed = 1; seed <= 300; seed++) { u32 k, wait = 0; srand(seed);
        for (k = 0; k < 20000; k++) { u32 b = 200 + rand() % 30000, off, i; u8 *p;
            if (wait && k % 40 == 0) wait--;
            p = spu_vtx_keep_alloc(b, &off, !wait); runs++;
            if (!p) { if (!wait) { spu_vtx_keep_reset(); lot++; wait = 2 + rand() % 2; } continue; }
            got++; if (off != 0xc00000 + (u32)(p - s_keep) || (u32)(p - s_keep) + b > s_keep_bytes) wrong++;
            for (i = (p - s_keep) >> 7; i <= ((p - s_keep) + b - 1) >> 7; i++) {
                if (gen[i] == lot) wrong++;                       /* twice in one lot */
                if (wait && gen[i] == lot - 1) { bad++; if (off < lo) lo = off; if (off > hi) hi = off; }   /* the RSX still reads it */
                gen[i] = lot; } } }
    printf("keep: %u requests, %u lots, %u lines written over while still read (%08x to %08x), %u other errors\n", runs, lot, bad, bad ? lo : 0, hi, wrong); return 0; }
