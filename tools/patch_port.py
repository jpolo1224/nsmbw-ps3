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
    ("const fs::path relative = fs::relative(entry.path(), root, entryEc);", "const fs::path relative = entry.path().lexically_relative(root);"),
    # and its files are read by ps3/src/disc_ahead.cpp, which has the music ready before it is asked for
    ("#include <optional>\n", """#include <optional>
int ps3_disc_read(const char* path, uint64_t offset, uint32_t length, uint8_t* to);
namespace DvdReadContract {
static bool Ps3ReadExact(const std::filesystem::path& path, uint64_t offset, uint32_t length, std::vector<uint8_t>& destination, HostReadFailure& failure) {
    std::vector<uint8_t> all(length);
    const int r = ps3_disc_read(path.c_str(), offset, length, all.data());
    failure = r == 0 ? HostReadFailure::None : r == 1 ? HostReadFailure::MissingFile : r == 2 ? HostReadFailure::BadOffset : HostReadFailure::ShortRead;
    if (r) return false;
    destination = std::move(all); return true;
}
}
#define ReadExact Ps3ReadExact
"""),
    # The game asks for a place on the disc in steps of four bytes. Read as single bytes first, as the PC port does, that place
    # can lie inside another file when a disc image was rebuilt and its files begin near the start: the first screen never came
    ("    const PublishedExtent* extent = FindPublishedExtentForByteOffset(offset);\n    uint64_t effectiveOffset = offset;\n",
     "    uint64_t effectiveOffset = static_cast<uint64_t>(offset) * 4ull;\n    const PublishedExtent* extent = FindPublishedExtentForByteOffset(effectiveOffset);\n"),
    ("        // Accept both byte offsets and the FST's four-byte word offsets.\n        const uint64_t scaledOffset = static_cast<uint64_t>(offset) * 4ull;\n        extent = FindPublishedExtentForByteOffset(scaledOffset);\n        if (extent) {\n            effectiveOffset = scaledOffset;\n        }\n",
     "        extent = FindPublishedExtentForByteOffset(offset);\n        effectiveOffset = offset;\n"),
    # and an empty file can share its place with the one after it: the one with something in it is meant
    ("                  return a.startBytes < b.startBytes;\n", "                  return a.startBytes != b.startBytes ? a.startBytes < b.startBytes : a.endBytes < b.endBytes;\n"))
# A transfer from the serial port clears the buffer it is given: at the game's own address, not at the PC's copy of it
patch("runtime/src/hle/exi.cpp", os.path.join(port, "runtime/src/hle/exi.cpp"),
    ("std::memset(MKW_FLAT_GUEST_BASE + mar, 0, length);", "if (uint8_t* p = MemoryInline::GetPointerFast(mar | 0x80000000u, length)) std::memset(p, 0, length);"))
# Where a Wii would be interrupted because a picture is done, and before a thread waits for one
patch("runtime/src/hle/os/os_scheduler.cpp", os.path.join(port, "runtime/src/hle/os/os_scheduler.cpp"),
    ("extern \"C\" void SelectThread_801b4fe0(CpuContext* ctx)\n{\n", "extern \"C\" void ps3_gx_flush();\nextern \"C\" void ps3_gx_service(CpuContext* ctx);\nextern \"C\" void SelectThread_801b4fe0(CpuContext* ctx)\n{\n    ps3_gx_flush();\n"),
    ("                Audio_HLE_Poll(cpu);\n", "                Audio_HLE_Poll(cpu);\n                ps3_gx_service(cpu);\n"))
# The files that come with the port lie next to the program
patch("runtime/include/runtime_config.h", "runtime_config.h",
    ("ExecutableDirectory() {\n#ifdef _WIN32\n", "ExecutableDirectory() {\n#if defined(__PPU__)\n    return std::filesystem::path(\"/dev_hdd0/game/NSMBPS301/USRDIR\");\n#elif defined(_WIN32)\n"),
    # a text setting (the language, the picture's shape) is put in quotes here: the library's way brings a console to a stop
    ("    return toml::format(toml::value(std::string(value)));\n", "    std::string text(1, '\"');\n    for (const char c : value) { if (c == '\"' || c == '\\\\') text += '\\\\'; text += c; }\n    return text + '\"';\n"),
    ("    const std::string normalizedSection = Trim(section);\n", "    input.close();\n    const std::string normalizedSection = Trim(section);\n"))
