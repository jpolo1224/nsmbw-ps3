// PS3 version: the game sets the real FPSCR itself.
#pragma once
#include "ppc_isa_config.h"
inline void MkwApplyHostNiMode(uint32_t) noexcept {}
inline void MkwRestoreHostMxcsr(uint32_t) noexcept {}
