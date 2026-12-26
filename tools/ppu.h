// What an instruction of the PS3's processor reads, writes and waits for; as GCC's cell.md has it. What is not known here is `fixed`: nothing may move across it.
#pragma once
#include <cstdint>
struct Ppu {
    uint64_t r = 0, w = 0;          // registers: 0 to 31, floats from 32 on
    uint32_t rx = 0, wx = 0;        // condition fields 0 to 7, link 8, count 9, carry 10
    int lat = 2, more = 0;          // until the result can be used; cycles in which nothing else begins
    char unit = 'i';                // i whole numbers, m memory, f floats, b jumps
    bool fixed = false, load = false, store = false, ask = false; int base = -1, index = -1, off = 0, size = 0; const char* why = nullptr;
    static Ppu of(uint32_t x) {
        Ppu p; const unsigned op = x >> 26, d = x >> 21 & 31, a = x >> 16 & 31, b = x >> 11 & 31, c = x >> 6 & 31, f = x >> 1 & 1023, rc = x & 1; const int im = int16_t(x);
        auto G = [](unsigned n) { return uint64_t(1) << n; }; auto F = [](unsigned n) { return uint64_t(1) << (32 + n); }; auto stuck = [&] { p.fixed = true; return p; };
        auto mem = [&](bool st, uint64_t reg, int size, int off, bool up, bool x2) { p.unit = 'm'; p.load = !st; p.store = st; p.size = size; p.off = off; p.base = a ? int(a) : -1; if (a) p.r |= G(a); if (x2) { p.index = b; p.r |= G(b); } if (st) p.r |= reg; else p.w |= reg; if (up) p.w |= G(a); };
        switch (op) {
        case 7: p.r = G(a); p.w = G(d); p.lat = 6; return p;
        case 8: case 12: case 13: p.r = G(a); p.w = G(d); p.wx = 1u << 10 | (op == 13); return p;
        case 10: case 11: p.r = G(a); p.wx = 1u << (d >> 2); return p;
        case 14: case 15: if (a) p.r = G(a); p.w = G(d); return p;
        case 20: p.r = G(d) | G(a); p.w = G(a); p.wx = rc; if (rc) p.more = 11, p.why = "microcode"; return p;
        case 21: p.r = G(d); p.w = G(a); p.wx = rc; if (rc) p.more = 11, p.why = "microcode"; return p;
        case 23: p.r = G(d) | G(b); p.w = G(a); p.wx = rc; p.more = 11; p.why = "microcode"; return p;
        case 24: case 25: case 26: case 27: case 28: case 29: p.r = G(d); p.w = G(a); p.wx = op > 27; return p;
        case 30: { const unsigned m = x >> 2 & 7; p.r = G(d); p.w = G(a); p.wx = rc; if (m == 3) p.r |= G(a); if (m >= 4) p.r |= G(b), p.more = 11; if (rc) p.more = 11; if (p.more) p.why = "microcode"; return p; }
        case 32: case 33: mem(0, G(d), 4, im, op & 1, 0); return p; case 34: case 35: mem(0, G(d), 1, im, op & 1, 0); return p; case 40: case 41: mem(0, G(d), 2, im, op & 1, 0); return p;
        case 42: case 43: mem(0, G(d), 2, im, op & 1, 0); p.more = 11; p.why = "microcode"; return p;
        case 36: case 37: mem(1, G(d), 4, im, op & 1, 0); return p; case 38: case 39: mem(1, G(d), 1, im, op & 1, 0); return p; case 44: case 45: mem(1, G(d), 2, im, op & 1, 0); return p;
        case 48: case 49: mem(0, F(d), 4, im, op & 1, 0); return p; case 50: case 51: mem(0, F(d), 8, im, op & 1, 0); return p;
        case 52: case 53: mem(1, F(d), 4, im, op & 1, 0); return p; case 54: case 55: mem(1, F(d), 8, im, op & 1, 0); return p;
        case 58: if ((x & 3) > 1) return stuck(); mem(0, G(d), 8, im & ~3, x & 1, 0); return p; case 62: if ((x & 3) > 1) return stuck(); mem(1, G(d), 8, im & ~3, x & 1, 0); return p;
        case 59: case 63: {
            const unsigned y = f & 31; p.unit = 'f'; p.lat = 10; if (rc && !(op == 63 && (f == 0 || f == 32))) return stuck();
            if (op == 63) { if (f == 0 || f == 32) { p.r = F(a) | F(b); p.wx = 1u << (d >> 2); return p; } for (unsigned q : {12u, 14u, 15u, 814u, 815u, 846u, 40u, 72u, 136u, 264u}) if (f == q) { p.r = F(b); p.w = F(d); return p; } }
            p.w = F(d);
            switch (y) { case 18: p.r = F(a) | F(b); p.lat = 74; return p; case 20: case 21: p.r = F(a) | F(b); return p; case 22: p.r = F(b); p.lat = 84; return p; case 24: case 26: p.r = F(b); return p; case 25: p.r = F(a) | F(c); return p;
                case 23: case 28: case 29: case 30: case 31: p.r = F(a) | F(b) | F(c); return p; }
            return stuck(); }
        case 31: {
            auto ix = [&](bool st, uint64_t reg, int size, bool up, int more = 0) { mem(st, reg, size, 0, up, 1); p.more = more; if (more) p.why = "microcode"; return p; };
            switch (f) {
            case 0: case 32: p.r = G(a) | G(b); p.wx = 1u << (d >> 2); return p;
            case 23: return ix(0, G(d), 4, 0); case 55: return ix(0, G(d), 4, 1); case 87: return ix(0, G(d), 1, 0); case 119: return ix(0, G(d), 1, 1); case 279: return ix(0, G(d), 2, 0); case 311: return ix(0, G(d), 2, 1); case 343: return ix(0, G(d), 2, 0, 11); case 21: return ix(0, G(d), 8, 0);
            case 534: return ix(0, G(d), 4, 0); case 790: return ix(0, G(d), 2, 0); case 662: return ix(1, G(d), 4, 0); case 918: return ix(1, G(d), 2, 0);
            case 151: return ix(1, G(d), 4, 0); case 183: return ix(1, G(d), 4, 1); case 215: return ix(1, G(d), 1, 0); case 247: return ix(1, G(d), 1, 1); case 407: return ix(1, G(d), 2, 0); case 439: return ix(1, G(d), 2, 1); case 149: return ix(1, G(d), 8, 0);
            case 535: return ix(0, F(d), 4, 0); case 567: return ix(0, F(d), 4, 1); case 599: return ix(0, F(d), 8, 0); case 631: return ix(0, F(d), 8, 1); case 663: return ix(1, F(d), 4, 0); case 695: return ix(1, F(d), 4, 1); case 727: return ix(1, F(d), 8, 0); case 759: return ix(1, F(d), 8, 1); case 983: return ix(1, F(d), 4, 0);
            case 278: ix(0, 0, 0, 0); p.load = false; p.ask = true; return p;
            case 28: case 60: case 444: case 316: case 412: case 476: case 284: case 124: p.r = G(d) | G(b); p.w = G(a); p.wx = rc; return p;
            case 24: case 536: p.r = G(d) | G(b); p.w = G(a); p.wx = rc; p.more = 11; p.why = "microcode"; return p; case 792: case 27: case 539: case 794: p.r = G(d) | G(b); p.w = G(a); p.wx = rc | 1u << 10; p.more = 11; p.why = "microcode"; return p;
            case 824: case 826: case 827: p.r = G(d); p.w = G(a); p.wx = rc | 1u << 10; if (rc) p.more = 11, p.why = "microcode"; return p; case 922: case 954: case 986: case 26: case 58: p.r = G(d); p.w = G(a); p.wx = rc; if (rc) p.more = 11, p.why = "microcode"; return p;
            case 19: p.rx = 255; p.w = G(d); if (!(x >> 20 & 1)) p.lat = 34; return p; case 144: p.r = G(d); for (int i = 0; i < 8; i++) if (x >> 12 & 0x80 >> i) p.wx |= 1u << i; return p;
            case 339: case 467: { const uint32_t s = a == 8 ? 1u << 8 : a == 9 ? 1u << 9 : a == 1 ? 1u << 10 : 0; if (!s || b) return stuck(); if (f == 339) p.rx = s, p.w = G(d), p.lat = 3; else p.r = G(d), p.wx = s; return p; }
            case 266: case 40: p.r = G(a) | G(b); p.w = G(d); p.wx = rc; return p; case 104: p.r = G(a); p.w = G(d); p.wx = rc; return p;
            case 235: case 75: case 11: case 233: case 73: case 9: p.r = G(a) | G(b); p.w = G(d); p.wx = rc; p.lat = f == 235 || f == 75 || f == 11 ? 9 : 15; if (rc) p.more = 11, p.why = "microcode"; return p;
            case 491: case 459: case 489: case 457: p.r = G(a) | G(b); p.w = G(d); p.wx = rc; p.lat = p.more = 38; p.why = "division"; return p;
            case 10: case 8: p.r = G(a) | G(b); p.w = G(d); p.wx = rc | 1u << 10; return p; case 138: case 136: p.r = G(a) | G(b); p.w = G(d); p.rx = 1u << 10; p.wx = rc | 1u << 10; return p; case 202: case 234: case 200: case 232: p.r = G(a); p.w = G(d); p.rx = 1u << 10; p.wx = rc | 1u << 10; return p;
            } return stuck(); }
        case 16: case 18: case 19: p.unit = 'b'; p.lat = 1; p.fixed = true;
            if (op == 16 || (op == 19 && (f == 16 || f == 528))) { if (!(d & 16)) p.rx |= 1u << (a >> 2); if (!(d & 4)) p.rx |= 1u << 9, p.wx |= 1u << 9; }
            if (op == 19 && f == 16) p.rx |= 1u << 8; if (op == 19 && f == 528) { p.rx |= 1u << 9; p.more = 20; p.why = "jump"; }
            if (x & 1 && !(op == 19 && f != 16 && f != 528)) p.wx |= 1u << 8; return p;
        }
        return stuck();
    }
};