# The game's 60 a second follow the television's, so that every refresh has a picture
patch("runtime/src/hle/vi.cpp", os.path.join(port, "runtime/src/hle/vi.cpp"),
    ("bool AdvanceDueRetraces(CpuContext* ctx, int maxToProcess, bool serviceAurora)\n{\n", "extern \"C\" double rsx_display_hz(void);\nextern \"C\" void ps3_gx_idle(unsigned us);\nbool AdvanceDueRetraces(CpuContext* ctx, int maxToProcess, bool serviceAurora)\n{\n"),
    ("            const auto gapIntervals = (now", "            if (const double hz = rsx_display_hz(); hz > 0.0 && g_vi.tvFormat != 1) g_vi.retraceInterval = std::chrono::nanoseconds{int64_t(1.0e9 / hz)};\n            const auto gapIntervals = (now"),
    # while nothing runs, the game sleeps until the drawing is done or something else is due, instead of looking once a millisecond
    ("    const bool retraceIsNext = retraceDeadline <= now + 1ms;\n    SleepPreciselyUntil(retraceIsNext ? retraceDeadline : now + 1ms, retraceIsNext,\n                        kFinalSpinWindow);\n",
     "    ps3_gx_idle(unsigned(std::chrono::duration_cast<std::chrono::microseconds>(std::min<Clock::duration>(retraceDeadline - now, 1ms)).count()));\n"))

# The sound mixer's inner loops (ps3/src/ax_fast.h, ax_run.inc): the same sound with far less waiting on a PS3
A = "runtime/src/hle/audio/"
patch(A + "ax_internal.h", os.path.join(port, A + "ax_internal.h"),
    ("    static uint8_t ReadAram8(uint32_t addr) {\n", '#include "../../../../../../ps3/src/ax_run.inc"\n\n    static uint8_t ReadAram8(uint32_t addr) {\n'))
patch(A + "ax_mix_kernels.h", os.path.join(port, A + "ax_mix_kernels.h"),
    ("#include <cstddef>\n", '#include "../../../../../../ps3/src/ax_fast.h"\n#include <cstddef>\n'),
    ("    return MixAddRampScalar(out, input, count, volume, delta, dpop);\n#endif", "    if (AxFast::MixAdd(out, input, count, volume, delta, dpop)) return static_cast<uint16_t>(volume + count * delta);\n    return MixAddRampScalar(out, input, count, volume, delta, dpop);\n#endif"),
    ("    return ScaleRampScalar(samples, count, volume, delta);\n#endif", "    if (AxFast::Scale(samples, count, volume, delta)) return static_cast<uint16_t>(volume + count * delta);\n    return ScaleRampScalar(samples, count, volume, delta);\n#endif"),
    ("    MixAccumRamp32Scalar(dst, src, ramp, count);\n#endif", "    if (count && ramp[0] == 0x8000 && ramp[count - 1] == 0x8000) { for (uint32_t i = 0; i < count; i++) dst[i] += src[i]; return; }  // a ramp goes one way\n    MixAccumRamp32Scalar(dst, src, ramp, count);\n#endif"))
