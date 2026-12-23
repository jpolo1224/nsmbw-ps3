#pragma once
#include <imgui.h>
#include <cstddef>
ImTextureID aurora_imgui_add_texture(uint32_t width, uint32_t height, const void* rgba);
ImTextureID aurora_imgui_add_texture_png(const void* png, size_t bytes, uint32_t* width, uint32_t* height);
