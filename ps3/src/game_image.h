// The game's code files as the Wii has them in memory: main.dol and the four modules from the player's disc.
// The same code runs on the PS3 and in the tools on a computer.
#pragma once
#include <cstdint>
#include <cstddef>

namespace game {
constexpr uint32_t MEM1 = 0x80000000u, IMAGE_END = 0x80B90000u;  // everything the files fill lies in this range

struct Range { uint32_t from, to; };
struct Module { const char* name; uint32_t base; };
// US revision 2: where the game's own loader puts them
constexpr Module modules[4] = {{"d_profileNP", 0x80768500u}, {"d_basesNP", 0x8076D6C0u}, {"d_enemiesNP", 0x809A2CE0u}, {"d_en_bossNP", 0x80B1C960u}};
constexpr uint32_t ENTRY = 0x80004050u, SDA = 0x8042F680u, SDA2 = 0x80433080u;
// what the start code copies and clears: a table that lies among the code, and has to stay as it is
constexpr Range START_TABLE = {0x80006618u, 0x800066C0u};
// The Wii's processor can turn part of its cache into 16 KB of memory at 0xE0000000. On a PS3 that address is taken, so
// it is ordinary memory (at the end of MEM2, which a Wii keeps for its system software) and the functions that use it get that address.
constexpr uint32_t LOCKED_CACHE = 0x93FF0000u, WII_LOCKED_CACHE = 0xE0000000u;
constexpr Range LOCKED_CACHE_USERS[] = {{0x801AC5D0u, 0x801AC710u}, {0x80250230u, 0x80250D00u}, {0x8025A520u, 0x8025A780u}};
// The game wipes the unused part of its main stack when it sets up threads. What our code and the game's share lies at the
// bottom of that stack (tools/lift/lift.h), so the stack ends above it: the place that makes the address, and the new end.
constexpr uint32_t STACK_END_AT = 0x801B491Cu, STACK_END = 0x80430A3Cu, WII_STACK_END = 0x8042FC3Cu;
// Runs a function with the processor's address translation off. The game only does it to set that translation up, which
// on a PS3 is the console's own business: it returns at once.
constexpr uint32_t REAL_MODE = 0x801B2BC0u;

struct Image {
    uint8_t* mem;          // stands for MEM1
    Range code[8]; int codes = 0;
    Range bss[8]; int bsses = 0;
    // called for every word a module's relocations fill with an address
    void (*pointer)(void* user, uint32_t at, uint32_t value) = nullptr; void* user = nullptr;
    const char* error = nullptr;
};
inline uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
inline uint32_t be16(const uint8_t* p) { return uint32_t(p[0]) << 8 | p[1]; }
inline void put32(uint8_t* p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
inline void put16(uint8_t* p, uint32_t v) { p[0] = v >> 8; p[1] = v; }

uint32_t lz_size(const uint8_t* in, size_t n);                             // 0: not packed this way
bool lz_unpack(const uint8_t* in, size_t n, uint8_t* out, size_t size);
bool load_dol(Image& im, const uint8_t* dol, size_t n);
bool load_modules(Image& im, const uint8_t* const rel[4], const size_t n[4]);  // all four at once: they point at each other
}
