// What the game needs soon after a place it comes through: another piece of its code, or something that always lies at the same
// address. Written by tools/soon.py from recorded play; nothing in it yet.
#pragma once
#include <cstdint>
namespace game { struct Soon { uint32_t at, what; };
constexpr Soon SOON_CODE[] = {{0, 0}};
constexpr Soon SOON_DATA[] = {{0, 0}};
}
