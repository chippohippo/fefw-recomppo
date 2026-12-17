// SPDX-License-Identifier: GPL-3.0-or-later
// The on-disk VkPipelineCache begins with VkPipelineCacheHeaderVersionOne (32 bytes): headerSize, headerVersion,
// vendorID, deviceID, pipelineCacheUUID[16]. A file shorter than that, or one whose header does not match this device,
// is data the driver must reject. Checking it here avoids handing a truncated or foreign cache (a crash mid-write, a GPU
// change) to the driver, which otherwise parses the whole blob before failing and then compiles every pipeline again.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace nxrt {

enum class PipelineCacheFile : int {
    Empty = 0,
    Ok = 1,
    Truncated = 2,
    BadVersion = 3,
    DeviceMismatch = 4,
};

inline const char* pipeline_cache_file_name(PipelineCacheFile s) {
    switch (s) {
        case PipelineCacheFile::Empty: return "empty";
        case PipelineCacheFile::Ok: return "ok";
        case PipelineCacheFile::Truncated: return "truncated";
        case PipelineCacheFile::BadVersion: return "bad version";
        case PipelineCacheFile::DeviceMismatch: return "different device";
    }
    return "unknown";
}

// `uuid` is VK_UUID_SIZE (16) bytes from VkPhysicalDeviceProperties::pipelineCacheUUID.
inline PipelineCacheFile pipeline_cache_file_status(const void* data, size_t size, uint32_t vendor, uint32_t device,
                                                    const uint8_t uuid[16]) {
    if (!data || size == 0) return PipelineCacheFile::Empty;
    if (size < 32) return PipelineCacheFile::Truncated;
    const auto* b = static_cast<const uint8_t*>(data);
    uint32_t header_size = 0, version = 0, vend = 0, dev = 0;
    std::memcpy(&header_size, b + 0, 4);
    std::memcpy(&version, b + 4, 4);
    std::memcpy(&vend, b + 8, 4);
    std::memcpy(&dev, b + 12, 4);
    // The spec struct is 32 bytes. A larger headerSize still keeps vendor, device and the UUID at these offsets;
    // a header bigger than the file, or an absurd one, is a torn write.
    if (header_size < 32 || header_size > size || header_size > 4096) return PipelineCacheFile::Truncated;
    if (version != 1) return PipelineCacheFile::BadVersion;
    if (!uuid || vend != vendor || dev != device || std::memcmp(b + 16, uuid, 16) != 0) return PipelineCacheFile::DeviceMismatch;
    return PipelineCacheFile::Ok;
}

}  // namespace nxrt
