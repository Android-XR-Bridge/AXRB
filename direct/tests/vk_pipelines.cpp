// Host test of the pipelines compiled in the background (src/vk_pipelines.cpp)
// on a driver of its own: random sequences of what an app may do, from several
// threads, with slow and failing compiles. The driver here checks that every
// call it gets is valid: no object is used after its destruction, a pipeline is
// made from the description the app gave (the app overwrites its own as soon as
// the call returns), once, and it is the one that is bound.
//
//   axrb-vk-pipelines-test [seconds]     more random sequences for that long

#include "vk_pipelines.h"

#include "platform/faults.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <thread>

namespace {

using namespace axrb;
using namespace std::chrono_literals;

// Not a sleep, which takes up to 16 ms on Windows however short it is meant to be.
void spend(uint32_t microseconds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::microseconds(microseconds);
    while (std::chrono::steady_clock::now() < end) std::this_thread::yield();
}

std::atomic<int> g_failures{0};
void check(bool ok, const char* what, int line) {
    if (ok) return;
    if (++g_failures < 20) std::printf("FAIL line %d: %s\n", line, what);
}
#define CHECK(x) check((x), #x, __LINE__)

// --- the driver ---------------------------------------------------------------------------

constexpr uint32_t kFails = 1u << 30, kFailsOnce = 1u << 29;  // in a pipeline's number

struct FakeDevice {
    int magic = 0x5150;
};
struct FakePipeline {
    uint32_t number;  // of the app's, 0: made by the code under test
    VkDevice device;
};

struct Driver {
    std::mutex lock;
    std::set<VkDevice> devices;
    std::map<uint64_t, VkDevice> objects;  // everything but pipelines
    std::map<uint64_t, FakePipeline> pipelines;
    std::map<uint32_t, int> attempts;  // by number
    std::set<uint32_t> cached;
    std::map<uint64_t, std::vector<uint8_t>> caches;
    std::map<uint64_t, int> cache_users;  // creations that run with it
    std::set<uint64_t> cache_exclusive;   // being merged into
    uint64_t next = 0x7f0000001000;       // looks like an address
    std::atomic<int> compiling{0}, most_compiling{0}, without_picture{0}, asked{0};
    std::atomic<int> compile_us{0};
    std::atomic<bool> hold{false};      // compiles do not end
    std::atomic<bool> refuse_all{false};  // out of memory
    std::vector<uint32_t> bound;

