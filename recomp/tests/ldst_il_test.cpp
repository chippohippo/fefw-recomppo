// SPDX-License-Identifier: GPL-3.0-or-later
// SSE interleaved loads/stores against the scalar byte loop. Build:
// g++ -O2 -std=c++17 -msse2 -I recomp/include recomp/tests/ldst_il_test.cpp -o /tmp/ldst_test && /tmp/ldst_test
#include "nxrecomp/cxx.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>

using nx::vld_il;
using nx::vst_il;

template <int NS, int ES, int L>
void scalar_ld(V128 (&t)[4], uint64_t a) {
    for (int s = 0; s < NS; s++) t[s] = nx::vzero();
    for (int e = 0; e < L; e++)
        for (int s = 0; s < NS; s++)
            std::memcpy(t[s].u8 + e * ES, reinterpret_cast<const void*>(a + (e * NS + s) * ES), ES);
}
template <int NS, int ES, int L>
void scalar_st(uint64_t a, const V128 (&t)[4]) {
    for (int e = 0; e < L; e++)
        for (int s = 0; s < NS; s++)
            std::memcpy(reinterpret_cast<void*>(a + (e * NS + s) * ES), t[s].u8 + e * ES, ES);
}

template <int NS, int ES, int L>
int check_shape(const char* name) {
    constexpr int bytes = NS * ES * L;
    alignas(16) uint8_t mem[128];
    alignas(16) uint8_t out_s[128];
    alignas(16) uint8_t out_v[128];
    for (int i = 0; i < bytes; i++) mem[i] = static_cast<uint8_t>(i * 17 + 3);
    V128 got[4], exp[4];
    std::memset(got, 0x5a, sizeof got);
    std::memset(exp, 0x5a, sizeof exp);
    scalar_ld<NS, ES, L>(exp, reinterpret_cast<uint64_t>(mem));
    vld_il<NS, ES, L>(got, reinterpret_cast<uint64_t>(mem));
    if (std::memcmp(got, exp, sizeof got) != 0) {
        std::printf("FAIL load %s\n", name);
        return 1;
    }
    std::memset(out_s, 0x11, sizeof out_s);
    std::memset(out_v, 0x11, sizeof out_v);
    scalar_st<NS, ES, L>(reinterpret_cast<uint64_t>(out_s), exp);
    vst_il<NS, ES, L>(reinterpret_cast<uint64_t>(out_v), exp);
    if (std::memcmp(out_s, out_v, sizeof out_s) != 0) {
        std::printf("FAIL store %s\n", name);
        return 1;
    }
    return 0;
}

int main() {
    int bad = 0;
    bad += check_shape<4, 4, 4>("ld4.32 x4");
    bad += check_shape<2, 4, 4>("ld2.32 x4");
    bad += check_shape<2, 8, 2>("ld2.64 x2");
    bad += check_shape<3, 4, 2>("ld3.32 x2 scalar");
    bad += check_shape<4, 1, 8>("ld4.8 x8 scalar");

    alignas(16) uint8_t mem[64];
    for (int i = 0; i < 64; i++) mem[i] = static_cast<uint8_t>(i);
    V128 t[4];
    constexpr int N = 2000000;
    volatile uint64_t sink = 0;
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < N; i++) {
        mem[0] = static_cast<uint8_t>(i);
        scalar_ld<4, 4, 4>(t, reinterpret_cast<uint64_t>(mem));
        sink = t[0].u64[0];
    }
    auto t1 = std::chrono::steady_clock::now();
    for (int i = 0; i < N; i++) {
        mem[0] = static_cast<uint8_t>(i);
        vld_il<4, 4, 4>(t, reinterpret_cast<uint64_t>(mem));
        sink = t[0].u64[0];
    }
    auto t2 = std::chrono::steady_clock::now();
    if (sink == 1) std::printf("sink\n");
    auto ns = [](auto a, auto b) { return std::chrono::duration<double, std::nano>(b - a).count() / N; };
    std::printf("ld4.32x4: scalar %.1f ns  sse %.1f ns  %s\n", ns(t0, t1), ns(t1, t2), bad ? "FAIL" : "ok");
    return bad ? 1 : 0;
}
