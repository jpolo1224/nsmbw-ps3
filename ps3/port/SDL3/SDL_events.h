// The PS3 has no SDL: only the names the port's headers mention.
#pragma once
#include <cstdint>
struct SDL_Window;
union SDL_Event { uint32_t type; };
