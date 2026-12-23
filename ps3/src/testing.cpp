// For testing: debug/levels.txt has lines such as "1-1 4-1": who enters 1-1 from the map plays 4-1. The numbers are those
// of the disc's files. It is read at every start of a level, so it can be changed while the game runs. The same as the PC
// port's NSMBW_DEBUG_WARP.
#include "ps3_runtime.h"
#include "memory.h"
#include "nsmbw_va.h"
#include <cstdio>

extern uint32_t g_ps3Scene;
extern "C" void ps3_test_levels() {  // once a picture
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
