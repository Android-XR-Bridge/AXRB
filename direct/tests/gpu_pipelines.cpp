// Host test of the pipelines compiled in the background (src/vk_pipelines.cpp) with this PC's drivers: a picture of 64
// cells, each drawn with a pipeline of its own, has to be the same as without it, byte for byte. More pipelines are made
// than drawn with, what they are made from is destroyed at once, and several threads record. One pipeline fails: its cell
// stays empty. The driver has seen none of them before (their constants come from the clock).
//
//   axrb-gpu-pipelines-test [exit]     exit: ends while pipelines are being compiled, as an app may
// Exits with 77 (skipped) without a driver that can say that it lacks a pipeline.

#include "vk_pipelines.h"

#include "platform/os.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace axrb;

int g_failures = 0;
void check(bool ok, const char* what, int line) {
    if (ok) return;
    ++g_failures;
    std::printf("FAIL line %d: %s\n", line, what);
}
#define CHECK(x) check((x), #x, __LINE__)
#define OK(x) do { if (const VkResult r_ = (x); r_ != VK_SUCCESS) { std::printf("%s = %d\n", #x, r_); std::exit(1); } } while (0)

// void main() { at = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1); gl_Position = the corner `at` of cell kCell of 8 x 8; }
constexpr uint32_t kVertex[] = {
    0x07230203, 0x00010000, 0x000d000a, 0x00000039, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000001, 0x4c534c47,
    0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0008000f, 0x00000000, 0x00000004, 0x6e69616d,
    0x00000000, 0x00000009, 0x0000000c, 0x0000001b, 0x00040047, 0x00000009, 0x0000001e, 0x00000000, 0x00040047, 0x0000000c,
    0x0000000b, 0x0000002a, 0x00050048, 0x00000019, 0x00000000, 0x0000000b, 0x00000000, 0x00050048, 0x00000019, 0x00000001,
    0x0000000b, 0x00000001, 0x00050048, 0x00000019, 0x00000002, 0x0000000b, 0x00000003, 0x00050048, 0x00000019, 0x00000003,
    0x0000000b, 0x00000004, 0x00030047, 0x00000019, 0x00000002, 0x00040047, 0x0000001d, 0x00000001, 0x00000001, 0x00020013,
    0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006,
    0x00000002, 0x00040020, 0x00000008, 0x00000003, 0x00000007, 0x0004003b, 0x00000008, 0x00000009, 0x00000003, 0x00040015,
    0x0000000a, 0x00000020, 0x00000001, 0x00040020, 0x0000000b, 0x00000001, 0x0000000a, 0x0004003b, 0x0000000b, 0x0000000c,
    0x00000001, 0x0004002b, 0x0000000a, 0x0000000e, 0x00000001, 0x00040017, 0x00000015, 0x00000006, 0x00000004, 0x00040015,
    0x00000016, 0x00000020, 0x00000000, 0x0004002b, 0x00000016, 0x00000017, 0x00000001, 0x0004001c, 0x00000018, 0x00000006,
    0x00000017, 0x0006001e, 0x00000019, 0x00000015, 0x00000006, 0x00000018, 0x00000018, 0x00040020, 0x0000001a, 0x00000003,
    0x00000019, 0x0004003b, 0x0000001a, 0x0000001b, 0x00000003, 0x0004002b, 0x0000000a, 0x0000001c, 0x00000000, 0x00040032,
    0x00000016, 0x0000001d, 0x00000000, 0x0004002b, 0x00000016, 0x0000001e, 0x00000008, 0x00060034, 0x00000016, 0x0000001f,
    0x00000089, 0x0000001d, 0x0000001e, 0x00060034, 0x00000016, 0x00000021, 0x00000086, 0x0000001d, 0x0000001e, 0x0004002b,
    0x00000006, 0x00000029, 0x3f800000, 0x0004002b, 0x00000006, 0x0000002c, 0x00000000, 0x00040020, 0x00000030, 0x00000003,
    0x00000015, 0x0004002b, 0x00000006, 0x00000034, 0x3e800000, 0x0005002c, 0x00000007, 0x00000035, 0x00000034, 0x00000034,
    0x0004002b, 0x00000006, 0x00000037, 0xbf800000, 0x0005002c, 0x00000007, 0x00000038, 0x00000037, 0x00000037, 0x00050036,
    0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0004003d, 0x0000000a, 0x0000000d, 0x0000000c,
    0x000500c7, 0x0000000a, 0x0000000f, 0x0000000d, 0x0000000e, 0x0004006f, 0x00000006, 0x00000010, 0x0000000f, 0x000500c3,
    0x0000000a, 0x00000012, 0x0000000d, 0x0000000e, 0x0004006f, 0x00000006, 0x00000013, 0x00000012, 0x00050050, 0x00000007,
    0x00000014, 0x00000010, 0x00000013, 0x0003003e, 0x00000009, 0x00000014, 0x00040070, 0x00000006, 0x00000020, 0x0000001f,
    0x00040070, 0x00000006, 0x00000022, 0x00000021, 0x00050050, 0x00000007, 0x00000023, 0x00000020, 0x00000022, 0x0004003d,
    0x00000007, 0x00000024, 0x00000009, 0x00050081, 0x00000007, 0x00000025, 0x00000023, 0x00000024, 0x0008000c, 0x00000007,
    0x0000002b, 0x00000001, 0x00000032, 0x00000025, 0x00000035, 0x00000038, 0x00050051, 0x00000006, 0x0000002d, 0x0000002b,
    0x00000000, 0x00050051, 0x00000006, 0x0000002e, 0x0000002b, 0x00000001, 0x00070050, 0x00000015, 0x0000002f, 0x0000002d,
    0x0000002e, 0x0000002c, 0x00000029, 0x00050041, 0x00000030, 0x00000031, 0x0000001b, 0x0000001c, 0x0003003e, 0x00000031,
    0x0000002f, 0x000100fd, 0x00010038};
