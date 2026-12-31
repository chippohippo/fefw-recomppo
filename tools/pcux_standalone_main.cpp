// SPDX-License-Identifier: GPL-3.0-or-later
// Linux stand-in for runtime/tests/test_main.cpp: runs the pcux group without the Windows test harness.
#include "test_framework.h"

#include <cstring>
#include <set>

namespace nxtest {
std::vector<Case>& cases() {
    static std::vector<Case> v;
    return v;
}
std::vector<Child>& children() {
    static std::vector<Child> v;
    return v;
}
static thread_local int t_failures = 0;
static thread_local bool t_skipped = false;
void fail(const char* file, int line, const char* expr, const std::string& detail) {
    std::printf("    FAILED %s:%d: %s %s\n", file, line, expr, detail.c_str());
    t_failures++;
}
void skip(const char* why) { std::printf("    SKIP: %s\n", why); t_skipped = true; }
}  // namespace nxtest

int main(int argc, char** argv) {
    using namespace nxtest;
    const char* want = argc >= 2 ? argv[1] : "pcux";
    int failed = 0, ran = 0;
    for (const Case& c : cases()) {
        if (std::strcmp(c.group, want) != 0 && std::strcmp((std::string(c.group) + "." + c.name).c_str(), want) != 0) continue;
        ++ran;
        t_failures = 0;
        t_skipped = false;
        std::printf("[ RUN  ] %s.%s\n", c.group, c.name);
        c.fn();
        if (t_failures) {
            ++failed;
            std::printf("[ FAIL ] %s.%s\n", c.group, c.name);
        } else {
            std::printf("[  OK  ] %s.%s\n", c.group, c.name);
        }
    }
    if (!ran) {
        std::fprintf(stderr, "no tests matched %s\n", want);
        return 2;
    }
    std::printf("%d failed, %d ran\n", failed, ran);
    return failed ? 1 : 0;
}
