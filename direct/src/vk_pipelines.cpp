// Graphics pipelines compiled in the background (see vk_pipelines.h).

#include "vk_pipelines.h"

#include "log.h"
#include "platform/faults.h"
#include "platform/os.h"
#include "vk_cache.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <type_traits>

namespace axrb::vkpipe {
namespace {

using Clock = std::chrono::steady_clock;

Lookup g_lookup = nullptr;
int g_threads = 0;

// The loader's entry points (trampolines, valid for every device), resolved
// once per call site. `name` must be a string literal.
vkcache::LiteralCache<128> g_resolved;

template <typename F>
F host(const char* name) {
    if (void* cached = g_resolved.find(name)) return reinterpret_cast<F>(cached);
    PFN_vkVoidFunction fn = g_lookup(VK_NULL_HANDLE, name);
    if (fn) g_resolved.insert(name, reinterpret_cast<void*>(fn));
    return reinterpret_cast<F>(fn);
}

template <typename T>
T a_(uint64_t v) {
    if constexpr (std::is_pointer_v<T>) return reinterpret_cast<T>(static_cast<uintptr_t>(v));
    else return static_cast<T>(v);
}
uint64_t r_(VkResult r) { return static_cast<uint64_t>(static_cast<int64_t>(r)); }

// --- a pipeline's description, in memory of our own ---------------------------------------

// What a flag, a structure or a dynamic state means for the memory the
// description points to is known for these; all others are compiled in the
// app's own call.
constexpr VkPipelineCreateFlags kKnownFlags =
    VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT | VK_PIPELINE_CREATE_ALLOW_DERIVATIVES_BIT |
    VK_PIPELINE_CREATE_RENDERING_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR |
    VK_PIPELINE_CREATE_RENDERING_FRAGMENT_DENSITY_MAP_ATTACHMENT_BIT_EXT;

size_t structure_size(VkStructureType type) {
    switch (type) {
    case VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO: return sizeof(VkPipelineRenderingCreateInfo);
    case VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_STATE_CREATE_INFO_KHR: return sizeof(VkPipelineFragmentShadingRateStateCreateInfoKHR);
    case VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO: return sizeof(VkPipelineShaderStageRequiredSubgroupSizeCreateInfo);
    case VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT: return sizeof(VkPipelineVertexInputDivisorStateCreateInfoEXT);
    case VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_DOMAIN_ORIGIN_STATE_CREATE_INFO: return sizeof(VkPipelineTessellationDomainOriginStateCreateInfo);
    case VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT: return sizeof(VkPipelineRasterizationDepthClipStateCreateInfoEXT);
    default: return 0;
    }
}

class Description {
public:
    // False: it has something that is not known here (what() names it), or
    // points to memory that cannot be read, as it may where a field is ignored.
    bool copy(const VkGraphicsPipelineCreateInfo& from) {
        what_ = "memory that cannot be read";
        if (!faults::guarded([&] { copy_all(from); })) known_ = false;
        return known_;
    }
    const VkGraphicsPipelineCreateInfo& info() const { return info_; }
    const char* what() const { return what_; }
    uint32_t value() const { return value_; }

private:
    static constexpr size_t kMostElements = 4096, kBlock = 4096;

    void refuse(const char* what, uint32_t value) {
        if (!known_) return;
        known_ = false;
        what_ = what;
        value_ = value;
    }

    void* take(size_t bytes) {
        bytes = (bytes + 15) & ~size_t{15};
        if (bytes > left_) {
            left_ = std::max(bytes, kBlock);
            blocks_.push_back(std::make_unique<std::max_align_t[]>((left_ + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t)));
            next_ = reinterpret_cast<uint8_t*>(blocks_.back().get());
        }
        void* const out = next_;
        next_ += bytes;
        left_ -= bytes;
        return out;
    }

    template <typename T>
    T* array(const T* from, size_t count) {
        if (!from || !count) return nullptr;
        if (count > kMostElements) {
            refuse("an array of this size", static_cast<uint32_t>(count));
            return nullptr;
        }
        T* const own = static_cast<T*>(take(count * sizeof(T)));
        std::memcpy(own, from, count * sizeof(T));
        return own;
    }

    const void* chain(const void* from) {
        const void* first = nullptr;
        VkBaseOutStructure* last = nullptr;
        for (int n = 0; from; ++n) {
            const VkStructureType type = static_cast<const VkBaseInStructure*>(from)->sType;
            const size_t bytes = structure_size(type);
            if (!bytes || n == 16) {
                refuse("a further structure of type", static_cast<uint32_t>(type));
                return nullptr;
            }
            auto* const own = reinterpret_cast<VkBaseOutStructure*>(array(static_cast<const uint8_t*>(from), bytes));
            if (type == VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO) {
                auto* s = reinterpret_cast<VkPipelineRenderingCreateInfo*>(own);
                s->pColorAttachmentFormats = array(s->pColorAttachmentFormats, s->colorAttachmentCount);
            } else if (type == VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT) {
                auto* s = reinterpret_cast<VkPipelineVertexInputDivisorStateCreateInfoEXT*>(own);
                s->pVertexBindingDivisors = array(s->pVertexBindingDivisors, s->vertexBindingDivisorCount);
            }
            from = own->pNext;
            own->pNext = nullptr;
            if (last) last->pNext = own;
            else first = own;
            last = own;
        }
        return first;
    }

    // One of the description's parts, with what is chained to it.
    template <typename T>
    T* part(const T*& field, VkStructureType type, bool required) {
        if (!field) {
            if (required) refuse("no structure of type", static_cast<uint32_t>(type));
            return nullptr;
        }
        T* const own = array(field, 1);
        if (own->sType != type) {
            refuse("another structure in place of type", static_cast<uint32_t>(type));
            return nullptr;
        }
        own->pNext = chain(own->pNext);
        field = own;
        return own;
    }

    void stages() {
        if (!info_.stageCount || info_.stageCount > 5 || !info_.pStages) return refuse("shader stages", info_.stageCount);
        VkPipelineShaderStageCreateInfo* const own = array(info_.pStages, info_.stageCount);
        for (uint32_t i = 0; i < info_.stageCount && known_; ++i) {
            VkPipelineShaderStageCreateInfo& s = own[i];
            switch (s.stage) {
            case VK_SHADER_STAGE_VERTEX_BIT:
            case VK_SHADER_STAGE_GEOMETRY_BIT:
            case VK_SHADER_STAGE_FRAGMENT_BIT: break;
            case VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT:
            case VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT: tessellated_ = true; break;
            default: return refuse("the shader stage", s.stage);
            }
            if (!s.module || !s.pName) return refuse("a stage without a module", s.stage);
            s.pNext = chain(s.pNext);
            s.pName = array(s.pName, strnlen(s.pName, kMostElements) + 1);
            if (!s.pSpecializationInfo) continue;
            VkSpecializationInfo* const constants = array(s.pSpecializationInfo, 1);
            constants->pMapEntries = array(constants->pMapEntries, constants->mapEntryCount);
            constants->pData = array(static_cast<const uint8_t*>(constants->pData), constants->dataSize);
            s.pSpecializationInfo = constants;
        }
        info_.pStages = own;
    }

