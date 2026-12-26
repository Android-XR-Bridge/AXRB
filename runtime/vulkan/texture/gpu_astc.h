#pragma once
// Refract's ASTC -> BC3 compute kernel, with AXRB-owned staging and lifetimes.
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>
#include <type_traits>
#include "astc_bc3_spirv.h"
namespace axrb::texture {
class GpuAstc {
public:
    struct Push {
        uint32_t sourceOffset, destinationOffset, rowBlocks, sliceBlocks, blocksX, blocksY, outBlocksX, outBlocksY, width, height, format;
    };
    // kMaxSets more jobs of one queue family; see blockFor.
    struct Block {
        VkDescriptorPool sets = VK_NULL_HANDLE;
        VkCommandPool commands = VK_NULL_HANDLE;
        uint32_t family = 0, used = 0;
    };
    struct Job {
        GpuAstc* owner;
        Block* block = nullptr; // has the set and the command buffer, if not descriptorPool_ and pool
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer command = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        ~Job() { owner->release(*this); }
    };
    GpuAstc(VkDevice device, PFN_vkGetDeviceProcAddr gdpa, PFN_vkSetDeviceLoaderData loader)
        : device_(device), loader_(loader) { ready_ = loader && (compileOnThread(gdpa) || compile(gdpa)); }
    ~GpuAstc() {
        if (compiler_.joinable()) { compiler_.join(); ready_ = compiled_; }
        if (!ready_) return;
        destroyDescriptorPool_(device_, descriptorPool_, nullptr);
        destroyPipeline_(device_, pipeline_, nullptr);
        destroyPipelineLayout_(device_, pipelineLayout_, nullptr);
        destroySetLayout_(device_, setLayout_, nullptr);
    }
    // The driver takes about a second to compile the shader when it does not have
    // it: at the first start and after every driver update. With a function here,
    // set before the first device, that happens on a thread instead of in the
    // constructor, where it holds up vkCreateDevice. The function hears how it
    // went, on that thread. Only the HLE runtime sets it.
    using Report = void (*)(bool compiled, double milliseconds);
    static inline std::atomic<Report> on_a_thread{nullptr};
    // The same for the device's whole life. While the shader is being compiled, or if that fails on the
    // thread, record() has nothing to give and the CPU makes the same BC3.
    bool ready() const { return ready_; }
    // For more than kMaxSets jobs at a time; without this the CPU has to
    // transcode what is past them. Called before the first record(). The function
    // hears once that there is a block, and once that there cannot be one.
    using Note = void (*)(bool warning, const char* what);
    void allow_blocks(PFN_vkGetDeviceProcAddr gdpa, Note note) {
        note_ = note;
        createDescriptorPool_ = reinterpret_cast<PFN_vkCreateDescriptorPool>(gdpa(device_, "vkCreateDescriptorPool"));
        freeCommands_ = reinterpret_cast<PFN_vkFreeCommandBuffers>(gdpa(device_, "vkFreeCommandBuffers"));
        blocksAllowed_ = ready_ && createDescriptorPool_ && freeCommands_;
    }
    std::shared_ptr<Job> record(uint32_t family, VkBuffer buffer, VkDeviceSize bytes,
                               const std::vector<Push>& regions, const std::vector<uint32_t>& slices) {
        if (!compiled_.load(std::memory_order_acquire)) return {};
        auto job = std::make_shared<Job>(); job->owner = this;
        // Descriptor pools are externally synchronized. Each job owns a separate
        // command pool, so reset/free of different application buffers is safe.
        // Those of a block share one, which only the holder of this lock uses.
        std::unique_lock lock(mutex_);
        VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        setInfo.descriptorPool = descriptorPool_; setInfo.descriptorSetCount = 1; setInfo.pSetLayouts = &setLayout_;
        if (allocateSets_(device_, &setInfo, &job->set) != VK_SUCCESS) {
            if (!blocksAllowed_ || !(job->block = blockFor(family))) return {};
            ++job->block->used;
            setInfo.descriptorPool = job->block->sets;
            if (allocateSets_(device_, &setInfo, &job->set) != VK_SUCCESS) return {};
        }
        VkDescriptorBufferInfo binding{buffer, 0, bytes};
        VkWriteDescriptorSet writes[2]{};
        for (uint32_t i=0;i<2;++i) {
            writes[i].sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; writes[i].dstSet=job->set;
            writes[i].dstBinding=i; writes[i].descriptorCount=1; writes[i].descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo=&binding;
        }
        updateSets_(device_,2,writes,0,nullptr);
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pool.queueFamilyIndex=family;
        if (!job->block && createCommandPool_(device_,&pool,nullptr,&job->pool)!=VK_SUCCESS) return {};
        VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        alloc.commandPool=job->block?job->block->commands:job->pool; alloc.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY; alloc.commandBufferCount=1;
        if (allocateCommands_(device_,&alloc,&job->command)!=VK_SUCCESS || loader_(device_,job->command)!=VK_SUCCESS) return {};
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        if (beginCommands_(job->command,&begin)!=VK_SUCCESS) return {};
        bindPipeline_(job->command,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline_);
        bindSets_(job->command,VK_PIPELINE_BIND_POINT_COMPUTE,pipelineLayout_,0,1,&job->set,0,nullptr);
        for (size_t i=0;i<regions.size();++i) {
            const auto& p=regions[i];
            pushConstants_(job->command,pipelineLayout_,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(Push),&p);
            dispatch_(job->command,(p.outBlocksX+3)/4,(p.outBlocksY+3)/4,slices[i]);
        }
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT; barrier.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
        barrier_(job->command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,1,&barrier,0,nullptr,0,nullptr);
        if (endCommands_(job->command)!=VK_SUCCESS) return {};
        return job;
    }
private:
    void release(Job& job) {
        std::lock_guard lock(mutex_);
        if (Block* block = job.block) {
            if (job.command) freeCommands_(device_,block->commands,1,&job.command);
            if (job.set) freeSets_(device_,block->sets,1,&job.set);
            if (!--block->used) destroyBlock(*block);
            return;
        }
        if (job.pool) destroyCommandPool_(device_,job.pool,nullptr);
        if (job.set) freeSets_(device_,descriptorPool_,1,&job.set);
    }
    // A place for a job when descriptorPool_ is full: a loading screen can have
    // hundreds of uploads recorded before the first of them is done. A block's
    // jobs share a command pool, since one for each job takes the driver up to
    // 2 MB. The block goes with its last job. Null, for the CPU to do it: out
    // of memory, or a game that never resets or frees its command buffers has
    // filled kMaxBlocks. Called with mutex_ held.
    Block* blockFor(uint32_t family) {
        Block* unused = nullptr;
        for (Block& block : blocks_) {
            if (!block.used) { if (!unused) unused = &block; }
            else if (block.family == family && block.used < kMaxSets) return &block;
        }
        Block block; block.family = family;
        if (!unused || !createPools(block)) {
            noteOnce(true, failed_, "ASTC: no GPU resources for more uploads at a time; the CPU transcodes the rest");
            return nullptr;
        }
        noteOnce(false, used_, "ASTC: more than 128 uploads at a time on the GPU (AXRB_DIRECT_ASTC_BLOCKS=0 leaves those to the CPU)");
        *unused = block;
        return unused;
    }
    bool createPools(Block& block) {
        VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * kMaxSets};
        VkDescriptorPoolCreateInfo sets{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        sets.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT; sets.maxSets = kMaxSets;
        sets.poolSizeCount = 1; sets.pPoolSizes = &poolSize;
        if (createDescriptorPool_(device_, &sets, nullptr, &block.sets) != VK_SUCCESS) return false;
        VkCommandPoolCreateInfo commands{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; commands.queueFamilyIndex = block.family;
        if (createCommandPool_(device_, &commands, nullptr, &block.commands) == VK_SUCCESS) return true;
        destroyDescriptorPool_(device_, block.sets, nullptr);
        return false;
    }
    void destroyBlock(Block& block) {
        destroyCommandPool_(device_, block.commands, nullptr);
        destroyDescriptorPool_(device_, block.sets, nullptr);
        block = {};
    }
    void noteOnce(bool warning, bool& noted, const char* what) {
        if (!noted) note_(warning, what);
        noted = true;
    }
    VkDevice device_;
    PFN_vkSetDeviceLoaderData loader_;
    bool ready_=false;
    std::atomic<bool> compiled_{false};
    std::thread compiler_;
    std::mutex mutex_;
    bool compile(PFN_vkGetDeviceProcAddr gdpa) {
        const bool ok = createGpu(gdpa);
        compiled_.store(ok, std::memory_order_release);
        return ok;
    }
    // False: not wanted, or there is no thread to be had.
    bool compileOnThread(PFN_vkGetDeviceProcAddr gdpa) {
        const Report report = on_a_thread;
        if (!report) return false;
        try {
            compiler_ = std::thread([this, gdpa, report] {
                const auto start = std::chrono::steady_clock::now();
                const bool ok = compile(gdpa);
                report(ok, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
            });
        } catch (const std::system_error&) {
            return false;
        }
        return true;
    }
    bool createGpu(PFN_vkGetDeviceProcAddr gdpa) {
        auto load = [&](auto& fn, const char* name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(gdpa(device_, name)); return fn != nullptr; };
        PFN_vkCreateShaderModule createShader = nullptr; PFN_vkDestroyShaderModule destroyShader = nullptr;
        PFN_vkCreateDescriptorSetLayout createSetLayout = nullptr; PFN_vkCreatePipelineLayout createPipelineLayout = nullptr;
        PFN_vkCreateComputePipelines createPipelines = nullptr; PFN_vkCreateDescriptorPool createDescriptorPool = nullptr;
        bool ok = load(createShader, "vkCreateShaderModule") && load(destroyShader, "vkDestroyShaderModule") &&
            load(createSetLayout, "vkCreateDescriptorSetLayout") && load(destroySetLayout_, "vkDestroyDescriptorSetLayout") &&
            load(createPipelineLayout, "vkCreatePipelineLayout") && load(destroyPipelineLayout_, "vkDestroyPipelineLayout") &&
            load(createPipelines, "vkCreateComputePipelines") && load(destroyPipeline_, "vkDestroyPipeline") &&
            load(createDescriptorPool, "vkCreateDescriptorPool") && load(destroyDescriptorPool_, "vkDestroyDescriptorPool") &&
            load(allocateSets_, "vkAllocateDescriptorSets") && load(freeSets_, "vkFreeDescriptorSets") &&
            load(updateSets_, "vkUpdateDescriptorSets") && load(createCommandPool_, "vkCreateCommandPool") &&
            load(destroyCommandPool_, "vkDestroyCommandPool") && load(allocateCommands_, "vkAllocateCommandBuffers") &&
            load(beginCommands_, "vkBeginCommandBuffer") && load(endCommands_, "vkEndCommandBuffer") &&
            load(bindPipeline_, "vkCmdBindPipeline") && load(bindSets_, "vkCmdBindDescriptorSets") &&
            load(pushConstants_, "vkCmdPushConstants") && load(dispatch_, "vkCmdDispatch") && load(barrier_, "vkCmdPipelineBarrier");
        if (!ok) return false;
        VkShaderModuleCreateInfo shaderInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        shaderInfo.codeSize = sizeof(shaders::kAstcBc3); shaderInfo.pCode = shaders::kAstcBc3;
        VkShaderModule shader = VK_NULL_HANDLE;
        if (createShader(device_, &shaderInfo, nullptr, &shader) != VK_SUCCESS) return false;
        VkDescriptorSetLayoutBinding bindings[2] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                   {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
        VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        setInfo.bindingCount = 2; setInfo.pBindings = bindings;
        VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        layoutInfo.setLayoutCount = 1; layoutInfo.pSetLayouts = &setLayout_; layoutInfo.pushConstantRangeCount = 1; layoutInfo.pPushConstantRanges = &range;
        VkComputePipelineCreateInfo pipelineInfo{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        pipelineInfo.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, shader, "main", nullptr};
        VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * kMaxSets};
        VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT; poolInfo.maxSets = kMaxSets;
        poolInfo.poolSizeCount = 1; poolInfo.pPoolSizes = &poolSize;
        ok = createSetLayout(device_, &setInfo, nullptr, &setLayout_) == VK_SUCCESS &&
             createPipelineLayout(device_, &layoutInfo, nullptr, &pipelineLayout_) == VK_SUCCESS &&
             (pipelineInfo.layout = pipelineLayout_, createPipelines(device_, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline_) == VK_SUCCESS) &&
             createDescriptorPool(device_, &poolInfo, nullptr, &descriptorPool_) == VK_SUCCESS;
        destroyShader(device_, shader, nullptr);
        if (!ok) {
            if (descriptorPool_) destroyDescriptorPool_(device_, descriptorPool_, nullptr);
            if (pipeline_) destroyPipeline_(device_, pipeline_, nullptr);
            if (pipelineLayout_) destroyPipelineLayout_(device_, pipelineLayout_, nullptr);
            if (setLayout_) destroySetLayout_(device_, setLayout_, nullptr);
        }
        return ok;
    }

    static constexpr uint32_t kMaxSets = 128, kMaxBlocks = 32;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool_ = VK_NULL_HANDLE;
    bool blocksAllowed_ = false, used_ = false, failed_ = false;
    Note note_ = nullptr;
    Block blocks_[kMaxBlocks]; // those with used = 0 have no pools
    PFN_vkCreateDescriptorPool createDescriptorPool_ = nullptr;
    PFN_vkFreeCommandBuffers freeCommands_ = nullptr;
    PFN_vkDestroyDescriptorSetLayout destroySetLayout_ = nullptr;
    PFN_vkDestroyPipelineLayout destroyPipelineLayout_ = nullptr;
    PFN_vkDestroyPipeline destroyPipeline_ = nullptr;
    PFN_vkDestroyDescriptorPool destroyDescriptorPool_ = nullptr;
    PFN_vkAllocateDescriptorSets allocateSets_ = nullptr;
    PFN_vkFreeDescriptorSets freeSets_ = nullptr;
    PFN_vkUpdateDescriptorSets updateSets_ = nullptr;
    PFN_vkCreateCommandPool createCommandPool_ = nullptr;
    PFN_vkDestroyCommandPool destroyCommandPool_ = nullptr;
    PFN_vkAllocateCommandBuffers allocateCommands_ = nullptr;
    PFN_vkBeginCommandBuffer beginCommands_ = nullptr;
    PFN_vkEndCommandBuffer endCommands_ = nullptr;
    PFN_vkCmdBindPipeline bindPipeline_ = nullptr;
    PFN_vkCmdBindDescriptorSets bindSets_ = nullptr;
    PFN_vkCmdPushConstants pushConstants_ = nullptr;
    PFN_vkCmdDispatch dispatch_ = nullptr;
    PFN_vkCmdPipelineBarrier barrier_ = nullptr;
};
}
