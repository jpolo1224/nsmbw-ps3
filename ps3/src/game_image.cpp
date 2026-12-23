#include "game_image.h"
#include <cstring>

namespace game {
uint32_t lz_size(const uint8_t* in, size_t n) { return n < 8 || in[0] != 0x11 ? 0 : in[1] | in[2] << 8 | in[3] << 16; }

bool lz_unpack(const uint8_t* in, size_t n, uint8_t* out, size_t size) {
    size_t i = 4, o = 0;
    while (o < size) {
        if (i >= n) return false;
        unsigned flags = in[i++];
        for (int bit = 0; bit < 8 && o < size; bit++, flags <<= 1) {
            if (!(flags & 0x80)) { if (i >= n) return false; out[o++] = in[i++]; continue; }
            if (i + 4 > n + 2) return false;
            unsigned b0 = in[i], b1 = in[i + 1], kind = b0 >> 4; size_t len, back;
            if (kind > 1) { len = kind + 1; back = ((b0 & 15) << 8 | b1) + 1; i += 2; }
            else if (kind == 0) { if (i + 3 > n) return false; unsigned b2 = in[i + 2]; len = ((b0 & 15) << 4 | b1 >> 4) + 0x11; back = ((b1 & 15) << 8 | b2) + 1; i += 3; }
            else { if (i + 4 > n) return false; unsigned b2 = in[i + 2], b3 = in[i + 3]; len = ((b0 & 15) << 12 | b1 << 4 | b2 >> 4) + 0x111; back = ((b2 & 15) << 8 | b3) + 1; i += 4; }
            if (back > o || len > size - o) return false;
            for (; len; len--, o++) out[o] = out[o - back];
        }
    }
    return true;
}

static bool inside(uint32_t a, uint32_t n) { return a >= MEM1 && a <= IMAGE_END && n <= IMAGE_END - a; }

bool load_dol(Image& im, const uint8_t* d, size_t n) {
    if (n < 0x100) { im.error = "main.dol is too short"; return false; }
    uint32_t bss = be32(d + 0xD8), len = be32(d + 0xDC);
    if (!inside(bss, len)) { im.error = "main.dol: bad bss"; return false; }
    memset(im.mem + (bss - MEM1), 0, len); im.bss[im.bsses++] = {bss, bss + len};
    for (int i = 0; i < 18; i++) {
        uint32_t o = be32(d + 4 * i), a = be32(d + 0x48 + 4 * i), s = be32(d + 0x90 + 4 * i);
        if (!s) continue;
        if (o > n || s > n - o || !inside(a, s)) { im.error = "main.dol: bad section"; return false; }
        memcpy(im.mem + (a - MEM1), d + o, s);
        if (i < 7) im.code[im.codes++] = {a, a + s};
    }
    return true;
}

bool load_modules(Image& im, const uint8_t* const rel[4], const size_t n[4]) {
    // a section's address: inside the file where it lies, or the space after it for the empty one
    auto section = [&](int m, uint32_t i, uint32_t& at) {
        const uint8_t* r = rel[m]; uint32_t t = be32(r + 0x10) + 8 * i;
        if (i >= be32(r + 0xC) || t + 8 > n[m]) return false;
        uint32_t o = be32(r + t) & ~1u, s = be32(r + t + 4);
        if (!s) return false;
        if (!o) { uint32_t al = be32(r + 0x44); if (al < 1) al = 1; at = (modules[m].base + be32(r + 0x28) + al - 1) & ~(al - 1); }
        else at = modules[m].base + o;
        return true;
    };
    for (int m = 0; m < 4; m++) {
        const uint8_t* r = rel[m];
        if (n[m] < 0x4C || be32(r) != uint32_t(m + 1) || !inside(modules[m].base, be32(r + 0x28))) { im.error = "a module is not the expected one"; return false; }
        uint32_t keep = be32(r + 0x28), bss = be32(r + 0x20), at;  // the relocations behind this point make room for the empty section
        if (keep > n[m]) { im.error = "bad module"; return false; }
        memcpy(im.mem + (modules[m].base - MEM1), r, keep);
        for (uint32_t i = 1; i < be32(r + 0xC); i++) {
            if (!section(m, i, at)) continue;
            uint32_t o = be32(r + be32(r + 0x10) + 8 * i), s = be32(r + be32(r + 0x10) + 8 * i + 4);
            if (!(o & ~1u)) { if (s != bss || !inside(at, s)) { im.error = "bad module bss"; return false; } memset(im.mem + (at - MEM1), 0, s); im.bss[im.bsses++] = {at, at + s}; }
            else if (o & 1) im.code[im.codes++] = {at, at + s};
        }
    }
    for (int m = 0; m < 4; m++) {
        const uint8_t* r = rel[m]; uint32_t imp = be32(r + 0x28), imps = be32(r + 0x2C);
        if (imp > n[m] || imps > n[m] - imp) { im.error = "bad module"; return false; }
        for (uint32_t k = 0; k + 8 <= imps; k += 8) {
            uint32_t from = be32(r + imp + k), p = be32(r + imp + k + 4), at = 0;
            if (from > 4) { im.error = "a module needs an unknown one"; return false; }
            for (;; p += 8) {
                if (p + 8 > n[m]) { im.error = "bad relocations"; return false; }
                uint32_t type = r[p + 2], sec = r[p + 3], add = be32(r + p + 4), target = add; at += be16(r + p);
                if (type == 203) break;
                if (type == 201 || type == 0) continue;
                if (type == 202) { if (!section(m, sec, at)) { im.error = "bad relocation section"; return false; } continue; }
                if (from) { uint32_t b; if (!section(from - 1, sec, b)) { im.error = "bad relocation target"; return false; } target = b + add; }
                if (!inside(at, 4)) { im.error = "bad relocation address"; return false; }
                uint8_t* w = im.mem + (at - MEM1);
                switch (type) {
                    case 1: put32(w, target); if (im.pointer) im.pointer(im.user, at, target); break;
                    case 4: put16(w, target); break;
                    case 5: put16(w, target >> 16); break;
                    case 6: put16(w, (target + 0x8000) >> 16); if (im.pointer) im.pointer(im.user, at & ~3u, target); break;
                    case 10: put32(w, (be32(w) & 0xFC000003u) | ((target - at) & 0x03FFFFFCu)); break;
                    default: im.error = "unknown relocation"; return false;
                }
            }
        }
    }
    return true;
}
}
