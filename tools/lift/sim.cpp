#include <set>
// sim <disc folder> [runs]: the game's own instructions and ours, side by side, from random beginnings.
// After every instruction of the game all registers must agree, and so must every write to memory.
#include "lift.h"
#include "usual.h"
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <atomic>
#include <mutex>
#include <unordered_map>
using namespace std; typedef uint32_t u32; typedef uint64_t u64; typedef int64_t s64;
static u64 mix(u64 x) { x += 0x9E3779B97F4A7C15ull; x = (x ^ x >> 30) * 0xBF58476D1CE4E5B9ull; x = (x ^ x >> 27) * 0x94D049BB133111EBull; return x ^ x >> 31; }
struct Out {};    // the run left what the game would really do
struct Bad { string s; };
static set<u32> stood;  // instructions that go through the slow way
static u64 bits(double d) { u64 u; memcpy(&u, &d, 8); return u; } static double dbl(u64 u) { double d; memcpy(&d, &u, 8); return d; }
static float fl(u32 u) { float f; memcpy(&f, &u, 4); return f; } static u32 fb(float f) { u32 u; memcpy(&u, &f, 4); return u; }

static mutex s_readMu; static map<u32, u32> s_hard; static map<u32, u32> s_read;  // words the game reads where we keep the address of our code: they must stay as they are
static bool s_exact = false;  // numbers the game never changes are the disc's, zeros as well (fast.cpp)
struct Mem {
    const Lift& L; u64 seed; unordered_map<u32, uint8_t> w; Mem(const Lift& l, u64 s) : L(l), seed(s) {}
    uint8_t b(u32 a) {
        auto f = w.find(a); if (f != w.end()) return f->second;
        // code and what never changes comes from the disc, the rest is made up
        if (s_exact && a >= 0x80420000u && a < 0x80440000u) return L.mem[a - game::MEM1];
        if (a >= game::MEM1 + 0x4000 && a < game::IMAGE_END && !(a >= 0x80351680 && a < 0x80430000 && !(a >= 0x80427680 && a < 0x80429BC0) && !(a >= 0x8042B080 && a < 0x8042FBE0))) { if (a >= 0x8042FC3C && a < 0x80440000) {} else if (L.mem[a - game::MEM1] || L.at(a) >= 0) return L.mem[a - game::MEM1]; }
        u64 h = mix(seed ^ (a & ~3u)); u32 v; switch (h & 7) { case 0: case 1: case 2: v = 0x80C00000u + (u32(h >> 8) & 0x3FFFFC); break; case 3: v = u32(h >> 8) & 0xFF; break; case 4: v = -(u32(h >> 8) & 0xFF); break; case 5: v = fb(float(int(h >> 8 & 0xFFFF) - 0x8000) / 64.f); break; case 6: v = 0; break; default: v = u32(h >> 16); }
        return v >> (24 - 8 * (a & 3));
    }
    u64 get(u32 a, int n) { u64 v = 0; for (int i = 0; i < n; i++) v = v << 8 | b(a + i); return v; }
    void put(u32 a, int n, u64 v) { for (int i = 0; i < n; i++) w[a + i] = uint8_t(v >> 8 * (n - 1 - i)); }
};
struct Cpu { u64 r[32]; double f[32], p[32]; u32 cr; u64 lr, ctr; int ca; u32 gq[8], gk; };
struct Wr { u32 a; int n; u64 v; bool operator==(const Wr& o) const { return a == o.a && n == o.n && v == o.v; } };
static bool okaddr(u32 a) { return (a >= 0x80000000u && a < 0x94000000u) || (a >= 0xCC000000u && a < 0xCE000000u) || (a >= 0xE0000000u && a < 0xE0004000u); }
static double nan1(double d) { return d != d ? dbl(0x7FF8000000000000ull) : d; }
static u32 mask(int mb, int me) { u32 a = 0xFFFFFFFFu >> mb, b = 0xFFFFFFFFu << (31 - me); return mb <= me ? a & b : a | b; }

// what the two share: the floating-point and condition instructions
struct Both {
    static void cr(Cpu& c, int f, int v) { int s = 28 - 4 * f; c.cr = (c.cr & ~(15u << s)) | u32(v) << s; }
    static void cmpf(Cpu& c, int f, double a, double b) { cr(c, f, a != a || b != b ? 1 : a < b ? 8 : a > b ? 4 : 2); }
    static bool cond(Cpu& c, int bo, int bi, bool host) {
        bool ct = true; if (!(bo & 4)) { c.ctr = host ? c.ctr - 1 : u32(c.ctr - 1); ct = (host ? c.ctr != 0 : u32(c.ctr) != 0) != bool(bo & 2); }
        return ct && (bo & 16 || (c.cr >> (31 - bi) & 1) == u32(bo >> 3 & 1));
    }
    static double arith(int x, double a, double b, double c) {
        switch (x) { case 18: return a / b; case 20: return a - b; case 21: return a + b; case 22: return sqrt(b); case 25: return a * c; case 28: return fma(a, c, -b); case 29: return fma(a, c, b); case 30: return -fma(a, c, -b); case 31: return -fma(a, c, b); } throw Bad{"arith"}; }
    static double sng(double d) { return nan1(double(float(d))); }
    static bool fpu(Cpu& c, u32 w, bool host) {  // 59, 63
        D i(w); int x5 = i.x & 31; double A = c.f[i.a], B = c.f[i.b], C = c.f[i.c]; double& X = c.f[i.d];
        if (i.op == 59) { if (x5 == 24) { if (host) throw Bad{"fres left in"}; X = sng(1.0 / B); } else X = sng(arith(x5, A, B, C)); if (!host) c.p[i.d] = X; return true; }
        if (x5 == 23) { X = A >= 0 ? C : B; return true; }
        if (x5 == 26) { if (host) throw Bad{"frsqrte left in"}; X = nan1(1.0 / sqrt(B)); return true; }
        if (x5 == 18 || x5 == 20 || x5 == 21 || x5 == 22 || x5 == 25 || x5 >= 28) { X = nan1(arith(x5, A, B, C)); return true; }
        switch (i.x) {
        case 0: case 32: cmpf(c, i.d >> 2, A, B); return true; case 12: X = sng(B); if (!host) c.p[i.d] = X; return true;
        case 14: case 15: { double r = i.x == 14 ? nearbyint(B) : trunc(B); s64 v = B != B ? s64(0x80000000) : r >= 2147483647.0 ? 0x7FFFFFFF : r <= -2147483648.0 ? s64(-2147483648ll) : s64(r); X = dbl(0xFFF8000000000000ull | u32(v)); return true; }
        case 846: if (!host) break; X = double(s64(bits(B))); return true;
        case 40: X = dbl(bits(B) ^ 1ull << 63); return true; case 72: X = B; return true; case 136: X = dbl(bits(B) | 1ull << 63); return true; case 264: X = dbl(bits(B) & ~(1ull << 63)); return true;
        case 583: X = 0; return true; case 711: case 70: case 38: case 134: return true;
        }
        throw Bad{"fpu"};
    }
    static bool crop(Cpu& c, u32 w) { D i(w); int a = c.cr >> (31 - i.a) & 1, b = c.cr >> (31 - i.b) & 1, r; if (i.x == 0) { cr(c, i.d >> 2, c.cr >> (28 - 4 * (i.a >> 2)) & 15); return true; } if (i.x == 150) return true;
        switch (i.x) { case 33: r = !(a | b); break; case 129: r = a & !b; break; case 193: r = a ^ b; break; case 225: r = !(a & b); break; case 257: r = a & b; break; case 289: r = a == b; break; case 417: r = a | !b; break; case 449: r = a | b; break; default: throw Bad{"cr"}; }
        int s = 31 - i.d; c.cr = (c.cr & ~(1u << s)) | u32(r) << s; return true; }
};