// Constants kSeed and kSteps; `at` goes through kSteps steps that depend on kSeed:
//   h = h * 1664525u + 1013904223u; float a = float(h >> 24) / 255.0;
//   c = (h & 0x100u) != 0u ? fract(c * (1.5 + a) + c.yzx * a) : mix(c.zxy, sqrt(abs(c * a)), a);
constexpr uint32_t kFragment[] = {
    0x07230203, 0x00010000, 0x000d000a, 0x00000062, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000001, 0x4c534c47,
    0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0007000f, 0x00000004, 0x00000004, 0x6e69616d,
    0x00000000, 0x0000000c, 0x00000054, 0x00030010, 0x00000004, 0x00000007, 0x00040047, 0x0000000c, 0x0000001e, 0x00000000,
    0x00040047, 0x00000015, 0x00000001, 0x00000000, 0x00040047, 0x00000020, 0x00000001, 0x00000002, 0x00040047, 0x00000054,
    0x0000001e, 0x00000000, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020,
    0x00040017, 0x00000007, 0x00000006, 0x00000003, 0x00040017, 0x0000000a, 0x00000006, 0x00000002, 0x00040020, 0x0000000b,
    0x00000001, 0x0000000a, 0x0004003b, 0x0000000b, 0x0000000c, 0x00000001, 0x0004002b, 0x00000006, 0x0000000e, 0x3f000000,
    0x00040015, 0x00000012, 0x00000020, 0x00000000, 0x00040032, 0x00000012, 0x00000015, 0x00000001, 0x00040015, 0x00000016,
    0x00000020, 0x00000001, 0x0004002b, 0x00000016, 0x00000019, 0x00000000, 0x00040032, 0x00000016, 0x00000020, 0x00000001,
    0x00020014, 0x00000021, 0x0004002b, 0x00000012, 0x00000024, 0x0019660d, 0x0004002b, 0x00000012, 0x00000026, 0x3c6ef35f,
    0x0004002b, 0x00000016, 0x0000002b, 0x00000018, 0x0004002b, 0x00000012, 0x00000031, 0x00000100, 0x0004002b, 0x00000012,
    0x00000033, 0x00000000, 0x0004002b, 0x00000006, 0x00000039, 0x3fc00000, 0x0004002b, 0x00000016, 0x00000050, 0x00000001,
    0x00040017, 0x00000052, 0x00000006, 0x00000004, 0x00040020, 0x00000053, 0x00000003, 0x00000052, 0x0004003b, 0x00000053,
    0x00000054, 0x00000003, 0x0004002b, 0x00000006, 0x00000056, 0x3f400000, 0x0004002b, 0x00000006, 0x00000061, 0x3b808081,
    0x00050036, 0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0004003d, 0x0000000a, 0x0000000d,
    0x0000000c, 0x00050051, 0x00000006, 0x0000000f, 0x0000000d, 0x00000000, 0x00050051, 0x00000006, 0x00000010, 0x0000000d,
    0x00000001, 0x00060050, 0x00000007, 0x00000011, 0x0000000f, 0x00000010, 0x0000000e, 0x000200f9, 0x0000001a, 0x000200f8,
    0x0000001a, 0x000700f5, 0x00000012, 0x0000005d, 0x00000015, 0x00000005, 0x00000027, 0x0000001d, 0x000700f5, 0x00000007,
    0x0000005c, 0x00000011, 0x00000005, 0x0000005e, 0x0000001d, 0x000700f5, 0x00000016, 0x0000005b, 0x00000019, 0x00000005,
    0x00000051, 0x0000001d, 0x000500b1, 0x00000021, 0x00000022, 0x0000005b, 0x00000020, 0x000400f6, 0x0000001c, 0x0000001d,
    0x00000000, 0x000400fa, 0x00000022, 0x0000001b, 0x0000001c, 0x000200f8, 0x0000001b, 0x00050084, 0x00000012, 0x00000025,
    0x0000005d, 0x00000024, 0x00050080, 0x00000012, 0x00000027, 0x00000025, 0x00000026, 0x000500c2, 0x00000012, 0x0000002c,
    0x00000027, 0x0000002b, 0x00040070, 0x00000006, 0x0000002d, 0x0000002c, 0x00050085, 0x00000006, 0x0000002f, 0x0000002d,
    0x00000061, 0x000500c7, 0x00000012, 0x00000032, 0x00000027, 0x00000031, 0x000500ab, 0x00000021, 0x00000034, 0x00000032,
    0x00000033, 0x000300f7, 0x00000037, 0x00000000, 0x000400fa, 0x00000034, 0x00000036, 0x00000043, 0x000200f8, 0x00000036,
    0x0008000c, 0x00000006, 0x0000003b, 0x00000001, 0x00000032, 0x0000002d, 0x00000061, 0x00000039, 0x0005008e, 0x00000007,
    0x0000003c, 0x0000005c, 0x0000003b, 0x0008004f, 0x00000007, 0x0000003e, 0x0000005c, 0x0000005c, 0x00000001, 0x00000002,
    0x00000000, 0x0005008e, 0x00000007, 0x00000040, 0x0000003e, 0x0000002f, 0x00050081, 0x00000007, 0x00000041, 0x0000003c,
    0x00000040, 0x0006000c, 0x00000007, 0x00000042, 0x00000001, 0x0000000a, 0x00000041, 0x000200f9, 0x00000037, 0x000200f8,
    0x00000043, 0x0008004f, 0x00000007, 0x00000045, 0x0000005c, 0x0000005c, 0x00000002, 0x00000000, 0x00000001, 0x0005008e,
    0x00000007, 0x00000048, 0x0000005c, 0x0000002f, 0x0006000c, 0x00000007, 0x00000049, 0x00000001, 0x00000004, 0x00000048,
    0x0006000c, 0x00000007, 0x0000004a, 0x00000001, 0x0000001f, 0x00000049, 0x00060050, 0x00000007, 0x0000004c, 0x0000002f,
    0x0000002f, 0x0000002f, 0x0008000c, 0x00000007, 0x0000004d, 0x00000001, 0x0000002e, 0x00000045, 0x0000004a, 0x0000004c,
    0x000200f9, 0x00000037, 0x000200f8, 0x00000037, 0x000700f5, 0x00000007, 0x0000005e, 0x00000042, 0x00000036, 0x0000004d,
    0x00000043, 0x000200f9, 0x0000001d, 0x000200f8, 0x0000001d, 0x00050080, 0x00000016, 0x00000051, 0x0000005b, 0x00000050,
    0x000200f9, 0x0000001a, 0x000200f8, 0x0000001c, 0x00050051, 0x00000006, 0x00000057, 0x0000005c, 0x00000000, 0x00050051,
    0x00000006, 0x00000058, 0x0000005c, 0x00000001, 0x00050051, 0x00000006, 0x00000059, 0x0000005c, 0x00000002, 0x00070050,
    0x00000052, 0x0000005a, 0x00000057, 0x00000058, 0x00000059, 0x00000056, 0x0003003e, 0x00000054, 0x0000005a, 0x000100fd,
    0x00010038};

