// check_image <disc folder> <blobs of the port's translator>: our loader against theirs
#include "../../ps3/src/game_image.h"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
using namespace std; typedef vector<uint8_t> B;
static B rd(const string& p) { B b; FILE* f = fopen(p.c_str(), "rb"); if (!f) { printf("no %s\n", p.c_str()); exit(1); } fseek(f, 0, 2); b.resize(ftell(f)); rewind(f); fread(b.data(), 1, b.size(), f); fclose(f); return b; }
int main(int c, char** v) {
    string d = v[1], q = v[2]; B mem(game::IMAGE_END - game::MEM1), rel[4]; const uint8_t* p[4]; size_t n[4];
    game::Image im; im.mem = mem.data(); B dol = rd(d + "/sys/main.dol");
    for (int i = 0; i < 4; i++) { B z = rd(d + "/files/rels/" + game::modules[i].name + ".rel.LZ"); rel[i].resize(game::lz_size(z.data(), z.size())); if (!game::lz_unpack(z.data(), z.size(), rel[i].data(), rel[i].size())) { puts("unpack"); return 1; } p[i] = rel[i].data(); n[i] = rel[i].size(); }
    if (!game::load_dol(im, dol.data(), dol.size()) || !game::load_modules(im, p, n)) { printf("%s\n", im.error); return 1; }
    struct { const char* f; uint32_t at; } t[] = {{"_init", 0x80004000}, {"_text", 0x80006780}, {"_ctors", 0x802ed9e0}, {"_rodata", 0x802edce0}, {"_data", 0x802fe3a0}, {"_sdata", 0x80427680}, {"_sdata2", 0x8042b080}, {"d_profileNP", game::modules[0].base}, {"d_basesNP", game::modules[1].base}, {"d_enemiesNP", game::modules[2].base}, {"d_en_bossNP", game::modules[3].base}};
    for (auto& e : t) { B b = rd(q + "/" + e.f + ".bin"); size_t bad = 0, first = 0; for (size_t i = 0; i < b.size(); i++) if (mem[e.at - game::MEM1 + i] != b[i]) { if (!bad++) first = i; } printf("%-12s %8zu bytes, %zu differ%s", e.f, b.size(), bad, bad ? "" : "\n"); if (bad) printf(" from %zx\n", first); }
    for (int i = 0; i < im.codes; i++) printf("code %08X-%08X\n", im.code[i].from, im.code[i].to); for (int i = 0; i < im.bsses; i++) printf("bss  %08X-%08X\n", im.bss[i].from, im.bss[i].to);
}
