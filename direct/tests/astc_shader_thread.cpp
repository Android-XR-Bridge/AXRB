// Host test of when the GPU's ASTC transcoder (runtime/vulkan/texture/gpu_astc.h) has its
// shader, on a device made here whose compiler is slow: in the constructor, as the emulator's
// layer and the ART-based mode have it, and on a thread, as the HLE runtime does.

#include "texture/gpu_astc.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>

namespace {

using axrb::texture::GpuAstc;
using namespace std::chrono_literals;

int g_failures = 0;
void check(bool ok, const char* what, int line) {
    if (!ok) ++g_failures, std::printf("FAIL line %d: %s\n", line, what);
}
#define CHECK(x) check((x), #x, __LINE__)

// The device: counts what exists, compiles while g_compiling is set, or fails.
std::atomic<int> g_objects{0};
std::atomic<bool> g_compiling{false}, g_begun{false};
bool g_broken = false, g_no_command = false;
std::thread::id g_compiled_by;

// What the thread said when it was done: -1 nothing yet, 0 failed, 1 compiled.
std::atomic<int> g_said{-1};
void report(bool compiled, double milliseconds) {
    CHECK(milliseconds >= 0);
    g_said = compiled;
}

template <class T>
VkResult made(T* out) { *out = reinterpret_cast<T>(uintptr_t(++g_objects + 100)); return VK_SUCCESS; }
template <class T, class Info>
VkResult VKAPI_CALL create(VkDevice, const Info*, const VkAllocationCallbacks*, T* out) { return made(out); }
template <class T>
void VKAPI_CALL destroy(VkDevice, T, const VkAllocationCallbacks*) { --g_objects; }
VkResult VKAPI_CALL create_pipelines(VkDevice, VkPipelineCache, uint32_t, const VkComputePipelineCreateInfo*, const VkAllocationCallbacks*, VkPipeline* out) {
    g_compiled_by = std::this_thread::get_id();
    g_begun = true;
    while (g_compiling) std::this_thread::sleep_for(1ms);
    if (g_broken) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    return made(out);
}
VkResult VKAPI_CALL allocate_sets(VkDevice, const VkDescriptorSetAllocateInfo*, VkDescriptorSet* out) { return made(out); }
VkResult VKAPI_CALL free_sets(VkDevice, VkDescriptorPool, uint32_t, const VkDescriptorSet*) { --g_objects; return VK_SUCCESS; }
VkResult VKAPI_CALL allocate_commands(VkDevice, const VkCommandBufferAllocateInfo*, VkCommandBuffer* out) { *out = reinterpret_cast<VkCommandBuffer>(uintptr_t(7)); return VK_SUCCESS; }
void VKAPI_CALL free_commands(VkDevice, VkCommandPool, uint32_t, const VkCommandBuffer*) {}
VkResult VKAPI_CALL set_loader_data(VkDevice, void*) { return VK_SUCCESS; }
void VKAPI_CALL update_sets(VkDevice, uint32_t, const VkWriteDescriptorSet*, uint32_t, const VkCopyDescriptorSet*) {}
VkResult VKAPI_CALL begin(VkCommandBuffer, const VkCommandBufferBeginInfo*) { return VK_SUCCESS; }
VkResult VKAPI_CALL end(VkCommandBuffer) { return VK_SUCCESS; }
void VKAPI_CALL bind_pipeline(VkCommandBuffer, VkPipelineBindPoint, VkPipeline) {}
void VKAPI_CALL bind_sets(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t, const VkDescriptorSet*, uint32_t, const uint32_t*) {}
void VKAPI_CALL push(VkCommandBuffer, VkPipelineLayout, VkShaderStageFlags, uint32_t, uint32_t, const void*) {}
void VKAPI_CALL dispatch(VkCommandBuffer, uint32_t, uint32_t, uint32_t) {}
void VKAPI_CALL barrier(VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags, uint32_t, const VkMemoryBarrier*, uint32_t,
                        const VkBufferMemoryBarrier*, uint32_t, const VkImageMemoryBarrier*) {}

PFN_vkVoidFunction VKAPI_CALL lookup(VkDevice, const char* name) {
    if (g_no_command && !std::strcmp(name, "vkCmdDispatch")) return nullptr;
#define COMMAND(vk, function) \
    if (!std::strcmp(name, #vk)) return reinterpret_cast<PFN_vkVoidFunction>(static_cast<PFN_##vk>(function))
    COMMAND(vkCreateShaderModule, create);
    COMMAND(vkDestroyShaderModule, destroy);
    COMMAND(vkCreateDescriptorSetLayout, create);
    COMMAND(vkDestroyDescriptorSetLayout, destroy);
    COMMAND(vkCreatePipelineLayout, create);
    COMMAND(vkDestroyPipelineLayout, destroy);
    COMMAND(vkCreateComputePipelines, create_pipelines);
    COMMAND(vkDestroyPipeline, destroy);
    COMMAND(vkCreateDescriptorPool, create);
    COMMAND(vkDestroyDescriptorPool, destroy);
    COMMAND(vkCreateCommandPool, create);
    COMMAND(vkDestroyCommandPool, destroy);
    COMMAND(vkAllocateDescriptorSets, allocate_sets);
    COMMAND(vkFreeDescriptorSets, free_sets);
    COMMAND(vkUpdateDescriptorSets, update_sets);
    COMMAND(vkAllocateCommandBuffers, allocate_commands);
    COMMAND(vkFreeCommandBuffers, free_commands);
    COMMAND(vkBeginCommandBuffer, begin);
    COMMAND(vkEndCommandBuffer, end);
    COMMAND(vkCmdBindPipeline, bind_pipeline);
    COMMAND(vkCmdBindDescriptorSets, bind_sets);
    COMMAND(vkCmdPushConstants, push);
    COMMAND(vkCmdDispatch, dispatch);
    COMMAND(vkCmdPipelineBarrier, barrier);
#undef COMMAND
    return nullptr;
}

std::unique_ptr<GpuAstc> make() { return std::make_unique<GpuAstc>(reinterpret_cast<VkDevice>(uintptr_t(1)), lookup, set_loader_data); }
std::shared_ptr<GpuAstc::Job> record(GpuAstc& gpu) { return gpu.record(0, reinterpret_cast<VkBuffer>(uintptr_t(2)), 64, {GpuAstc::Push{}}, {1}); }
// Until the thread has come to an end, one way or the other.
bool says(bool compiled) {
    for (int i = 0; i < 5000 && g_said < 0; ++i) std::this_thread::sleep_for(1ms);
    return g_said.exchange(-1) == int(compiled);
}

}  // namespace

int main() {
    // In the constructor: there when it returns.
    auto gpu = make();
    CHECK(g_compiled_by == std::this_thread::get_id() && gpu->ready() && record(*gpu));
    gpu.reset();
    g_broken = true;
    gpu = make();
    CHECK(!gpu->ready() && !record(*gpu));
    gpu.reset();
    g_broken = false;
    CHECK(g_objects == 0);

    CHECK(g_said == -1);

    GpuAstc::on_a_thread = report;
    // Nothing to record with until it is there; the GPU's format all the time.
    g_compiling = true;
    gpu = make();
    CHECK(gpu->ready() && !record(*gpu));
    g_compiling = false;
    CHECK(says(true) && gpu->ready() && record(*gpu) && g_compiled_by != std::this_thread::get_id());
    gpu.reset();
    CHECK(g_objects == 0);
    // It fails, or the device lacks a command: the format stays, and the CPU does it all.
    for (bool* const wrong : {&g_broken, &g_no_command}) {
        *wrong = true;
        gpu = make();
        CHECK(says(false) && gpu->ready() && !record(*gpu));
        gpu.reset();
        *wrong = false;
        CHECK(g_objects == 0);
    }
    // The device goes while it is being compiled.
    g_begun = false;
    g_compiling = true;
    gpu = make();
    std::thread later([] {
        while (!g_begun) std::this_thread::sleep_for(1ms);
        g_compiling = false;
    });
    gpu.reset();
    later.join();
    CHECK(says(true) && g_objects == 0);

    std::puts(g_failures ? "ASTC_SHADER_THREAD_FAIL" : "ASTC_SHADER_THREAD_PASS");
    return g_failures != 0;
}