PFN_vkGetInstanceProcAddr g_gipa = nullptr;
VkInstance g_instance = VK_NULL_HANDLE;
#define VK(name) reinterpret_cast<PFN_##name>(g_gipa(g_instance, #name))

constexpr uint32_t kAcross = 8, kCells = kAcross * kAcross, kMore = 32, kCellSize = 32, kSize = kAcross * kCellSize, kThreads = 4, kFailing = 37;
std::atomic<uint32_t> g_fails{0};  // the seed of a pipeline the driver refuses

VkResult VKAPI_CALL create_or_fail(VkDevice device, VkPipelineCache cache, uint32_t count, const VkGraphicsPipelineCreateInfo* infos,
                                   const VkAllocationCallbacks* allocator, VkPipeline* out) {
    static const auto create = VK(vkCreateGraphicsPipelines);
    const auto* constants = infos->pStages[0].pSpecializationInfo;
    uint32_t seed = 0;
    if (constants) std::memcpy(&seed, constants->pData, 4);
    if (seed && seed == g_fails && !(infos->flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT)) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    return create(device, cache, count, infos, allocator, out);
}
PFN_vkVoidFunction lookup(VkInstance, const char* name) {
    if (std::strcmp(name, "vkCreateGraphicsPipelines") == 0) return reinterpret_cast<PFN_vkVoidFunction>(create_or_fail);
    return g_gipa(g_instance, name);
}

