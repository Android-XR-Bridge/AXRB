// Host test of ETC2 and EAC uploads (runtime/vulkan/texture/gpu_etc2.h and copy_on_gpu in astc_substitution.h) on this PC's
// GPUs: textures go through the substitution as a game's do, and the BC blocks that end up in the image have to be the ones
// etc2_to_bc.h makes on the CPU, bit for bit; or its pixels, for a device that stores them uncompressed. For every format,
// kind of block and shape of upload, for what only the CPU path takes, for errors at any time, for a GPU that calculates
// wrongly, with the switches off, and for a device that wants the GPU or nothing (ANGLE's).
//
//   axrb-gpu-etc2-test [seconds]     more random blocks for that long
// Exits with 77 (skipped) without a GPU that has what is needed.

#define VK_NO_PROTOTYPES
#include "texture/astc_substitution.h"

#include <cstdarg>
#include <functional>
#include <random>
#include <string>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

std::mutex g_log_lock;
std::vector<std::string> g_warnings;  // since the last device was made
int __android_log_print(int priority, const char*, const char* format, ...) {
    if (priority < ANDROID_LOG_WARN) return 0;
    char line[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof line, format, args);
    va_end(args);
    std::lock_guard lock(g_log_lock);
    g_warnings.push_back(line);
    return 0;
}
int __system_property_get(const char*, char* value) { *value = 0; return 0; }

namespace {

using namespace axrb::texture;

int g_failures = 0;
void check(bool ok, const std::string& what, int line) {
    if (ok) return;
    if (++g_failures < 20) std::printf("FAIL line %d: %s\n", line, what.c_str());
}
bool g_pixels = false;  // the devices store these textures uncompressed
#define CHECK(x) check((x), #x, __LINE__)
#define OK(x) do { if (const VkResult r_ = (x); r_ != VK_SUCCESS) { std::printf("%s = %d\n", #x, r_); std::exit(1); } } while (0)

PFN_vkGetInstanceProcAddr g_gipa = nullptr;
#define VK(name) reinterpret_cast<PFN_##name>(g_gipa(g_instance, #name))
VkInstance g_instance = VK_NULL_HANDLE;

bool load_vulkan() {
#if defined(_WIN32)
    if (HMODULE library = LoadLibraryW(L"vulkan-1.dll"))
        g_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(GetProcAddress(library, "vkGetInstanceProcAddr")));
#else
    for (const char* name : {"libvulkan.so.1", "libvulkan.1.dylib"})
        if (void* library = dlopen(name, RTLD_NOW); library && !g_gipa) g_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr"));
#endif
    if (!g_gipa) return false;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    return VK(vkCreateInstance)(&info, nullptr, &g_instance) == VK_SUCCESS;
}

// --- a device, wired to the substitution as vk_texture.cpp does it ---------------------------

// One entry point of the transcoder's, by name, returns g_error while there is one. Those tried take at most six arguments.
std::string g_broken;
std::atomic<VkResult> g_error{VK_SUCCESS};
std::atomic<int> g_broken_calls{0};
using Any = VkResult(VKAPI_PTR*)(void*, void*, void*, void*, void*, void*);
std::atomic<Any> g_whole{nullptr};
VkResult VKAPI_CALL sometimes(void* a, void* b, void* c, void* d, void* e, void* f) {
    const VkResult error = g_error;
    if (error == VK_SUCCESS) return g_whole.load()(a, b, c, d, e, f);
    ++g_broken_calls;
    return error;
}
// Makes the transcoder's shader a wrong one: this constant is one more in it.
uint32_t g_wrong_constant = 0;
PFN_vkCreateShaderModule g_create_shader = nullptr;
VkResult VKAPI_CALL wrong_shader(VkDevice device, const VkShaderModuleCreateInfo* info, const VkAllocationCallbacks* allocator, VkShaderModule* out) {
    if (info->codeSize != sizeof axrb::shaders::kEtc2Bc && info->codeSize != sizeof axrb::shaders::kEtc2Pixels) return g_create_shader(device, info, allocator, out);  // the one for ASTC
    std::vector<uint32_t> code(info->pCode, info->pCode + info->codeSize / 4);
    int changed = 0;
    for (size_t at = 5; at < code.size() && code[at] >> 16; at += code[at] >> 16)
        if (code[at] == (4u << 16 | 43u) && code[at + 3] == g_wrong_constant) { ++code[at + 3]; ++changed; }  // OpConstant
    CHECK(changed);
    VkShaderModuleCreateInfo wrong = *info;
    wrong.pCode = code.data();
    return g_create_shader(device, &wrong, allocator, out);
}
PFN_vkGetDeviceProcAddr g_gdpa = nullptr;
PFN_vkVoidFunction VKAPI_CALL get_proc(VkDevice device, const char* name) {
    const PFN_vkVoidFunction whole = g_gdpa(device, name);
    if (g_wrong_constant && !std::strcmp(name, "vkCreateShaderModule")) {
        g_create_shader = reinterpret_cast<PFN_vkCreateShaderModule>(whole);
        return reinterpret_cast<PFN_vkVoidFunction>(wrong_shader);
    }
    if (g_broken != name) return whole;
    if (g_broken == "vkCmdCopyBuffer") { ++g_broken_calls; return nullptr; }  // a missing one
    g_whole = reinterpret_cast<Any>(whole);
    return reinterpret_cast<PFN_vkVoidFunction>(sometimes);
}
VkResult VKAPI_CALL loader_data(VkDevice device, void* object) {
    *static_cast<void**>(object) = *reinterpret_cast<void**>(device);
    return VK_SUCCESS;
}

struct Buffer { VkBuffer handle; VkDeviceMemory memory; uint8_t* at; };
struct Texture { VkImage image; VkDeviceMemory memory; };

struct Gpu {
    VkPhysicalDevice physical;
    VkDevice device = VK_NULL_HANDLE;
    std::vector<uint32_t> families;  // with compute
    std::vector<uint32_t> copying;   // that can only copy
    DeviceCalls calls;
    AstcSubstitution& layer = astc_images();

#define DEVICE_CALLS(X) X(vkGetDeviceQueue) X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkFreeCommandBuffers) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdPipelineBarrier) X(vkCmdCopyImageToBuffer) X(vkCmdExecuteCommands) X(vkQueueSubmit) \
    X(vkQueueWaitIdle) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkDestroyDevice)
#define X(name) PFN_##name name = nullptr;
    DEVICE_CALLS(X)
