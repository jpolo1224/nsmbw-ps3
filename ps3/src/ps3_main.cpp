// New Super Mario Bros. Wii on the PS3: put the game in memory the way a Wii does, then enter it.
#include "nsmbw_va.h"
#include "abi_bridge.h"
#include "fiber_manager.h"
#include "game_image.h"
#include "gx_front.h"
#include "hle_stubs.h"
#include "ps3_runtime.h"
#include "hd_textures.h"
#include "import.h"
namespace nsmbw_layout_patch { void Register() noexcept; }
#include "timebase_contract.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <pthread.h>
#include <sys/process.h>
#include <sys/stat.h>

SYS_PROCESS_PARAM(1001, 0x100000)

extern "C" { uint32_t g_dvdFstReservedBase = 0, g_dvdFstReservedSize = 0; }
extern "C" void DVDInit_8015EA1C();
extern "C" FILE *ps3_log_err, *ps3_log_out;  // ps3/compat/ps3compat.c

extern "C" int ps3_picture_height(void), ps3_four_three(void), ps3_soft_picture(void);  // settings.cpp
namespace {
struct File { std::unique_ptr<uint8_t[]> data; size_t size = 0; };
File readFile(const char* name) {
    File f; char path[256]; snprintf(path, sizeof path, PS3_USRDIR "/disc/%s", name);
    FILE* in = fopen(path, "rb"); if (!in) ps3_fatal("cannot open %s", path);
    fseek(in, 0, SEEK_END); f.size = size_t(ftell(in)); fseek(in, 0, SEEK_SET);
    f.data.reset(new uint8_t[f.size]);
    if (fread(f.data.get(), 1, f.size, in) != f.size) ps3_fatal("cannot read %s", path);
    fclose(in); return f;
}
game::Image image() { game::Image im{}; im.mem = reinterpret_cast<uint8_t*>(uintptr_t(game::MEM1)); return im; }

void loadGame() {
    File dol = readFile("sys/main.dol"); game::Image im = image();
    if (!game::load_dol(im, dol.data.get(), dol.size)) ps3_fatal("%s", im.error);
    ps3_fill_places(game::MEM1, game::modules[0].base);
}
void loadModules() {
    File f[4]; const uint8_t* at[4]; size_t n[4];
    for (int i = 0; i < 4; i++) {
        char name[64]; snprintf(name, sizeof name, "files/rels/%s.rel.LZ", game::modules[i].name);
        File packed = readFile(name); uint32_t size = game::lz_size(packed.data.get(), packed.size);
        if (!size) ps3_fatal("%s is not packed as expected", name);
        f[i].data.reset(new uint8_t[size]); f[i].size = size;
        if (!game::lz_unpack(packed.data.get(), packed.size, f[i].data.get(), size)) ps3_fatal("%s is damaged", name);
        at[i] = f[i].data.get(); n[i] = size;
    }
    game::Image im = image();
    if (!game::load_modules(im, at, n)) ps3_fatal("%s", im.error);
    ps3_fill_places(game::modules[0].base, game::IMAGE_END);
}

// What a Wii leaves at the bottom of its memory for the game (the port's list, with the disc's own values).
void seedLowMemory() {
    const uint32_t mem1 = uint32_t(Memory::kMem1Size), mem2 = uint32_t(Memory::kMem2Size), end2 = 0x90000000u + mem2;
    const uint32_t ios = end2 - 0x20000u, ipc = ios - 0x20000u, arena = 0x8043FC40u;
    g_dvdFstReservedSize = 0x200000u; g_dvdFstReservedBase = ipc - g_dvdFstReservedSize;
    const uint32_t bus = uint32_t(TimeBaseContract::kBusClockHz);
    const uint32_t list[][2] = {
        {0x80000000u, 0x534D4E45u}, {0x80000004u, 0x30310002u}, {0x8000002Cu, mem2 == 0x4000000u ? 0x12u : 0x10000012u},
        {game::SDA - 20528u, 0x80000000u}, {0x80003180u, 0x534D4E45u}, {0x80003194u, 0x534D4E45u}, {0x800000F8u, bus}, {0x800000FCu, bus * 3},
        {0x80000028u, mem1}, {0x80000030u, arena}, {0x80000034u, 0x817F0000u}, {0x800000F0u, mem1}, {0x80003100u, mem1}, {0x80003104u, mem1},
        {0x80003108u, 0x80000000u + mem1}, {0x8000310Cu, arena}, {0x80003110u, 0x817F0000u}, {0x80003118u, mem2}, {0x8000311Cu, mem2},
        {0x80003120u, ios}, {0x80003124u, 0x90000000u}, {0x80003128u, g_dvdFstReservedBase}, {0x80003130u, ipc}, {0x80003134u, ios},
        {0x80003138u, 2u}, {0x80003148u, ios}, {0x8000314Cu, end2}};
    for (auto& e : list) if (!Memory::Read32(e[0])) Memory::Write32(e[0], e[1]);
}

void* run(void*) {
    ps3_start_runtime();
    if (!ps3_map_memory()) return nullptr;
    if (!import_files()) { ps3_log("[ps3] no game to play\n"); return nullptr; }
    hd_start();
    loadGame(); ps3_start_shared_block(); seedLowMemory();
    ps3_log("[ps3] the game is in memory\n");
    // The toolkit's library takes no locks for thrown errors, nor for statics that are being made, and reading the
    // settings uses both. So all of it is read here, before there is a second thread that might ask.
    ps3_log("[ps3] picture: %d lines%s%s, HD textures %s\n", ps3_picture_height(), ps3_four_three() ? ", 4:3" : "", ps3_soft_picture() ? ", copy filter" : "",
            settings_overlay::settings::TextureReplacements() ? "on" : "off");
    gx::start();
    DVDInit_8015EA1C();
    InitializePersistentCpuContext();
    CpuContext& cpu = GetPersistentCpuContext(); cpu.gpr[1] = 0x817F0000u;
    Fiber::GuestFiberManager::Initialize();
    CpuContextScope scope(&cpu);
    ps3_log("[ps3] entering the game\n");
    try { InvokeIndirectCpu(game::ENTRY, &cpu); }
    catch (const std::exception& e) { ps3_fatal("%s", e.what()); }
    ps3_log("[ps3] the game returned\n");
    return nullptr;
}
}

