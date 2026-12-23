// lift <disc folder> <out folder> [hle.bin] [ours.txt]: the rewritten code and its tables. hle.bin: the addresses
// (32-bit, big-endian) of the functions that ours replace. ours.txt: addresses our code names (tools/our_calls.py).
#include "lift.h"
#include <cstdio>
int main(int c, char** v) {
    if (c < 3) return 1;
    Lift l; if (!l.load(v[1])) return 1;
    std::vector<uint32_t> hle;
    if (c > 3) { FILE* f = fopen(v[3], "rb"); if (!f) return 1; uint8_t b[4]; while (fread(b, 1, 4, f) == 4) { uint32_t a = game::be32(b); if (a && !l.hle.count(a)) { l.hle[a] = int(hle.size()); hle.push_back(a); } } fclose(f); }
    // reached only from outside: the beginning, and what our code calls
    l.entries.insert(game::ENTRY);
    std::set<uint32_t> ours{game::ENTRY};
    if (c > 4) { FILE* f = fopen(v[4], "r"); if (!f) return 1; unsigned a; while (fscanf(f, "%x", &a) == 1) if (!(a & 3)) { l.entries.insert(a); ours.insert(a); } fclose(f); }
    l.run();
    { size_t n = 0; for (uint32_t a : ours) n += l.at(a) >= 0; printf("%zu places our code names\n", n); }
    printf("%zu instructions, %.2f MB -> %zu, %.2f MB (x%.3f); %zu entries, %zu traps, %zu special registers\n", l.ins.size(), l.ins.size() * 4 / 1e6, l.out.size(), l.out.size() * 4 / 1e6, double(l.out.size()) / l.ins.size(), l.entries.size(), l.traps.size(), l.spr.size());
    for (auto& e : l.count) printf("%8d %s\n", e.second, e.first.c_str());
    for (auto& e : l.odd) { printf("%s:", e.first.c_str()); for (size_t i = 0; i < e.second.size() && i < 8; i++) printf(" %08X", e.second[i]); puts(""); }
    std::string o = std::string(v[2]) + "/code.bin"; FILE* f = fopen(o.c_str(), "wb"); for (uint32_t w : l.out) { uint8_t b[4]; game::put32(b, w); fwrite(b, 1, 4, f); } fclose(f);
    // tables.bin: counts, then the replaced functions, the trapped instructions, and where every place that can be jumped to went
    std::vector<uint32_t> t{uint32_t(hle.size()), uint32_t(l.traps.size()), 0};
    for (uint32_t a : hle) t.push_back(a);
    for (auto& x : l.traps) { t.push_back(x.at); t.push_back(x.w); }
    uint32_t n = 0; for (auto& i : l.ins) if (l.entries.count(i.at)) { t.push_back(i.at); t.push_back(i.host); n++; }
    t[2] = n;
    // last: the special registers' places in the shared block, by slot
    std::vector<uint32_t> slots(l.spr.size()); for (auto& e : l.spr) slots[e.second] = uint32_t(e.first);
    t.push_back(uint32_t(slots.size())); t.insert(t.end(), slots.begin(), slots.end());
    f = fopen((std::string(v[2]) + "/tables.bin").c_str(), "wb"); for (uint32_t w : t) { uint8_t b[4]; game::put32(b, w); fwrite(b, 1, 4, f); } fclose(f);
    printf("tables: %zu replaced functions, %u places\n", hle.size(), n);
}
