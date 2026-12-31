// SPDX-License-Identifier: GPL-3.0-or-later
// hle_strcmp against a byte reference, including a string that ends on the last byte of a page.
// Build: g++ -O2 -std=c++17 -I recomp/include recomp/tests/hle_strcmp_fast_test.cpp -o /tmp/strcmp_test && /tmp/strcmp_test
#include "nxrecomp/cxx.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/mman.h>
#include <unistd.h>

static uint32_t ref_strcmp(const uint8_t* a, const uint8_t* b) {
    for (;; a++, b++)
        if (*a != *b || !*a) return static_cast<uint32_t>(*a) - static_cast<uint32_t>(*b);
}

static uint32_t run(const char* a, const char* b) {
    Ctx c{};
    c.x[0] = reinterpret_cast<uint64_t>(a);
    c.x[1] = reinterpret_cast<uint64_t>(b);
    nx::hle_strcmp(&c);
    return static_cast<uint32_t>(c.x[0]);
}

static int g_fail = 0;
static void check(const char* a, const char* b, const char* what) {
    const uint32_t got = run(a, b);
    const uint32_t exp = ref_strcmp(reinterpret_cast<const uint8_t*>(a), reinterpret_cast<const uint8_t*>(b));
    if (got != exp) {
        std::printf("FAIL %s got %u expected %u\n", what, got, exp);
        g_fail++;
    }
}

int main() {
    check("", "", "empty");
    check("a", "a", "one");
    check("a", "b", "diff");
    check("abc", "abd", "mid");
    check("hello", "hello!", "prefix");
    check("hello!", "hello", "longer");
    std::string long_a(200, 'x'), long_b = long_a;
    check(long_a.c_str(), long_b.c_str(), "long equal");
    long_b[199] = 'y';
    check(long_a.c_str(), long_b.c_str(), "long tail");
    long_b[199] = 'x';
    long_b[7] = 'z';
    check(long_a.c_str(), long_b.c_str(), "long at 7");
    // 0x80 bytes: the word zero-test's known false positive must not change the result.
    std::string hi(32, '\x80');
    hi.push_back(0);
    std::string hj = hi;
    hj[20] = '\x81';
    check(hi.c_str(), hj.c_str(), "high bytes");
    for (int off = 0; off < 16; off++) {
        std::string pad(static_cast<size_t>(off), 'p');
        std::string s = pad + "aligned-string-body";
        std::string t = s;
        check(s.c_str() + off, t.c_str() + off, "align");
    }

    const long pagesz = sysconf(_SC_PAGESIZE);
    uint8_t* map = static_cast<uint8_t*>(mmap(nullptr, static_cast<size_t>(pagesz * 2), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (map == MAP_FAILED) { std::perror("mmap"); return 1; }
    if (mprotect(map + pagesz, static_cast<size_t>(pagesz), PROT_NONE) != 0) { std::perror("mprotect"); return 1; }
    char* end = reinterpret_cast<char*>(map + pagesz - 3);
    std::memcpy(end, "ab", 3);
    char other[4] = {'a', 'b', 0, 0};
    check(end, other, "page end equal");
    other[1] = 'c';
    check(end, other, "page end diff");
    char* start = reinterpret_cast<char*>(map + pagesz - 64);
    std::memset(start, 'q', 63);
    start[63] = 0;
    std::string copy(start, start + 64);
    check(start, copy.c_str(), "page tail 64");

    alignas(8) char A[96];
    alignas(8) char B[96];
    std::memset(A, 'm', 64);
    A[64] = 0;
    std::memcpy(B, A, 65);
    constexpr int N = 2000000;
    Ctx c{};
    volatile uint32_t sink = 0;
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < N; i++) {
        const uint8_t *a = reinterpret_cast<const uint8_t*>(A), *b = reinterpret_cast<const uint8_t*>(B);
        for (;; a++, b++) if (*a != *b || !*a) { sink = static_cast<uint32_t>(*a) - static_cast<uint32_t>(*b); break; }
    }
    auto t1 = std::chrono::steady_clock::now();
    for (int i = 0; i < N; i++) {
        c.x[0] = reinterpret_cast<uint64_t>(A);
        c.x[1] = reinterpret_cast<uint64_t>(B);
        nx::hle_strcmp(&c);
        sink = static_cast<uint32_t>(c.x[0]);
    }
    auto t2 = std::chrono::steady_clock::now();
    auto ns = [](auto x, auto y) { return std::chrono::duration<double, std::nano>(y - x).count() / N; };
    std::printf("strcmp 64-byte: byte %.1f ns  word %.1f ns  %s\n", ns(t0, t1), ns(t1, t2), g_fail ? "FAIL" : "ok");
    return g_fail ? 1 : 0;
}
