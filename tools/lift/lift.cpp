#include <sstream>
// The game's code for the PS3's processor.
//
// Both consoles speak PowerPC, so most instructions stay as they are. What has to change:
//  - The PS3 calculates addresses with 64 bits. A register used as an address must have its top half clear. Clearing it
//    changes nothing for the game, which only ever looks at the lower half, so it is done once and remembered.
//  - Results are compared with zero, and carries are counted, on 64 bits.
//  - Floats come in pairs on the Wii; the second halves live in the shared block (ctx::PS1).
//  - Jumps through a register: the place the game's code had in memory holds, for each instruction, where it is now.
//  - r2 is free: what the game reached with it is as near to r13. It is our one spare register.
#include "lift.h"
#include <functional>
#include "../ppu.h"
#include "usual.h"
#include "ahead.h"
#include "soon.h"
const std::map<uint32_t, std::vector<uint32_t>> OWN = {  // small functions written for the PS3 by hand: own.S
#include "own.inc"
};
#include <cstdio>
#include <cstdlib>
#include <cstring>
using namespace std;
typedef uint32_t u32;

static vector<uint8_t> rd(const string& p) { vector<uint8_t> b; FILE* f = fopen(p.c_str(), "rb"); if (!f) return b; fseek(f, 0, 2); b.resize(ftell(f)); rewind(f); if (fread(b.data(), 1, b.size(), f) != b.size()) b.clear(); fclose(f); return b; }

bool Lift::load(const string& disc) {
    mem.assign(game::IMAGE_END - game::MEM1, 0); im.mem = mem.data(); im.user = this;
    im.pointer = [](void* u, u32, u32 v) { if (!(v & 3)) ((Lift*)u)->entries.insert(v); };
    auto dol = rd(disc + "/sys/main.dol"); vector<uint8_t> rel[4]; const uint8_t* p[4]; size_t n[4];
    for (int i = 0; i < 4; i++) {
        auto z = rd(disc + "/files/rels/" + game::modules[i].name + ".rel.LZ"); rel[i].resize(game::lz_size(z.data(), z.size()));
        if (rel[i].empty() || !game::lz_unpack(z.data(), z.size(), rel[i].data(), rel[i].size())) { fprintf(stderr, "can't unpack %s\n", game::modules[i].name); return false; }
        p[i] = rel[i].data(); n[i] = rel[i].size();
    }
    if (!game::load_dol(im, dol.data(), dol.size()) || !game::load_modules(im, p, n)) { fprintf(stderr, "%s\n", im.error); return false; }
    // what is asked for ahead: tools/lift/ahead.h, or for a test LIFT_AHEAD=<file with "place distance" lines>
    if (const char* name = getenv("LIFT_AHEAD")) { if (FILE* f = fopen(name, "r")) { char s[200]; unsigned p; int d; while (fgets(s, sizeof s, f)) if (sscanf(s, "%x %d", &p, &d) == 2) ahead[p].push_back(d); fclose(f); } }
    else for (auto& a : BY_DISTANCE) if (a.at) ahead[a.at].push_back(a.by);
    // what is needed soon after a place: tools/lift/soon.h, or for a test LIFT_SOON=<file with "place what code|data" lines>
    if (const char* name = getenv("LIFT_SOON")) { if (FILE* f = fopen(name, "r")) { char l[200], k[8]; unsigned p, a; while (fgets(l, sizeof l, f)) if (sscanf(l, "%x %x %7s", &p, &a, k) == 3) soon.insert({p, {a, k[0] == 'c'}}); fclose(f); } }
    else { for (auto& a : game::SOON_CODE) if (a.at) soon.insert({a.at, {a.what, true}}); for (auto& a : game::SOON_DATA) if (a.at) soon.insert({a.at, {a.what, false}}); }
    // which pieces ran in recorded play: a bit for each instruction of the game's code, from tools/often.py
    if (FILE* f = fopen(getenv("LIFT_OFTEN") ? getenv("LIFT_OFTEN") : "tools/lift/often.bin", "rb")) { uint32_t a = 0x80004000u; for (int c; (c = fgetc(f)) != EOF; a += 32) for (int b = 0; b < 8; b++) if (c >> b & 1) often.insert(a + 4 * b); fclose(f); }
    return true;
}

// ---- building instructions
static u32 Df(int op, int d, int a, int i) { return u32(op) << 26 | d << 21 | a << 16 | (i & 0xFFFF); }
static u32 Xf(int op, int d, int a, int b, int x, int rc = 0) { return u32(op) << 26 | d << 21 | a << 16 | b << 11 | x << 1 | rc; }
static u32 clr(int a, int s) { return u32(30) << 26 | s << 21 | a << 16 | 0 << 11 | 0 << 6 | 1 << 5; }  // clrldi a,s,32
// A result compared with 0 as 32 bits. The forms that do it by themselves (rlwinm. extsw. extsb. srawi. ...) are among the
// instructions a PS3 takes from its slow microcode, as are lha, lmw and stmw: what they do is written out below.
static u32 test(int r) { return Df(11, 0, r, 0); }
// Is r2 among the whole-number registers of one of our instructions? Shifts and constants lie where others name a register
static bool names_r2(u32 w) {
    const u32 h = w >> 26, d = w >> 21 & 31, a = w >> 16 & 31, b = w >> 11 & 31, x = w >> 1 & 1023;
    if (h == 59 || h == 63 || h == 4 || h == 16 || h == 18 || h == 19) return false;
    if (h >= 48 && h < 56) return a == 2;
    if (h == 10 || h == 11) return a == 2;
    if (h == 46 || h == 47) return true;
    if (h == 30) return d == 2 || a == 2 || (b == 2 && (w >> 2 & 7) == 4);
    if (h == 31) {
        if (x == 339 || x == 467 || x == 371) return d == 2;
        if (x == 824 || x == 826 || x == 827) return d == 2 || a == 2;
        return d == 2 || a == 2 || b == 2;
    }
    if (h == 23) return d == 2 || a == 2 || b == 2;
    return d == 2 || a == 2;    // the rest has a constant or a shift in b's place
}
static u32 extsw(int a, int s, int rc = 0) { return Xf(31, s, a, 0, 986, rc); }
static u32 mr(int a, int s) { return Xf(31, s, a, s, 444); }
static u32 ld(int d, int off) { return Df(58, d, 13, off); }
static u32 st(int d, int off) { return Df(62, d, 13, off); }
static u32 mfs(int d, int s) { return Xf(31, d, s & 31, s >> 5, 339); }
static u32 mts(int d, int s) { return Xf(31, d, s & 31, s >> 5, 467); }
static u32 lfd(int d, int off) { return Df(50, d, 13, off); }
static u32 stfd(int d, int off) { return Df(54, d, 13, off); }
static u32 fmr(int d, int b) { return Xf(63, d, 0, b, 72); }
static u32 Af(int op, int d, int a, int b, int c, int x) { return u32(op) << 26 | d << 21 | a << 16 | b << 11 | c << 6 | x << 1; }

// clean: fine as an address, if it is one at all (li and lha may leave a small negative number); strict: the top half is clear for sure
struct State { u32 clean, strict; u32 known; u32 near; u32 val[32]; u32 gknown; u32 gval[8]; };  // near: may be a hardware address with something added
static bool same(const State& a, const State& b) { if (a.clean != b.clean || a.strict != b.strict || a.known != b.known || a.near != b.near) return false; for (int i = 0; i < 32; i++) if (a.known >> i & 1 && a.val[i] != b.val[i]) return false; if (a.gknown != b.gknown) return false; for (int i = 0; i < 8; i++) if (a.gknown >> i & 1 && a.gval[i] != b.gval[i]) return false; return true; }
static const u32 KEEP = 0xFFFFC000u | 1u << 1 | 1u << 13;

// which second halves an instruction reads
static u32 ps1_reads(u32 w) {
    D i(w); u32 A = 1u << i.a, B = 1u << i.b, C = 1u << i.c;
    if (i.op == 60 || i.op == 61) return w >> 15 & 1 ? 0 : 1u << i.d;
    if (i.op != 4) return 0;
    switch (i.x & 63) { case 7: case 39: return w >> 10 & 1 ? 0 : 1u << i.d; case 6: case 38: return 0; }
    switch (i.x & 31) {
        case 18: case 20: case 21: return A | B; case 23: case 28: case 29: case 30: case 31: return A | B | C;
        case 24: case 26: return B; case 25: return A | C; case 10: case 11: return B | C; case 12: return A; case 13: return A | C; case 14: return A | B; case 15: return A | B | C;
    }
    switch (i.x) { case 64: case 96: return A | B; case 40: case 72: case 136: case 264: return B; case 528: return 0; case 560: return B; case 592: return A; case 624: return A | B; }
    return 0;
}
static u32 ps1_writes(u32 w) {
    D i(w);
    if (i.op == 56 || i.op == 57 || i.op == 48 || i.op == 49 || i.op == 59) return 1u << i.d;
    if (i.op == 31 && (i.x == 535 || i.x == 567)) return 1u << i.d;
    if (i.op == 63 && i.x == 12) return 1u << i.d;
    if (i.op == 4 && i.x != 0 && i.x != 32 && i.x != 64 && i.x != 96 && i.x != 1014 && (i.x & 63) != 7 && (i.x & 63) != 39) return 1u << i.d;
    return 0;
}

// which floats an instruction reads and writes
static u32 f_reads(u32 w) {
    D i(w); u32 A = 1u << i.a, B = 1u << i.b, C = 1u << i.c, X = 1u << i.d; int x5 = i.x & 31, x6 = i.x & 63;
    if (i.op >= 52 && i.op <= 55) return X; if (i.op == 60 || i.op == 61) return X;
    if (i.op == 31) return i.x == 663 || i.x == 695 || i.x == 727 || i.x == 759 || i.x == 983 ? X : 0;
    if (i.op == 4) { if (i.x == 1014 || x6 == 6 || x6 == 38) return 0; if (x6 == 7 || x6 == 39) return X; 
        switch (x5) { case 18: case 20: case 21: return A | B; case 23: case 28: case 29: case 30: case 31: case 14: return A | B | C; case 24: case 26: return B; case 25: case 11: case 12: return A | C; case 10: case 13: return A; case 15: return A | B; }
        switch (i.x) { case 0: case 32: case 528: return A | B; case 40: case 72: case 136: case 264: case 592: return B; case 560: return A; case 64: case 96: case 624: return 0; } return A | B | C; }
    if (i.op == 59 || i.op == 63) return i.op == 63 && (i.x == 583 || i.x == 70 || i.x == 38 || i.x == 134 || i.x == 64) ? 0 : i.op == 63 && (x5 == 12 || x5 == 14 || x5 == 15 || x5 == 8 || x5 == 7) ? B : x5 == 0 || x5 == 18 || x5 == 20 || x5 == 21 ? A | B : x5 == 22 || x5 == 24 || x5 == 26 ? B : x5 == 25 ? A | C : A | B | C;
    return 0;
}
u32 f_writes(u32 w) {
    D i(w); u32 X = 1u << i.d; int x6 = i.x & 63;
    if (i.op >= 48 && i.op <= 51) return X; if (i.op == 56 || i.op == 57 || i.op == 59) return X;
    if (i.op == 31) return i.x == 535 || i.x == 567 || i.x == 599 || i.x == 631 ? X : 0;
    if (i.op == 4) return i.x == 1014 || x6 == 7 || x6 == 39 || i.x == 0 || i.x == 32 || i.x == 64 || i.x == 96 ? 0 : X;
    if (i.op == 63) return i.x == 0 || i.x == 32 || i.x == 64 || i.x == 711 || i.x == 70 || i.x == 38 || i.x == 134 ? 0 : X;
    return 0;
}

// which whole-number registers an instruction reads, and which it sets. What is not known here reads all of them
u32 g_moves(u32 w, bool sets) {
    D i(w); const u32 A = 1u << i.a, B = 1u << i.b, X = 1u << i.d, A0 = i.a ? A : 0; const bool up = i.op & 1;
    if (w == 0x60000000u) return 0; if (i.op == 31 && i.x == 316 && i.d == i.b) return sets ? A : 0;  // (xor with itself is 0)
    if (i.op == 3 || i.op == 10 || i.op == 11) return sets ? 0 : A;
    if (i.op == 7 || i.op == 8 || i.op == 12 || i.op == 13) return sets ? X : A; if (i.op == 14 || i.op == 15) return sets ? X : A0;
    if (i.op == 20) return sets ? A : X | A; if (i.op == 21 || (i.op >= 24 && i.op <= 29)) return sets ? A : X; if (i.op == 23) return sets ? A : X | B;
    if ((i.op >= 32 && i.op <= 35) || (i.op >= 40 && i.op <= 43)) return sets ? X | (up ? A : 0) : A0; if ((i.op >= 36 && i.op <= 39) || i.op == 44 || i.op == 45) return sets ? (up ? A : 0) : A0 | X;
    if (i.op == 46) return sets ? ~0u << i.d : A0; if (i.op == 47) return sets ? 0 : A0 | ~0u << i.d;
    if (i.op >= 48 && i.op < 56) return sets ? (up ? A : 0) : A0; if (i.op == 56 || i.op == 57 || i.op == 60 || i.op == 61) return sets ? (up ? A : 0) : A0;
    if (i.op == 59 || i.op == 63 || i.op == 16 || i.op == 18 || i.op == 19) return 0;
    if (i.op == 4) { const unsigned y = i.x & 63; return y == 6 || y == 7 || i.x == 1014 ? (sets ? 0 : A0 | B) : y == 38 || y == 39 ? (sets ? A : A | B) : 0; }
    if (i.op == 31) switch (i.x) {
        case 23: case 87: case 279: case 343: case 534: case 790: case 20: return sets ? X : A0 | B; case 55: case 119: case 311: case 375: return sets ? X | A : A | B;
        case 151: case 215: case 407: case 662: case 918: case 150: return sets ? 0 : A0 | B | X; case 183: case 247: case 439: return sets ? A : A | B | X;
        case 535: case 599: case 663: case 727: case 983: return sets ? 0 : A0 | B; case 567: case 631: case 695: case 759: return sets ? A : A | B;
        case 28: case 60: case 444: case 316: case 412: case 476: case 284: case 124: case 24: case 536: case 792: return sets ? A : X | B; case 824: case 26: case 954: case 922: return sets ? A : X;
        case 0: case 32: case 4: return sets ? 0 : A | B; case 19: case 339: case 371: case 83: return sets ? X : 0; case 144: case 467: case 146: return sets ? 0 : X;
        case 54: case 86: case 278: case 246: case 470: case 982: case 1014: return sets ? 0 : A0 | B; case 598: case 854: return 0;
        case 266: case 40: case 235: case 75: case 11: case 491: case 459: case 10: case 138: case 8: case 136: return sets ? X : A | B; case 104: case 202: case 234: case 200: case 232: return sets ? X : A;
    }
    return sets ? 0 : ~0u;
}

