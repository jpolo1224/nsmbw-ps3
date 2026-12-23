// PS3 version: the game's processor and ours are the same family, so nothing here depends on the host.
#pragma once
#include <atomic>
#include <cstdint>
#define MKW_RESTRICT __restrict
inline constexpr bool MkwStateFreeAbiEnabled(uint32_t) noexcept { return true; }
#define MKW_PPC_FORCE_INLINE __attribute__((always_inline)) inline
#define MKW_PPC_NO_INLINE __attribute__((noinline))
#define MKW_PPC_INTERNAL_CALL
#define MKW_PPC_ALWAYS_INLINE_BODY __attribute__((always_inline))
#define MKW_PPC_COLD __attribute__((cold))
