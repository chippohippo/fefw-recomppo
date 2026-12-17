// SPDX-License-Identifier: GPL-3.0-or-later
// Safe freeze recovery: a pause or guest mutex whose owner thread has already exited.
#include "test_framework.h"

#include "nxrt/abi.h"
#include "nxrt/dispatch.h"
#include "nxrt/kernel.h"
#include "nxrt/memory.h"
#include "nxrt/svc.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

NXTEST_GROUP(recover)

namespace ks = nxrt::kernel;

namespace {

constexpr uint32_t kWaitMask = ks::kHandleWaitMask;
constexpr uint64_t kEntryAddr = 0x7100ee1000ull;
constexpr uint64_t kStackTop = 0x7C00ee0000ull;

uint64_t addr_of(const void* p) { return reinterpret_cast<uint64_t>(p); }

uint32_t load_word(const uint32_t* p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }
bool cas_word(uint32_t* p, uint32_t expected, uint32_t desired) {
    return __atomic_compare_exchange_n(p, &expected, desired, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

uint32_t my_tag() {
    if (ks::KThread* t = ks::current_thread()) return t->handle;
    return 1;
}

struct GMutex {
    alignas(4) uint32_t word = 0;
};

std::atomic<int> g_guest_errors{0};

void mutex_lock(GMutex& m) {
    const uint32_t tag = my_tag();
    const uint64_t a = addr_of(&m.word);
    for (;;) {
        uint32_t cur = load_word(&m.word);
        if (cur == 0) {
            if (cas_word(&m.word, 0, tag)) return;
            continue;
        }
        if ((cur & ~kWaitMask) == tag) return;
        if (!(cur & kWaitMask)) {
            if (!cas_word(&m.word, cur, cur | kWaitMask)) continue;
            cur |= kWaitMask;
        }
        if (ks::arbitrate_lock(cur & ~kWaitMask, a, tag) != ks::kOk) g_guest_errors++;
    }
}

std::deque<std::unique_ptr<std::function<void()>>> g_bodies;

void guest_entry(::Ctx* c) { (*reinterpret_cast<std::function<void()>*>(nxrt::reg(c, 0)))(); }

DWORD g_saved_class = 0;

void begin() {
    if (!g_saved_class) {
        g_saved_class = GetPriorityClass(GetCurrentProcess());
        SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    }
    ks::kernel_reset();
    g_bodies.clear();
    nxrt::fn_clear();
    nxrt::svc_init();
    nxrt::mem::shutdown();
    CHECK(nxrt::mem::init());
    nxrt::fn_register(kEntryAddr, guest_entry);
    g_guest_errors = 0;
}

void end() {
    ks::kernel_reset();
    g_bodies.clear();
    ks::set_paused(false);
    if (g_saved_class) {
        SetPriorityClass(GetCurrentProcess(), g_saved_class);
        g_saved_class = 0;
    }
}

uint32_t guest_spawn(std::function<void()> body) {
    g_bodies.push_back(std::make_unique<std::function<void()>>(std::move(body)));
    ks::ThreadParams p;
    p.entry = kEntryAddr;
    p.arg = addr_of(g_bodies.back().get());
    p.stack_top = kStackTop;
    p.prio = 44;
    p.core = 0;
    p.name = "recover";
    const uint32_t h = ks::thread_create(p);
    CHECK_MSG(h != 0, "thread_create failed");
    CHECK_MSG(ks::thread_start(h) == ks::kOk, "thread_start failed");
    return h;
}

template <class F>
bool wait_until(F pred, int ms = 5000) {
    const auto limit = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!pred()) {
        if (std::chrono::steady_clock::now() > limit) return false;
        Sleep(1);
    }
    return true;
}

}  // namespace

NXTEST(pause_stays_while_the_owner_is_alive) {
    std::atomic<DWORD> tid{0};
    std::thread owner([&] {
        tid.store(GetCurrentThreadId());
        Sleep(200);
    });
    CHECK(wait_until([&] { return tid.load() != 0; }));
    ks::set_paused(true, tid.load());
    CHECK(ks::is_paused());
    CHECK(!ks::recover_orphaned_pause());
    CHECK(ks::is_paused());
    owner.join();
    CHECK(ks::recover_orphaned_pause());
    CHECK(!ks::is_paused());

    ks::set_paused(true, GetCurrentThreadId());
    CHECK(!ks::recover_orphaned_pause());
    CHECK(ks::is_paused());
    ks::set_paused(false);

    ks::set_paused(true, 0);
    CHECK(!ks::recover_orphaned_pause());
    CHECK(ks::is_paused());
    ks::set_paused(false);
}

NXTEST(no_orphaned_mutex_is_a_quiet_zero) {
    std::string note;
    CHECK_EQ(ks::recover_orphaned_mutexes(&note), 0);
    CHECK(note.find("none") != std::string::npos);
    CHECK_EQ(ks::recover_orphaned_mutexes(nullptr), 0);
}

NXTEST(exited_owner_hands_the_mutex_to_the_waiter) {
    begin();
    struct Guard {
        ~Guard() { end(); }
    } guard;
    // Shared with the guest threads, so it outlives this function's other locals until end() joins them.
    struct State {
        GMutex mutex;
        std::atomic<bool> owner_ready{false};
        std::atomic<bool> owner_leave{false};
        std::atomic<bool> waiter_done{false};
        std::atomic<int> handed{0};
        std::atomic<int> owner_err{0};
    };
    auto st = std::make_shared<State>();
    const uint32_t owner = guest_spawn([st] {
        const uint32_t tag = my_tag();
        if (!cas_word(&st->mutex.word, 0, tag)) st->owner_err = 1;
        st->owner_ready = true;
        while (!st->owner_leave.load()) Sleep(1);
        // Return still holding the mutex: the waiter must not stay blocked after this thread exits.
    });
    CHECK(wait_until([&] { return st->owner_ready.load(); }));
    CHECK_EQ(st->owner_err.load(), 0);
    const uint32_t waiter = guest_spawn([st] {
        mutex_lock(st->mutex);
        st->waiter_done = true;
    });
    CHECK(wait_until([&] { return (load_word(&st->mutex.word) & kWaitMask) != 0; }));
    st->owner_leave = true;
    CHECK_MSG(ks::thread_join(owner, 5000), "owner thread did not exit");
    const bool woke = wait_until([&] {
        const int n = ks::recover_orphaned_mutexes(nullptr);
        if (n > 0) st->handed.store(n);
        return st->waiter_done.load();
    });
    if (!woke) {
        if (auto t = ks::handle_as<ks::KThread>(waiter); t && t->host_handle)
            TerminateThread(static_cast<HANDLE>(t->host_handle), 1);
    }
    CHECK_MSG(woke, "waiter did not take the mutex after the owner exited");
    if (woke) CHECK_MSG(ks::thread_join(waiter, 5000), "waiter did not finish after recovery");
    CHECK(st->handed.load() > 0);
    CHECK_EQ(g_guest_errors.load(), 0);
    (void)guard;
}
