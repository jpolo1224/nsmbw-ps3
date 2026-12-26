// For testing: debug/levels.txt has lines such as "1-1 4-1": who enters 1-1 from the map plays 4-1. The numbers are those
// of the disc's files. It is read at every start of a level, so it can be changed while the game runs. The same as the PC
// port's NSMBW_DEBUG_WARP.
#include "ps3_runtime.h"
#include "memory.h"
#include "abi_bridge.h"
#include "nsmbw_va.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <ppu-lv2.h>

extern uint32_t g_ps3Scene;

// debug/effect.txt has names of the game's effects, each with a number of pictures: "Wm_ob_starcoinget 20" plays that one
// where Mario is every 20 pictures of a level, for finding out what an effect costs. "starcoin 150" gives him a star coin
static void testEffects() {
    static struct { char name[48]; unsigned every; } s_list[8];
    static int s_count = -1; static unsigned s_picture;
    if (g_ps3Scene != 5) { s_count = -1; s_picture = 0; return; }
    if (s_count < 0) {
        s_count = 0;
        if (FILE* f = std::fopen(PS3_USRDIR "/debug/effect.txt", "r")) {
            while (s_count < 8 && std::fscanf(f, "%47s %u", s_list[s_count].name, &s_list[s_count].every) == 2) s_count++;
            std::fclose(f);
            ps3_log("[test] %d effects are played over and over\n", s_count);
        }
    }
    if (!s_count || !(++s_picture / 1200 & 1)) return;  // twenty seconds without, twenty with
    CpuContext* c = CurrentCpuContext(); if (!c) return;
    const CpuContext saved = *c;
    c->gpr[3] = 0; InvokeIndirectCpu(NSMBW_VA(0x8005F900u), c);  // the first player
    const uint32_t player = c->gpr[3];
    for (int i = 0; i < s_count && player; i++) {
        if (!s_list[i].every || s_picture % s_list[i].every) continue;
        const uint32_t at = 0x80001800u + 64 * i;  // the Wii's own programs leave this unused
        for (int k = 0; k < 48; k++) Memory::Write8(at + k, uint8_t(s_list[i].name[k]));
        *c = saved;
        if (!std::strcmp(s_list[i].name, "starcoin")) {
            for (int k = 0; k < 3; k++) {  // a coin's place is its corner, his is between his feet
                float v; uint32_t w = Memory::Read32(player + 0xAC + 4 * k); std::memcpy(&v, &w, 4);
                v += k == 0 ? -12.0f : k == 1 ? 24.0f : 0.0f; std::memcpy(&w, &v, 4); Memory::Write32(at + 48 + 4 * k, w);
            }
            c->gpr[3] = 61; c->gpr[4] = 0; c->gpr[5] = at + 48; c->gpr[6] = 0; c->gpr[7] = 0;
            InvokeIndirectCpu(NSMBW_VA(0x80064610u), c);  // dActor_c::construct
            continue;
        }
        c->gpr[3] = at; c->gpr[4] = 0; c->gpr[5] = player + 0xAC; c->gpr[6] = 0; c->gpr[7] = 0;
        InvokeIndirectCpu(0x8016C890u, c);  // mEf::createEffect
    }
    *c = saved;
}
// Main memory that can still be had, in KB: what the system has left, and what lies free in the program's own part
void ps3_free_memory(unsigned* system, unsigned* own) {
    volatile struct { uint32_t total, available; } info = {0, 0}; lv2syscall1(352, uint64_t(uintptr_t(&info)));
    *system = unsigned(info.available >> 10); *own = unsigned(mallinfo().fordblks) >> 10;
}
// debug/main.txt: the KB of main memory to leave in one piece. Read every ten seconds, the rest is taken once
static void testMemory() {
    static unsigned s_picture; static bool done;
    if (done || ++s_picture % 600) return;
    FILE* f = std::fopen(PS3_USRDIR "/debug/main.txt", "r"); if (!f) return;
    unsigned leave = 0, took = 0;
    if (std::fscanf(f, "%u", &leave) == 1 && leave) {
        void* kept = std::malloc(size_t(leave) << 10);
        for (size_t size = 1u << 20; kept && size >= 16384; size >>= 1) while (void* m = std::malloc(size)) { *static_cast<volatile char*>(m) = 1; took += unsigned(size >> 10); }
        std::free(kept); done = true;
        ps3_log("[test] %u KB of main memory taken, %u left in one piece\n", took, kept ? leave : 0);
    }
    std::fclose(f);
}
extern "C" void ps3_test_levels() {  // once a picture
    testEffects();
    testMemory();
    static bool done;
    uint32_t next = 0; Memory::TryRead32(NSMBW_VA(0x80428A40u), next); next >>= 16;
    if (g_ps3Scene != 3 || next != 7) { if (g_ps3Scene == 3) done = false; return; }  // from the map (3) to a level's title card (7)
    if (done) return;
    done = true;
    FILE* f = std::fopen(PS3_USRDIR "/debug/levels.txt", "r"); if (!f) return;
    const uint32_t info = NSMBW_VA(0x80315E90u);
    const int world = Memory::Read8(info + 12) + 1, level = Memory::Read8(info + 13) + 1;
    for (int a, b, w, l; std::fscanf(f, "%d-%d %d-%d", &a, &b, &w, &l) == 4;) {
        if (a != world || b != level) continue;
        Memory::Write8(info + 5, 0); Memory::Write8(info + 6, 0);
        for (uint32_t i = 12; i < 16; i += 2) { Memory::Write8(info + i, uint8_t(w - 1)); Memory::Write8(info + i + 1, uint8_t(l - 1)); }
        ps3_log("[test] %d-%d is now %d-%d\n", a, b, w, l);
        break;
    }
    std::fclose(f);
}
