// Where the game calls through a pointer and nearly always comes to the same function: two addresses each.
#pragma once
#include <cstdint>
namespace game { struct Usual { uint32_t at, to; }; constexpr Usual USUAL[] = {{0, 0}}; }