    uint64_t object(VkDevice device) {
        std::lock_guard held(lock);
        CHECK(devices.count(device));
        next += 0x40;
        objects[next] = device;
        return next;
    }
    bool alive(VkDevice device, uint64_t handle) {
        std::lock_guard held(lock);
        const auto it = objects.find(handle);
        return it != objects.end() && it->second == device;
    }
    void destroy(VkDevice device, uint64_t handle) {
        std::lock_guard held(lock);
        const auto it = objects.find(handle);
        CHECK(it != objects.end() && it->second == device);
        CHECK(!cache_users[handle]);
        if (it != objects.end()) objects.erase(it);
    }
};
Driver driver;

template <typename H>
uint64_t u(H handle) { return reinterpret_cast<uint64_t>(handle); }

// What the description of pipeline `number` has in every array and structure:
// numbers derived from its own.
uint32_t mix(uint32_t number, uint32_t place) { return (number * 2654435761u) ^ (place * 0x9e3779b9u); }

// The number, from a description the driver got; the rest of it has to fit.
uint32_t read_description(VkDevice device, const VkGraphicsPipelineCreateInfo& c) {
    CHECK(c.sType == VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    CHECK(driver.alive(device, u(c.layout)));
    if (c.renderPass) CHECK(driver.alive(device, u(c.renderPass)));
    if (c.stageCount == 1 && !c.pStages[0].pSpecializationInfo) return 0;  // without_picture
    uint32_t number = 0;
    for (uint32_t i = 0; i < c.stageCount; ++i) {
        const auto& s = c.pStages[i];
        CHECK(driver.alive(device, u(s.module)) && std::strcmp(s.pName, i ? "fragment_main" : "vertex_main") == 0);
        const auto& z = *s.pSpecializationInfo;
        uint32_t values[2];
        CHECK(z.dataSize == sizeof values && z.mapEntryCount == 2 && z.pMapEntries[1].offset == 4 && z.pMapEntries[1].constantID == 7);
        std::memcpy(values, z.pData, sizeof values);
        if (i) CHECK(values[0] == number);
        number = values[0];
        CHECK(values[1] == mix(number, i));
        const auto* subgroup = static_cast<const VkPipelineShaderStageRequiredSubgroupSizeCreateInfo*>(s.pNext);
        CHECK(subgroup && subgroup->sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO &&
              subgroup->requiredSubgroupSize == mix(number, 10 + i) && !subgroup->pNext);
    }
    if (const auto* rendering = static_cast<const VkPipelineRenderingCreateInfo*>(c.pNext)) {
        CHECK(rendering->sType == VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO && rendering->colorAttachmentCount == 2);
        for (uint32_t i = 0; i < 2; ++i) CHECK(static_cast<uint32_t>(rendering->pColorAttachmentFormats[i]) == mix(number, 20 + i) % 100);
        const auto* rate = static_cast<const VkPipelineFragmentShadingRateStateCreateInfoKHR*>(rendering->pNext);
        CHECK(rate && rate->sType == VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_STATE_CREATE_INFO_KHR &&
              rate->fragmentSize.width == mix(number, 22) && !rate->pNext);
    }
    const auto& v = *c.pVertexInputState;
    CHECK(v.vertexBindingDescriptionCount == 1 && v.pVertexBindingDescriptions[0].stride == mix(number, 30));
    CHECK(v.vertexAttributeDescriptionCount == number % 5);
    for (uint32_t i = 0; i < v.vertexAttributeDescriptionCount; ++i) CHECK(v.pVertexAttributeDescriptions[i].offset == mix(number, 31 + i));
    const auto* divisor = static_cast<const VkPipelineVertexInputDivisorStateCreateInfoEXT*>(v.pNext);
    CHECK(divisor && divisor->vertexBindingDivisorCount == 1 && divisor->pVertexBindingDivisors[0].divisor == mix(number, 36));
    CHECK(c.pInputAssemblyState->topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP && !c.pTessellationState);
    CHECK(c.pViewportState->viewportCount == 1 && c.pViewportState->scissorCount == 1);
    CHECK(c.pViewportState->pScissors[0].extent.width == mix(number, 40));
    CHECK(static_cast<uint32_t>(c.pRasterizationState->cullMode) == mix(number, 41) % 4);
    CHECK(c.pMultisampleState->rasterizationSamples == VK_SAMPLE_COUNT_64_BIT && c.pMultisampleState->pSampleMask[0] == mix(number, 42) &&
          c.pMultisampleState->pSampleMask[1] == mix(number, 43));
    CHECK(c.pDepthStencilState->front.reference == mix(number, 44));
    CHECK(c.pColorBlendState->attachmentCount == 2 && c.pColorBlendState->pAttachments[1].colorWriteMask == mix(number, 45) % 16);
    CHECK(c.pDynamicState->dynamicStateCount == 2 && c.pDynamicState->pDynamicStates[1] == VK_DYNAMIC_STATE_STENCIL_REFERENCE);
    return number;
}

VkResult VKAPI_CALL CreateGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t count, const VkGraphicsPipelineCreateInfo* infos,
                                            const VkAllocationCallbacks* allocator, VkPipeline* out) {
    CHECK(!allocator);
    if (cache) {
        std::lock_guard held(driver.lock);
        CHECK(driver.objects.count(u(cache)) && !driver.cache_exclusive.count(u(cache)));
        ++driver.cache_users[u(cache)];
    }
    VkResult r = VK_SUCCESS;
    for (uint32_t i = 0; i < count; ++i) {
        out[i] = VK_NULL_HANDLE;
        const bool asking = infos[i].flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
        const uint32_t number = read_description(device, infos[i]);
        if (asking) {
            ++driver.asked;
            std::lock_guard held(driver.lock);
            if (!driver.cached.count(number)) {
                r = VK_PIPELINE_COMPILE_REQUIRED;
                continue;
            }
        } else {
            const int now = ++driver.compiling;
            for (int most = driver.most_compiling; now > most && !driver.most_compiling.compare_exchange_weak(most, now);) {}
            if (const int us = driver.compile_us) spend(us + number % (us + 1));
            while (driver.hold) std::this_thread::sleep_for(100us);
            CHECK(read_description(device, infos[i]) == number);  // all of it is still there
            --driver.compiling;
        }
        std::lock_guard held(driver.lock);
        CHECK(driver.devices.count(device));
        if (infos[i].flags & VK_PIPELINE_CREATE_DERIVATIVE_BIT) CHECK(driver.pipelines.count(u(infos[i].basePipelineHandle)));
        if (!asking && number) {
            const int attempt = ++driver.attempts[number];
            CHECK(attempt <= (driver.refuse_all || number & (kFails | kFailsOnce) ? 2 : 1));
            if (driver.refuse_all || number & kFails || (number & kFailsOnce && attempt == 1)) {
                r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
                continue;
            }
        } else if (!number) {
            ++driver.without_picture;
            if (driver.refuse_all) {
                r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
                continue;
            }
        }
        if (cache && !asking) driver.caches[u(cache)].resize(driver.caches[u(cache)].size() + 100, static_cast<uint8_t>(number));
        driver.next += 0x40;
        out[i] = reinterpret_cast<VkPipeline>(driver.next);
        driver.pipelines[driver.next] = {number, device};
    }
    if (cache) {
        std::lock_guard held(driver.lock);
        --driver.cache_users[u(cache)];
    }
    return r;
}
void VKAPI_CALL DestroyPipeline(VkDevice device, VkPipeline pipeline, const VkAllocationCallbacks*) {
    if (!pipeline) return;
    std::lock_guard held(driver.lock);
    const auto it = driver.pipelines.find(u(pipeline));
    CHECK(it != driver.pipelines.end() && it->second.device == device);
    if (it != driver.pipelines.end()) driver.pipelines.erase(it);
}
thread_local uint32_t t_bound = 0;  // number of the pipeline the thread bound last, ~0: none
void VKAPI_CALL CmdBindPipeline(VkCommandBuffer, VkPipelineBindPoint, VkPipeline pipeline) {
    std::lock_guard held(driver.lock);
    const auto it = driver.pipelines.find(u(pipeline));
    CHECK(it != driver.pipelines.end());
    if (it != driver.pipelines.end()) t_bound = it->second.number;
}
template <typename H>
void VKAPI_CALL Destroy(VkDevice device, H handle, const VkAllocationCallbacks*) {
    if (handle) driver.destroy(device, u(handle));
}
VkResult VKAPI_CALL CreateShaderModule(VkDevice device, const VkShaderModuleCreateInfo* info, const VkAllocationCallbacks*, VkShaderModule* out) {
    CHECK(info->pCode[0] == 0x07230203);
    *out = reinterpret_cast<VkShaderModule>(driver.object(device));
    return VK_SUCCESS;
}
VkResult VKAPI_CALL CreatePipelineCache(VkDevice device, const VkPipelineCacheCreateInfo*, const VkAllocationCallbacks*, VkPipelineCache* out) {
    *out = reinterpret_cast<VkPipelineCache>(driver.object(device));
    return VK_SUCCESS;
}
VkResult VKAPI_CALL GetPipelineCacheData(VkDevice device, VkPipelineCache cache, size_t* size, void* data) {
    CHECK(driver.alive(device, u(cache)));
    std::lock_guard held(driver.lock);
    const std::vector<uint8_t>& all = driver.caches[u(cache)];
    if (!data) {
        *size = all.size();
        return VK_SUCCESS;
    }
    const size_t n = std::min(*size, all.size());
    if (n) std::memcpy(data, all.data(), n);
    *size = n;
    return n < all.size() ? VK_INCOMPLETE : VK_SUCCESS;
}
VkResult VKAPI_CALL MergePipelineCaches(VkDevice device, VkPipelineCache target, uint32_t count, const VkPipelineCache* sources) {
    CHECK(driver.alive(device, u(target)));
    {
        std::lock_guard held(driver.lock);
        CHECK(!driver.cache_users[u(target)]);
        driver.cache_exclusive.insert(u(target));
    }
    std::this_thread::sleep_for(200us);
    std::lock_guard held(driver.lock);
    for (uint32_t i = 0; i < count; ++i) {
        const auto from = driver.caches[u(sources[i])];
        auto& to = driver.caches[u(target)];
        to.insert(to.end(), from.begin(), from.end());
    }
    driver.cache_exclusive.erase(u(target));
    return VK_SUCCESS;
}
uint64_t g_named = 0, g_private_object = 0;
VkResult VKAPI_CALL SetDebugUtilsObjectName(VkDevice, const VkDebugUtilsObjectNameInfoEXT* info) {
    g_named = info->objectHandle;
    return VK_SUCCESS;
}
VkResult VKAPI_CALL SetPrivateData(VkDevice, VkObjectType, uint64_t object, VkPrivateDataSlot, uint64_t) {
    g_private_object = object;
    return VK_SUCCESS;
}
VkResult VKAPI_CALL ExecutableProperties(VkDevice, const VkPipelineInfoKHR* info, uint32_t*, VkPipelineExecutablePropertiesKHR*) {
    std::lock_guard held(driver.lock);
    CHECK(driver.pipelines.count(u(info->pipeline)));
    return VK_SUCCESS;
}

bool g_has_extension = true, g_has_feature = true, g_creation_needs_no_extra = false;
VkResult VKAPI_CALL EnumerateExtensions(VkPhysicalDevice, const char*, uint32_t* count, VkExtensionProperties* out) {
    if (out && *count) std::strcpy(out->extensionName, VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME);
    *count = g_has_extension;
    return VK_SUCCESS;
}
void VKAPI_CALL GetFeatures2(VkPhysicalDevice, VkPhysicalDeviceFeatures2* all) {
    static_cast<VkPhysicalDevicePipelineCreationCacheControlFeatures*>(all->pNext)->pipelineCreationCacheControl = g_has_feature;
}

PFN_vkVoidFunction lookup(VkInstance, const char* name) {
    static const std::map<std::string, void*> functions{
#define X(f) {"vk" #f, reinterpret_cast<void*>(&f)}
        X(CreateGraphicsPipelines), X(DestroyPipeline), X(CmdBindPipeline), X(CreateShaderModule), X(CreatePipelineCache),
        X(GetPipelineCacheData), X(MergePipelineCaches), X(SetPrivateData),
#undef X
        {"vkDestroyShaderModule", reinterpret_cast<void*>(&Destroy<VkShaderModule>)},
        {"vkDestroyPipelineLayout", reinterpret_cast<void*>(&Destroy<VkPipelineLayout>)},
        {"vkDestroyRenderPass", reinterpret_cast<void*>(&Destroy<VkRenderPass>)},
        {"vkDestroyPipelineCache", reinterpret_cast<void*>(&Destroy<VkPipelineCache>)},
        {"vkSetDebugUtilsObjectNameEXT", reinterpret_cast<void*>(&SetDebugUtilsObjectName)},
        {"vkGetPipelineExecutablePropertiesKHR", reinterpret_cast<void*>(&ExecutableProperties)},
        {"vkEnumerateDeviceExtensionProperties", reinterpret_cast<void*>(&EnumerateExtensions)},
        {"vkGetPhysicalDeviceFeatures2", reinterpret_cast<void*>(&GetFeatures2)},
    };
    const auto it = functions.find(name);
    return it == functions.end() ? nullptr : reinterpret_cast<PFN_vkVoidFunction>(it->second);
}

// --- the app ------------------------------------------------------------------------------

const std::map<std::string, vkpipe::Override>& commands() {
    static const auto all = [] {
        std::map<std::string, vkpipe::Override> out;
        for (const auto& [name, fn] : vkpipe::overrides()) out[name] = fn;
        return out;
    }();
    return all;
}
template <typename T>
uint64_t slot(T v) {
    if constexpr (std::is_null_pointer_v<T>) return 0;
    else if constexpr (std::is_pointer_v<T>) return reinterpret_cast<uint64_t>(v);
    else return static_cast<uint64_t>(v);
}
template <typename... A>
VkResult call(const char* name, A... a) {
    const uint64_t slots[] = {slot(a)...};
    return static_cast<VkResult>(static_cast<int64_t>(commands().at(name)(slots)));
}

VkDevice create_device(VkDeviceCreateInfo info = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}, bool expect = true) {
    std::vector<const char*> extensions(info.ppEnabledExtensionNames, info.ppEnabledExtensionNames + info.enabledExtensionCount);
    vkpipe::DeviceFeatures features;
    vkpipe::prepare_device(VK_NULL_HANDLE, VK_NULL_HANDLE, info, extensions, features);
    CHECK(features.active == expect);
    static std::mutex lock;
    static std::vector<std::unique_ptr<FakeDevice>> made;  // for good: another device must not get the address
    std::unique_lock making(lock);
    const auto device = reinterpret_cast<VkDevice>(made.emplace_back(std::make_unique<FakeDevice>()).get());
    making.unlock();
    {
        std::lock_guard held(driver.lock);
        driver.devices.insert(device);
    }
    vkpipe::finish_device(features, VK_SUCCESS, device);
    return device;
}
void destroy_device(VkDevice device) {
    vkpipe::remove_device(device);
    std::lock_guard held(driver.lock);
    driver.devices.erase(device);
    for (auto it = driver.pipelines.begin(); it != driver.pipelines.end();) it = it->second.device == device ? driver.pipelines.erase(it) : std::next(it);
}

