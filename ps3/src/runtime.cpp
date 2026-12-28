// What stands between the game's code and the port's functions on the PS3: the game's memory, the
// table of places its code can jump to, and the calls and instructions that end up with us.
#include "abi_bridge.h"
#include "game_image.h"
#include "gx_front.h"
#include "ps3_runtime.h"
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ppu-lv2.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

extern "C" {
extern const uint8_t ps3_game_code[];
extern const uint32_t ps3_game_tables[];
void ps3_hle_entry(); void ps3_trap_entry(); void ps3_fast_entry();
uint64_t ps3_r2(); uint64_t ps3_r13();
}

NativeFunction* g_nativeFunctions = nullptr;
namespace {
CpuContext s_cpu{};
constexpr uint32_t CTX = 0x8042FD00u;  // tools/lift/lift.h
constexpr uint32_t PS1 = CTX, HLE = CTX + 0x128, TRAP = CTX + 0x12C, FIFO = CTX + 0x130, MSR = CTX + 0x134, ONE = CTX + 0x138, HOST_SP = CTX + 0x13C, HOST_TOC = CTX + 0x140, HOST_TLS = CTX + 0x144, SPR = CTX + 0x200;
template <typename T> T& at(uint32_t a) { return *reinterpret_cast<T*>(uintptr_t(a)); }
constexpr uint32_t FIFO_SIZE = 1u << 20;
alignas(128) uint8_t s_fifo[FIFO_SIZE];
uint32_t s_fifoPeak = 0;

struct Tables { uint32_t hles, traps, places, slots; const uint32_t *hle, *trap, *place, *slot; } T;
std::vector<void (*)(CpuContext*)> s_hle;
std::vector<const char*> s_hleName;
uint32_t s_gqr[8];  // addresses of the quantization registers in the shared block

uint32_t entry(void (*f)()) { return uint32_t(**reinterpret_cast<uint64_t**>(&f)); }
void readTables() {
    const uint32_t* t = ps3_game_tables;
    T.hles = t[0]; T.traps = t[1]; T.places = t[2];
    T.hle = t + 3; T.trap = T.hle + T.hles; T.place = T.trap + 2 * T.traps;
    T.slots = T.place[2 * T.places]; T.slot = T.place + 2 * T.places + 1;
}
}

void ps3_log(const char* f, ...) { va_list a; va_start(a, f); vfprintf(stderr, f, a); va_end(a); fflush(stderr); }
[[noreturn]] void ps3_fatal(const char* f, ...) {
    va_list a; va_start(a, f); fputs("[ps3] STOPPED: ", stderr); vfprintf(stderr, f, a); fputc('\n', stderr); va_end(a);
    fflush(stderr); _exit(1);
}

// ---- memory: MEM1 at 0x80000000 and MEM2 at 0x90000000, where the game's code expects them
static bool s_record;
bool ps3_map_memory() {
    struct stat st;
    auto share = [](uint32_t where, uint32_t size) {
        uint32_t id = 0;
        { lv2syscall4(332, 0xFFFF000000000000ull, size, 0x400, uint64_t(uintptr_t(&id))); if (int32_t(p1)) { ps3_log("[ps3] no memory (%u KB): %x\n", size >> 10, uint32_t(p1)); return false; } }
        { lv2syscall3(334, where, id, 0x40000); if (int32_t(p1)) { ps3_log("[ps3] cannot map %08x: %x\n", where, uint32_t(p1)); return false; } }
        std::memset(reinterpret_cast<void*>(uintptr_t(where)), 0, size);
        return true;
    };
    uint32_t got = 0;
    // 512 MB of addresses that start at a multiple of 2 GB: only 0x80000000 fits
    { lv2syscall4(330, 0x20000000, 0x400 | 0xF, 0x80000000u, uint64_t(uintptr_t(&got))); if (int32_t(p1) || got != 0x80000000u) { ps3_log("[ps3] no addresses at 0x80000000: %x, got %x\n", uint32_t(p1), got); return false; } }
    return share(0x80000000u, Memory::kMem1Size) && share(0x90000000u, Memory::kMem2Size) && share(0x9C000000u, 6u << 20)   // the last: gx_front.cpp
        && (!(s_record = !stat(PS3_USRDIR "/debug/record.txt", &st)) || share(game::RECORD, game::RECORD_SIZE));
}

