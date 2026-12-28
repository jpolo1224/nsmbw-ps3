#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <type_traits>
#include <vector>
template <class T> T rd(const uint8_t* p) { T v = 0; for (unsigned i = 0; i < sizeof v; i++) v = T(uint64_t(v) << 8 | p[i]); return v; }
static uint64_t seed = 7; static uint32_t rnd(uint32_t n) { seed = seed * 6364136223846793005ull + 1442695040888963407ull; return uint32_t(seed >> 33) % n; }
static std::vector<uint64_t> told; static const uint8_t* base;
static uint32_t s_regs[256];
struct Sink { void* ctx = nullptr;
    void load_cp(void*, uint8_t r, uint32_t v) { told.push_back(1ull << 60 | uint64_t(r) << 32 | v); }
    void load_xf(void*, uint16_t a, const uint32_t* v, unsigned n) { told.push_back(2ull << 60 | uint64_t(a) << 32 | n); }
    void load_bp(void*, uint32_t w) { const uint8_t r = w >> 24; uint32_t v = w & 0xFFFFFF; if (r == 0xFE) { s_regs[r] = v; return; } const uint32_t m = s_regs[0xFE]; if (m != 0xFFFFFF) { v = (s_regs[r] & ~m) | (v & m); s_regs[0xFE] = 0xFFFFFF; } const bool acts = r == 0x45 || r == 0x47 || r == 0x48 || r == 0x52 || (r >= 0x64 && r <= 0x68); if (v != s_regs[r] || acts) told.push_back(3ull << 60 | uint64_t(r) << 32 | v); s_regs[r] = v; }
    void load_index(void*, uint8_t o, uint16_t i, uint16_t a, uint8_t n) { told.push_back(4ull << 60 | uint64_t(o) << 40 | uint64_t(i) << 24 | uint64_t(a) << 8 | n); }
    const uint8_t* load_rows(const uint8_t* p, const uint8_t* end) { for (; end - p >= 5 && (*p & 0xE7) == 0x20; p += 5) { const uint32_t w = uint32_t(p[1]) << 24 | p[2] << 16 | p[3] << 8 | p[4]; load_index(nullptr, *p, uint16_t(w >> 16), uint16_t(w & 0xFFF), uint8_t((w >> 12 & 15) + 1)); } return p; }
    void draw(void*, uint8_t k, unsigned vat, uint16_t n, const uint8_t* v, uint32_t size) { told.push_back(5ull << 60 | uint64_t(k) << 48 | uint64_t(v - base) << 24 | uint64_t(n) << 8 | size); }
    void draw_run(void*, unsigned vat, const uint8_t* p, uint32_t bytes, uint32_t prims, uint32_t corners, uint32_t index, uint32_t size) { told.push_back(6ull << 60 | uint64_t(p - base) << 32 | bytes); told.push_back(uint64_t(prims) << 40 | uint64_t(corners) << 20 | index); } } sink;
static Sink* s_sink = &sink; struct { bool now = false; } s_skip; static uint64_t s_draws, s_lists, s_unknown; static uint32_t s_vcdLo, s_vcdHi, s_vatA[8], s_vatB[8], s_vatC[8], s_size[8]; static uint8_t s_sizeKnown; static bool SEES = false;
static uint8_t mem[1 << 16]; static uint32_t stamp[1 << 8], seq = 1; static bool forget;
static uint32_t dirty_seq() { return forget ? ++seq : seq; }
static uint32_t off(uint32_t a) { return a - uint32_t(uintptr_t(mem)); }
static int dirty_since(uint32_t a, uint32_t n, uint32_t s) { if (forget) return 1; for (uint32_t i = off(a) >> 8; i <= (off(a) + n - 1) >> 8; i++) if (stamp[i] > s) return 1; return 0; }
static void mark(uint32_t a, uint32_t n) { seq++; for (uint32_t i = a >> 8; i <= (a + n - 1) >> 8; i++) stamp[i] = seq; }
static void before() {} static void loadBp(uint32_t w) { sink.load_bp(nullptr, w); } static void saw(const uint8_t*, uint8_t, uint8_t, uint32_t, uint32_t) {} static void lost(const uint8_t*, const uint8_t*, const uint8_t*, bool) {} static void ps3_log(const char*, ...) {} static bool inRam(uint32_t, uint32_t) { return false; }
static uint32_t s_picture; struct Memory { static bool Contains(uint32_t, uint32_t) { return false; } };
#include "../../out/check/lists.inc"