// Called once by the game's start code, after it has cleared its memory and before its main function. The
// modules go in here, and everything's constructors run: a Wii does this while the game loads them from disc.
extern "C" void ps3_before_main(CpuContext* c) {
    static bool done;
    const uint32_t r1 = c->gpr[1];
    if (!done) {
        done = true; loadModules();
        int n = 0;
        for (uint32_t a = NSMBW_VA(0x802EDCE0u); a < NSMBW_VA(0x802EDFC0u); a += 4) {
            const uint32_t f = Memory::Read32(a);
            if (!f || f == 0xFFFFFFFFu || !TranslatedFunctionRegistry::FindByAddressPtr(f)) continue;
            c->gpr[1] = 0x817F0000u; InvokeIndirectCpu(f, c); n++;
        }
        ps3_log("[ps3] %d constructors ran\n", n);
        for (uint32_t f : {NSMBW_VA(0x8076D770u), NSMBW_VA(0x80B1CA10u), NSMBW_VA(0x809A2D90u), NSMBW_VA(0x807685A0u)}) { c->gpr[1] = 0x817F0000u; InvokeIndirectCpu(f, c); }
        ps3_log("[ps3] the modules' constructors ran\n");
    }
    c->gpr[1] = r1; c->gpr[13] = game::SDA; c->gpr[2] = game::SDA2;
    c->gpr[3] = Memory::Read8(c->gpr[13] - NSMBW_SDA13(0x4F68u));
}
PPC_NATIVE_OVERRIDE_VOID(80004040, ps3_before_main, (CpuContext* ctx), (ctx));
// Turning a remote off, which the game does with one that arrives in the middle of a course. As in the PC port the
// controller stays, and its player can join from the map; the game's own code would talk to a Bluetooth chip.
extern "C" void WPADDisconnect_PS3(int32_t) {}
PPC_NATIVE_OVERRIDE_VOID(801E0F80, WPADDisconnect_PS3, (int32_t chan), (chan));

// The logs stop growing at 16 MB each: a loop that complains must not fill the player's disk.
static _READ_WRITE_RETURN_TYPE (*s_write[2])(struct _reent*, void*, const char*, int);
static size_t s_written[2];
template <int I> static _READ_WRITE_RETURN_TYPE capped(struct _reent* r, void* c, const char* b, int n) {
    if (s_written[I] > (16u << 20)) return n;
    s_written[I] += size_t(n); return s_write[I](r, c, b, n);
}
template <int I> static void cap(FILE* f) { s_write[I] = f->_write; f->_write = capped<I>; }

int main() {
    freopen(PS3_USRDIR "/log.txt", "w", stderr); setvbuf(stderr, nullptr, _IOLBF, 1024);
    freopen(PS3_USRDIR "/out.txt", "w", stdout); setvbuf(stdout, nullptr, _IOLBF, 1024);
    cap<0>(stderr); cap<1>(stdout);
    ps3_log_err = stderr; ps3_log_out = stdout;
    setenv("HOME", PS3_USRDIR, 1);
    setenv("RECOMPLAUNCHER_DATA", PS3_USRDIR "/data", 1);  // where the port keeps its settings and saves
    mkdir(PS3_USRDIR "/data", 0777);
    // only if there is none: this library takes "wx" for "w", which emptied the player's settings at every start
    struct stat has; const bool settings = !stat(PS3_USRDIR "/data/Config.toml", &has) && has.st_size > 0;
    if (FILE* f = settings ? nullptr : fopen(PS3_USRDIR "/data/Config.toml", "w")) { fputs("[paths]\ndvd_root = \"" PS3_USRDIR "/disc\"\n", f); fclose(f); }
    ps3_log("[ps3] New Super Mario Bros. Wii for PS3\n");
    nsmbw_layout_patch::Register();  // the Options button in the game's own pause window
    pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, 1 << 20);
    pthread_t t;
    if (pthread_create(&t, &a, run, nullptr)) ps3_fatal("cannot start the game's thread");
    pthread_join(t, nullptr);
    return 0;
}
