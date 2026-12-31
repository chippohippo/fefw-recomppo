// SPDX-License-Identifier: GPL-3.0-or-later
// Shader and pipeline boot-warm helpers (src/gfx/nvn/nvn_shader_warm.cpp): order-file parse, pipeline-cache header match,
// GPU sidecar, and the default-off skip/progress keys. No GPU is required.
#include "test_framework.h"

#include "../src/gfx/nvn/nvn_shader_warm.h"
#include "nxrt/config.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

NXTEST_GROUP(shader_warm)

namespace {

namespace fs = std::filesystem;
namespace warm = nxrt::nvn::be::gpu;

struct TempDir {
    fs::path path;
    TempDir() {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / ("nxrt_shader_warm_" + std::to_string(stamp));
        std::error_code ec;
        fs::create_directories(path, ec);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write_header(const fs::path& path, uint32_t vendor, uint32_t device, const uint8_t uuid[16]) {
    uint8_t b[32] = {};
    auto put = [&](int off, uint32_t v) {
        b[off] = static_cast<uint8_t>(v);
        b[off + 1] = static_cast<uint8_t>(v >> 8);
        b[off + 2] = static_cast<uint8_t>(v >> 16);
        b[off + 3] = static_cast<uint8_t>(v >> 24);
    };
    put(0, 32);
    put(4, 1);
    put(8, vendor);
    put(12, device);
    std::memcpy(b + 16, uuid, 16);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<char*>(b), 32);
}

}  // namespace

NXTEST(order_parse_keeps_first_and_drops_blank) {
    const auto hashes = warm::parse_shader_order_text("aaa\r\n\nbbb\naaa\nccc\n");
    CHECK_EQ(hashes.size(), 3u);
    CHECK(hashes[0] == "aaa");
    CHECK(hashes[1] == "bbb");
    CHECK(hashes[2] == "ccc");
}

NXTEST(cache_header_match_and_mismatch) {
    TempDir td;
    uint8_t uuid_a[16], uuid_b[16];
    for (int i = 0; i < 16; ++i) {
        uuid_a[i] = static_cast<uint8_t>(i);
        uuid_b[i] = static_cast<uint8_t>(i + 1);
    }
    const fs::path cache = td.path / "pipeline_cache.bin";
    write_header(cache, 0x10de, 0x2684, uuid_a);

    warm::PipelineCacheHeader h;
    CHECK(warm::read_pipeline_cache_header(cache.string(), &h));
    CHECK_EQ(h.vendor_id, 0x10deu);
    CHECK_EQ(h.device_id, 0x2684u);
    CHECK(warm::pipeline_cache_header_matches(h, 0x10de, 0x2684, uuid_a));
    CHECK(!warm::pipeline_cache_header_matches(h, 0x10de, 0x2684, uuid_b));
    CHECK(!warm::pipeline_cache_header_matches(h, 0x1002, 0x2684, uuid_a));

    CHECK(!warm::read_pipeline_cache_header((td.path / "missing.bin").string(), &h));
}

NXTEST(gpu_sidecar_round_trip) {
    TempDir td;
    const fs::path cache = td.path / "pipeline_cache.bin";
    warm::PipelineCacheGpu g;
    g.vendor_id = 0x10de;
    g.device_id = 0x2684;
    g.driver_version = 1234;
    for (int i = 0; i < 16; ++i) g.uuid[i] = static_cast<uint8_t>(0xa0 + i);
    g.device_name = "Test GPU";
    CHECK(warm::write_pipeline_cache_gpu(cache.string(), g));
    warm::PipelineCacheGpu got;
    CHECK(warm::read_pipeline_cache_gpu(cache.string(), &got));
    CHECK_EQ(got.vendor_id, g.vendor_id);
    CHECK_EQ(got.device_id, g.device_id);
    CHECK_EQ(got.driver_version, g.driver_version);
    CHECK(std::memcmp(got.uuid, g.uuid, 16) == 0);
    CHECK(got.device_name == "Test GPU");
}

NXTEST(defaults_stay_off) {
    nxrt::config_clear();
    CHECK(!nxrt::config_get_bool("nvn", "shader_boot_warm", false));
    CHECK(!nxrt::config_get_bool("nvn", "shader_compile_progress", false));
    CHECK(!nxrt::config_get_bool("nvn", "shader_skip_loading", false));
    CHECK(!warm::shader_warm_skip_loading());
}

NXTEST(measure_order_parse_and_header_read) {
    TempDir td;
    std::string text;
    text.reserve(200000);
    for (int i = 0; i < 8000; ++i) {
        char line[32];
        std::snprintf(line, sizeof line, "%016x\n", i);
        text += line;
    }
    const fs::path order = td.path / "shader_order.txt";
    {
        std::ofstream f(order, std::ios::binary);
        f << text;
    }
    uint8_t uuid[16] = {};
    const fs::path cache = td.path / "pipeline_cache.bin";
    write_header(cache, 1, 2, uuid);

    const auto t0 = std::chrono::steady_clock::now();
    const auto hashes = warm::read_shader_order_file(order.string());
    const auto t1 = std::chrono::steady_clock::now();
    warm::PipelineCacheHeader h;
    const bool ok = warm::read_pipeline_cache_header(cache.string(), &h);
    const auto t2 = std::chrono::steady_clock::now();

    CHECK_EQ(hashes.size(), 8000u);
    CHECK(ok);
    const double parse_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const double header_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
    std::printf("    shader_warm measure: parse 8000 order hashes %.3f ms, read pipeline cache header %.3f ms\n", parse_ms, header_ms);
    CHECK(parse_ms < 500.0);
    CHECK(header_ms < 50.0);
}