// Only with debug/record.txt and a program made for it (tools/lift). debug/touch.txt: from now on, two million places in the game's
// code and memory go to debug/touch.bin. Otherwise how often each part of the code ran, for tools/profile.py.
void ps3_record(double pictures) {
    if (!s_record || pictures <= 0) return;
    static bool touch = false; uint32_t& next = at<uint32_t>(game::SDA + 0x680u + 0x650u);
    if (touch && next >= 0x7FFFF8) { touch = false; if (FILE* f = std::fopen(PS3_USRDIR "/debug/touch.bin", "wb")) { std::fwrite(&at<uint8_t>(game::RECORD), 1, 8u << 20, f); std::fwrite(&next, 4, 1, f); std::fclose(f); } ps3_log("[record] what was touched is written down\n"); }
    if (!touch && !std::remove(PS3_USRDIR "/debug/touch.txt")) { for (int i = 0; i < 100; i++) { next = 0; usleep(30); if (next < 0x400000) break; } touch = true; }  // the game may be about to write the old one back
    const uint32_t counts = game::RECORD + 0x810000u, size = (game::IMAGE_END - 0x80004000u) / 64 * 4; bool any = false; for (uint32_t i = 0; i < size && !any; i += 4) any = at<uint32_t>(counts + i) != 0;
    static unsigned part; char name[96]; if (!any) return; snprintf(name, sizeof name, PS3_USRDIR "/debug/profile-%u.bin", part++ % 40);
    if (FILE* f = std::fopen(name, "wb")) { const float n = float(pictures); std::fwrite(&n, 4, 1, f); std::fwrite(&at<uint8_t>(counts), 1, size, f); std::fclose(f); std::memset(&at<uint8_t>(counts), 0, size); ps3_log("[record] profile %u\n", (part - 1) % 40); }
}

// The word at every place the game's code can jump to holds where that code went.
void ps3_fill_places(uint32_t from, uint32_t to) {
    const uint32_t code = uint32_t(uintptr_t(ps3_game_code));
    for (uint32_t i = 0; i < T.places; i++) { uint32_t a = T.place[2 * i]; if (a >= from && a < to) at<uint32_t>(a) = code + T.place[2 * i + 1]; }
}

void ps3_start_runtime() {
    readTables();
    std::vector<std::pair<uint32_t, NativeFunction*>> own;
    for (NativeFunction* f = g_nativeFunctions; f; f = f->next) own.push_back({f->address, f});
    std::stable_sort(own.begin(), own.end(), [](auto& a, auto& b) { return a.first < b.first; });
    s_hle.resize(T.hles); s_hleName.resize(T.hles);
    uint32_t lost = 0, twice = 0;
    for (size_t i = 1; i < own.size(); i++) twice += own[i].first == own[i - 1].first;
    for (uint32_t i = 0; i < T.hles; i++) {
        auto f = std::lower_bound(own.begin(), own.end(), T.hle[i], [](auto& a, uint32_t v) { return a.first < v; });
        if (f == own.end() || f->first != T.hle[i]) { lost++; continue; }
        s_hle[i] = f->second->invoke; s_hleName[i] = f->second->name;
    }
    for (uint32_t& g : s_gqr) g = 0;
    for (uint32_t i = 0; i < T.slots; i++) if (T.slot[i] >= 912 && T.slot[i] < 920) s_gqr[T.slot[i] - 912] = SPR + 4 * i;
    ps3_log("[ps3] %u of our functions (%u registered, %u twice, %u without one), %u instructions to stand in for, %u places\n", T.hles, uint32_t(own.size()), twice, lost, T.traps, T.places);
}

