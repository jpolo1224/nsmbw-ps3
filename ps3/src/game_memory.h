// The game's memory, by its own addresses
#pragma once
#include <cstdint>
template <typename T = uint32_t> inline T& at(uint32_t a) { return *reinterpret_cast<T*>(uintptr_t(a)); }
inline uint8_t* ram(uint32_t a) { return reinterpret_cast<uint8_t*>(uintptr_t(a)); }