    void dynamic_states() {
        auto* const s = part(info_.pDynamicState, VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, false);
        if (!s) return;
        s->pDynamicStates = array(s->pDynamicStates, s->dynamicStateCount);
        for (uint32_t i = 0; i < s->dynamicStateCount && known_; ++i) {
            switch (const VkDynamicState state = s->pDynamicStates[i]) {
            case VK_DYNAMIC_STATE_VIEWPORT:
            case VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT: viewports_ignored_ = true; break;
            case VK_DYNAMIC_STATE_SCISSOR:
            case VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT: scissors_ignored_ = true; break;
            case VK_DYNAMIC_STATE_LINE_WIDTH:
            case VK_DYNAMIC_STATE_DEPTH_BIAS:
            case VK_DYNAMIC_STATE_BLEND_CONSTANTS:
            case VK_DYNAMIC_STATE_DEPTH_BOUNDS:
            case VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK:
            case VK_DYNAMIC_STATE_STENCIL_WRITE_MASK:
            case VK_DYNAMIC_STATE_STENCIL_REFERENCE:
            case VK_DYNAMIC_STATE_CULL_MODE:
            case VK_DYNAMIC_STATE_FRONT_FACE:
            case VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY:
            case VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE:
            case VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE:
            case VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE:
            case VK_DYNAMIC_STATE_DEPTH_COMPARE_OP:
            case VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE:
            case VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE:
            case VK_DYNAMIC_STATE_STENCIL_OP:
            case VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE:
            case VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE:
            case VK_DYNAMIC_STATE_FRAGMENT_SHADING_RATE_KHR: break;
            default: return refuse("the dynamic state", state);
            }
        }
    }

    void copy_all(const VkGraphicsPipelineCreateInfo& from) {
        info_ = from;
        if (info_.flags & ~kKnownFlags) return refuse("the creation flags", info_.flags);
        if (!info_.layout) return refuse("no layout", 0);
        info_.pNext = chain(info_.pNext);
        // Only a derived pipeline has one, and those are not copied.
        info_.basePipelineHandle = VK_NULL_HANDLE;
        info_.basePipelineIndex = -1;
        stages();
        dynamic_states();
        if (auto* s = part(info_.pVertexInputState, VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, true)) {
            s->pVertexBindingDescriptions = array(s->pVertexBindingDescriptions, s->vertexBindingDescriptionCount);
            s->pVertexAttributeDescriptions = array(s->pVertexAttributeDescriptions, s->vertexAttributeDescriptionCount);
        }
        part(info_.pInputAssemblyState, VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, true);
        if (!tessellated_) info_.pTessellationState = nullptr;  // ignored, whatever it points to
        part(info_.pTessellationState, VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO, false);
        if (auto* s = part(info_.pRasterizationState, VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, true);
            s && s->rasterizerDiscardEnable)
            return refuse("rasterizer discard", 1);
        if (auto* s = part(info_.pViewportState, VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, true)) {
            s->pViewports = viewports_ignored_ ? nullptr : array(s->pViewports, s->viewportCount);
            s->pScissors = scissors_ignored_ ? nullptr : array(s->pScissors, s->scissorCount);
        }
        if (auto* s = part(info_.pMultisampleState, VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, true))
            s->pSampleMask = array(s->pSampleMask, (static_cast<uint32_t>(s->rasterizationSamples) + 31) / 32);
        part(info_.pDepthStencilState, VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, false);
        if (auto* s = part(info_.pColorBlendState, VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, false))
            s->pAttachments = array(s->pAttachments, s->attachmentCount);
    }