// After the game's files are in memory: the block its code shares with us.
void ps3_start_shared_block() {
    std::memset(reinterpret_cast<void*>(uintptr_t(CTX)), 0, 0xD00);
    at<uint32_t>(HLE) = entry(ps3_hle_entry); at<uint32_t>(TRAP) = entry(ps3_trap_entry); at<uint32_t>(CTX + 0x648) = entry(ps3_fast_entry);
    at<uint32_t>(FIFO) = uint32_t(uintptr_t(s_fifo)); at<float>(ONE) = 1.0f; {   // the ends of the packed numbers' ranges (tools/lift/lift.h: LIMIT)
        static const float limit[8] = {255.0f, 0.0f, 65535.0f, 0.0f, 127.0f, -128.0f, 32767.0f, -32768.0f}; for (int i = 0; i < 8; i++) at<float>(CTX + 0x160 + 4 * i) = limit[i]; for (int i = 0; i < 16; i++) { at<float>(CTX + 0x180 + 4 * i) = std::ldexp(1.0f, -i); at<float>(CTX + 0x1C0 + 4 * i) = std::ldexp(1.0f, i); } }
     at<uint32_t>(MSR) = 0x8000u | 0x2000u | 0x30u;
    at<uint32_t>(HOST_TOC) = uint32_t(ps3_r2()); at<uint32_t>(HOST_TLS) = uint32_t(ps3_r13());
}

// ---- the graphics FIFO: the game's code writes to s_fifo, which we hand on before anything of ours runs
void ps3_drain_fifo() {
    const uint32_t base = uint32_t(uintptr_t(s_fifo)), n = at<uint32_t>(FIFO) - base;
    if (!n) return;
    if (n > FIFO_SIZE) ps3_fatal("the game wrote %u bytes of graphics at once", n);
    if (n > s_fifoPeak) s_fifoPeak = n;
    at<uint32_t>(FIFO) = base;
    gx::feed(s_fifo, n);
}

// ---- the game calls one of our functions
static uint32_t s_seen[4096 / 32];
// only in a program made with LIFT_COUNT=1 (tools/lift): what the calls out of the game's code cost
static inline uint64_t clockNow() { uint64_t t; do { __asm__ volatile("mftb %0" : "=r"(t)); } while (!t); return t; }
static inline bool counting() { return at<uint32_t>(CTX + 0x600) != 0; }
struct Cost { uint64_t ticks; uint32_t n; };
static Cost s_ours[4096], s_traps[4096];
void ps3_report_costs(double pictures) {
    if (!counting() || pictures <= 0) return;
    for (int kind = 0; kind < 2; kind++) {
        Cost* c = kind ? s_traps : s_ours; double all = 0, n = 0;
        for (int i = 0; i < 4096; i++) { all += double(c[i].ticks); n += c[i].n; }
        ps3_log("[count] %s: %.0f a picture, %.3f ms\n", kind ? "instructions stood in for" : "our functions (with what they call)", n / pictures, all / 79800.0 / pictures);
        for (int k = 0; k < 14; k++) {
            int best = 0; for (int i = 1; i < 4096; i++) if (c[i].ticks > c[best].ticks) best = i;
            if (!c[best].ticks) break;
            if (kind) ps3_log("[count]   %08x %08x: %.1f, %.3f ms\n", T.trap[2 * best], T.trap[2 * best + 1], c[best].n / pictures, double(c[best].ticks) / 79800.0 / pictures);
            else ps3_log("[count]   %08x %s: %.1f, %.3f ms\n", T.hle[best], s_hleName[best], c[best].n / pictures, double(c[best].ticks) / 79800.0 / pictures);
            c[best].ticks = 0;
        }
        std::memset(c, 0, sizeof s_ours);
    }
}
// The forms of packed numbers (GQR 2 to 7): tools/lift/lift.cpp counts on each having one value from when it is first set
static void packedForms(uint32_t where) {
    static const uint32_t usual[6] = {0x00040004u, 0x00050005u, 0x00060006u, 0x00070007u, 0x05070507u, 0x08070807u}; static uint32_t set, told;
    for (int g = 0; g < 6; g++) if (s_gqr[g + 2]) {
        const uint32_t q = at<uint32_t>(s_gqr[g + 2]);
        if (q == usual[g]) { if (!(set >> g & 1)) { set |= 1u << g; ps3_log("[ps3] packed numbers of form %d are set\n", g + 2); } }
        else if ((set >> g & 1 || q) && told++ < 20) ps3_log("[ps3] packed numbers of form %d are %08x (at %08x)\n", g + 2, q, where);
    }
}