patch(A + "ax_mix.cpp", os.path.join(port, A + "ax_mix.cpp"),
    # No code of this game reads the sound chip's answers: they piled up, some 9 MB an hour. The chip has one mailbox
    ("        m_cpuMails.push_back(mail);\n", "        while (m_cpuMails.size() >= 16) m_cpuMails.pop_front();\n        m_cpuMails.push_back(mail);\n"),
    ("            m_mixIdle.wait(lock, [this] { return !m_mixPending", "            AxFast::Clock clock{AxFast::g_waited};\n            m_mixIdle.wait(lock, [this] { return !m_mixPending"),
    ("            try {\n                ExecuteCommandList(", "            try {\n                AxFast::Clock clock{AxFast::g_worked};\n                ExecuteCommandList("),
    ("        accel.Setup(&pb);\n", "        accel.Setup(&pb); AxFast::g_voices++;\n"),
    ("    static void GenerateVolumeRamp(uint16_t* output, uint16_t from, uint16_t to, size_t count) {\n", "    static void GenerateVolumeRamp(uint16_t* output, uint16_t from, uint16_t to, size_t count) {\n        if (from == to) { std::fill(output, output + count, from); return; }\n"),
    ("        std::array<int16_t, kAxSamplesPerFrame> samples{};\n        Resample(", "        alignas(16) std::array<int16_t, kAxSamplesPerFrame> samples{};\n        Resample("),
    ("    std::array<std::array<int, kAxSamplesPerFrame>, kAxRegularBusCount> m_bus{};", "    alignas(16) std::array<std::array<int, kAxSamplesPerFrame>, kAxRegularBusCount> m_bus{};"),
    ("        m_hasCoeffs = true;\n", "        m_hasCoeffs = true;\n        AxFast::Check(m_coeffs.data(), [](auto&&... a) { AxMixKernels::MixAddRampScalar(a...); }, [](auto&&... a) { AxMixKernels::ScaleRampScalar(a...); });\n"),
    ("                         const int16_t* coeffs) {\n        pb.src.cur_addr_frac =", """                         const int16_t* coeffs) {
        const uint32_t ratio = Hilo(pb.src.ratio_hi, pb.src.ratio_lo), pos = pb.src.cur_addr_frac;
        const uint64_t total = pos + static_cast<uint64_t>(ratio) * count;
        if (pb.src_type <= 1 && total < 1024u << 16) {
            const uint32_t want = static_cast<uint32_t>(total >> 16);
            const int16_t* const table = pb.src_type == 0 ? VoiceCoefficients(coeffs, pb.coef_select) : nullptr;
            alignas(16) int16_t in[1024 + 16];
            std::memcpy(in, pb.src.last_samples, 8);
            accel.ReadRun(in + 4, want);
            if (table) AxFast::Voice(in, pos + ratio, ratio, table, out, count);
            else AxFast::Linear(in, pos + ratio, ratio, out, count);
            std::memcpy(pb.src.last_samples, in + want, 8);
            pb.src.cur_addr_frac = static_cast<uint16_t>(total);
            return;
        }
        pb.src.cur_addr_frac ="""))

# The port's menu. Its pictures and fonts stay as they are on the disc (overlay.cpp colors them while they are drawn),
# and are read in one go. Nothing may ask for a setting before main() has said where the settings are
A = "runtime/src/product/nsmbw_menu_art.cpp"
patch(A, os.path.join(port, A),
    ("    std::ifstream in(path, std::ios::binary);\n    if (!in) return false;\n    out.assign(std::istreambuf_iterator<char>(in), {});\n",
     "    FILE* f = std::fopen(path.c_str(), \"rb\");\n    if (!f) return false;\n    std::fseek(f, 0, SEEK_END); const long n = std::ftell(f); std::fseek(f, 0, SEEK_SET);\n    out.resize(n > 0 ? size_t(n) : 0); const bool all = std::fread(out.data(), 1, out.size(), f) == out.size(); std::fclose(f);\n    if (!all) return false;\n"),
    ("    if (offset < d.size()) {\n        out.gx.assign(d.begin() + std::ptrdiff_t(offset), d.end());\n        out.gxFormat = format;\n    }\n",
     "    if (offset < d.size()) {\n        const size_t tile = format == 6 ? 64 : 32, tw = format == 3 || format == 4 || format == 5 || format == 6 ? 4 : 8, th = format == 0 || format == 14 ? 8 : 4;\n        const size_t need = (size_t(w) + tw - 1) / tw * ((size_t(h) + th - 1) / th) * tile;\n        if (offset + need > d.size()) return false;\n        out.gx.assign(d.begin() + std::ptrdiff_t(offset), d.begin() + std::ptrdiff_t(offset + need));\n        out.gxFormat = format; out.width = w; out.height = h;\n        return true;\n    }\n"),
    ("ImTextureID Tinted(const Image& image, uint32_t black, uint32_t white) noexcept {", "#if 0\nImTextureID Tinted(const Image& image, uint32_t black, uint32_t white) noexcept {"),
    ("                     useHd ? \"the HD pack\" : \"the disc\", hdOn ? \"on\" : \"off\", black, white);\n    return id;\n}\n", "                     useHd ? \"the HD pack\" : \"the disc\", hdOn ? \"on\" : \"off\", black, white);\n    return id;\n}\n#endif\n"))
