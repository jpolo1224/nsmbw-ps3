// lift <disc folder> <out folder> [hle.bin] [ours.txt]: the rewritten code and its tables. hle.bin: the addresses
// (32-bit, big-endian) of the functions that ours replace. ours.txt: addresses our code names (tools/our_calls.py).
#include "lift.h"
#include <cstdio>
int main(int c, char** v) {
    if (c < 3) return 1;
    Lift l; if (!l.load(v[1])) return 1;
    // reached only from outside: the beginning, and what our code calls
    l.entries.insert(game::ENTRY);
    // of what our code names, only what begins a function: the port also names addresses of another game, and asks
    // whether there is a function there before it calls them
    auto word = [&](uint32_t a) { return game::be32(&l.mem[a - game::MEM1]); };
    auto code = [&](uint32_t a) { for (int k = 0; k < l.im.codes; k++) if (a >= l.im.code[k].from && a < l.im.code[k].to) return true; return false; };
    auto begins = [&](uint32_t a) {
        if (!code(a - 4)) return true;
        uint32_t w = word(a - 4), t = a - 4; while (!w && code(t - 4)) w = word(t -= 4);
        return w == 0x4E800020 || w == 0x4C000064 || w == 0x4E800420 || (w >> 26 == 18 && !(w & 1));
    };
    // Our functions stand in for whole functions of the game. The port's shared code also names functions of Mario Kart
    // Wii, whose addresses fall anywhere in this game (or in the empty words after a function): those are left out.
    std::set<uint32_t> called, jumped;
    for (int k = 0; k < l.im.codes; k++) for (uint32_t a = l.im.code[k].from; a < l.im.code[k].to; a += 4) {
        const uint32_t w = word(a); const int op = w >> 26;
        if (op == 18) (w & 1 ? called : jumped).insert((w & 2 ? 0 : a) + (int(w << 6) >> 6 & ~3));
        if (op == 16) jumped.insert((w & 2 ? 0 : a) + (int16_t(w) & ~3));
    }
    auto whole = [&](uint32_t a) {
        if (!code(a) || !word(a) || !begins(a)) return false;
        return !jumped.count(a) || called.count(a) || !word(a - 4) || word(a) >> 16 == 0x9421;
    };
    std::vector<uint32_t> hle, notours;
    if (c > 3) { FILE* f = fopen(v[3], "rb"); if (!f) return 1; uint8_t b[4]; while (fread(b, 1, 4, f) == 4) { uint32_t a = game::be32(b); if (!a || l.hle.count(a)) continue; if (!whole(a)) { notours.push_back(a); continue; } l.hle[a] = int(hle.size()); hle.push_back(a); } fclose(f); }
    if (c > 3) { int n = 0; for (uint32_t a : game::FAST) l.fast[a] = n++; }
    printf("%zu places for functions of ours, %zu of another game left out\n", hle.size(), notours.size());
    std::set<uint32_t> ours{game::ENTRY}, inside;
    if (c > 4) { FILE* f = fopen(v[4], "r"); if (!f) return 1; unsigned a; while (fscanf(f, "%x", &a) == 1) if (!(a & 3) && code(a)) { if (begins(a)) { l.entries.insert(a); ours.insert(a); } else inside.insert(a); } fclose(f); }
    l.run();
    printf("%zu places our code names\n", ours.size());
    { FILE* f = fopen((std::string(v[2]) + "/inside.txt").c_str(), "w"); for (uint32_t a : inside) if (!l.entries.count(a)) fprintf(f, "%08X\n", a); fclose(f); }
    if (const char* to = getenv("LIFT_IMAGE")) { FILE* f = fopen(to, "wb"); if (f) { fwrite(l.mem.data(), 1, l.mem.size(), f); fclose(f); } }  // all in its place, for reading
    printf("%zu instructions, %.2f MB -> %zu, %.2f MB (x%.3f); %zu entries, %zu traps, %zu special registers\n", l.ins.size(), l.ins.size() * 4 / 1e6, l.out.size(), l.out.size() * 4 / 1e6, double(l.out.size()) / l.ins.size(), l.entries.size(), l.traps.size(), l.spr.size());
    for (auto& e : l.count) printf("%8d %s\n", e.second, e.first.c_str());
    for (auto& e : l.odd) { printf("%s:", e.first.c_str()); for (size_t i = 0; i < e.second.size() && i < 8; i++) printf(" %08X", e.second[i]); puts(""); }
    std::string o = std::string(v[2]) + "/code.bin"; FILE* f = fopen(o.c_str(), "wb"); for (uint32_t w : l.out) { uint8_t b[4]; game::put32(b, w); fwrite(b, 1, 4, f); } fclose(f);
    // tables.bin: counts, then the replaced functions, the trapped instructions, and where every place that can be jumped to went
    printf("hardware addresses kept in variables:"); for (uint32_t e : l.keeps) printf(" %08X", e); puts("");
    std::vector<uint32_t> t{uint32_t(hle.size()), uint32_t(l.traps.size()), 0};
    for (uint32_t a : hle) t.push_back(a);
    for (auto& x : l.traps) { t.push_back(x.at); t.push_back(x.w); }
    uint32_t n = 0; for (auto& i : l.ins) if (l.entries.count(i.at)) { t.push_back(i.at); t.push_back(i.host); n++; }
    t[2] = n;
    // last: the special registers' places in the shared block, by slot
    std::vector<uint32_t> slots(l.spr.size()); for (auto& e : l.spr) slots[e.second] = uint32_t(e.first);
    t.push_back(uint32_t(slots.size())); t.insert(t.end(), slots.begin(), slots.end());
    f = fopen((std::string(v[2]) + "/tables.bin").c_str(), "wb"); for (uint32_t w : t) { uint8_t b[4]; game::put32(b, w); fwrite(b, 1, 4, f); } fclose(f);
    // for tests: where each instruction of the game went
    f = fopen((std::string(v[2]) + "/map.bin").c_str(), "wb"); for (auto& i : l.ins) { uint8_t b[8]; game::put32(b, i.at); game::put32(b + 4, i.host | uint32_t(i.leader)); /* the last bit: a block begins */ fwrite(b, 1, 8, f); } fclose(f);
    f = fopen((std::string(v[2]) + "/words.bin").c_str(), "wb"); for (auto& i : l.ins) { uint8_t b[4]; game::put32(b, i.n + (i.wide ? 2 : 0)); fwrite(b, 1, 4, f); } fclose(f);  // how many it has become: pieces need not follow each other
    // and which one each of ours stands for (tools/pipe.cpp)
    f = fopen((std::string(v[2]) + "/from.bin").c_str(), "wb"); for (int k : l.from) { uint8_t b[4]; game::put32(b, uint32_t(k)); fwrite(b, 1, 4, f); } fclose(f);
    printf("tables: %zu replaced functions, %u places\n", hle.size(), n);
}