extern "C" void ps3_hle_dispatch(uint32_t i, CpuContext* ctx) {
    ps3_drain_fifo();
    if (i >= T.hles || !s_hle[i]) ps3_fatal("the game called %08x, which has no function here", i < T.hles ? T.hle[i] : i);
    if (i < 4096 && !(s_seen[i / 32] >> (i % 32) & 1)) { s_seen[i / 32] |= 1u << (i % 32); ps3_log("[call] %08x %s (from %08x)\n", T.hle[i], s_hleName[i], ctx->lr); }
    CpuContextScope scope(ctx);
    if (!counting()) { s_hle[i](ctx); return; }
    packedForms(T.hle[i]);
    const uint64_t t = clockNow(); s_hle[i](ctx); s_ours[i % 4096].ticks += clockNow() - t; s_ours[i % 4096].n++;
}

// ---- the game reaches an instruction the PS3 does not have
static float unpack(uint32_t a, unsigned type, int scale) {
    float v;
    switch (type) {
        case 4: v = at<uint8_t>(a); break;
        case 5: v = at<uint16_t>(a); break;
        case 6: v = at<int8_t>(a); break;
        case 7: v = at<int16_t>(a); break;
        default: return at<float>(a);
    }
    return std::ldexp(v, -scale);
}
static void pack(uint32_t a, double v, unsigned type, int scale) {
    if (type < 4) { at<float>(a) = float(v); return; }
    v = std::ldexp(v, scale);
    const double lo = type == 6 ? -128 : type == 7 ? -32768 : 0, hi = type == 4 ? 255 : type == 5 ? 65535 : type == 6 ? 127 : 32767;
    const int n = v != v ? int(hi) : int(v < lo ? lo : v > hi ? hi : v);
    if (type & 1) at<uint16_t>(a) = uint16_t(n); else at<uint8_t>(a) = uint8_t(n);
}
static void paired(CpuContext* c, uint32_t a, unsigned reg, unsigned g, bool one, bool load) {
    const uint32_t q = s_gqr[g] ? at<uint32_t>(s_gqr[g]) : 0;
    const unsigned type = load ? q >> 16 & 7 : q & 7, step = type < 4 ? 4 : type & 1 ? 2 : 1;
    const int scale = int32_t((load ? q >> 24 : q >> 8) << 26) >> 26;
    double& second = at<double>(PS1 + 8 * reg);
    if (load) { c->fpr[reg].d = unpack(a, type, scale); second = one ? 1.0 : unpack(a + step, type, scale); }
    else { pack(a, c->fpr[reg].d, type, scale); if (!one) pack(a + step, second, type, scale); }
}
static void standIn(uint32_t i, CpuContext* c);
extern "C" void ps3_trap_dispatch(uint32_t i, CpuContext* c) {
    if (!counting()) { standIn(i, c); return; }
    const uint64_t t = clockNow(); standIn(i, c); s_traps[i % 4096].ticks += clockNow() - t; s_traps[i % 4096].n++;
}
static void standIn(uint32_t i, CpuContext* c) {
    if (i >= T.traps) ps3_fatal("unknown instruction number %u", i);
    const uint32_t pc = T.trap[2 * i], w = T.trap[2 * i + 1];
    const unsigned op = w >> 26, d = w >> 21 & 31, a = w >> 16 & 31, b = w >> 11 & 31, x = w >> 1 & 0x3FF;
    const uint32_t ra = a == 2 ? game::SDA2 : c->gpr[a], rb = b == 2 ? game::SDA2 : c->gpr[b];
    if (op == 56 || op == 57 || op == 60 || op == 61) {
        const uint32_t e = (a ? ra : 0) + (int32_t(w << 20) >> 20);
        paired(c, e, d, w >> 12 & 7, w >> 15 & 1, op < 60);
        if (op & 1) c->gpr[a] = e;
        return;
    }
    unsigned form = op >= 32 && op < 56 && op != 46 && op != 47 ? op : 0;
    if (op == 31) switch (x) {
        case 23: form = 32; break; case 55: form = 33; break; case 87: form = 34; break; case 119: form = 35; break; case 279: form = 40; break; case 311: form = 41; break;
        case 343: form = 42; break; case 375: form = 43; break; case 151: form = 36; break; case 183: form = 37; break; case 215: form = 38; break; case 247: form = 39; break;
        case 407: form = 44; break; case 439: form = 45; break; case 535: form = 48; break; case 567: form = 49; break; case 599: form = 50; break; case 631: form = 51; break;
        case 663: form = 52; break; case 695: form = 53; break; case 727: form = 54; break; case 759: form = 55; break;
    }
    if (form) {  // a register of the hardware, or memory seen without the cache
        const uint32_t e = (a ? ra : 0) + (op == 31 ? rb : uint32_t(int32_t(int16_t(w)))), v = d == 2 ? game::SDA2 : c->gpr[d];
        if (form & 1) c->gpr[a] = e;
        switch (form & ~1u) {
            case 32: c->gpr[d] = Memory::Read32(e); break; case 34: c->gpr[d] = Memory::Read8(e); break;
            case 40: c->gpr[d] = Memory::Read16(e); break; case 42: c->gpr[d] = uint32_t(int32_t(int16_t(Memory::Read16(e)))); break;
            case 36: Memory::Write32(e, v); break; case 38: Memory::Write8(e, uint8_t(v)); break; case 44: Memory::Write16(e, uint16_t(v)); break;
            case 48: c->fpr[d].d = at<double>(PS1 + 8 * d) = Memory::ReadFloat32(e); break; case 52: Memory::WriteFloat32(e, c->fpr[d].d); break;
            case 50: c->fpr[d].d = Memory::ReadFloat64(e); break; case 54: Memory::WriteFloat64(e, c->fpr[d].d); break;
        }
        return;
    }
    if (op == 4 && x != 1014) {
        const unsigned x6 = x & 63;
        if (x6 == 6 || x6 == 7 || x6 == 38 || x6 == 39) {
            const uint32_t e = (a ? ra : 0) + rb;
            paired(c, e, d, w >> 7 & 7, w >> 10 & 1, !(x6 & 1));
            if (x6 >= 38) c->gpr[a] = e;
            return;
        }
    }
    if ((op == 31 || op == 4) && x == 1014) { std::memset(reinterpret_cast<void*>(uintptr_t(((a ? ra : 0) + rb) & ~31u)), 0, 32); return; }
    if (op == 31 && (x == 210 || x == 242)) return;                // segment registers: nothing here uses them
    if (op == 31 && (x == 595 || x == 659)) { c->gpr[d] = 0; return; }
    ps3_fatal("instruction %08x at %08x (called from %08x)", w, pc, c->lr);
}

