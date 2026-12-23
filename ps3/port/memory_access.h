// PS3 version: the game's memory is at its own addresses and in its own byte order.
#pragma once
#include "memory.h"
#include <cstddef>
#include <cstdint>
#include <cstring>
extern "C" {
void GX_HLE_FIFO_WriteFloat(float val);
void GX_HLE_FIFO_Write32(uint32_t val);
void GX_HLE_FIFO_Write16(uint16_t val);
void GX_HLE_FIFO_Write8(uint8_t val);
void GX_HLE_FIFO_WriteBurst(const uint8_t* data, uint32_t sizeBytes);
}
namespace MemoryInline {
constexpr bool IsMmioAddress(uint32_t a) { return a >= 0xCC000000u && a < 0xCE000000u; }
constexpr bool IsGpuFifoAddress(uint32_t a) { return a >= 0xCC008000u && a < 0xCC008100u; }
constexpr uint32_t LOCKED_CACHE = 0x93FF0000u;  // ps3/src/game_image.h: stands for the Wii's 0xE0000000
constexpr bool InLockedCache(uint32_t a, size_t n) { return ((a & 0xFFFF0000u) == 0xE0000000u || (a & 0xFFFF0000u) == LOCKED_CACHE) && (a & 0xFFFFu) + n <= 0x4000u; }
inline bool Mapped(uint32_t a, size_t n) {
    if (InLockedCache(a, n)) return true;
    const uint32_t o = a & 0x1FFFFFFFu, top = a >> 29;
    if (top != 4 && top != 6) return false;
    return o < 0x10000000u ? o + n <= Memory::kMem1Size : o - 0x10000000u + n <= Memory::kMem2Size;
}
inline uint8_t* GetPointerFast(uint32_t a, size_t n) { return !Mapped(a, n) ? nullptr : reinterpret_cast<uint8_t*>(uintptr_t(InLockedCache(a, n) ? LOCKED_CACHE | (a & 0x3FFFu) : a & ~0x40000000u)); }
inline bool TryGetPointerFast(uint32_t a, size_t n, uint8_t*& p) { return (p = GetPointerFast(a, n)) != nullptr; }
inline bool TryGetWritablePointerFast(uint32_t a, size_t n, uint8_t*& p) { return TryGetPointerFast(a, n, p); }
inline constexpr uint32_t kPageShift = 20, kPageSize = 1u << kPageShift, kPageCount = 1u << (32 - kPageShift), kMaxFastScalarSize = 8;
inline uint8_t* At(uint32_t a) { return reinterpret_cast<uint8_t*>(uintptr_t(a)); }
template <typename T> inline T Get(const void* p) { T v; std::memcpy(&v, p, sizeof v); return v; }
template <typename T> inline void Put(void* p, T v) { std::memcpy(p, &v, sizeof v); }
template <typename T> inline T MaybeByteSwap(T v) { return v; }
inline uint16_t ByteSwap16(uint16_t v) { return v; }
inline uint32_t ByteSwap32(uint32_t v) { return v; }
inline float Single(double v) { return static_cast<float>(v); }
inline uint32_t Bits(float v) { return Get<uint32_t>(&v); }
// Hardware addresses: the graphics FIFO goes to the renderer, the rest has nothing behind it here.
uint32_t HardwareRead(uint32_t address, uint32_t size);
void HardwareWrite(uint32_t address, uint32_t value, uint32_t size);
template <typename T> inline T Load(uint32_t a) {
    if (IsMmioAddress(a)) return static_cast<T>(HardwareRead(a, sizeof(T)));
    return Get<T>(At(a));
}
template <typename T> inline void Store(uint32_t a, T v) {
    if (IsMmioAddress(a)) { HardwareWrite(a, static_cast<uint32_t>(v), sizeof(T)); return; }
    Put<T>(At(a), v);
}
inline uint8_t FlatRead8(uint32_t a) { return Load<uint8_t>(a); }
inline uint16_t FlatRead16(uint32_t a) { return Load<uint16_t>(a); }
inline uint32_t FlatRead32(uint32_t a) { return Load<uint32_t>(a); }
inline float FlatReadFloat32(uint32_t a) { return Get<float>(At(a)); }
inline double FlatReadFloat64(uint32_t a) { return Get<double>(At(a)); }
template <typename T> inline T FlatRead(uint32_t a) { return Load<T>(a); }
inline void FlatWrite8(uint32_t a, uint8_t v) { Store(a, v); }
inline void FlatWrite16(uint32_t a, uint16_t v) { Store(a, v); }
inline void FlatWrite32(uint32_t a, uint32_t v) { Store(a, v); }
inline void FlatWriteFloat32(uint32_t a, double v) { if (IsMmioAddress(a)) HardwareWrite(a, Bits(Single(v)), 4); else Put(At(a), Single(v)); }
inline void FlatWriteFloat64(uint32_t a, double v) { Put(At(a), v); }
inline void FlatWriteRam8(uint32_t a, uint8_t v) { Put(At(a), v); }
inline void FlatWriteRam16(uint32_t a, uint16_t v) { Put(At(a), v); }
inline void FlatWriteRam32(uint32_t a, uint32_t v) { Put(At(a), v); }
inline void FlatWriteRamFloat32(uint32_t a, double v) { Put(At(a), Single(v)); }
inline void FlatWriteRamFloat64(uint32_t a, double v) { Put(At(a), v); }
inline uint8_t* ResolveRangeHost(uint32_t base, int32_t least, uint32_t, bool, bool) { return At(base + uint32_t(least)); }
struct ResolvedLoadPair { uint32_t first = 0, second = 0; bool valid = false; };
inline uint8_t ReadResolved8(uint8_t* r, uint32_t o, uint32_t) { return r[o]; }
inline uint16_t ReadResolved16(uint8_t* r, uint32_t o, uint32_t) { return Get<uint16_t>(r + o); }
inline uint32_t ReadResolved32(uint8_t* r, uint32_t o, uint32_t) { return Get<uint32_t>(r + o); }
inline float ReadResolvedFloat32(uint8_t* r, uint32_t o, uint32_t) { return Get<float>(r + o); }
inline double ReadResolvedFloat64(uint8_t* r, uint32_t o, uint32_t) { return Get<double>(r + o); }
inline ResolvedLoadPair ReadResolvedPair32(uint8_t* r, uint32_t o) { return {Get<uint32_t>(r + o), Get<uint32_t>(r + o + 4), true}; }
inline void WriteResolved8(uint8_t* r, uint32_t o, uint32_t, uint8_t v) { r[o] = v; }
inline void WriteResolved16(uint8_t* r, uint32_t o, uint32_t, uint16_t v) { Put(r + o, v); }
inline void WriteResolved32(uint8_t* r, uint32_t o, uint32_t, uint32_t v) { Put(r + o, v); }
inline void WriteResolvedFloat32(uint8_t* r, uint32_t o, uint32_t, double v) { Put(r + o, Single(v)); }
inline void WriteResolvedFloat64(uint8_t* r, uint32_t o, uint32_t, double v) { Put(r + o, v); }
inline bool WriteResolvedPair32(uint8_t* r, uint32_t o, uint64_t v) { Put(r + o, v); return true; }
template <typename T> inline bool TryReadGuestScalar(uint32_t a, T& v) { uint8_t* p = GetPointerFast(a, sizeof(T)); if (!p) return false; v = Get<T>(p); return true; }
template <typename T> inline bool TryReadMappedScalar(uint32_t a, T& v) { return TryReadGuestScalar(a, v); }
template <typename T> inline bool TryWriteGuestScalar(uint32_t a, T v) { uint8_t* p = GetPointerFast(a, sizeof(T)); if (!p) return false; Put(p, v); return true; }
inline bool ResolveDeferredReads(uint32_t, size_t) { return true; }
}