void Lift::run() {
    using game::be32;
    index.assign(mem.size() / 4, -1);
    auto word = [&](u32 a) { return be32(&mem[a - game::MEM1]); };
    for (int c = 0; c < im.codes; c++) for (u32 a = im.code[c].from; a < im.code[c].to; a += 4) { index[(a - game::MEM1) >> 2] = int(ins.size()); ins.push_back({a, word(a), 0, 0, false, false, 0}); }
    const int N = int(ins.size()); save.assign(N, 0);
    // ---- where code can be entered
    for (u32 a = game::MEM1 + 0x4000; a + 4 <= game::POINTERS_END; a += 4) if (at(a) < 0) { u32 v = word(a); if (!(v & 3) && at(v) >= 0) entries.insert(v); }
    vector<int> target(N, -1);
    for (int k = 0; k < N; k++) {
        D i(ins[k].w); u32 a = ins[k].at, w = ins[k].w;
        if (!k || ins[k - 1].at + 4 != a) ins[k].leader = true;
        if (i.op == 18 || i.op == 16) {
            int off = i.op == 18 ? int(w << 6) >> 6 & ~3 : i.imm & ~3; u32 t = (w & 2 ? 0 : a) + off; int g = at(t);
            if (g < 0) { odd["branch out of the code"].push_back(a); target[k] = -1; } else { target[k] = g; ins[g].leader = true; if (w & 1) entries.insert(t); }
        }
        bool end = (i.op == 18 && !(w & 1)) || (i.op == 19 && (i.x == 16 || i.x == 528 || i.x == 50) && !(w & 1) && (i.d & 20) == 20);
        if (k + 1 < N && (i.op == 18 || i.op == 16 || (i.op == 19 && (i.x == 16 || i.x == 528 || i.x == 50)))) { ins[k + 1].leader = true; (void)end; }
        // stfd fX,o(r1) / psq_st fX,o+8(r1) at a function's start, and the reverse at its end: keeping the register whole
        // (other instructions may lie between the two)
        if (i.a == 1 && (i.op == 60 || i.op == 56)) for (int j = 1; j <= 5; j++) {
            int q = i.op == 60 ? k - j : k + j; if (q < 0 || q >= N) break; D p(ins[q].w); int o = int(w << 20) >> 20;
            if (p.op == (i.op == 60 ? 54u : 50u) && p.a == 1 && p.d == i.d && (p.imm + 8 == o || p.imm + 16 == o)) { save[k] = 1; break; }
        }
        // the same in a function with a large stack: li rB,o+8 / psq_stx fX,r1,rB
        if (i.op == 4 && i.a == 1 && ((i.x & 63) == 6 || (i.x & 63) == 7) && !(w >> 7 & 15)) {
            const bool stores = (i.x & 63) == 7; int o = 0; bool set = false;
            for (int j = 1; j <= 5 && k >= j && !set; j++) { D p(ins[k - j].w); if (p.op == 14 && !p.a && p.d == i.b) { o = p.imm; set = true; } else if (p.op == 18 || p.op == 16 || p.op == 19) break; }
            if (set) for (int j = 1; j <= 5; j++) { int q = stores ? k - j : k + j; if (q < 0 || q >= N) break; D p(ins[q].w); if (p.op == (stores ? 54u : 50u) && p.a == 1 && p.d == i.d && p.imm + 8 == o) { save[k] = 1; break; } }
        }
        if (i.a == 1 && i.d >= 14 && (i.op == 60 || i.op == 56) && !save[k]) odd["pair save without its other half"].push_back(a);
    }
    // code nothing is seen to reach is taken to be reached from elsewhere
    { vector<char> reached(N, 0); for (int k = 0; k < N; k++) if (target[k] >= 0) reached[target[k]] = 1;
      vector<char> filler(N, 0);  // empty instructions between a jump and a loop: nothing runs them
      for (int k = 0; k < N; k++) { bool falls = false; if (k && ins[k - 1].at + 4 == ins[k].at) { u32 w = ins[k - 1].w; D i(w); falls = !((i.op == 18 && !(w & 1)) || (i.op == 19 && (i.x == 16 || i.x == 528 || i.x == 50) && !(w & 1) && (i.d & 20) == 20)); } if (k && filler[k - 1]) falls = false; if (!falls && !reached[k]) { if (ins[k].w == 0x60000000u && !entries.count(ins[k].at)) filler[k] = 1; else if (!(k && filler[k - 1])) entries.insert(ins[k].at); } } }
    // addresses of code put together in registers: lis + addi
    for (int k = 1; k < N; k++) { D i(ins[k].w); if (i.op != 14 || !i.a) continue; for (int j = k - 1; j >= 0 && j > k - 24; j--) { D p(ins[j].w); if (p.op == 15 && p.d == i.a) { if (!p.a) { u32 v = (u32(p.imm) << 16) + i.imm; if (!(v & 3) && at(v) >= 0) entries.insert(v); } break; } } }
    // the same with the lis far above the addi, before a loop: any lis of that register in the function counts, if a function
    // begins at the address it makes
    { auto ends = [&](int k) { const u32 w = ins[k].w; D i(w); return w == 0 || w == 0x60000000u || (i.op == 18 && !(w & 1)) || (i.op == 19 && (i.x == 16 || i.x == 528) && !(w & 1) && (i.d & 20) == 20); };
      for (int k = 1; k < N; k++) { D i(ins[k].w); if (i.op != 14 || !i.a || i.a == 1) continue;
        for (int j = k - 1; j >= 0 && ins[j].w; j--) { D p(ins[j].w); if (p.op == 37 && p.d == 1 && p.a == 1) break;
            if (p.op != 15 || p.a || p.d != i.a) continue; const u32 v = (u32(p.imm) << 16) + i.imm; const int t = v & 3 ? -1 : at(v);
            if (t > 0 && (ins[t - 1].at + 4 != ins[t].at || ends(t - 1)) && entries.insert(v).second) { count["function found by a lis far away"]++; if (getenv("FAR")) fprintf(stderr, "far %08x from %08x\n", v, ins[k].at); } } } }
    // data among the code, and the empty words between functions
    for (auto e = entries.begin(); e != entries.end();) if ((*e >= game::START_TABLE.from && *e < game::START_TABLE.to) || (at(*e) >= 0 && !word(*e))) e = entries.erase(e); else ++e;
    for (auto& h : hle) entries.insert(h.first);
    for (u32 a : entries) if (at(a) >= 0) ins[at(a)].leader = true;
    vector<char> entry(N); for (u32 a : entries) if (at(a) >= 0) entry[at(a)] = 1;

    // ---- second halves of floats that a single result has to fill as well
    vector<u32> live(N, 0);
    {
        bool more = true; vector<u32> in(N, 0);
        while (more) {
            more = false;
            for (int k = N - 1; k >= 0; k--) {
                D i(ins[k].w); u32 o = 0; bool call = (i.op == 18 || i.op == 16 || i.op == 19) && ins[k].w & 1;
                bool falls = !((i.op == 18 && !(ins[k].w & 1)) || (i.op == 19 && (i.x == 16 || i.x == 528 || i.x == 50) && !(ins[k].w & 1) && (i.d & 20) == 20));
                if (falls && k + 1 < N && ins[k + 1].at == ins[k].at + 4) o |= in[k + 1];
                if (call) o &= 0xFFFFC000u; else if (target[k] >= 0) o |= in[target[k]];
                live[k] = o;
                u32 v = (o & ~ps1_writes(ins[k].w)) | (save[k] ? 0 : ps1_reads(ins[k].w));
                if (v != in[k]) { in[k] = v; more = true; }
            }
        }
    }

    // ---- the floats (lower half) and second halves (upper half) that are still needed
    typedef uint64_t u64; const u64 ALL = ~0ull, KEPT = 0xFFFFC000FFFFC000ull, ARGS = 0x3FFEull;
    // a function that changes a second half its caller counts on puts it back itself, straight to memory (save): at its end
    // none of these is waiting in a float
    const u64 LEFT = 0xFFFFC000ull;
    const u64 RETURNED = ~0ull;  // which floats a function may give something back in: whatever is read after a call counts
    vector<u64> fin(N, 0), fout(N, 0);
    // small functions without a jump that set no float (they save registers, say): what the caller has in floats is still
    // there afterwards, and has to stay there. And functions like printf save the floats they may have been given.
    vector<char> quiet(N, 0), maybe(N, 0);
    for (int k = 0; k < N; k++) {
        if (ins[k].w >> 16 == 0x4086u) for (int q = 1; q <= 16 && k + q < N; q++) { D i(ins[k + q].w); if (i.op == 54 && i.a == 1 && i.d >= 1 && i.d <= 8) maybe[k + q] = 1; }
        if (target[k] < 0 || !(ins[k].w & 1)) continue;
        for (int q = target[k], n = 0; n < 64 && q < N; q++, n++) { const u32 w = ins[q].w; D i(w); if (w == 0x4E800020u) { quiet[target[k]] = 1; quiet[q] = 2; break; } if (i.op == 18 || i.op == 16 || i.op == 17 || i.op == 19 || (f_writes(w) && !save[q]) || hle.count(ins[q].at)) break; }
    }
    // where a jump through a table can go: the places in the same function that are reached from elsewhere (or another
    // function altogether, with its arguments)
    std::map<int, vector<int>> table;
    auto begins = [&](int k) { D i(ins[k].w); return i.op == 37 && i.d == 1 && i.a == 1; };
    for (int k = 0; k < N; k++) { D i(ins[k].w); if (i.op != 19 || i.x != 528 || ins[k].w & 1) continue;
        auto& t = table[k];
        // a jump table is read with an index (lwzx); a plain address is another function, which gets its arguments and no more
        int reg = -1; bool indexed = false; for (int q = k - 1; q > 0 && q > k - 16; q--) { D p(ins[q].w);
            if (reg < 0) { if (p.op == 31 && p.x == 467 && (ins[q].w >> 16 & 31) == 9) reg = p.d; continue; }
            if (p.op == 31 && p.x == 23 && int(p.d) == reg) { indexed = true; break; } if (p.op == 32 && int(p.d) == reg) break; }
        if (!indexed) { count["jump to another function"]++; continue; }
        count["jump table"]++;
        for (int q = k + 1; q < N && !begins(q); q++) if (entry[q]) t.push_back(q);
        for (int q = k; q >= 0; q--) { if (entry[q]) t.push_back(q); if (begins(q)) break; } }
    // code from which no instruction with a float can be reached, up to the return
    vector<char> floats_near(N, 0);
    for (bool more = true; more;) {
        more = false;
        for (int k = N - 1; k >= 0; k--) if (!floats_near[k]) {
            const u32 w = ins[k].w; D i(w); const bool link = w & 1, reg = i.op == 19 && (i.x == 16 || i.x == 528), jump = i.op == 18 || i.op == 16 || reg, always = i.op == 18 || ((i.op == 16 || reg) && (i.d & 20) == 20);
            bool f = f_reads(w) || f_writes(w) || i.op == 17 || (i.op == 19 && i.x == 50) || (reg && (link || i.x == 528)) || (jump && !reg && (target[k] < 0 || floats_near[target[k]]));
            if (!(jump && always && !link)) f |= k + 1 >= N || ins[k + 1].at != ins[k].at + 4 || floats_near[k + 1];
            if (f) floats_near[k] = 1, more = true;
        }
    }
    // which number formats a function may set, itself or through what it calls. What the game sets before a call it uses
    // after it without setting it again: only a function that sets formats for its caller changes them. A call through a
    // register says nothing, but the game counts on its own formats there all the same.
    vector<uint8_t> sets(N, 0);
    for (bool more = true; more;) { more = false; for (int k = N - 1; k >= 0; k--) { if (hle.count(ins[k].at)) continue;  /* ours leave the formats alone */ const u32 w = ins[k].w; D i(w); uint8_t v = sets[k];
        if (i.op == 31 && i.x == 467) { const int n = (w >> 16 & 31) | (w >> 6 & 0x3E0); if (n >= 912 && n < 920) v |= 1 << (n - 912); }
        const bool link = w & 1, reg = i.op == 19 && (i.x == 16 || i.x == 528 || i.x == 50), always = i.op == 18 || ((i.op == 16 || reg) && (i.d & 20) == 20);
        if ((i.op == 18 || i.op == 16) && target[k] >= 0) v |= sets[target[k]];
        if (!((i.op == 18 || i.op == 16 || reg) && always && !link) && k + 1 < N && ins[k + 1].at == ins[k].at + 4) v |= sets[k + 1];
        if (v != sets[k]) sets[k] = v, more = true; } }
    auto needed = [&](bool sure, u64 back) {  // sure: whatever is not known counts as needed. back: what is read after a call
        fill(fin.begin(), fin.end(), 0); const u64 dark = sure ? ALL : 0;
        for (bool more = true; more;) {
            more = false;
            for (int k = N - 1; k >= 0; k--) {
                const u32 w = ins[k].w; D i(w); const bool link = w & 1, reg = i.op == 19 && (i.x == 16 || i.x == 528), jump = i.op == 18 || i.op == 16 || reg, always = i.op == 18 || ((i.op == 16 || reg) && (i.d & 20) == 20);
                const u64 next = k + 1 < N && ins[k + 1].at == ins[k].at + 4 ? fin[k + 1] : dark; u64 o;
                if (jump && link) { o = (reg ? (sure ? ARGS : 0) : target[k] >= 0 ? fin[target[k]] & (quiet[target[k]] == 1 ? ALL : ~KEPT) : dark) | (next & (KEPT | back));  // that a function saves what it has to keep does not mean that we need it
                    if (!always || (target[k] >= 0 && (quiet[target[k]] == 1 || !floats_near[target[k]]))) o |= next; else if (!sure && (next & RETURNED & ~KEPT & ~back)) { back |= next & RETURNED & ~KEPT; more = true; } }
                else if (jump) {
                    if (!reg) o = target[k] >= 0 ? fin[target[k]] : dark;
                    else if (i.x == 16) o = (sure ? quiet[k] == 2 ? ALL : LEFT : 0) | back;
                    else { o = sure ? ARGS | LEFT : 0; for (int t : table[k]) o |= fin[t]; }
                    if (!always) o |= next; }
                else o = i.op == 19 && i.x == 50 ? dark : next;
                fout[k] = o;
                const bool out = i.op >= 60 || (i.op == 4 && (i.x & 63) == 7);  // of a save: to the stack
                u64 r = save[k] ? (out ? u64(1u << i.d) << 32 : 0) : (!sure && maybe[k] ? 0 : f_reads(w)) | u64(ps1_reads(w) & ~(!sure && i.op == 4 && (i.x & 31) == 10 && i.c == i.d ? 1u << i.d : 0)) << 32, x = save[k] ? (!out ? u64(1u << i.d) << 32 : 0) : f_writes(w) | u64(ps1_writes(w)) << 32;
                u64 v = (o & ~x) | r; if (sure && hle.count(ins[k].at)) v |= ARGS;  // ours may read any of what a function is given
                if (v != fin[k]) { fin[k] = v; more = true; }
            }
        }
        return back;
    };
    const u64 back = needed(false, 2); needed(true, back); after_call = u32(back); after_call2 = u32(back >> 32);
    flive.resize(N); for (int k = 0; k < N; k++) flive[k] = u32(fout[k]);

    // ---- the whole-number registers that are still needed, the same way: a function may leave numbers in the ones it need not
    // keep only where some code reads them after a call
    glive.assign(N, ~0u); {
        const u32 LOST = 0x1FE1u;  // r0, r5 to r12: a function's caller cannot count on them
        vector<u32> in(N);
        // functions that some caller does count on (those that save registers for others leave alone what they do not name)
        stays.assign(N, 0); std::map<int, u32> asked;
        // printf and the like put r5 to r10 away side by side, whether they were given anything in them or not
        given.assign(N, 0);
        for (int k = 0; k < N; k++) { D a(ins[k].w); if (a.op != 36 || a.a != 1 || a.d != 10) continue; u32 all = 0;  // r10's place says where the others' are
            auto each = [&](auto what) { for (int q = std::max(0, k - 40); q < N && q < k + 8; q++) { D b(ins[q].w); if (b.op == 36 && b.a == 1 && b.d >= 3 && b.d <= 10 && b.imm == a.imm - 4 * (10 - int(b.d))) what(q, b.d); } };
            each([&](int, int r) { all |= 1u << r; }); if ((all & 0x7C0u) == 0x7C0u) each([&](int q, int) { given[q] = 1; }); }
        auto flow = [&](bool sure, u32 back) {
            fill(in.begin(), in.end(), 0u); const u32 dark = sure ? ~0u : 0;
            for (bool more = true; more;) { more = false; for (int k = N - 1; k >= 0; k--) {
                const u32 w = ins[k].w; D i(w); const bool link = w & 1, reg = i.op == 19 && (i.x == 16 || i.x == 528), jump = i.op == 18 || i.op == 16 || reg, always = i.op == 18 || ((i.op == 16 || reg) && (i.d & 20) == 20);
                const u32 next = k + 1 < N && ins[k + 1].at == ins[k].at + 4 ? in[k + 1] : dark; u32 o;
                if (jump && link) {
                    if (const u32 odd = !sure ? next & LOST & ~back : 0) {
                        // a function that goes straight to its end may leave them alone (the ones that save registers for others
                        // are called that way). Any other follows the rules, and so does one that is called through a pointer.
                        const int to = target[k];
                        if (to >= 0 && odd & ~asked[to]) { asked[to] |= odd; int q = to; for (; q < N && q < to + 64; q++) { D e(ins[q].w); if (e.op >= 16 && e.op <= 19) break; }
                            if (q < N && ins[q].w == 0x4E800020u) { stays[q] |= odd; more = true; } else if (getenv("LIFT_LIVE")) fprintf(stderr, "%08x reads %08x after a call of %08x\n", ins[k].at, odd, ins[to].at); } }
                    // what is needed behind the call and may not survive it: the way through the function itself says so (stays)
                    o = reg || target[k] < 0 ? (next & (~LOST | back)) | dark : (next & ~LOST) | in[target[k]]; }
                else if (jump) { if (!reg) o = target[k] >= 0 ? in[target[k]] : dark; else if (i.x == 16) o = (sure ? ~LOST : 0) | back | stays[k]; else { o = dark; for (int q : table[k]) o |= in[q]; } if (!always) o |= next; }
                else o = i.op == 19 && i.x == 50 ? dark : next;
                glive[k] = o; const u32 v = (o & ~g_moves(w, true)) | (sure || (g_moves(w, false) != ~0u && !given[k]) ? g_moves(w, false) : 0) | (hle.count(ins[k].at) ? 0x7F8u : 0); if (v != in[k]) { in[k] = v; more = true; }
            } }
            return back;
        };
        const u32 back = flow(false, 0);
        if (const char* e = getenv("LIFT_WHY")) {  // from there on, the way to where register LIFT_REG is read
            int k = at(strtoul(e, 0, 16)); const u32 bit = 1u << atoi(getenv("LIFT_REG")); std::set<int> was;
            for (int n = 0; n < 400 && k >= 0 && was.insert(k).second; n++) { const u32 w = ins[k].w; D i(w); if (g_moves(w, false) != ~0u && g_moves(w, false) & bit) { fprintf(stderr, "why: read at %08x %08x\n", ins[k].at, w); break; }
                const bool j = i.op == 18 || i.op == 16 || i.op == 19; if (i.op == 19) fprintf(stderr, "why: %08x way out, stays %08x\n", ins[k].at, stays[k]);
                if (j && target[k] >= 0 && in[target[k]] & bit && !was.count(target[k])) { fprintf(stderr, "why: %08x to %08x\n", ins[k].at, ins[target[k]].at); k = target[k]; } else if (k + 1 < N && in[k + 1] & bit) k++; else { fprintf(stderr, "why: ends at %08x %08x\n", ins[k].at, w); break; } } }
        flow(true, back); if (getenv("LIFT_LIVE")) fprintf(stderr, "registers read after a call that need not survive it: %08x\n", back);
    }

    // ---- second halves held in floats that nobody needs at the time, instead of in memory: a PS3 waits long for
    // something that was only just written. Only within a run of instructions without a jump.
    // LIFT_TRACE="<profiles>": the parts of the code that ran in those (tools/profile.py) write down where they are and which
    // memory they touch, two million places from the beginning of a picture on at game::RECORD (debug/touch.txt has them begin anew: ps3/src/runtime.cpp)
    std::vector<char> ran;
    if (const char* list = getenv("LIFT_TRACE")) { ran.assign((game::IMAGE_END - 0x80004000u) / 64 + 1, 0); std::istringstream names(list); std::string one; while (names >> one) if (FILE* f = fopen(one.c_str(), "rb")) { uint8_t b[4]; if (fread(b, 1, 4, f) == 4) for (size_t n = 0; n < ran.size() && fread(b, 1, 4, f) == 4; n++) if (b[0] | b[1] | b[2] | b[3]) ran[n] = 1; fclose(f); } }
    const bool tracing = !ran.empty(), counting = tracing || getenv("LIFT_COUNT") != nullptr;
    int half[32]; u32 dirty = 0, busy = 0; fill(half, half + 32, -1);
    bool r2fifo = false, fifo_now = false; int fifo_at = 0;  // r2 holds the place in the graphics fifo, this much behind

    // A register whose value got lost on the way (a jump through a table, say): the nearest instruction above that sets it
    // tells when it is the upper half of a hardware address. 0: it is not.
    std::map<std::pair<int, int>, u32> above;
    auto upper = [&](int k, int r) -> u32 {
        auto f = above.insert({{k, r}, 0}); if (!f.second) return f.first->second;
        for (int j = k - 1; j >= 0 && k - j < 6000; j--) {
            D i(ins[j].w); const int a = i.a, d = i.d;
            if (i.op == 15 && d == r) { u32 v = u32(i.imm) << 16; return f.first->second = !a && v >> 25 == 0xCC000000u >> 25 ? v : 0; }
            if (ins[j].w == 0x4E800020u && r < 14) return 0;
            if (i.op == 37 && d == 1 && a == 1) return 0;                                       // the function starts here
            if ((i.op == 32 && a == 1 && d == r && r >= 14) || (i.op == 46 && r >= 14)) continue;  // a way out of the function
            if ((i.op == 18 || i.op == 16 || i.op == 19) && ins[j].w & 1 && r < 14) return 0;
            bool sets = false;
            if (i.op == 7 || i.op == 8 || (i.op >= 12 && i.op <= 14)) sets = d == r;
            else if (i.op >= 20 && i.op <= 29) sets = a == r;
            else if (i.op >= 32 && i.op < 56) sets = (i.op < 44 && i.op != 36 && i.op != 37 && i.op != 38 && i.op != 39 && d == r) || (i.op & 1 && i.op != 47 && a == r);
            else if (i.op == 57 || i.op == 61) sets = a == r;
            else if (i.op == 31) sets = a == r || d == r;   // more than needed: then nothing is said
            if (sets) return 0;
        }
        return 0;
    };

    // ---- one instruction: what is known before it -> the PS3's instructions and what is known after it
    auto usual = [&](u32 pc) -> u32 { if (getenv("LIFT_ASIS")) return 0; for (auto& u : game::USUAL) if (u.at == pc) return at(u.to) >= 0 ? u.to : 0; return 0; };
    vector<int> keptIn, keptFrom; vector<u32> copied;  // copies of what goes on the stack (see below)
    vector<Op> buf; int cur = 0; bool emit = false, grew = false;
    struct Source { int b = -1, d = 0; } source[64], loaded[2]; int ring = 0, lastFree = 0; const bool LEAN = getenv("LIFT_PLAIN");  // the word a float (and its second half) was loaded from, while it is the same
    auto E = [&](u32 w) { if (emit) buf.push_back({w, 0, 0}); };
    auto note = [&](const char* s) { if (emit) { count[s]++; } };
    auto bad = [&](const char* s) { if (emit) { count[s]++; auto& v = odd[s]; if (v.size() < 40) v.push_back(ins[cur].at); } };
    auto sprslot = [&](int s) { auto f = spr.find(s); if (f == spr.end()) f = spr.insert({s, int(spr.size())}).first; return ctx::SPR + 4 * f->second; };
    auto step = [&](State& s, int k) {
        cur = k; const u32 w = ins[k].w, pc = ins[k].at; D i(w);
        auto isclean = [&](int r) { return s.clean >> r & 1; };
        auto set = [&](int r, bool c, bool sure = false) { s.known &= ~(1u << r); s.near &= ~(1u << r); s.clean = (s.clean & ~(1u << r)) | u32(c) << r; s.strict = (s.strict & ~(1u << r)) | u32(sure) << r; if (r == 1 && !c) { E(clr(1, 1)); s.clean |= 2; } };
        auto sure = [&](int r) { return s.strict >> r & 1; };
        auto setv = [&](int r, u32 v, bool c) { set(r, c); s.known |= 1u << r; s.val[r] = v; };
        auto need = [&](int r) { if (!isclean(r)) { E(clr(r, r)); note("address cleared"); s.clean |= 1u << r; s.strict |= 1u << r; } };
        // -- floats of ours
        const u32 fr = f_reads(w), fw = f_writes(w), guest = u32(fin[k]) | u32(fout[k]) | fr | fw, wanted = u32(fin[k] >> 32) | u32(fout[k] >> 32); busy = 0;
        auto held = [&] { u32 m = 0; for (int r = 0; r < 32; r++) if (half[r] >= 0) m |= 1u << half[r]; return m; };
        auto putback = [&](int r) { if (half[r] >= 0 && dirty >> r & 1 && wanted >> r & 1) { E(stfd(half[r], ctx::PS1 + 8 * r)); note("second half to memory"); } dirty &= ~(1u << r); };
        auto forget = [&](int r) { half[r] = -1; dirty &= ~(1u << r); };
        auto flush = [&] { if (!emit) return; for (int r = 0; r < 32; r++) { putback(r); half[r] = -1; } };
        auto room = [&](int n) { return emit && __builtin_popcount(~guest) >= n; };
        auto take = [&]() -> int {
            u32 m = ~guest & ~busy & ~held(); int t = -1;
            if (m) t = __builtin_ctz(m); else { m = ~guest & ~busy; if (!m) { bad("no float left"); return 0; } t = __builtin_ctz(m); for (int r = 0; r < 32; r++) if (half[r] == t) { putback(r); half[r] = -1; } }
            busy |= 1u << t; return t;
        };
        // before the game's own float q changes: whoever's second half was the same number gets it elsewhere
        auto leave = [&](int q, int but = -1) {
            if (!emit) return; int t = -1;
            for (int r = 0; r < 32; r++) if (half[r] == q && r != but) {
                if (!(wanted >> r & 1)) { forget(r); continue; }
                if (t < 0 && (~guest & ~busy & ~held())) { t = take(); E(fmr(t, q)); }
                if (t >= 0) half[r] = t; else { putback(r); half[r] = -1; }
            }
        };
        auto H = [&](int r) { if (half[r] < 0) { int t = take(); E(lfd(t, ctx::PS1 + 8 * r)); half[r] = t; dirty &= ~(1u << r); note("second half from memory"); } busy |= 1u << half[r]; return half[r]; };
        auto becomes = [&](int r, int t) { half[r] = t; dirty |= 1u << r; };
        const bool wants = u32(fout[k] >> 32) >> i.d & 1;
        if (emit && (i.op == 18 || i.op == 16 || (i.op == 19 && (i.x == 16 || i.x == 528 || i.x == 50)))) flush();
        if (emit && i.op != 4) { if (!save[k] && ps1_writes(w)) forget(i.d); if (!save[k] && fw) leave(i.d); }
        auto trap = [&](const char* why) {
            flush();
            bad(why); if (emit) { traps.push_back({pc, w}); E(mfs(2, 8)); E(st(2, ctx::LR)); E(Df(32, 2, 13, ctx::TRAP)); E(mts(2, 8)); E(Df(14, 2, 0, int(traps.size()) - 1)); E(0x4E800021); E(ld(2, ctx::LR)); E(mts(2, 8)); }
        };
        if (emit) {  // ours holds another number than the game's
            bool n = false; if (i.op == 31) { const bool mem = i.x == 339 || i.x == 467 || i.x == 371 || i.x == 83 || i.x == 146; n = (i.d == 13 && !(i.x == 339 || i.x == 371)) || (!mem && (i.a == 13 || i.b == 13)); }
            else if (i.op >= 20 && i.op <= 29) n = i.d == 13; else if (i.op == 36 || i.op == 37) n = i.d == 13; else if (i.op == 7 || i.op == 8 || (i.op >= 10 && i.op <= 13) || (i.op >= 32 && i.op < 56 && i.op & 1 && i.op != 47) || (i.op == 15)) n = i.a == 13;
            if (n) bad("r13 as a number");
        }
        auto far = [&](unsigned a, int d) { d += a == 13 ? SDA_OFF : a == 2 ? SDA2_OFF : 0; return (a == 13 || a == 2) && (d > 32767 - 8 || d < -32768); };
        auto uses2 = [&](unsigned r) { if (r == 2) { E(Df(14, 2, 13, SDA2_OFF)); } };
        // where a store or load of the form d(rA) goes: returns the base register and changes the offset
        auto base = [&](unsigned a, int& d) -> int {
            if (a == 13 || a == 2) { d += a == 13 ? SDA_OFF : SDA2_OFF; if (d > 32767 - 8) { E(Df(15, 2, 13, 1)); d -= 65536; return 2; } if (d < -32768) { E(Df(15, 2, 13, -1)); d += 65536; return 2; } return 13; }
            if (a == 0) { bad("absolute address"); return 0; }
            if (a != 1) need(a);
            return a;
        };
        auto single = [&](int d) { if (emit) { if (wants) becomes(d, d); else forget(d); } (void)live; };
        // floats go to the graphics fifo as whole numbers: it is packed, and a PS3 stops at a float that is not at a multiple of 4
        auto place = [&] { if (!emit) return; fifo_now = true; if (!r2fifo) { E(Df(32, 2, 13, ctx::FIFO)); r2fifo = true; fifo_at = 0; } };
        // Through a register nobody needs just now. A PS3 waits 40 steps for what was only just written: a float that came
        // from memory and is there still goes over as it is, and the others have a row of places, so that many are written
        // before the first is read (order.cpp).
        auto floats = [&](int n) { if (!emit) return; const u32 taken = glive[k] | (copied.empty() ? 0 : copied[k]) | g_moves(w, false) | g_moves(w, true) | 1u << 1 | 1u << 2 | 1u << 13; u32 spare = ~taken; for (auto& e : source) if (e.b >= 0) spare &= ~(1u << e.b);
            int from[2]; for (int q = 0; q < n; q++) { from[q] = -1; if (source[i.d + 32 * q].b >= 0 && spare && !LEAN) continue; from[q] = ring; ring = (ring + 1) % 16; }
            if (from[0] >= 0) E(Df(52, i.d, 13, ctx::FLOATS + 4 * from[0]));
            if (n > 1 && from[1] >= 0) { if (room(2)) E(Df(52, H(i.d), 13, ctx::FLOATS + 4 * from[1])); else { putback(i.d); half[i.d] = -1; E(stfd(i.d, ctx::SPILL + 16)); E(lfd(i.d, ctx::PS1 + 8 * i.d)); E(Df(52, i.d, 13, ctx::FLOATS + 4 * from[1])); E(lfd(i.d, ctx::SPILL + 16)); } }
            if (!spare) E(st(31, ctx::SPILL + 8)); place();
            for (int q = 0; q < n; q++) { int t = 31; if (spare) { u32 m = spare & (~0u << lastFree); if (!m) m = spare; t = __builtin_ctz(m); lastFree = (t + 1) % 32; }
                const Source& o = source[i.d + 32 * q]; E(from[q] >= 0 ? Df(32, t, 13, ctx::FLOATS + 4 * from[q]) : Df(32, t, o.b, o.d)); E(Df(36, t, 2, fifo_at + 4 * q)); if (from[q] < 0) note("float to the fifo from memory"); }
            if (!spare) { E(ld(31, ctx::SPILL + 8)); note("no register free"); } fifo_at += 4 * n; note("graphics fifo floats"); };
        auto fifo = [&](unsigned a, int d) { return a && s.known >> a & 1 && (s.val[a] + d & 0xFFFFFF00u) == 0xCC008000u; };
        // the hardware's registers, and memory as seen without the cache: neither is at these addresses on a PS3
        auto close = [&](unsigned r) { return r != 2 && r != 13 && (s.near >> r & 1 || (s.known >> r & 1 && s.val[r] >> 25 == 0xCC000000u >> 25)); };
        if (((i.op >= 32 && i.op < 62) || (i.op == 31 && (i.x & 31) == 23)) && i.op != 59 && i.op != 46 && i.op != 47 && i.a > 2 && i.a != 13 && !((s.known | s.near) >> i.a & 1))
            if (u32 v = upper(k, i.a)) { s.known |= 1u << i.a; s.val[i.a] = v; }
        // a variable at a fixed address, and whether it holds a hardware register's
        auto fixed = [&](unsigned a, int d) -> u32 { return a == 13 ? game::SDA + d : a == 2 ? game::SDA2 + d : a && s.known >> a & 1 ? s.val[a] + d : 0; };
        auto holds = [&](u32 e) { return e && (keeps.count(e) || (e >= game::MEM1 && e + 4 <= game::IMAGE_END && !(e & 3) && word(e) >> 25 == 0xCC000000u >> 25)); };
        // a calculation with a hardware address in it
        int sum_to = -1;
        if (i.op == 14 && i.a && close(i.a)) sum_to = i.d; else if (i.op == 15 && i.a && (close(i.a) || (!(s.known >> i.a & 1) && (w & 0xFFFF) >= 0xCC00 && (w & 0xFFFF) < 0xCE00))) sum_to = i.d;
        else if ((i.op == 24 && close(i.d)) || (i.op == 31 && i.x == 444 && (close(i.d) || close(i.b)))) sum_to = i.a; else if (i.op == 31 && (i.x & 511) == 266 && (close(i.a) || close(i.b))) sum_to = i.d;
        struct After { State& s; int& r; ~After() { if (r >= 0 && r != 1 && r != 2 && r != 13 && !(s.known >> r & 1)) s.near |= 1u << r; } } after{s, sum_to};
        auto hw = [&](unsigned a, int d) { if (a && s.near >> a & 1) return true; if (!a || !(s.known >> a & 1) || fifo(a, d)) return false; u32 e = s.val[a] + d; return e >> 25 == 0xCC000000u >> 25 || (e >= 0xC0000000u && e < 0xC1800000u) || (e >= 0xD0000000u && e < 0xD4000000u); };
        auto hwtrap = [&](unsigned a) { if (a != 1 && a != 2 && a != 13) need(a); if (emit) hardware.insert(pc); trap("hardware register"); };
        auto lt = [&](int r, int x, int rc) { (void)x; if (rc) E(test(r)); };

        if (emit && !fast.empty()) {
            // Where ours is also one that lets interrupts in, that one is called when an interrupt waits.
            auto h = fast.find(pc); if (h != fast.end()) {
                auto k = hle.find(pc); if (k != hle.end()) { E(Df(32, 2, 13, ctx::PEND)); E(0x2C020000); E(0x41820000 | 20); E(Df(32, 2, 13, ctx::HLE)); E(mts(2, 9)); E(Df(14, 2, 0, k->second)); E(0x4E800420); }
                E(Df(32, 2, 13, ctx::FAST)); E(mts(2, 9)); E(Df(14, 2, 0, 8 * h->second)); E(0x4E800420); note("our small function"); }
            for (uint32_t a : game::CACHE) if (pc == a) { E(0x4E800020); note("cache routine"); }
            { auto o = OWN.find(pc); if (o != OWN.end()) { for (u32 x : o->second) E(x); note("ours in its place"); } }
            if (pc && pc == game::ROOT) { E(63u << 26 | 1u << 21 | 1u << 11 | 22u << 1); E(0x4E800020); note("square root"); }
        }
        if (emit) { auto h = hle.find(pc); if (h != hle.end() && !fast.count(pc)) { E(Df(32, 2, 13, ctx::HLE)); E(mts(2, 9)); E(Df(14, 2, 0, h->second)); E(0x4E800420); note("our function"); }
            h = waits.find(pc); if (h != waits.end()) { E(Df(32, 2, 13, ctx::HLE)); E(mts(2, 9)); E(Df(14, 2, 0, h->second)); E(0x4E800420); note("a loop that waits"); }
            h = soft.find(pc); if (h != soft.end()) { E(Df(32, 2, 13, ctx::PEND)); E(0x2C020000); E(0x41820000 | 20); E(Df(32, 2, 13, ctx::HLE)); E(mts(2, 9)); E(Df(14, 2, 0, h->second)); E(0x4E800420); note("our function, when something waits"); } }

        // what is needed soon after this place and always lies where it lies (soon.h, found by tools/codeahead.cpp)
        if (emit && ins[k].leader && !soon.empty()) for (auto e = soon.lower_bound(pc); e != soon.end() && e->first == pc; ++e) {
            if (e->second.second) { if (at(e->second.first) < 0) continue; buf.push_back({Df(15, 2, 0, 0), e->second.first, 3}); buf.push_back({24u << 26 | 2u << 21 | 2u << 16, e->second.first, 4}); }
            else { const int d = int(e->second.first - game::R13), hi = (d + 0x8000) >> 16; if (hi) { E(Df(15, 2, 13, hi)); E(Df(14, 2, 2, int(int16_t(d)))); } else E(Df(14, 2, 13, d)); }
            E(31u << 26 | 2u << 11 | 278u << 1); note("asked for by place");
        }
        if (emit) for (auto& h : game::AHEAD) if (h.at == pc) {
            // every step leaves the address whole: the registers may hold more than 32 bits
            need(h.reg); if (h.index) need(h.index); int d = h.offset;
            if (h.index) { E(31u << 26 | 2u << 21 | unsigned(h.reg) << 16 | unsigned(h.index) << 11 | 266u << 1); E(clr(2, 2)); }
            const int from = h.index ? 2 : h.reg;
            if (h.follow) { E(Df(32, 2, from, d)); d = 0; }
            if (int first = d + h.near; first || !h.follow) E(Df(14, 2, h.follow ? 2 : from, first));
            E(31u << 26 | 2u << 11 | 278u << 1); if (h.far) { E(Df(14, 2, 2, h.far - h.near)); E(31u << 26 | 2u << 11 | 278u << 1); }
            note("the next one asked for");
        }
        // and what lies at a fixed distance from what this one loads (ahead.h, found by tools/ahead.cpp in recorded play)
        if (emit && !ahead.empty()) if (auto h = ahead.find(pc); h != ahead.end()) {
            const bool byImm = (i.op >= 32 && i.op <= 35) || (i.op >= 40 && i.op <= 43) || (i.op >= 48 && i.op <= 51) || i.op == 56 || i.op == 57, byReg = i.op == 31 && (i.x == 23 || i.x == 87 || i.x == 279 || i.x == 343 || i.x == 535 || i.x == 599);
            if ((!byImm && !byReg) || !i.a || i.a == 1 || i.a == 2 || i.a == 13) bad("asked for ahead at something that is no load");
            else {
                const int at = !byImm ? 0 : i.op >= 56 ? int(w << 20) >> 20 : i.imm; int from = i.a, was = 0;
                need(i.a); if (byReg) { need(i.b); E(31u << 26 | 2u << 21 | u32(i.a) << 16 | u32(i.b) << 11 | 266u << 1); E(clr(2, 2)); from = 2; }
                for (int by : h->second) {   // one after the other, each from the register if that reaches
                    const int d = from == 2 ? by - was : at + by; if (d > 32767 || d < -32768) { bad("asked for ahead too far away"); continue; }
                    E(Df(14, 2, from, d)); was = by; E(31u << 26 | 2u << 11 | 278u << 1); note("asked for by distance");
                }
            }
        }

        if (pc == game::REAL_MODE) { if (w != 0x5463003Eu && w != 0x546300BEu) bad("the switch of the processor's mode is elsewhere"); E(0x4E800020); note("address translation left alone"); }

        switch (i.op) {
        case 3: E(w); break;  // twi
        case 7: E(w); set(i.d, false); break;
        case 8: E(extsw(2, i.a)); E(Df(8, i.d, 2, i.imm)); set(i.d, false); note("carry"); break;
        case 12: case 13: E(extsw(2, i.a)); E(Df(12, i.d, 2, i.imm)); set(i.d, false); if (i.op == 13) E(test(i.d)); note("carry"); break;
        case 10: case 11: if (w >> 21 & 1) bad("64-bit compare"); E(w); break;
        case 14:
            if (i.d == 2 || i.d == 13) { note("base register kept"); break; }
            if (pc == game::STACK_END_AT) {
                static_assert(game::STACK_END - 0x80430000u < 0x8000u && game::STACK_END >= ctx::AT + ctx::SIZE);
                if (i.a != i.d || !(s.known >> i.a & 1) || s.val[i.a] + i.imm != game::WII_STACK_END) bad("the end of the stack is made elsewhere");
                E(Df(14, i.d, i.a, int(game::STACK_END - s.val[i.a]))); setv(i.d, game::STACK_END, false); note("end of the stack"); break;
            }
            if (!i.a) { E(w); setv(i.d, i.imm, true); if (i.imm >= 0) s.strict |= 1u << i.d; }
            else if (i.a == 2) { int d = i.imm + SDA2_OFF; if (d > 32767) { E(Df(15, 2, 13, 1)); E(Df(14, i.d, 2, d - 65536)); } else E(Df(14, i.d, 13, d)); setv(i.d, game::SDA2 + i.imm, true); }
            else if (i.a == 13) { int d = i.imm + SDA_OFF; if (d < -32768) { E(Df(15, 2, 13, -1)); E(Df(14, i.d, 2, d + 65536)); } else E(Df(14, i.d, 13, d)); setv(i.d, game::SDA + i.imm, true); }
            else { bool c = isclean(i.a), kn = s.known >> i.a & 1; u32 v = s.val[i.a] + i.imm; E(w); if (kn) setv(i.d, v, c); else set(i.d, c); }
            break;
        case 15:
            if (i.d == 2 || i.d == 13) { note("base register kept"); break; }
            uses2(i.a);
            if (!i.a && u32(i.imm) << 16 == game::WII_LOCKED_CACHE) { bool uses = false; for (auto& u : game::LOCKED_CACHE_USERS) uses |= pc >= u.from && pc < u.to; if (uses) { E(Df(15, i.d, 0, int(game::LOCKED_CACHE >> 16) - 0x10000)); setv(i.d, game::LOCKED_CACHE, false); note("locked cache"); break; } }
            if (!i.a) { E(w); setv(i.d, u32(i.imm) << 16, i.imm >= 0); }
            else { bool kn = s.known >> i.a & 1; u32 v = s.val[i.a] + (u32(i.imm) << 16); E(w); if (kn) setv(i.d, v, false); else set(i.d, false); }
            break;
        case 16: { if (target[k] < 0) { trap("branch out of the code"); break; } if (emit) buf.push_back({w & 0xFFFF0003u & ~2u, ins[target[k]].at, 2}); break; }
        case 18: { if (target[k] < 0) { trap("branch out of the code"); break; } if (emit) buf.push_back({0x48000000u | (w & 1), ins[target[k]].at, 1}); break; }
        case 17: note("system call dropped"); break;
        case 19:
            if (i.x == 16 && !i.rc) E(w);
            else if (i.x == 16) { E(mfs(2, 8)); E(Df(32, 2, 2, 0)); E(mts(2, 8)); E(w); note("jump looked up"); }
            else if (i.x == 528 && k && !ins[k].leader && ins[k - 1].at == pc - 4 && (ins[k - 1].w & 0xFC1FFFFFu) == 0x7C0903A6u && (w == 0x4E800421u || w == 0x4E800420u)) {
                if (const u32 to = usual(pc); to && emit) { E(0x409E0000u | 12); buf.push_back({0x48000001u, to, 1}); E(0x48000000u | 8); note("straight to the usual one"); } E(w); }
            else if (i.x == 528) { E(mfs(2, 9)); E(Df(32, 2, 2, 0)); E(mts(2, 9)); E(w); note("jump looked up"); }
            else if (i.x == 50) trap("rfi");
            else E(w);
            break;
        case 20: if (i.rc) { E(w & ~1u); E(test(i.a)); } else E(w); set(i.a, false); break;
        case 21: case 23: { unsigned mb = i.c, me = w >> 1 & 31; uses2(i.d); if (i.d == 2) bad("r2 rotated");
            { { const bool kn = i.op == 21 && s.known >> i.d & 1; const u32 v0 = s.val[i.d], ro = i.b ? v0 << i.b | v0 >> (32 - i.b) : v0, m = mb <= me ? (~0u >> mb) & (~0u << (31 - me)) : (~0u >> mb) | (~0u << (31 - me)); E(w & ~1u); set(i.a, mb <= me, mb <= me); if (kn) { s.known |= 1u << i.a; s.val[i.a] = ro & m; } if (i.rc) E(test(i.a)); } } break; }
        case 24: case 25: case 26: case 27: { bool c = isclean(i.d), kn = s.known >> i.d & 1; u32 im16 = w & 0xFFFF, v = s.val[i.d];
            if (i.a == 2 || i.a == 13) { note("base register kept"); break; }
            if (w == 0x60000000u) { E(w); break; }
            if (i.d == 2) bad("r2 in a calculation");
            E(w); v = i.op == 24 ? v | im16 : i.op == 25 ? v | im16 << 16 : i.op == 26 ? v ^ im16 : v ^ im16 << 16; if (kn) setv(i.a, v, c); else set(i.a, c); break; }
        case 28: E(w); set(i.a, true, true); break;
        case 29: E(w); set(i.a, true, true); if (w & 0x8000) E(test(i.a)); break;
        case 32: case 33: case 34: case 35: case 40: case 41: case 42: case 43: case 48: case 49: case 50: case 51: {
            if (hw(i.a, i.imm)) { hwtrap(i.a); if (i.op & 1) { set(i.a, true, true); sum_to = i.a; } if (i.op < 48) set(i.d, true, true); break; }
            bool up = i.op & 1, fl = i.op >= 48; int d = i.imm; bool skip = !fl && (i.d == 2 || i.d == 13); if (skip) { note("base register kept"); break; }
            const bool lha = i.op == 42 || i.op == 43;
            if (i.op == 32 && !keptFrom.empty() && keptFrom[k]) { E(clr(i.d, keptFrom[k])); set(i.d, true, true); note("read back from a register"); break; }
            int b = base(i.a, d); E(Df(lha ? i.op - 2 : i.op, i.d, b, d)); if (lha) E(Xf(31, i.d, i.d, 0, 922)); if (up) { bool c = isclean(i.a); u32 kn = s.known >> i.a & 1, v = s.val[i.a] + d; set(i.a, c); if (kn) { s.known |= 1u << i.a; s.val[i.a] = v; } }
            if (!fl) { bool h = i.op == 32 && holds(fixed(i.a, i.imm)); set(i.d, true, i.op < 42); if (h) s.near |= 1u << i.d; } else if (i.op < 50) { single(i.d); if (emit && !up && b != 2) loaded[0] = loaded[1] = {b, d}; } break; }
        case 36: case 37: case 38: case 39: case 44: case 45: case 52: case 53: case 54: case 55: {
            int d = i.imm; bool up = i.op & 1;
            if (fifo(i.a, d) && i.op == 54) bad("double to the fifo");
            if (fifo(i.a, d) && i.op == 52) { floats(1); break; }
            if (fifo(i.a, d)) { const int plain = up && i.op < 56 ? i.op & ~1 : i.op; int n = plain == 38 ? 1 : plain == 44 ? 2 : 4; if (up) { E(Df(14, i.a, i.a, d)); s.val[i.a] += d; } if (i.d == 2 && i.op < 48) bad("r2 stored"); if (emit) { place(); E(Df(plain, i.d, 2, fifo_at)); fifo_at += n; } note("graphics fifo"); break; }
            if (hw(i.a, d)) { hwtrap(i.a); if (up) { set(i.a, true, true); sum_to = i.a; } break; }
            if (i.op == 36 && close(i.d)) if (u32 e = fixed(i.a, d)) grew |= keeps.insert(e).second;
            if (i.op < 48 && i.d == 2) { if (i.a == 2 || up) bad("r2 stored"); int b = base(i.a, d); uses2(2); E(Df(i.op, 2, b, d)); break; }
            if (i.op == 36 && !keptIn.empty() && keptIn[k]) E(31u << 26 | i.d << 21 | unsigned(keptIn[k]) << 16 | i.d << 11 | 444u << 1);
            int b = base(i.a, d); E(Df(i.op, i.d, b, d)); if (up) { bool c = isclean(i.a); u32 kn = s.known >> i.a & 1, v = s.val[i.a] + d; set(i.a, c); if (kn) { s.known |= 1u << i.a; s.val[i.a] = v; } } break; }
        case 46: { int d = i.imm, b = base(i.a, d); for (int r = int(i.d); r < 32; r++) if (r != b) E(Df(32, r, b, d + 4 * (r - int(i.d)))); if (b >= int(i.d)) E(Df(32, b, b, d + 4 * (b - int(i.d)))); for (int r = i.d; r < 32; r++) set(r, true, true); break; }
        case 47: { int d = i.imm, b = base(i.a, d); if (i.d <= 2) uses2(2); for (int r = int(i.d); r < 32; r++) E(Df(36, r, b, d + 4 * (r - int(i.d)))); break; }
        case 56: case 57: case 60: case 61: {
            int d = int(w << 20) >> 20, g = w >> 12 & 7, one = w >> 15 & 1; bool up = i.op & 1, ldq = i.op < 60;
            if (save[k]) { if (ldq) { if (emit) forget(i.d); } else if (emit) putback(i.d); E(ldq ? Df(58, 2, 1, d) : ld(2, ctx::PS1 + 8 * i.d)); E(ldq ? st(2, ctx::PS1 + 8 * i.d) : Df(62, 2, 1, d)); note("whole float kept"); break; }
            const u32 fmt = s.gknown >> g & 1 ? s.gval[g] : packed_fixed[g];  // the lower half: storing, the upper one: loading
            const int form = fmt == ~0u ? -1 : int(fmt >> (ldq ? 16 : 0) & 7), scale = fmt == ~0u ? 0 : int(fmt >> (ldq ? 24 : 8) & 63);
            if (g && fmt != ~0u && form && form < 4) bad("an odd format");
            if (g && fmt == ~0u) bad("format followed in vain"); else if (g && emit && !room(scale && !ldq ? 5 : 4)) { bad("no room"); if (getenv("LIFT_ROOM")) printf("%08X free %d guest %08X fin %016llx fout %016llx\n", pc, __builtin_popcount(~guest), guest, (unsigned long long)fin[k], (unsigned long long)fout[k]); }
            if (g && form >= 4 && (!scale || scale == 63 || scale_slot(scale) >= 0) && !hw(i.a, d) && !fifo(i.a, d) && !far(i.a, d) && (!emit || room(scale && !ldq ? 5 : 4))) {
                int b = base(i.a, d); const int step = form & 1 ? 2 : 1;
                if (ldq) {
                    auto one_of = [&](int n, int to, int slot) { E(Df(form & 1 ? 40 : 34, 2, b, d + n * step)); if (form >= 6) E(Xf(31, 2, 2, 0, form == 6 ? 954 : 922)); E(st(2, slot)); (void)to; };
                    if (emit) {
                        int t = -1; if (wants) t = take();
                        one_of(0, i.d, ctx::SPILL); if (wants && !one) one_of(1, t, ctx::SPILL + 8);
                        E(lfd(i.d, ctx::SPILL)); if (wants) E(one ? Df(48, t, 13, ctx::ONE) : lfd(t, ctx::SPILL + 8));
                        E(Xf(63, i.d, 0, i.d, 846)); if (wants) { if (!one) E(Xf(63, t, 0, t, 846)); becomes(i.d, t); }
                        if (scale) { int q = take(); E(Df(48, q, 13, scale == 63 ? ctx::DYN + 8 * g : ctx::SCALE + 4 * scale_slot(scale))); E(Af(59, i.d, i.d, 0, q, 25)); if (wants && !one) E(Af(59, t, t, 0, q, 25)); }
                    }
                } else if (emit) {
                    const int L = ctx::LIMIT + 8 * (form - 4), a = take(), z = take();
                    for (int n = 0; n < (one ? 1 : 2); n++) {
                        int from = n ? H(i.d) : int(i.d); int big = -1;
                        if (scale) { big = take(); E(Df(48, big, 13, scale == 63 ? ctx::DYN + 8 * g + 4 : ctx::UPSCALE + 4 * scale_slot(scale))); E(Af(63, big, from, 0, big, 25)); from = big; }
                        E(Df(48, z, 13, L)); E(Af(63, a, z, from, 0, 20)); E(Af(63, a, a, z, from, 23));           // the smaller (what is no number: the limit)
                        E(Df(48, z, 13, L + 4)); { int q = take(); E(Af(63, q, a, z, 0, 20)); E(Af(63, a, q, z, a, 23)); busy &= ~(1u << q); }
                        E(Xf(63, a, 0, a, 15)); E(stfd(a, ctx::SPILL + 8 * n)); if (big >= 0) busy &= ~(1u << big);
                    }
                    for (int n = 0; n < (one ? 1 : 2); n++) { E(Df(32, 2, 13, ctx::SPILL + 8 * n + 4)); E(Df(form & 1 ? 44 : 38, 2, b, d + n * step)); }
                }
                if (up) { E(Df(14, i.a, i.a, d)); s.known &= ~(1u << i.a); }
                note(ldq ? "packed load made" : "packed store made"); break;
            }
            if (g) { if (!ldq && fifo(i.a, d)) bad("packed store to the fifo"); if (hw(i.a, d)) bad("pair to the hardware"); if (i.a != 1 && i.a != 2 && i.a != 13) need(i.a); trap(ldq ? "packed load" : "packed store"); if (up) set(i.a, true); break; }
            if (!ldq && fifo(i.a, d)) {
                floats(one ? 1 : 2); break; }
            if (hw(i.a, d)) bad("pair to the hardware"); int b = base(i.a, d);
            if (emit && ldq && !up && b != 2) { loaded[0] = {b, d}; if (!one) loaded[1] = {b, d + 4}; }
            if (emit && ldq && !wants) E(Df(48, i.d, b, d));
            else if (ldq && room(2)) { int t = take(); E(one ? Df(48, t, 13, ctx::ONE) : Df(48, t, b, d + 4)); E(Df(48, i.d, b, d)); becomes(i.d, t); }
            else if (!ldq && (one || room(2))) { E(Df(52, i.d, b, d)); if (!one) E(Df(52, H(i.d), b, d + 4)); }
            else if (ldq) { if (one) { E(Df(48, i.d, 13, ctx::ONE)); E(stfd(i.d, ctx::PS1 + 8 * i.d)); } else { E(Df(48, i.d, b, d + 4)); E(stfd(i.d, ctx::PS1 + 8 * i.d)); } E(Df(48, i.d, b, d)); }
            else { if (emit) { putback(i.d); half[i.d] = -1; } E(Df(52, i.d, b, d)); if (!one) { E(stfd(i.d, ctx::SPILL)); E(lfd(i.d, ctx::PS1 + 8 * i.d)); E(Df(52, i.d, b, d + 4)); E(lfd(i.d, ctx::SPILL)); } }
            if (up) { E(Df(14, i.a, i.a, d)); s.known &= ~(1u << i.a); }
            note("pair loaded or stored"); break; }
        case 59:
            if ((i.x & 31) == 24) { if (i.d != i.b) { E(Df(48, i.d, 13, ctx::ONE)); E(Af(59, i.d, i.d, i.b, 0, 18)); } else { int t = i.b ? 0 : 1; E(stfd(t, ctx::SPILL)); E(Df(48, t, 13, ctx::ONE)); E(Af(59, i.d, t, i.b, 0, 18)); E(lfd(t, ctx::SPILL)); } note("estimate"); if (i.rc) bad("float compare bits"); }
            else E(w);
            single(i.d); break;
        case 63:
            if ((i.x & 31) == 26) { int t = i.d == 0 || i.b == 0 ? (i.d == 1 || i.b == 1 ? 2 : 1) : 0; E(stfd(t, ctx::SPILL)); E(Df(48, t, 13, ctx::ONE)); E(Af(63, i.d, 0, i.b, 0, 22)); E(Af(63, i.d, t, i.d, 0, 18)); E(lfd(t, ctx::SPILL)); note("estimate"); }
            else E(w);
            if (i.x == 12) single(i.d);
            break;
        case 4: {
            if (i.x == 1014) { trap("dcbz_l"); break; }
            if (save[k]) { if ((i.x & 63) == 6) { if (emit) forget(i.d); E(Xf(31, 2, 1, i.b, 21)); E(st(2, ctx::PS1 + 8 * i.d)); } else { if (emit) putback(i.d); E(ld(2, ctx::PS1 + 8 * i.d)); E(Xf(31, 2, 1, i.b, 149)); } note("whole float kept"); break; }
            unsigned x6 = i.x & 63; if (x6 == 6 && !(w >> 7 & 7) && i.a != 2 && i.b != 2 && !(i.a && close(i.a)) && !close(i.b) && (!emit || room(3))) {  // two floats at the sum of two registers
                if (i.a) { E(Xf(31, 2, i.a, i.b, 266)); E(clr(2, 2)); } else E(clr(2, i.b)); const bool one = w >> 10 & 1;
                if (emit) { forget(i.d); leave(i.d); if (wants) { int t = take(); E(one ? Df(48, t, 13, ctx::ONE) : Df(48, t, 2, 4)); E(Df(48, i.d, 2, 0)); becomes(i.d, t); } else E(Df(48, i.d, 2, 0)); }
                note("packed load made"); break;
            }
            if (x6 == 7 && !(w >> 7 & 7) && i.a != 2 && i.b != 2 && !(i.a && close(i.a)) && !close(i.b) && (!emit || room(1))) {  // and stored there
                const bool one = w >> 10 & 1; const int q = emit && !one ? H(i.d) : 0;
                if (i.a) { E(Xf(31, 2, i.a, i.b, 266)); E(clr(2, 2)); } else E(clr(2, i.b));
                E(Df(52, i.d, 2, 0)); if (!one) E(Df(52, q, 2, 4));
                note("packed store made"); break;
            }
            if (x6 == 6 || x6 == 7 || x6 == 38 || x6 == 39) { trap("packed load or store, indexed"); break; }
            note("pair calculated"); if (i.rc) bad("float compare bits");
            if (room(5) && (fw || i.x == 64 || i.x == 96 || i.x == 0 || i.x == 32)) {
                const int A = i.a, B = i.b, C = i.c, X = i.d, x5 = i.x & 31; int p = -1; const bool two = wants; if (two) note("pair in floats");
                // the second half first, then the first one, which may write over what the second needs
                auto done = [&](u32 first, bool copy = false) {
                    if (two && p == X) { p = take(); E(fmr(p, X)); }
                    leave(X, X); if (!(copy && (first >> 11 & 31) == u32(X))) E(first); if (two) becomes(X, p); else forget(X);
                };
                auto ar = [&](int op, int a, int b, int c, int x) { p = take(); E(Af(op, p, a, b, c, x)); };
                bool did = true;
                if (x5 == 18 || x5 == 20 || x5 == 21) { if (two) { int a = H(A), b = H(B); ar(59, a, b, 0, x5); } done(Af(59, X, A, B, 0, x5)); }
                else if (x5 == 25) { if (two) { int a = H(A), c = H(C); ar(59, a, 0, c, 25); } done(Af(59, X, A, 0, C, 25)); }
                else if (x5 >= 28 || x5 == 23) { int o = x5 == 23 ? 63 : 59; if (two) { int a = H(A), b = H(B), c = H(C); ar(o, a, b, c, x5); } done(Af(o, X, A, B, C, x5)); }
                else if (x5 == 24) { int e = take(); E(Df(48, e, 13, ctx::ONE)); if (two) { int b = H(B); ar(59, e, b, 0, 18); } done(Af(59, X, e, B, 0, 18)); }
                else if (x5 == 26) { int e = take(); E(Df(48, e, 13, ctx::ONE)); if (two) { int b = H(B); p = take(); E(Af(63, p, 0, b, 0, 22)); E(Af(59, p, e, p, 0, 18)); } done(Af(63, X, 0, B, 0, 22)); E(Af(59, X, e, X, 0, 18)); }
                else if (x5 == 10) { int b = H(B); if (two) p = H(C); if (two && p == X && b == X) { p = take(); E(fmr(p, X)); } done(Af(59, X, A, b, 0, 21)); }
                else if (x5 == 11) { if (two) { int b = H(B); ar(59, A, b, 0, 21); } done(fmr(X, C), true); }
                else if (x5 == 12 || x5 == 13) { int c = x5 == 13 ? H(C) : C; if (two) { int a = H(A); ar(59, a, 0, c, 25); } done(Af(59, X, A, 0, c, 25)); }
                else if (x5 == 14 || x5 == 15) { int c = x5 == 15 ? H(C) : C; if (two) { int a = H(A), b = H(B); ar(59, a, b, c, 29); } done(Af(59, X, A, B, c, 29)); }
                else if (i.x == 0 || i.x == 32) E(Xf(63, X & 28, A, B, i.x));
                else if (i.x == 64 || i.x == 96) { int a = H(A), b = H(B); E(Xf(63, X & 28, a, b, i.x == 96 ? 32 : 0)); }
                else if (i.x == 40 || i.x == 136 || i.x == 264) { if (two) { int b = H(B); p = take(); E(Xf(63, p, 0, b, i.x)); } done(Xf(63, X, 0, B, i.x)); }
                else if (i.x == 72) { if (two) p = H(B); done(fmr(X, B), true); }
                else if (i.x == 528) { p = B; done(fmr(X, A), true); }
                else if (i.x == 560) { if (two) p = H(B); done(fmr(X, A), true); }
                else if (i.x == 592) { int a = H(A); p = B; done(fmr(X, a), true); }
                else if (i.x == 624) { int a = H(A); if (two) p = H(B); done(fmr(X, a), true); }
                else did = false;
                if (did) break;
            }
            if (emit) { for (int r : {int(i.a), int(i.b), int(i.c), int(i.d)}) { putback(r); half[r] = -1; } if (fw) leave(i.d); }
            // temporaries that the instruction does not use
            int t[3], n = 0; for (int r = 0; n < 3; r++) if (r != int(i.a) && r != int(i.b) && r != int(i.c) && r != int(i.d)) t[n++] = r;
            const int A = i.a, B = i.b, C = i.c, X = i.d, P = ctx::PS1;
            auto in = [&](int m) { for (int q = 0; q < m; q++) E(stfd(t[q], ctx::SPILL + 8 * q)); };
            auto un = [&](int m) { for (int q = 0; q < m; q++) E(lfd(t[q], ctx::SPILL + 8 * q)); };
            auto p1 = [&](int r) { return P + 8 * r; };
            unsigned x5 = i.x & 31;
            if (x5 == 18 || x5 == 20 || x5 == 21) { in(2); E(lfd(t[0], p1(A))); E(lfd(t[1], p1(B))); E(Af(59, t[0], t[0], t[1], 0, x5)); E(Af(59, X, A, B, 0, x5)); E(stfd(t[0], p1(X))); un(2); }
            else if (x5 == 25) { in(2); E(lfd(t[0], p1(A))); E(lfd(t[1], p1(C))); E(Af(59, t[0], t[0], 0, t[1], 25)); E(Af(59, X, A, 0, C, 25)); E(stfd(t[0], p1(X))); un(2); }
            else if (x5 >= 28 || x5 == 23) { int o = x5 == 23 ? 63 : 59; in(3); E(lfd(t[0], p1(A))); E(lfd(t[1], p1(B))); E(lfd(t[2], p1(C))); E(Af(o, t[0], t[0], t[1], t[2], x5)); E(Af(o, X, A, B, C, x5)); E(stfd(t[0], p1(X))); un(3); }
            else if (x5 == 24) { in(2); E(Df(48, t[0], 13, ctx::ONE)); E(lfd(t[1], p1(B))); E(Af(59, t[1], t[0], t[1], 0, 18)); E(Af(59, X, t[0], B, 0, 18)); E(stfd(t[1], p1(X))); un(2); }
            else if (x5 == 26) { in(2); E(Df(48, t[0], 13, ctx::ONE)); E(lfd(t[1], p1(B))); E(Af(63, t[1], 0, t[1], 0, 22)); E(Af(59, t[1], t[0], t[1], 0, 18)); E(Af(63, X, 0, B, 0, 22)); E(Af(59, X, t[0], X, 0, 18)); E(stfd(t[1], p1(X))); un(2); }
            else if (x5 == 10) { in(2); E(lfd(t[0], p1(B))); E(lfd(t[1], p1(C))); E(Af(59, X, A, t[0], 0, 21)); E(stfd(t[1], p1(X))); un(2); }      // sum0: A0+B1, C1
            else if (x5 == 11) { in(2); E(lfd(t[0], p1(B))); E(Af(59, t[0], A, t[0], 0, 21)); E(fmr(X, C)); E(stfd(t[0], p1(X))); un(2); }              // sum1: C0, A0+B1
            else if (x5 == 12 || x5 == 13) { in(2); if (x5 == 13) E(lfd(t[1], p1(C))); else E(fmr(t[1], C)); E(lfd(t[0], p1(A))); E(Af(59, t[0], t[0], 0, t[1], 25)); E(Af(59, X, A, 0, t[1], 25)); E(stfd(t[0], p1(X))); un(2); }
            else if (x5 == 14 || x5 == 15) { in(3); if (x5 == 15) E(lfd(t[2], p1(C))); else E(fmr(t[2], C)); E(lfd(t[0], p1(A))); E(lfd(t[1], p1(B))); E(Af(59, t[0], t[0], t[1], t[2], 29)); E(Af(59, X, A, B, t[2], 29)); E(stfd(t[0], p1(X))); un(3); }
            else if (i.x == 0 || i.x == 32) E(Xf(63, X & 28, A, B, i.x));
            else if (i.x == 64 || i.x == 96) { in(2); E(lfd(t[0], p1(A))); E(lfd(t[1], p1(B))); E(Xf(63, X & 28, t[0], t[1], i.x == 96 ? 32 : 0)); un(2); }
            else if (i.x == 40 || i.x == 72 || i.x == 136 || i.x == 264) { in(1); E(lfd(t[0], p1(B))); if (i.x != 72) E(Xf(63, t[0], 0, t[0], i.x)); E(Xf(63, X, 0, B, i.x)); E(stfd(t[0], p1(X))); un(1); }
            else if (i.x == 528) { in(1); E(fmr(t[0], B)); E(fmr(X, A)); E(stfd(t[0], p1(X))); un(1); }                                              // A0 B0
            else if (i.x == 560) { in(1); E(lfd(t[0], p1(B))); E(fmr(X, A)); E(stfd(t[0], p1(X))); un(1); }                                          // A0 B1
            else if (i.x == 592) { in(2); E(fmr(t[0], B)); E(lfd(t[1], p1(A))); E(fmr(X, t[1])); E(stfd(t[0], p1(X))); un(2); }                    // A1 B0
            else if (i.x == 624) { in(2); E(lfd(t[0], p1(B))); E(lfd(t[1], p1(A))); E(fmr(X, t[1])); E(stfd(t[0], p1(X))); un(2); }                // A1 B1
            else trap("unknown pair instruction");
            break; }
        case 31: {
            // loads and stores with two registers -> the plain form through r2
            int plain = -1; bool ldx = false, up = false;
            switch (i.x) { case 23: plain = 32; ldx = true; break; case 55: plain = 32; ldx = up = true; break; case 87: plain = 34; ldx = true; break; case 119: plain = 34; ldx = up = true; break;
                case 279: plain = 40; ldx = true; break; case 311: plain = 40; ldx = up = true; break; case 343: plain = 42; ldx = true; break; case 375: plain = 42; ldx = up = true; break;
                case 151: plain = 36; break; case 183: plain = 36; up = true; break; case 215: plain = 38; break; case 247: plain = 38; up = true; break; case 407: plain = 44; break; case 439: plain = 44; up = true; break;
                case 535: plain = 48; ldx = true; break; case 567: plain = 48; ldx = up = true; break; case 599: plain = 50; ldx = true; break; case 631: plain = 50; ldx = up = true; break;
                case 663: plain = 52; break; case 695: plain = 52; up = true; break; case 727: plain = 54; break; case 759: plain = 54; up = true; break; }
            auto sum = [&] { if (i.a == 2 || i.b == 2) { uses2(2); if (i.a == i.b) bad("r2 twice"); } if (!i.a) E(clr(2, i.b)); else { E(Xf(31, 2, i.a, i.b, 266)); E(clr(2, 2)); } note("address of two registers"); };
            if (plain >= 0 && ((i.a && close(i.a)) || close(i.b))) { if (emit) hardware.insert(pc); trap("hardware register"); if (up) set(i.a, true, true); if (ldx && plain < 48) set(i.d, true, true); break; }
            if (plain >= 0 && plain < 48 && ldx && !up && i.a && i.d != 0 && i.d != 2 && i.d != 13 && i.a != 2 && i.b != 2) {   // the register to be loaded holds the address: r2 may have the place in the fifo
                E(Xf(31, i.d, i.a, i.b, 266)); E(clr(i.d, i.d)); note("address of two registers"); E(Df(plain == 42 ? 40 : plain, i.d, i.d, 0)); if (plain == 42) E(Xf(31, i.d, i.d, 0, 922)); set(i.d, true, plain < 42); break; }
            if (plain >= 0) { sum(); if (plain < 48 && i.d == 2) bad("r2 stored"); E(Df(plain == 42 ? 40 : plain, i.d, 2, 0)); if (plain == 42) E(Xf(31, i.d, i.d, 0, 922)); if (up) { E(mr(i.a, 2)); set(i.a, true, true); } if (ldx && plain < 48) set(i.d, true, plain < 42); if (ldx && plain == 48) single(i.d); break; }
            switch (i.x) {
            case 534: case 790: sum(); E(Xf(31, i.d, 0, 2, i.x)); set(i.d, true); break;
            case 662: case 918: case 983: sum(); E(Xf(31, i.d, 0, 2, i.x)); break;
            case 20: sum(); E(Xf(31, i.d, 0, 2, 20)); set(i.d, true); break;
            case 150: sum(); E(w & 0xFFE007FFu & ~0x1F0000u & ~0xF800u | 2u << 11); break;
            case 54: case 86: case 278: case 246: case 470: case 982: note("cache instruction dropped"); break;
            case 1014: trap("dcbz"); break;
            case 598: case 854: E(w); break;
            case 0: case 32: if (w >> 21 & 1) bad("64-bit compare"); if (i.a == 2 || i.b == 2) uses2(2); E(w); break;
            case 4: E(w); break;
            case 19: E(w); set(i.d, true); break;
            case 144: E(w); break;
            case 83: E(Df(32, i.d, 13, ctx::MSR)); set(i.d, true); break;
            case 146: E(Df(36, i.d, 13, ctx::MSR)); break;
            case 371: E(w); if (((w >> 16 & 31) | (w >> 6 & 0x3E0)) == 269) { E(Df(32, 2, 13, ctx::DATE)); E(Xf(31, i.d, i.d, 2, 266)); } set(i.d, true); note("clock"); break;
            case 339: { int n = (w >> 16 & 31) | (w >> 6 & 0x3E0); if (n == 1 || n == 8 || n == 9) { E(w); set(i.d, true, true); } else { E(Df(32, i.d, 13, sprslot(n))); set(i.d, true, true); note("special register"); } break; }
            case 467: { int n = (w >> 16 & 31) | (w >> 6 & 0x3E0); if (n == 1) E(w); else if (n == 9 && k + 1 < N && !ins[k + 1].leader && ins[k + 1].at == pc + 4 && (ins[k + 1].w == 0x4E800421u || ins[k + 1].w == 0x4E800420u)) {
                    // right before a jump to there: looked up at once
                    int f = i.d; if (!sure(f)) { E(clr(2, f)); f = 2; } E(Df(32, 2, f, 0)); E(mts(2, 9)); note("jump looked up");
                    if (const u32 to = usual(pc + 4)) { const u32 lo = to & 0xFFFF; E(Df(15, 2, i.d, int(int16_t(0x10000 - (to >> 16))))); E(10u << 26 | 28u << 21 | 2u << 16 | lo); } }
                else if (n == 8 || n == 9) { if (!sure(i.d)) { E(clr(2, i.d)); E(mts(2, n)); } else E(w); } else { if (n >= 912 && n < 920) { const int g = n - 912; if (s.known >> i.d & 1) { s.gknown |= 1u << g; s.gval[g] = s.val[i.d]; note("format known"); if (packed_fixed[g] != ~0u && packed_fixed[g] != s.val[i.d]) bad("a fixed format changes"); } else {
                    // the kind is written down (ori rX,scale<<8,kind; the same in the upper half), the scale comes from the model: looked up now, for all that follows
                    int kind = -1, src = i.d; for (int j = k - 1; j > 0 && j > k - 24; j--) { D p(ins[j].w); if (p.op == 31 && p.x == 444 && int(p.a) == src && int(p.d) != src) break; if (p.op == 24 && int(p.a) == src) { if ((ins[j].w & 0xFFFF) < 8) kind = ins[j].w & 7; break; } if ((p.op == 14 || p.op == 15 || p.op == 32) && int(p.d) == src) break; }
                    if (kind >= 4) { s.gknown |= 1u << g; s.gval[g] = 0x3F003F00u | kind | kind << 16; note("format with a scale of the model's"); }
                    else { s.gknown &= ~(1u << g); bad("format not known"); }
                    if (kind >= 4) for (int up = 0; up < 2; up++) { E(Df(21, i.d, 2, 0) | 26u << 11 | 26u << 6 | 29u << 1); E(Xf(31, 2, 2, 13, 266)); E(Df(32, 2, 2, up ? ctx::UPSCALE : ctx::SCALE)); E(Df(36, 2, 13, ctx::DYN + 8 * g + 4 * up)); }
                } } if (i.d == 2) uses2(2); E(Df(36, i.d, 13, sprslot(n))); note("special register"); } break; }
            case 595: case 659: case 210: case 242: case 310: case 438: trap("privileged"); break;
            default: {
                unsigned x9 = i.x & 511; bool oe = i.x >> 9;
                switch (x9) {
                case 10: case 138: case 8: case 136: {  // addc adde subfc subfe
                    if (oe) bad("overflow bit"); int a = 2, b = i.b; E(extsw(2, i.a)); if (i.b == i.a) b = 2; else { E(extsw(i.b, i.b)); s.clean &= ~(1u << i.b); s.strict &= ~(1u << i.b); if (i.b == 1) bad("stack pointer in a carry"); }
                    E(Xf(31, i.d, a, b, i.x)); set(i.d, false); lt(i.d, 0, i.rc); note("carry"); break; }
                case 202: case 234: case 200: case 232: if (oe) bad("overflow bit"); E(extsw(2, i.a)); E(Xf(31, i.d, 2, 0, i.x)); set(i.d, false); lt(i.d, 0, i.rc); note("carry"); break;
                case 266: case 40: case 235: case 75: case 11: case 491: case 459: case 104: {
                    if (oe) bad("overflow bit"); if (i.a == 2 || (i.b == 2 && x9 != 104)) bad("r2 in a calculation");
                    E(w & ~1u); set(i.d, false); lt(i.d, 0, i.rc); break; }
                default: {
                    bool S = isclean(i.d), B = isclean(i.b), c = false;
                    if (i.d == 2 && (i.x != 444 || i.b == 2)) uses2(2);
                    switch (i.x) {
                    case 28: c = S || B; break; case 60: c = S; break; case 444: c = S && B; break; case 316: c = S && B; break; case 412: case 476: case 284: case 124: c = false; break;
                    case 24: case 536: c = true; break; case 792: case 824: c = false; break; case 26: c = true; break; case 954: case 922: c = true; break;
                    default: trap("unknown instruction"); return;
                    }
                    if (i.a == 2 || i.a == 13) { note("base register kept"); break; }
                    bool sr = i.x == 444 ? sure(i.d) && sure(i.b) : i.x == 28 ? sure(i.d) || sure(i.b) : i.x == 24 || i.x == 536 || i.x == 26;
                    bool kn = i.x == 444 && s.known >> i.d & 1 && s.known >> i.b & 1; u32 v = s.val[i.d] | s.val[i.b];
                    E(w & ~1u); set(i.a, c, sr); lt(i.a, 0, i.rc);
                    if (kn) { s.known |= 1u << i.a; s.val[i.a] = v; }
                    break; }
                }
            } }
            break; }
        default:
            if (w) trap("unknown instruction"); else E(0x7FE00008);  // padding: stop
        }
        s.known &= ~(1u << 2 | 1u << 13); s.clean |= 1u << 1 | 1u << 13; s.strict |= 1u << 13; s.strict &= s.clean;
    };

    // ---- what is known at each block's start
    vector<State> st0(N); vector<char> seen(N, 0); vector<int> work;
    State none; memset(&none, 0, sizeof none); none.clean = 1u << 1 | 1u << 13; none.strict = 1u << 13;
    for (int k = 0; k < N; k++) if (entry[k]) { st0[k] = none; seen[k] = 1; work.push_back(k); }
    auto merge = [&](int k, const State& s) {
        if (entry[k]) return;
        if (!seen[k]) { st0[k] = s; seen[k] = 1; work.push_back(k); return; }
        State m = st0[k]; m.near |= s.near; m.clean &= s.clean; m.strict &= s.strict; u32 kn = m.known & s.known; for (int r = 0; r < 32; r++) if (kn >> r & 1 && m.val[r] != s.val[r]) kn &= ~(1u << r); m.known = kn; u32 gk = m.gknown & s.gknown; for (int g = 0; g < 8; g++) if (gk >> g & 1 && m.gval[g] != s.gval[g]) gk &= ~(1u << g); m.gknown = gk;
        if (!same(m, st0[k])) { st0[k] = m; work.push_back(k); }
    };
    for (;;) {  // again when a variable turned out to hold the address of a hardware register
    while (!work.empty()) {
        int k = work.back(); work.pop_back(); State s = st0[k];
        for (;;) {
            D i(ins[k].w); u32 w = ins[k].w; step(s, k);
            bool call = (i.op == 16 || i.op == 18 || (i.op == 19 && (i.x == 16 || i.x == 528))) && w & 1;
            bool stop = (i.op == 18 && !(w & 1)) || (i.op == 19 && (i.x == 16 || i.x == 528 || i.x == 50) && !(w & 1) && (i.d & 20) == 20);
            if (call) { s.clean &= KEEP; s.strict &= KEEP; s.known &= KEEP; s.near &= KEEP; if (target[k] >= 0) s.gknown &= ~sets[target[k]]; } else if (target[k] >= 0) merge(target[k], s);
            if (stop || k + 1 >= N || ins[k + 1].at != ins[k].at + 4) break;
            k++; if (ins[k].leader) { merge(k, s); break; }
        }
    }
        if (!grew) break;
        grew = false; seen.assign(N, 0);
        for (int k = 0; k < N; k++) if (entry[k]) { st0[k] = none; seen[k] = 1; work.push_back(k); }
    }
    if (const char* e = getenv("LIFT_SHOW")) { const int k = at(strtoul(e, 0, 16)); for (int q = k; q < k + 14; q++) fprintf(stderr, "%08x %08x live %08x\n", ins[q].at, ins[q].w, glive[q]); }
    // ---- what a function puts on its stack and soon reads back (its return address, the registers it has to keep): a PS3
    // waits 40 steps for that. Where a register stays free from there to there, in this function and in all it calls, a copy
    // waits in it. The words on the stack are written all the same.
    keptIn.assign(N, 0); keptFrom.assign(N, 0); copied.assign(N, 0);
    if (!getenv("LIFT_ASIS") && !counting) {
        const u32 ALL_ = 0x1FF9u, MAY = 0x1FF8u;  // r0, r3 to r12; and those a copy can wait in
        vector<char> begins_(N, 0); for (int k = 0; k < N; k++) if (target[k] >= 0 && ins[k].w & 1) begins_[target[k]] = 1;
        vector<char> toChip(N, 0); { State s = none; for (int k = 0; k < N; k++) { if (ins[k].leader) s = seen[k] ? st0[k] : none; D q(ins[k].w);
            if (q.a && s.known >> q.a & 1 && ((q.op >= 52 && q.op <= 55) || q.op == 60 || q.op == 61)) toChip[k] = (s.val[q.a] + (q.op >= 60 ? int(ins[k].w << 20) >> 20 : q.imm) & 0xFFFFFF00u) == 0xCC008000u;
            step(s, k); if ((q.op == 16 || q.op == 18 || (q.op == 19 && (q.x == 16 || q.x == 528))) && ins[k].w & 1) { s.clean &= KEEP; s.strict &= KEEP; s.known &= KEEP; s.near &= KEEP; } } }
        std::multimap<int, int> into; for (int k = 0; k < N; k++) if (target[k] >= 0 && !(ins[k].w & 1)) into.insert({target[k], k});
        std::map<int, u32> done; std::set<int> open; size_t copies = 0;
        struct Way { bool call, leaves, always, pointer; };
        auto way = [&](int k) { D i(ins[k].w); const bool l = ins[k].w & 1, rg = i.op == 19 && (i.x == 16 || i.x == 528), j = i.op == 18 || i.op == 16 || rg; return Way{j && l, rg && !l, j && !l && (i.op == 18 || (i.d & 20) == 20), rg && i.x == 528}; };
        std::function<u32(int)> loses;  // the registers that may be others when the function comes back
        auto here = [&](int k) -> u32 { const u32 w = ins[k].w, g = g_moves(w, true); D i(w); if (i.op == 46 || i.op == 47 || (i.op == 19 && i.x == 50) || (g_moves(w, false) == ~0u) || toChip[k]) return ALL_; return g & ALL_; };
        loses = [&](int f) -> u32 {
            auto d = done.find(f); if (d != done.end()) return d->second; if (!open.insert(f).second) return ALL_;
            const u32 pc = ins[f].at; u32 all = 0;
            if (OWN.count(pc)) { for (u32 w : OWN.find(pc)->second) { const Ppu p = Ppu::of(w); all |= p.fixed && (w >> 26 != 19 && w >> 26 != 16 && w >> 26 != 18) ? ALL_ : u32(p.w); } all &= ALL_; }
            else if (hle.count(pc) || fast.count(pc)) all = ALL_;
            else {
                vector<int> body; std::set<int> been; vector<int> todo{f};
                while (!todo.empty()) { int k = todo.back(); todo.pop_back();
                    for (; ; k++) { if (k < 0 || k >= N) { all = ALL_; break; } if (k != f && (begins_[k] || OWN.count(ins[k].at) || hle.count(ins[k].at))) { all |= loses(k); break; } if (!been.insert(k).second) break; body.push_back(k); if (body.size() > 6000) { all = ALL_; break; }
                        if (waits.count(ins[k].at) || soft.count(ins[k].at)) all |= 0x19u;
                        all |= here(k); const Way y = way(k);
                        if (y.call) all |= target[k] >= 0 && !y.pointer ? loses(target[k]) : ALL_;
                        else if (y.leaves) { if (y.pointer) all = ALL_; if (y.always) break; }
                        else if (target[k] >= 0) todo.push_back(target[k]); else if (D(ins[k].w).op == 18 || D(ins[k].w).op == 16) all = ALL_;
                        if (y.always) break; if (k + 1 >= N || ins[k + 1].at != ins[k].at + 4) { all = ALL_; break; } } }
                // its copies: from the store, in the row of instructions the function begins with, to the loads
                for (int S = f; S < f + 40 && S < N && !(S > f && ins[S].leader) && !way(S).call && !way(S).leaves; S++) {
                    D q(ins[S].w); if (q.op != 36 || q.a != 1 || keptIn[S] || q.d == 1 || q.d == 2 || q.d == 13 || (q.d >= 3 && q.d <= 12)) continue;
                    // only what the caller's registers held, or the return address: no variable of the function's own
                    int from = -1; for (int k = S - 1; k >= f; k--) if (g_moves(ins[k].w, true) >> q.d & 1) { from = k; break; }
                    if (q.d ? from >= 0 : from < 0 || ins[from].w != 0x7C0802A6u) continue;
                    std::set<int> reach; vector<int> next{S + 1}, loads; u32 no = glive[S] | copied[S]; bool good = true; size_t least = 1000;
                    while (good && !next.empty()) { int k = next.back(); next.pop_back();
                        for (; good; k++) {
                            if (k >= N || k <= S || ins[k].at - ins[S].at > 4096 || (k != f && (begins_[k] || hle.count(ins[k].at)))) { good = false; break; } if (!reach.insert(k).second) break;
                            D i(ins[k].w); const u32 w = ins[k].w; const bool moves1 = g_moves(w, true) >> 1 & 1;
                            if (moves1) { if (i.op == 14 && i.a == 1) { no |= glive[k]; break; } good = false; break; }
                            const bool puts = (i.op >= 36 && i.op <= 39) || i.op == 44 || i.op == 45 || i.op == 47 || (i.op >= 52 && i.op <= 55) || i.op == 60 || i.op == 61;
                            if (puts && i.a == 1) { const int o = i.op >= 60 ? int(w << 20) >> 20 : i.imm; if (o < q.imm + 4 && o + 8 > q.imm && !(i.op < 40 && (i.op & ~1) == 36 && o != q.imm) && !(i.op == 52 && o != q.imm)) { good = false; break; } }
                            no |= glive[k] | copied[k] | here(k) | (g_moves(w, false) == ~0u ? ~0u : g_moves(w, false));
                            if (i.op == 32 && i.a == 1 && i.imm == q.imm && i.d != q.d) { good = false; break; }
                            if (i.op == 32 && i.a == 1 && i.imm == q.imm) { loads.push_back(k); least = std::min(least, size_t(reach.size())); }
                            const Way y = way(k); if (y.pointer && !y.call) { good = false; break; }
                            if (y.call) no |= target[k] >= 0 && !y.pointer ? loses(target[k]) : ALL_;
                            else if (y.leaves) { if (y.always) break; }
                            else if (target[k] >= 0) next.push_back(target[k]); else if (i.op == 18 || i.op == 16) good = false;
                            if (y.always) break; if (k + 1 >= N || ins[k + 1].at != ins[k].at + 4) good = false; } }
                    if (!good || loads.empty() || !(MAY & ~no)) continue;
                    for (int k : reach) { if (k != S + 1 && !reach.count(k - 1) && ins[k - 1].at + 4 == ins[k].at && !way(k - 1).always) good = false; if (entry[k] && !(k > 0 && way(k - 1).call)) good = false; for (auto e = into.lower_bound(k); e != into.end() && e->first == k; ++e) if (!reach.count(e->second)) good = false; }
                    if (!good) continue;
                    const int X = 31 - __builtin_clz(MAY & ~no); keptIn[S] = X; for (int k : loads) keptFrom[k] = X; for (int k : reach) copied[k] |= 1u << X; copied[S] |= 1u << X; all |= 1u << X; copies++;
                }
            }
            open.erase(f); return done[f] = all;
        };
        for (int k = 0; k < N; k++) if (begins_[k] || (entry[k] && D(ins[k].w).op == 37)) loses(k);
        count["kept in a register beside the stack"] = int(copies);
    }
    // ---- the code
    // LIFT_COUNT=1: the code counts how often it does what a PS3 is slow at (ps3/src/gx_front.cpp puts it in the log)
    auto touches = [](unsigned x) { for (unsigned y : {23u, 55u, 87u, 119u, 279u, 311u, 343u, 375u, 534u, 535u, 567u, 599u, 631u, 790u, 20u, 533u, 597u, 151u, 183u, 215u, 247u, 407u, 439u, 662u, 663u, 695u, 727u, 759u, 983u, 918u, 150u, 1014u}) if (x == y) return true; return false; };
    static const char* const kinds[] = {"", "graphics fifo", "graphics fifo floats", "pair calculated", "pair loaded or stored", "second half filled", "jump looked up", "whole float kept", "our function", "address cleared", "address of two registers", "carry", "estimate"};
    auto add = [&](int slot, int n) { const int o = ctx::BASE + 0x600 + 4 * slot; buf.push_back({Df(32, 2, 13, o), 0, 0}); buf.push_back({Df(14, 2, 2, n), 0, 0}); buf.push_back({Df(36, 2, 13, o), 0, 0}); };
    emit = true; State s = none;
    for (int k = 0; k < N; k++) {
        if (ins[k].leader) { s = seen[k] ? st0[k] : none; for (auto& e : source) e.b = -1; }
        const bool toFifo = [&] { D q(ins[k].w); if (!q.a || !(s.known >> q.a & 1)) return false; const u32 e = s.val[q.a] + (q.op >= 56 ? int(ins[k].w << 20) >> 20 : q.imm); return (e & 0xFFFFFF00u) == 0xCC008000u; }(); loaded[0].b = loaded[1].b = -1;
        buf.clear(); const auto before = counting ? count : std::map<std::string, int>(); step(s, k); D i(ins[k].w);
        {   // what of the sources still holds
            const u32 w = ins[k].w, f = f_writes(w) | ps1_writes(w), g = g_moves(w, true); const bool writes = ((i.op >= 36 && i.op <= 39) || i.op == 44 || i.op == 45 || i.op == 47 || (i.op >= 52 && i.op <= 55) || i.op == 60 || i.op == 61) && !toFifo;
            const bool other = i.op == 31 ? g_moves(w, false) == ~0u || !g || (i.x == 183 || i.x == 247 || i.x == 439 || i.x == 695 || i.x == 759) : i.op == 4 ? (i.x & 63) == 7 || (i.x & 63) == 39 || i.x == 1014 : i.op == 16 || i.op == 17 || i.op == 18 || i.op == 19;
            for (int q = 0; q < 64; q++) if (source[q].b >= 0 && (writes || other || f >> (q & 31) & 1 || (source[q].b < 32 && g >> source[q].b & 1))) source[q].b = -1;
            for (int q = 0; q < 2; q++) if (loaded[q].b >= 0) source[i.d + 32 * q] = loaded[q];
        }
        // the place in the graphics fifo goes back to memory before r2 is needed for something else, and before any jump
        const bool ends = k + 1 >= N || ins[k + 1].leader || ins[k + 1].at != ins[k].at + 4;
        auto commit = [&](bool front) { vector<Op> c; if (fifo_at) c.push_back({Df(14, 2, 2, fifo_at), 0, 0}); c.push_back({Df(36, 2, 13, ctx::FIFO), 0, 0}); buf.insert(front ? buf.begin() : buf.end(), c.begin(), c.end()); r2fifo = false; };
        if (r2fifo && !fifo_now) { bool must = false; for (auto& o : buf) must |= o.kind || (o.w >> 26) == 19 || names_r2(o.w); if (must) commit(true); }
        if (r2fifo && (ends || counting || fifo_at > 30000)) commit(false);
        fifo_now = false;
        // second halves: those nobody needs any more are forgotten; before a jump's target the others go to memory
        { const u32 h = u32(fout[k] >> 32); for (int r = 0; r < 32; r++) if (half[r] >= 0) { if (!(h >> r & 1)) { half[r] = -1; dirty &= ~(1u << r); } else if (ends) { if (dirty >> r & 1) { buf.push_back({stfd(half[r], ctx::PS1 + 8 * r), 0, 0}); count["second half to memory"]++; } half[r] = -1; dirty &= ~(1u << r); } } }
        if (counting) {
            auto made = std::move(buf); buf.clear();
            const size_t line = (ins[k].at - 0x80004000u) >> 6;
            if (tracing && line < ran.size() && ran[line]) {
                const int keep = ctx::BASE + 0x640, next = ctx::BASE + 0x650; auto o = [&](u32 w) { buf.push_back({w, 0, 0}); };
                auto put = [&](u32 one, u32 two) { o(Df(62, 3, 13, keep)); o(one); if (two) o(two); o(Df(32, 2, 13, next)); o(Df(25, 2, 2, int(game::RECORD >> 16))); o(Df(36, 3, 2, 0)); o(Df(14, 2, 2, 4)); o(21u << 26 | 2u << 21 | 3u << 16 | 8u << 11 | 29u << 6 | 29u << 1); o(31u << 26 | 2u << 21 | 3u << 16 | 2u << 11 | 40u << 1); o(21u << 26 | 2u << 21 | 2u << 16 | 9u << 6 | 29u << 1); o(Df(36, 2, 13, next)); o(Df(58, 3, 13, keep)); };
                if (ins[k].at == game::PICTURE_BEGINS) { o(Df(14, 2, 0, 0)); o(Df(36, 2, 13, next)); }
                if (ins[k].leader) { const u32 a = ins[k].at & 0x7FFFFFFFu; put(Df(15, 3, 0, int(a >> 16)), Df(24, 3, 3, int(a & 0xFFFF))); }
                const bool pairs = i.op == 56 || i.op == 57 || i.op == 60 || i.op == 61, two = i.op == 31 && touches(i.x);
                if ((pairs || (i.op >= 32 && i.op < 56) || two) && i.a != 1 && i.a != 2 && i.a != 13 && (i.a || two)) {
                    const int d = pairs ? int(ins[k].w << 20) >> 20 : i.imm;
                    if (!two) put(Df(14, 3, i.a, d), 0); else if (i.a) put(31u << 26 | 3u << 21 | i.a << 16 | i.b << 11 | 266u << 1, 0); else put(31u << 26 | i.b << 21 | 3u << 16 | i.b << 11 | 444u << 1, 0);
                }
            }
            if (ins[k].leader && !tracing) {
                int n = 1; while (k + n < N && !ins[k + n].leader && n < 4000) n++;
                add(0, n);
                // and where: one number for every 64 bytes of the game's code (ps3/src/runtime.cpp writes them to a file)
                {
                    const u32 to = game::RECORD + 0x810000u + ((ins[k].at - 0x80004000u) >> 6) * 4; const int lo = int16_t(to), hi = int((to - u32(lo)) >> 16), keep = ctx::BASE + 0x640;
                    buf.push_back({Df(62, 3, 13, keep), 0, 0}); buf.push_back({Df(14, 3, 0, 0), 0, 0}); buf.push_back({Df(25, 3, 3, hi), 0, 0});
                    buf.push_back({Df(32, 2, 3, lo), 0, 0}); buf.push_back({Df(14, 2, 2, n), 0, 0}); buf.push_back({Df(36, 2, 3, lo), 0, 0}); buf.push_back({Df(58, 3, 13, keep), 0, 0});
                }
            }
            for (int q = 1; !tracing && q < int(sizeof kinds / sizeof *kinds); q++) { auto a = count.find(kinds[q]); auto b = before.find(kinds[q]); int n = (a == count.end() ? 0 : a->second) - (b == before.end() ? 0 : b->second); if (n > 0) add(q, n); }
            // behind the jump into ours, which comes back to right behind itself (game_image.h: WAIT_SKIP)
            if (tracing) {      // what is asked for ahead of time is written down as well, with the two highest bits turned round
                std::vector<Op> with; auto o = [&](u32 w) { with.push_back({w, 0, 0}); }; const int keep = ctx::BASE + 0x640, next = ctx::BASE + 0x650, keep2 = ctx::BASE + 0x658;
                for (auto& m : made) { if (m.kind || m.w != (31u << 26 | 2u << 11 | 278u << 1)) { with.push_back(m); continue; }
                    o(Df(62, 2, 13, keep2)); o(Df(62, 3, 13, keep)); o(Df(27, 2, 3, int(0xC000))); o(Df(32, 2, 13, next)); o(Df(25, 2, 2, int(game::RECORD >> 16))); o(Df(36, 3, 2, 0)); o(Df(14, 2, 2, 4)); o(21u << 26 | 2u << 21 | 3u << 16 | 8u << 11 | 29u << 6 | 29u << 1); o(31u << 26 | 2u << 21 | 3u << 16 | 2u << 11 | 40u << 1); o(21u << 26 | 2u << 21 | 2u << 16 | 9u << 6 | 29u << 1); o(Df(36, 2, 13, next)); o(Df(58, 3, 13, keep)); o(Df(58, 2, 13, keep2)); }
                made = std::move(with);
            }
            const size_t jump = (waits.count(ins[k].at) || (hle.count(ins[k].at) && !fast.count(ins[k].at))) && made.size() >= 4 ? 4 : 0;
            buf.insert(buf.begin(), made.begin(), made.begin() + jump); buf.insert(buf.end(), made.begin() + jump, made.end());
        }
        if ((i.op == 16 || i.op == 18 || (i.op == 19 && (i.x == 16 || i.x == 528))) && ins[k].w & 1) { s.clean &= KEEP; s.strict &= KEEP; s.known &= KEEP; s.near &= KEEP; if (target[k] >= 0) s.gknown &= ~sets[target[k]]; }
        ins[k].first = u32(ops.size()); ins[k].n = uint16_t(buf.size()); ops.insert(ops.end(), buf.begin(), buf.end());
    }
    // ---- the place in the graphics fifo stays in r2 across the jumps inside a function: a load right behind the store of the
    // same is 40 cycles of waiting for a PS3. Behind a call, a trap or an entrance from elsewhere nothing is known of r2.
    if (!counting && !getenv("LIFT_FIFO_AS_IS")) {
        constexpr u32 LOAD = 32u << 26 | 2u << 21 | 13u << 16, STORE = 36u << 26 | 2u << 21 | 13u << 16; const u32 slot = u32(ctx::FIFO) & 0xFFFF;
        std::vector<std::vector<Op>> of(N); for (int k = 0; k < N; k++) of[k].assign(ops.begin() + ins[k].first, ops.begin() + ins[k].first + ins[k].n);
        // what an instruction does to "r2 holds what the memory holds": 1 it does from here on, 0 no longer, -1 as before
        auto does = [&](const Op& o) { const D q(o.w); const u32 h = o.w >> 26;
            if (!o.kind && (o.w == (LOAD | slot) || o.w == (STORE | slot))) return 1;
            if (o.kind) return o.kind >= 3 || o.w & 1 ? 0 : -1;
            if (h == 16 || h == 18 || h == 3 || h == 2 || h == 17 || (h == 31 && (q.x == 4 || q.x == 68))) return 0;
            if (h == 19) return (q.x == 16 || q.x == 528) && o.w & 1 ? 0 : -1;
            if (h == 59 || h == 63 || h == 4) return -1;
            if (h >= 48 && h < 56) return q.a == 2 && h & 1 ? 0 : -1;   // the odd ones move their address on
            if ((h == 36 || h == 38 || h == 44 || (h == 62 && !(o.w & 3))) && q.d != 13) return q.a == 13 && u32(o.w & 0xFFFF) == slot ? 0 : -1;
            return names_r2(o.w) ? 0 : -1; };
        auto falls = [&](int k) { const D q(ins[k].w); if (k + 1 >= N || ins[k + 1].at != ins[k].at + 4) return false; if (q.op == 18) return bool(ins[k].w & 1); if ((q.op == 19 && (q.x == 16 || q.x == 528)) || q.op == 16) return (ins[k].w >> 21 & 20) != 20 || ins[k].w & 1; return true; };
        auto jumps = [&](int k) { const u32 h = ins[k].w >> 26; return (h == 16 || h == 18) && !(ins[k].w & 1) ? target[k] : -1; };
        auto closed = [&](int k) { return entry[k] || begins(k) || (ins[k].leader && !seen[k]) || hle.count(ins[k].at) || soft.count(ins[k].at) || waits.count(ins[k].at) || OWN.count(ins[k].at); };
        std::multimap<int, int> into; for (int k = 0; k < N; k++) if (jumps(k) >= 0) into.insert({jumps(k), k});
        auto before = [&](int k) { std::vector<int> v; if (k && falls(k - 1)) v.push_back(k - 1); for (auto e = into.lower_bound(k); e != into.end() && e->first == k; ++e) v.push_back(e->second); return v; };
        std::vector<char> in, out; int gone = 0, ahead = 0;
        auto flow = [&] { in.assign(N, 1); out.assign(N, 1); for (bool more = true; more;) { more = false; for (int k = 0; k < N; k++) {
                char v = 1; if (closed(k)) v = 0; else if (!ins[k].leader) v = k && falls(k - 1) ? out[k - 1] : 0; else { const auto from = before(k); v = !from.empty(); for (int p : from) v &= out[p]; }
                in[k] = v; for (auto& o : of[k]) { const int d = does(o); if (d >= 0) v = char(d); } if (v != out[k]) { out[k] = v; more = true; } } } };
        flow();
        for (int turn = 0; turn < 3; turn++) { int put = 0;
            for (int k = 0; k < N; k++) if (ins[k].leader && !closed(k) && !in[k]) {
                bool wants = false; for (int j = k; j < N && (j == k || (!ins[j].leader && falls(j - 1))); j++) { bool stop = false; for (auto& o : of[j]) if (does(o) >= 0 || o.kind) { wants = !o.kind && o.w == (LOAD | slot); stop = true; break; } if (stop) break; }
                if (!wants) continue;
                const auto from = before(k); bool round = false, can = true; std::vector<int> lack;
                for (int p : from) if (out[p]) round |= p >= k; else { lack.push_back(p); if (jumps(p) == p || p >= k) can = false; for (auto& o : of[p]) can &= does(o) < 0; }
                if (!round || !can) continue;
                for (int p : lack) { size_t q = 0; while (q < of[p].size() && !of[p][q].kind && (of[p][q].w >> 26) != 19) q++; of[p].insert(of[p].begin() + q, Op{LOAD | slot, 0, 0}); put++; }
            }
            ahead += put; if (!put) break; flow(); }
        for (int k = 0; k < N; k++) { char v = in[k]; std::vector<Op> keep; for (auto& o : of[k]) { if (v && !o.kind && o.w == (LOAD | slot)) { gone++; continue; } keep.push_back(o); const int d = does(o); if (d >= 0) v = char(d); } of[k] = std::move(keep); }
        ops.clear(); for (int k = 0; k < N; k++) { ins[k].first = u32(ops.size()); ins[k].n = uint16_t(of[k].size()); ops.insert(ops.end(), of[k].begin(), of[k].end()); }
        count["fifo place still known"] = gone; count["fifo place loaded before a loop"] = ahead;
    }
    // ---- the order a PS3 likes (order.cpp), between two jumps. An instruction with a jump inside what became of it (into
    // ours, or a function written by hand) stays as it is.
    by.resize(ops.size()); for (int k = 0; k < N; k++) for (int q = 0; q < ins[k].n; q++) by[ins[k].first + q] = k;
    if (!counting && !getenv("LIFT_ASIS")) {
        std::vector<Op*> row; std::vector<size_t> spot; size_t moved = 0, rows = 0;
        auto end = [&] { std::vector<int> to; if (reorder(row, to)) { std::vector<Op> o; std::vector<int> b; for (int q : to) { o.push_back(*row[q]); b.push_back(by[spot[q]]); } for (size_t q = 0; q < row.size(); q++) { moved += size_t(to[q]) != q; ops[spot[q]] = o[q]; by[spot[q]] = b[q]; } rows++; } row.clear(); spot.clear(); };
        for (int k = 0; k < N; k++) {
            if (ins[k].leader || ins[k].at != ins[k - 1].at + 4) end();
            bool jumps = false; for (int q = 0; q < ins[k].n; q++) { const Op& o = ops[ins[k].first + q]; const u32 h = o.w >> 26; jumps |= o.kind || h == 16 || h == 18 || h == 19; }
            for (int q = 0; q < ins[k].n; q++) { Op& o = ops[ins[k].first + q]; if (jumps || Ppu::of(o.w).fixed) { end(); continue; } row.push_back(&o); spot.push_back(ins[k].first + q); if (row.size() == 160) end(); }
        }
        end(); count["rows in another order"] = int(rows); count["instructions in another place"] = int(moved);
    }
    whole.assign(N, 1); { int most = -1; for (int k = 0; k < N; k++) { for (int q = 0; q < ins[k].n; q++) most = std::max(most, by[ins[k].first + q]); whole[k] = most <= k; } }
    // ---- places. A piece begins where something jumps to, or where it can. The pieces that ran in recorded play stand in a row,
    // in the game's order, and the others behind all of them: a PS3 fetches 128 bytes at a time and keeps 32 KB, and half of
    // what the game's functions consist of hardly ever runs. Where a piece went on into one that is elsewhere now, a jump
    // follows it; a jump over such a piece is turned around, so that what usually happens needs none.
    struct Piece { int from, to; bool hot; int link; bool turned; }; vector<Piece> pieces;
    for (int k = 0; k < N; k++) { if (!k || ins[k].leader || ins[k].at != ins[k - 1].at + 4) pieces.push_back({k, k, often.count(ins[k].at) != 0, -1, false}); pieces.back().to = k + 1; }
    vector<int> row; for (int hot = 1; hot >= 0; hot--) for (int p = 0; p < int(pieces.size()); p++) if (pieces[p].hot == bool(hot)) row.push_back(p);
    for (size_t r = 0; r < row.size(); r++) {
        const int p = row[r]; Piece& P = pieces[p]; const Ins& last = ins[P.to - 1]; if (P.to >= N || ins[P.to].at != last.at + 4 || (r + 1 < row.size() && row[r + 1] == p + 1)) continue;
        Op* o = last.n ? &ops[last.first + last.n - 1] : nullptr; if (o && ((o->kind == 1 && !(o->w & 1)) || o->w == 0x4E800020 || o->w == 0x4E800420)) continue;
        const u32 BO = o ? o->w >> 21 & 31 : 0; const bool turns = (BO & 0x14) == 4 || (BO & 0x14) == 0x10;      // on a condition alone, or on the counter alone
        if (o && o->kind == 2 && !(o->w & 1) && turns && r + 1 < row.size() && at(o->to) == pieces[row[r + 1]].from) {
            o->w ^= (BO & 0x14) == 4 ? 8u << 21 : 2u << 21; const bool said = (BO & 0x14) == 4 ? BO & 2 : BO & 8; if (said) o->w ^= 1u << 21; o->to = ins[P.to].at; P.turned = true; count["jump turned around"]++;
        } else { P.link = P.to; count["jump to the piece that followed"]++; }
    }
    // a conditional branch reaches 32 KB. Among the pieces in the row those that do not get there jump to a jump, which stand
    // between them now and then; among the others the branch itself becomes two
    vector<char> far(ops.size(), 0); vector<u32> stubAt(ops.size(), 0); vector<vector<int>> pool(row.size());       // behind which piece of the row there are jumps, and to where
    for (bool more = true; more;) {
        more = false; u32 h = 0, since = 0; vector<int> waiting; for (auto& v : pool) v.clear();
        for (size_t r = 0; r < row.size(); r++) {
            const Piece& P = pieces[row[r]]; const u32 begin = h; for (int k = P.from; k < P.to; k++) { Ins& n = ins[k]; n.host = h; h += 4 * (n.n + (n.wide ? 2 : 0)); if (P.hot) for (int q = 0; q < n.n; q++) if (far[n.first + q]) waiting.push_back(int(n.first) + q); }
            if (P.link >= 0) h += 4;
            since += h - begin; const bool goesOn = P.turned || (P.link < 0 && r + 1 < row.size() && row[r + 1] == row[r] + 1), lastHot = P.hot && (r + 1 == row.size() || !pieces[row[r + 1]].hot);
            if (!waiting.empty() && ((since > 12000 && !goesOn) || lastHot)) {
                std::map<int, u32> to; for (int q : waiting) { const int t = at(ops[q].to); auto e = to.find(t); if (e == to.end()) { e = to.emplace(t, h).first; pool[r].push_back(t); h += 4; } stubAt[q] = e->second; }
                waiting.clear(); since = 0;
            }
        }
        for (auto& P : pieces) for (int k = P.from; k < P.to; k++) { Ins& n = ins[k]; if (!n.wide) for (int q = 0; q < n.n; q++) { Op& o = ops[n.first + q]; if (o.kind != 2) continue; const int here = int(n.host + 4 * q);
            if (P.hot && far[n.first + q]) { if (int(stubAt[n.first + q]) - here > 32764) { far[n.first + q] = 0; n.wide = more = true; } continue; }
            const int d = int(ins[at(o.to)].host) - here; if (d > 32764 || d < -32768) { more = true; if (P.hot && !n.wide) far[n.first + q] = 1; else n.wide = true; } } }
    }
    auto put = [&](u32 w, int k) { out.push_back(w); from.push_back(k); };
    for (size_t r = 0; r < row.size(); r++) { const Piece& P = pieces[row[r]];
        for (int k = P.from; k < P.to; k++) { const Ins& n = ins[k]; if (n.host != out.size() * 4) bad("a place is not where it was thought");
            for (int q = 0; q < n.n; q++) {
                const Op& o = ops[n.first + q]; const u32 here = u32(out.size()) * 4; const int of = by[n.first + q];
                if (!o.kind) put(o.w, of);
                else if (o.kind >= 3) { const u32 a = CODE_AT + ins[at(o.to)].host; put(o.w | (o.kind == 3 ? a >> 16 : a & 0xFFFF), of); }
                else if (o.kind == 1) put(o.w | (ins[at(o.to)].host - here & 0x03FFFFFCu), of);
                else if (!n.wide) { put(o.w | ((far[n.first + q] ? stubAt[n.first + q] : ins[at(o.to)].host) - here & 0xFFFCu), of); if (far[n.first + q]) count["branch by way of a jump"]++; }
                else { put((o.w & ~1u) | 8, of); put(0x48000008, of); put(0x48000000u | (o.w & 1) | (ins[at(o.to)].host - (here + 8) & 0x03FFFFFCu), of); count["far branch"]++; }
            } }
        if (P.link >= 0) put(0x48000000u | (ins[P.link].host - u32(out.size()) * 4 & 0x03FFFFFCu), P.to - 1);
        for (int t : pool[r]) put(0x48000000u | (ins[t].host - u32(out.size()) * 4 & 0x03FFFFFCu), P.to - 1);
        if (P.hot && (r + 1 == row.size() || !pieces[row[r + 1]].hot)) count["bytes in the row of what runs"] = int(out.size()) * 4;
    }
}
