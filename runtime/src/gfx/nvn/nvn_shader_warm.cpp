// SPDX-License-Identifier: GPL-3.0-or-later
// Optional boot warm of recorded pipelines and of the shaders named by shader_order.txt. See nvn_shader_warm.h.
#include "nvn_shader_warm.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_set>
#include <thread>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/game.h"
#include "nxrt/log.h"
#include "nxrt/nvn_backend.h"
#include "nxrt/overlay.h"
#include "nxrt/platform.h"
#include "nvn_gpu.h"
#include "nvn_gpu_internal.h"
#include "nvn_pipeline.h"
#include "nvn_shaders.h"

namespace nxrt::nvn::be::gpu {
namespace {

constexpr const char* kTag = "nvn.warm";

std::atomic<bool> g_boot_running{false};

uint32_t read_u32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

void write_u32_le(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
    p[2] = static_cast<uint8_t>(v >> 16);
    p[3] = static_cast<uint8_t>(v >> 24);
}

std::string hex_uuid(const uint8_t uuid[16]) {
    char b[40];
    for (int i = 0; i < 16; ++i) std::snprintf(b + 2 * i, 3, "%02x", uuid[i]);
    return b;
}

bool parse_hex_uuid(const std::string& hex, uint8_t uuid[16]) {
    if (hex.size() != 32) return false;
    for (int i = 0; i < 16; ++i) {
        unsigned v = 0;
        if (std::sscanf(hex.c_str() + 2 * i, "%02x", &v) != 1) return false;
        uuid[i] = static_cast<uint8_t>(v);
    }
    return true;
}

PipelineCacheGpu current_gpu() {
    PipelineCacheGpu g;
    if (!active()) return g;
    const VkPhysicalDeviceProperties& p = device().properties();
    g.vendor_id = p.vendorID;
    g.device_id = p.deviceID;
    g.driver_version = p.driverVersion;
    std::memcpy(g.uuid, p.pipelineCacheUUID, 16);
    g.device_name = p.deviceName;
    return g;
}

size_t pending_work() {
    const PrewarmStats p = prewarm_stats();
    const GplStats g = gpl_stats();
    const uint64_t prewarm_left = p.queued > p.built + p.failed ? p.queued - p.built - p.failed : 0;
    return static_cast<size_t>(prewarm_left + g.jobs_pending);
}

void pump_window() {
    if (platform::has_window()) platform::pump_events();
}

}  // namespace

bool read_pipeline_cache_header(const std::string& path, PipelineCacheHeader* out) {
    if (!out || path.empty()) return false;
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    uint8_t b[32];
    f.read(reinterpret_cast<char*>(b), 32);
    if (f.gcount() != 32) return false;
    out->header_length = read_u32_le(b);
    out->header_version = read_u32_le(b + 4);
    out->vendor_id = read_u32_le(b + 8);
    out->device_id = read_u32_le(b + 12);
    std::memcpy(out->uuid, b + 16, 16);
    return out->header_length >= 32 && out->header_version == 1;
}

bool pipeline_cache_header_matches(const PipelineCacheHeader& h, uint32_t vendor_id, uint32_t device_id, const uint8_t uuid[16]) {
    return h.vendor_id == vendor_id && h.device_id == device_id && std::memcmp(h.uuid, uuid, 16) == 0;
}

std::vector<std::string> parse_shader_order_text(const std::string& text) {
    std::vector<std::string> out;
    std::unordered_set<std::string> seen;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string h = text.substr(pos, nl - pos);
        if (!h.empty() && h.back() == '\r') h.pop_back();
        if (!h.empty() && seen.insert(h).second) out.push_back(std::move(h));
        pos = nl + 1;
    }
    return out;
}

std::vector<std::string> read_shader_order_file(const std::string& path) {
    if (path.empty()) return {};
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return parse_shader_order_text(text);
}

std::string pipeline_cache_gpu_path(const std::string& cache_path) {
    if (cache_path.empty()) return {};
    return cache_path + ".gpu";
}

bool write_pipeline_cache_gpu(const std::string& cache_path, const PipelineCacheGpu& gpu) {
    const std::string path = pipeline_cache_gpu_path(cache_path);
    if (path.empty()) return false;
    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;
    f << "vendor=" << gpu.vendor_id << "\n";
    f << "device=" << gpu.device_id << "\n";
    f << "driver=" << gpu.driver_version << "\n";
    f << "uuid=" << hex_uuid(gpu.uuid) << "\n";
    f << "name=" << gpu.device_name << "\n";
    return static_cast<bool>(f);
}

bool read_pipeline_cache_gpu(const std::string& cache_path, PipelineCacheGpu* out) {
    if (!out) return false;
    std::ifstream f(pipeline_cache_gpu_path(cache_path));
    if (!f) return false;
    PipelineCacheGpu g;
    std::string line;
    bool uuid_ok = false;
    while (std::getline(f, line)) {
        while (!line.empty() && line.back() == '\r') line.pop_back();
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "vendor") g.vendor_id = static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 10));
        else if (k == "device") g.device_id = static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 10));
        else if (k == "driver") g.driver_version = static_cast<uint32_t>(std::strtoul(v.c_str(), nullptr, 10));
        else if (k == "uuid") uuid_ok = parse_hex_uuid(v, g.uuid);
        else if (k == "name") g.device_name = v;
    }
    if (!uuid_ok) return false;
    *out = std::move(g);
    return true;
}

bool shader_warm_skip_loading() {
    static const bool on = config_get_bool("nvn", "shader_skip_loading", false);
    return on;
}

