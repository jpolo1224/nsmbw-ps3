// The port only compares these to see whether a display list changed: any good 64-bit digest does.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
inline uint64_t XXH3_64bits(const void* data, size_t n) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    auto mix = [&h](uint64_t v) { h = (h ^ v) * 0xFF51AFD7ED558CCDull; h ^= h >> 32; };
    for (; n >= 8; p += 8, n -= 8) { uint64_t v; std::memcpy(&v, p, 8); mix(v); }
    if (n) { uint64_t v = 0; std::memcpy(&v, p, n); mix(v); }
    return (h * 0xC4CEB9FE1A85EC53ull) ^ (h >> 29);
}