// ---- what the port asks of its memory and of its table of functions
CpuContext& GetPersistentCpuContext() { return s_cpu; }
void InitializePersistentCpuContext() { if (!s_cpu.gpr[2]) s_cpu.gpr[2] = game::SDA2; if (!s_cpu.gpr[13]) s_cpu.gpr[13] = game::SDA; }
const TranslatedFunctionInfo* TranslatedFunctionRegistry::FindByAddressPtr(uint32_t a) {
    uint32_t lo = 0, hi = T.places;
    while (lo < hi) { uint32_t m = (lo + hi) / 2; if (T.place[2 * m] < a) lo = m + 1; else hi = m; }
    if (lo == T.places || T.place[2 * lo] != a) return nullptr;
    static TranslatedFunctionInfo ring[16]; static unsigned n;  // looked at at once, never kept
    TranslatedFunctionInfo& r = ring[n++ % 16];
    r = {}; r.address = a;
    r.rawCpuInvoker = [](CpuContext*) { ps3_fatal("a function of the game was called through the port's table"); };  // the port asks whether there is one, and calls through InvokeIndirectCpu
    return &r;
}

// The Wii's hardware: the port keeps its registers. What it does not know reads as 0 and is named once in the log.
#define REG32(X) X(PI) X(IPC) X(SI) X(EXI) X(AI) X(DI) X(HW) X(DSP)
#define REG16(X) X(MI) X(DSP) X(VI) X(CP) X(PE)
extern "C" {
#define X(n) bool n##_HLE_TryRead32(uint32_t, uint32_t*); bool n##_HLE_TryWrite32(uint32_t, uint32_t);
REG32(X)
#undef X
#define X(n) bool n##_HLE_TryRead16(uint32_t, uint16_t*); bool n##_HLE_TryWrite16(uint32_t, uint16_t);
REG16(X)
#undef X
}
namespace MemoryInline {
static bool firstTime(uint32_t a) {
    static uint32_t seen[64]; static unsigned n;
    for (unsigned i = 0; i < n; i++) if (seen[i] == a) return false;
    if (n < 64) seen[n++] = a;
    return n < 64;
}
uint32_t HardwareRead(uint32_t a, uint32_t size) {
    if (gx::owns(a)) { ps3_drain_fifo(); return gx::read(a, size); }
    if (size == 4) { uint32_t v = 0;
#define X(n) if (n##_HLE_TryRead32(a, &v)) return v;
        REG32(X)
#undef X
    } else if (size == 2) { uint16_t v = 0;
#define X(n) if (n##_HLE_TryRead16(a, &v)) return v;
        REG16(X)
#undef X
    }
    if (firstTime(a)) ps3_log("[hardware] read %08x (%u bytes)\n", a, size);
    return 0;
}
void HardwareWrite(uint32_t a, uint32_t v, uint32_t size) {
    if (IsGpuFifoAddress(a)) { ps3_drain_fifo(); v <<= 32 - 8 * size; gx::feed(reinterpret_cast<const uint8_t*>(&v), size); return; }
    if (gx::owns(a)) { ps3_drain_fifo(); gx::write(a, v, size); return; }
    if (size == 4) {
#define X(n) if (n##_HLE_TryWrite32(a, v)) return;
        REG32(X)
#undef X
    } else if (size == 2) {
#define X(n) if (n##_HLE_TryWrite16(a, uint16_t(v))) return;
        REG16(X)
#undef X
    }
    if (firstTime(a | 1)) ps3_log("[hardware] write %08x = %x (%u bytes)\n", a, v, size);
}
}
// The port's functions also use physical (0x0...) and uncached (0xC...) addresses.
static uint8_t* host(uint32_t a, size_t n) {
    if (a >> 29 == 0) a |= 0x80000000u;
    uint8_t* p = MemoryInline::GetPointerFast(a, n);
    if (!p) ps3_fatal("bad address %08x (%u bytes) in one of our functions", a, unsigned(n));
    return p;
}
template <typename V> static V rd(uint32_t a) { if (MemoryInline::IsMmioAddress(a)) return V(MemoryInline::HardwareRead(a, sizeof(V))); return MemoryInline::Get<V>(host(a, sizeof(V))); }
template <typename V> static void wr(uint32_t a, V v) { if (MemoryInline::IsMmioAddress(a)) { MemoryInline::HardwareWrite(a, uint32_t(v), sizeof(V)); return; } MemoryInline::Put<V>(host(a, sizeof(V)), v); }
uint8_t Memory::Read8(uint32_t a) { return rd<uint8_t>(a); }
uint16_t Memory::Read16(uint32_t a) { return rd<uint16_t>(a); }
uint32_t Memory::Read32(uint32_t a) { return rd<uint32_t>(a); }
uint64_t Memory::Read64(uint32_t a) { return MemoryInline::Get<uint64_t>(host(a, 8)); }
float Memory::ReadFloat32(uint32_t a) { return MemoryInline::Get<float>(host(a, 4)); }
double Memory::ReadFloat64(uint32_t a) { return MemoryInline::Get<double>(host(a, 8)); }
void Memory::Write8(uint32_t a, uint8_t v) { wr(a, v); }
void Memory::Write16(uint32_t a, uint16_t v) { wr(a, v); }
void Memory::Write32(uint32_t a, uint32_t v) { wr(a, v); }
void Memory::Write64(uint32_t a, uint64_t v) { MemoryInline::Put(host(a, 8), v); }
void Memory::WriteFloat32(uint32_t a, double v) { if (MemoryInline::IsMmioAddress(a)) MemoryInline::HardwareWrite(a, MemoryInline::Bits(float(v)), 4); else MemoryInline::Put(host(a, 4), float(v)); }
void Memory::WriteFloat64(uint32_t a, double v) { MemoryInline::Put(host(a, 8), v); }
bool Memory::Contains(uint32_t a, size_t n) { if (a >> 29 == 0) a |= 0x80000000u; return MemoryInline::Mapped(a, n); }
uint8_t* Memory::GetPointer(uint32_t a) { return Contains(a, 1) ? host(a, 1) : nullptr; }
uint8_t* Memory::GetPointer(uint32_t a, size_t n) { return Contains(a, n) ? host(a, n) : nullptr; }
uint64_t Memory::RegisterDeferredRead(uint32_t, size_t, DeferredReadCallback f, void* u) { if (f) f(u); return 0; }
void Memory::ClearDeferredReads() {}
void Memory::RefreshWritableFastPathsForExecutableRanges() {}

