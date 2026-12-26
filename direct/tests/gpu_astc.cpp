// Host test of the GPU transcoder's bookkeeping (runtime/vulkan/texture/gpu_astc.h) on a device
// made here: that up to 128 uploads at a time make the same Vulkan calls whether more are allowed
// or not, that every upload's commands are the ones asked for wherever its descriptor set and
// command buffer come from, that these go back to where they are from in any order and from
// several threads, what happens at the limit and after errors, and that nothing outlives the
// transcoder.

#include "texture/gpu_astc.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <string>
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
    uint64_t id = 0;
    uint32_t max = 0, descriptors = 0;
    std::map<VkDescriptorSet, VkDescriptorBufferInfo> sets;  // and what they were updated with
    std::atomic<bool> busy{false};
};
struct CommandPool;
struct Command {
    CommandPool* pool;
    uint64_t id;
    std::string recorded;
};
struct CommandPool {
    uint64_t id = 0;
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

std::set<Pool*> g_pools;
std::set<CommandPool*> g_command_pools;
std::atomic<int> g_objects{0};     // everything else that has to be destroyed
std::atomic<uint64_t> g_next{1};   // handles
int g_notes = 0, g_warnings = 0;   // log lines

// Calls that can fail do so where a test says so.
bool g_no_pools = false, g_no_command_pools = false, g_no_commands = false, g_no_free = false;
std::mt19937* g_faults = nullptr;  // or one in 40, at random
bool fails(bool always = false) { return always || (g_faults && (*g_faults)() % 40 == 0); }

// Every call, for comparing two transcoders.
std::vector<std::string>* g_trace = nullptr;
template <class... Args>
std::string line(const char* what, Args... args) {
    std::string text = what;
    ((text += ' ' + std::to_string(uint64_t(args))), ...);
    return text + '\n';
}
template <class... Args>
void trace(const char* what, Args... args) { if (g_trace) g_trace->push_back(line(what, args...)); }
template <class... Args>
void record(VkCommandBuffer handle, const char* what, Args... args) {
    auto* command = reinterpret_cast<Command*>(handle);
    Busy<CommandPool> busy(command->pool);
    command->recorded += line(what, args...);
    trace(what, command->id, args...);
}

template <class T>
VkResult make(T* out) { ++g_objects; *out = reinterpret_cast<T>(uintptr_t(g_next++)); return VK_SUCCESS; }
template <class T>
void VKAPI_CALL drop(VkDevice, T handle, const VkAllocationCallbacks*) { CHECK(handle); --g_objects; }

VkResult VKAPI_CALL create_module(VkDevice, const VkShaderModuleCreateInfo*, const VkAllocationCallbacks*, VkShaderModule* out) { return make(out); }
VkResult VKAPI_CALL create_set_layout(VkDevice, const VkDescriptorSetLayoutCreateInfo*, const VkAllocationCallbacks*, VkDescriptorSetLayout* out) { return make(out); }
VkResult VKAPI_CALL create_layout(VkDevice, const VkPipelineLayoutCreateInfo*, const VkAllocationCallbacks*, VkPipelineLayout* out) { return make(out); }
VkResult VKAPI_CALL create_pipelines(VkDevice, VkPipelineCache, uint32_t, const VkComputePipelineCreateInfo*, const VkAllocationCallbacks*, VkPipeline* out) { return make(out); }
VkResult VKAPI_CALL create_command_pool(VkDevice, const VkCommandPoolCreateInfo* info, const VkAllocationCallbacks*, VkCommandPool* out) {
    *out = VK_NULL_HANDLE;
    trace("create command pool", info->queueFamilyIndex, info->flags);
    if (fails(g_no_command_pools)) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    auto* pool = new CommandPool;
    pool->id = g_next++;
    pool->family = info->queueFamilyIndex;
    g_command_pools.insert(pool);
    *out = reinterpret_cast<VkCommandPool>(pool);
    return VK_SUCCESS;
}
void VKAPI_CALL destroy_command_pool(VkDevice, VkCommandPool handle, const VkAllocationCallbacks*) {
    auto* pool = reinterpret_cast<CommandPool*>(handle);
    CHECK(g_command_pools.erase(pool) == 1);
    trace("destroy command pool", pool->id);
    for (Command* command : pool->commands) delete command;
    delete pool;
}
VkResult VKAPI_CALL create_pool(VkDevice, const VkDescriptorPoolCreateInfo* info, const VkAllocationCallbacks*, VkDescriptorPool* out) {
    *out = reinterpret_cast<VkDescriptorPool>(uintptr_t(0xbad));  // undefined after an error
    trace("create descriptor pool", info->maxSets, info->flags);
    if (fails(g_no_pools)) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    CHECK(info->flags & VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT);
    auto* pool = new Pool;
    pool->id = g_next++;
    pool->max = info->maxSets;
    pool->descriptors = info->pPoolSizes[0].descriptorCount;
    g_pools.insert(pool);
    *out = reinterpret_cast<VkDescriptorPool>(pool);
    return VK_SUCCESS;
}
void VKAPI_CALL destroy_pool(VkDevice, VkDescriptorPool handle, const VkAllocationCallbacks*) {
    auto* pool = reinterpret_cast<Pool*>(handle);
    CHECK(g_pools.erase(pool) == 1);
    CHECK(pool->sets.empty());
    trace("destroy descriptor pool", pool->id);
    delete pool;
}
VkResult VKAPI_CALL allocate_sets(VkDevice, const VkDescriptorSetAllocateInfo* info, VkDescriptorSet* out) {
    auto* pool = reinterpret_cast<Pool*>(info->descriptorPool);
    Busy<Pool> busy(pool);
    CHECK(info->descriptorSetCount == 1);
    trace("allocate set", pool->id);
    *out = VK_NULL_HANDLE;
    if (pool->sets.size() == pool->max || 2 * (pool->sets.size() + 1) > pool->descriptors || fails()) return VK_ERROR_OUT_OF_POOL_MEMORY;
    *out = reinterpret_cast<VkDescriptorSet>(uintptr_t(g_next++));
    pool->sets[*out] = {};
    return VK_SUCCESS;
}
VkResult VKAPI_CALL free_sets(VkDevice, VkDescriptorPool handle, uint32_t count, const VkDescriptorSet* sets) {
    auto* pool = reinterpret_cast<Pool*>(handle);
    Busy<Pool> busy(pool);
    CHECK(count == 1 && pool->sets.erase(*sets) == 1);  // its own set, and only once
    trace("free set", pool->id, uintptr_t(*sets));
    return VK_SUCCESS;
}
VkDescriptorBufferInfo* contents(VkDescriptorSet set) {
    for (Pool* pool : g_pools)
        if (const auto it = pool->sets.find(set); it != pool->sets.end()) return &it->second;
    return nullptr;
}
void VKAPI_CALL update_sets(VkDevice, uint32_t count, const VkWriteDescriptorSet* writes, uint32_t, const VkCopyDescriptorSet*) {
    for (uint32_t i = 0; i < count; ++i) {
        VkDescriptorBufferInfo* to = contents(writes[i].dstSet);
        CHECK(to && writes[i].dstBinding == i && writes[i].descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        if (to) *to = *writes[i].pBufferInfo;
        trace("update", uintptr_t(writes[i].dstSet), i, uintptr_t(writes[i].pBufferInfo->buffer), writes[i].pBufferInfo->range);
    }
}
VkResult VKAPI_CALL allocate_commands(VkDevice, const VkCommandBufferAllocateInfo* info, VkCommandBuffer* out) {
    auto* pool = reinterpret_cast<CommandPool*>(info->commandPool);
    Busy<CommandPool> busy(pool);
    CHECK(info->commandBufferCount == 1 && info->level == VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    trace("allocate commands", pool->id);
    *out = VK_NULL_HANDLE;
    if (fails(g_no_commands)) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    auto* command = new Command{pool, g_next++, {}};
    pool->commands.insert(command);
    *out = reinterpret_cast<VkCommandBuffer>(command);
    return VK_SUCCESS;
}
void VKAPI_CALL free_commands(VkDevice, VkCommandPool handle, uint32_t count, const VkCommandBuffer* commands) {
    auto* pool = reinterpret_cast<CommandPool*>(handle);
    Busy<CommandPool> busy(pool);
    auto* command = reinterpret_cast<Command*>(*commands);
    CHECK(count == 1 && pool->commands.erase(command) == 1);
    trace("free commands", pool->id, command->id);
    delete command;
}
VkResult VKAPI_CALL begin(VkCommandBuffer c, const VkCommandBufferBeginInfo* info) {
    record(c, "begin", info->flags);
    return fails() ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS;
}
VkResult VKAPI_CALL end(VkCommandBuffer c) { record(c, "end"); return fails() ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS; }
void VKAPI_CALL bind_pipeline(VkCommandBuffer c, VkPipelineBindPoint point, VkPipeline pipeline) { record(c, "pipeline", point, uintptr_t(pipeline)); }
void VKAPI_CALL bind_sets(VkCommandBuffer c, VkPipelineBindPoint point, VkPipelineLayout layout, uint32_t first, uint32_t count, const VkDescriptorSet* sets, uint32_t, const uint32_t*) {
    CHECK(count == 1);
    record(c, "sets", point, uintptr_t(layout), first, uintptr_t(*sets));
}
void VKAPI_CALL push(VkCommandBuffer c, VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t offset, uint32_t size, const void* data) {
    GpuAstc::Push p{};
    CHECK(size == sizeof(p) && offset == 0);
    std::memcpy(&p, data, sizeof(p));
    record(c, "push", uintptr_t(layout), stages, p.sourceOffset, p.destinationOffset, p.outBlocksX, p.outBlocksY, p.format);
}
void VKAPI_CALL dispatch(VkCommandBuffer c, uint32_t x, uint32_t y, uint32_t z) { record(c, "dispatch", x, y, z); }
void VKAPI_CALL barrier(VkCommandBuffer c, VkPipelineStageFlags from, VkPipelineStageFlags to, VkDependencyFlags, uint32_t, const VkMemoryBarrier* memory,
                        uint32_t, const VkBufferMemoryBarrier*, uint32_t, const VkImageMemoryBarrier*) {
    record(c, "barrier", from, to, memory->srcAccessMask, memory->dstAccessMask);
}
VkResult VKAPI_CALL loader_data(VkDevice, void*) { return fails() ? VK_ERROR_INITIALIZATION_FAILED : VK_SUCCESS; }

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
    if (g_no_free && !std::strcmp(name, "vkFreeCommandBuffers")) return nullptr;
    for (const auto& entry : table)
        if (!std::strcmp(entry.name, name)) return entry.fn;
    return nullptr;
}

constexpr int kPool = 128, kMost = kPool + 4096;

// Upload `n`: its buffer and regions follow from the number.
VkBuffer buffer_of(uint32_t n) { return reinterpret_cast<VkBuffer>(uintptr_t(n) + 1); }
void regions_of(uint32_t n, std::vector<GpuAstc::Push>& regions, std::vector<uint32_t>& slices) {
    for (uint32_t i = 0; i < n % 4 + 1; ++i) {
        GpuAstc::Push p{};
        p.sourceOffset = n * 16 + i; p.destinationOffset = n * 8 + i;
        p.outBlocksX = n % 61 + 1; p.outBlocksY = n % 47 + 1; p.format = 0x606 + (n % 2 << 16);
        regions.push_back(p);
        slices.push_back(i + 1);
    }
}
struct Uploads {
    explicit Uploads(GpuAstc& gpu) : gpu(gpu) {}
    GpuAstc& gpu;
    Jobs jobs;
    std::vector<uint32_t> numbers;
    uint32_t next = 0;

    // Up to `count` more; how many the GPU took.
    int add(int count, uint32_t family = 0) {
        for (int i = 0; i < count; ++i) {
            const uint32_t n = next++;
            std::vector<GpuAstc::Push> regions;
            std::vector<uint32_t> slices;
            regions_of(n, regions, slices);
            auto job = gpu.record(family, buffer_of(n), n + 1024, regions, slices);
            if (!job) return i;
            CHECK(reinterpret_cast<Command*>(job->command)->pool->family == family);
            jobs.push_back(std::move(job));
            numbers.push_back(n);
        }
        return count;
    }
    void remove(size_t at) {
        std::swap(jobs[at], jobs.back()); std::swap(numbers[at], numbers.back());
        jobs.pop_back(); numbers.pop_back();
    }
    void clear() { jobs.clear(); numbers.clear(); }
    size_t own() const { return size_t(std::count_if(jobs.begin(), jobs.end(), [](const auto& job) { return !job->block; })); }

    // Whether each upload still has its set with its buffer, and its commands.
    bool right() const {
        std::set<VkDescriptorSet> sets;
        std::set<VkCommandBuffer> commands;
        for (size_t i = 0; i < jobs.size(); ++i) {
            const uint32_t n = numbers[i];
            const VkDescriptorBufferInfo* bound = contents(jobs[i]->set);
            if (!bound || bound->buffer != buffer_of(n) || bound->offset || bound->range != n + 1024) return false;
            if (!sets.insert(jobs[i]->set).second || !commands.insert(jobs[i]->command).second) return false;
            const std::string& got = reinterpret_cast<Command*>(jobs[i]->command)->recorded;
            std::vector<GpuAstc::Push> regions;
            std::vector<uint32_t> slices;
            regions_of(n, regions, slices);
            // The pipeline and its layout are the same for all: as in the first command buffer.
            const size_t at = got.find("sets "), stop = got.find('\n', at);
            if (got.rfind("begin 0\npipeline 1 ", 0) || at == std::string::npos) return false;
            const std::string ending = ' ' + std::to_string(uint64_t(uintptr_t(jobs[i]->set)));
            if (got.compare(stop - ending.size(), ending.size(), ending)) return false;
            std::string rest = got.substr(stop + 1), want;
            for (size_t r = 0; r < regions.size(); ++r) {
                const auto& p = regions[r];
                const std::string layout = std::to_string(std::stoull(got.substr(got.find(' ', at + 5) + 1)));
                want += "push " + layout + line("", VK_SHADER_STAGE_COMPUTE_BIT, p.sourceOffset, p.destinationOffset, p.outBlocksX, p.outBlocksY, p.format);
                want += line("dispatch", (p.outBlocksX + 3) / 4, (p.outBlocksY + 3) / 4, slices[r]);
            }
            want += line("barrier", VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            if (rest != want + "end\n") return false;
        }
        return true;
    }
    // Whether the device holds what these uploads need and `blocks` blocks, and nothing else: a
    // command pool for each of the first 128, and two pools for each block.
    bool holds(size_t blocks) const {
        size_t sets = 0, commands = 0;
        for (const Pool* pool : g_pools) sets += pool->sets.size();
        for (const CommandPool* pool : g_command_pools) commands += pool->commands.size();
        return sets == jobs.size() && commands == jobs.size() && own() <= size_t(kPool) &&
               g_pools.size() == 1 + blocks && g_command_pools.size() == own() + blocks;
    }
};

struct Gpu {
    explicit Gpu(bool blocks) {
        g_notes = g_warnings = 0;
        gpu = std::make_unique<GpuAstc>(reinterpret_cast<VkDevice>(uintptr_t(1)), &get_proc, &loader_data);
        CHECK(gpu->ready());
        if (blocks) gpu->allow_blocks(&get_proc);
        CHECK(g_pools.size() == 1 && g_command_pools.empty());
    }
    ~Gpu() {
        gpu.reset();
        CHECK(g_pools.empty() && g_command_pools.empty());
        CHECK(g_objects == 0);
    }
    GpuAstc& operator*() { return *gpu; }
    std::unique_ptr<GpuAstc> gpu;
};

// The emulator's layer, the ART-based mode, integrated GPUs and AXRB_DIRECT_ASTC_BLOCKS=0: one
// descriptor pool, and the CPU for what does not fit.
void test_without() {
    Gpu gpu(false);
    Uploads uploads(*gpu);
    CHECK(uploads.add(500) == kPool);
    CHECK(uploads.holds(0) && uploads.right());
    CHECK(uploads.add(1, 1) == 0);
    uploads.remove(5);
    CHECK(uploads.add(2) == 1);
    CHECK(uploads.holds(0) && uploads.right());
    CHECK(g_notes == 0 && g_warnings == 0);
}

// Up to 128 at a time, allowing more changes no Vulkan call: a game that stays below cannot tell.
void test_same_below_the_limit() {
    std::vector<std::string> traces[2];
    for (int blocks = 0; blocks < 2; ++blocks) {
        g_next = 1;
        g_trace = &traces[blocks];
        {
            Gpu gpu(blocks != 0);
            Uploads uploads(*gpu);
            std::mt19937 random(7);
            for (int step = 0; step < 4000; ++step) {
                const int room = kPool - int(uploads.jobs.size());
                if (random() % 8 == 0) g_no_command_pools = true;  // errors, too
                else if (random() % 8 == 0) g_no_commands = true;
                if (random() % 2 && room) uploads.add(int(random() % room) + 1, random() % 3);
                g_no_command_pools = g_no_commands = false;
                for (size_t gone = uploads.jobs.empty() ? 0 : random() % uploads.jobs.size(); random() % 2 && gone; --gone) uploads.remove(random() % uploads.jobs.size());
                if (random() % 50 == 0) uploads.clear();
            }
            CHECK(uploads.holds(0) && uploads.right());
            CHECK(g_notes == 0 && g_warnings == 0);
        }
        g_trace = nullptr;
    }
    CHECK(traces[0].size() > 100000);
    CHECK(traces[0] == traces[1]);
}

void test_blocks() {
    Gpu gpu(true);
    Uploads uploads(*gpu);
    std::mt19937 random(1);
    CHECK(uploads.add(kPool) == kPool);
    CHECK(uploads.holds(0) && g_notes == 0);  // the next only when needed
    CHECK(uploads.add(1) == 1);
    CHECK(uploads.holds(1) && g_notes == 1);
    CHECK(uploads.add(500 - kPool - 1) == 500 - kPool - 1);
    CHECK(uploads.holds(3) && uploads.right());
    // Finished in another order, some of them, and again: the free places are found.
    for (int round = 0; round < 50; ++round) {
        const int done = int(random() % uploads.jobs.size()) + 1;
        for (int i = 0; i < done; ++i) uploads.remove(random() % uploads.jobs.size());
        CHECK(uploads.right());
        CHECK(uploads.add(done) == done);
        CHECK(uploads.holds(3) && uploads.own() == size_t(kPool) && uploads.right());
    }
    uploads.clear();
    CHECK(uploads.holds(0));  // no block stays
    CHECK(uploads.add(kPool) == kPool && uploads.holds(0));
    CHECK(g_notes == 1 && g_warnings == 0);
}

// Uploads on several queue families do not share command pools.
void test_families() {
    Gpu gpu(true);
    Uploads first(*gpu), graphics(*gpu), transfer(*gpu);
    CHECK(first.add(kPool, 1) == kPool);
    for (int round = 0; round < 3; ++round) {
        CHECK(graphics.add(200, 0) == 200);
        CHECK(transfer.add(200, 2) == 200);
        CHECK(g_pools.size() == 1 + 4 && graphics.right() && transfer.right());
        graphics.clear();
        CHECK(g_pools.size() == 1 + 2);
        CHECK(transfer.add(100, 2) == 100);  // in a place of its own and in one of graphics'
        CHECK(g_pools.size() == 1 + 3 && first.right() && transfer.right());
        transfer.clear();
        CHECK(first.holds(0));
    }
}

// A game that never lets its command buffers finish.
void test_limit() {
    Gpu gpu(true);
    Uploads uploads(*gpu);
    CHECK(uploads.add(2 * kMost) == kMost);
    CHECK(uploads.holds(32) && uploads.right());
    CHECK(g_warnings == 1);
    CHECK(uploads.add(1) == 0 && uploads.add(1, 1) == 0);
    CHECK(g_warnings == 1);  // once is enough
    for (const size_t at : {size_t(0), size_t(kPool), size_t(1000), uploads.jobs.size() - 4}) uploads.remove(at);
    CHECK(uploads.add(5) == 4);
    uploads.clear();
    CHECK(uploads.holds(0));
}

// Out of memory: that upload goes to the CPU, nothing is lost, and later ones work again.
void test_errors() {
    Gpu gpu(true);
    Uploads uploads(*gpu);
    for (bool* missing : {&g_no_pools, &g_no_command_pools, &g_no_commands}) {
        for (const int already : {kPool, kPool + 5, 2 * kPool}) {
            CHECK(uploads.add(already) == already);
            *missing = true;
            const bool room = missing != &g_no_commands && already == kPool + 5;
            for (int i = 0; i < 3; ++i) CHECK(uploads.add(1) == int(room));
            *missing = false;
            CHECK(uploads.holds(already == kPool ? 0 : 1) && uploads.right());
            CHECK(uploads.add(2 * kPool) == 2 * kPool);
            CHECK(uploads.right());
            uploads.clear();
            CHECK(uploads.holds(0));
        }
    }
    CHECK(g_warnings == 1);
}
// A device that cannot do it stays with 128.
void test_missing_function() {
    g_no_free = true;
    {
        Gpu gpu(true);
        Uploads uploads(*gpu);
        CHECK(uploads.add(200) == kPool);
        CHECK(uploads.holds(0) && uploads.right());
    }
    g_no_free = false;
}

// Anything, with any call failing now and then: every upload is right, and nothing is lost.
void test_random() {
    for (uint32_t seed = 0; seed < 40; ++seed) {
        std::mt19937 random(seed), faults(seed);
        Gpu gpu(true);
        Uploads uploads(*gpu);
        if (seed % 4) g_faults = &faults;
        const size_t most = seed % 2 ? 1500 : 300;
        for (int step = 0; step < 150; ++step) {
            if (uploads.jobs.size() < most) {
                const uint32_t family = random() % 3;
                for (int i = int(random() % 200); i > 0; --i) uploads.add(1, family);
            }
            if (random() % 3 == 0) for (size_t gone = uploads.jobs.size() * (random() % 100) / 100; gone; --gone) uploads.remove(random() % uploads.jobs.size());
            if (random() % 40 == 0) uploads.clear();
            std::set<const GpuAstc::Block*> blocks;
            for (const auto& job : uploads.jobs) if (job->block) blocks.insert(job->block);
            CHECK(uploads.holds(blocks.size()));
            if (step % 10 == 0) CHECK(uploads.right());
        }
        g_faults = nullptr;
        uploads.clear();
        CHECK(uploads.holds(0));
    }
}

void test_threads() {
    Gpu gpu(true);
    std::vector<Uploads> all(4, Uploads(*gpu));
    std::vector<std::thread> threads;
    for (uint32_t t = 0; t < 4; ++t)
        threads.emplace_back([&uploads = all[t], t] {
            std::mt19937 random(t);
            for (int round = 0; round < 60; ++round) {
                const int count = int(random() % 300);
                CHECK(uploads.add(count, t % 2) == count);
                for (size_t gone = random() % (uploads.jobs.size() + 1); gone; --gone) uploads.remove(random() % uploads.jobs.size());
                if (uploads.jobs.size() > 600) uploads.clear();
            }
        });
    for (auto& thread : threads) thread.join();
    for (const Uploads& uploads : all) CHECK(uploads.right());
    all.clear();
    CHECK(g_pools.size() == 1 && g_command_pools.empty());
}

}  // namespace

int __android_log_print(int priority, const char*, const char*, ...) { ++(priority == ANDROID_LOG_WARN ? g_warnings : g_notes); return 0; }

int main() {
    test_without();
    test_same_below_the_limit();
    test_blocks();
    test_families();
    test_limit();
    test_errors();
    test_missing_function();
    test_random();
    test_threads();
    std::printf(g_failures ? "%d failures\n" : "ok\n", g_failures.load());
    return g_failures != 0;
}