bool shader_warm_note_enabled() {
    if (g_boot_running.load(std::memory_order_relaxed)) return true;
    static const bool progress = config_get_bool("nvn", "shader_compile_progress", false);
    static const bool note = config_get_bool("nvn", "compile_note", false);
    return progress || note;
}

void shader_warm_note_cache_saved() {
    if (!active()) return;
    const std::string cache = config_get_str("nvn", "pipeline_cache", "pipeline_cache.bin");
    if (cache.empty()) return;
    write_pipeline_cache_gpu(cache, current_gpu());
}

void shader_warm_boot() {
    if (!config_get_bool("nvn", "shader_boot_warm", false)) return;
    if (!backend_installed() || !active()) {
        NXLOG_W(kTag, "shader boot warm: the graphics back end is not running");
        return;
    }

    const auto t0 = std::chrono::steady_clock::now();
    g_boot_running.store(true, std::memory_order_relaxed);

    const std::string cache_path = config_get_str("nvn", "pipeline_cache", "pipeline_cache.bin");
    const PipelineCacheGpu now = current_gpu();
    PipelineCacheHeader header;
    const bool have_header = read_pipeline_cache_header(cache_path, &header);
    const bool header_match = have_header && pipeline_cache_header_matches(header, now.vendor_id, now.device_id, now.uuid);
    PipelineCacheGpu sidecar;
    const bool have_sidecar = read_pipeline_cache_gpu(cache_path, &sidecar);
    const bool sidecar_match = have_sidecar && sidecar.vendor_id == now.vendor_id && sidecar.device_id == now.device_id &&
                               sidecar.driver_version == now.driver_version && std::memcmp(sidecar.uuid, now.uuid, 16) == 0;
    const bool cold = !have_header || !header_match;
    if (cold) {
        NXLOG_I(kTag, "shader boot warm: pipeline cache is cold for this GPU (%s%s)", now.device_name.c_str(),
                have_header ? ", cache header is for another GPU or driver" : ", no cache file");
    } else if (have_sidecar && !sidecar_match) {
        NXLOG_I(kTag, "shader boot warm: pipeline cache sidecar names %s, this GPU is %s", sidecar.device_name.c_str(),
                now.device_name.c_str());
    } else {
        NXLOG_I(kTag, "shader boot warm: pipeline cache matches %s", now.device_name.c_str());
    }

    prewarm_init();
    gpl_active();   // start the pipeline-library threads when the GPU has VK_EXT_graphics_pipeline_library

    // Warm shader modules from shader_order.txt: the SPIR-V preload already reads the words; creating the Vulkan modules
    // here keeps that off the game thread when the game first sets those programs.
    const std::string order_path = config_get_str("nvn", "shader_order", "shader_order.txt");
    std::vector<std::string> order = shader_cache().is_open() ? shader_cache().order_hashes() : read_shader_order_file(order_path);
    const int64_t shader_cap = config_get_int("nvn", "shader_boot_warm_shaders", 0);
    if (shader_cap > 0 && static_cast<int64_t>(order.size()) > shader_cap) order.resize(static_cast<size_t>(shader_cap));

    uint64_t modules_made = 0, modules_missing = 0;
    const auto t_mod = std::chrono::steady_clock::now();
    if (shader_cache().is_open()) {
        for (const std::string& hash : order) {
            const ShaderInfo* stub = shader_cache().load_stub(hash);
            if (!stub) {
                ++modules_missing;
                continue;
            }
            if (shader_module(stub)) ++modules_made;
            else ++modules_missing;
        }
    }
    const double module_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_mod).count();
    NXLOG_I(kTag, "shader boot warm: %llu modules from %s in %.3f s (%llu missing)", static_cast<unsigned long long>(modules_made),
            order_path.c_str(), module_s, static_cast<unsigned long long>(modules_missing));

    const int64_t wait_ms = std::max<int64_t>(0, config_get_int("nvn", "shader_boot_warm_ms", 8000));
    const char* title = game::info().title && game::info().title[0] ? game::info().title : "nxrt";
    const size_t start_pending = pending_work();
    gfx::set_shader_backlog(static_cast<int>(start_pending));
    if (wait_ms > 0 && start_pending > 0) {
        const auto deadline = t0 + std::chrono::milliseconds(wait_ms);
        size_t last_logged = static_cast<size_t>(-1);
        while (std::chrono::steady_clock::now() < deadline) {
            const size_t left = pending_work();
            gfx::set_shader_backlog(static_cast<int>(left));
            if (platform::has_window()) {
                char buf[160];
                std::snprintf(buf, sizeof buf, "%s — preparing shaders (%zu left)", title, left);
                platform::set_window_title(buf);
            }
            if (left != last_logged) {
                NXLOG_I(kTag, "shader boot warm: %zu compiles left", left);
                last_logged = left;
            }
            if (left == 0) break;
            pump_window();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        if (platform::has_window()) platform::set_window_title(title);
    }

    const PrewarmStats st = prewarm_stats();
    const GplStats gs = gpl_stats();
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const size_t left = pending_work();
    gfx::set_shader_backlog(static_cast<int>(left));
    NXLOG_I(kTag,
            "shader boot warm: done in %.3f s; keys loaded %llu, built ahead %llu, failed %llu; library jobs pending %llu; "
            "%zu still queued; wait cap %lld ms; cache %s",
            seconds, static_cast<unsigned long long>(st.loaded), static_cast<unsigned long long>(st.built),
            static_cast<unsigned long long>(st.failed), static_cast<unsigned long long>(gs.jobs_pending), left,
            static_cast<long long>(wait_ms), cold ? "cold" : "warm");
    g_boot_running.store(false, std::memory_order_relaxed);
}

}  // namespace nxrt::nvn::be::gpu
