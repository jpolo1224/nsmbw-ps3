// lift <disc folder> <out folder>
#include "lift.h"
#include <cstdio>
int main(int c, char** v) {
    if (c < 3) return 1;
    Lift l; if (!l.load(v[1])) return 1; l.run();
    printf("%zu instructions, %.2f MB -> %zu, %.2f MB (x%.3f); %zu entries, %zu traps, %zu special registers\n", l.ins.size(), l.ins.size() * 4 / 1e6, l.out.size(), l.out.size() * 4 / 1e6, double(l.out.size()) / l.ins.size(), l.entries.size(), l.traps.size(), l.spr.size());
    for (auto& e : l.count) printf("%8d %s\n", e.second, e.first.c_str());
    for (auto& e : l.odd) { printf("%s:", e.first.c_str()); for (size_t i = 0; i < e.second.size() && i < 8; i++) printf(" %08X", e.second[i]); puts(""); }
    std::string o = std::string(v[2]) + "/code.bin"; FILE* f = fopen(o.c_str(), "wb"); for (uint32_t w : l.out) { uint8_t b[4]; game::put32(b, w); fwrite(b, 1, 4, f); } fclose(f);
}
