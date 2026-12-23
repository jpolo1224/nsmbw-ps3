// What the port draws over the game's picture: its menu, counters and timer. The PC port's drawing code runs as it is and
// ends in the lists below; the graphics thread draws the newest one with the same commands the game itself uses, right
// before the finished picture is copied out, and puts the game's own state back afterwards.
#include "overlay.h"
#include "ps3_runtime.h"
#include "gx_front.h"
#include <aurora/imgui.h>
#include "nsmbw_menu_art.h"
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <tuple>
#include <vector>
#include <zlib.h>

struct GxSink {  // ps3/gx/src/platform/ps3/renderer_glue.c
    void* ctx;
    void (*load_cp)(void*, uint8_t, uint32_t);
    void (*load_xf)(void*, uint16_t, const uint32_t*, unsigned);
    void (*load_bp)(void*, uint32_t);
    void (*load_index)(void*, uint8_t, uint16_t, uint16_t, uint8_t);
    void (*draw)(void*, uint8_t, unsigned, uint16_t, const uint8_t*, uint32_t);
    void (*present)(void*, uint32_t, uint32_t, uint32_t, bool);
    void (*idle)(void*);
    void (*ram_written)(void*, uint32_t, uint32_t);
    void (*start)(void*);
    void (*draw_run)(void*, unsigned, const uint8_t*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
};
extern "C" const GxSink* mkw_renderer_sink();
extern "C" void gx_overlay_begin(uint32_t* copyFrom, uint32_t* copySize);
extern "C" void gx_overlay_end(void);

namespace {
// Behind the ring the game's commands go through (gx_front.cpp), where the renderer reads corners and textures from
constexpr uint32_t CORNERS = 0x9C280000u, LIST_BYTES = 384u << 10, TEXTURES = 0x9C400000u, TEXTURES_END = 0x9C600000u;
enum { LISTS = 4 };
struct Corner { int16_t x, y; uint32_t color; uint16_t u, v; };  // the graphics chip reads it like this
static_assert(sizeof(Corner) == 12);
struct Texture { uint32_t at; uint16_t w, h; uint32_t format, black, white; };
struct Batch { uint32_t texture, first, count; };
struct List { Batch batch[1024]; uint32_t batches; };

std::vector<Texture> s_textures(1);  // 0: no texture
uint32_t s_free = TEXTURES;
std::vector<ImDrawVert> s_corners;
ImDrawList s_draw;
ImTextureID s_texture;
std::vector<Batch> s_batches;
List s_list[LISTS];
Texture s_known[512];  // the graphics thread's copy: a vector may move
std::atomic<int> s_newest{-1}, s_playing{-1}, s_before{-1};
double s_time;

uint32_t bytesOf(uint32_t format, uint32_t w, uint32_t h) {
    const uint32_t bw = format == 0 || format == 14 ? 8 : format == 1 || format == 2 ? 8 : 4, bh = format == 0 || format == 14 ? 8 : 4;
    return (w + bw - 1) / bw * ((h + bh - 1) / bh) * (format == 6 ? 64 : 32);
}
uint8_t* room(uint32_t bytes, uint32_t& at) {
    bytes = (bytes + 31) & ~31u;
    if (s_free + bytes > TEXTURES_END) { static bool said; if (!said) { said = true; ps3_log("[menu] no room for a texture of %u bytes\n", bytes); } return nullptr; }
    at = s_free; s_free += bytes;
    return reinterpret_cast<uint8_t*>(uintptr_t(at));
}
ImTextureID add(const Texture& t) {
    if (s_textures.size() >= 512) return 0;
    const uint32_t id = uint32_t(s_textures.size());
    s_textures.push_back(t); s_known[id] = t;
    std::atomic_thread_fence(std::memory_order_release);
    return id;
}
void quad(ImTextureID t, ImVec2 a, ImVec2 b, ImVec2 c, ImVec2 d, ImU32 col) {
    s_draw.PushTextureID(t);
    s_draw.PrimWriteVtx(a, {0, 0}, col); s_draw.PrimWriteVtx(b, {0, 0}, col); s_draw.PrimWriteVtx(c, {0, 0}, col); s_draw.PrimWriteVtx(d, {0, 0}, col);
    s_draw.PopTextureID();
}
}

// ---- ImGui's part
void ImDrawList::PushTextureID(ImTextureID t) { s_texture = t; }
void ImDrawList::PopTextureID() { s_texture = 0; }
void ImDrawList::PrimWriteVtx(ImVec2 p, ImVec2 uv, ImU32 c) {
    if (VtxBuffer.Size >= MOST) { static bool said; if (!said) { said = true; ps3_log("[menu] more to draw than there is room for\n"); } return; }
    if (VtxBuffer.Size % 4 == 0 && (s_batches.empty() || s_batches.back().texture != s_texture)) s_batches.push_back({s_texture, uint32_t(VtxBuffer.Size), 0});
    VtxBuffer.data[VtxBuffer.Size++] = {p, uv, c}; s_batches.back().count++; _VtxCurrentIdx++;
}
void ImDrawList::AddRectFilledMultiColor(ImVec2 a, ImVec2 b, ImU32 ul, ImU32 ur, ImU32 dr, ImU32 dl) {
    PushTextureID(0);
    PrimWriteVtx(a, {0, 0}, ul); PrimWriteVtx({b.x, a.y}, {0, 0}, ur); PrimWriteVtx(b, {0, 0}, dr); PrimWriteVtx({a.x, b.y}, {0, 0}, dl);
}
void ImDrawList::AddImage(ImTextureID t, ImVec2 a, ImVec2 b, ImVec2 u0, ImVec2 u1, ImU32 c) {
    if (!t) return;
    PushTextureID(t);
    PrimWriteVtx(a, u0, c); PrimWriteVtx({b.x, a.y}, {u1.x, u0.y}, c); PrimWriteVtx(b, u1, c); PrimWriteVtx({a.x, b.y}, {u0.x, u1.y}, c);
    PopTextureID();
}
void ImDrawList::AddTriangleFilled(ImVec2 a, ImVec2 b, ImVec2 c, ImU32 col) { quad(0, a, b, c, c, col); }
void ImDrawList::AddLine(ImVec2 a, ImVec2 b, ImU32 col, float thick) {
    const float dx = b.x - a.x, dy = b.y - a.y, len = std::sqrt(dx * dx + dy * dy);
    if (len <= 0) return;
    const float nx = -dy / len * thick / 2, ny = dx / len * thick / 2;
    quad(0, {a.x + nx, a.y + ny}, {b.x + nx, b.y + ny}, {b.x - nx, b.y - ny}, {a.x - nx, a.y - ny}, col);
}
void ImDrawList::AddTriangle(ImVec2 a, ImVec2 b, ImVec2 c, ImU32 col, float thick) { AddLine(a, b, col, thick); AddLine(b, c, col, thick); AddLine(c, a, col, thick); }
void ImDrawList::AddCircleFilled(ImVec2 at, float r, ImU32 col, int) {
    enum { N = 24 };
    for (int i = 0; i < N; i += 2) {
        const auto p = [&](int k) { const float t = float(k) * 6.2831853f / N; return ImVec2(at.x + r * std::cos(t), at.y + r * std::sin(t)); };
        quad(0, at, p(i), p(i + 1), p(i + 2), col);
    }
}
void ImDrawList::AddCircle(ImVec2 at, float r, ImU32 col, int, float thick) {
    enum { N = 24 };
    for (int i = 0; i < N; i++) {
        const auto p = [&](int k, float q) { const float t = float(k) * 6.2831853f / N; return ImVec2(at.x + q * std::cos(t), at.y + q * std::sin(t)); };
        quad(0, p(i, r + thick / 2), p(i + 1, r + thick / 2), p(i + 1, r - thick / 2), p(i, r - thick / 2), col);
    }
}
namespace ImGui {
ImDrawList* GetForegroundDrawList() { return &s_draw; }
ImGuiIO& GetIO() { static ImGuiIO io; return io; }
double GetTime() { return s_time; }
}

// ---- textures: the disc's own stay as they are and get their colors while they are drawn
namespace nsmbw_menu_art {
ImTextureID Tinted(const Image& image, uint32_t black, uint32_t white) noexcept {
    static std::map<const Image*, uint32_t> where;
    static std::map<std::tuple<const Image*, uint32_t, uint32_t>, ImTextureID> made;
    const auto key = std::make_tuple(&image, black, white);
    if (const auto it = made.find(key); it != made.end()) return it->second;
    uint32_t& at = where[&image];
    if (!at) {
        const uint32_t bytes = bytesOf(image.gxFormat, image.width, image.height);
        uint8_t* p = image.gx.size() >= bytes && bytes ? room(bytes, at) : nullptr;
        if (!p) { at = 0; return made[key] = 0; }
        std::memcpy(p, image.gx.data(), bytes);
        std::vector<uint8_t>().swap(const_cast<Image&>(image).gx);
    }
    return made[key] = add({at, uint16_t(image.width), uint16_t(image.height), image.gxFormat, black, white});
}
}
ImTextureID aurora_imgui_add_texture(uint32_t w, uint32_t h, const void* rgba) {
    uint32_t at; const uint8_t* s = static_cast<const uint8_t*>(rgba);
    uint8_t* p = room(bytesOf(6, w, h), at);
    if (!p) return 0;
    for (uint32_t by = 0; by < h; by += 4) for (uint32_t bx = 0; bx < w; bx += 4, p += 64) for (uint32_t i = 0; i < 16; i++) {
        const uint32_t x = bx + i % 4, y = by + i / 4; static const uint8_t none[4] = {};
        const uint8_t* q = x < w && y < h ? s + (y * w + x) * 4 : none;
        p[i * 2] = q[3]; p[i * 2 + 1] = q[0]; p[32 + i * 2] = q[1]; p[33 + i * 2] = q[2];
    }
    return add({at, uint16_t(w), uint16_t(h), 6, 0, 0xFFFFFFFFu});
}
// Enough of PNG for the pictures the port carries: 8 bits a channel, with or without alpha, not interlaced
ImTextureID aurora_imgui_add_texture_png(const void* png, size_t bytes, uint32_t* width, uint32_t* height) {
    const uint8_t* d = static_cast<const uint8_t*>(png); const auto be = [&](size_t o) { return uint32_t(d[o]) << 24 | d[o + 1] << 16 | d[o + 2] << 8 | d[o + 3]; };
    if (bytes < 45 || be(12) != 0x49484452u) return 0;
    const uint32_t w = be(16), h = be(20), n = d[25] == 6 ? 4 : d[25] == 2 ? 3 : d[25] == 0 ? 1 : 0;
    if (!n || d[24] != 8 || d[28] || w > 512 || h > 512) { ps3_log("[menu] a picture of another kind: %u bits, type %u\n", d[24], d[25]); return 0; }
    std::vector<uint8_t> in, raw((w * n + 1) * h), out(w * h * 4);
    for (size_t o = 8; o + 12 <= bytes;) { const uint32_t len = be(o); if (o + 12 + len > bytes) break; if (be(o + 4) == 0x49444154u) in.insert(in.end(), d + o + 8, d + o + 8 + len); o += 12 + len; }
    uLongf got = raw.size();
    if (uncompress(raw.data(), &got, in.data(), in.size()) != Z_OK || got != raw.size()) return 0;
    const uint32_t row = w * n;
    for (uint32_t y = 0; y < h; y++) {
        uint8_t* p = &raw[y * (row + 1) + 1]; const uint8_t* up = y ? p - row - 1 : nullptr; const uint8_t f = p[-1];
        for (uint32_t i = 0; i < row; i++) {
            const int a = i >= n ? p[i - n] : 0, b = up ? up[i] : 0, c = up && i >= n ? up[i - n] : 0;
            int v = 0;
            if (f == 1) v = a; else if (f == 2) v = b; else if (f == 3) v = (a + b) / 2;
            else if (f == 4) { const int q = a + b - c, pa = std::abs(q - a), pb = std::abs(q - b), pc = std::abs(q - c); v = pa <= pb && pa <= pc ? a : pb <= pc ? b : c; }
            p[i] = uint8_t(p[i] + v);
        }
        for (uint32_t x = 0; x < w; x++) { const uint8_t* q = p + x * n; uint8_t* o = &out[(y * w + x) * 4]; o[0] = q[0]; o[1] = q[n > 1 ? 1 : 0]; o[2] = q[n > 1 ? 2 : 0]; o[3] = n == 4 ? q[3] : 255; }
    }
    if (width) *width = w; if (height) *height = h;
    return aurora_imgui_add_texture(w, h, out.data());
}

// ---- the game's thread: a new list
void overlay_draw_all();  // options_menu.cpp
void overlay_tick() {
    if (s_corners.empty()) { s_corners.resize(ImDrawList::MOST); s_draw.VtxBuffer.data = s_corners.data(); s_batches.reserve(1024); }
    s_time += 1.0 / 60;
    s_draw.VtxBuffer.Size = 0; s_draw._VtxCurrentIdx = 0; s_batches.clear(); s_texture = 0;
    overlay_draw_all();
    const uint32_t n = uint32_t(s_draw.VtxBuffer.Size) & ~3u;
    if (!n) { s_newest.store(-1, std::memory_order_release); return; }
    int k = 0;
    while (k == s_newest.load() || k == s_playing.load() || k == s_before.load()) k++;  // three can be taken, there are four
    Corner* c = reinterpret_cast<Corner*>(uintptr_t(CORNERS + uint32_t(k) * LIST_BYTES));
    const auto at = [](float v) { v *= 8; return int16_t(v > 32767 ? 32767 : v < -32768 ? -32768 : v); };
    const auto uv = [](float v) { return uint16_t(v < 0 ? 0 : v * 32768.0f); };
    for (uint32_t i = 0; i < n; i++) { const ImDrawVert& v = s_corners[i]; c[i] = {at(v.pos.x), at(v.pos.y), v.col, uv(v.uv.x), uv(v.uv.y)}; }
    List& l = s_list[k]; l.batches = 0;
    for (const Batch& b : s_batches) { if (l.batches >= 1024 || b.first >= n) break; l.batch[l.batches++] = {b.texture, b.first, (b.first + b.count > n ? n - b.first : b.count) & ~3u}; }
    s_newest.store(k, std::memory_order_release);
}

// ---- the graphics thread: drawing it
void overlay_play() {
    static_assert(sizeof(Corner) * ImDrawList::MOST <= LIST_BYTES);
    s_before.store(s_playing.load());
    int k;
    do s_playing.store(k = s_newest.load()); while (s_newest.load() != k);  // once it says so, nobody writes to that list
    if (k < 0) return;
    const GxSink& s = *mkw_renderer_sink();
    const auto bp = [&](uint32_t r, uint32_t v) { s.load_bp(s.ctx, r << 24 | (v & 0xFFFFFFu)); };
    const auto xf = [&](uint16_t a, uint32_t v) { s.load_xf(s.ctx, a, &v, 1); };
    const auto xff = [&](uint16_t a, std::initializer_list<float> v) { uint32_t w[16]; unsigned n = 0; for (float f : v) std::memcpy(&w[n++], &f, 4); s.load_xf(s.ctx, a, w, n); };
    uint32_t from, size; gx_overlay_begin(&from, &size);
    const uint32_t x = from & 1023, y = from >> 10 & 1023, w = (size & 1023) + 1, h = (size >> 10 & 1023) + 1;
    bp(0x20, (x + 342) << 12 | (y + 342)); bp(0x21, (x + w + 341) << 12 | (y + h + 341)); bp(0x59, 171 << 10 | 171);
    bp(0x00, 1 | 1 << 4 | 1 << 10);                                  // one texture coordinate, one color, two steps, both sides
    bp(0x10, 0); bp(0x11, 0);
    bp(0x40, 0); bp(0x41, 1 | 1 << 3 | 5 << 5 | 4 << 8); bp(0x42, 0);  // no depth; drawn over what is there by its alpha
    bp(0xF1, 0); bp(0xF3, 7 << 16 | 7 << 19); bp(0xF5, 0); bp(0xF6, 1 << 2); bp(0xF7, 2 | 3 << 2);
    bp(0x28, 1 << 6);
    bp(0xC0, 2 << 12 | 4 << 8 | 8 << 4 | 15 | 1 << 19);              // the texture chooses between two colors
    bp(0xC1, 1 << 13 | 2 << 10 | 4 << 7 | 7 << 4 | 1 << 19);
    bp(0xC2, 15 << 12 | 0 << 8 | 10 << 4 | 15 | 1 << 19);            // times the corners' color
    bp(0xC3, 7 << 13 | 0 << 10 | 5 << 7 | 7 << 4 | 1 << 19);
    s.load_cp(s.ctx, 0x50, 1 << 9 | 1 << 13); s.load_cp(s.ctx, 0x60, 1);
    s.load_cp(s.ctx, 0x77, 3 << 1 | 3 << 4 | 1 << 13 | 5 << 14 | 1 << 21 | 2 << 22 | 15u << 25 | 1 << 30);  // 16-bit places in eighths, 16-bit texture coordinates
    s.load_cp(s.ctx, 0x87, 0x80000000u); s.load_cp(s.ctx, 0x97, 0);
    const uint32_t index = 0x3C << 6;
    s.load_cp(s.ctx, 0x30, index); s.load_cp(s.ctx, 0x40, 0); xf(0x1018, index); xf(0x1019, 0);
    xff(0x0000, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}); xff(0x00F0, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0});
    xf(0x1008, 0x11); xf(0x1009, 1); xf(0x100E, 1); xf(0x1010, 1); xf(0x1012, 0); xf(0x103F, 1); xf(0x1040, 5 << 7);
    xff(0x101A, {w / 2.0f, h / -2.0f, 16777215.0f, x + w / 2.0f + 342, y + h / 2.0f + 342, 16777215.0f});
    xff(0x1020, {2 / ImGui::GetIO().DisplaySize.x, -1, -2 / 720.0f, 1, -1, -0.5f}); xf(0x1026, 1);
    static bool white = false; constexpr uint32_t WHITE = TEXTURES_END - 32;
    if (!white) { white = true; std::memset(reinterpret_cast<void*>(uintptr_t(WHITE)), 255, 32); }
    static const Texture plain = {WHITE, 8, 4, 1, 0xFFFFFFFFu, 0xFFFFFFFFu};
    const List& l = s_list[k];
    for (uint32_t i = 0; i < l.batches; i++) {
        const Batch& b = l.batch[i]; const Texture& t = b.texture ? s_known[b.texture] : plain;
        bp(0x80, 1 << 4 | 4 << 5); bp(0x84, 0); bp(0x88, (t.w - 1) | (t.h - 1) << 10 | t.format << 20); bp(0x94, (t.at & 0x1FFFFFFFu) >> 5);
        bp(0x30, t.w - 1); bp(0x31, t.h - 1);
        const auto color = [&](uint32_t r, uint32_t c) { bp(r, (c >> 24) | (c & 255) << 12); for (int n = 0; n < 3; n++) bp(r + 1, (c >> 8 & 255) | (c >> 16 & 255) << 12); };
        color(0xE2, t.black); color(0xE4, t.white);
        for (uint32_t done = 0; done < b.count;) {
            const uint32_t n = b.count - done < 2048 ? b.count - done : 2048;
            s.draw(s.ctx, 0x80, 7, uint16_t(n), reinterpret_cast<const uint8_t*>(uintptr_t(CORNERS + uint32_t(k) * LIST_BYTES + (b.first + done) * uint32_t(sizeof(Corner)))), sizeof(Corner));
            done += n;
        }
    }
    gx_overlay_end();
}
