// SPDX-License-Identifier: GPL-3.0-or-later
// Optional shader and pipeline warm-up for a cold driver cache, especially the first run on a new GPU.
// Every path here is off until its ini key is set. The existing prewarm, pipeline libraries and skip-while-compiling
// stay as they are when these keys are off.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace nxrt::nvn::be::gpu {

// VkPipelineCache header (Vulkan 1.0, 32 bytes). False when the file is missing or shorter than a header.
struct PipelineCacheHeader {
    uint32_t header_length = 0;
    uint32_t header_version = 0;
    uint32_t vendor_id = 0;
    uint32_t device_id = 0;
    uint8_t uuid[16] = {};
};
bool read_pipeline_cache_header(const std::string& path, PipelineCacheHeader* out);
bool pipeline_cache_header_matches(const PipelineCacheHeader& h, uint32_t vendor_id, uint32_t device_id, const uint8_t uuid[16]);

// One hash per line, as shader_order.txt stores them. Blank lines and CR are dropped. Duplicates keep the first.
std::vector<std::string> parse_shader_order_text(const std::string& text);
std::vector<std::string> read_shader_order_file(const std::string& path);

// Sidecar next to pipeline_cache.bin: the GPU and driver that wrote the cache. Used to tell a new GPU from a warm one.
struct PipelineCacheGpu {
    uint32_t vendor_id = 0;
    uint32_t device_id = 0;
    uint32_t driver_version = 0;
    uint8_t uuid[16] = {};
    std::string device_name;
};
bool write_pipeline_cache_gpu(const std::string& cache_path, const PipelineCacheGpu& gpu);
bool read_pipeline_cache_gpu(const std::string& cache_path, PipelineCacheGpu* out);
std::string pipeline_cache_gpu_path(const std::string& cache_path);

// [nvn] shader_skip_loading: a draw whose pipeline is not ready is skipped even while frames are not flowing (loading).
// Off by default: a skipped loading draw can leave a hole on a one-shot loading screen.
bool shader_warm_skip_loading();

// [nvn] shader_compile_progress, or compile_note, or a boot warm that is still running.
bool shader_warm_note_enabled();

// Called at the end of play::start when the NVN back end is running. No-op unless [nvn] shader_boot_warm is on.
void shader_warm_boot();

// Writes the sidecar after a cache save. Harmless when the device is not up.
void shader_warm_note_cache_saved();

}  // namespace nxrt::nvn::be::gpu