std::atomic<uint32_t> g_number{1};

// An address nobody may read. GCC's thread sanitizer does not survive a jump
// out of a signal handler, so there it is null.
#ifdef __SANITIZE_THREAD__
constexpr uintptr_t kNowhere = 0;
#else
constexpr uintptr_t kNowhere = 16;
#endif

// A pipeline's description in the app's memory, which it overwrites at once.
struct App {
    VkDevice device;
    uint32_t number;
    VkShaderModule modules[2];
    VkSpecializationMapEntry entries[2]{{3, 0, 4}, {7, 4, 4}};
    uint32_t constants[2][2];
    VkSpecializationInfo specialization[2];
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo subgroup[2];
    char names[2][16] = {"vertex_main", "fragment_main"};
    VkPipelineShaderStageCreateInfo stages[2];
    VkFormat formats[2];
    VkPipelineFragmentShadingRateStateCreateInfoKHR rate{VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_STATE_CREATE_INFO_KHR};
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    VkVertexInputBindingDescription binding{};
    VkVertexInputAttributeDescription attributes[5]{};
    VkVertexInputBindingDivisorDescriptionEXT divisor{};
    VkPipelineVertexInputDivisorStateCreateInfoEXT divisors{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT};
    VkPipelineVertexInputStateCreateInfo vertex{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    VkRect2D scissor{};
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    VkSampleMask mask[2];
    VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState blend[2]{};
    VkPipelineColorBlendStateCreateInfo blending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkDynamicState dynamic[2]{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    VkPipelineDynamicStateCreateInfo dynamics{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};

    App(VkDevice d, uint32_t n) : device(d), number(n) {
        for (uint32_t i = 0; i < 2; ++i) {
            modules[i] = reinterpret_cast<VkShaderModule>(driver.object(d));
            constants[i][0] = n;
            constants[i][1] = mix(n, i);
            specialization[i] = {2, entries, sizeof constants[i], constants[i]};
            subgroup[i] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, nullptr, mix(n, 10 + i)};
            stages[i] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, &subgroup[i], 0,
                         i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, modules[i], names[i], &specialization[i]};
            formats[i] = static_cast<VkFormat>(mix(n, 20 + i) % 100);
            mask[i] = mix(n, 42 + i);
        }
        rate.fragmentSize.width = mix(n, 22);
        rendering.pNext = &rate;
        rendering.colorAttachmentCount = 2;
        rendering.pColorAttachmentFormats = formats;
        binding.stride = mix(n, 30);
        for (uint32_t i = 0; i < 5; ++i) attributes[i].offset = mix(n, 31 + i);
        divisor.divisor = mix(n, 36);
        divisors.vertexBindingDivisorCount = 1;
        divisors.pVertexBindingDivisors = &divisor;
        vertex.pNext = &divisors;
        vertex.vertexBindingDescriptionCount = 1;
        vertex.pVertexBindingDescriptions = &binding;
        vertex.vertexAttributeDescriptionCount = n % 5;
        vertex.pVertexAttributeDescriptions = attributes;
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        scissor.extent.width = mix(n, 40);
        viewport.viewportCount = viewport.scissorCount = 1;
        viewport.pViewports = reinterpret_cast<const VkViewport*>(kNowhere);  // dynamic: ignored, and not to be read
        viewport.pScissors = &scissor;
        raster.cullMode = mix(n, 41) % 4;
        samples.rasterizationSamples = VK_SAMPLE_COUNT_64_BIT;
        samples.pSampleMask = mask;
        depth.front.reference = mix(n, 44);
        blend[1].colorWriteMask = mix(n, 45) % 16;
        blending.attachmentCount = 2;
        blending.pAttachments = blend;
        dynamics.dynamicStateCount = 2;
        dynamics.pDynamicStates = dynamic;
        if (n & 1) info.pNext = &rendering;
        else info.renderPass = reinterpret_cast<VkRenderPass>(driver.object(d));
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &vertex;
        info.pInputAssemblyState = &assembly;
        info.pTessellationState = reinterpret_cast<const VkPipelineTessellationStateCreateInfo*>(kNowhere);  // no such stage: ignored
        info.pViewportState = &viewport;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &samples;
        info.pDepthStencilState = &depth;
        info.pColorBlendState = &blending;
        info.pDynamicState = &dynamics;
        info.layout = reinterpret_cast<VkPipelineLayout>(driver.object(d));
    }
    // Everything the pipeline was made from, straight after its creation.
    void forget() {
        for (VkShaderModule m : modules) call("vkDestroyShaderModule", device, m, nullptr);
        call("vkDestroyPipelineLayout", device, info.layout, nullptr);
        call("vkDestroyRenderPass", device, info.renderPass, nullptr);
        std::memset(static_cast<void*>(this), 0xdd, sizeof *this);
    }
};