    VkGraphicsPipelineCreateInfo info_{};
    std::vector<std::unique_ptr<std::max_align_t[]>> blocks_;
    uint8_t* next_ = nullptr;
    size_t left_ = 0;
    bool known_ = true, tessellated_ = false, viewports_ignored_ = false, scissors_ignored_ = false;
    const char* what_ = nullptr;
    uint32_t value_ = 0;
};

// --- jobs and stand-ins -------------------------------------------------------------------

struct Device;

// One pipeline to compile. Everything but the description is guarded by g.lock.
struct Job {
    Device* device = nullptr;
    VkPipelineCache cache = VK_NULL_HANDLE;
    std::unique_ptr<Description> description;
    uint64_t number = 0;  // in the order of creation
    uint32_t slot = 0;
    enum { kWaiting, kRunning, kDone } state = kWaiting;
    bool destroyed = false;  // by the app, while it was being compiled
    VkPipeline result = VK_NULL_HANDLE;
};
using JobRef = std::shared_ptr<Job>;

struct Device {
    VkDevice handle = VK_NULL_HANDLE;
    std::atomic<bool> off{false};  // after an error: as without us from then on
    uint64_t next_number = 0;
    std::map<uint64_t, Job*> open;  // by number: waiting or being compiled
    int running = 0;
    // Destructions of what an open job may use. Each waits for all jobs with
    // a lower number than its own; the numbers only grow.
    std::deque<std::pair<uint64_t, std::function<void()>>> later;
    std::set<VkPipelineCache> unsynchronized;  // caches the app synchronizes itself
    std::map<VkPipelineCache, std::vector<uint8_t>> cache_data;  // see GetPipelineCacheData
    uint32_t had = 0, compiled = 0, compiled_by_binding = 0, on_the_spot = 0, reported = 0;
    double waited_ms = 0, longest_wait_ms = 0;  // by whoever bound one that was not ready
};

// What a stand-in handle leads to. Read without the lock by whoever binds.
struct Slot {
    std::atomic<VkPipeline> real{VK_NULL_HANDLE};
    std::atomic<uint32_t> generation{0};
    JobRef job;                // until it is compiled
    Device* device = nullptr;  // nullptr: free
};

// A stand-in: 32 bits that no address has, then the slot's generation (a
// destroyed handle is not mistaken for its successor) and its index.
constexpr uint64_t kTag = 0x41585250;
constexpr uint32_t kIndexBits = 20, kChunkBits = 10;
constexpr uint32_t kGenerations = 1u << (32 - kIndexBits);
constexpr size_t kMostOpen = 1u << 14;  // descriptions kept in memory at a time

struct State {
    std::mutex lock;
    std::condition_variable work;  // for the workers: a job, or no pause any more
    std::condition_variable done;  // for those who wait for a job, or for all of them
    std::deque<JobRef> queue;      // jobs that are not waiting any more are skipped
    std::map<VkDevice, std::unique_ptr<Device>> devices;
    std::vector<uint32_t> free_slots;
    uint32_t slots = 0;
    int workers = -1;  // not started yet
    int paused = 0;    // nobody begins a job
    std::set<std::pair<std::string, uint32_t>> told;
};
// Never destroyed: the workers sleep on it when the process ends.
State& g = *new State;
std::atomic<Slot*> g_chunks[1u << (kIndexBits - kChunkBits)];
std::atomic<size_t> g_open{0};  // open jobs of all devices

bool stand_in(uint64_t handle) { return handle >> 32 == kTag; }
uint64_t bits(VkPipeline pipeline) { return reinterpret_cast<uint64_t>(pipeline); }

Slot& slot_at(uint32_t index) {
    return g_chunks[index >> kChunkBits].load(std::memory_order_acquire)[index & ((1u << kChunkBits) - 1)];
}
// nullptr if the app has destroyed the pipeline.
Slot* slot_of(uint64_t handle) {
    const uint32_t index = static_cast<uint32_t>(handle) & ((1u << kIndexBits) - 1);
    if (!g_chunks[index >> kChunkBits].load(std::memory_order_acquire)) return nullptr;
    Slot& slot = slot_at(index);
    return slot.generation.load(std::memory_order_relaxed) == (static_cast<uint32_t>(handle) >> kIndexBits) ? &slot : nullptr;
}

bool new_slot(uint32_t* index) {
    if (g.free_slots.empty()) {
        if (g.slots == 1u << kIndexBits) return false;
        g_chunks[g.slots >> kChunkBits].store(new Slot[1u << kChunkBits], std::memory_order_release);
        for (uint32_t i = 1u << kChunkBits; i-- > 0;) g.free_slots.push_back(g.slots + i);
        g.slots += 1u << kChunkBits;
    }
    *index = g.free_slots.back();
    g.free_slots.pop_back();
    return true;
}
void free_slot(Slot& slot, uint32_t index) {
    slot.real.store(VK_NULL_HANDLE, std::memory_order_relaxed);
    slot.generation.store((slot.generation.load(std::memory_order_relaxed) + 1) % kGenerations, std::memory_order_relaxed);
    slot.job.reset();
    slot.device = nullptr;
    g.free_slots.push_back(index);
}

using Destructions = std::vector<std::function<void()>>;

// The job is over: with the lock. What it held back is the caller's to run,
// without the lock.
void close_job(Job& job, Destructions& due) {
    Device& d = *job.device;
    job.state = Job::kDone;
    d.open.erase(job.number);
    g_open.fetch_sub(1, std::memory_order_release);
    while (!d.later.empty() && (d.open.empty() || d.open.begin()->first >= d.later.front().first)) {
        due.push_back(std::move(d.later.front().second));
        d.later.pop_front();
    }
}

void report(Device& d) {
    d.reported = d.compiled;
    LOGI("vulkan", "%u pipelines compiled in the background by %d threads, %u of them where they were bound (waited for %.0f ms there, at most %.0f at once); the driver had %u, %u compiled on the spot",
         d.compiled, g.workers, d.compiled_by_binding, d.waited_ms, d.longest_wait_ms, d.had, d.on_the_spot);
}

// A vertex shader that puts everything outside of the picture:
//   void main() { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); gl_PointSize = 1.0; }
constexpr uint32_t kNothingVisible[] = {
    0x07230203, 0x00010000, 0x000d000a, 0x00000018, 0x00000000, 0x00020011, 0x00000001, 0x0006000b, 0x00000001, 0x4c534c47,
    0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001, 0x0006000f, 0x00000000, 0x00000004, 0x6e69616d,
    0x00000000, 0x0000000d, 0x00050048, 0x0000000b, 0x00000000, 0x0000000b, 0x00000000, 0x00050048, 0x0000000b, 0x00000001,
    0x0000000b, 0x00000001, 0x00050048, 0x0000000b, 0x00000002, 0x0000000b, 0x00000003, 0x00050048, 0x0000000b, 0x00000003,
    0x0000000b, 0x00000004, 0x00030047, 0x0000000b, 0x00000002, 0x00020013, 0x00000002, 0x00030021, 0x00000003, 0x00000002,
    0x00030016, 0x00000006, 0x00000020, 0x00040017, 0x00000007, 0x00000006, 0x00000004, 0x00040015, 0x00000008, 0x00000020,
    0x00000000, 0x0004002b, 0x00000008, 0x00000009, 0x00000001, 0x0004001c, 0x0000000a, 0x00000006, 0x00000009, 0x0006001e,
    0x0000000b, 0x00000007, 0x00000006, 0x0000000a, 0x0000000a, 0x00040020, 0x0000000c, 0x00000003, 0x0000000b, 0x0004003b,
    0x0000000c, 0x0000000d, 0x00000003, 0x00040015, 0x0000000e, 0x00000020, 0x00000001, 0x0004002b, 0x0000000e, 0x0000000f,
    0x00000000, 0x0004002b, 0x00000006, 0x00000010, 0x40000000, 0x0004002b, 0x00000006, 0x00000011, 0x3f800000, 0x0007002c,
    0x00000007, 0x00000012, 0x00000010, 0x00000010, 0x00000010, 0x00000011, 0x00040020, 0x00000013, 0x00000003, 0x00000007,
    0x0004002b, 0x0000000e, 0x00000015, 0x00000001, 0x00040020, 0x00000016, 0x00000003, 0x00000006, 0x00050036, 0x00000002,
    0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x00050041, 0x00000013, 0x00000014, 0x0000000d, 0x0000000f,
    0x0003003e, 0x00000014, 0x00000012, 0x00050041, 0x00000016, 0x00000017, 0x0000000d, 0x00000015, 0x0003003e, 0x00000017,
    0x00000011, 0x000100fd, 0x00010038};

// In place of a pipeline the driver refuses: one that can be bound and drawn
// with as the app does, and leaves no trace in the picture. An app that was
// told of the error would have left these draws out.
VkPipeline without_picture(const Job& job) {
    const VkDevice device = job.device->handle;
    VkShaderModuleCreateInfo code{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    code.codeSize = sizeof kNothingVisible;
    code.pCode = kNothingVisible;
    VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stage.stage = VK_SHADER_STAGE_VERTEX_BIT;
    stage.pName = "main";
    if (host<PFN_vkCreateShaderModule>("vkCreateShaderModule")(device, &code, nullptr, &stage.module) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkGraphicsPipelineCreateInfo info = job.description->info();
    info.stageCount = 1;
    info.pStages = &stage;
    info.pTessellationState = nullptr;
    VkPipelineInputAssemblyStateCreateInfo assembly = *info.pInputAssemblyState;
    if (assembly.topology == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST) {
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        assembly.primitiveRestartEnable = VK_FALSE;
    }
    info.pInputAssemblyState = &assembly;
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (host<PFN_vkCreateGraphicsPipelines>("vkCreateGraphicsPipelines")(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline) != VK_SUCCESS)
        pipeline = VK_NULL_HANDLE;
    host<PFN_vkDestroyShaderModule>("vkDestroyShaderModule")(device, stage.module, nullptr);
    return pipeline;
}

// Compiles a job in state kRunning, without the lock: on a worker, or on the
// thread that needs the pipeline.
void compile(const JobRef& job) {
    Device& d = *job->device;
    const auto create = host<PFN_vkCreateGraphicsPipelines>("vkCreateGraphicsPipelines");
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkResult r = create(d.handle, job->cache, 1, &job->description->info(), nullptr, &pipeline);
    if (r != VK_SUCCESS || !pipeline) {
        // The app has been told that this one is there. Once more, while all
        // it refers to still exists; later ones it hears about itself.
        d.off.store(true, std::memory_order_relaxed);
        const VkResult first = r;
        pipeline = VK_NULL_HANDLE;
        r = create(d.handle, job->cache, 1, &job->description->info(), nullptr, &pipeline);
        const bool again = r == VK_SUCCESS && pipeline;
        if (!again) pipeline = without_picture(*job);
        LOGW("vulkan", "a pipeline compiled in the background failed (%d), %s; no more are compiled there", first,
             again ? "the second attempt did not" : pipeline ? "what is drawn with it is left out" : "it is not bound");
    }
    const auto destroy = host<PFN_vkDestroyPipeline>("vkDestroyPipeline");
    Destructions due;
    std::unique_ptr<Description> description;
    bool destroyed;
    {
        std::lock_guard lock(g.lock);
        description = std::move(job->description);
        job->result = pipeline;
        destroyed = job->destroyed;
        if (!destroyed) {
            Slot& slot = slot_at(job->slot);
            slot.real.store(pipeline, std::memory_order_release);
            slot.job.reset();
        }
        ++d.compiled;
        close_job(*job, due);
        if (d.open.empty() && d.compiled - d.reported >= 100) report(d);
    }
    g.done.notify_all();
    if (destroyed && pipeline) destroy(d.handle, pipeline, nullptr);
    for (const auto& destruction : due) destruction();
    {
        std::lock_guard lock(g.lock);
        --d.running;  // the device may go now
    }
    g.done.notify_all();
}

void begin(Job& job) {
    job.state = Job::kRunning;
    ++job.device->running;
}

void worker(void*) {
    os::set_this_thread_name("axrb-pipelines");
    std::unique_lock lock(g.lock);
    for (;;) {
        g.work.wait(lock, [] { return !g.paused && !g.queue.empty(); });
        const JobRef job = std::move(g.queue.front());
        g.queue.pop_front();
        if (job->state != Job::kWaiting) continue;
        begin(*job);
        lock.unlock();
        compile(job);
        lock.lock();
    }
}

// With the lock, at the first job. Half of the processors is for the game.
bool start_workers() {
    if (g.workers < 0) {
        g.workers = 0;
        const int wanted = g_threads > 0 ? g_threads : std::clamp(os::processor_count() / 2, 1, 6);
        for (int i = 0; i < wanted; ++i) {
            // As much stack as a guest thread has that calls the driver.
            const os::Thread thread = os::thread_start(worker, nullptr, 16u << 20, false, nullptr);
            if (!thread) break;
            os::thread_close(thread);
            ++g.workers;
        }
        LOGI("vulkan", "pipelines the driver does not have are compiled in the background, by %d threads", g.workers);
    }
    return g.workers > 0;
}

// The stand-in for a pipeline to be compiled; VK_NULL_HANDLE if there is no
// room for one, or no thread.
VkPipeline enqueue(Device& d, VkPipelineCache cache, std::unique_ptr<Description> description) {
    const JobRef job = std::make_shared<Job>();
    job->device = &d;
    job->cache = cache;
    job->description = std::move(description);
    uint64_t handle;
    {
        std::lock_guard lock(g.lock);
        if (g_open.load(std::memory_order_relaxed) >= kMostOpen || !start_workers() || !new_slot(&job->slot)) return VK_NULL_HANDLE;
        job->number = d.next_number++;
        d.open.emplace(job->number, job.get());
        g_open.fetch_add(1, std::memory_order_release);
        Slot& slot = slot_at(job->slot);
        slot.job = job;
        slot.device = &d;
        handle = kTag << 32 | uint64_t{slot.generation.load(std::memory_order_relaxed)} << kIndexBits | job->slot;
        g.queue.push_back(job);
    }
    g.work.notify_one();
    return reinterpret_cast<VkPipeline>(handle);
}

VkPipeline wait_for(uint64_t handle) {
    std::unique_lock lock(g.lock);
    Slot* const slot = slot_of(handle);
    if (!slot) return VK_NULL_HANDLE;
    const JobRef job = slot->job;
    if (!job) return slot->real.load(std::memory_order_relaxed);
    const auto start = Clock::now();
    if (job->state == Job::kWaiting) g.done.wait(lock, [&] { return !g.paused || job->state != Job::kWaiting; });
    if (job->state == Job::kWaiting) {
        begin(*job);
        ++job->device->compiled_by_binding;
        lock.unlock();
        compile(job);
        lock.lock();
    } else {
        g.done.wait(lock, [&] { return job->state == Job::kDone; });
    }
    Device& d = *job->device;
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    d.waited_ms += ms;
    d.longest_wait_ms = std::max(d.longest_wait_ms, ms);
    return job->result;
}

// The driver's pipeline for a handle of the app's, compiled by now. Null if
// the driver could not make it.
VkPipeline real_of(VkPipeline pipeline) {
    const uint64_t handle = bits(pipeline);
    if (!stand_in(handle)) return pipeline;
    if (const Slot* slot = slot_of(handle))
        if (VkPipeline real = slot->real.load(std::memory_order_acquire)) return real;
    return wait_for(handle);
}
// The same without waiting: null if it is not compiled yet.
VkPipeline real_now(uint64_t handle) {
    if (!stand_in(handle)) return reinterpret_cast<VkPipeline>(handle);
    const Slot* slot = slot_of(handle);
    return slot ? slot->real.load(std::memory_order_acquire) : VK_NULL_HANDLE;
}

Device* find_device(VkDevice device) {
    std::lock_guard lock(g.lock);
    const auto it = g.devices.find(device);
    return it == g.devices.end() ? nullptr : it->second.get();
}

// --- commands: creation and destruction ---------------------------------------------------

// As without us, but for a base pipeline that is a stand-in.
VkResult create_on_the_spot(VkDevice device, VkPipelineCache cache, uint32_t count, const VkGraphicsPipelineCreateInfo* infos, VkPipeline* out) {
    std::vector<VkGraphicsPipelineCreateInfo> own;
    for (uint32_t i = 0; i < count; ++i) {
        if (!(infos[i].flags & VK_PIPELINE_CREATE_DERIVATIVE_BIT) || !stand_in(bits(infos[i].basePipelineHandle))) continue;
        if (own.empty()) own.assign(infos, infos + count);
        own[i].basePipelineHandle = real_of(infos[i].basePipelineHandle);
        if (!own[i].basePipelineHandle) own[i].flags &= ~VK_PIPELINE_CREATE_DERIVATIVE_BIT;  // it failed: made without it
    }
    return host<PFN_vkCreateGraphicsPipelines>("vkCreateGraphicsPipelines")(device, cache, count, own.empty() ? infos : own.data(), nullptr, out);
}

void tell_once(const Description& description) {
    std::lock_guard lock(g.lock);
    if (g.told.size() < 8 && g.told.emplace(description.what(), description.value()).second)
        LOGI("vulkan", "a pipeline is compiled on the spot: %s %u", description.what(), description.value());
}

uint64_t CreateGraphicsPipelines(const uint64_t* a) {
    const auto device = a_<VkDevice>(a[0]);
    const auto cache = a_<VkPipelineCache>(a[1]);
    const auto count = static_cast<uint32_t>(a[2]);
    const auto* infos = a_<const VkGraphicsPipelineCreateInfo*>(a[3]);
    auto* const out = a_<VkPipeline*>(a[5]);

    Device* d = find_device(device);
    if (d && d->off.load(std::memory_order_relaxed)) d = nullptr;
    for (uint32_t i = 0; d && i < count; ++i)
        if (infos[i].flags & ~kKnownFlags) d = nullptr;
    if (d && cache) {
        std::lock_guard lock(g.lock);
        if (d->unsynchronized.count(cache)) d = nullptr;
    }
    if (!d || !count) return r_(create_on_the_spot(device, cache, count, infos, out));

    const auto create = host<PFN_vkCreateGraphicsPipelines>("vkCreateGraphicsPipelines");
    std::vector<VkGraphicsPipelineCreateInfo> asked(infos, infos + count);
    for (uint32_t i = 0; i < count; ++i) {
        asked[i].flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
        out[i] = VK_NULL_HANDLE;
    }
    VkResult r = create(device, cache, count, asked.data(), nullptr, out);
    if (r < 0) {  // an error: the app's own call finds out which
        for (uint32_t i = 0; i < count; ++i)
            if (out[i]) host<PFN_vkDestroyPipeline>("vkDestroyPipeline")(device, out[i], nullptr);
        return r_(create_on_the_spot(device, cache, count, infos, out));
    }
    uint32_t had = 0, on_the_spot = 0;
    r = VK_SUCCESS;
    for (uint32_t i = 0; i < count; ++i) {
        if (out[i]) {
            ++had;
            continue;
        }
        auto description = std::make_unique<Description>();
        if (description->copy(infos[i])) {
            out[i] = enqueue(*d, cache, std::move(description));
            if (out[i]) continue;
        } else {
            tell_once(*description);
        }
        ++on_the_spot;
        const VkResult one = create(device, cache, 1, &infos[i], nullptr, &out[i]);
        if (one != VK_SUCCESS) r = one;
    }
    std::lock_guard lock(g.lock);
    d->had += had;
    d->on_the_spot += on_the_spot;
    return r_(r);
}

uint64_t DestroyPipeline(const uint64_t* a) {
    const auto device = a_<VkDevice>(a[0]);
    VkPipeline pipeline = a_<VkPipeline>(a[1]);
    Destructions due;
    std::unique_ptr<Description> description;
    if (stand_in(a[1])) {
        std::lock_guard lock(g.lock);
        Slot* const slot = slot_of(a[1]);
        if (!slot || !slot->device) return 0;
        pipeline = slot->real.load(std::memory_order_relaxed);
        if (const JobRef job = slot->job) {
            if (job->state == Job::kWaiting) {  // nobody needs it any more
                description = std::move(job->description);
                close_job(*job, due);
            } else {
                job->destroyed = true;  // whoever compiles it destroys it
            }
        }
        free_slot(*slot, static_cast<uint32_t>(a[1]) & ((1u << kIndexBits) - 1));
    }
    if (pipeline || !stand_in(a[1])) host<PFN_vkDestroyPipeline>("vkDestroyPipeline")(device, pipeline, nullptr);
    for (const auto& destruction : due) destruction();
    return 0;
}

// The app may destroy what a pipeline was made from as soon as the creation
// has returned. While jobs are open that waits until those are done that were
// there at this time.
template <typename Handle, typename Destroy>
uint64_t destroy_when_unused(const uint64_t* a, const char* name) {
    const auto device = a_<VkDevice>(a[0]);
    const auto handle = a_<Handle>(a[1]);
    const auto destroy = host<Destroy>(name);
    if (!destroy) return 0;
    if (handle && g_open.load(std::memory_order_acquire)) {
        std::lock_guard lock(g.lock);
        const auto it = g.devices.find(device);
        if (it != g.devices.end() && !it->second->open.empty()) {
            it->second->later.emplace_back(it->second->next_number, [=] { destroy(device, handle, nullptr); });
            return 0;
        }
    }
    destroy(device, handle, nullptr);
    return 0;
}
#define AXRB_WHEN_UNUSED(Command, Handle) \
    uint64_t Command(const uint64_t* a) { return destroy_when_unused<Handle, PFN_vk##Command>(a, "vk" #Command); }
AXRB_WHEN_UNUSED(DestroyShaderModule, VkShaderModule)
AXRB_WHEN_UNUSED(DestroyPipelineLayout, VkPipelineLayout)
AXRB_WHEN_UNUSED(DestroyRenderPass, VkRenderPass)
AXRB_WHEN_UNUSED(DestroyDescriptorSetLayout, VkDescriptorSetLayout)
AXRB_WHEN_UNUSED(DestroySampler, VkSampler)
AXRB_WHEN_UNUSED(DestroySamplerYcbcrConversion, VkSamplerYcbcrConversion)
AXRB_WHEN_UNUSED(DestroySamplerYcbcrConversionKHR, VkSamplerYcbcrConversion)
#undef AXRB_WHEN_UNUSED

// --- commands: pipeline caches ------------------------------------------------------------

uint64_t CreatePipelineCache(const uint64_t* a) {
    const auto device = a_<VkDevice>(a[0]);
    const auto* info = a_<const VkPipelineCacheCreateInfo*>(a[1]);
    auto* const out = a_<VkPipelineCache*>(a[3]);
    const VkResult r = host<PFN_vkCreatePipelineCache>("vkCreatePipelineCache")(device, info, nullptr, out);
    if (r == VK_SUCCESS && info->flags) {  // the app sees to it that one thread uses it at a time: not ours
        std::lock_guard lock(g.lock);
        if (const auto it = g.devices.find(device); it != g.devices.end()) it->second->unsynchronized.insert(*out);
    }
    return r_(r);
}

uint64_t DestroyPipelineCache(const uint64_t* a) {
    {
        std::lock_guard lock(g.lock);
        if (const auto it = g.devices.find(a_<VkDevice>(a[0])); it != g.devices.end()) {
            it->second->unsynchronized.erase(a_<VkPipelineCache>(a[1]));
            it->second->cache_data.erase(a_<VkPipelineCache>(a[1]));
        }
    }
    return destroy_when_unused<VkPipelineCache, PFN_vkDestroyPipelineCache>(a, "vkDestroyPipelineCache");
}

// An app asks for the size, then for the data. A job that ends in between must
// not make that data too large, so what the first question found is kept for
// the second. Nothing waits for open jobs: what they compile is missing in
// this data, and the driver's own cache has it at the next start.
uint64_t GetPipelineCacheData(const uint64_t* a) {
    const auto device = a_<VkDevice>(a[0]);
    const auto cache = a_<VkPipelineCache>(a[1]);
    auto* const size = a_<size_t*>(a[2]);
    void* const data = a_<void*>(a[3]);
    const auto get = host<PFN_vkGetPipelineCacheData>("vkGetPipelineCacheData");
    std::vector<uint8_t> kept;
    bool known = false, grows = false;
    {
        std::lock_guard lock(g.lock);
        if (const auto it = g.devices.find(device); it != g.devices.end()) {
            Device& d = *it->second;
            if (const auto had = d.cache_data.find(cache); had != d.cache_data.end()) {
                kept = std::move(had->second);
                known = true;
                d.cache_data.erase(had);
            }
            for (const auto& [number, job] : d.open) grows |= job->cache == cache;
        }
    }
    if (data) {
        if (!known || *size < kept.size()) return r_(get(device, cache, size, data));
        std::copy(kept.begin(), kept.end(), static_cast<uint8_t*>(data));
        *size = kept.size();
        return r_(VK_SUCCESS);
    }
    if (!grows) return r_(get(device, cache, size, nullptr));
    VkResult r;
    size_t bytes = 0;
    do {
        if ((r = get(device, cache, &bytes, nullptr)) != VK_SUCCESS) return r_(r);
        kept.resize(bytes);
        r = get(device, cache, &bytes, kept.data());
    } while (r == VK_INCOMPLETE);
    if (r != VK_SUCCESS) return r_(r);
    kept.resize(bytes);
    *size = bytes;
    std::lock_guard lock(g.lock);
    if (const auto it = g.devices.find(device); it != g.devices.end()) it->second->cache_data[cache] = std::move(kept);
    return r_(VK_SUCCESS);
}

// Nobody else may use the cache that is merged into: jobs with it that have
// begun are waited for, and none begins meanwhile.
uint64_t MergePipelineCaches(const uint64_t* a) {
    const auto merge = host<PFN_vkMergePipelineCaches>("vkMergePipelineCaches");
    const auto device = a_<VkDevice>(a[0]);
    const auto target = a_<VkPipelineCache>(a[1]);
    const auto call = [&] { return r_(merge(device, target, static_cast<uint32_t>(a[2]), a_<const VkPipelineCache*>(a[3]))); };
    if (!g_open.load(std::memory_order_acquire)) return call();
    {
        std::unique_lock lock(g.lock);
        ++g.paused;
        g.done.wait(lock, [&] {
            const auto it = g.devices.find(device);
            return it == g.devices.end() || std::none_of(it->second->open.begin(), it->second->open.end(), [&](const auto& open) {
                return open.second->state == Job::kRunning && open.second->cache == target;
            });
        });
    }
    const uint64_t r = call();
    {
        std::lock_guard lock(g.lock);
        --g.paused;
    }
    g.work.notify_all();
    g.done.notify_all();
    return r;
}

// --- commands: other uses of a pipeline ---------------------------------------------------

uint64_t CmdBindPipeline(const uint64_t* a) {
    const VkPipeline pipeline = real_of(a_<VkPipeline>(a[2]));
    // Null: neither it nor its replacement could be made (compile() has said so).
    if (pipeline || !a[2]) host<PFN_vkCmdBindPipeline>("vkCmdBindPipeline")(a_<VkCommandBuffer>(a[0]), static_cast<VkPipelineBindPoint>(a[1]), pipeline);
    return 0;
}

uint64_t GetShaderInfoAMD(const uint64_t* a) {
    const auto next = host<PFN_vkGetShaderInfoAMD>("vkGetShaderInfoAMD");
    const VkPipeline pipeline = real_of(a_<VkPipeline>(a[1]));
    if (!next || !pipeline) return r_(VK_ERROR_EXTENSION_NOT_PRESENT);
    return r_(next(a_<VkDevice>(a[0]), pipeline, static_cast<VkShaderStageFlagBits>(a[2]), static_cast<VkShaderInfoTypeAMD>(a[3]),
                   a_<size_t*>(a[4]), a_<void*>(a[5])));
}

uint64_t GetPipelineExecutablePropertiesKHR(const uint64_t* a) {
    const auto next = host<PFN_vkGetPipelineExecutablePropertiesKHR>("vkGetPipelineExecutablePropertiesKHR");
    VkPipelineInfoKHR info = *a_<const VkPipelineInfoKHR*>(a[1]);
    info.pipeline = real_of(info.pipeline);
    if (!next || !info.pipeline) return r_(VK_ERROR_EXTENSION_NOT_PRESENT);
    return r_(next(a_<VkDevice>(a[0]), &info, a_<uint32_t*>(a[2]), a_<VkPipelineExecutablePropertiesKHR*>(a[3])));
}

uint64_t GetPipelinePropertiesEXT(const uint64_t* a) {
    const auto next = host<PFN_vkGetPipelinePropertiesEXT>("vkGetPipelinePropertiesEXT");
    VkPipelineInfoEXT info = *a_<const VkPipelineInfoEXT*>(a[1]);
    info.pipeline = real_of(info.pipeline);
    if (!next || !info.pipeline) return r_(VK_ERROR_EXTENSION_NOT_PRESENT);
    return r_(next(a_<VkDevice>(a[0]), &info, a_<VkBaseOutStructure*>(a[2])));
}

uint64_t set_private_data(const uint64_t* a, const char* name) {
    const auto next = host<PFN_vkSetPrivateData>(name);
    const uint64_t object = a[1] == VK_OBJECT_TYPE_PIPELINE ? bits(real_of(a_<VkPipeline>(a[2]))) : a[2];
    if (!next || !object) return r_(VK_ERROR_EXTENSION_NOT_PRESENT);
    return r_(next(a_<VkDevice>(a[0]), static_cast<VkObjectType>(a[1]), object, a_<VkPrivateDataSlot>(a[3]), a[4]));
}
uint64_t SetPrivateData(const uint64_t* a) { return set_private_data(a, "vkSetPrivateData"); }
uint64_t SetPrivateDataEXT(const uint64_t* a) { return set_private_data(a, "vkSetPrivateDataEXT"); }

uint64_t get_private_data(const uint64_t* a, const char* name) {
    const auto next = host<PFN_vkGetPrivateData>(name);
    const uint64_t object = a[1] == VK_OBJECT_TYPE_PIPELINE ? bits(real_of(a_<VkPipeline>(a[2]))) : a[2];
    if (next && object) next(a_<VkDevice>(a[0]), static_cast<VkObjectType>(a[1]), object, a_<VkPrivateDataSlot>(a[3]), a_<uint64_t*>(a[4]));
    return 0;
}
uint64_t GetPrivateData(const uint64_t* a) { return get_private_data(a, "vkGetPrivateData"); }
uint64_t GetPrivateDataEXT(const uint64_t* a) { return get_private_data(a, "vkGetPrivateDataEXT"); }

// Names and tags are for debuggers. A pipeline that is still being compiled
// goes without: an app that names all it creates must not wait for each.
template <typename Info, typename Next>
uint64_t name_object(const uint64_t* a, const char* name, uint64_t Info::*object, bool pipeline) {
    const auto next = host<Next>(name);
    if (!next) return r_(VK_ERROR_EXTENSION_NOT_PRESENT);
    Info info = *a_<const Info*>(a[1]);
    if (pipeline && !(info.*object = bits(real_now(info.*object)))) return r_(VK_SUCCESS);
    return r_(next(a_<VkDevice>(a[0]), &info));
}
uint64_t SetDebugUtilsObjectNameEXT(const uint64_t* a) {
    return name_object<VkDebugUtilsObjectNameInfoEXT, PFN_vkSetDebugUtilsObjectNameEXT>(
        a, "vkSetDebugUtilsObjectNameEXT", &VkDebugUtilsObjectNameInfoEXT::objectHandle,
        a_<const VkDebugUtilsObjectNameInfoEXT*>(a[1])->objectType == VK_OBJECT_TYPE_PIPELINE);
}
uint64_t SetDebugUtilsObjectTagEXT(const uint64_t* a) {
    return name_object<VkDebugUtilsObjectTagInfoEXT, PFN_vkSetDebugUtilsObjectTagEXT>(
        a, "vkSetDebugUtilsObjectTagEXT", &VkDebugUtilsObjectTagInfoEXT::objectHandle,
        a_<const VkDebugUtilsObjectTagInfoEXT*>(a[1])->objectType == VK_OBJECT_TYPE_PIPELINE);
}
uint64_t DebugMarkerSetObjectNameEXT(const uint64_t* a) {
    return name_object<VkDebugMarkerObjectNameInfoEXT, PFN_vkDebugMarkerSetObjectNameEXT>(
        a, "vkDebugMarkerSetObjectNameEXT", &VkDebugMarkerObjectNameInfoEXT::object,
        a_<const VkDebugMarkerObjectNameInfoEXT*>(a[1])->objectType == VK_DEBUG_REPORT_OBJECT_TYPE_PIPELINE_EXT);
}
uint64_t DebugMarkerSetObjectTagEXT(const uint64_t* a) {
    return name_object<VkDebugMarkerObjectTagInfoEXT, PFN_vkDebugMarkerSetObjectTagEXT>(
        a, "vkDebugMarkerSetObjectTagEXT", &VkDebugMarkerObjectTagInfoEXT::object,
        a_<const VkDebugMarkerObjectTagInfoEXT*>(a[1])->objectType == VK_DEBUG_REPORT_OBJECT_TYPE_PIPELINE_EXT);
}

}  // namespace

void init(Lookup lookup, int threads) {
    g_lookup = lookup;
    g_threads = threads;
}

// Every command that takes a pipeline, by itself or in a structure, is either
// here or can never see a stand-in (direct/tests/vk_pipelines.cpp compares
// this with the headers). A stand-in is a graphics pipeline made with none but
// kKnownFlags and structures known to Description, so it is not:
//   - a compute, ray tracing or execution graph pipeline, nor the base of one:
//     vkCreateComputePipelines, vkCreateRayTracingPipelines*,
//     vkCreateExecutionGraphPipelinesAMDX, vkGetRayTracing*, vkCompileDeferredNV,
//     vkGetExecutionGraphPipeline*, vkCmdUpdatePipelineIndirectBufferNV,
//     vkGetPipelineIndirectDeviceAddressNV, vkGetPipelineIndirectMemoryRequirementsNV;
//   - a library (VkPipelineLibraryCreateInfoKHR);
//   - usable in generated commands or as a shader group (INDIRECT_BINDABLE_BIT_NV):
//     vkCmdBindPipelineShaderGroupNV, vkCmdPreprocessGeneratedCommandsNV,
//     vkCmdExecuteGeneratedCommandsNV, vkGetGeneratedCommandsMemoryRequirementsNV;
//   - made for statistics (CAPTURE_*_BIT_KHR): vkGetPipelineExecutableStatisticsKHR,
//     vkGetPipelineExecutableInternalRepresentationsKHR.
std::vector<std::pair<const char*, Override>> overrides() {
    return {
        {"vkCreateGraphicsPipelines", CreateGraphicsPipelines},
        {"vkDestroyPipeline", DestroyPipeline},
        {"vkCmdBindPipeline", CmdBindPipeline},
        {"vkDestroyShaderModule", DestroyShaderModule},
        {"vkDestroyPipelineLayout", DestroyPipelineLayout},
        {"vkDestroyRenderPass", DestroyRenderPass},
        {"vkDestroyDescriptorSetLayout", DestroyDescriptorSetLayout},
        {"vkDestroySampler", DestroySampler},
        {"vkDestroySamplerYcbcrConversion", DestroySamplerYcbcrConversion},
        {"vkDestroySamplerYcbcrConversionKHR", DestroySamplerYcbcrConversionKHR},
        {"vkCreatePipelineCache", CreatePipelineCache},
        {"vkDestroyPipelineCache", DestroyPipelineCache},
        {"vkGetPipelineCacheData", GetPipelineCacheData},
        {"vkMergePipelineCaches", MergePipelineCaches},
        {"vkGetShaderInfoAMD", GetShaderInfoAMD},
        {"vkGetPipelineExecutablePropertiesKHR", GetPipelineExecutablePropertiesKHR},
        {"vkGetPipelinePropertiesEXT", GetPipelinePropertiesEXT},
        {"vkSetPrivateData", SetPrivateData},
        {"vkSetPrivateDataEXT", SetPrivateDataEXT},
        {"vkGetPrivateData", GetPrivateData},
        {"vkGetPrivateDataEXT", GetPrivateDataEXT},
        {"vkSetDebugUtilsObjectNameEXT", SetDebugUtilsObjectNameEXT},
        {"vkSetDebugUtilsObjectTagEXT", SetDebugUtilsObjectTagEXT},
        {"vkDebugMarkerSetObjectNameEXT", DebugMarkerSetObjectNameEXT},
        {"vkDebugMarkerSetObjectTagEXT", DebugMarkerSetObjectTagEXT},
    };
}

// --- devices ------------------------------------------------------------------------------

void prepare_device(VkInstance instance, VkPhysicalDevice physical, VkDeviceCreateInfo& info, std::vector<const char*>& extensions,
                    DeviceFeatures& state) {
    auto enumerate = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(g_lookup(instance, "vkEnumerateDeviceExtensionProperties"));
    auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(g_lookup(instance, "vkGetPhysicalDeviceFeatures2"));
    if (!query) query = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(g_lookup(instance, "vkGetPhysicalDeviceFeatures2KHR"));
    if (!enumerate || !query) return;
    uint32_t n = 0;
    if (enumerate(physical, nullptr, &n, nullptr) != VK_SUCCESS) return;
    std::vector<VkExtensionProperties> available(n);
    if (enumerate(physical, nullptr, &n, available.data()) != VK_SUCCESS) return;
    constexpr const char* kExtension = VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME;
    if (std::none_of(available.begin(), available.end(), [&](const auto& e) { return std::strcmp(e.extensionName, kExtension) == 0; })) return;
    VkPhysicalDeviceFeatures2 all{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &state.own};
    query(physical, &all);
    if (!state.own.pipelineCreationCacheControl) return;

    state.chain = info.pNext;
    state.extensions = extensions.size();
    for (auto* node = static_cast<const VkBaseInStructure*>(info.pNext); node; node = node->pNext) {
        auto* const s = const_cast<VkBaseInStructure*>(node);
        if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES)
            state.app = &reinterpret_cast<VkPhysicalDevicePipelineCreationCacheControlFeatures*>(s)->pipelineCreationCacheControl;
        else if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES)
            state.app = &reinterpret_cast<VkPhysicalDeviceVulkan13Features*>(s)->pipelineCreationCacheControl;
    }
    if (state.app) {
        // Guest memory: restored in finish_device. A constant one stays as it is.
        state.app_value = *state.app;
        if (!state.app_value && !faults::guarded([&] { *state.app = VK_TRUE; })) return;
    } else {
        state.own.pNext = const_cast<void*>(info.pNext);
        info.pNext = &state.own;
        if (std::none_of(extensions.begin(), extensions.end(), [&](const char* e) { return std::strcmp(e, kExtension) == 0; }))
            extensions.push_back(kExtension);
        info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
        info.ppEnabledExtensionNames = extensions.data();
    }
    state.active = true;
}

bool withdraw(VkDeviceCreateInfo& info, std::vector<const char*>& extensions, DeviceFeatures& state) {
    if (!state.active) return false;
    state.active = false;
    if (state.app) {
        if (state.app_value) return false;  // the app's own wish
        *state.app = VK_FALSE;
        return true;
    }
    info.pNext = state.chain;
    extensions.resize(state.extensions);
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    return true;
}

void finish_device(DeviceFeatures& state, VkResult result, VkDevice device) {
    if (!state.active) return;
    if (state.app && !state.app_value) *state.app = VK_FALSE;
    if (result != VK_SUCCESS) return;
    auto d = std::make_unique<Device>();
    d->handle = device;
    std::lock_guard lock(g.lock);
    g.devices[device] = std::move(d);
}

void remove_device(VkDevice device) {
    Destructions due;
    std::unique_ptr<Device> d;
    std::vector<std::unique_ptr<Description>> descriptions;
    {
        std::unique_lock lock(g.lock);
        const auto it = g.devices.find(device);
        if (it == g.devices.end()) return;
        for (const JobRef& job : g.queue) {
            if (job->device != it->second.get() || job->state != Job::kWaiting) continue;
            descriptions.push_back(std::move(job->description));
            close_job(*job, due);
        }
        g.done.wait(lock, [&] { return it->second->running == 0; });
        d = std::move(it->second);
        g.devices.erase(it);
        for (uint32_t i = 0; i < g.slots; ++i)
            if (Slot& slot = slot_at(i); slot.device == d.get()) free_slot(slot, i);
        if (d->compiled > d->reported) report(*d);
    }
    for (auto& [number, destruction] : d->later) destruction();
    for (const auto& destruction : due) destruction();
}

bool idle() {
    std::lock_guard lock(g.lock);
    return std::all_of(g.devices.begin(), g.devices.end(), [](const auto& d) { return d.second->open.empty() && !d.second->running; });
}
bool is_stand_in(VkPipeline pipeline) { return stand_in(bits(pipeline)); }

}  // namespace axrb::vkpipe
