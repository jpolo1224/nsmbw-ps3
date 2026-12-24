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
    return true;
}

// ---- building instructions
static u32 Df(int op, int d, int a, int i) { return u32(op) << 26 | d << 21 | a << 16 | (i & 0xFFFF); }
static u32 Xf(int op, int d, int a, int b, int x, int rc = 0) { return u32(op) << 26 | d << 21 | a << 16 | b << 11 | x << 1 | rc; }
static u32 clr(int a, int s) { return u32(30) << 26 | s << 21 | a << 16 | 0 << 11 | 0 << 6 | 1 << 5; }  // clrldi a,s,32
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
struct State { u32 clean, strict; u32 known; u32 near; u32 val[32]; };  // near: may be a hardware address with something added
static bool same(const State& a, const State& b) { if (a.clean != b.clean || a.strict != b.strict || a.known != b.known || a.near != b.near) return false; for (int i = 0; i < 32; i++) if (a.known >> i & 1 && a.val[i] != b.val[i]) return false; return true; }
static const u32 KEEP = 0xFFFFC000u | 1u << 1 | 1u << 13;

// which second halves an instruction reads
static u32 ps1_reads(u32 w) {
    D i(w); u32 A = 1u << i.a, B = 1u << i.b, C = 1u << i.c;
    if (i.op == 60 || i.op == 61) return w >> 15 & 1 ? 0 : 1u << i.d;
    if (i.op != 4) return 0;
    switch (i.x & 63) { case 7: case 39: return w >> 16 & 1 ? 0 : 1u << i.d; case 6: case 38: return 0; }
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

void Lift::run() {
    using game::be32;
    index.assign(mem.size() / 4, -1);
    auto word = [&](u32 a) { return be32(&mem[a - game::MEM1]); };
    for (int c = 0; c < im.codes; c++) for (u32 a = im.code[c].from; a < im.code[c].to; a += 4) { index[(a - game::MEM1) >> 2] = int(ins.size()); ins.push_back({a, word(a), 0, 0, false, false, 0}); }
    const int N = int(ins.size()); save.assign(N, 0);
    // ---- where code can be entered
    for (u32 a = game::MEM1 + 0x4000; a + 4 <= 0x80430000u; a += 4) if (at(a) < 0) { u32 v = word(a); if (!(v & 3) && at(v) >= 0) entries.insert(v); }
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
        if (i.a == 1 && i.d >= 14 && (i.op == 60 || i.op == 56) && !save[k]) odd["pair save without its other half"].push_back(a);
    }
    // code nothing is seen to reach is taken to be reached from elsewhere
    { vector<char> reached(N, 0); for (int k = 0; k < N; k++) if (target[k] >= 0) reached[target[k]] = 1;
      vector<char> filler(N, 0);  // empty instructions between a jump and a loop: nothing runs them
      for (int k = 0; k < N; k++) { bool falls = false; if (k && ins[k - 1].at + 4 == ins[k].at) { u32 w = ins[k - 1].w; D i(w); falls = !((i.op == 18 && !(w & 1)) || (i.op == 19 && (i.x == 16 || i.x == 528 || i.x == 50) && !(w & 1) && (i.d & 20) == 20)); } if (k && filler[k - 1]) falls = false; if (!falls && !reached[k]) { if (ins[k].w == 0x60000000u && !entries.count(ins[k].at)) filler[k] = 1; else if (!(k && filler[k - 1])) entries.insert(ins[k].at); } } }
    // addresses of code put together in registers: lis + addi
    for (int k = 1; k < N; k++) { D i(ins[k].w); if (i.op != 14 || !i.a) continue; for (int j = k - 1; j >= 0 && j > k - 24; j--) { D p(ins[j].w); if (p.op == 15 && p.d == i.a) { if (!p.a) { u32 v = (u32(p.imm) << 16) + i.imm; if (!(v & 3) && at(v) >= 0) entries.insert(v); } break; } } }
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
        for (int q = k + 1; q < N && !begins(q); q++) if (entry[q]) t.push_back(q);
        for (int q = k; q >= 0; q--) { if (entry[q]) t.push_back(q); if (begins(q)) break; } }
    // code from which no instruction with a float can be reached, up to the return
    vector<char> floats_near(N, 0);
    for (bool more = true; more;) {
        more = false;
        for (int k = N - 1; k >= 0; k--) if (!floats_near[k]) {
            const u32 w = ins[k].w; D i(w); const bool link = w & 1, reg = i.op == 19 && (i.x == 16 || i.x == 528), jump = i.op == 18 || i.op == 16 || reg, always = i.op == 18 || ((i.op == 16 || reg) && (i.d & 20) == 20);
            bool f = f_reads(w) || f_writes(w) || hle.count(ins[k].at) || i.op == 17 || (i.op == 19 && i.x == 50) || (reg && (link || i.x == 528)) || (jump && !reg && (target[k] < 0 || floats_near[target[k]]));
            if (!(jump && always && !link)) f |= k + 1 >= N || ins[k + 1].at != ins[k].at + 4 || floats_near[k + 1];
            if (f) floats_near[k] = 1, more = true;
        }
    }
    auto needed = [&](bool sure, u64 back) {  // sure: whatever is not known counts as needed. back: what is read after a call
        fill(fin.begin(), fin.end(), 0); const u64 dark = sure ? ALL : 0;
        for (bool more = true; more;) {
            more = false;
            for (int k = N - 1; k >= 0; k--) {
                const u32 w = ins[k].w; D i(w); const bool link = w & 1, reg = i.op == 19 && (i.x == 16 || i.x == 528), jump = i.op == 18 || i.op == 16 || reg, always = i.op == 18 || ((i.op == 16 || reg) && (i.d & 20) == 20);
                const u64 next = k + 1 < N && ins[k + 1].at == ins[k].at + 4 ? fin[k + 1] : dark; u64 o;
                if (jump && link) { o = (reg ? (sure ? ARGS : 0) : target[k] >= 0 ? fin[target[k]] & (quiet[target[k]] == 1 ? ALL : ~KEPT) : dark) | (next & (KEPT | back));  // that a function saves what it has to keep does not mean that we need it
                    if (!always || (target[k] >= 0 && (quiet[target[k]] == 1 || !floats_near[target[k]]))) o |= next; else if (!sure && (next & ~KEPT & ~back)) { back |= next & ~KEPT; more = true; } }
                else if (jump) {
                    if (!reg) o = target[k] >= 0 ? fin[target[k]] : dark;
                    else if (i.x == 16) o = (sure ? quiet[k] == 2 ? ALL : LEFT : 0) | back;
                    else { o = sure ? ARGS | LEFT : 0; for (int t : table[k]) o |= fin[t]; }
                    if (!always) o |= next; }
                else o = i.op == 19 && i.x == 50 ? dark : next;
                fout[k] = o;
                u64 r = save[k] ? (i.op >= 60 ? u64(1u << i.d) << 32 : 0) : (!sure && maybe[k] ? 0 : f_reads(w)) | u64(ps1_reads(w) & ~(!sure && i.op == 4 && (i.x & 31) == 10 && i.c == i.d ? 1u << i.d : 0)) << 32, x = save[k] ? (i.op < 60 ? u64(1u << i.d) << 32 : 0) : f_writes(w) | u64(ps1_writes(w)) << 32;
                u64 v = (o & ~x) | r; if (sure && hle.count(ins[k].at)) v = ARGS | LEFT;
                if (v != fin[k]) { fin[k] = v; more = true; }
            }
        }
        return back;
    };
    const u64 back = needed(false, 2); needed(true, back); after_call = u32(back); after_call2 = u32(back >> 32);
    flive.resize(N); for (int k = 0; k < N; k++) flive[k] = u32(fout[k]);

    // ---- second halves held in floats that nobody needs at the time, instead of in memory: a PS3 waits long for
    // something that was only just written. Only within a run of instructions without a jump.
    const bool counting = getenv("LIFT_COUNT") != nullptr;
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
    vector<Op> buf; int cur = 0; bool emit = false, grew = false;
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
        auto uses2 = [&](unsigned r) { if (r == 2) { E(Df(14, 2, 13, SDA2_OFF)); } };
        // where a store or load of the form d(rA) goes: returns the base register and changes the offset
        auto base = [&](unsigned a, int& d) -> int {
            if (a == 13) return 13;
            if (a == 2) { d += SDA2_OFF; if (d > 32767 - 8) { E(Df(15, 2, 13, 1)); d -= 65536; return 2; } return 13; }
            if (a == 0) { bad("absolute address"); return 0; }
            if (a != 1) need(a);
            return a;
        };
        auto single = [&](int d) { if (emit) { if (wants) becomes(d, d); else forget(d); } (void)live; };
        // floats go to the graphics fifo as whole numbers: it is packed, and a PS3 stops at a float that is not at a multiple of 4
        auto place = [&] { if (!emit) return; fifo_now = true; if (!r2fifo) { E(Df(32, 2, 13, ctx::FIFO)); r2fifo = true; fifo_at = 0; } };
        auto floats = [&](int n) { if (!emit) return; E(st(31, ctx::SPILL + 8)); place(); for (int q = 0; q < n; q++) { E(Df(32, 31, 13, ctx::SPILL + 4 * q)); E(Df(36, 31, 2, fifo_at + 4 * q)); }
            E(ld(31, ctx::SPILL + 8)); fifo_at += 4 * n; note("graphics fifo floats"); };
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
        auto lt = [&](int r, int x, int rc) { (void)x; if (rc) E(extsw(2, r, 1)); };

        if (emit) { auto h = hle.find(pc); if (h != hle.end()) { E(Df(32, 2, 13, ctx::HLE)); E(mts(2, 9)); E(Df(14, 2, 0, h->second)); E(0x4E800420); note("our function"); } }

        if (pc == game::REAL_MODE) { if (w != 0x5463003Eu && w != 0x546300BEu) bad("the switch of the processor's mode is elsewhere"); E(0x4E800020); note("address translation left alone"); }

        switch (i.op) {
        case 3: E(w); break;  // twi
        case 7: E(w); set(i.d, false); break;
        case 8: E(extsw(2, i.a)); E(Df(8, i.d, 2, i.imm)); set(i.d, false); note("carry"); break;
        case 12: case 13: E(extsw(2, i.a)); E(Df(12, i.d, 2, i.imm)); set(i.d, false); if (i.op == 13) E(extsw(2, i.d, 1)); note("carry"); break;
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
            else if (i.a == 13) { E(w); setv(i.d, game::SDA + i.imm, true); }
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
            else if (i.x == 528) { E(mfs(2, 9)); E(Df(32, 2, 2, 0)); E(mts(2, 9)); E(w); note("jump looked up"); }
            else if (i.x == 50) trap("rfi");
            else E(w);
            break;
        case 20: if (i.rc) { E(w & ~1u); E(extsw(2, i.a, 1)); } else E(w); set(i.a, false); break;
        case 21: case 23: { unsigned mb = i.c, me = w >> 1 & 31; uses2(i.d); if (i.d == 2) bad("r2 rotated");
            if (i.rc && !(mb <= me && mb > 0)) { E(w & ~1u); set(i.a, mb <= me, mb <= me); E(extsw(2, i.a, 1)); } else { E(w); set(i.a, mb <= me, mb <= me); } break; }
        case 24: case 25: case 26: case 27: { bool c = isclean(i.d), kn = s.known >> i.d & 1; u32 im16 = w & 0xFFFF, v = s.val[i.d];
            if (i.a == 2 || i.a == 13) { note("base register kept"); break; }
            if (w == 0x60000000u) { E(w); break; }
            if (i.d == 2) bad("r2 in a calculation");
            E(w); v = i.op == 24 ? v | im16 : i.op == 25 ? v | im16 << 16 : i.op == 26 ? v ^ im16 : v ^ im16 << 16; if (kn) setv(i.a, v, c); else set(i.a, c); break; }
        case 28: E(w); set(i.a, true, true); break;
        case 29: E(w); set(i.a, true, true); if (w & 0x8000) E(extsw(2, i.a, 1)); break;
        case 32: case 33: case 34: case 35: case 40: case 41: case 42: case 43: case 48: case 49: case 50: case 51: {
            if (hw(i.a, i.imm)) { hwtrap(i.a); if (i.op & 1) { set(i.a, true, true); sum_to = i.a; } if (i.op < 48) set(i.d, true, true); break; }
            bool up = i.op & 1, fl = i.op >= 48; int d = i.imm; bool skip = !fl && (i.d == 2 || i.d == 13); if (skip) { note("base register kept"); break; }
            const bool lha = i.op == 42 || i.op == 43;
            int b = base(i.a, d); E(Df(lha ? i.op - 2 : i.op, i.d, b, d)); if (lha) E(Xf(31, i.d, i.d, 0, 922)); if (up) { bool c = isclean(i.a); u32 kn = s.known >> i.a & 1, v = s.val[i.a] + d; set(i.a, c); if (kn) { s.known |= 1u << i.a; s.val[i.a] = v; } }
            if (!fl) { bool h = i.op == 32 && holds(fixed(i.a, i.imm)); set(i.d, true, i.op < 42); if (h) s.near |= 1u << i.d; } else if (i.op < 50) single(i.d); break; }
        case 36: case 37: case 38: case 39: case 44: case 45: case 52: case 53: case 54: case 55: {
            int d = i.imm; bool up = i.op & 1;
            if (fifo(i.a, d) && i.op == 54) bad("double to the fifo");
            if (fifo(i.a, d) && i.op == 52) { E(Df(52, i.d, 13, ctx::SPILL)); floats(1); break; }
            if (fifo(i.a, d)) { int n = i.op == 38 ? 1 : i.op == 44 ? 2 : 4; if (up) bad("fifo store with update"); if (i.d == 2 && i.op < 48) bad("r2 stored"); if (emit) { place(); E(Df(i.op, i.d, 2, fifo_at)); fifo_at += n; } note("graphics fifo"); break; }
            if (hw(i.a, d)) { hwtrap(i.a); if (up) { set(i.a, true, true); sum_to = i.a; } break; }
            if (i.op == 36 && close(i.d)) if (u32 e = fixed(i.a, d)) grew |= keeps.insert(e).second;
            if (i.op < 48 && i.d == 2) { if (i.a == 2 || up) bad("r2 stored"); int b = base(i.a, d); uses2(2); E(Df(i.op, 2, b, d)); break; }
            int b = base(i.a, d); E(Df(i.op, i.d, b, d)); if (up) { bool c = isclean(i.a); u32 kn = s.known >> i.a & 1, v = s.val[i.a] + d; set(i.a, c); if (kn) { s.known |= 1u << i.a; s.val[i.a] = v; } } break; }
        case 46: { int d = i.imm, b = base(i.a, d); E(Df(46, i.d, b, d)); for (int r = i.d; r < 32; r++) set(r, true, true); break; }
        case 47: { int d = i.imm, b = base(i.a, d); if (i.d <= 2) uses2(2); E(Df(47, i.d, b, d)); break; }
        case 56: case 57: case 60: case 61: {
            int d = int(w << 20) >> 20, g = w >> 12 & 7, one = w >> 15 & 1; bool up = i.op & 1, ldq = i.op < 60;
            if (save[k]) { if (ldq) { if (emit) forget(i.d); } else if (emit) putback(i.d); E(ldq ? Df(58, 2, 1, d) : ld(2, ctx::PS1 + 8 * i.d)); E(ldq ? st(2, ctx::PS1 + 8 * i.d) : Df(62, 2, 1, d)); note("whole float kept"); break; }
            const int form = packed_form[g], scale = packed_scale[g];
            if (g && form >= 0 && !(scale && !ldq) && !hw(i.a, d) && !fifo(i.a, d) && !(i.a == 2 && d + SDA2_OFF > 32767 - 8) && (!emit || room(4))) {
                int b = base(i.a, d); const int step = form & 1 ? 2 : 1;
                if (ldq) {
                    auto one_of = [&](int n, int to, int slot) { E(Df(form & 1 ? 40 : 34, 2, b, d + n * step)); if (form >= 6) E(Xf(31, 2, 2, 0, form == 6 ? 954 : 922)); E(st(2, slot)); (void)to; };
                    if (emit) {
                        int t = -1; if (wants) t = take();
                        one_of(0, i.d, ctx::SPILL); if (wants && !one) one_of(1, t, ctx::SPILL + 8);
                        E(lfd(i.d, ctx::SPILL)); if (wants) E(one ? Df(48, t, 13, ctx::ONE) : lfd(t, ctx::SPILL + 8));
                        E(Xf(63, i.d, 0, i.d, 846)); if (wants) { if (!one) E(Xf(63, t, 0, t, 846)); becomes(i.d, t); }
                        if (scale) { int q = take(); E(Df(48, q, 13, ctx::SCALE + (scale == 8 ? 8 : 0))); E(Af(59, i.d, i.d, 0, q, 25)); if (wants && !one) E(Af(59, t, t, 0, q, 25)); }
                    }
                } else if (emit) {
                    const int L = ctx::LIMIT + 8 * (form - 4), a = take(), z = take();
                    for (int n = 0; n < (one ? 1 : 2); n++) {
                        const int from = n ? H(i.d) : int(i.d);
                        E(Df(48, z, 13, L)); E(Af(63, a, z, from, 0, 20)); E(Af(63, a, a, z, from, 23));           // the smaller (what is no number: the limit)
                        E(Df(48, z, 13, L + 4)); { int q = take(); E(Af(63, q, a, z, 0, 20)); E(Af(63, a, q, z, a, 23)); busy &= ~(1u << q); }
                        E(Xf(63, a, 0, a, 15)); E(stfd(a, ctx::SPILL + 8 * n));
                    }
                    for (int n = 0; n < (one ? 1 : 2); n++) { E(Df(32, 2, 13, ctx::SPILL + 8 * n + 4)); E(Df(form & 1 ? 44 : 38, 2, b, d + n * step)); }
                }
                if (up) { E(Df(14, i.a, i.a, d)); s.known &= ~(1u << i.a); }
                note(ldq ? "packed load made" : "packed store made"); break;
            }
            if (g) { if (!ldq && fifo(i.a, d)) bad("packed store to the fifo"); if (hw(i.a, d)) bad("pair to the hardware"); if (i.a != 1 && i.a != 2 && i.a != 13) need(i.a); trap(ldq ? "packed load" : "packed store"); if (up) set(i.a, true); break; }
            if (!ldq && fifo(i.a, d)) {
                E(Df(52, i.d, 13, ctx::SPILL)); if (!one) { if (room(2)) E(Df(52, H(i.d), 13, ctx::SPILL + 4)); else { if (emit) { putback(i.d); half[i.d] = -1; } E(stfd(i.d, ctx::SPILL + 16)); E(lfd(i.d, ctx::PS1 + 8 * i.d)); E(Df(52, i.d, 13, ctx::SPILL + 4)); E(lfd(i.d, ctx::SPILL + 16)); } }
                floats(one ? 1 : 2); break; }
            if (hw(i.a, d)) bad("pair to the hardware"); int b = base(i.a, d);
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
            unsigned x6 = i.x & 63; if (x6 == 6 && !(w >> 7 & 7) && i.a != 2 && i.b != 2 && !(i.a && close(i.a)) && !close(i.b) && (!emit || room(3))) {  // two floats at the sum of two registers
                if (i.a) { E(Xf(31, 2, i.a, i.b, 266)); E(clr(2, 2)); } else E(clr(2, i.b)); const bool one = w >> 10 & 1;
                if (emit) { forget(i.d); leave(i.d); if (wants) { int t = take(); E(one ? Df(48, t, 13, ctx::ONE) : Df(48, t, 2, 4)); E(Df(48, i.d, 2, 0)); becomes(i.d, t); } else E(Df(48, i.d, 2, 0)); }
                note("packed load made"); break;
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
            case 371: E(w); set(i.d, true); note("clock"); break;
            case 339: { int n = (w >> 16 & 31) | (w >> 6 & 0x3E0); if (n == 1 || n == 8 || n == 9) { E(w); set(i.d, true, true); } else { E(Df(32, i.d, 13, sprslot(n))); set(i.d, true, true); note("special register"); } break; }
            case 467: { int n = (w >> 16 & 31) | (w >> 6 & 0x3E0); if (n == 1) E(w); else if (n == 8 || n == 9) { if (!sure(i.d)) { E(clr(2, i.d)); E(mts(2, n)); } else E(w); } else { if (i.d == 2) uses2(2); E(Df(36, i.d, 13, sprslot(n))); note("special register"); } break; }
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
                    bool S = isclean(i.d), B = isclean(i.b), c = false, ext = true;
                    if (i.d == 2 && (i.x != 444 || i.b == 2)) uses2(2);
                    switch (i.x) {
                    case 28: c = S || B; break; case 60: c = S; break; case 444: c = S && B; break; case 316: c = S && B; break; case 412: case 476: case 284: case 124: c = false; break;
                    case 24: case 536: c = true; break; case 792: case 824: c = false; ext = false; break; case 26: c = true; ext = false; break; case 954: case 922: c = true; ext = false; break;
                    default: trap("unknown instruction"); return;
                    }
                    if (i.a == 2 || i.a == 13) { note("base register kept"); break; }
                    bool sr = i.x == 444 ? sure(i.d) && sure(i.b) : i.x == 28 ? sure(i.d) || sure(i.b) : i.x == 24 || i.x == 536 || i.x == 26;
                    bool kn = i.x == 444 && i.d == i.b && s.known >> i.d & 1; u32 v = s.val[i.d];
                    if (i.rc && ext) { E(w & ~1u); set(i.a, c, sr); lt(i.a, 0, 1); } else { E(w); set(i.a, c, sr); }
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
        State m = st0[k]; m.near |= s.near; m.clean &= s.clean; m.strict &= s.strict; u32 kn = m.known & s.known; for (int r = 0; r < 32; r++) if (kn >> r & 1 && m.val[r] != s.val[r]) kn &= ~(1u << r); m.known = kn;
        if (!same(m, st0[k])) { st0[k] = m; work.push_back(k); }
    };
    for (;;) {  // again when a variable turned out to hold the address of a hardware register
    while (!work.empty()) {
        int k = work.back(); work.pop_back(); State s = st0[k];
        for (;;) {
            D i(ins[k].w); u32 w = ins[k].w; step(s, k);
            bool call = (i.op == 16 || i.op == 18 || (i.op == 19 && (i.x == 16 || i.x == 528))) && w & 1;
            bool stop = (i.op == 18 && !(w & 1)) || (i.op == 19 && (i.x == 16 || i.x == 528 || i.x == 50) && !(w & 1) && (i.d & 20) == 20);
            if (call) { s.clean &= KEEP; s.strict &= KEEP; s.known &= KEEP; s.near &= KEEP; } else if (target[k] >= 0) merge(target[k], s);
            if (stop || k + 1 >= N || ins[k + 1].at != ins[k].at + 4) break;
            k++; if (ins[k].leader) { merge(k, s); break; }
        }
    }
        if (!grew) break;
        grew = false; seen.assign(N, 0);
        for (int k = 0; k < N; k++) if (entry[k]) { st0[k] = none; seen[k] = 1; work.push_back(k); }
    }
    // ---- the code
    // LIFT_COUNT=1: the code counts how often it does what a PS3 is slow at (ps3/src/gx_front.cpp puts it in the log)
    static const char* const kinds[] = {"", "graphics fifo", "graphics fifo floats", "pair calculated", "pair loaded or stored", "second half filled", "jump looked up", "whole float kept", "our function", "address cleared", "address of two registers", "carry", "estimate"};
    auto add = [&](int slot, int n) { const int o = ctx::BASE + 0x600 + 4 * slot; buf.push_back({Df(32, 2, 13, o), 0, 0}); buf.push_back({Df(14, 2, 2, n), 0, 0}); buf.push_back({Df(36, 2, 13, o), 0, 0}); };
    emit = true; State s = none;
    for (int k = 0; k < N; k++) {
        if (ins[k].leader) s = seen[k] ? st0[k] : none;
        buf.clear(); const auto before = counting ? count : std::map<std::string, int>(); step(s, k); D i(ins[k].w);
        // the place in the graphics fifo goes back to memory before r2 is needed for something else, and before any jump
        auto uses_r2 = [](u32 x) { D q(x); if (q.op == 59 || q.op == 63 || q.op == 4) return false; if (q.op >= 48 && q.op < 56) return q.a == 2; return q.d == 2 || q.a == 2 || q.b == 2 || q.op == 46 || q.op == 47; };
        const bool ends = k + 1 >= N || ins[k + 1].leader || ins[k + 1].at != ins[k].at + 4;
        auto commit = [&](bool front) { vector<Op> c; if (fifo_at) c.push_back({Df(14, 2, 2, fifo_at), 0, 0}); c.push_back({Df(36, 2, 13, ctx::FIFO), 0, 0}); buf.insert(front ? buf.begin() : buf.end(), c.begin(), c.end()); r2fifo = false; };
        if (r2fifo && !fifo_now) { bool must = false; for (auto& o : buf) must |= o.kind || (o.w >> 26) == 19 || uses_r2(o.w); if (must) commit(true); }
        if (r2fifo && (ends || counting || fifo_at > 30000)) commit(false);
        fifo_now = false;
        // second halves: those nobody needs any more are forgotten; before a jump's target the others go to memory
        { const u32 h = u32(fout[k] >> 32); for (int r = 0; r < 32; r++) if (half[r] >= 0) { if (!(h >> r & 1)) { half[r] = -1; dirty &= ~(1u << r); } else if (ends) { if (dirty >> r & 1) { buf.push_back({stfd(half[r], ctx::PS1 + 8 * r), 0, 0}); count["second half to memory"]++; } half[r] = -1; dirty &= ~(1u << r); } } }
        if (counting) {
            auto made = std::move(buf); buf.clear();
            if (ins[k].leader) { int n = 1; while (k + n < N && !ins[k + n].leader && n < 4000) n++; add(0, n); }
            for (int q = 1; q < int(sizeof kinds / sizeof *kinds); q++) { auto a = count.find(kinds[q]); auto b = before.find(kinds[q]); int n = (a == count.end() ? 0 : a->second) - (b == before.end() ? 0 : b->second); if (n > 0) add(q, n); }
            buf.insert(buf.end(), made.begin(), made.end());
        }
        if ((i.op == 16 || i.op == 18 || (i.op == 19 && (i.x == 16 || i.x == 528))) && ins[k].w & 1) { s.clean &= KEEP; s.strict &= KEEP; s.known &= KEEP; s.near &= KEEP; }
        ins[k].first = u32(ops.size()); ins[k].n = uint16_t(buf.size()); ops.insert(ops.end(), buf.begin(), buf.end());
    }
    // ---- places; a conditional branch reaches 32 KB, the ones that no longer do become two
    for (bool more = true; more;) {
        more = false; u32 h = 0; for (auto& n : ins) { n.host = h; h += 4 * (n.n + (n.wide ? 2 : 0)); }
        for (auto& n : ins) if (!n.wide) for (int q = 0; q < n.n; q++) { Op& o = ops[n.first + q]; if (o.kind == 2) { int d = int(ins[at(o.to)].host) - int(n.host + 4 * q); if (d > 32764 || d < -32768) n.wide = more = true; } }
    }
    for (auto& n : ins) for (int q = 0; q < n.n; q++) {
        Op o = ops[n.first + q]; u32 here = u32(out.size()) * 4;
        if (!o.kind) out.push_back(o.w);
        else if (o.kind == 1) out.push_back(o.w | (ins[at(o.to)].host - here & 0x03FFFFFCu));
        else if (!n.wide) out.push_back(o.w | (ins[at(o.to)].host - here & 0xFFFCu));
        else { out.push_back((o.w & ~1u) | 8); out.push_back(0x48000008); out.push_back(0x48000000u | (o.w & 1) | (ins[at(o.to)].host - (here + 8) & 0x03FFFFFCu)); count["far branch"]++; }
    }
}