VkResult create(App& app, VkPipeline* out, VkPipelineCache cache = VK_NULL_HANDLE) {
    // The driver reads all of a description it is asked about; the pointers
    // that must not be read are for the copy alone.
    app.info.pTessellationState = nullptr;
    return call("vkCreateGraphicsPipelines", app.device, cache, 1, &app.info, nullptr, out);
}
VkPipeline make(VkDevice device, uint32_t number, VkPipelineCache cache = VK_NULL_HANDLE) {
    App app(device, number);
    VkPipeline out = VK_NULL_HANDLE;
    CHECK(create(app, &out, cache) == VK_SUCCESS && out);
    app.forget();
    return out;
}
uint32_t bind(VkPipeline pipeline) {
    t_bound = ~0u;
    call("vkCmdBindPipeline", nullptr, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    return t_bound;
}
void wait_idle() {
    while (!vkpipe::idle()) std::this_thread::sleep_for(1ms);
}

// --- the tests ----------------------------------------------------------------------------

void test_order() {
    const VkDevice device = create_device();
    // The driver has it: its own handle, nothing in the background.
    uint32_t n = g_number++;
    driver.cached.insert(n);
    VkPipeline p = make(device, n);
    CHECK(!vkpipe::is_stand_in(p) && driver.attempts[n] == 0 && bind(p) == n);
    call("vkDestroyPipeline", device, p, nullptr);

    // It does not: a stand-in at once, although compiles do not end.
    driver.hold = true;
    std::vector<VkPipeline> some;
    const uint32_t first = g_number.fetch_add(40);
    for (uint32_t i = 0; i < 40; ++i) some.push_back(make(device, first + i));
    for (VkPipeline s : some) CHECK(vkpipe::is_stand_in(s));
    // Names of what is not there yet are left out, without waiting.
    VkDebugUtilsObjectNameInfoEXT name{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT, nullptr, VK_OBJECT_TYPE_PIPELINE, u(some[0]), "x"};
    g_named = 0;
    CHECK(call("vkSetDebugUtilsObjectNameEXT", device, &name) == VK_SUCCESS && !g_named);
    // One is destroyed while it is compiled, others before anybody begins.
    call("vkDestroyPipeline", device, some[0], nullptr);
    for (uint32_t i = 30; i < 40; ++i) call("vkDestroyPipeline", device, some[i], nullptr);
    driver.hold = false;
    CHECK(bind(some[20]) == first + 20 && bind(some[1]) == first + 1);
    wait_idle();
    for (uint32_t i = 1; i < 30; ++i) CHECK(bind(some[i]) == first + i);
    for (uint32_t i = 30; i < 40; ++i) CHECK(driver.attempts[first + i] == 0);
    CHECK(call("vkSetDebugUtilsObjectNameEXT", device, &(name.objectHandle = u(some[1]), name)) == VK_SUCCESS && g_named && g_named != u(some[1]));
    name.objectType = VK_OBJECT_TYPE_IMAGE, name.objectHandle = u(some[1]);  // another kind of object, whatever its handle looks like
    CHECK(call("vkSetDebugUtilsObjectNameEXT", device, &name) == VK_SUCCESS && g_named == u(some[1]));
    CHECK(call("vkSetPrivateData", device, VK_OBJECT_TYPE_PIPELINE, u(some[2]), nullptr, 5) == VK_SUCCESS && driver.pipelines.count(g_private_object));
    VkPipelineInfoKHR info{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, nullptr, some[3]};
    CHECK(call("vkGetPipelineExecutablePropertiesKHR", device, &info, nullptr, nullptr) == VK_SUCCESS && info.pipeline == some[3]);
    // A handle whose pipeline is gone leads nowhere, also when its place is taken.
    const VkPipeline gone = some[39];
    const VkPipeline next = make(device, g_number++);
    CHECK((u(gone) & 0xfffff) == (u(next) & 0xfffff) && gone != next && bind(gone) == ~0u);
    call("vkDestroyPipeline", device, gone, nullptr);
    CHECK(bind(next) != ~0u);
    for (uint32_t i = 1; i < 30; ++i) call("vkDestroyPipeline", device, some[i], nullptr);
    call("vkDestroyPipeline", device, next, nullptr);
    call("vkDestroyPipeline", device, VK_NULL_HANDLE, nullptr);
    {
        std::lock_guard held(driver.lock);
        CHECK(driver.pipelines.empty() && driver.objects.empty());
    }
    destroy_device(device);
}

// Several in one call: those the driver has, those it has not, and one that is
// not understood here.
void test_several() {
    const VkDevice device = create_device();
    std::vector<std::unique_ptr<App>> apps;
    std::vector<VkGraphicsPipelineCreateInfo> infos;
    const uint32_t first = g_number.fetch_add(6);
    for (uint32_t i = 0; i < 6; ++i) {
        apps.push_back(std::make_unique<App>(device, first + i));
        apps[i]->info.pTessellationState = nullptr;
        if (i % 3 == 0) driver.cached.insert(first + i);
        if (i == 4) apps[i]->dynamic[0] = VK_DYNAMIC_STATE_LINE_STIPPLE_EXT;
        infos.push_back(apps[i]->info);
    }
    VkPipeline out[6];
    CHECK(call("vkCreateGraphicsPipelines", device, VK_NULL_HANDLE, 6, infos.data(), nullptr, out) == VK_SUCCESS);
    for (auto& app : apps) app->forget();
    for (uint32_t i = 0; i < 6; ++i) {
        CHECK(vkpipe::is_stand_in(out[i]) == (i == 1 || i == 2 || i == 5) && bind(out[i]) == first + i);
        call("vkDestroyPipeline", device, out[i], nullptr);
    }
    destroy_device(device);
}

// What is not known in every detail is compiled in the app's call.
void test_on_the_spot() {
    const VkDevice device = create_device();
    struct Unknown { VkStructureType type; const void* next; } unknown{VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO, nullptr};
    const std::function<void(App&)> changes[] = {
        [&](App& a) { a.rate.pNext = nullptr, a.stages[1].flags = 0, a.vertex.pNext = &a.divisors, a.raster.pNext = &unknown; },
        [](App& a) { a.info.flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR; },
        [](App& a) { a.info.flags = VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT; },
        [](App& a) { a.raster.rasterizerDiscardEnable = VK_TRUE; },
        [](App& a) { a.depth.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO; },
        [](App& a) { a.dynamic[0] = VK_DYNAMIC_STATE_SAMPLE_MASK_EXT; },
    };
    for (const auto& change : changes) {
        const uint32_t n = g_number++;
        App app(device, n);
        change(app);
        const bool asks = app.info.flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
        VkPipeline p = VK_NULL_HANDLE;
        CHECK(create(app, &p) == (asks ? VK_PIPELINE_COMPILE_REQUIRED : VK_SUCCESS));
        CHECK(asks ? !p : p && !vkpipe::is_stand_in(p) && driver.attempts[n] == 1);
        app.forget();
        call("vkDestroyPipeline", device, p, nullptr);
    }
    if (kNowhere) {  // a pointer to nowhere, where this driver does not look
        App app(device, g_number++);
        app.blending.pNext = reinterpret_cast<const void*>(kNowhere);
        VkPipeline p = VK_NULL_HANDLE;
        CHECK(create(app, &p) == VK_SUCCESS && p && !vkpipe::is_stand_in(p));
        app.forget();
        call("vkDestroyPipeline", device, p, nullptr);
    }
    // A derived pipeline whose base is a stand-in: the driver gets the real one.
    const VkPipeline base = make(device, g_number++);
    App app(device, g_number++);
    app.info.flags = VK_PIPELINE_CREATE_DERIVATIVE_BIT;
    app.info.basePipelineHandle = base;
    VkPipeline p = VK_NULL_HANDLE;
    CHECK(vkpipe::is_stand_in(base) && create(app, &p) == VK_SUCCESS && !vkpipe::is_stand_in(p));
    app.forget();
    call("vkDestroyPipeline", device, base, nullptr);
    call("vkDestroyPipeline", device, p, nullptr);
    destroy_device(device);
}

// An error comes when the app has already been told of success.
void test_errors() {
    VkDevice device = create_device();
    // At the second attempt it works. After an error the app hears about others itself.
    uint32_t n = g_number++ | kFailsOnce;
    VkPipeline p = make(device, n);
    CHECK(vkpipe::is_stand_in(p) && bind(p) == n && driver.attempts[n] == 2);
    VkPipeline q = make(device, g_number++);
    CHECK(!vkpipe::is_stand_in(q));
    App failing(device, g_number++ | kFails);
    VkPipeline none = p;
    CHECK(create(failing, &none) == VK_ERROR_OUT_OF_DEVICE_MEMORY && !none);
    failing.forget();
    call("vkDestroyPipeline", device, p, nullptr);
    call("vkDestroyPipeline", device, q, nullptr);
    destroy_device(device);

    // It never works: one that leaves no picture is bound.
    device = create_device();
    p = make(device, g_number++ | kFails);
    CHECK(vkpipe::is_stand_in(p) && bind(p) == 0 && driver.without_picture == 1);
    call("vkDestroyPipeline", device, p, nullptr);
    destroy_device(device);

    // Nothing works any more: nothing is bound, and nothing hangs.
    device = create_device();
    driver.hold = true;
    p = make(device, g_number++);
    driver.refuse_all = true;
    driver.hold = false;
    {
        std::lock_guard held(driver.lock);
        driver.attempts.clear();
    }
    CHECK(bind(p) == ~0u && bind(p) == ~0u);
    driver.refuse_all = false;
    App derived(device, g_number++);  // from the one that is not there
    derived.info.flags = VK_PIPELINE_CREATE_DERIVATIVE_BIT;
    derived.info.basePipelineHandle = p;
    CHECK(create(derived, &q) == VK_SUCCESS && !vkpipe::is_stand_in(q));
    derived.forget();
    call("vkDestroyPipeline", device, q, nullptr);
    call("vkDestroyPipeline", device, p, nullptr);
    destroy_device(device);
    std::lock_guard held(driver.lock);
    CHECK(driver.pipelines.empty() && driver.objects.empty());
}

void test_caches() {
    const VkDevice device = create_device();
    VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    VkPipelineCache cache, other, own;
    CHECK(call("vkCreatePipelineCache", device, &info, nullptr, &cache) == VK_SUCCESS);
    CHECK(call("vkCreatePipelineCache", device, &info, nullptr, &other) == VK_SUCCESS);
    info.flags = VK_PIPELINE_CACHE_CREATE_EXTERNALLY_SYNCHRONIZED_BIT;
    CHECK(call("vkCreatePipelineCache", device, &info, nullptr, &own) == VK_SUCCESS);
    // One thread at a time may use it, and that is the app's.
    VkPipeline p = make(device, g_number++, own);
    CHECK(!vkpipe::is_stand_in(p));
    call("vkDestroyPipeline", device, p, nullptr);

    // The data does not grow between the question for its size and the data.
    driver.compile_us = 500;
    std::vector<VkPipeline> some;
    for (int i = 0; i < 200; ++i) some.push_back(make(device, g_number++, cache));
    int while_open = 0;
    for (bool open = true; open;) {
        open = !vkpipe::idle();
        while_open += open;
        size_t size = 0;
        CHECK(call("vkGetPipelineCacheData", device, cache, &size, nullptr) == VK_SUCCESS);
        std::this_thread::sleep_for(1ms);
        std::vector<uint8_t> data(size + 1);
        const size_t asked = size;
        CHECK(call("vkGetPipelineCacheData", device, cache, &size, data.data()) == VK_SUCCESS && size == asked);
    }
    CHECK(while_open > 2);
    size_t size = 0;
    CHECK(call("vkGetPipelineCacheData", device, cache, &size, nullptr) == VK_SUCCESS && size == 200 * 100);
    // Merging into a cache that open jobs use (the driver here checks that none runs), with a thread that binds.
    for (int i = 0; i < 100; ++i) some.push_back(make(device, g_number++, cache));
    std::thread binder([&] { for (size_t i = some.size(); i-- > 200;) CHECK(bind(some[i]) != ~0u); });
    for (int i = 0; i < 5; ++i) CHECK(call("vkMergePipelineCaches", device, cache, 1, &other) == VK_SUCCESS);
    // The app is done with its cache; the jobs are not.
    call("vkDestroyPipelineCache", device, other, nullptr);
    binder.join();
    for (int i = 0; i < 20; ++i) some.push_back(make(device, g_number++, cache));
    call("vkDestroyPipelineCache", device, cache, nullptr);
    call("vkDestroyPipelineCache", device, own, nullptr);
    for (VkPipeline s : some) call("vkDestroyPipeline", device, s, nullptr);
    destroy_device(device);
    driver.compile_us = 0;
    std::lock_guard held(driver.lock);
    CHECK(driver.pipelines.empty() && driver.objects.empty());
}

// A device that goes while much is open: what nobody has begun is dropped.
void test_device_goes() {
    driver.compile_us = 20000;
    const VkDevice device = create_device();
    const uint32_t first = g_number.fetch_add(500);
    for (uint32_t i = 0; i < 500; ++i) make(device, first + i);
    const auto start = std::chrono::steady_clock::now();
    destroy_device(device);
    CHECK(std::chrono::steady_clock::now() - start < 1s);  // a compile takes 20 to 40 ms, all of them many seconds
    driver.compile_us = 0;
    int compiled = 0;
    std::lock_guard held(driver.lock);
    for (uint32_t i = 0; i < 500; ++i) compiled += driver.attempts[first + i];
    CHECK(compiled < 100 && driver.objects.empty());
}

void test_device_features() {
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    const char* names[] = {"VK_KHR_swapchain"};
    info.ppEnabledExtensionNames = names;
    info.enabledExtensionCount = 1;
    const auto prepared = [&](VkDeviceCreateInfo& ci, std::vector<const char*>& extensions, vkpipe::DeviceFeatures& f) {
        extensions.assign(info.ppEnabledExtensionNames, info.ppEnabledExtensionNames + info.enabledExtensionCount);
        ci = info;
        ci.ppEnabledExtensionNames = extensions.data();
        vkpipe::prepare_device(VK_NULL_HANDLE, VK_NULL_HANDLE, ci, extensions, f);
        return f.active;
    };
    VkDeviceCreateInfo ci;
    std::vector<const char*> extensions;
    {   // The app says nothing about it: a structure and the extension are added, and can be taken back.
        VkPhysicalDeviceFeatures2 app{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        info.pNext = &app;
        vkpipe::DeviceFeatures f;
        CHECK(prepared(ci, extensions, f) && ci.pNext == &f.own && f.own.pNext == &app && f.own.pipelineCreationCacheControl && !app.pNext);
        CHECK(ci.enabledExtensionCount == 2 && std::strcmp(ci.ppEnabledExtensionNames[1], VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME) == 0);
        CHECK(vkpipe::withdraw(ci, extensions, f) && ci.pNext == &app && ci.enabledExtensionCount == 1 && !vkpipe::withdraw(ci, extensions, f));
    }
    {   // It has the structure and does not want the feature: on during the call only.
        VkPhysicalDeviceVulkan13Features app{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        info.pNext = &app;
        vkpipe::DeviceFeatures f, g;
        CHECK(prepared(ci, extensions, f) && ci.pNext == &app && app.pipelineCreationCacheControl && ci.enabledExtensionCount == 1);
        vkpipe::finish_device(f, VK_ERROR_INITIALIZATION_FAILED, VK_NULL_HANDLE);
        CHECK(!app.pipelineCreationCacheControl);
        CHECK(prepared(ci, extensions, g) && vkpipe::withdraw(ci, extensions, g) && !app.pipelineCreationCacheControl);
    }
    {   // It wants it.
        VkPhysicalDevicePipelineCreationCacheControlFeatures app{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES, nullptr, VK_TRUE};
        info.pNext = &app;
        vkpipe::DeviceFeatures f;
        CHECK(prepared(ci, extensions, f) && ci.pNext == &app && !vkpipe::withdraw(ci, extensions, f) && app.pipelineCreationCacheControl);
    }
    info.pNext = nullptr;
    for (bool* missing : {&g_has_extension, &g_has_feature}) {  // the driver lacks it: as before
        *missing = false;
        const VkDevice device = create_device(info, false);
        const VkPipeline p = make(device, g_number++);
        CHECK(!vkpipe::is_stand_in(p));
        call("vkDestroyPipeline", device, p, nullptr);
        destroy_device(device);
        *missing = true;
    }
}

// Threads that do anything an app may, each with pipelines of its own, some of
// them shared for binding.
void test_random(uint32_t seed) {
    std::mt19937 dice(seed);
    driver.compile_us = dice() % 3 ? static_cast<int>(dice() % 300) : 0;
    const bool errors = dice() % 4 == 0;
    std::vector<VkDevice> devices{create_device()};
    if (dice() % 3 == 0) devices.push_back(create_device());
    std::vector<VkPipelineCache> caches;
    for (VkDevice device : devices) {
        VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        call("vkCreatePipelineCache", device, &info, nullptr, &caches.emplace_back());
    }
    // A shared pipeline is there before the threads begin and is bound by all of them at once.
    std::vector<std::pair<uint32_t, VkPipeline>> shared;
    for (int i = 0; i < 20; ++i) {
        const uint32_t n = g_number++;
        shared.emplace_back(n, make(devices[0], n, caches[0]));
    }
    std::vector<std::thread> threads;
    const int count = 1 + dice() % 6;
    for (int t = 0; t < count; ++t) {
        threads.emplace_back([&, t, seed = dice()] {
            std::mt19937 own(seed);
            const VkDevice device = devices[t % devices.size()];
            const VkPipelineCache cache = caches[t % devices.size()];
            std::vector<std::pair<uint32_t, VkPipeline>> mine;
            for (int step = 0; step < 300; ++step) {
                const uint32_t what = own() % 10;
                if (what < 4) {
                    uint32_t n = g_number++;
                    if (own() % 3 == 0) {
                        std::lock_guard held(driver.lock);
                        driver.cached.insert(n);
                    } else if (errors && own() % 40 == 0) {
                        n |= own() % 2 ? kFails : kFailsOnce;
                    }
                    App app(device, n);
                    VkPipeline p = VK_NULL_HANDLE;
                    const VkResult r = create(app, &p, own() % 2 ? cache : VK_NULL_HANDLE);
                    CHECK((r == VK_SUCCESS) == (p != VK_NULL_HANDLE) && (r == VK_SUCCESS || n & (kFails | kFailsOnce)));
                    app.forget();
                    if (p) mine.emplace_back(n, p);
                } else if (what < 7 && !mine.empty()) {
                    const auto& [n, p] = mine[own() % 4 ? mine.size() - 1 : own() % mine.size()];
                    const uint32_t bound = bind(p);
                    CHECK(bound == n || (n & kFails && bound == 0));
                } else if (what == 7) {
                    const auto& [n, p] = shared[own() % shared.size()];
                    CHECK(bind(p) == n);
                } else if (!mine.empty()) {
                    const size_t i = own() % mine.size();
                    call("vkDestroyPipeline", device, mine[i].second, nullptr);
                    mine[i] = mine.back();
                    mine.pop_back();
                }
                if (own() % 50 == 0) spend(own() % 500);
            }
            for (const auto& [n, p] : mine)
                if (own() % 8) call("vkDestroyPipeline", device, p, nullptr);  // some are left to the device's end
        });
    }
    for (auto& t : threads) t.join();
    for (size_t i = 0; i < devices.size(); ++i) {
        call("vkDestroyPipelineCache", devices[i], caches[i], nullptr);
        destroy_device(devices[i]);
    }
    driver.compile_us = 0;
    std::lock_guard held(driver.lock);
    CHECK(driver.pipelines.empty() && driver.objects.empty() && driver.compiling == 0);
    driver.cached.clear();
    driver.attempts.clear();
}

// Every command of the headers that takes a pipeline is either overridden or
// known never to see a stand-in (the list at vkpipe::overrides()).
std::string contents(const std::string& path) {
    std::ifstream in(path);
    std::stringstream all;
    all << in.rdbuf();
    return all.str();
}

// Headers newer than the table have further commands; no app gets to call those.
void test_every_command(const std::string& directory, const std::string& table) {
    std::string text;
    for (const char* file : {"vulkan_core.h", "vulkan_android.h", "vulkan_beta.h"}) text += contents(directory + "/" + file);
    CHECK(text.size() > 100000);
    const std::string entries = contents(table);
    const std::regex entry(R"x(\{"(vk\w+)", )x");
    std::set<std::string> offered;
    for (std::sregex_iterator it(entries.begin(), entries.end(), entry), end; it != end; ++it) offered.insert((*it)[1]);
    CHECK(offered.size() > 600);
    const std::string never_text =
        "vkCreateComputePipelines vkCreateRayTracingPipelinesNV vkCreateRayTracingPipelinesKHR vkCreateExecutionGraphPipelinesAMDX "
        "vkGetRayTracingShaderGroupHandlesKHR vkGetRayTracingShaderGroupHandlesNV vkGetRayTracingCaptureReplayShaderGroupHandlesKHR "
        "vkGetRayTracingShaderGroupStackSizeKHR vkCompileDeferredNV vkGetExecutionGraphPipelineScratchSizeAMDX "
        "vkGetExecutionGraphPipelineNodeIndexAMDX vkCmdUpdatePipelineIndirectBufferNV vkGetPipelineIndirectDeviceAddressNV "
        "vkGetPipelineIndirectMemoryRequirementsNV vkCmdBindPipelineShaderGroupNV vkCmdPreprocessGeneratedCommandsNV "
        "vkCmdExecuteGeneratedCommandsNV vkGetGeneratedCommandsMemoryRequirementsNV vkGetPipelineExecutableStatisticsKHR "
        "vkGetPipelineExecutableInternalRepresentationsKHR "
        // Takes a structure with any object's handle; AXRB never passes these on to the host.
        "vkSubmitDebugUtilsMessageEXT";
    std::set<std::string> never;
    std::istringstream words(never_text);
    for (std::string word; words >> word;) never.insert(word);
    // Structures with a pipeline or any object's handle in them, and their other names.
    std::set<std::string> carriers{"VkPipeline"};
    const std::regex structure(R"(typedef struct (\w+)\s*\{([^}]*)\})"), alias(R"(typedef (Vk\w+) (Vk\w+);)");
    for (std::sregex_iterator it(text.begin(), text.end(), structure), end; it != end; ++it)
        if (std::regex_search((*it)[2].str(), std::regex(R"(\bVkPipeline\b|uint64_t\s+object(Handle)?;)"))) carriers.insert((*it)[1]);
    for (std::sregex_iterator it(text.begin(), text.end(), alias), end; it != end; ++it)
        if (carriers.count((*it)[1])) carriers.insert((*it)[2]);
    CHECK(carriers.count("VkPipelineInfoEXT") && carriers.count("VkDebugMarkerObjectTagInfoEXT"));
    int found = 0;
    const std::regex command(R"(\(VKAPI_PTR \*PFN_(\w+)\)\(([^)]*)\))"), word(R"(\w+)");
    for (std::sregex_iterator it(text.begin(), text.end(), command), end; it != end; ++it) {
        const std::string name = (*it)[1], parameters = (*it)[2];
        bool takes = parameters.find("uint64_t objectHandle") != std::string::npos || std::regex_search(parameters, std::regex(R"(uint64_t\s+objectHandle)"));
        for (std::sregex_iterator w(parameters.begin(), parameters.end(), word); w != end; ++w) takes |= carriers.count(w->str()) != 0;
        if (!takes || !offered.count(name)) continue;
        ++found;
        if (!commands().count(name) && !never.count(name)) {
            std::printf("%s takes a pipeline: override it, or say why it never sees a stand-in\n", name.c_str());
            ++g_failures;
        }
    }
    CHECK(found > 25);
}

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // what failed is seen also if the test then hangs
#ifndef _WIN32
    axrb::faults::install(nullptr);  // pointers that cannot be read, see test_several
#endif
    vkpipe::init(lookup, 4);
    const double seconds = argc > 1 ? std::atof(argv[1]) : 4;
    const std::pair<const char*, std::function<void()>> tests[] = {
        {"every command", [] { test_every_command(AXRB_VULKAN_HEADERS "/vulkan", AXRB_VULKAN_COMMANDS); }},
        {"device features", test_device_features},
        {"order", test_order},
        {"several in a call", test_several},
        {"on the spot", test_on_the_spot},
        {"errors", test_errors},
        {"caches", test_caches},
        {"device goes", test_device_goes},
    };
    for (const auto& [name, test] : tests) {
        std::printf("%s\n", name);
        test();
    }
    const auto start = std::chrono::steady_clock::now();
    uint32_t rounds = 0;
    while (std::chrono::steady_clock::now() - start < std::chrono::duration<double>(seconds) && !g_failures) test_random(++rounds);
    CHECK(driver.most_compiling > 1);
    if (g_failures) {
        std::printf("VK_PIPELINES_FAIL (%d)\n", g_failures.load());
        return 1;
    }
    std::printf("VK_PIPELINES_PASS (%u random rounds, %u pipelines)\n", rounds, g_number.load());
    return 0;
}