B = "runtime/src/product/nsmbw_title_biome.cpp"
patch(B, os.path.join(port, B),
    ("int g_choice = ChoiceFromKey(RuntimeConfigFile::TitleBiome());", "int g_choice = 0;"),
    ("    g_last = g_files.empty() ? -1 : 0;", "    g_choice = ChoiceFromKey(RuntimeConfigFile::TitleBiome(\"grass\"));  // the game's own, until the player chooses\n    g_last = g_files.empty() ? -1 : 0;"),
    ("std::random_device{}()", "unsigned(__builtin_ppc_get_timebase())"))
L = "runtime/src/product/nsmbw_layout_patch.cpp"
patch(L, os.path.join(port, L), ("if (RuntimeConfigFile::ButtonIcons(\"auto\") != \"wii\") {", "if (false) {  // the hand and the remote stay: nothing here repaints them"))

# The remotes' lists of commands (lights, rumble, sounds, turning off). The Wii's own start-up gives each a place in memory,
# which nothing here runs: on a PC they end up at address 0, which a PS3 does not have. Nobody reads them, so all four
# share one place, and they are emptied once a picture
W = "projects/nsmbw/native/nsmbw_wpad_overrides.cpp"
patch(W, os.path.join(port, W),
    ("uint32_t g_connectedCount = 0;\n", "uint32_t g_connectedCount = 0;\nalignas(32) uint8_t s_commands[256 * 48];\nvoid EmptyCommandLists()\n{\n    for (uint32_t chan = 0; chan < 4; ++chan) for (uint32_t list : {0x160u, 0x5ECu}) {\n        const uint32_t at = kWpadCbStorageAddr + chan * kWpadCbStride + list;\n        Memory::Write8(at, 0); Memory::Write8(at + 1, 0);\n        Memory::Write32(at + 4, uint32_t(uintptr_t(s_commands + 128 * 48)));\n    }\n}\n"),
    ("    if (count == g_connectedCount) return;\n", "    EmptyCommandLists();\n    if (count == g_connectedCount) return;\n"))
# The outline of the menu's letters from four sides rather than eight: at 2.2% of their size nobody can tell, and it is half the work
M = "runtime/src/product/nsmbw_menu_draw.cpp"
patch(M, os.path.join(port, M),
      ("""{std::pair{-1, -1}, std::pair{0, -1}, std::pair{1, -1}, std::pair{-1, 0},
                                    std::pair{1, 0}, std::pair{-1, 1}, std::pair{0, 1}, std::pair{1, 1}}""",
       "{std::pair{-1, -1}, std::pair{1, -1}, std::pair{-1, 1}, std::pair{1, 1}}"))
# Restart in the pause window: the port starts the course again from its count of the screen's refreshes, which here goes on
# while the game sleeps until the next one. No thread of the game's is running then, and the sound's lock belongs to a thread:
# the game stopped. So it is done where the controllers are read, by the game's own thread, as leaving a hint movie is.
patch("projects/nsmbw/native/nsmbw_practice.cpp", os.path.join(port, "projects/nsmbw/native/nsmbw_practice.cpp"),
    ("    if (g_restartRequested) {\n        if (!inCourse) {", """}

extern "C" void NsmbwPracticeRestartIfAsked() {
    uint32_t stop = 0;
    Memory::TryRead32(kGameStopAddr, stop);
    const bool inCourse = InNormalCourse();
    if (g_restartRequested) {
        if (!inCourse) {"""))
patch("projects/nsmbw/native/nsmbw_kpad_overrides.cpp", os.path.join(port, "projects/nsmbw/native/nsmbw_kpad_overrides.cpp"),
    ("            RunMovieSkip();\n", "            RunMovieSkip();\n            NsmbwPracticeRestartIfAsked();\n"),
    ('extern "C" int32_t NsmbwOptionsMenuTakeSound();', 'extern "C" void NsmbwPracticeRestartIfAsked();       // nsmbw_practice.cpp\nextern "C" int32_t NsmbwOptionsMenuTakeSound();'))
