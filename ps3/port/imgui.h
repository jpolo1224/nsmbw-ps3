// The few drawing calls the PC port's menus use, drawn by ps3/src/overlay.cpp with the game's own graphics commands.
#pragma once
#include <cstdint>
struct ImVec2 { float x = 0, y = 0; constexpr ImVec2() = default; constexpr ImVec2(float a, float b) : x(a), y(b) {} };
using ImTextureID = uint32_t;
using ImDrawIdx = uint16_t;
using ImU32 = uint32_t;
#define IM_COL32_A_SHIFT 0
#define IM_COL32_A_MASK 0xFFu
#define IM_COL32(R, G, B, A) (ImU32(R) << 24 | ImU32(G) << 16 | ImU32(B) << 8 | ImU32(A))
#define IM_COL32_WHITE 0xFFFFFFFFu
struct ImDrawVert { ImVec2 pos, uv; ImU32 col; };
struct ImDrawList {
    enum { MOST = 2700 * 4 };
    struct Verts { ImDrawVert* data; int Size = 0; ImDrawVert& operator[](int i) { return data[i]; } } VtxBuffer;
    unsigned _VtxCurrentIdx = 0;
    void PushTextureID(ImTextureID t);
    void PopTextureID();
    void PrimReserve(int, int) {}
    void PrimWriteIdx(ImDrawIdx) {}
    void PrimWriteVtx(ImVec2 p, ImVec2 uv, ImU32 c);
    void AddRectFilled(ImVec2 a, ImVec2 b, ImU32 c, float = 0, int = 0) { AddRectFilledMultiColor(a, b, c, c, c, c); }
    void AddRectFilledMultiColor(ImVec2 a, ImVec2 b, ImU32 upLeft, ImU32 upRight, ImU32 downRight, ImU32 downLeft);
    void AddImage(ImTextureID t, ImVec2 a, ImVec2 b, ImVec2 u0 = {0, 0}, ImVec2 u1 = {1, 1}, ImU32 c = 0xFFFFFFFFu);
    void AddTriangleFilled(ImVec2 a, ImVec2 b, ImVec2 c, ImU32 col);
    void AddTriangle(ImVec2 a, ImVec2 b, ImVec2 c, ImU32 col, float thick = 1);
    void AddLine(ImVec2 a, ImVec2 b, ImU32 col, float thick = 1);
    void AddCircleFilled(ImVec2 at, float radius, ImU32 col, int = 0);
    void AddCircle(ImVec2 at, float radius, ImU32 col, int = 0, float thick = 1);
};
struct ImGuiIO { ImVec2 DisplaySize{1280, 720}, MousePos{-1, -1}; float DeltaTime = 1.0f / 60; };
namespace ImGui {
ImDrawList* GetForegroundDrawList();
ImGuiIO& GetIO();
double GetTime();
}
