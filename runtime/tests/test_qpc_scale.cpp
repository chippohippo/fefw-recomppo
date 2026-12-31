// SPDX-License-Identifier: GPL-3.0-or-later
#include "test_framework.h"

#include <cstdint>
#include <random>

#include "nxrt/qpc_scale.h"

NXTEST_GROUP(qpc_scale)

NXTEST(matches_the_split_division) {
    const uint64_t denoms[] = {1, 2, 3, 10, 25, 48, 64, 100, 1000, 10000000ull, 19200000ull, 31250000ull};
    std::mt19937_64 rng(1);
    for (uint64_t d : denoms) {
        const uint64_t nums[] = {1, d, 1000, 1000000000ull, 19200000ull, 31250000ull};
        for (uint64_t n : nums) {
            const nxrt::QpcScale s = nxrt::make_qpc_scale(n, d);
            CHECK(s.verified);
            for (int i = 0; i < 2000; i++) {
                const uint64_t v = rng();
                if (nxrt::qpc_scale_overflows(v, n, d)) continue;
                CHECK_EQ(s.fast(v), nxrt::qpc_scale_slow(v, n, d));
            }
        }
    }
    // The rates the runtime builds: nanoseconds, milliseconds, both console tick frequencies, at 10 MHz QPC.
    for (uint64_t numer : {1000ull, 1000000000ull, 19200000ull, 31250000ull}) {
        const nxrt::QpcScale s = nxrt::make_qpc_scale(numer, 10000000ull);
        CHECK(s.verified);
        for (uint64_t v = 0; v < 200000; v += 3) CHECK_EQ(s.fast(v), nxrt::qpc_scale_slow(v, numer, 10000000ull));
    }
    const nxrt::QpcScale ns = nxrt::make_qpc_scale(1000000000ull, 10000000ull);
    CHECK(ns.mul_only);
    CHECK_EQ(ns.fast(123456789ull), 123456789ull * 100);
}
