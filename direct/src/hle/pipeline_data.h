#pragma once
// What ANGLE keeps of a VkPipelineCache's data (angle_vulkan.cpp).
//
// NVIDIA's driver compresses the shaders it keeps on disk (one file per name of
// an exe, so one for all Android apps) with a dictionary of 2 MB once the file
// has grown; seen from 650 shaders on. Then the data of every VkPipelineCache has
// the dictionary in it. ANGLE makes such a cache per OpenGL ES program and packs
// its data into the program's binary at the first draw: 65 ms per program
// instead of 5. A program's own pipelines are some 10 KB. Where there is a
// dictionary there is the driver's file as well, which has the pipelines, so a
// binary does without them.
//
// Tested over a fake driver (tests/hle/pipeline_data_test.cpp).

#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace axrb::hle {

// The most a binary keeps, by AXRB_DIRECT_GLES_TRIM_BINARIES: 0 leaves
// everything in, "all" nothing (for tests).
inline size_t kept_pipeline_data(const char* setting) {
    if (setting && std::strcmp(setting, "0") == 0) return SIZE_MAX;
    return setting && std::strcmp(setting, "all") == 0 ? size_t{0} : size_t{1} << 20;
}

// vkGetPipelineCacheData through the driver's. Asked for the size of more than
// `most`, it says 0, which ANGLE knows from drivers that have no such data;
// `left_out` is that size, else 0.
inline VkResult pipeline_data(PFN_vkGetPipelineCacheData driver, size_t most, VkDevice device, VkPipelineCache cache, size_t* size, void* data, size_t* left_out) {
    *left_out = 0;
    const VkResult r = driver(device, cache, size, data);
    if (r != VK_SUCCESS || data || *size <= most) return r;
    *left_out = *size;
    *size = 0;
    return r;
}

}  // namespace axrb::hle
