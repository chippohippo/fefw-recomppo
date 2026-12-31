// SPDX-License-Identifier: GPL-3.0-or-later
// The editor's packed Auto slot is the same container the boot-time save guard accepts.
#include "saveedit/save_edit.h"
#include "saveedit/save_edit_fixture.h"

#include "nxrt/game.h"
#include "test_framework.h"

NXTEST_GROUP(fefw_save)

NXTEST(save_editor_container_matches_the_autosave_guard) {
    using namespace nxrt::games::fefw::saveedit;
    std::string err;
    Save save = Save::from_payload(fixture::payload(), &err);
    REQUIRE(save.ok());
    const std::vector<uint8_t> file = save.pack(&err);
    REQUIRE(!file.empty());
    const auto cb = nxrt::game::info().save_file_readable;
    REQUIRE(cb != nullptr);
    CHECK(cb("save:account/11110000000000002222000000000000", "/000/Auto", file.data(), file.size()));
    std::vector<uint8_t> bad = file;
    bad[8] ^= 0xFF;
    CHECK(!cb("save:account/11110000000000002222000000000000", "/000/Auto", bad.data(), bad.size()));
    // The guard is only the Auto slot. Another file with the same bytes stays visible.
    CHECK(cb("save:account/11110000000000002222000000000000", "/000/Global", bad.data(), bad.size()));
    CHECK(save.player().gold == 123456u);
    CHECK(save.units().size() == 1u);
}
