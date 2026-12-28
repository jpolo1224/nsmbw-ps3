// The game's Wii code (32-bit PowerPC) as code the PS3 (64-bit PowerPC) runs. See lift.cpp.
#pragma once
#include "../../ps3/src/game_image.h"
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

// The forms of packed numbers (GQR 0 to 7). 0: floats, 4: 8 bits, 5: 16 bits, 6 and 7: with a sign.
// This game sets each once and never changes it; ps3/src/runtime.cpp says so if it does.
constexpr uint32_t packed_fixed[8] = {0, ~0u, 0x00040004u, 0x00050005u, 0x00060006u, 0x00070007u, 0x05070507u, 0x08070807u};  // ~0: not known everywhere

// The block the game's code and ours share. It lies at the far end of the main thread's stack, in reach of r13.
constexpr uint32_t CODE_AT = 0x10280u;        // where the game's code begins in our program (tools/link.sh looks whether it does)
namespace ctx {
constexpr uint32_t AT = 0x8042FD00u, SIZE = 0xD00;
constexpr int BASE = int(AT - game::R13);
constexpr int PS1 = BASE, SPILL = BASE + 0x100, LR = BASE + 0x120, HLE = BASE + 0x128, TRAP = BASE + 0x12C, FIFO = BASE + 0x130, MSR = BASE + 0x134, ONE = BASE + 0x138, HOST_SP = BASE + 0x13C, HOST_TOC = BASE + 0x140, HOST_TLS = BASE + 0x144, T0 = BASE + 0x148, T1 = BASE + 0x150, PEND = BASE + 0x158, LIMIT = BASE + 0x160, SCALE = BASE + 0x180, UPSCALE = BASE + 0x1C0 /* 16 floats each: 1 / 2^n, 2^n */, SPR = BASE + 0x200, DYN = BASE + 0x3C0 /* per format: 1 / 2^n, 2^n */;
}
namespace ctx { constexpr int FLOATS = BASE + 0x680; }  // 16 on their way to the graphics fifo
namespace ctx { constexpr int DATE = BASE + 0x64C; }  // added to the upper half of the clock: a Wii's menu sets it to the time since 2000
namespace ctx { constexpr int FAST = BASE + 0x648; }  // where ps3_fast_entry lies (glue.S)
constexpr int SDA2_OFF = int(game::SDA2 - game::R13), SDA_OFF = int(game::SDA - game::R13);

constexpr int scale_slot(int s) { return s >= 1 && s <= 15 ? s : -1; }  // SCALE holds 1/2, 1/4, ... at 4 * s

uint32_t g_moves(uint32_t w, bool sets);  // the whole-number registers an instruction reads, or sets (~0: not known which it reads)
struct Lift {
    std::vector<uint8_t> mem;                 // the image, from MEM1
    game::Image im;
    std::set<uint32_t> entries;               // reached from elsewhere: nothing is known about the registers there
    std::map<uint32_t, int> fast;             // small functions of ours that need no context (game::FAST)
    std::map<uint32_t, int> waits;            // places of a loop where our code is called first
    std::map<uint32_t, int> soft;             // of these, the ones called only when something waits
    std::map<uint32_t, int> hle;              // our own functions, by the game's address
    struct Op { uint32_t w; uint32_t to; uint8_t kind; };  // kind 0: as it is, 1: b/bl, 2: bc, 3 and 4: the upper and lower half of where the code for .to lies
    struct Ins { uint32_t at, w; uint32_t first; uint16_t n; bool leader, wide; uint32_t host; };
    std::vector<Ins> ins; std::vector<Op> ops; std::vector<uint32_t> out;
    std::multimap<uint32_t, std::pair<uint32_t, bool>> soon;      // places that ask for a piece of code (true) or for something at a fixed address
    std::map<uint32_t, std::vector<int>> ahead;   // loads that ask for something else as well, so and so far from what they load
    std::set<uint32_t> often;                 // where pieces begin that ran in recorded play: they stand together, all others behind them
    std::vector<char> whole;                  // per instruction of the game: ours has done it and all before it, and nothing that comes later (order.cpp)
    std::vector<int> by, from;                // which instruction of the game each of `ops` and of `out` stands for
    std::vector<int32_t> index;               // by (address - MEM1) / 4
    struct Trap { uint32_t at, w; }; std::vector<Trap> traps;
    std::map<int, int> spr;                   // special registers kept in the shared block
    std::map<std::string, int> count; std::map<std::string, std::vector<uint32_t>> odd;
    std::set<uint32_t> hardware;              // instructions that touch the Wii's hardware or its uncached view of memory, which we stand in for
    std::set<uint32_t> keeps;                 // the game's variables that hold the address of a hardware register
    std::vector<uint32_t> flive;               // per instruction: the floats still needed after it; others may hold something of ours
    std::vector<uint32_t> glive, stays;       // the same for whole-number registers; what a function leaves alone for its caller
    std::vector<char> given;                  // where printf and the like put away what they may have been given
    uint32_t after_call = 0, after_call2 = 0;  // floats (and second halves) that some code reads after a call, besides those a function has to keep
    std::vector<uint8_t> save;                // per instruction: part of saving or restoring a whole float register
    bool load(const std::string& disc);
    void run();
    int at(uint32_t a) const { return a < game::MEM1 || a >= game::IMAGE_END ? -1 : index[(a - game::MEM1) >> 2]; }
};
uint32_t f_writes(uint32_t w);  // which floats an instruction of the game sets
struct D { unsigned op, d, a, b, c, x, rc; int imm; D(uint32_t w) : op(w >> 26), d(w >> 21 & 31), a(w >> 16 & 31), b(w >> 11 & 31), c(w >> 6 & 31), x(w >> 1 & 0x3FF), rc(w & 1), imm(int16_t(w)) {} };
bool reorder(std::vector<Lift::Op*>& row, std::vector<int>& to);  // order.cpp