template <typename T>
uint64_t slot(T v) {
    if constexpr (std::is_null_pointer_v<T>) return 0;
    else if constexpr (std::is_pointer_v<T>) return reinterpret_cast<uint64_t>(v);
    else return static_cast<uint64_t>(v);
}

struct Gpu {
    VkPhysicalDevice physical;
    bool background, active = false;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    std::map<std::string, vkpipe::Override> overrides;

    Gpu(VkPhysicalDevice pd, uint32_t graphics, bool in_background) : physical(pd), background(in_background), family(graphics) {
        const float priority = 1;
        VkDeviceQueueCreateInfo queues{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &priority};
        VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        info.queueCreateInfoCount = 1;
        info.pQueueCreateInfos = &queues;
        vkpipe::DeviceFeatures features;
        std::vector<const char*> extensions;
        if (background) {
            vkpipe::prepare_device(g_instance, physical, info, extensions, features);
            for (const auto& [name, fn] : vkpipe::overrides()) overrides[name] = fn;
        }
        active = features.active;
        // A card may have no room for one more program. Then it does not make a plain device either.
        const VkResult made = VK(vkCreateDevice)(physical, &info, nullptr, &device);
        if (made != VK_SUCCESS && !background) return;
        OK(made);
        vkpipe::finish_device(features, VK_SUCCESS, device);
        VK(vkGetDeviceQueue)(device, family, 0, &queue);
    }
    ~Gpu() {
        if (!device) return;
        vkpipe::remove_device(device);
        VK(vkDestroyDevice)(device, nullptr);
    }

