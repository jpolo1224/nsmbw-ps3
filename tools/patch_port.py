#!/usr/bin/env python3
"""patch_port.py <port> <include folder>: the few headers of the PC port that need another line on the PS3."""
import os, sys
port, out = sys.argv[1:3]
def patch(src, dst, *changes):
    s = open(os.path.join(port, src), encoding="utf-8").read()
    for a, b in changes:
        if s.count(a) != 1: sys.exit(f"{src}: expected once: {a!r}")
        s = s.replace(a, b)
    dst = os.path.join(out, dst); os.makedirs(os.path.dirname(dst), exist_ok=True)
    open(dst, "w", encoding="utf-8").write(s)
# GCC does not overload a C function
patch("aurora-main/include/dolphin/gx/GXGeometry.h", "aurora_include/dolphin/gx/GXGeometry.h",
    ("u32 size, u8 stride, bool le);", "u32 size, u8 stride, bool le = false);"),
    ("static inline void GXSetArray(GXAttr attr, const void* data, u32 size, u8 stride) {\n  GXSetArray(attr, data, size, stride, false);\n}\n", ""))
# The library has no random source for the PS3: the console's own takes its place
patch("runtime/include/wii_es_crypto.h", "wii_es_crypto.h",
    ("namespace WiiEsCrypto {\n", """extern "C" uint32_t sysGetRandomNumber(void* data, uint64_t size);
namespace WiiEsCrypto {
struct ConsoleRandom : CryptoPP::RandomNumberGenerator {
    void GenerateBlock(CryptoPP::byte* out, size_t size) override {
        while (size) {
            const size_t n = size < 4096 ? size : 4096;
            if (sysGetRandomNumber(out, n) != 0) throw std::runtime_error("no random numbers from the console");
            out += n; size -= n;
        }
    }
};
"""),
    ("thread_local CryptoPP::AutoSeededRandomPool random;", "ConsoleRandom random;"))
# The memory a Wii has. The PC port gives the game 128 MB of the second kind
patch("runtime/include/memory.h", "memory.h", ("kMem2Size = 128u * 1024u * 1024u;", "kMem2Size = 64u * 1024u * 1024u;"))
# The disc's list of files: the plain way to shorten a path. The other one asks the console about every folder of every path
patch("runtime/src/hle/storage/dvd.cpp", os.path.join(port, "runtime/src/hle/storage/dvd.cpp"),
    ("const fs::path relative = fs::relative(entry.path(), root, entryEc);", "const fs::path relative = entry.path().lexically_relative(root);"))
# A transfer from the serial port clears the buffer it is given: at the game's own address, not at the PC's copy of it
patch("runtime/src/hle/exi.cpp", os.path.join(port, "runtime/src/hle/exi.cpp"),
    ("std::memset(MKW_FLAT_GUEST_BASE + mar, 0, length);", "if (uint8_t* p = MemoryInline::GetPointerFast(mar | 0x80000000u, length)) std::memset(p, 0, length);"))
# Where a Wii would be interrupted because a picture is done, and before a thread waits for one
patch("runtime/src/hle/os/os_scheduler.cpp", os.path.join(port, "runtime/src/hle/os/os_scheduler.cpp"),
    ("extern \"C\" void SelectThread_801b4fe0(CpuContext* ctx)\n{\n", "extern \"C\" void ps3_gx_flush();\nextern \"C\" void ps3_gx_service(CpuContext* ctx);\nextern \"C\" void SelectThread_801b4fe0(CpuContext* ctx)\n{\n    ps3_gx_flush();\n"),
    ("                Audio_HLE_Poll(cpu);\n", "                Audio_HLE_Poll(cpu);\n                ps3_gx_service(cpu);\n"))
# The files that come with the port lie next to the program
patch("runtime/include/runtime_config.h", "runtime_config.h",
    ("ExecutableDirectory() {\n#ifdef _WIN32\n", "ExecutableDirectory() {\n#if defined(__PPU__)\n    return std::filesystem::path(\"/dev_hdd0/game/NSMBPS301/USRDIR\");\n#elif defined(_WIN32)\n"))
# The game's 60 a second follow the television's, so that every refresh has a picture
patch("runtime/src/hle/vi.cpp", os.path.join(port, "runtime/src/hle/vi.cpp"),
    ("bool AdvanceDueRetraces(CpuContext* ctx, int maxToProcess, bool serviceAurora)\n{\n", "extern \"C\" double rsx_display_hz(void);\nbool AdvanceDueRetraces(CpuContext* ctx, int maxToProcess, bool serviceAurora)\n{\n"),
    ("            const auto gapIntervals = (now", "            if (const double hz = rsx_display_hz(); hz > 0.0 && g_vi.tvFormat != 1) g_vi.retraceInterval = std::chrono::nanoseconds{int64_t(1.0e9 / hz)};\n            const auto gapIntervals = (now"))
