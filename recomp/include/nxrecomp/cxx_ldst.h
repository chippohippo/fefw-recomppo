// SPDX-License-Identifier: GPL-3.0-or-later
// Helpers for tier-2 code of one instruction family (see nxrecomp/lift/tier2/x_*.py). Included at the end of cxx.h.
// Byte order: the host is little-endian, so lane k of a V128 is the bytes at offset k*ES of the union's u8 view.
#pragma once
#if defined(__SSE2__) && !defined(NX_NO_SIMD)
#include <immintrin.h>
#endif
namespace nx {

// LD1..ST1 without a lane: N bytes of memory are the low N bytes of one register (upper bytes zero).
template <int N>
NX_INLINE V128 vld_n(uint64_t a) {
    V128 r = vzero();
    std::memcpy(r.u8, reinterpret_cast<const void*>(a), N);
    return r;
}

template <int N>
NX_INLINE void vst_n(uint64_t a, const V128& v) {
    std::memcpy(reinterpret_cast<void*>(a), v.u8, N);
}

// LD2..LD4 / ST2..ST4 without a lane (interleaved): element e of structure s is at a + (e*NS + s)*ES, and
// register s holds it in lane e. L lanes per register; the bytes above L*ES of each register are zero.
// The full-register shapes below are SSE deinterleaves of that same byte layout (checked against the scalar loop).
#if defined(__SSE2__) && !defined(NX_NO_SIMD)
NX_INLINE void nx_vst_i(V128& d, __m128i x) { std::memcpy(&d, &x, 16); }
NX_INLINE __m128i nx_vld_i(const V128& d) { __m128i x; std::memcpy(&x, &d, 16); return x; }
#endif
template <int NS, int ES, int L>
NX_INLINE void vld_il(V128 (&t)[4], uint64_t a) {
#if defined(__SSE2__) && !defined(NX_NO_SIMD)
    if constexpr (NS == 4 && ES == 4 && L == 4) {
        const __m128i r0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a + 0));
        const __m128i r1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a + 16));
        const __m128i r2 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a + 32));
        const __m128i r3 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a + 48));
        const __m128i u0 = _mm_unpacklo_epi32(r0, r1), u1 = _mm_unpackhi_epi32(r0, r1);
        const __m128i u2 = _mm_unpacklo_epi32(r2, r3), u3 = _mm_unpackhi_epi32(r2, r3);
        nx_vst_i(t[0], _mm_unpacklo_epi64(u0, u2));
        nx_vst_i(t[1], _mm_unpackhi_epi64(u0, u2));
        nx_vst_i(t[2], _mm_unpacklo_epi64(u1, u3));
        nx_vst_i(t[3], _mm_unpackhi_epi64(u1, u3));
        return;
    }
    if constexpr (NS == 2 && ES == 4 && L == 4) {
        const __m128 a0 = _mm_loadu_ps(reinterpret_cast<const float*>(a));
        const __m128 a1 = _mm_loadu_ps(reinterpret_cast<const float*>(a + 16));
        nx_vst_i(t[0], _mm_castps_si128(_mm_shuffle_ps(a0, a1, _MM_SHUFFLE(2, 0, 2, 0))));
        nx_vst_i(t[1], _mm_castps_si128(_mm_shuffle_ps(a0, a1, _MM_SHUFFLE(3, 1, 3, 1))));
        return;
    }
    if constexpr (NS == 2 && ES == 8 && L == 2) {
        const __m128i r0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a));
        const __m128i r1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a + 16));
        nx_vst_i(t[0], _mm_unpacklo_epi64(r0, r1));
        nx_vst_i(t[1], _mm_unpackhi_epi64(r0, r1));
        return;
    }
#endif
    for (int s = 0; s < NS; s++) t[s] = vzero();
    for (int e = 0; e < L; e++)
        for (int s = 0; s < NS; s++)
            std::memcpy(t[s].u8 + e * ES, reinterpret_cast<const void*>(a + (e * NS + s) * ES), ES);
}

template <int NS, int ES, int L>
NX_INLINE void vst_il(uint64_t a, const V128 (&t)[4]) {
#if defined(__SSE2__) && !defined(NX_NO_SIMD)
    if constexpr (NS == 4 && ES == 4 && L == 4) {
        const __m128i s0 = nx_vld_i(t[0]), s1 = nx_vld_i(t[1]), s2 = nx_vld_i(t[2]), s3 = nx_vld_i(t[3]);
        const __m128i u0 = _mm_unpacklo_epi32(s0, s1), u1 = _mm_unpackhi_epi32(s0, s1);
        const __m128i u2 = _mm_unpacklo_epi32(s2, s3), u3 = _mm_unpackhi_epi32(s2, s3);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(a + 0), _mm_unpacklo_epi64(u0, u2));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(a + 16), _mm_unpackhi_epi64(u0, u2));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(a + 32), _mm_unpacklo_epi64(u1, u3));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(a + 48), _mm_unpackhi_epi64(u1, u3));
        return;
    }
    if constexpr (NS == 2 && ES == 4 && L == 4) {
        const __m128 s0 = _mm_castsi128_ps(nx_vld_i(t[0]));
        const __m128 s1 = _mm_castsi128_ps(nx_vld_i(t[1]));
        _mm_storeu_ps(reinterpret_cast<float*>(a), _mm_unpacklo_ps(s0, s1));
        _mm_storeu_ps(reinterpret_cast<float*>(a + 16), _mm_unpackhi_ps(s0, s1));
        return;
    }
    if constexpr (NS == 2 && ES == 8 && L == 2) {
        const __m128i s0 = nx_vld_i(t[0]), s1 = nx_vld_i(t[1]);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(a), _mm_unpacklo_epi64(s0, s1));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(a + 16), _mm_unpackhi_epi64(s0, s1));
        return;
    }
#endif
    for (int e = 0; e < L; e++)
        for (int s = 0; s < NS; s++)
            std::memcpy(reinterpret_cast<void*>(a + (e * NS + s) * ES), t[s].u8 + e * ES, ES);
}

// Single-lane LDn / STn: only lane `lane` of the register changes; the other lanes are kept.
template <int ES>
NX_INLINE void vld_lane(V128& v, uint64_t a, int lane) {
    std::memcpy(v.u8 + lane * ES, reinterpret_cast<const void*>(a), ES);
}

template <int ES>
NX_INLINE void vst_lane(uint64_t a, const V128& v, int lane) {
    std::memcpy(reinterpret_cast<void*>(a), v.u8 + lane * ES, ES);
}

// LDnR: one element of ES bytes, copied into all L lanes of the register (upper bytes zero).
template <int ES, int L>
NX_INLINE V128 vld_repl(uint64_t a) {
    V128 r = vzero();
    for (int j = 0; j < L; j++) std::memcpy(r.u8 + j * ES, reinterpret_cast<const void*>(a), ES);
    return r;
}

}  // namespace nx