    // A command as the app calls it: ours if there is one.
    template <typename F, typename... A>
    VkResult call(F direct, const char* name, A... a) {
        const auto it = overrides.find(name);
        if (it != overrides.end()) {
            const uint64_t slots[] = {slot(a)...};
            return static_cast<VkResult>(static_cast<int64_t>(it->second(slots)));
        }
        if constexpr (std::is_void_v<decltype(direct(a...))>) return direct(a...), VK_SUCCESS;
        else return direct(a...);
    }
#define CALL(gpu, name, ...) (gpu).call(VK(name), #name, __VA_ARGS__)

    VkDeviceMemory memory(const VkMemoryRequirements& needs, VkMemoryPropertyFlags flags) {
        VkPhysicalDeviceMemoryProperties all;
        VK(vkGetPhysicalDeviceMemoryProperties)(physical, &all);
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        info.allocationSize = needs.size;
        while (info.memoryTypeIndex + 1 < all.memoryTypeCount &&
               (!(needs.memoryTypeBits >> info.memoryTypeIndex & 1) || (all.memoryTypes[info.memoryTypeIndex].propertyFlags & flags) != flags))
            ++info.memoryTypeIndex;
        VkDeviceMemory out;
        OK(VK(vkAllocateMemory)(device, &info, nullptr, &out));
        return out;
    }
};

VkPipeline make(Gpu& gpu, VkRenderPass pass, VkPipelineCache cache, uint32_t seed, uint32_t cell) {
    VkShaderModule modules[2];
    for (int i = 0; i < 2; ++i) {
        VkShaderModuleCreateInfo code{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        code.codeSize = i ? sizeof kFragment : sizeof kVertex;
        code.pCode = i ? kFragment : kVertex;
        OK(VK(vkCreateShaderModule)(gpu.device, &code, nullptr, &modules[i]));
    }
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkPipelineLayout layout;
    OK(VK(vkCreatePipelineLayout)(gpu.device, &layout_info, nullptr, &layout));
    const uint32_t values[] = {seed, cell, 20 + cell % 30};
    const VkSpecializationMapEntry entries[] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}};
    const VkSpecializationInfo constants{3, entries, sizeof values, values};
    VkPipelineShaderStageCreateInfo stages[2];
    for (int i = 0; i < 2; ++i)
        stages[i] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                     i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, modules[i], "main", &constants};
    VkPipelineVertexInputStateCreateInfo vertex{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = 15;
    blend.blendEnable = cell & 1;
    blend.srcColorBlendFactor = blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    blend.dstColorBlendFactor = blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    VkPipelineColorBlendStateCreateInfo blending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blending.attachmentCount = 1;
    blending.pAttachments = &blend;
    const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamics{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0, 2, dynamic};
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertex;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &samples;
    info.pColorBlendState = &blending;
    info.pDynamicState = &dynamics;
    info.layout = layout;
    info.renderPass = pass;
    VkPipeline out = VK_NULL_HANDLE;
    OK(CALL(gpu, vkCreateGraphicsPipelines, gpu.device, cache, 1u, &info, nullptr, &out));
    for (VkShaderModule m : modules) CALL(gpu, vkDestroyShaderModule, gpu.device, m, nullptr);
    CALL(gpu, vkDestroyPipelineLayout, gpu.device, layout, nullptr);
    return out;
}

