// A texture pack's pictures, by their number in it: the game's own texture is drawn until one has been read, and again when
// graphics memory runs short. All but hd_start and hd_have belong to the graphics thread.
#include "hd_textures.h"
#include "packs.h"
#include "ps3_runtime.h"
#include "settings_overlay.h"
#include <algorithm>
#include <cstring>
#include <vector>
#include <rsx/rsx.h>
#include "../gx/src/video/rsx/vram.h"  // after rsx.h: all graphics memory is handed out by the renderer

namespace {
struct Hd { void* data; HdView v; uint32_t drawn, bytes, again; bool asked, useless; };
std::vector<Hd> s_hd;
std::vector<std::pair<void*, uint32_t>> s_old;  // free once no picture on its way to the screen can use them
uint32_t s_frame, s_count, s_bytes; bool s_on, s_full;
constexpr uint32_t LEAVE = 24u << 20;  // of graphics memory, for what the game itself loads

void drop(Hd& h) { s_old.emplace_back(h.data, s_frame); h.data = nullptr; h.again = s_frame + 600; s_count--; s_bytes -= h.bytes; }
bool dropUnused(uint32_t age) { bool any = false; for (Hd& h : s_hd) if (h.data && s_frame - h.drawn >= age) { drop(h); any = true; } return any; }
bool roomFor(uint32_t bytes) { void* p = rsxMemalign(128, bytes + LEAVE); if (!p) return false; rsxFree(p); return true; }
}

int hd_start() { const int n = packs_open(PS3_USRDIR "/textures"); s_hd.resize(size_t(n)); return n; }
bool hd_have() { return !s_hd.empty(); }

int hd_find(const void* data, uint32_t bytes, uint32_t fmt, uint32_t w, uint32_t h, int mipmapped, const void* tlut, uint32_t tlutBytes) {
    if (s_hd.empty() || !data) return -1;
    return packs_find(static_cast<const uint8_t*>(data), bytes, fmt, w, h, mipmapped != 0, static_cast<const uint8_t*>(tlut), tlutBytes);
}
int hd_view(int id, uint32_t w, uint32_t h, HdView* v) {
    Hd& e = s_hd[size_t(id)];
    if (!s_on) return 0;
    e.drawn = s_frame;
    if (e.data) { *v = e.v; return 1; }
    if (!e.asked && !e.useless && int32_t(s_frame - e.again) >= 0) { e.asked = true; e.v.w = w; e.v.h = h; packs_ask(id, nullptr, 0); }
    return 0;
}
int hd_drop() { return dropUnused(4); }
int hd_tick(uint32_t frame) {
    if (s_hd.empty()) return 0;
    s_frame = frame;
    size_t n = 0;
    for (auto& o : s_old) { if (frame - o.second > 6) rsxFree(o.first); else s_old[n++] = o; }
    s_old.resize(n);
    const bool on = settings_overlay::settings::TextureReplacements();
    if (on != s_on) { s_on = on; if (!on) dropUnused(0); for (Hd& h : s_hd) h.again = frame; }
    int fresh = 0; HdPicture p;
    for (uint32_t bytes = 0; bytes < 2u << 20 && packs_next(&p); packs_done(&p)) {  // 2 MB a picture
        Hd& h = s_hd[size_t(p.id)];
        h.asked = false;
        if (!p.data) { h.useless = true; continue; }
        if (!s_on) continue;
        void* to = nullptr; uint32_t offset = 0;
        if (roomFor(p.bytes)) to = rsxMemalign(128, p.bytes);
        if (to && rsxAddressToOffset(to, &offset) != 0) { rsxFree(to); to = nullptr; }
        if (!to) {  // the next time it is drawn there may be some
            h.again = frame + (dropUnused(300) ? 10 : 600);
            if (!s_full) { s_full = true; ps3_log("[hd] no more room: %u pictures, %u KB\n", s_count, s_bytes >> 10); }
            continue;
        }
        std::memcpy(to, p.data, p.bytes);
        const uint32_t w = h.v.w, hh = h.v.h; uint32_t scale = 0;
        while ((w << (scale + 1)) <= p.w && (hh << (scale + 1)) <= p.h) scale++;
        h.v = {offset, p.w, p.h, p.linear ? (p.w + 3) / 4 * (p.dxt5 ? 16u : 8u) : 0, p.levels, scale, p.dxt5, p.linear};
        h.data = to; h.bytes = p.bytes; h.drawn = frame;
        s_count++; s_bytes += p.bytes; bytes += p.bytes; fresh = 1;
    }
    static uint32_t said; if (fresh && s_count >= said + 100) { said = s_count; ps3_log("[hd] %u pictures shown, %u KB\n", s_count, s_bytes >> 10); }
    return fresh;
}
