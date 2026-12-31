// SPDX-License-Identifier: GPL-3.0-or-later
// guest_function_site: the recompiled function a host address belongs to, including after a function is replaced.
#include "test_framework.h"

#include "nxrt/abi.h"
#include "nxrt/dispatch.h"

#include <cstdint>

NXTEST_GROUP(guest_fn)

namespace {

constexpr uint64_t kGuestA = 0x7100abc000ull;
constexpr uint64_t kGuestB = 0x7100def000ull;

extern "C" __declspec(noinline) void guest_fn_body_a(::Ctx* c) { c->x[0] += 1; }
extern "C" __declspec(noinline) void guest_fn_body_b(::Ctx* c) { c->x[0] += 2; }
extern "C" __declspec(noinline) void guest_fn_body_c(::Ctx* c) { c->x[0] += 3; }

uint64_t host_of(void (*fn)(::Ctx*)) { return reinterpret_cast<uint64_t>(fn); }

}  // namespace

NXTEST(names_the_function_and_its_offset) {
    nxrt::fn_clear();
    nxrt::fn_register(kGuestA, &guest_fn_body_a);
    nxrt::fn_register(kGuestB, &guest_fn_body_b);
    const uint64_t a = host_of(&guest_fn_body_a);
    const auto at = nxrt::guest_function_site(a);
    CHECK_EQ(at.guest, kGuestA);
    CHECK_EQ(at.host_entry, a);
    CHECK_EQ(at.offset, 0ull);
    const auto inside = nxrt::guest_function_site(a + 1);
    CHECK_EQ(inside.guest, kGuestA);
    CHECK_EQ(inside.host_entry, a);
    CHECK_EQ(inside.offset, 1ull);
    CHECK_EQ(nxrt::guest_function_of(a + 1), kGuestA);
    CHECK_EQ(nxrt::guest_function_site(host_of(&guest_fn_body_b) + 4).guest, kGuestB);
    CHECK_EQ(nxrt::guest_function_site(1).guest, 0ull);
    // Far enough that a neighbour registered in this test (a few bytes away) is outside the 4 MiB window too.
    CHECK_EQ(nxrt::guest_function_site(a + 0x800000).guest, 0ull);
    nxrt::fn_clear();
}

NXTEST(replacement_updates_the_host_entry) {
    nxrt::fn_clear();
    const uint64_t a = host_of(&guest_fn_body_a);
    const uint64_t c = host_of(&guest_fn_body_c);
    nxrt::fn_register(kGuestA, &guest_fn_body_a);
    const auto before = nxrt::guest_function_site(a + 4);
    CHECK_EQ(before.guest, kGuestA);
    CHECK_EQ(before.host_entry, a);
    // Build the snapshot, then replace the function. The old index kept the previous host address.
    CHECK_EQ(nxrt::guest_function_site(a).guest, kGuestA);
    nxrt::fn_register(kGuestA, &guest_fn_body_c);
    const auto after = nxrt::guest_function_site(c + 4);
    CHECK_EQ(after.guest, kGuestA);
    CHECK_EQ(after.host_entry, c);
    CHECK_EQ(after.offset, 4ull);
    nxrt::fn_clear();
    CHECK_EQ(nxrt::guest_function_site(c + 4).guest, 0ull);
}