// ---- how the port reports that it cannot go on, and small instructions its functions ask for
bool g_suppressSehReporting = false;
void WriteFatalLog(std::string_view a) { ps3_log("[ps3] %.*s\n", int(a.size()), a.data()); }
namespace RecompMod { void RunMemoryInitializers() {} void RunPostRelInitializers() {} }
void Memory::Reset() {}
extern "C" {
void ps3_not_a_place(uint32_t target, CpuContext* c) { ps3_fatal("our code called %08x, where the game has no place to enter (lr %08x, r3 %08x)", target, c ? c->lr : 0, c ? c->gpr[3] : 0); }
void ps3_missing(const char* name) {  // stands in for what has no PS3 version yet (tools/link.sh)
    static const char* seen[1024]; static unsigned n;
    for (unsigned i = 0; i < n; i++) if (seen[i] == name) return;
    if (n < 1024) seen[n++] = name;
    ps3_log("[missing] %s\n", name);
}
// The Wii's clock runs at 60.75 MHz, the PS3's at 79.8
static uint64_t wiiTicks() {
    uint64_t t; do __asm__ volatile("mftb %0" : "=r"(t)); while (!(t & 0xFFFFFFFFu));
    return t / 79800000u * 60750000u + t % 79800000u * 60750000u / 79800000u;
}
uint32_t PPC_Mftb() { return uint32_t(wiiTicks()); }
uint32_t PPC_Mftbu() { return uint32_t(wiiTicks() >> 32); }
uint32_t PPC_Cntlzw(uint32_t v) { return v ? uint32_t(__builtin_clz(v)) : 32; }
}
void SystemBridge::DumpCpuState(const CpuContext* c) { if (c) for (int i = 0; i < 32; i += 4) ps3_log("r%-2d %08x %08x %08x %08x\n", i, c->gpr[i], c->gpr[i + 1], c->gpr[i + 2], c->gpr[i + 3]); }

// The console's own menu takes over the screen, the sound and the SPUs. So they are at rest before the program ends, instead
// of being cut off in the middle of a picture.
extern "C" void rsx_quiet(void); extern "C" void spu_vtx_quiet(void); void ps3_sound_quiet();
[[noreturn]] void ps3_quit(const char* why) {
    ps3_log("[ps3] closed %s\n", why);
    ps3_sound_quiet(); rsx_quiet(); usleep(60000);      // what the RSX still has to draw is done by then
    spu_vtx_quiet(); _exit(0);
}
