// SPDX-License-Identifier: GPL-3.0-or-later
// One line of a crash or freeze stack: the host symbol, and the recompiled function the address belongs to.
#include "nxrt/diag.h"

#include <cstdio>

#include "nxrt/dispatch.h"
#include "nxrt/symbols.h"

namespace nxrt {

std::string diag_host_frame(uint64_t host_addr) {
    std::string out = symbols_describe(host_addr);
    const GuestFnSite site = guest_function_site(host_addr);
    if (!site.guest) return out;
    char b[128];
    std::snprintf(b, sizeof b, " recompiled f_%llx+0x%llx entry 0x%llx", static_cast<unsigned long long>(site.guest),
                  static_cast<unsigned long long>(site.offset), static_cast<unsigned long long>(site.host_entry));
    out += b;
    return out;
}

}  // namespace nxrt