#undef X

    bool cache_control = false;  // the driver tells whether it has a shader

    Gpu(VkPhysicalDevice pd, bool hle, bool astc = true) : physical(pd) {
        uint32_t n = 0;
        VK(vkGetPhysicalDeviceQueueFamilyProperties)(physical, &n, nullptr);
        std::vector<VkQueueFamilyProperties> properties(n);
        VK(vkGetPhysicalDeviceQueueFamilyProperties)(physical, &n, properties.data());
        const float priority = 1;
        std::vector<VkDeviceQueueCreateInfo> queues;
        for (uint32_t i = 0; i < n && i < 32; ++i) {
            const bool compute = properties[i].queueFlags & VK_QUEUE_COMPUTE_BIT;
            if (!compute && !(properties[i].queueFlags & VK_QUEUE_TRANSFER_BIT)) continue;
            (compute ? families : copying).push_back(i);
            if (compute) calls.computeFamilies |= 1u << i;
            queues.push_back({VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, i, 1, &priority});
        }
        VkPhysicalDeviceFeatures features{};
        features.textureCompressionBC = VK_TRUE;
        VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        info.queueCreateInfoCount = uint32_t(queues.size());
        info.pQueueCreateInfos = queues.data();
        info.pEnabledFeatures = &features;
        VkPhysicalDevicePipelineCreationCacheControlFeatures feature{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES, nullptr, VK_TRUE};
        const char* const extension = VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME;
        VK(vkEnumerateDeviceExtensionProperties)(physical, nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> offered(n);
        VK(vkEnumerateDeviceExtensionProperties)(physical, nullptr, &n, offered.data());
        for (const auto& e : offered) cache_control |= std::strcmp(e.extensionName, extension) == 0;
        if (cache_control) {
            info.pNext = &feature;
            info.enabledExtensionCount = 1;
            info.ppEnabledExtensionNames = &extension;
        }
        OK(VK(vkCreateDevice)(physical, &info, nullptr, &device));
        g_gdpa = VK(vkGetDeviceProcAddr);
#define X(name) name = reinterpret_cast<PFN_##name>(g_gdpa(device, #name));
        DEVICE_CALLS(X)
#undef X
        calls.device = device;
        calls.gdpa = get_proc;
        calls.loader = loader_data;
        calls.astc = astc;
        calls.etc2Pixels = g_pixels;
        VkPhysicalDeviceProperties limits;
        VK(vkGetPhysicalDeviceProperties)(physical, &limits);
        calls.maxStorageRange = limits.limits.maxStorageBufferRange;
        VK(vkGetPhysicalDeviceMemoryProperties)(physical, &calls.memory);
#define LOAD(field, name) calls.field = reinterpret_cast<PFN_##name>(g_gdpa(device, #name))
        LOAD(createImage, vkCreateImage); LOAD(destroyImage, vkDestroyImage); LOAD(createImageView, vkCreateImageView);
        LOAD(createBuffer, vkCreateBuffer); LOAD(destroyBuffer, vkDestroyBuffer); LOAD(bufferRequirements, vkGetBufferMemoryRequirements);
        LOAD(bindBufferMemory, vkBindBufferMemory); LOAD(allocateMemory, vkAllocateMemory); LOAD(freeMemory, vkFreeMemory);
        LOAD(mapMemory, vkMapMemory); LOAD(unmapMemory, vkUnmapMemory); LOAD(copyBufferToImage, vkCmdCopyBufferToImage);
#undef LOAD
        configure_hle_textures(hle);
        { std::lock_guard lock(g_log_lock); g_warnings.clear(); }
        layer.add_device(calls);
    }
    ~Gpu() {
        stop();
        vkDestroyDevice(device, nullptr);
    }
    void stop() { layer.remove_device(device); }

    VkDeviceMemory allocate(const VkMemoryRequirements& needs, VkMemoryPropertyFlags flags) {
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        info.allocationSize = needs.size;
        while (info.memoryTypeIndex + 1 < calls.memory.memoryTypeCount &&
               (!(needs.memoryTypeBits >> info.memoryTypeIndex & 1) || (calls.memory.memoryTypes[info.memoryTypeIndex].propertyFlags & flags) != flags))
            ++info.memoryTypeIndex;
        VkDeviceMemory memory;
        OK(calls.allocateMemory(device, &info, nullptr, &memory));
        layer.allocated_memory(device, &info, memory);
        return memory;
    }
    Buffer buffer(VkDeviceSize size) {
        Buffer b{};
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = size;
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        OK(calls.createBuffer(device, &info, nullptr, &b.handle));
        layer.created_buffer(b.handle, size);
        VkMemoryRequirements needs;
        calls.bufferRequirements(device, b.handle, &needs);
        needs.size += 4096;
        b.memory = allocate(needs, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        const VkDeviceSize offset = (4095 / needs.alignment + 1) * needs.alignment;  // not at the memory's start
        OK(calls.bindBufferMemory(device, b.handle, b.memory, offset > 4096 ? 0 : offset));
        layer.bound_buffer(b.handle, b.memory, offset > 4096 ? 0 : offset);
        void* at;
        OK(calls.mapMemory(device, b.memory, 0, VK_WHOLE_SIZE, 0, &at));
        b.at = static_cast<uint8_t*>(at) + (offset > 4096 ? 0 : offset);
        layer.mapped(b.memory, 0, at);
        return b;
    }
    void unmap(const Buffer& b) {
        layer.unmapped(b.memory);
        calls.unmapMemory(device, b.memory);
    }
    void destroy(const Buffer& b) {
        if (b.at) unmap(b);
        layer.destroyed_buffer(b.handle);
        calls.destroyBuffer(device, b.handle, nullptr);
        layer.free_memory(b.memory);
        calls.freeMemory(device, b.memory, nullptr);
    }
    Texture texture(const VkImageCreateInfo& info) {
        Texture t;
        OK(layer.create_image(device, &info, nullptr, &t.image));
        VkMemoryRequirements needs;
        vkGetImageMemoryRequirements(device, t.image, &needs);
        t.memory = allocate(needs, 0);
        OK(vkBindImageMemory(device, t.image, t.memory, 0));
        return t;
    }
    void destroy(const Texture& t) {
        layer.destroy_image(device, t.image, nullptr);
        layer.free_memory(t.memory);
        calls.freeMemory(device, t.memory, nullptr);
    }
    VkCommandPool pool(uint32_t family) {
        VkCommandPoolCreateInfo info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        info.queueFamilyIndex = family;
        info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        VkCommandPool out;
        OK(vkCreateCommandPool(device, &info, nullptr, &out));
        layer.created_pool(out, family);
        return out;
    }
    void destroy(VkCommandPool p) {
        layer.reset_pool(p, true);
        vkDestroyCommandPool(device, p, nullptr);
    }
    VkCommandBuffer commands(VkCommandPool p, bool primary = true) {
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = p;
        info.level = primary ? VK_COMMAND_BUFFER_LEVEL_PRIMARY : VK_COMMAND_BUFFER_LEVEL_SECONDARY;
        info.commandBufferCount = 1;
        VkCommandBuffer out;
        OK(vkAllocateCommandBuffers(device, &info, &out));
        layer.allocated_command_buffers(device, p, 1, &out, primary);
        return out;
    }
    void begin(VkCommandBuffer c, VkCommandBufferUsageFlags flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT) {
        layer.reset_command_buffer(c);
        VkCommandBufferInheritanceInfo inheritance{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        info.flags = flags;
        info.pInheritanceInfo = &inheritance;
        OK(vkBeginCommandBuffer(c, &info));
        layer.began(c, flags);
    }
    void layout(VkCommandBuffer c, const Texture& t, VkImageLayout from, VkImageLayout to) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.oldLayout = from; b.newLayout = to; b.image = t.image;
        b.srcAccessMask = b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
        vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    }
    // As the game's vkQueueSubmit; how many command buffers the transcoder put in front.
    size_t submit(uint32_t family, const std::vector<VkCommandBuffer>& game, bool wait = true) {
        VkQueue queue;
        vkGetDeviceQueue(device, family, 0, &queue);
        layer.before_submit(uint32_t(game.size()), game.data());
        std::vector<VkCommandBuffer> all;
        for (VkCommandBuffer c : game) { layer.gpu_commands(c, all, queue); all.push_back(c); }
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = uint32_t(all.size());
        info.pCommandBuffers = all.data();
        OK(vkQueueSubmit(queue, 1, &info, VK_NULL_HANDLE));
        if (wait) OK(vkQueueWaitIdle(queue));
        return all.size() - game.size();
    }
    // As ANGLE's device is asked before anybody uses it.
    bool etc2_at_once() {
        VkQueue queue;
        vkGetDeviceQueue(device, families[0], 0, &queue);
        const bool result = layer.etc2_at_once(device, queue, families[0]);
        OK(vkQueueWaitIdle(queue));
        return result;
    }
};

// --- blocks ------------------------------------------------------------------------------------

std::mt19937 g_random(1);
uint32_t random(uint32_t below) { return uint32_t(g_random() % below); }

// The colour block's modes and what pictures have: neighbouring colours close together, few different pixels.
uint64_t color_block() {
    uint64_t b = uint64_t(g_random()) << 32 | g_random();
    auto field = [&b](int last, int bits, uint64_t v) { b = (b & ~(((1ull << bits) - 1) << last)) | v << last; };
    const uint32_t kind = random(12);
    if (kind < 3) return b;                        // anything
    if (kind < 6) {                                // two similar halves, small steps
        field(33, 1, 1);
        for (const int channel : {56, 48, 40}) { field(channel + 3, 5, 4 + random(24)); field(channel, 3, (random(3) + 7) & 7); }
        field(37, 3, random(3)); field(34, 3, random(3));
    } else if (kind == 6) {                        // planar: a slow gradient
        const int o[3] = {int(random(60)), int(random(120)), int(random(60))};
        const int h[3] = {o[0] + int(random(4)), o[1] + int(random(8)), o[2] + int(random(4))};
        b = 0;
        field(57, 6, o[0]); field(56, 1, o[1] >> 6); field(49, 6, o[1] & 63); field(48, 1, o[2] >> 5); field(43, 2, o[2] >> 3 & 3);
        field(39, 3, o[2] & 7); field(34, 5, h[0] >> 1); field(32, 1, h[0] & 1); field(33, 1, 1);
        field(25, 7, h[1]); field(19, 6, h[2]); field(13, 6, h[0]); field(6, 7, o[1]); field(0, 6, h[2]);
        // The spare bits that make blue overflow, which selects the mode.
        if ((b >> 43 & 3) + (b >> 40 & 3) >= 4) { field(45, 3, 7); field(42, 1, 0); } else { field(45, 3, 0); field(42, 1, 1); }
    }
    if (kind >= 7 && kind < 10) { field(0, 16, random(2) ? 0xffff : 0); field(16, 16, random(2) ? 0xffff : 0); }  // one index
    if (kind == 10) { field(0, 16, 1ull << random(16)); field(16, 16, 0); }                                         // one other pixel
    if (kind == 11) { field(16, 16, 0xffff); field(0, 16, (1ull << random(16)) | (1ull << random(16))); }                 // RGB8A1: few opaque ones
    return b;
}
uint64_t eac_block() {
    uint64_t b = uint64_t(g_random()) << 32 | g_random();
    const uint32_t kind = random(8);
    if (kind == 0) b &= ~(15ull << 52);                                      // multiplier 0
    if (kind == 1) b = (b & ~(15ull << 52)) | 1ull << 52;                    // small steps
    if (kind == 2) b |= 0xffull << 56;                                       // near 255 (signed: -1)
    if (kind == 3) b &= ~(0xffull << 56);                                    // near 0
    if (kind == 4) b = (b & ~0xffffffffffffull) | 0x249249249249ull * random(8);  // one index
    if (kind == 5) b = (b & ~(0xffull << 56)) | uint64_t(0x7f + random(3)) << 56;  // the signed extremes
    return b;
}
struct Format { VkFormat format; Codec codec; const char* name; };
const Format kFormats[] = {
    {VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK, Codec::Etc2Rgb, "RGB"}, {VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK, Codec::Etc2Rgb, "RGB sRGB"},
    {VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK, Codec::Etc2RgbA1, "RGB A1"}, {VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK, Codec::Etc2RgbA1, "RGB A1 sRGB"},
    {VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, Codec::Etc2Rgba, "RGBA"}, {VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK, Codec::Etc2Rgba, "RGBA sRGB"},
    {VK_FORMAT_EAC_R11_UNORM_BLOCK, Codec::EacR, "R11"}, {VK_FORMAT_EAC_R11_SNORM_BLOCK, Codec::EacRSigned, "R11 signed"},
    {VK_FORMAT_EAC_R11G11_UNORM_BLOCK, Codec::EacRg, "RG11"}, {VK_FORMAT_EAC_R11G11_SNORM_BLOCK, Codec::EacRgSigned, "RG11 signed"},
};
const Format &kRgb = kFormats[0], &kRgba = kFormats[5];

std::vector<uint8_t> blocks(Codec codec, size_t bytes) {
    std::vector<uint8_t> out(bytes);
    for (size_t at = 0; at + 8 <= bytes; at += 8) {
        const bool color = codec == Codec::Etc2Rgb || codec == Codec::Etc2RgbA1 || (codec == Codec::Etc2Rgba && at % 16);
        const uint64_t b = color ? color_block() : eac_block();
        for (int k = 0; k < 8; ++k) out[at + k] = uint8_t(b >> (56 - 8 * k));
    }
    return out;
}

// --- uploads -----------------------------------------------------------------------------------

VkImageCreateInfo image_info(const Format& f, VkExtent3D extent, uint32_t mips = 1, uint32_t layers = 1) {
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = extent.depth > 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    info.format = f.format; info.extent = extent; info.mipLevels = mips; info.arrayLayers = layers;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    return info;
}
uint32_t up4(uint32_t v) { return (v + 3) / 4; }

// What the CPU makes of a region's blocks: tightly packed, slice by slice. Of pixels only those inside the region.
std::vector<uint8_t> expected(Codec codec, const uint8_t* game, const VkBufferImageCopy& r) {
    const uint32_t size = block_bytes(codec), across = up4(r.imageExtent.width), down = up4(r.imageExtent.height);
    const size_t row = size_t(up4(r.bufferRowLength ? r.bufferRowLength : r.imageExtent.width)) * size;
    const size_t slice = row * up4(r.bufferImageHeight ? r.bufferImageHeight : r.imageExtent.height);
    const uint32_t slices = r.imageSubresource.layerCount * r.imageExtent.depth;
    if (g_pixels) {
        const uint32_t pixel = pixel_bytes(codec), wide = r.imageExtent.width * pixel;
        std::vector<uint8_t> whole(size_t(across) * 4 * pixel * down * 4), all;
        const size_t line = whole.size() / (down * 4);
        for (uint32_t z = 0; z < slices; ++z) {
            for (uint32_t y = 0; y < down; ++y)
                for (uint32_t x = 0; x < across; ++x)
                    decode_block(codec, game + r.bufferOffset + z * slice + y * row + x * size, &whole[y * 4 * line + x * 4 * pixel], line);
            for (uint32_t y = 0; y < r.imageExtent.height; ++y) all.insert(all.end(), &whole[y * line], &whole[y * line] + wide);
        }
        return all;
    }
    std::vector<uint8_t> out(size_t(across) * down * slices * size);
    uint8_t* to = out.data();
    for (uint32_t z = 0; z < slices; ++z)
        for (uint32_t y = 0; y < down; ++y)
            for (uint32_t x = 0; x < across; ++x, to += size) transcode_block(codec, game + r.bufferOffset + z * slice + y * row + x * size, to);
    return out;
}
// The image's blocks are copied to `offset` of the read-back buffer at the end of the command buffer.
void read_back(Gpu& gpu, VkCommandBuffer c, const Texture& t, VkBufferImageCopy r, const Buffer& out, VkDeviceSize offset) {
    r.bufferOffset = offset; r.bufferRowLength = r.bufferImageHeight = 0;
    gpu.vkCmdCopyImageToBuffer(c, t.image, VK_IMAGE_LAYOUT_GENERAL, out.handle, 1, &r);
}
VkBufferImageCopy region(VkDeviceSize offset, VkExtent3D extent, uint32_t mip = 0, uint32_t layer = 0, uint32_t layers = 1) {
    VkBufferImageCopy r{};
    r.bufferOffset = offset;
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, layers};
    r.imageExtent = extent;
    return r;
}
VkDeviceSize source_bytes(Codec codec, const VkBufferImageCopy& r) {
    return VkDeviceSize(up4(r.bufferRowLength ? r.bufferRowLength : r.imageExtent.width)) *
           up4(r.bufferImageHeight ? r.bufferImageHeight : r.imageExtent.height) * r.imageSubresource.layerCount * r.imageExtent.depth * block_bytes(codec);
}

