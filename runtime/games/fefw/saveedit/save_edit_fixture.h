// SPDX-License-Identifier: GPL-3.0-or-later
// A synthetic slot payload the standalone Save Editor's record walker accepts. The bytes are the fixture the
// host test checks (FNV-1a 0x4b0827e6, 1044 bytes), built the same way as that walker was checked.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace nxrt::games::fefw::saveedit {
namespace fixture {

inline void p32(std::vector<uint8_t>& b, size_t at, uint32_t v) { std::memcpy(b.data() + at, &v, 4); }
inline void p16(std::vector<uint8_t>& b, size_t at, uint16_t v) { std::memcpy(b.data() + at, &v, 2); }
inline uint32_t ptr(size_t off) { return static_cast<uint32_t>((off + 32) & 0xFFFFFFu); }
inline uint32_t fnv1_32(const char* s) {
    uint32_t h = 0x811C9DC5u;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) h = (h * 0x01000193u) ^ *p;
    return h;
}

inline std::vector<uint8_t> payload() {
    constexpr size_t kHeader = 4;
    constexpr size_t kUd = 32;
    constexpr size_t kSupN = 64;
    constexpr size_t kMap = kUd + 28;
    constexpr size_t kMapEnd = kMap + 40;
    constexpr size_t kSup = kMapEnd;
    constexpr size_t kUdEnd = kSup + kSupN * 12;
    constexpr size_t kPool = kUdEnd;
    constexpr size_t kUnit = kPool + 8;
    constexpr int kNm = 1;
    constexpr int kNc = 1;
    constexpr size_t kClassEnd = kUnit + 76 + 1 + kNm * 3 + 1 + kNc * 6;
    size_t q = (kClassEnd + 3) & ~size_t{3};
    if (q < kUnit + 80) q = kUnit + 80;
    const size_t sec = q + 8;
    const size_t item_end = sec + 4 + 8;
    const size_t skill = item_end;
    const size_t skill_end = skill + 4 + 8;
    const size_t unit_end = skill_end;
    const size_t pool_end = unit_end;
    const size_t conv = pool_end;
    size_t conv_end = conv + 4 + 1 + 2 + 2 + 7;
    while (conv_end % 4) ++conv_end;
    const size_t table = conv_end;
    const size_t end = table + 8 * 4;
    std::vector<uint8_t> b(end, 0);
    p32(b, 0, (4u << 24) | ptr(table));
    p32(b, kHeader, ptr(kUd));
    b[12] = 15;
    b[13] = 2;
    b[14] = 0;
    b[15] = 1;
    p32(b, kUd, ptr(kUdEnd));
    b[kUd + 4] = 23;
    b[kUd + 5] = 1;
    b[kUd + 6] = 1;
    b[kUd + 7] = 3;
    b[kUd + 8] = 1;
    b[kUd + 9] = 12;
    p32(b, kUd + 10, 123456);
    p32(b, kUd + 14, 4000);
    b[kUd + 18] = 1;
    p32(b, kUd + 19, 7);
    for (size_t i = kUd + 23; i < kMap; ++i) b[i] = 0xFF;
    p32(b, kMap, ptr(kMapEnd));
    b[kMap + 4] = 0;
    p16(b, kMap + 5, 6);
    size_t fi = kMap + 7;
    for (uint32_t i = 0; i < 6; ++i) {
        p32(b, fi, 0xB1000000u + i);
        b[fi + 4] = static_cast<uint8_t>(i + 1);
        fi += 5;
    }
    for (uint32_t i = 0; i < kSupN; ++i) {
        const size_t off = kSup + static_cast<size_t>(i) * 12;
        p32(b, off, 0xA0000000u + i);
        p32(b, off + 4, std::min(3200u, 10u * i));
        p32(b, off + 8, 0x01000001u);
    }
    p32(b, kPool, ptr(pool_end));
    b[kPool + 4] = 0xFF;
    b[kPool + 5] = 0xFF;
    p16(b, kPool + 6, 1);
    p32(b, kUnit, ptr(unit_end));
    p16(b, kUnit + 4, 36);
    p32(b, kUnit + 10, 0x0D1E7C01u);
    p32(b, kUnit + 14, 0x0C1A5501u);
    const int16_t gains[9] = {2, 3, 1, 4, 5, 0, 2, 1, 6};
    for (int i = 0; i < 9; ++i) {
        uint16_t bits = 0;
        std::memcpy(&bits, &gains[i], 2);
        p16(b, kUnit + 37 + static_cast<size_t>(i) * 2, bits);
    }
    b[kUnit + 59] = 7;
    p16(b, kUnit + 60, 640);
    p16(b, kUnit + 64, 48);
    p32(b, kUnit + 72, ptr(q));
    b[kUnit + 76] = 1;
    b[kUnit + 77] = 0;
    p16(b, kUnit + 78, 100);
    b[kUnit + 80] = 1;
    p32(b, kUnit + 81, 0x0C1A5501u);
    b[kUnit + 85] = 10;
    b[kUnit + 86] = 4;
    for (size_t i = kClassEnd; i < q; ++i) b[i] = 0xA5;
    p32(b, q, 0xFFFFFFFFu);
    p32(b, sec, ptr(item_end));
    b[sec + 4] = 0;
    b[sec + 5] = 1;
    b[sec + 6] = 0;
    b[sec + 7] = 0x41;
    p32(b, sec + 8, 0x11111111u);
    p32(b, skill, ptr(skill_end));
    b[skill + 4] = 0;
    p16(b, skill + 5, 1);
    b[skill + 7] = 0x43;
    p32(b, skill + 8, 0x44444444u);
    p32(b, conv, ptr(conv_end));
    b[conv + 4] = 1;
    p16(b, conv + 5, 2);
    p16(b, conv + 7, 0);
    p16(b, conv + 9, 3);
    b[conv + 11] = 0x41;
    p32(b, conv + 12, 0x22222222u);
    const char* names[] = {"Header", "GameUserData", "UnitPool", "Transporter"};
    const size_t starts[] = {kHeader, kUd, kPool, conv};
    for (int i = 0; i < 4; ++i) {
        p32(b, table + static_cast<size_t>(i) * 8, fnv1_32(names[i]));
        p32(b, table + static_cast<size_t>(i) * 8 + 4, ptr(starts[i]));
    }
    return b;
}

inline uint32_t fnv1a(const std::vector<uint8_t>& b) {
    uint32_t h = 0x811C9DC5u;
    for (uint8_t c : b) h = (h ^ c) * 0x01000193u;
    return h;
}

}  // namespace fixture
}  // namespace nxrt::games::fefw::saveedit