static atomic<long> s_usual{0};
struct Run {
    const Lift& L; const vector<u32>& hostIns; Mem gm, hm; Cpu g, h; vector<Wr> gw, hw; bool guestSave = false; u32 fifo = 0x91000003u;  // where the next byte for the graphics chip has to go
   
    Run(const Lift& l, const vector<u32>& hi, u64 seed) : L(l), hostIns(hi), gm(l, seed), hm(l, seed) {}
    static constexpr u32 HB = 0x00100000u;
    u64 glr(u64 v) { return v; }
    // the game's instruction, as a Wii does it. returns the next address
    u32 guest(u32 pc) {
        u32 w = game::be32(&L.mem[pc - game::MEM1]); D i(w); Cpu& c = g; auto R = [&](int r) { return u32(c.r[r]); }; u32 next = pc + 4;
        auto rec = [&](u32 v) { if (i.rc) Both::cr(c, 0, int(v) < 0 ? 8 : v ? 4 : 2); };
        auto ea = [&](u32 a) { if ((a >> 25 == 0xCC000000u >> 25 && a >> 8 != 0xCC0080) || (a >= 0xC0000000u && a < 0xC1800000u) || (a >= 0xD0000000u && a < 0xD4000000u) || a >> 16 == 0xE000) { if (!L.hardware.count(pc)) { lock_guard<mutex> l(s_readMu); s_hard.insert({pc, a}); } throw Out(); } if (!okaddr(a) || (a + 8 > ctx::AT && a < ctx::AT + ctx::SIZE) || (a >> 20) == 0x910) throw Out(); return a; };
        auto load = [&](int op, int d, u32 a) { ea(a); if (L.at(a & ~3u) >= 0 && L.entries.count(a & ~3u)) { lock_guard<mutex> l(s_readMu); s_read.insert({a & ~3u, pc}); } switch (op & ~1) { case 32: c.r[d] = gm.get(a, 4); break; case 34: c.r[d] = gm.get(a, 1); break; case 40: c.r[d] = gm.get(a, 2); break; case 42: c.r[d] = u32(int(int16_t(gm.get(a, 2)))); break; case 48: c.f[d] = c.p[d] = nan1(fl(u32(gm.get(a, 4)))); break; case 50: c.f[d] = dbl(gm.get(a, 8)); break; } };
        auto put = [&](u32 a, int n, u64 v) { ea(a); if ((a >> 8) != 0xCC0080) { gm.put(a, n, v); } gw.push_back({a, n, v}); };
        auto store = [&](int op, int d, u32 a) { switch (op & ~1) { case 36: put(a, 4, R(d)); break; case 38: put(a, 1, R(d) & 255); break; case 44: put(a, 2, R(d) & 0xFFFF); break; case 52: put(a, 4, fb(float(c.f[d]))); break; case 54: put(a, 8, bits(c.f[d])); break; } };
        auto adc = [&](u32 a, u32 b, int ci) { u64 s = u64(a) + b + ci; c.ca = s >> 32; return u32(s); };
        u32 imm = i.imm;
        switch (i.op) {
        case 3: break; case 7: c.r[i.d] = R(i.a) * imm; break; case 8: c.r[i.d] = adc(~R(i.a), imm, 1); break; case 12: c.r[i.d] = adc(R(i.a), imm, 0); break; case 13: c.r[i.d] = adc(R(i.a), imm, 0); Both::cr(c, 0, int(R(i.d)) < 0 ? 8 : R(i.d) ? 4 : 2); break;
        case 10: { u32 a = R(i.a), b = w & 0xFFFF; Both::cr(c, i.d >> 2, a < b ? 8 : a > b ? 4 : 2); break; } case 11: { int a = R(i.a), b = i.imm; Both::cr(c, i.d >> 2, a < b ? 8 : a > b ? 4 : 2); break; }
        case 14: c.r[i.d] = u32((i.a ? R(i.a) : 0) + imm); break; case 15: c.r[i.d] = u32((i.a ? R(i.a) : 0) + (imm << 16)); break;
        case 16: if (w & 1) c.lr = next; if (Both::cond(c, i.d, i.a, false)) next = (w & 2 ? 0 : pc) + (i.imm & ~3); break;
        case 18: if (w & 1) c.lr = next; next = (w & 2 ? 0 : pc) + (int(w << 6) >> 6 & ~3); break;
        case 19: if (i.x == 16) { u32 t = c.lr; if (w & 1) c.lr = next; if (Both::cond(c, i.d, i.a, false)) next = t & ~3u; } else if (i.x == 528) { if (w & 1) c.lr = next; if (Both::cond(c, i.d, i.a, false)) { next = u32(c.ctr) & ~3u; if (!L.entries.count(next)) throw Out(); } } else if (i.x == 50) throw Out(); else Both::crop(c, w); break;
        case 20: { u32 m = mask(i.c, w >> 1 & 31), s = R(i.d), sh = i.b; u32 v = sh ? s << sh | s >> (32 - sh) : s; c.r[i.a] = (v & m) | (R(i.a) & ~m); rec(R(i.a)); break; }
        case 21: case 23: { u32 m = mask(i.c, w >> 1 & 31), s = R(i.d), sh = i.op == 21 ? i.b : R(i.b) & 31; u32 v = sh ? s << sh | s >> (32 - sh) : s; c.r[i.a] = v & m; rec(R(i.a)); break; }
        case 24: c.r[i.a] = R(i.d) | (w & 0xFFFF); break; case 25: c.r[i.a] = R(i.d) | w << 16; break; case 26: c.r[i.a] = R(i.d) ^ (w & 0xFFFF); break; case 27: c.r[i.a] = R(i.d) ^ w << 16; break;
        case 28: case 29: c.r[i.a] = R(i.d) & (i.op == 28 ? w & 0xFFFF : w << 16); Both::cr(c, 0, int(R(i.a)) < 0 ? 8 : R(i.a) ? 4 : 2); break;
        case 32: case 33: case 34: case 35: case 40: case 41: case 42: case 43: case 48: case 49: case 50: case 51: { u32 a = (i.a ? R(i.a) : 0) + imm; load(i.op, i.d, a); if (i.op & 1) c.r[i.a] = a; break; }
        case 36: case 37: case 38: case 39: case 44: case 45: case 52: case 53: case 54: case 55: { u32 a = (i.a ? R(i.a) : 0) + imm; store(i.op, i.d, a); if (i.op & 1) c.r[i.a] = a; break; }
        case 46: { u32 a = R(i.a) + imm; for (int r = i.d; r < 32; r++, a += 4) load(32, r, a); break; } case 47: { u32 a = R(i.a) + imm; for (int r = i.d; r < 32; r++, a += 4) store(36, r, a); break; }
        case 56: case 57: case 60: case 61: { const int G = w >> 12 & 7; if (G) {  // packed numbers
                const u32 fmt = c.gk >> G & 1 ? c.gq[G] : packed_fixed[G]; if (fmt == ~0u) throw Out();
                if ((fmt >> (i.op < 60 ? 24 : 8) & 63) > 15) throw Out();  /* no model has such a scale */ const int form = fmt >> (i.op < 60 ? 16 : 0) & 7, scale = int(fmt >> (i.op < 60 ? 24 : 8) << 26) >> 26; if (form < 4) throw Out(); u32 a = R(i.a) + (int(w << 20) >> 20); const int size = form & 1 ? 2 : 1, count = w >> 15 & 1 ? 1 : 2; double v[2] = {1, 1};
                if (a >> 8 == 0xCC0080) throw Out();
                for (int n = 0; n < count; n++) { ea(a + n * size); if (i.op < 60) { u32 x = u32(gm.get(a + n * size, size)); v[n] = form == 4 || form == 5 ? int(x) : form == 6 ? int(int8_t(x)) : int(int16_t(x)); }
                    else { double x = ldexp(n ? c.p[i.d] : c.f[i.d], scale), lo = form == 6 ? -128 : form == 7 ? -32768 : 0, hi = form == 4 ? 255 : form == 5 ? 65535 : form == 6 ? 127 : 32767; put(a + n * size, size, u32(x != x ? int(hi) : int(x < lo ? lo : x > hi ? hi : x)) & (size == 1 ? 0xFF : 0xFFFF)); } }
                if (i.op < 60) for (int n = 0; n < count; n++) v[n] = ldexp(v[n], -scale);
                if (i.op < 60) { if (count == 1) v[1] = 1; c.f[i.d] = v[0]; c.p[i.d] = v[1]; } if (i.op & 1) c.r[i.a] = a; break; }
            u32 a = R(i.a) + (int(w << 20) >> 20); bool one = w >> 15 & 1; int k = L.at(pc);
            if (L.save[k]) { if (i.op < 60) c.p[i.d] = dbl(gm.get(ea(a), 8)); else gm.put(ea(a), 8, bits(c.p[i.d])); break; }
            if (i.op < 60) { load(48, i.d, a); double p = c.f[i.d]; double q = 1; if (!one) { ea(a + 4); q = nan1(fl(u32(gm.get(a + 4, 4)))); } c.f[i.d] = p; c.p[i.d] = q; }
            else { guestSave = L.save[k]; put(a, 4, fb(float(c.f[i.d]))); if (!one) put(a + 4, 4, fb(float(c.p[i.d]))); if (guestSave) { gw.pop_back(); gw.pop_back(); guestSave = false; } } if (i.op & 1) c.r[i.a] = a; break; }
        case 59: case 63: Both::fpu(c, w, false); break;
        case 4: {
            double A = c.f[i.a], B = c.f[i.b], C = c.f[i.c], A1 = c.p[i.a], B1 = c.p[i.b], C1 = c.p[i.c], x, y; int x5 = i.x & 31, x6 = i.x & 63; if (L.save[L.at(pc)]) { const u32 a = ea(R(1) + R(i.b)); if (x6 == 6) c.p[i.d] = dbl(gm.get(a, 8)); else gm.put(a, 8, bits(c.p[i.d])); break; } if (x6 == 6 && !(w >> 7 & 7)) { u32 a = (i.a ? R(i.a) : 0) + R(i.b); if (a >> 8 == 0xCC0080) throw Out(); load(48, i.d, a); double p = c.f[i.d], q = 1; if (!(w >> 10 & 1)) { ea(a + 4); q = nan1(fl(u32(gm.get(a + 4, 4)))); } c.f[i.d] = p; c.p[i.d] = q; break; }
            if (x6 == 7 && !(w >> 7 & 7)) { u32 a = (i.a ? R(i.a) : 0) + R(i.b); if (a >> 8 == 0xCC0080) throw Out(); put(a, 4, fb(float(c.f[i.d]))); if (!(w >> 10 & 1)) put(a + 4, 4, fb(float(c.p[i.d]))); break; }
            if (i.x == 1014 || x6 == 6 || x6 == 7 || x6 == 38 || x6 == 39) throw Out(); auto S = Both::sng;
            if (x5 == 18 || x5 == 20 || x5 == 21 || x5 == 25 || x5 >= 28) x = S(Both::arith(x5, A, B, C)), y = S(Both::arith(x5, A1, B1, C1));
            else if (x5 == 23) x = A >= 0 ? C : B, y = A1 >= 0 ? C1 : B1; else if (x5 == 24) x = S(1 / B), y = S(1 / B1); else if (x5 == 26) x = S(1 / nan1(sqrt(B))), y = S(1 / nan1(sqrt(B1)));
            else if (x5 == 10) x = S(A + B1), y = C1; else if (x5 == 11) x = C, y = S(A + B1); else if (x5 == 12) x = S(A * C), y = S(A1 * C); else if (x5 == 13) x = S(A * C1), y = S(A1 * C1); else if (x5 == 14) x = S(fma(A, C, B)), y = S(fma(A1, C, B1)); else if (x5 == 15) x = S(fma(A, C1, B)), y = S(fma(A1, C1, B1));
            else if (i.x == 0 || i.x == 32) { Both::cmpf(c, i.d >> 2, A, B); break; } else if (i.x == 64 || i.x == 96) { Both::cmpf(c, i.d >> 2, A1, B1); break; }
            else if (i.x == 40) x = -B, y = -B1; else if (i.x == 72) x = B, y = B1; else if (i.x == 136) x = -fabs(B), y = -fabs(B1); else if (i.x == 264) x = fabs(B), y = fabs(B1); else if (i.x == 528) x = A, y = B; else if (i.x == 560) x = A, y = B1; else if (i.x == 592) x = A1, y = B; else if (i.x == 624) x = A1, y = B1; else throw Out();
            c.f[i.d] = x; c.p[i.d] = y; break; }
        case 31: {
            u32 a = R(i.a), b = R(i.b), s = R(i.d), e = (i.a ? a : 0) + b; int sh = b & 63;
            static const unordered_map<int, int> M{{23, 32}, {55, 33}, {87, 34}, {119, 35}, {279, 40}, {311, 41}, {343, 42}, {375, 43}, {535, 48}, {567, 49}, {599, 50}, {631, 51}, {151, 36}, {183, 37}, {215, 38}, {247, 39}, {407, 44}, {439, 45}, {663, 52}, {695, 53}, {727, 54}, {759, 55}};
            auto m = M.find(i.x); if (m != M.end()) { int o = m->second; if ((o >= 32 && o < 36) || (o >= 40 && o < 44) || (o >= 48 && o < 52)) load(o, i.d, e); else store(o, i.d, e); if (o & 1) c.r[i.a] = e; break; }
            auto D_ = [&](u32 v) { c.r[i.d] = v; rec(v); }; auto A_ = [&](u32 v) { c.r[i.a] = v; rec(v); };
            switch (i.x) {
            case 0: Both::cr(c, i.d >> 2, int(a) < int(b) ? 8 : int(a) > int(b) ? 4 : 2); break; case 32: Both::cr(c, i.d >> 2, a < b ? 8 : a > b ? 4 : 2); break;
            case 4: case 54: case 86: case 278: case 246: case 470: case 982: case 598: case 854: break; case 19: c.r[i.d] = c.cr; break;
            case 144: { u32 mk = 0; for (int q = 0; q < 8; q++) if (w >> (12 + q) & 1) mk |= 15u << 4 * q; c.cr = (c.cr & ~mk) | (s & mk); break; }
            case 534: c.r[i.d] = __builtin_bswap32(u32(gm.get(ea(e), 4))); break; case 790: c.r[i.d] = __builtin_bswap16(uint16_t(gm.get(ea(e), 2))); break; case 662: put(e, 4, __builtin_bswap32(s)); break; case 918: put(e, 2, __builtin_bswap16(uint16_t(s))); break; case 983: put(e, 4, u32(bits(c.f[i.d]))); break;
            case 339: { int n = (w >> 16 & 31) | (w >> 6 & 0x3E0); if (n == 8) c.r[i.d] = c.lr; else if (n == 9) c.r[i.d] = c.ctr; else throw Out(); break; } case 467: { int n = (w >> 16 & 31) | (w >> 6 & 0x3E0); if (n == 8) c.lr = s; else if (n == 9) c.ctr = s; else if (n >= 912 && n < 920) { c.gq[n - 912] = s; c.gk |= 1u << (n - 912); } else throw Out(); break; }
            case 28: A_(s & b); break; case 60: A_(s & ~b); break; case 444: A_(s | b); break; case 316: A_(s ^ b); break; case 412: A_(s | ~b); break; case 476: A_(~(s & b)); break; case 284: A_(~(s ^ b)); break; case 124: A_(~(s | b)); break;
            case 24: A_(sh > 31 ? 0 : s << sh); break; case 536: A_(sh > 31 ? 0 : s >> sh); break; case 792: c.ca = int(s) < 0 && (sh > 31 || (s & ((1ull << sh) - 1))); A_(sh > 31 ? int(s) >> 31 : int(s) >> sh); break; case 824: { int z = i.b; c.ca = int(s) < 0 && (s & ((1ull << z) - 1)); A_(int(s) >> z); break; }
            case 26: A_(s ? __builtin_clz(s) : 32); break; case 954: A_(int(int8_t(s))); break; case 922: A_(int(int16_t(s))); break;
            default: switch (i.x & 511) {
                case 10: D_(adc(a, b, 0)); break; case 138: D_(adc(a, b, c.ca)); break; case 8: D_(adc(~a, b, 1)); break; case 136: D_(adc(~a, b, c.ca)); break; case 202: D_(adc(a, 0, c.ca)); break; case 234: D_(adc(a, ~0u, c.ca)); break; case 200: D_(adc(~a, 0, c.ca)); break; case 232: D_(adc(~a, ~0u, c.ca)); break;
                case 266: D_(a + b); break; case 40: D_(b - a); break; case 235: D_(a * b); break; case 75: D_(u32(s64(int(a)) * int(b) >> 32)); break; case 11: D_(u32(u64(a) * b >> 32)); break; case 104: D_(-a); break;
                case 491: if (!b || (a == 0x80000000u && b == ~0u)) throw Out(); D_(int(a) / int(b)); break; case 459: if (!b) throw Out(); D_(a / b); break; default: throw Out(); }
            } break; }
        default: throw Out();
        }
        return next;
    }
    // ours, as a PS3 does it
    u32 pch; u64 hmem(u64 a) { if (a >> 32) { char t[60]; snprintf(t, 60, "address %016llx", (unsigned long long)a); throw Bad{t}; } return a; }
    void host(u32 w) {
        D i(w); Cpu& c = h; u32 next = pch + 4; u64 junk = mix(gw.size() * 77 + pch) << 32; auto R = [&](int r) { return c.r[r]; }; s64 imm = i.imm;
        auto rec = [&](u64 v) { if (i.rc) Both::cr(c, 0, s64(v) < 0 ? 8 : v ? 4 : 2); };
        auto put = [&](u64 a, int n, u64 v) { hmem(a); hm.put(u32(a), n, v); u32 q = u32(a); if (q >= ctx::AT && q < ctx::AT + ctx::SIZE) return; if (q >= 0x91000000u && q < 0x91100000u) { if (q != fifo) throw Bad{"the place in the graphics fifo"}; fifo += n; q = 0xCC008000u; } hw.push_back({q, n, v}); };
        // a PS3 stops the program at a float that is not at a multiple of 4
        auto even = [&](u64 a) { if (a >= 0x91000000u && a < 0x91100000u && a & 3) throw Bad{"alignment"}; };
        auto load = [&](int op, int d, u64 a) { hmem(a); u32 e = u32(a); switch (op & ~1) { case 32: c.r[d] = hm.get(e, 4); break; case 34: c.r[d] = hm.get(e, 1); break; case 40: c.r[d] = hm.get(e, 2); break; case 42: c.r[d] = s64(int16_t(hm.get(e, 2))); break; case 48: c.f[d] = nan1(fl(u32(hm.get(e, 4)))); break; case 50: c.f[d] = dbl(hm.get(e, 8)); break; default: throw Bad{"load"}; } };
        auto adc = [&](u64 a, u64 b, int ci) { __uint128_t s = (__uint128_t)a + b + ci; c.ca = int(s >> 64); return u64(s); };
        switch (i.op) {
        case 3: break; case 7: c.r[i.d] = R(i.a) * imm; break; case 8: c.r[i.d] = adc(~R(i.a), imm, 1); break; case 12: c.r[i.d] = adc(R(i.a), imm, 0); break;
        case 10: { u32 a = u32(R(i.a)), b = w & 0xFFFF; Both::cr(c, i.d >> 2, a < b ? 8 : a > b ? 4 : 2); break; } case 11: { int a = int(R(i.a)), b = i.imm; Both::cr(c, i.d >> 2, a < b ? 8 : a > b ? 4 : 2); break; }
        case 14: c.r[i.d] = (i.a ? R(i.a) : 0) + imm; break; case 15: c.r[i.d] = (i.a ? R(i.a) : 0) + imm * 65536; break;
        case 16: if (w & 1) c.lr = next; if (Both::cond(c, i.d, i.a, true)) next = pch + (i.imm & ~3); break; case 18: if (w & 1) c.lr = next; next = pch + (int(w << 6) >> 6 & ~3); break;
        case 19: if (i.x == 16) { u64 t = c.lr; if (w & 1) c.lr = next; if (Both::cond(c, i.d, i.a, true)) next = u32(hmem(t)) & ~3u; } else if (i.x == 528) { if (w & 1) c.lr = next; if (Both::cond(c, i.d, i.a, true)) next = u32(hmem(c.ctr)) & ~3u; } else Both::crop(c, w); break;
        case 20: { int mb = i.c, me = w >> 1 & 31; u32 s = u32(R(i.d)), sh = i.b, v = sh ? s << sh | s >> (32 - sh) : s; u64 m = mb <= me ? mask(mb, me) : 0xFFFFFFFF00000000ull | mask(mb, me); c.r[i.a] = ((u64(v) << 32 | v) & m) | (R(i.a) & ~m); rec(R(i.a)); break; }
        case 21: case 23: { int mb = i.c, me = w >> 1 & 31; u32 s = u32(R(i.d)), sh = i.op == 21 ? i.b : u32(R(i.b)) & 31, v = sh ? s << sh | s >> (32 - sh) : s; u64 m = mb <= me ? mask(mb, me) : 0xFFFFFFFF00000000ull | mask(mb, me); c.r[i.a] = (u64(v) << 32 | v) & m; rec(R(i.a)); break; }
        case 24: c.r[i.a] = R(i.d) | (w & 0xFFFF); break; case 25: c.r[i.a] = R(i.d) | u64(w & 0xFFFF) << 16; break; case 26: c.r[i.a] = R(i.d) ^ (w & 0xFFFF); break; case 27: c.r[i.a] = R(i.d) ^ u64(w & 0xFFFF) << 16; break;
        case 28: case 29: { u64 v = R(i.d) & (i.op == 28 ? w & 0xFFFF : u64(w & 0xFFFF) << 16); c.r[i.a] = v; Both::cr(c, 0, s64(v) < 0 ? 8 : v ? 4 : 2); break; }
        case 30: if ((w & 0xFFFF) != 0x0020) throw Bad{"rld"}; c.r[i.a] = u32(R(i.d)); break;
        case 32: case 33: case 34: case 35: case 40: case 41: case 42: case 43: case 48: case 49: case 50: case 51: { u64 a = (i.a ? R(i.a) : 0) + imm; load(i.op, i.d, a); if (i.op & 1) c.r[i.a] = a; break; }
        case 36: case 37: case 38: case 39: case 44: case 45: case 52: case 53: case 54: case 55: { u64 a = (i.a ? R(i.a) : 0) + imm; switch (i.op & ~1) { case 36: put(a, 4, u32(R(i.d))); break; case 38: put(a, 1, R(i.d) & 255); break; case 44: put(a, 2, R(i.d) & 0xFFFF); break; case 52: even(a); put(a, 4, fb(float(c.f[i.d]))); break; default: even(a); put(a, 8, bits(c.f[i.d])); } if (i.op & 1) c.r[i.a] = a; break; }
        case 46: { u64 a = R(i.a) + imm; for (int r = i.d; r < 32; r++, a += 4) load(32, r, a); break; } case 47: { u64 a = R(i.a) + imm; for (int r = i.d; r < 32; r++, a += 4) put(a, 4, u32(R(r))); break; }
        case 58: if (w & 3 || R(i.a) & 7) throw Bad{"ld"}; c.r[i.d] = hm.get(u32(hmem(R(i.a) + imm)), 8); break;
        case 62: { u64 a = R(i.a) + imm; if (w & 3) throw Bad{"std"}; hmem(a); hm.put(u32(a), 8, R(i.d)); break; }
        case 59: case 63: Both::fpu(c, w, true); break;
        case 31: {
            u64 a = R(i.a), b = R(i.b), s = R(i.d), e = (i.a ? a : 0) + b; int sh = int(b & 63); auto D_ = [&](u64 v) { c.r[i.d] = v; rec(v); }; auto A_ = [&](u64 v) { c.r[i.a] = v; rec(v); };
            switch (i.x) { case 278: break;  /* only asks for a line */
            case 0: Both::cr(c, i.d >> 2, int(a) < int(b) ? 8 : int(a) > int(b) ? 4 : 2); break; case 32: Both::cr(c, i.d >> 2, u32(a) < u32(b) ? 8 : u32(a) > u32(b) ? 4 : 2); break;
            case 4: case 598: case 854: break; case 19: c.r[i.d] = c.cr; break; case 144: { u32 mk = 0; for (int q = 0; q < 8; q++) if (w >> (12 + q) & 1) mk |= 15u << 4 * q; c.cr = (c.cr & ~mk) | (u32(s) & mk); break; }
            case 534: c.r[i.d] = __builtin_bswap32(u32(hm.get(u32(hmem(e)), 4))); break; case 790: c.r[i.d] = __builtin_bswap16(uint16_t(hm.get(u32(hmem(e)), 2))); break; case 662: put(e, 4, __builtin_bswap32(u32(s))); break; case 918: put(e, 2, __builtin_bswap16(uint16_t(s))); break; case 983: put(e, 4, u32(bits(c.f[i.d]))); break;
            case 339: { int n = (w >> 16 & 31) | (w >> 6 & 0x3E0); if (n == 8) c.r[i.d] = c.lr; else if (n == 9) c.r[i.d] = c.ctr; else throw Bad{"mfspr"}; break; } case 467: { int n = (w >> 16 & 31) | (w >> 6 & 0x3E0); if (n == 8) c.lr = s; else if (n == 9) c.ctr = s; else throw Bad{"mtspr"}; break; }
            case 21: c.r[i.d] = hm.get(u32(hmem(e)), 8); break; case 149: hm.put(u32(hmem(e)), 8, s); break;
            case 28: A_(s & b); break; case 60: A_(s & ~b); break; case 444: A_(s | b); break; case 316: A_(s ^ b); break; case 412: A_(s | ~b); break; case 476: A_(~(s & b)); break; case 284: A_(~(s ^ b)); break; case 124: A_(~(s | b)); break;
            case 24: A_(sh > 31 ? 0 : u32(u32(s) << sh)); break; case 536: A_(sh > 31 ? 0 : u32(s) >> sh); break; case 792: { int v = int(s); c.ca = v < 0 && (sh > 31 || (u32(v) & ((1ull << sh) - 1))); A_(s64(sh > 31 ? v >> 31 : v >> sh)); break; } case 824: { int v = int(s), z = i.b; c.ca = v < 0 && (u32(v) & ((1ull << z) - 1)); A_(s64(v >> z)); break; }
            case 26: A_(u32(s) ? __builtin_clz(u32(s)) : 32); break; case 954: A_(s64(int8_t(s))); break; case 922: A_(s64(int16_t(s))); break; case 986: A_(s64(int(s))); break;
            case 10: D_(adc(a, b, 0)); break; case 138: D_(adc(a, b, c.ca)); break; case 8: D_(adc(~a, b, 1)); break; case 136: D_(adc(~a, b, c.ca)); break; case 202: D_(adc(a, 0, c.ca)); break; case 234: D_(adc(a, ~0ull, c.ca)); break; case 200: D_(adc(~a, 0, c.ca)); break; case 232: D_(adc(~a, ~0ull, c.ca)); break;
            case 266: D_(a + b); break; case 40: D_(b - a); break; case 235: D_(u64(s64(int(a)) * int(b))); break; case 104: D_(0 - a); break;
            case 75: D_(junk | u32(s64(int(a)) * int(b) >> 32)); break; case 11: D_(junk | u32(u64(u32(a)) * u32(b) >> 32)); break; case 491: D_(junk | u32(int(a) / int(b))); break; case 459: D_(junk | u32(a) / u32(b)); break;
            default: { char t[40]; snprintf(t, 40, "31/%d", i.x); throw Bad{t}; }
            } break; }
        default: { char t[40]; snprintf(t, 40, "op %d", i.op); throw Bad{t}; }
        }
        pch = next;
    }
    // whether `v`, among our code, is where the game's place t went, or a jump there
    bool went(const Lift& L, int t, u64 v) { for (int q = 0; q < 3; q++) { if (HB + L.ins[t].host == v) return true; const u64 o = (v - HB) / 4; if (v < HB || o >= L.out.size() || L.out[o] >> 26 != 18 || L.out[o] & 3) return false; v += int(L.out[o] << 6) >> 6; } return false; }
    int go(u32 start, u64 seed, int limit, string& why, u32& where, bool inside = false) {
        u64 q = seed; auto rnd = [&] { return q = mix(q); };
        for (int r = 0; r < 32; r++) { u64 k = rnd(); u32 v; switch (k & 7) { case 0: case 1: case 2: case 3: v = 0x80D00000u + (u32(k >> 8) & 0x3FFFC); break; case 4: v = u32(k >> 8) & 0x3F; break; case 5: v = -(u32(k >> 8) & 0x3F); break; case 6: v = 0; break; default: v = u32(k >> 16); } g.r[r] = v; h.r[r] = rnd() << 32 | v; g.f[r] = h.f[r] = double(float(int(rnd() & 0xFFFF) - 0x8000) / 32.f); g.p[r] = double(float(int(rnd() & 0xFFFF) - 0x8000) / 32.f); hm.put(ctx::AT + 8 * r, 8, bits(g.p[r])); }
        if (inside) for (int r = 0; r < 32; r++) h.r[r] = u32(h.r[r]);  // begun in the middle of a function: addresses are whole there
        g.r[1] = h.r[1] = 0x80DF0000u; g.r[13] = game::SDA; h.r[13] = game::R13; g.gk = 0; g.r[2] = game::SDA2; g.cr = h.cr = u32(rnd()); g.ca = h.ca = rnd() & 1; g.ctr = h.ctr = u32(rnd() & 63) + 1;
        g.lr = 0x80000100u; h.lr = 0xF000; hm.put(game::R13 + ctx::FIFO, 4, 0x91000003u); hm.put(game::R13 + ctx::ONE, 4, 0x3F800000u); hm.put(game::R13 + ctx::TRAP, 4, 0xE000); { static const float limit[8] = {255, 0, 65535, 0, 127, -128, 32767, -32768}; for (int z = 0; z < 8; z++) hm.put(game::R13 + ctx::LIMIT + 4 * z, 4, fb(limit[z])); for (int z = 0; z < 16; z++) { hm.put(game::R13 + ctx::SCALE + 4 * z, 4, fb(ldexpf(1, -z))); hm.put(game::R13 + ctx::UPSCALE + 4 * z, 4, fb(ldexpf(1, z))); } }
        // jumps through a register find their way in the game's code area; only ours reads it there
        int k = L.at(start); u32 pc = start; pch = HB + L.ins[k].host; int steps = 0;
        u32 sure = ~0u;  // floats that code may count on: after a call only those a function has to keep, and what it gives back
        u32 regs = ~0u;  // the same for registers: the converter says that nobody reads the others, and here is where that would show
        bool lost7 = false;
        vector<char> spare; u32 row = HB + L.ins[k].host;  // writes that need not be the same; where the instructions that changed places with each other begin
        try {
            for (; steps < limit; steps++) {
                where = pc; k = L.at(pc); const Lift::Ins& n = L.ins[k]; if (L.hardware.count(pc) || pc == game::REAL_MODE) throw Out();  /* stood in for: ps3/src/runtime.cpp */ if (L.odd.count("branch out of the code") && false) break;
                if (stood.count(pc)) throw Out();  /* left to ps3/src/runtime.cpp */ const u32 before = sure; const u32 wasRegs = regs, me = game::be32(&L.mem[pc - game::MEM1]);
                { const u32 reads = g_moves(me, false), lost = reads & ~regs; if (reads != ~0u && lost && !L.given[k]) { char x[60]; snprintf(x, 60, "reads r%d, lost in a call", __builtin_ctz(lost)); throw Bad{x}; } }
                {   // the table that pointer comes from has to be somewhere
                    D q(me); if (q.op == 32 && q.a && q.a != 2 && q.a != 13) for (int j = 1; j < 14 && k + j + 2 < int(L.ins.size()); j++) { D n(L.ins[k + j].w); if (n.op == 32 && n.a == q.d && L.ins[k + j + 1].w == (0x7C0903A6u | n.d << 21)) {
                        for (auto& u : game::USUAL) if (u.at == L.ins[k + j + 2].at) { const u32 a = u32(g.r[q.a]) + q.imm; if (a >= 0x80D00000u && a < 0x80DF0000u && !(a & 3)) { const u32 v = 0x80D00000u + (u32(rnd()) & 0x3FFFC); gm.put(a, 4, v); hm.put(a, 4, v); } } break; } if (g_moves(L.ins[k + j].w, true) >> q.d & 1) break; } }
                {   // the pointer the next instructions call: every other time the one they mostly do (usual.h)
                    D q(me); if (q.op == 32 && k + 2 < int(L.ins.size()) && L.ins[k + 1].w == (0x7C0903A6u | q.d << 21) && q.a > 2 && q.a != 13) for (auto& u : game::USUAL) if (u.at == pc + 8 && rnd() & 1) { const u32 a = u32(g.r[q.a]) + q.imm; if (a >= 0x80D00000u && a < 0x80DF0000u && !(a & 3)) { gm.put(a, 4, u.to); hm.put(a, 4, u.to); } } }
                { D q(me); const bool names = (q.op == 16 && !(q.d & 16) && q.a >= 28) || (q.op == 19 && ((q.x == 16 || q.x == 528) ? !(q.d & 16) && q.a >= 28 : q.x != 150 && (q.a >= 28 || q.b >= 28))); if (lost7 && names) throw Bad{"reads cr7, lost in a call"};
                  if (((q.op == 10 || q.op == 11) && q.d >> 2 == 7) || ((q.op == 63 || q.op == 31 || q.op == 4) && (q.x == 0 || q.x == 32) && q.d >> 2 == 7) || (q.op == 31 && q.x == 144)) lost7 = false; }
                u32 np = guest(pc); if (me == 0x4E800421u && np != pc + 4) for (auto& u : game::USUAL) if (u.at == pc && u.to == np) s_usual++; regs |= g_moves(me, true); if (me == 0x4E800020u && np != 0x80000100u) regs &= ~0x1FE1u | L.stays[k];
                { const u32 gi = game::be32(&L.mem[pc - game::MEM1]); sure |= f_writes(gi); if (gi & 1 && (gi >> 26 == 18 || gi >> 26 == 16 || gi >> 26 == 19) && np != pc + 4) sure &= L.flive[k];  /* what the caller no longer needs is saved all the same */ if (gi == 0x4E800020u && np != 0x80000100u) sure &= 0xFFFFC000u | L.after_call; }
                { D wi(game::be32(&L.mem[pc - game::MEM1])); spare.resize(gw.size(), wi.op == 54 && wi.a == 1 && wi.d >= 14 && !(before >> wi.d & 1)); if (L.given[k] && !(wasRegs >> wi.d & 1) && !spare.empty()) spare.back() = 1; }  /* a function saves what its caller no longer needs */
                if (!L.whole[k] && np == pc + 4) { pc = np; continue; }  // ours has not done all of this yet
                u32 end = HB + n.host + 4 * (n.n + (n.wide ? 2 : 0)); int guard = 0;
                while (pch >= row && pch < end) {
                    u32 off = (pch - HB) / 4; if (off >= hostIns.size()) throw Bad{"left the code"}; u32 w = hostIns[off]; bool ownb = pch == end - 4;
                    // the look-up of a jump: the table's word
                    if ((w & 0xFFE0FFFFu) == 0x80400000u && (w == 0x80420000u || (L.at(u32(h.r[w >> 16 & 31])) >= 0 && L.entries.count(u32(h.r[w >> 16 & 31]))))) { u32 t = u32(hmem(h.r[w >> 16 & 31])); int g2 = L.at(t); if (g2 < 0) throw Out(); h.r[2] = HB + L.ins[g2].host; pch += 4; continue; }
                    host(w); if (++guard > 60 + int(end - row) / 4) throw Bad{"loop"}; if (ownb) break;
                }
                // our link register holds our own addresses
                for (size_t z = 0; z < gw.size() || z < hw.size(); z++) { if (z >= gw.size() || z >= hw.size()) throw Bad{"number of writes"}; Wr a = gw[z], b = hw[z]; if (a.a >> 8 == 0xCC0080) a.a = 0xCC008000u; if (a.v != b.v && a.n == 4) { int t = L.at(u32(a.v)); if (t >= 0 && (went(L, t, b.v) || went(L, t, b.v + 8))) b.v = a.v; else if (a.v == 0x80000100u && b.v == 0xF000) b.v = a.v; } if (a.a == 0xCC008000u && b.a == a.a && a.n == 4 && b.n == 4 && fl(u32(a.v)) != fl(u32(a.v)) && fl(u32(b.v)) != fl(u32(b.v))) continue;  /* no number: this program has one way to write it, a PS3 leaves the bits */
                if (spare[z] || (a.a == b.a && a.v == game::SDA && b.v == game::R13)) continue;
                if (!(a == b)) { char t[120]; snprintf(t, 120, "write %08X/%d=%llx, ours %08X/%d=%llx", a.a, a.n, (unsigned long long)a.v, b.a, b.n, (unsigned long long)b.v); throw Bad{t}; } } gw.clear(); hw.clear(); spare.clear();
                for (int r = 0; r < 32; r++) if (r != 2 && r != 13 && (L.glive[k] & regs) >> r & 1 && u32(g.r[r]) != u32(h.r[r])) { if (u32(g.r[r]) >> 16 == 0xE000 && u32(h.r[r]) == (game::LOCKED_CACHE | u32(g.r[r]) & 0xFFFF)) continue; int t = L.at(u32(g.r[r])); if ((t >= 0 && (went(L, t, u32(h.r[r])) || went(L, t, u32(h.r[r]) + 8))) || (u32(g.r[r]) == 0x80000100u && u32(h.r[r]) == 0xF000)) continue; char x[90]; snprintf(x, 90, "r%d %08X, ours %016llx", r, u32(g.r[r]), (unsigned long long)h.r[r]); throw Bad{x}; }
                for (int r = 0; r < 32; r++) if ((L.flive[k] & sure) >> r & 1 && bits(g.f[r]) != bits(h.f[r])) { char x[90]; snprintf(x, 90, "f%d %g, ours %g", r, g.f[r], h.f[r]); throw Bad{x}; }
                const bool jumpsNext = k + 1 < int(L.ins.size()) && (L.ins[k + 1].w == 0x4E800421u || L.ins[k + 1].w == 0x4E800420u) && L.ins[k + 1].at == pc + 4 && (n.w & 0xFC1FFFFFu) == 0x7C0903A6u;
                if (jumpsNext && L.at(u32(g.ctr)) < 0) throw Out();
                // cr7 belongs to nobody in a call: that nobody reads it is looked at above
                const u32 ours7 = h.cr & 15; const bool jumped = n.w == 0x4E800421u || n.w == 0x4E800420u; if ((jumpsNext || jumped) && (g.cr ^ h.cr) & 15) lost7 = true; if (jumpsNext || jumped) h.cr = (h.cr & ~15u) | (g.cr & 15);
                if (g.cr != h.cr) { char x[60]; snprintf(x, 60, "cr %08X, ours %08X", g.cr, h.cr); throw Bad{x}; } if (g.ca != h.ca) throw Bad{"carry"}; if (u32(g.ctr) == ~0u) throw Out(); if (u32(g.ctr) != u32(h.ctr) && L.at(u32(g.ctr)) < 0) throw Bad{"ctr"}; if (h.ctr >> 32) throw Bad{"ctr, top half"};
                if (h.r[1] >> 32) throw Bad{"stack pointer"}; if (h.r[13] != game::R13) throw Bad{"r13"};
                for (int q = 0; q < 3 && L.at(np) >= 0 && pch != HB + L.ins[L.at(np)].host && pch >= HB; q++) { const size_t off = (pch - HB) / 4; if (off < hostIns.size() && hostIns[off] >> 26 == 18 && !(hostIns[off] & 3)) host(hostIns[off]); else break; }   // jumps to where the piece went
                int nk = L.at(np); if (np == 0x80000100u) { if (pch != 0xF000) throw Bad{"return"}; return steps + 1; }
                // a jump through a register made of a random number
                if (nk < 0) return steps + 1;
                if (pch == np) throw Out();  // a return to a random number
                if (pch != HB + L.ins[nk].host) { char x[80]; snprintf(x, 80, "goes to %08X, ours not", np); throw Bad{x}; }
                pc = np; row = pch; if (jumpsNext) h.cr = (h.cr & ~15u) | ours7; if (!jumpsNext && h.ctr >= HB && h.ctr < HB + 0x1000000) h.ctr = g.ctr = 1;
            }
        } catch (Out&) { return steps + 1; } catch (Bad& b) { why = b.s; return -1; }
        return steps;
    }
};
int main(int c, char** v) {
    static Lift L; if (!L.load(v[1])) return 1; L.run(); for (auto& t : L.traps) stood.insert(t.at); int runs = c > 2 ? atoi(v[2]) : 4; vector<u32> starts; for (u32 a : L.entries) if (L.at(a) >= 0) starts.push_back(a);
    vector<atomic<uint8_t>> hit(L.ins.size()); atomic<size_t> next{0}; atomic<long long> total{0}; atomic<int> fails{0}; mutex mu; map<string, int> kinds; vector<thread> th;
    for (int t = 0; t < 8; t++) th.emplace_back([&] { for (;;) { size_t n = next++; if (n >= starts.size() * runs) return; u32 a = starts[n % starts.size()]; u64 seed = mix(n * 1000003 + 5); Run r(L, L.out, seed); string why; u32 where = 0; int k = r.go(a, seed, 400, why, where);
        if (k < 0) { fails++; lock_guard<mutex> g(mu); string key = why.substr(0, why.find(' ')); if (kinds[key]++ < 6) printf("from %08X at %08X (%08X): %s\n", a, where, game::be32(&L.mem[where - game::MEM1]), why.c_str()); } else total += k; } });
    for (auto& t : th) t.join();
    // the places that call through a pointer and mostly come to the same function: begun in the same row of instructions
    int wrong = 0; map<u32, int> seenAt; for (auto& u : game::USUAL) { int b = L.at(u.at); while (b > 0 && !L.ins[b].leader && L.ins[b - 1].at + 4 == L.ins[b].at) b--; const long was = s_usual;
        for (int q = 0; q < 150; q++) { Run r(L, L.out, mix(u.at * 977ull + q)); string why; u32 where = 0; const int got = r.go(L.ins[b].at, mix(u.at + q * 7919ull), 400, why, where, true); if (getenv("SIM_SAY") && q < 4) printf("  %08X from %08X: %d at %08X, ctr %08X\n", u.at, L.ins[b].at, got, where, u32(r.g.ctr)); if (got < 0 && wrong++ < 12) printf("inside, from %08X at %08X: %s\n", L.ins[b].at, where, why.c_str()); }
        if (s_usual == was) printf("never came to the usual one: %08X\n", u.at); }
    printf("inside: %d runs differ\n", wrong);
    for (auto& e : s_hard) printf("hardware not recognized: %08X (%08X) goes to %08X\n", e.first, game::be32(&L.mem[e.first - game::MEM1]), e.second);
    for (auto& e : s_read) printf("read as data, but a place: %08X (%08X) by %08X\n", e.first, game::be32(&L.mem[e.first - game::MEM1]), e.second);
    printf("read after a call: floats %08X, second halves %08X\n", L.after_call, L.after_call2);
    printf("the usual target reached %ld times\n", s_usual.load());
    printf("%zu beginnings x %d, %lld instructions compared, %d runs differ\n", starts.size(), runs, total.load(), fails.load()); for (auto& e : kinds) printf("  %6d %s\n", e.second, e.first.c_str());
}