VkRenderPass render_pass(Gpu& gpu) {
    VkAttachmentDescription color{};
    color.format = VK_FORMAT_R8G8B8A8_UNORM;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    const VkSubpassDependency after{0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0};
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, nullptr, 0, 1, &color, 1, &subpass, 1, &after};
    VkRenderPass out;
    OK(VK(vkCreateRenderPass)(gpu.device, &info, nullptr, &out));
    return out;
}

struct Picture {
    std::vector<uint8_t> pixels;
    double create_ms = 0, slowest_ms = 0, ready_ms = 0;
    int stand_ins = 0;
};

Picture draw(Gpu& gpu, uint32_t first_seed) {
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point from) { return std::chrono::duration<double, std::milli>(Clock::now() - from).count(); };
    Picture picture;
    const VkRenderPass pass = render_pass(gpu);
    VkPipelineCacheCreateInfo cache_info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    VkPipelineCache cache;
    OK(CALL(gpu, vkCreatePipelineCache, gpu.device, &cache_info, nullptr, &cache));
    std::vector<VkPipeline> pipelines;
    const auto start = Clock::now();
    for (uint32_t i = 0; i < kCells + kMore; ++i) {
        const auto one = Clock::now();
        pipelines.push_back(make(gpu, pass, cache, first_seed + i, i % kCells));
        picture.slowest_ms = std::max(picture.slowest_ms, ms(one));
        picture.stand_ins += vkpipe::is_stand_in(pipelines.back());
    }
    picture.create_ms = ms(start);
    // An app that saves its cache now must not wait for them, and gets what it asked the size of.
    size_t bytes = 0;
    OK(CALL(gpu, vkGetPipelineCacheData, gpu.device, cache, &bytes, nullptr));
    std::vector<uint8_t> data(bytes);
    OK(CALL(gpu, vkGetPipelineCacheData, gpu.device, cache, &bytes, data.data()));
    CALL(gpu, vkDestroyPipelineCache, gpu.device, cache, nullptr);
    // Half of those that are not drawn go before they are ready.
    for (uint32_t i = kCells + kMore / 2; i < kCells + kMore; ++i) CALL(gpu, vkDestroyPipeline, gpu.device, pipelines[i], nullptr);

    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R8G8B8A8_UNORM;
    image_info.extent = {kSize, kSize, 1};
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage image;
    OK(VK(vkCreateImage)(gpu.device, &image_info, nullptr, &image));
    VkMemoryRequirements needs;
    VK(vkGetImageMemoryRequirements)(gpu.device, image, &needs);
    const VkDeviceMemory image_memory = gpu.memory(needs, 0);
    OK(VK(vkBindImageMemory)(gpu.device, image, image_memory, 0));
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = image_info.format;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view;
    OK(VK(vkCreateImageView)(gpu.device, &view_info, nullptr, &view));
    VkFramebufferCreateInfo frame_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, nullptr, 0, pass, 1, &view, kSize, kSize, 1};
    VkFramebuffer frame;
    OK(VK(vkCreateFramebuffer)(gpu.device, &frame_info, nullptr, &frame));
    VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer_info.size = kSize * kSize * 4;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer;
    OK(VK(vkCreateBuffer)(gpu.device, &buffer_info, nullptr, &buffer));
    VK(vkGetBufferMemoryRequirements)(gpu.device, buffer, &needs);
    const VkDeviceMemory buffer_memory = gpu.memory(needs, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    OK(VK(vkBindBufferMemory)(gpu.device, buffer, buffer_memory, 0));

    // Each thread records a part of the cells, from the last created to the first.
    VkCommandPool pools[kThreads + 1];
    VkCommandBuffer commands[kThreads + 1];
    for (uint32_t t = 0; t <= kThreads; ++t) {
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, gpu.family};
        OK(VK(vkCreateCommandPool)(gpu.device, &pool, nullptr, &pools[t]));
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pools[t],
                                         t < kThreads ? VK_COMMAND_BUFFER_LEVEL_SECONDARY : VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        OK(VK(vkAllocateCommandBuffers)(gpu.device, &info, &commands[t]));
    }
    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < kThreads; ++t)
        threads.emplace_back([&, t] {
            const VkCommandBuffer c = commands[t];
            VkCommandBufferInheritanceInfo inherited{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
            inherited.renderPass = pass;
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT, &inherited};
            OK(VK(vkBeginCommandBuffer)(c, &begin));
            const VkViewport viewport{0, 0, kSize, kSize, 0, 1};
            const VkRect2D scissor{{0, 0}, {kSize, kSize}};
            VK(vkCmdSetViewport)(c, 0, 1, &viewport);
            VK(vkCmdSetScissor)(c, 0, 1, &scissor);
            for (uint32_t i = kCells; i-- > 0;) {
                if (i % kThreads != t) continue;
                CALL(gpu, vkCmdBindPipeline, c, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[i]);
                VK(vkCmdDraw)(c, 4, 1, 0, 0);
            }
            OK(VK(vkEndCommandBuffer)(c));
        });
    for (auto& t : threads) t.join();
    picture.ready_ms = ms(start);
    const VkCommandBuffer c = commands[kThreads];
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(VK(vkBeginCommandBuffer)(c, &begin));
    VkClearValue clear{};
    clear.color.float32[2] = 1;
    VkRenderPassBeginInfo pass_begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr, pass, frame, {{0, 0}, {kSize, kSize}}, 1, &clear};
    VK(vkCmdBeginRenderPass)(c, &pass_begin, VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
    VK(vkCmdExecuteCommands)(c, kThreads, commands);
    VK(vkCmdEndRenderPass)(c);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = image_info.extent;
    VK(vkCmdCopyImageToBuffer)(c, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
    VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    VK(vkCmdPipelineBarrier)(c, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, nullptr, 0, nullptr);
    OK(VK(vkEndCommandBuffer)(c));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &c;
    OK(VK(vkQueueSubmit)(gpu.queue, 1, &submit, VK_NULL_HANDLE));
    OK(VK(vkQueueWaitIdle)(gpu.queue));
    void* at;
    OK(VK(vkMapMemory)(gpu.device, buffer_memory, 0, VK_WHOLE_SIZE, 0, &at));
    picture.pixels.assign(static_cast<uint8_t*>(at), static_cast<uint8_t*>(at) + kSize * kSize * 4);

    for (VkCommandPool p : pools) VK(vkDestroyCommandPool)(gpu.device, p, nullptr);
    for (uint32_t i = 0; i < kCells + kMore / 2; ++i) CALL(gpu, vkDestroyPipeline, gpu.device, pipelines[i], nullptr);
    VK(vkDestroyFramebuffer)(gpu.device, frame, nullptr);
    VK(vkDestroyImageView)(gpu.device, view, nullptr);
    VK(vkDestroyImage)(gpu.device, image, nullptr);
    VK(vkDestroyBuffer)(gpu.device, buffer, nullptr);
    VK(vkFreeMemory)(gpu.device, image_memory, nullptr);
    VK(vkFreeMemory)(gpu.device, buffer_memory, nullptr);
    CALL(gpu, vkDestroyRenderPass, gpu.device, pass, nullptr);
    return picture;
}

bool cell_is_empty(const Picture& p, uint32_t cell) {
    const uint32_t x0 = cell % kAcross * kCellSize, y0 = cell / kAcross * kCellSize;
    for (uint32_t y = y0; y < y0 + kCellSize; ++y)
        for (uint32_t x = x0; x < x0 + kCellSize; ++x) {
            const uint8_t* c = &p.pixels[(y * kSize + x) * 4];
            if (c[0] || c[1] || c[2] != 255) return false;
        }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool leave = argc > 1 && std::strcmp(argv[1], "exit") == 0;
    std::string error;
    for (const wchar_t* name : {L"vulkan-1.dll", L"libvulkan.so.1", L"libvulkan.1.dylib", L"libMoltenVK.dylib"})
        if (void* library = g_gipa ? nullptr : os::library_open(name, &error))
            g_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(os::library_symbol(library, "vkGetInstanceProcAddr"));
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    if (!g_gipa || VK(vkCreateInstance)(&info, nullptr, &g_instance) != VK_SUCCESS) {
        std::puts("skipped: no Vulkan");
        return 77;
    }
    vkpipe::init(lookup);
    uint32_t n = 0;
    OK(VK(vkEnumeratePhysicalDevices)(g_instance, &n, nullptr));
    std::vector<VkPhysicalDevice> physical(n);
    OK(VK(vkEnumeratePhysicalDevices)(g_instance, &n, physical.data()));
    int tested = 0;
    uint32_t seed = static_cast<uint32_t>(std::chrono::system_clock::now().time_since_epoch().count() / 1000) | 1;
    for (VkPhysicalDevice pd : physical) {
        VkPhysicalDeviceProperties properties;
        VK(vkGetPhysicalDeviceProperties)(pd, &properties);
        uint32_t families = 0, graphics = ~0u;
        VK(vkGetPhysicalDeviceQueueFamilyProperties)(pd, &families, nullptr);
        std::vector<VkQueueFamilyProperties> family(families);
        VK(vkGetPhysicalDeviceQueueFamilyProperties)(pd, &families, family.data());
        for (uint32_t i = families; i-- > 0;)
            if (family[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) graphics = i;
        if (graphics == ~0u) continue;
        Gpu plain(pd, graphics, false);
        if (!plain.device) {
            std::printf("%s: makes no device\n", properties.deviceName);
            continue;
        }
        Gpu ours(pd, graphics, true);
        if (!ours.active) {
            std::printf("%s: cannot say that it lacks a pipeline\n", properties.deviceName);
            continue;
        }
        ++tested;
        if (leave) {
            const VkRenderPass pass = render_pass(ours);
            for (uint32_t i = 0; i < 300; ++i) make(ours, pass, VK_NULL_HANDLE, seed + i, i % kCells);
            std::puts("leaving");
            os::exit_process(0);
        }
        const Picture background = draw(ours, seed);
        const Picture before = draw(plain, seed);
        const Picture others = draw(plain, seed + 100000);  // new to the driver, for the times
        CHECK(background.stand_ins > static_cast<int>(kCells) && !before.stand_ins);
        CHECK(background.pixels == before.pixels && background.pixels != others.pixels);
        int empty = 0;
        for (uint32_t i = 0; i < kCells; ++i) empty += cell_is_empty(before, i);
        CHECK(empty == 0);
        std::printf("%s: %u pipelines created in %.0f ms (slowest %.1f ms), drawn with after %.0f ms; on the spot %.0f ms (%.1f ms), %.0f ms\n",
                    properties.deviceName, kCells + kMore, background.create_ms, background.slowest_ms, background.ready_ms,
                    others.create_ms, others.slowest_ms, others.ready_ms);
        // The driver refuses one after the app was told that it is there.
        g_fails = seed + 200000 + kFailing;
        const Picture failed = draw(ours, seed + 200000);
        CHECK(cell_is_empty(failed, kFailing));
        g_fails = 0;
        const Picture whole = draw(plain, seed + 200000);
        int different = 0;
        for (uint32_t i = 0; i < kSize * kSize * 4; ++i)
            different += failed.pixels[i] != whole.pixels[i] && i / 4 / kSize / kCellSize * kAcross + i / 4 % kSize / kCellSize != kFailing;
        CHECK(different == 0);
        seed += 1000000;
    }
    if (!tested) {
        std::puts("skipped: no device that can say that it lacks a pipeline");
        return 77;
    }
    std::puts(g_failures ? "GPU_PIPELINES_FAIL" : "GPU_PIPELINES_PASS");
    return g_failures != 0;
}
