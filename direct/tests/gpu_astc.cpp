// Host test of the GPU transcoder's bookkeeping (runtime/vulkan/texture/gpu_astc.h) on a device
// made here: how many uploads can be in flight for the HLE runtime and for the others, that
// descriptor sets and command buffers go back to the pool they are from, in any order and from
// several threads, what happens at the limit and after errors, and that nothing outlives the
// transcoder.

#include "texture/gpu_astc.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <random>
#include <set>
#include <thread>
#include <vector>

namespace {

std::atomic<int> g_failures{0};
void check(bool ok, const char* what, int line) {
    if (ok) return;
    if (++g_failures < 20) std::printf("FAIL line %d: %s\n", line, what);
}
#define CHECK(x) check((x), #x, __LINE__)

using axrb::texture::GpuAstc;
using Jobs = std::vector<std::shared_ptr<GpuAstc::Job>>;

// The device. A pool holds what it was created for and must not be used by two threads at
// once (Vulkan leaves that to the caller), which `busy` notices.
struct Pool {
    uint32_t max = 0, descriptors = 0;
    std::set<VkDescriptorSet> sets;
    std::atomic<bool> busy{false};
};
struct CommandPool;
struct Command { CommandPool* pool; };
struct CommandPool {
    uint32_t family = 0;
    std::set<Command*> commands;
    std::atomic<bool> busy{false};
};
template <class P>
struct Busy {
    explicit Busy(P* p) : pool(p) { CHECK(!pool->busy.exchange(true)); }
    ~Busy() { pool->busy = false; }
    P* pool;
};
Busy<CommandPool> recording(VkCommandBuffer command) { return Busy<CommandPool>(reinterpret_cast<Command*>(command)->pool); }

std::set<Pool*> g_pools;
std::set<CommandPool*> g_command_pools;
int g_pools_made = 0, g_command_pools_made = 0;  // since the transcoder was made
std::atomic<int> g_objects{0};                   // everything else that has to be destroyed
std::atomic<uintptr_t> g_next{1};                // handles
bool g_no_pools = false, g_no_command_pools = false, g_no_commands = false;

template <class T>
VkResult make(T* out) { ++g_objects; *out = reinterpret_cast<T>(g_next++); return VK_SUCCESS; }
template <class T>
void VKAPI_CALL drop(VkDevice, T handle, const VkAllocationCallbacks*) { CHECK(handle); --g_objects; }

VkResult VKAPI_CALL create_module(VkDevice, const VkShaderModuleCreateInfo*, const VkAllocationCallbacks*, VkShaderModule* out) { return make(out); }
VkResult VKAPI_CALL create_set_layout(VkDevice, const VkDescriptorSetLayoutCreateInfo*, const VkAllocationCallbacks*, VkDescriptorSetLayout* out) { return make(out); }
VkResult VKAPI_CALL create_layout(VkDevice, const VkPipelineLayoutCreateInfo*, const VkAllocationCallbacks*, VkPipelineLayout* out) { return make(out); }
VkResult VKAPI_CALL create_pipelines(VkDevice, VkPipelineCache, uint32_t, const VkComputePipelineCreateInfo*, const VkAllocationCallbacks*, VkPipeline* out) { return make(out); }
VkResult VKAPI_CALL create_command_pool(VkDevice, const VkCommandPoolCreateInfo* info, const VkAllocationCallbacks*, VkCommandPool* out) {
    *out = reinterpret_cast<VkCommandPool>(uintptr_t(0xbad));  // undefined after an error
    if (g_no_command_pools) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    auto* pool = new CommandPool;
    pool->family = info->queueFamilyIndex;
    g_command_pools.insert(pool);
    ++g_command_pools_made;
    *out = reinterpret_cast<VkCommandPool>(pool);
    return VK_SUCCESS;
}
void VKAPI_CALL destroy_command_pool(VkDevice, VkCommandPool handle, const VkAllocationCallbacks*) {
    auto* pool = reinterpret_cast<CommandPool*>(handle);
    CHECK(g_command_pools.erase(pool) == 1);
    for (Command* command : pool->commands) delete command;
    delete pool;
}
VkResult VKAPI_CALL create_pool(VkDevice, const VkDescriptorPoolCreateInfo* info, const VkAllocationCallbacks*, VkDescriptorPool* out) {
    *out = reinterpret_cast<VkDescriptorPool>(uintptr_t(0xbad));  // undefined after an error
    if (g_no_pools) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    CHECK(info->flags & VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT);
    auto* pool = new Pool;
    pool->max = info->maxSets;
    pool->descriptors = info->pPoolSizes[0].descriptorCount;
    g_pools.insert(pool);
    ++g_pools_made;
    *out = reinterpret_cast<VkDescriptorPool>(pool);
    return VK_SUCCESS;
}
void VKAPI_CALL destroy_pool(VkDevice, VkDescriptorPool handle, const VkAllocationCallbacks*) {
    auto* pool = reinterpret_cast<Pool*>(handle);
    CHECK(g_pools.erase(pool) == 1);
    CHECK(pool->sets.empty());
    delete pool;
}
VkResult VKAPI_CALL allocate_sets(VkDevice, const VkDescriptorSetAllocateInfo* info, VkDescriptorSet* out) {
    auto* pool = reinterpret_cast<Pool*>(info->descriptorPool);
    Busy<Pool> busy(pool);
    CHECK(info->descriptorSetCount == 1);
    *out = VK_NULL_HANDLE;
    if (pool->sets.size() == pool->max || 2 * (pool->sets.size() + 1) > pool->descriptors) return VK_ERROR_OUT_OF_POOL_MEMORY;
    *out = reinterpret_cast<VkDescriptorSet>(g_next++);
    pool->sets.insert(*out);
    return VK_SUCCESS;
}
VkResult VKAPI_CALL free_sets(VkDevice, VkDescriptorPool handle, uint32_t count, const VkDescriptorSet* sets) {
    auto* pool = reinterpret_cast<Pool*>(handle);
    Busy<Pool> busy(pool);
    CHECK(count == 1 && pool->sets.erase(*sets) == 1);  // its own set, and only once
    return VK_SUCCESS;
}
void VKAPI_CALL update_sets(VkDevice, uint32_t, const VkWriteDescriptorSet*, uint32_t, const VkCopyDescriptorSet*) {}
VkResult VKAPI_CALL allocate_commands(VkDevice, const VkCommandBufferAllocateInfo* info, VkCommandBuffer* out) {
    auto* pool = reinterpret_cast<CommandPool*>(info->commandPool);
    Busy<CommandPool> busy(pool);
    *out = VK_NULL_HANDLE;
    if (g_no_commands) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    auto* command = new Command{pool};
    pool->commands.insert(command);
    *out = reinterpret_cast<VkCommandBuffer>(command);
    return VK_SUCCESS;
}
void VKAPI_CALL free_commands(VkDevice, VkCommandPool handle, uint32_t count, const VkCommandBuffer* commands) {
    auto* pool = reinterpret_cast<CommandPool*>(handle);
    Busy<CommandPool> busy(pool);
    auto* command = reinterpret_cast<Command*>(*commands);
    CHECK(count == 1 && pool->commands.erase(command) == 1);
    delete command;
}
VkResult VKAPI_CALL begin(VkCommandBuffer c, const VkCommandBufferBeginInfo*) { auto busy = recording(c); return VK_SUCCESS; }
VkResult VKAPI_CALL end(VkCommandBuffer c) { auto busy = recording(c); return VK_SUCCESS; }
void VKAPI_CALL bind_pipeline(VkCommandBuffer c, VkPipelineBindPoint, VkPipeline) { auto busy = recording(c); }
void VKAPI_CALL bind_sets(VkCommandBuffer c, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t, const VkDescriptorSet*, uint32_t, const uint32_t*) { auto busy = recording(c); }
void VKAPI_CALL push(VkCommandBuffer c, VkPipelineLayout, VkShaderStageFlags, uint32_t, uint32_t, const void*) { auto busy = recording(c); }
void VKAPI_CALL dispatch(VkCommandBuffer c, uint32_t, uint32_t, uint32_t) { auto busy = recording(c); }
void VKAPI_CALL barrier(VkCommandBuffer c, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags, uint32_t, const VkMemoryBarrier*,
                        uint32_t, const VkBufferMemoryBarrier*, uint32_t, const VkImageMemoryBarrier*) { auto busy = recording(c); }
VkResult VKAPI_CALL loader_data(VkDevice, void*) { return VK_SUCCESS; }

PFN_vkVoidFunction VKAPI_CALL get_proc(VkDevice, const char* name) {
    const struct { const char* name; PFN_vkVoidFunction fn; } table[] = {
        {"vkCreateShaderModule", reinterpret_cast<PFN_vkVoidFunction>(&create_module)},
        {"vkDestroyShaderModule", reinterpret_cast<PFN_vkVoidFunction>(&drop<VkShaderModule>)},
        {"vkCreateDescriptorSetLayout", reinterpret_cast<PFN_vkVoidFunction>(&create_set_layout)},
        {"vkDestroyDescriptorSetLayout", reinterpret_cast<PFN_vkVoidFunction>(&drop<VkDescriptorSetLayout>)},
        {"vkCreatePipelineLayout", reinterpret_cast<PFN_vkVoidFunction>(&create_layout)},
        {"vkDestroyPipelineLayout", reinterpret_cast<PFN_vkVoidFunction>(&drop<VkPipelineLayout>)},
        {"vkCreateComputePipelines", reinterpret_cast<PFN_vkVoidFunction>(&create_pipelines)},
        {"vkDestroyPipeline", reinterpret_cast<PFN_vkVoidFunction>(&drop<VkPipeline>)},
        {"vkCreateDescriptorPool", reinterpret_cast<PFN_vkVoidFunction>(&create_pool)},
        {"vkDestroyDescriptorPool", reinterpret_cast<PFN_vkVoidFunction>(&destroy_pool)},
        {"vkAllocateDescriptorSets", reinterpret_cast<PFN_vkVoidFunction>(&allocate_sets)},
        {"vkFreeDescriptorSets", reinterpret_cast<PFN_vkVoidFunction>(&free_sets)},
        {"vkUpdateDescriptorSets", reinterpret_cast<PFN_vkVoidFunction>(&update_sets)},
        {"vkCreateCommandPool", reinterpret_cast<PFN_vkVoidFunction>(&create_command_pool)},
        {"vkDestroyCommandPool", reinterpret_cast<PFN_vkVoidFunction>(&destroy_command_pool)},
        {"vkAllocateCommandBuffers", reinterpret_cast<PFN_vkVoidFunction>(&allocate_commands)},
        {"vkFreeCommandBuffers", reinterpret_cast<PFN_vkVoidFunction>(&free_commands)},
        {"vkBeginCommandBuffer", reinterpret_cast<PFN_vkVoidFunction>(&begin)},
        {"vkEndCommandBuffer", reinterpret_cast<PFN_vkVoidFunction>(&end)},
        {"vkCmdBindPipeline", reinterpret_cast<PFN_vkVoidFunction>(&bind_pipeline)},
        {"vkCmdBindDescriptorSets", reinterpret_cast<PFN_vkVoidFunction>(&bind_sets)},
        {"vkCmdPushConstants", reinterpret_cast<PFN_vkVoidFunction>(&push)},
        {"vkCmdDispatch", reinterpret_cast<PFN_vkVoidFunction>(&dispatch)},
        {"vkCmdPipelineBarrier", reinterpret_cast<PFN_vkVoidFunction>(&barrier)},
    };
    for (const auto& entry : table)
        if (!std::strcmp(entry.name, name)) return entry.fn;
    return nullptr;
}

constexpr int kPool = 128, kMost = 4096;

std::shared_ptr<GpuAstc::Job> upload(GpuAstc& gpu, uint32_t family = 0) {
    auto job = gpu.record(family, reinterpret_cast<VkBuffer>(uintptr_t(1)), 1024, {GpuAstc::Push{}}, {1});
    if (job) CHECK(reinterpret_cast<Command*>(job->command)->pool->family == family);
    return job;
}
// Records up to `count` uploads; how many the GPU took.
int record(GpuAstc& gpu, Jobs& jobs, int count, uint32_t family = 0) {
    for (int i = 0; i < count; ++i) {
        auto job = upload(gpu, family);
        if (!job) return i;
        jobs.push_back(std::move(job));
    }
    return count;
}
bool in_use(size_t uploads) {
    size_t sets = 0, commands = 0;
    for (const Pool* pool : g_pools) sets += pool->sets.size();
    for (const CommandPool* pool : g_command_pools) commands += pool->commands.size();
    return sets == uploads && commands == uploads;
}
// The HLE runtime's blocks: one command pool each, and a descriptor pool besides the transcoder's own.
bool blocks(size_t count) { return g_command_pools.size() == count && g_pools.size() == count + 1; }

struct Gpu {
    explicit Gpu(bool hle) {
        axrb::texture::configure_hle_textures(hle);
        g_pools_made = g_command_pools_made = 0;
        gpu = std::make_unique<GpuAstc>(reinterpret_cast<VkDevice>(uintptr_t(1)), &get_proc, &loader_data);
        CHECK(gpu->ready());
        CHECK(blocks(0));
    }
    ~Gpu() {
        gpu.reset();
        CHECK(g_pools.empty() && g_command_pools.empty());
        CHECK(g_objects == 0);
    }
    GpuAstc& operator*() { return *gpu; }
    std::unique_ptr<GpuAstc> gpu;
};

// The emulator's layer and the ART-based mode: one descriptor pool, the CPU for what does not
// fit, and a command pool for each upload.
void test_others() {
    Gpu gpu(false);
    Jobs jobs;
    CHECK(record(*gpu, jobs, 500) == kPool);
    CHECK(in_use(kPool) && g_command_pools.size() == kPool);
    CHECK(!upload(*gpu));
    jobs.erase(jobs.begin() + 5);
    CHECK(g_command_pools.size() == kPool - 1);
    CHECK(record(*gpu, jobs, 2) == 1);
    jobs.clear();
    CHECK(record(*gpu, jobs, 500, 1) == kPool);
    jobs.clear();
    CHECK(g_pools_made == 1 && g_command_pools_made == 2 * kPool + 1);
}

void test_blocks() {
    Gpu gpu(true);
    Jobs jobs;
    std::mt19937 random(1);
    CHECK(record(*gpu, jobs, kPool) == kPool);
    CHECK(blocks(1));  // the next only when needed
    CHECK(record(*gpu, jobs, 1) == 1);
    CHECK(blocks(2));
    CHECK(record(*gpu, jobs, 500 - kPool - 1) == 500 - kPool - 1);
    CHECK(blocks(4) && in_use(500));
    // Finished in another order, some of them, and again: the free places are found.
    for (int round = 0; round < 20; ++round) {
        std::shuffle(jobs.begin(), jobs.end(), random);
        const int done = int(random() % jobs.size()) + 1;
        jobs.resize(jobs.size() - done);
        CHECK(in_use(jobs.size()));
        CHECK(record(*gpu, jobs, done) == done);
        CHECK(blocks(4));
    }
    jobs.clear();
    CHECK(blocks(1) && in_use(0));  // one stays
    // A few at a time make nothing new.
    const int made = g_command_pools_made;
    for (int round = 0; round < 100; ++round) {
        CHECK(record(*gpu, jobs, 100) == 100);
        jobs.clear();
    }
    CHECK(blocks(1) && g_command_pools_made == made);
}

// Uploads on several queue families do not share command pools.
void test_families() {
    Gpu gpu(true);
    Jobs graphics, transfer;
    for (int round = 0; round < 3; ++round) {
        CHECK(record(*gpu, graphics, 200, 0) == 200);
        CHECK(record(*gpu, transfer, 200, 2) == 200);
        CHECK(blocks(4) && in_use(400));
        graphics.clear();
        CHECK(blocks(3));
        CHECK(record(*gpu, transfer, 100, 2) == 100);  // in a place between graphics' and its own
        transfer.clear();
        CHECK(blocks(2) && in_use(0));  // one for each
    }
}

// A game that never lets its command buffers finish.
void test_limit() {
    Gpu gpu(true);
    Jobs jobs;
    CHECK(record(*gpu, jobs, 2 * kMost) == kMost);
    CHECK(blocks(kMost / kPool) && in_use(kMost));
    CHECK(!upload(*gpu) && !upload(*gpu, 1));
    for (const size_t at : {size_t(0), size_t(kPool), size_t(1000), jobs.size() - 4}) jobs.erase(jobs.begin() + ptrdiff_t(at));
    CHECK(record(*gpu, jobs, 5) == 4);
    jobs.clear();
    CHECK(blocks(1) && in_use(0));
}

// Out of memory: that upload goes to the CPU, nothing is lost, and later ones work again.
void test_errors() {
    Gpu gpu(true);
    Jobs jobs;
    for (bool* missing : {&g_no_pools, &g_no_command_pools, &g_no_commands}) {
        for (const int already : {0, 5, kPool}) {
            CHECK(record(*gpu, jobs, already) == already);
            *missing = true;
            const bool room = missing != &g_no_commands && already == 5;
            for (int i = 0; i < 3; ++i) CHECK((upload(*gpu) != nullptr) == room);
            *missing = false;
            CHECK(in_use(jobs.size()));
            CHECK(record(*gpu, jobs, 2 * kPool) == 2 * kPool);
            jobs.clear();
            CHECK(in_use(0));
        }
        CHECK(blocks(1));
        gpu.gpu.reset();  // and before the first block
        gpu.gpu = std::make_unique<GpuAstc>(reinterpret_cast<VkDevice>(uintptr_t(1)), &get_proc, &loader_data);
        *missing = true;
        CHECK(!upload(*gpu));
        *missing = false;
        CHECK(in_use(0));
    }
}

void test_threads() {
    Gpu gpu(true);
    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < 4; ++t)
        threads.emplace_back([&gpu, t] {
            std::mt19937 random(t);
            Jobs jobs;
            for (int round = 0; round < 60; ++round) {
                const int count = int(random() % 300);
                CHECK(record(*gpu, jobs, count, t % 2) == count);
                std::shuffle(jobs.begin(), jobs.end(), random);
                jobs.resize(jobs.size() - random() % (jobs.size() + 1));
                if (jobs.size() > 600) jobs.clear();
            }
        });
    for (auto& thread : threads) thread.join();
    CHECK(blocks(2) && in_use(0));
}

}  // namespace

int main() {
    CHECK(!axrb::texture::hle_textures());  // off unless a runtime asks for it
    test_others();
    test_blocks();
    test_families();
    test_limit();
    test_errors();
    test_threads();
    std::printf(g_failures ? "%d failures\n" : "ok\n", g_failures.load());
    return g_failures != 0;
}