struct List { uint32_t at, n; }; static List lists[40];
static void make(List& l) {
    uint8_t* p = mem + l.at; uint8_t* const end = p + 1400; auto b = [&](uint32_t v) { *p++ = v; }; auto w = [&](uint32_t v) { for (int i = 24; i >= 0; i -= 8) b(v >> i); };
    b(8); b(0x50); w(0x200 | rnd(2) << 11 | rnd(3) << 13); b(8); b(0x60); w(rnd(3)); b(8); b(0x70); w(rnd(2) | 4 << 1 | 5 << 14 | rnd(8) << 21 | 1 << 30);
    // sizes as the reader has them
    s_sizeKnown = 0; { const uint8_t* q = mem + l.at; for (int i = 0; i < 3; i++, q += 6) loadCp(q[1], rd<uint32_t>(q + 2)); } const uint32_t size = vertexSize(0); told.clear();
    while (p < end - 400) switch (rnd(13)) {
        case 12: for (int k = rnd(5); k >= 0; k--) { b(0x61); b(0xFE); b(0); b(0); b(rnd(4)); if (!rnd(6)) continue; b(0x61); b(rnd(9) ? 0xC0 + rnd(3) : 0xE0 + rnd(2)); b(0); b(0); b(rnd(4)); } break;  // a mask and what it is for
        case 0: b(0x61); b(rnd(3) ? 0x28 + rnd(3) : 0xFE); b(0); b(0); b(rnd(4)); break;
        case 1: for (int k = rnd(5); k >= 0; k--) { b(0x61); b(0xC0 + rnd(3)); b(0); b(0); b(rnd(2)); } break;
        case 2: b(0x10); w(3 << 16 | rnd(9)); for (int i = 0; i < 4; i++) w(rnd(9)); break;
        case 3: for (int k = rnd(40); k >= 0; k--) b(0); break;
        case 4: b(0x20); w(rnd(1 << 28)); break;
        default: { static const uint8_t kind[] = {0x98, 0x98, 0x98, 0x90, 0x80, 0xA0, 0xA8}; for (int k = 1 + rnd(6); k > 0 && p < end - 400; k--) { const uint32_t n = 3 + rnd(12); b(kind[rnd(7)]); b(n >> 8); b(n); for (uint32_t i = 0; i < n * size; i++) b(rnd(256)); } } }
    l.n = uint32_t(p - (mem + l.at)); while (l.n & 31) { *p++ = 0; l.n++; }
}
int main(int c, char** v) {
    base = mem; for (int i = 0; i < 40; i++) { lists[i].at = i * 1536; make(lists[i]); } s_bpNow = s_regs; int bad = 0; const int runs = atoi(v[1]); long long calls = 0;
    static Kept k2[KEPT]; static uint32_t regs[2][256]; regs[0][0xFE] = regs[1][0xFE] = 0xFFFFFF; memcpy(s_regs, regs[0], sizeof s_regs);
    for (int r = 0; r < runs; r++) {
        s_picture++;
        if (!rnd(4)) { List& l = lists[rnd(40)]; make(l); mark(l.at, 1536); }
        if (!rnd(10)) mark(rnd(65000), 1);
        for (int k = 0; k < 40; k++) {
            const List& l = lists[k]; std::vector<uint64_t> first;
            const uint32_t lo = s_vcdLo, hi = s_vcdHi, a = s_vatA[0];
            memcpy(s_regs, regs[0], sizeof s_regs); told.clear(); parse(mem + l.at, l.n, true); first = told; memcpy(regs[0], s_regs, sizeof s_regs);
            // the same with nothing remembered: every register goes through, every shape is looked at anew
            memcpy(k2, s_kept, sizeof k2); memset(s_kept, 0, sizeof s_kept); s_bpNow = nullptr; memcpy(s_regs, regs[1], sizeof s_regs); s_vcdLo = lo; s_vcdHi = hi; s_vatA[0] = a; s_sizeKnown = 0;
            told.clear(); parse(mem + l.at, l.n, true); memcpy(regs[1], s_regs, sizeof s_regs); s_bpNow = s_regs; memcpy(s_kept, k2, sizeof k2); calls += told.size();
            if (first != told || memcmp(regs[0], regs[1], sizeof regs[0])) if (bad++ < 5) printf("round %d list %d differs: %zu and %zu\n", r, k, first.size(), told.size());
        }
    }
    printf("%d of %d lists differ; %lld things handed over, %llu ends known, %llu looked for, %llu changed unsaid, %llu registers held it already\n", bad, runs * 40, calls, (unsigned long long)s_keptHits, (unsigned long long)s_keptMade, (unsigned long long)s_keptWrong, (unsigned long long)s_bpSame);
    return bad != 0 || s_unknown;
}
