// SPDX-License-Identifier: GPL-3.0-or-later
#include "test_framework.h"

#include <cstdint>
#include <cstring>
#include <vector>

#include "nxrt/pipeline_cache_file.h"

NXTEST_GROUP(pipe_cache_file)

namespace {
void put_u32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }
}

NXTEST(header_status) {
    uint8_t uuid[16];
    for (int i = 0; i < 16; i++) uuid[i] = static_cast<uint8_t>(i + 1);
    CHECK(nxrt::pipeline_cache_file_status(nullptr, 0, 0x10de, 0x2c02, uuid) == nxrt::PipelineCacheFile::Empty);

    uint8_t shortb[8] = {};
    CHECK(nxrt::pipeline_cache_file_status(shortb, sizeof shortb, 0x10de, 0x2c02, uuid) == nxrt::PipelineCacheFile::Truncated);

    std::vector<uint8_t> ok(64, 0);
    put_u32(ok.data() + 0, 32);
    put_u32(ok.data() + 4, 1);
    put_u32(ok.data() + 8, 0x10de);
    put_u32(ok.data() + 12, 0x2c02);
    std::memcpy(ok.data() + 16, uuid, 16);
    CHECK(nxrt::pipeline_cache_file_status(ok.data(), ok.size(), 0x10de, 0x2c02, uuid) == nxrt::PipelineCacheFile::Ok);

    put_u32(ok.data() + 4, 2);
    CHECK(nxrt::pipeline_cache_file_status(ok.data(), ok.size(), 0x10de, 0x2c02, uuid) == nxrt::PipelineCacheFile::BadVersion);
    put_u32(ok.data() + 4, 1);

    put_u32(ok.data() + 8, 0x1002);
    CHECK(nxrt::pipeline_cache_file_status(ok.data(), ok.size(), 0x10de, 0x2c02, uuid) == nxrt::PipelineCacheFile::DeviceMismatch);
    put_u32(ok.data() + 8, 0x10de);

    ok[16] ^= 0xff;
    CHECK(nxrt::pipeline_cache_file_status(ok.data(), ok.size(), 0x10de, 0x2c02, uuid) == nxrt::PipelineCacheFile::DeviceMismatch);
    ok[16] ^= 0xff;

    put_u32(ok.data() + 0, 128);   // header claims more bytes than the file holds
    CHECK(nxrt::pipeline_cache_file_status(ok.data(), ok.size(), 0x10de, 0x2c02, uuid) == nxrt::PipelineCacheFile::Truncated);
}