VkDeviceSize made_bytes(Codec codec, const VkBufferImageCopy& r) {  // the size of expected()
    const VkExtent3D& e = r.imageExtent;
    return VkDeviceSize(r.imageSubresource.layerCount) * e.depth * (g_pixels ? e.width * e.height * pixel_bytes(codec) : up4(e.width) * up4(e.height) * block_bytes(codec));
}

enum class Way { Gpu, Cpu, Either };
struct Options {
    VkCommandBufferUsageFlags flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    bool secondary = false, map = true, rewrite = false;
    uint32_t family = 0;   // index into Gpu::families,
    bool copying = false;  // or Gpu::copying
};
// One texture, one copy command with these regions; checks who transcoded it and the blocks in the image. True: the GPU.
bool upload(Gpu& gpu, const Format& f, const VkImageCreateInfo& info, std::vector<VkBufferImageCopy> regions, Way way, const std::string& what, const Options& o = {}) {
    VkDeviceSize size = 0, packed = 0;
    for (auto& r : regions) { size = std::max(size, r.bufferOffset + source_bytes(f.codec, r)); packed += made_bytes(f.codec, r); }
    std::vector<uint8_t> game = blocks(f.codec, size_t(size));
    Buffer from = gpu.buffer(size);
    const Buffer to = gpu.buffer(packed);
    std::memcpy(from.at, game.data(), game.size());
    const Texture t = gpu.texture(info);
    const uint32_t family = (o.copying ? gpu.copying : gpu.families)[o.family];
    const VkCommandPool pool = gpu.pool(family);
    const VkCommandBuffer c = gpu.commands(pool), inner = o.secondary ? gpu.commands(pool, false) : c;
    gpu.begin(c, o.flags);
    gpu.layout(c, t, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    if (o.secondary) gpu.begin(inner, o.flags);
    CHECK(gpu.layer.copy_buffer_to_image(inner, gpu.device, from.handle, t.image, VK_IMAGE_LAYOUT_GENERAL, uint32_t(regions.size()), regions.data()));
    if (o.secondary) {
        OK(gpu.vkEndCommandBuffer(inner));
        gpu.layer.executed(c, 1, &inner);
        gpu.vkCmdExecuteCommands(c, 1, &inner);
    }
    gpu.layout(c, t, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
    VkDeviceSize at = 0;
    for (const auto& r : regions) { read_back(gpu, c, t, r, to, at); at += expected(f.codec, game.data(), r).size(); }
    OK(gpu.vkEndCommandBuffer(c));
    if (o.rewrite) {  // between recording and submitting
        game = blocks(f.codec, size_t(size));
        std::memcpy(from.at, game.data(), game.size());
    }
    if (!o.map) { gpu.unmap(from); from.at = nullptr; }
    const size_t extra = gpu.submit(family, {c});
    check(extra <= 1 && (way == Way::Either || extra == (way == Way::Gpu ? 1u : 0u)), what + ": transcoded by the wrong one", __LINE__);
    at = 0;
    for (const auto& r : regions) {
        const std::vector<uint8_t> want = expected(f.codec, game.data(), r);
        size_t wrong = 0, first = 0;
        const uint32_t block = g_pixels ? pixel_bytes(f.codec) : block_bytes(f.codec);
        for (size_t i = 0; i < want.size(); i += block)
            if (std::memcmp(&want[i], to.at + at + i, block) && !wrong++) first = i / block;
        if (wrong) check(false, what + ": " + std::to_string(wrong) + " of " + std::to_string(want.size() / block) + (g_pixels ? " pixels" : " blocks") + " differ, first " + std::to_string(first), __LINE__);
        at += want.size();
    }
    gpu.destroy(pool);
    gpu.destroy(t);
    gpu.destroy(from);
    gpu.destroy(to);
    return extra != 0;
}
std::vector<VkBufferImageCopy> all_mips(const Format& f, VkExtent3D extent, uint32_t mips, uint32_t layers) {
    std::vector<VkBufferImageCopy> out;
    VkDeviceSize at = 0;
    for (uint32_t m = 0; m < mips; ++m) {
        out.push_back(region(at, {std::max(1u, extent.width >> m), std::max(1u, extent.height >> m), std::max(1u, extent.depth >> m)}, m, 0, layers));
        at += source_bytes(f.codec, out.back());
    }
    return out;
}

void test_shapes(Gpu& gpu, const Format& f, Way way) {
    const std::string name = f.name;
    const uint32_t size = block_bytes(f.codec);
    upload(gpu, f, image_info(f, {512, 512, 1}), {region(0, {512, 512, 1})}, way, name);
    upload(gpu, f, image_info(f, {250, 170, 1}, 8), all_mips(f, {250, 170, 1}, 8, 1), way, name + " mipmaps");
    upload(gpu, f, image_info(f, {60, 36, 1}, 3, 5), all_mips(f, {60, 36, 1}, 3, 5), way, name + " array");
    auto cube = image_info(f, {64, 64, 1}, 7, 6);
    cube.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    upload(gpu, f, cube, all_mips(f, {64, 64, 1}, 7, 6), way, name + " cube");
    upload(gpu, f, image_info(f, {64, 32, 7}, 2), all_mips(f, {64, 32, 7}, 2, 1), way, name + " 3D");
    // Parts of an image, from the middle of a larger picture in the buffer, in any order.
    VkBufferImageCopy a = region(size * 5, {36, 20, 1}), b = region(size * 1000, {24, 32, 1}, 0, 1);
    a.bufferRowLength = 100; a.bufferImageHeight = 40; a.imageOffset = {28, 44, 0};
    b.bufferRowLength = 40; b.imageOffset = {100, 0, 0};
    upload(gpu, f, image_info(f, {124, 64, 1}, 1, 2), {b, a}, way, name + " parts");
}

// The CPU transcodes until the shader is compiled. That happens at a low priority, so the uploads leave it some time.
constexpr auto kCompiled = std::chrono::minutes(3);
void leave_time() { std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
bool warm_up(Gpu& gpu) {
    const auto begin = std::chrono::steady_clock::now();
    int uploads = 0;
    while (!upload(gpu, kRgba, image_info(kRgba, {64, 64, 1}), {region(0, {64, 64, 1})}, Way::Either, "while compiling")) {
        ++uploads;
        leave_time();
        if (std::chrono::steady_clock::now() - begin > kCompiled) return false;
    }
    std::printf("  %d uploads by the CPU before the shader was compiled\n", uploads);
    return true;
}

// Paths that are the CPU's as with ASTC, and what is read when.
void test_conditions(Gpu& gpu) {
    for (const Format* f : {&kRgb, &kRgba}) {
        const auto info = image_info(*f, {128, 128, 1});
        const std::vector<VkBufferImageCopy> all = {region(0, {128, 128, 1})};
        Options o;
        o.rewrite = true;
        upload(gpu, *f, info, all, Way::Gpu, "written after recording", o);
        o.flags = 0;
        upload(gpu, *f, info, all, Way::Cpu, "written after recording, for several submits", o);
        o = {};
        o.map = false;
        upload(gpu, *f, info, all, Way::Gpu, "not mapped any more", o);
        o = {};
        o.flags = 0;
        upload(gpu, *f, info, all, Way::Cpu, "for several submits", o);
        o = {};
        o.secondary = true;
        upload(gpu, *f, info, all, Way::Cpu, "secondary command buffer", o);
        for (o = {}; o.family < gpu.families.size(); ++o.family) upload(gpu, *f, info, all, Way::Gpu, "every queue family", o);
        o.copying = true;
        for (o.family = 0; o.family < gpu.copying.size(); ++o.family) upload(gpu, *f, info, all, Way::Cpu, "queue without compute", o);
    }
}

// Many uploads at once: small ones in one command buffer, in many, from several buffers, on several threads.
void test_many(Gpu& gpu) {
    constexpr uint32_t kCount = 1000, kSide = 32;
    const Format& f = kRgba;
    const VkBufferImageCopy whole = region(0, {kSide, kSide, 1});
    const VkDeviceSize each = source_bytes(f.codec, whole), made = made_bytes(f.codec, whole);
    const Buffer sources[2] = {gpu.buffer(each * kCount), gpu.buffer(each * kCount)}, to = gpu.buffer(made * kCount);
    const VkCommandPool pool = gpu.pool(gpu.families[0]);
    std::vector<Texture> textures;
    for (uint32_t i = 0; i < kCount; ++i) textures.push_back(gpu.texture(image_info(f, {kSide, kSide, 1})));
    std::vector<VkCommandBuffer> commands;
    for (uint32_t i = 0; i < 300; ++i) commands.push_back(gpu.commands(pool));
    std::vector<uint8_t> game[2];
    for (const uint32_t buffers : {1u, 300u, 7u}) {
        for (int k = 0; k < 2; ++k) { game[k] = blocks(f.codec, size_t(each) * kCount); std::memcpy(sources[k].at, game[k].data(), game[k].size()); }
        std::memset(to.at, 0, size_t(made) * kCount);
        for (uint32_t i = 0; i < buffers; ++i) gpu.begin(commands[i]);
        for (uint32_t i = 0; i < kCount; ++i) {
            const VkCommandBuffer c = commands[i % buffers];
            gpu.layout(c, textures[i], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            const VkBufferImageCopy r = region(each * i, {kSide, kSide, 1});
            CHECK(gpu.layer.copy_buffer_to_image(c, gpu.device, sources[i / 10 % 2].handle, textures[i].image, VK_IMAGE_LAYOUT_GENERAL, 1, &r));
            gpu.layout(c, textures[i], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
            read_back(gpu, c, textures[i], r, to, made * i);
        }
        for (uint32_t i = 0; i < buffers; ++i) OK(gpu.vkEndCommandBuffer(commands[i]));
        CHECK(gpu.submit(gpu.families[0], {commands.begin(), commands.begin() + buffers}) == buffers);  // one each, however many uploads
        uint32_t wrong = 0;
        for (uint32_t i = 0; i < kCount; ++i) {
            const auto want = expected(f.codec, game[i / 10 % 2].data(), region(each * i, {kSide, kSide, 1}));
            wrong += std::memcmp(want.data(), to.at + made * i, want.size()) != 0;
        }
        CHECK(wrong == 0);
    }
    // Recorded and never submitted, then reused.
    gpu.begin(commands[0]);
    const VkBufferImageCopy r = region(0, {kSide, kSide, 1});
    CHECK(gpu.layer.copy_buffer_to_image(commands[0], gpu.device, sources[0].handle, textures[0].image, VK_IMAGE_LAYOUT_GENERAL, 1, &r));
    OK(gpu.vkEndCommandBuffer(commands[0]));
    gpu.begin(commands[0]);
    OK(gpu.vkEndCommandBuffer(commands[0]));
    CHECK(gpu.submit(gpu.families[0], {commands[0]}) == 0);
    gpu.destroy(pool);

    // Command buffers of different threads, while another queue family's uploads go on.
    std::vector<std::thread> threads;
    std::mutex queues;
    std::atomic<int> wrong{0};
    for (uint32_t n = 0; n < 4; ++n)
        threads.emplace_back([&, n] {
            const uint32_t family = gpu.families[n % gpu.families.size()];
            const VkCommandPool own = gpu.pool(family);
            const VkCommandBuffer c = gpu.commands(own);
            for (uint32_t round = 0; round < 20; ++round) {
                gpu.begin(c);
                for (uint32_t i = n; i < 200; i += 4) {
                    gpu.layout(c, textures[i], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
                    const VkBufferImageCopy part = region(each * ((i + round) % kCount), {kSide, kSide, 1});
                    gpu.layer.copy_buffer_to_image(c, gpu.device, sources[0].handle, textures[i].image, VK_IMAGE_LAYOUT_GENERAL, 1, &part);
                    gpu.layout(c, textures[i], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
                    read_back(gpu, c, textures[i], part, to, made * i);
                }
                gpu.vkEndCommandBuffer(c);
                { std::lock_guard lock(queues); wrong += gpu.submit(family, {c}) != 1; }
                for (uint32_t i = n; i < 200; i += 4) {
                    const auto want = expected(f.codec, game[0].data(), region(each * ((i + round) % kCount), {kSide, kSide, 1}));
                    wrong += std::memcmp(want.data(), to.at + made * i, want.size()) != 0;
                }
            }
            gpu.destroy(own);
        });
    for (auto& thread : threads) thread.join();
    CHECK(wrong == 0);
    for (const Texture& t : textures) gpu.destroy(t);
    for (const Buffer* b : {&sources[0], &sources[1], &to}) gpu.destroy(*b);
}

const VkExtent3D kSmall = {64, 64, 1};
bool small_upload(Gpu& gpu, const Format& f, Way way, const std::string& what, const Options& o = {}) {
    return upload(gpu, f, image_info(f, kSmall), {region(0, kSmall)}, way, what, o);
}
// Uploads until `done`; all have to be the CPU's.
void upload_until(Gpu& gpu, const std::string& what, const std::function<bool()>& done) {
    const auto begin = std::chrono::steady_clock::now();
    while (!done() && std::chrono::steady_clock::now() - begin < kCompiled) {
        small_upload(gpu, kRgba, Way::Cpu, what);
        leave_time();
    }
    CHECK(done());
    for (const Format* f : {&kRgb, &kRgba}) small_upload(gpu, *f, Way::Cpu, what);
}
size_t warnings() { std::lock_guard lock(g_log_lock); return g_warnings.size(); }

// Whatever the driver refuses the transcoder, and whenever, the texture arrives; and the device can go at any time.
void test_errors(VkPhysicalDevice physical) {
    // From the start on: compiling, making what a staging buffer needs, and testing the GPU.
    const std::pair<const char*, VkResult> errors[] = {
        {"vkCreateShaderModule", VK_ERROR_OUT_OF_HOST_MEMORY}, {"vkCreateDescriptorSetLayout", VK_ERROR_OUT_OF_HOST_MEMORY},
        {"vkCreatePipelineLayout", VK_ERROR_OUT_OF_HOST_MEMORY}, {"vkCreateComputePipelines", VK_ERROR_OUT_OF_DEVICE_MEMORY},
        {"vkCmdCopyBuffer", VK_ERROR_UNKNOWN}, {"vkCreateDescriptorPool", VK_ERROR_OUT_OF_DEVICE_MEMORY},
        {"vkAllocateDescriptorSets", VK_ERROR_OUT_OF_POOL_MEMORY}, {"vkCreateCommandPool", VK_ERROR_OUT_OF_HOST_MEMORY},
        {"vkAllocateCommandBuffers", VK_ERROR_OUT_OF_DEVICE_MEMORY}, {"vkResetCommandPool", VK_ERROR_OUT_OF_DEVICE_MEMORY},
        {"vkBeginCommandBuffer", VK_ERROR_OUT_OF_HOST_MEMORY}, {"vkEndCommandBuffer", VK_ERROR_OUT_OF_DEVICE_MEMORY},
        {"vkCreateFence", VK_ERROR_OUT_OF_HOST_MEMORY}, {"vkQueueSubmit", VK_ERROR_OUT_OF_DEVICE_MEMORY},
        {"vkQueueSubmit", VK_ERROR_DEVICE_LOST}, {"vkWaitForFences", VK_ERROR_DEVICE_LOST}};
    for (const auto& [broken, error] : errors) {
        g_broken = broken;
        g_error = VK_SUCCESS;
        Gpu gpu(physical, true);  // the ASTC transcoder is there: only the one for ETC2, made at the first texture, runs into the error
        g_error = error;
        g_broken_calls = 0;
        upload_until(gpu, std::string("without ") + broken, [] { return g_broken_calls > 0; });
        gpu.stop();  // and the compiling thread
        CHECK(warnings() <= 1);
    }
    // Later on, in the middle of a submit, and then no more.
    for (const char* broken : {"vkResetCommandPool", "vkBeginCommandBuffer", "vkEndCommandBuffer"}) {
        g_broken = broken;
        g_error = VK_SUCCESS;
        Gpu gpu(physical, true);
        CHECK(warm_up(gpu));
        for (const Format* f : {&kRgb, &kRgba}) {
            g_error = VK_ERROR_OUT_OF_HOST_MEMORY;
            g_broken_calls = 0;
            Options o;
            o.rewrite = true;
            small_upload(gpu, *f, Way::Cpu, std::string("in the middle: ") + broken, o);
            o = {};
            o.map = false;
            small_upload(gpu, *f, Way::Cpu, std::string("not mapped, in the middle: ") + broken, o);
            const auto info = image_info(*f, {60, 36, 1}, 3, 5);
            upload(gpu, *f, info, all_mips(*f, {60, 36, 1}, 3, 5), Way::Cpu, std::string("mipmaps, in the middle: ") + broken);
            CHECK(g_broken_calls == 3);
            g_error = VK_SUCCESS;
            small_upload(gpu, *f, Way::Gpu, std::string("after the error: ") + broken);
        }
    }
    // The test of the GPU does not end at once, as behind a long frame.
    {
        g_broken = "vkWaitForFences";
        g_error = VK_TIMEOUT;
        g_broken_calls = 0;
        Gpu gpu(physical, true);
        upload_until(gpu, "while the GPU is busy", [] { return g_broken_calls > 3; });
        g_error = VK_SUCCESS;
        small_upload(gpu, kRgba, Way::Gpu, "when the GPU has done its test");
        CHECK(warnings() == 0);
    }
    {
        g_error = VK_TIMEOUT;
        g_broken_calls = 0;
        Gpu gpu(physical, true);
        upload_until(gpu, "before the device goes", [] { return g_broken_calls > 0; });
    }
    g_broken.clear();
    g_error = VK_SUCCESS;
}

// A GPU that makes other blocks than the CPU, by whatever fault: it is found out, and all textures are the CPU's.
void test_wrong_gpu(VkPhysicalDevice physical) {
    // A colour table's largest step; T and H mode's; planar mode's rounding (and more); R11's scale, unsigned and signed;
    // the indices of a one-coloured block; the lowest bits of a pair of indices. For pixels, their alpha.
    for (const uint32_t constant : {183u, 64u, 2u, 2047u, 1023u, g_pixels ? 0xFF000000u : 0xAAAAAAAAu, g_pixels ? 65535u : 0x55555555u}) {
        g_wrong_constant = constant;
        Gpu gpu(physical, true);
        upload_until(gpu, "with " + std::to_string(constant) + " wrong in the shader", [] { return warnings() > 0; });
        std::lock_guard lock(g_log_lock);
        CHECK(g_warnings.size() == 1 && g_warnings[0].find("wrong blocks") != std::string::npos);
    }
    g_wrong_constant = 0;
}

// The first textures come from several threads, on every queue, while the shader is compiled and the GPU tested.
void test_first(VkPhysicalDevice physical) {
    for (int round = 0; round < 10; ++round) {
        Gpu gpu(physical, true);
        std::vector<std::mutex> queues(gpu.families.size());
        std::atomic<int> wrong{0};
        std::vector<std::thread> threads;
        std::vector<Buffer> from, to;
        std::vector<Texture> textures;
        const std::vector<uint8_t> game = blocks(kRgba.codec, size_t(source_bytes(kRgba.codec, region(0, kSmall))));
        const auto want = expected(kRgba.codec, game.data(), region(0, kSmall));
        for (int n = 0; n < 4; ++n) {
            from.push_back(gpu.buffer(game.size()));
            to.push_back(gpu.buffer(want.size()));
            std::memcpy(from[n].at, game.data(), game.size());
            textures.push_back(gpu.texture(image_info(kRgba, kSmall)));
        }
        for (uint32_t n = 0; n < 4; ++n)
            threads.emplace_back([&, n] {
                const uint32_t queue = n % uint32_t(gpu.families.size());
                const VkCommandPool pool = gpu.pool(gpu.families[queue]);
                const VkCommandBuffer c = gpu.commands(pool);
                for (int k = 0; k < 20; ++k) {
                    gpu.begin(c);
                    gpu.layout(c, textures[n], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
                    const VkBufferImageCopy r = region(0, kSmall);
                    gpu.layer.copy_buffer_to_image(c, gpu.device, from[n].handle, textures[n].image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
                    gpu.layout(c, textures[n], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
                    read_back(gpu, c, textures[n], r, to[n], 0);
                    gpu.vkEndCommandBuffer(c);
                    std::memset(to[n].at, 0, want.size());
                    { std::lock_guard lock(queues[queue]); gpu.submit(gpu.families[queue], {c}); }
                    wrong += std::memcmp(to[n].at, want.data(), want.size()) != 0;
                }
                gpu.destroy(pool);
            });
        for (auto& thread : threads) thread.join();
        CHECK(wrong == 0);
        for (int n = 0; n < 4; ++n) { gpu.destroy(textures[n]); gpu.destroy(from[n]); gpu.destroy(to[n]); }
    }
}

void test_switch(VkPhysicalDevice physical) {
    auto set = [](const char* value) {
#if defined(_WIN32)
        _putenv_s("AXRB_DIRECT_GPU_ETC2", value);
#else
        setenv("AXRB_DIRECT_GPU_ETC2", value, 1);
#endif
    };
    set("0");
    {
        Gpu gpu(physical, true);
        for (int i = 0; i < 3; ++i) {
            for (const Format& f : kFormats) small_upload(gpu, f, Way::Cpu, std::string(f.name) + ", switched off");
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    set("1");
    {
        Gpu gpu(physical, true);
        CHECK(warm_up(gpu));
    }
    set("");
}

void test_end(VkPhysicalDevice physical) {
    // A command buffer that is still recorded when the device goes.
    Gpu gpu(physical, true);
    CHECK(warm_up(gpu));
    const Buffer from = gpu.buffer(1024);
    const Texture t = gpu.texture(image_info(kRgba, {16, 16, 1}));
    const VkCommandPool pool = gpu.pool(gpu.families[0]);
    const VkCommandBuffer c = gpu.commands(pool);
    gpu.begin(c);
    const VkBufferImageCopy r = region(0, {16, 16, 1});
    CHECK(gpu.layer.copy_buffer_to_image(c, gpu.device, from.handle, t.image, VK_IMAGE_LAYOUT_GENERAL, 1, &r));
    OK(gpu.vkEndCommandBuffer(c));
    gpu.vkDestroyCommandPool(gpu.device, pool, nullptr);
    gpu.destroy(from);
    gpu.destroy(t);
}

// A device that offers the formats only if the shader is there at once, as ANGLE's does (hle/angle_vulkan.cpp). The driver
// has it from the tests before, unless it keeps no cache.
void test_at_once(VkPhysicalDevice physical) {
    const auto now = [] { return std::chrono::steady_clock::now(); };
    {
        Gpu gpu(physical, false, false);  // not the HLE runtime
        CHECK(!gpu.etc2_at_once());
    }
    bool cached = false;
    {
        Gpu gpu(physical, true, false);
        if (!gpu.cache_control) return;
        cached = gpu.etc2_at_once();
        CHECK(gpu.etc2_at_once() == cached);
        std::printf("  the driver has the shader: %s\n", cached ? "yes" : "no");
        const Texture t = gpu.texture(image_info(kRgba, {16, 16, 1}));
        CHECK(gpu.layer.substituted(t.image));
        gpu.destroy(t);
        CHECK(!gpu.layer.substituted(t.image));
        // From the first upload on, without waiting for anything.
        if (cached) for (const Format& f : kFormats) test_shapes(gpu, f, Way::Gpu);
    }
    if (cached) {  // but not with a GPU that calculates wrongly or that does not answer
        g_broken = "vkWaitForFences";
        g_error = VK_TIMEOUT;
        {
            Gpu gpu(physical, true, false);
            CHECK(!gpu.etc2_at_once());
        }
        g_broken.clear();
        g_error = VK_SUCCESS;
        g_wrong_constant = 183;
        for (int again = 0; again < 2; ++again) {  // the driver has this shader, too, from the tests before
            Gpu gpu(physical, true, false);
            CHECK(!gpu.etc2_at_once());
            CHECK(warnings() == 1);
        }
        g_wrong_constant = 0;
    }
    // One that the driver does not have is built later. The device can go before that, without waiting for it.
    g_broken = "vkCreateComputePipelines";
    g_error = VK_PIPELINE_COMPILE_REQUIRED;
    Gpu gpu(physical, true, false);
    CHECK(!gpu.etc2_at_once());
    upload(gpu, kRgba, image_info(kRgba, {64, 64, 1}), {region(0, {64, 64, 1})}, Way::Cpu, "not cached");
    const auto begin = now();
    gpu.stop();
    CHECK(now() - begin < std::chrono::seconds(3));
    g_broken.clear();
    g_error = VK_SUCCESS;
}

bool suitable(VkPhysicalDevice physical) {
    VkPhysicalDeviceFeatures features;
    VK(vkGetPhysicalDeviceFeatures)(physical, &features);
#ifdef __APPLE__
    if (features.textureCompressionASTC_LDR && features.textureCompressionETC2) return false;  // nothing is substituted then
#endif
    return features.textureCompressionBC;
}

}  // namespace

int main(int argc, char** argv) {
    CHECK(!hle_textures());  // off unless a runtime asks for it
    uint32_t n = 0;
    std::vector<VkPhysicalDevice> devices;
    if (load_vulkan()) {
        OK(VK(vkEnumeratePhysicalDevices)(g_instance, &n, nullptr));
        devices.resize(n);
        OK(VK(vkEnumeratePhysicalDevices)(g_instance, &n, devices.data()));
    }
    int tested = 0;
    for (size_t i = 0; i < 2 * devices.size(); ++i) {
        const VkPhysicalDevice physical = devices[i / 2];
        g_pixels = i % 2;
        if (!suitable(physical)) continue;
        ++tested;
        VkPhysicalDeviceProperties properties;
        VK(vkGetPhysicalDeviceProperties)(physical, &properties);
        std::printf("%s%s\n", properties.deviceName, g_pixels ? ", uncompressed" : "");
        {
            Gpu gpu(physical, false);  // the emulator's layer and the ART-based mode
            for (const Format& f : kFormats) test_shapes(gpu, f, Way::Cpu);
        }
        {
            Gpu gpu(physical, true);
            CHECK(warm_up(gpu));
            for (const Format& f : kFormats) test_shapes(gpu, f, Way::Gpu);
            test_conditions(gpu);
            test_many(gpu);
            const auto begin = std::chrono::steady_clock::now();
            uint64_t million = 0;
            while (argc > 1 && std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count() < std::atof(argv[1]))
                for (const Format& f : {kFormats[0], kFormats[2], kFormats[4], kFormats[7]}) {
                    upload(gpu, f, image_info(f, {4096, 4096, 1}), {region(0, {4096, 4096, 1})}, Way::Gpu, f.name);
                    ++million;
                }
            if (million) std::printf("%llu million more blocks\n", (unsigned long long)million);
        }
        test_errors(physical);
        test_wrong_gpu(physical);
        test_first(physical);
        test_switch(physical);
        test_at_once(physical);
        test_end(physical);
    }
    if (g_instance) VK(vkDestroyInstance)(g_instance, nullptr);
    if (!tested && !g_failures) std::printf("skipped: no Vulkan GPU with BC textures\n");
    else std::printf(g_failures ? "%d failures\n" : "ok\n", g_failures);
    std::fflush(stdout);
    std::_Exit(g_failures ? 1 : tested ? 0 : 77);  // the transcoding workers still wait for work
}
