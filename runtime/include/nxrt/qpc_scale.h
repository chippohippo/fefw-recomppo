// SPDX-License-Identifier: GPL-3.0-or-later
// Exact conversion of a QueryPerformanceCounter reading: floor(ticks * numer / denom).
// The old form was two 64-bit divisions per call (`(v / d) * n + (v % d) * n / d`). system_tick and the frame limiter's
// now_ns run that on hot paths (CNTPCT, the limiter's spin). A constant divisor becomes one multiply-high (libdivide's
// unsigned algorithm). The result matches the old formula for every value whose product does not overflow 64 bits;
// make_qpc_scale checks a fixed set and, if any sample disagrees, apply() keeps the old divisions.
#pragma once
#include <bit>
#include <cstdint>
#include <cstring>
#if defined(_MSC_VER)
#include <intrin.h>
#endif

namespace nxrt {

inline uint64_t qpc_scale_slow(uint64_t v, uint64_t numer, uint64_t denom) {
    return (v / denom) * numer + (v % denom) * numer / denom;
}

namespace qpc_detail {

inline uint64_t mullhi(uint64_t x, uint64_t y) {
#if defined(_MSC_VER)
    // clang-cl defines __SIZEOF_INT128__, but a 128-bit divide becomes __udivti3, which the MSVC link does not provide.
    uint64_t hi = 0;
    _umul128(x, y, &hi);
    return hi;
#elif defined(__SIZEOF_INT128__)
    return static_cast<uint64_t>((static_cast<unsigned __int128>(x) * y) >> 64);
#else
    const uint64_t x0 = x & 0xffffffffull, x1 = x >> 32;
    const uint64_t y0 = y & 0xffffffffull, y1 = y >> 32;
    const uint64_t p0 = x0 * y0, p1 = x0 * y1, p2 = x1 * y0, p3 = x1 * y1;
    const uint64_t mid = (p0 >> 32) + (p1 & 0xffffffffull) + (p2 & 0xffffffffull);
    return p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
#endif
}

// (hi:lo) / d, with hi < d so the quotient fits in 64 bits. *rem receives the remainder.
inline uint64_t div128_64(uint64_t hi, uint64_t lo, uint64_t d, uint64_t* rem) {
#if defined(_MSC_VER)
    // _udiv128 requires hi < d. That holds for gen_div. The rare wide path in fast() may not, so fall through.
    if (hi < d) return _udiv128(hi, lo, d, rem);
#endif
#if defined(__SIZEOF_INT128__) && !defined(_MSC_VER)
    const unsigned __int128 n = (static_cast<unsigned __int128>(hi) << 64) | lo;
    *rem = static_cast<uint64_t>(n % d);
    return static_cast<uint64_t>(n / d);
#else
    // Restoring division. Used on Windows when hi >= d, and when the compiler has neither intrinsic.
    uint64_t q = 0, r = 0;
    for (int i = 127; i >= 0; --i) {
        const uint64_t bit = i >= 64 ? ((hi >> (i - 64)) & 1ull) : ((lo >> i) & 1ull);
        const bool carry = (r >> 63) != 0;
        r = (r << 1) | bit;
        if (carry || r >= d) {
            r -= d;
            if (i < 64) q |= 1ull << i;
        }
    }
    *rem = r;
    return q;
#endif
}

// libdivide unsigned 64 (branchful). magic == 0 means a power-of-two shift in `more`.
struct U64Div {
    uint64_t magic = 0;
    uint8_t more = 0;
};

inline U64Div gen_div(uint64_t d) {
    U64Div r;
    const int floor_log = 63 - std::countl_zero(d);
    if ((d & (d - 1)) == 0) {
        r.magic = 0;
        r.more = static_cast<uint8_t>(floor_log);
        return r;
    }
    uint64_t rem = 0;
    const uint64_t proposed = div128_64(1ull << floor_log, 0, d, &rem);
    const uint64_t e = d - rem;
    if (e < (1ull << floor_log)) {
        r.magic = proposed + 1;
        r.more = static_cast<uint8_t>(floor_log);
    } else {
        uint64_t m = proposed + proposed;
        const uint64_t twice = rem + rem;
        if (twice >= d || twice < rem) ++m;
        r.magic = m + 1;
        r.more = static_cast<uint8_t>(floor_log | 0x40);
    }
    return r;
}

inline uint64_t do_div(uint64_t n, U64Div d) {
    if (!d.magic) return n >> d.more;
    const uint64_t q = mullhi(d.magic, n);
    if (d.more & 0x40) {
        const uint64_t t = ((n - q) >> 1) + q;
        return t >> (d.more & 0x3F);
    }
    return q >> d.more;
}

inline uint64_t gcd_u64(uint64_t a, uint64_t b) {
    while (b) {
        const uint64_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

}  // namespace qpc_detail

struct QpcScale {
    uint64_t numer = 1;       // reduced
    uint64_t denom = 1;
    uint64_t orig_numer = 1;
    uint64_t orig_denom = 1;
    qpc_detail::U64Div div{};
    bool mul_only = false;    // reduced denom is 1: one multiply
    bool verified = false;

    uint64_t fast(uint64_t v) const {
        if (mul_only) return v * numer;
        const uint64_t q = qpc_detail::do_div(v, div);
        const uint64_t r = v - q * denom;
        // r < denom, so r * numer fits in 64 bits whenever denom * numer does (true for the tick and
        // nanosecond ratios). The second division uses the same magic as the first: no 128-bit divide.
        if (denom != 0 && numer <= ~uint64_t{0} / denom)
            return q * numer + qpc_detail::do_div(r * numer, div);
        uint64_t wide_rem = 0;
        const uint64_t wide_q = qpc_detail::div128_64(qpc_detail::mullhi(r, numer), r * numer, denom, &wide_rem);
        (void)wide_rem;
        return q * numer + wide_q;
    }
    uint64_t apply(uint64_t v) const {
        if (!verified) return qpc_scale_slow(v, orig_numer, orig_denom);
        return fast(v);
    }
};

// True when (v / denom) * numer would wrap, so the old formula and the exact product can disagree.
inline bool qpc_scale_overflows(uint64_t v, uint64_t numer, uint64_t denom) {
    if (!numer) return false;
    return (v / denom) > ~uint64_t{0} / numer;
}

inline QpcScale make_qpc_scale(uint64_t numer, uint64_t denom) {
    QpcScale s;
    s.orig_numer = numer;
    s.orig_denom = denom ? denom : 1;
    if (!numer || !denom) return s;
    const uint64_t g = qpc_detail::gcd_u64(numer, denom);
    s.numer = numer / g;
    s.denom = denom / g;
    s.mul_only = s.denom == 1;
    if (!s.mul_only) s.div = qpc_detail::gen_div(s.denom);
    auto agree = [&](uint64_t v) {
        if (qpc_scale_overflows(v, numer, denom)) return true;
        return s.fast(v) == qpc_scale_slow(v, numer, denom);
    };
    s.verified = true;
    for (uint64_t v = 0; v < 4096; ++v)
        if (!agree(v)) { s.verified = false; break; }
    if (s.verified) {
        const uint64_t probe[] = {denom - 1, denom, denom + 1, numer, numer + denom, 10000000ull, 19200000ull, 31250000ull,
                                  1000000000ull, 1ull << 20, 1ull << 32, (1ull << 63) - 1, ~uint64_t{0}};
        for (uint64_t v : probe)
            if (!agree(v)) { s.verified = false; break; }
    }
    return s;
}

}  // namespace nxrt
