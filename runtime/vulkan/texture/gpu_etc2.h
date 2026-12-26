#pragma once
// ETC2/EAC -> BC on the GPU (shaders/etc2_bc.comp), for the HLE runtime: what
// gpu_astc.h is for ASTC. The blocks are the ones etc2_to_bc.h makes on the
// CPU, bit for bit. With `pixels` it makes the textures' pixels instead, those
// of decode_block, for images that are stored uncompressed.
//
// The CPU does not touch the texture: the GPU also fetches the blocks from the
// game's buffer, which a game may copy to an image from and so also to another
// buffer. It does so when the game's own copy would, at the submit, so what the
// game writes between recording the copy and submitting it counts.
//
// Nothing the GPU makes is used before it has shown that it makes the CPU's
// blocks (trusted). Without that, and whenever Vulkan refuses something, the
// CPU transcodes; which of them it is, is open up to the submit.
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>
#include <android/log.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <type_traits>
#include <vector>
#include "etc2_bc_spirv.h"
#include "etc2_test_picture.h"
#include "transcode_workers.h"

namespace axrb::texture {

class GpuEtc2 {
public:
    struct Push {
        uint32_t sourceOffset, destinationOffset, sourceRow, sourceSlice, blocksX, blocksY, codec;
    };

    // The transcodes in one staging buffer, for one command buffer of the game
    // at a time. All of them are one command buffer with one descriptor set, so
    // their number is limited by nothing but the staging memory. Used by one
    // thread at a time, and only when the GPU is done with it (as the staging
    // buffer).
    class Batch {
    public:
        explicit Batch(const GpuEtc2& gpu) : gpu_(gpu) {}
        ~Batch() {
            if (done_) gpu_.destroyFence_(gpu_.device_, done_, nullptr);
            if (commands_) gpu_.destroyCommandPool_(gpu_.device_, commands_, nullptr);
            if (sets_) gpu_.destroyDescriptorPool_(gpu_.device_, sets_, nullptr);
        }
        Batch(const Batch&) = delete;
        Batch& operator=(const Batch&) = delete;

        // Queue family of the game's command buffer. False: out of memory.
        bool use(uint32_t family) {
            if (commands_ && family_ == family) return true;
            if (commands_) gpu_.destroyCommandPool_(gpu_.device_, commands_, nullptr);
            commands_ = VK_NULL_HANDLE;
            family_ = family;
            VkCommandPool pool = VK_NULL_HANDLE;
            VkCommandPoolCreateInfo info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
            info.queueFamilyIndex = family;
            if (gpu_.createCommandPool_(gpu_.device_, &info, nullptr, &pool) != VK_SUCCESS) return false;
            VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
            allocate.commandPool = pool;
            allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocate.commandBufferCount = 1;
            if (gpu_.allocateCommands_(gpu_.device_, &allocate, &command_) != VK_SUCCESS ||
                gpu_.loader_(gpu_.device_, command_) != VK_SUCCESS) {
                gpu_.destroyCommandPool_(gpu_.device_, pool, nullptr);
                return false;
            }
            commands_ = pool;
            return true;
        }
        // Fetch `copy` from the game's buffer, then transcode `slices` slices.
        void add(VkBuffer source, const VkBufferCopy& copy, const Push& push, uint32_t slices) {
            if (sources_.empty() || sources_.back().buffer != source) sources_.push_back({source, {}});
            sources_.back().copies.push_back(copy);
            transcodes_.push_back({push, slices});
        }
        bool empty() const { return transcodes_.empty(); }
        void clear() { sources_.clear(); transcodes_.clear(); recorded_ = false; }

        // Everything added, as a command buffer to submit in front of the
        // game's; null if out of memory.
        VkCommandBuffer finish() {
            if (!recorded_) recorded_ = record();
            return recorded_ ? command_ : VK_NULL_HANDLE;
        }

    private:
        friend class GpuEtc2;
        struct Source { VkBuffer buffer; std::vector<VkBufferCopy> copies; };
        struct Transcode { Push push; uint32_t slices; };

        bool record() {
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            if (gpu_.resetCommandPool_(gpu_.device_, commands_, 0) != VK_SUCCESS || gpu_.beginCommands_(command_, &begin) != VK_SUCCESS) return false;
            for (const Source& source : sources_)
                gpu_.copyBuffer_(command_, source.buffer, buffer_, uint32_t(source.copies.size()), source.copies.data());
            barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                    VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
            gpu_.bindPipeline_(command_, VK_PIPELINE_BIND_POINT_COMPUTE, gpu_.pipeline_);
            gpu_.bindSets_(command_, VK_PIPELINE_BIND_POINT_COMPUTE, gpu_.pipelineLayout_, 0, 1, &set_, 0, nullptr);
            for (const Transcode& transcode : transcodes_) {
                const Push& p = transcode.push;
                gpu_.pushConstants_(command_, gpu_.pipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push), &p);
                gpu_.dispatch_(command_, (p.blocksX + 7) / 8, (p.blocksY + 7) / 8, transcode.slices);
            }
            barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            if (done_) barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
            return gpu_.endCommands_(command_) == VK_SUCCESS;
        }

        void barrier(VkPipelineStageFlags from, VkAccessFlags written, VkPipelineStageFlags to, VkAccessFlags read) {
            VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, written, read};
            gpu_.barrier_(command_, from, to, 0, 1, &memory, 0, nullptr, 0, nullptr);
        }

        const GpuEtc2& gpu_;
        VkBuffer buffer_ = VK_NULL_HANDLE;
        VkDescriptorPool sets_ = VK_NULL_HANDLE;
        VkDescriptorSet set_ = VK_NULL_HANDLE;
        VkCommandPool commands_ = VK_NULL_HANDLE;
        VkCommandBuffer command_ = VK_NULL_HANDLE;
        uint32_t family_ = 0;
        bool recorded_ = false;
        VkFence done_ = VK_NULL_HANDLE;  // of the test, whose blocks the CPU reads
        std::vector<Source> sources_;
        std::vector<Transcode> transcodes_;
    };

    GpuEtc2(VkDevice device, PFN_vkGetDeviceProcAddr gdpa, PFN_vkSetDeviceLoaderData loader, bool pixels = false)
        : device_(device), gdpa_(gdpa), loader_(loader), pixels_(pixels) {}
    ~GpuEtc2() {
        {
            std::lock_guard lock(mutex_);
            gone_ = true;
        }
        going_.notify_all();
        if (compiler_.joinable()) compiler_.join();
        destroy();
    }

    // Called for every ETC2 image, so that other games do not pay for this: the
    // first call compiles the shader, on a thread of its own. The driver takes
    // the better part of a second once and has it in its cache from then on.
    // Until ready() the CPU transcodes; forever, if the device cannot do this.
    void prepare(std::chrono::seconds delay = {}) {
        std::lock_guard lock(mutex_);
        if (ready() || compiler_.joinable()) return;
        compiler_ = std::thread([this, delay] {
            Workers::background_thread();
            {
                std::unique_lock lock(mutex_);
                if (going_.wait_for(lock, delay, [this] { return gone_; })) return;
            }
            if (create()) ready_.store(true, std::memory_order_release);
            else log(ANDROID_LOG_WARN, "ETC2/EAC mode: CPU (no shader for the GPU)");
        });
    }
    // For who has to know at once: true if the driver has the shader in its
    // cache from an earlier run, which it tells without delay. If not, the
    // shader is compiled as in prepare(), for later runs, and not at once: the
    // driver would build the shaders the app starts with more slowly. The
    // device needs the feature pipelineCreationCacheControl.
    bool prepare_if_cached(std::chrono::seconds delay = std::chrono::seconds(5)) {
        {
            std::lock_guard lock(mutex_);
            if (!ready() && !compiler_.joinable() && create(VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT))
                ready_.store(true, std::memory_order_release);
        }
        prepare(delay);
        return ready();
    }
    bool ready() const { return ready_.load(std::memory_order_acquire); }

    // For a staging buffer that allows storage and being copied to; it has to
    // outlive the batch. Null: out of memory.
    std::shared_ptr<Batch> batch(VkBuffer staging, VkDeviceSize size) const {
        auto batch = std::make_shared<Batch>(*this);
        batch->buffer_ = staging;
        VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
        VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        poolInfo.maxSets = 1; poolInfo.poolSizeCount = 1; poolInfo.pPoolSizes = &poolSize;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        if (createDescriptorPool_(device_, &poolInfo, nullptr, &pool) != VK_SUCCESS) return {};
        batch->sets_ = pool;
        VkDescriptorSetAllocateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        setInfo.descriptorPool = pool; setInfo.descriptorSetCount = 1; setInfo.pSetLayouts = &setLayout_;
        if (allocateSets_(device_, &setInfo, &batch->set_) != VK_SUCCESS) return {};
        const VkDescriptorBufferInfo binding{staging, 0, size};
        VkWriteDescriptorSet writes[2]{};
        for (uint32_t i = 0; i < 2; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; writes[i].dstSet = batch->set_;
            writes[i].dstBinding = i; writes[i].descriptorCount = 1; writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &binding;
        }
        updateSets_(device_, 2, writes, 0, nullptr);
        return batch;
    }

    // Whether the GPU makes the CPU's blocks. Until that is known, and if not,
    // the CPU has to transcode. The first call begins the test, for which it has
    // to come from inside the game's vkQueueSubmit, or before the game knows the
    // device: only there nobody else uses `queue`. Waits for the GPU for `limit`
    // ns at most. The test has `memory`, kTestBytes in a buffer as for batch(),
    // to itself from then on. Without a queue this only tells what is known.
    struct Staging { VkBuffer buffer = VK_NULL_HANDLE; uint8_t* mapped = nullptr; };
    static constexpr VkDeviceSize kTestBytes = 73728;
    template <class Memory>
    bool trusted(VkQueue queue, uint32_t family, uint64_t limit, Memory&& memory) {
        const Verdict known = verdict_.load(std::memory_order_acquire);
        if (known != Verdict::None || !queue) return known == Verdict::Right;
        std::lock_guard lock(testing_);
        if (verdict_ != Verdict::None) return verdict_ == Verdict::Right;
        const bool begins = !test_;
        VkResult result = begins ? begin_test(queue, family, memory()) : VK_SUCCESS;
        if (result == VK_SUCCESS) result = waitForFences_(device_, 1, &test_->done_, VK_TRUE, limit);
        if (result == VK_TIMEOUT) {
            if (begins) log(ANDROID_LOG_INFO, "ETC2/EAC mode: CPU until the GPU has done its test");
            return false;
        }
        const bool right = result == VK_SUCCESS && Etc2TestPicture::right(testOutput_, pixels_);
        if (right) log(ANDROID_LOG_INFO, "ETC2/EAC mode: GPU (CPU fallback)");
        else log(ANDROID_LOG_WARN, result == VK_SUCCESS ? "ETC2/EAC mode: CPU (this GPU makes wrong blocks)" : "ETC2/EAC mode: CPU (the GPU's test failed)");
        verdict_.store(right ? Verdict::Right : Verdict::Wrong, std::memory_order_release);
        return right;
    }
    bool refused() const { return verdict_.load(std::memory_order_acquire) == Verdict::Wrong; }

private:
    void destroy() {
        if (pipeline_) destroyPipeline_(device_, pipeline_, nullptr);
        if (pipelineLayout_) destroyPipelineLayout_(device_, pipelineLayout_, nullptr);
        if (setLayout_) destroySetLayout_(device_, setLayout_, nullptr);
        pipeline_ = VK_NULL_HANDLE;
        pipelineLayout_ = VK_NULL_HANDLE;
        setLayout_ = VK_NULL_HANDLE;
    }
    bool create(VkPipelineCreateFlags flags = 0) {
        auto load = [&](auto& fn, const char* name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(gdpa_(device_, name));
            return fn != nullptr;
        };
        PFN_vkCreateShaderModule createShader = nullptr; PFN_vkDestroyShaderModule destroyShader = nullptr;
        PFN_vkCreateDescriptorSetLayout createSetLayout = nullptr; PFN_vkCreatePipelineLayout createPipelineLayout = nullptr;
        PFN_vkCreateComputePipelines createPipelines = nullptr;
        if (!(load(createShader, "vkCreateShaderModule") && load(destroyShader, "vkDestroyShaderModule") &&
              load(createSetLayout, "vkCreateDescriptorSetLayout") && load(destroySetLayout_, "vkDestroyDescriptorSetLayout") &&
              load(createPipelineLayout, "vkCreatePipelineLayout") && load(destroyPipelineLayout_, "vkDestroyPipelineLayout") &&
              load(createPipelines, "vkCreateComputePipelines") && load(destroyPipeline_, "vkDestroyPipeline") &&
              load(createDescriptorPool_, "vkCreateDescriptorPool") && load(destroyDescriptorPool_, "vkDestroyDescriptorPool") &&
              load(allocateSets_, "vkAllocateDescriptorSets") && load(updateSets_, "vkUpdateDescriptorSets") &&
              load(createCommandPool_, "vkCreateCommandPool") && load(destroyCommandPool_, "vkDestroyCommandPool") &&
              load(resetCommandPool_, "vkResetCommandPool") && load(allocateCommands_, "vkAllocateCommandBuffers") &&
              load(beginCommands_, "vkBeginCommandBuffer") && load(endCommands_, "vkEndCommandBuffer") &&
              load(copyBuffer_, "vkCmdCopyBuffer") && load(barrier_, "vkCmdPipelineBarrier") &&
              load(bindPipeline_, "vkCmdBindPipeline") && load(bindSets_, "vkCmdBindDescriptorSets") &&
              load(pushConstants_, "vkCmdPushConstants") && load(dispatch_, "vkCmdDispatch") &&
              load(createFence_, "vkCreateFence") && load(destroyFence_, "vkDestroyFence") &&
              load(waitForFences_, "vkWaitForFences") && load(queueSubmit_, "vkQueueSubmit")))
            return false;
        const VkDescriptorSetLayoutBinding bindings[2] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                          {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
        VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        setInfo.bindingCount = 2; setInfo.pBindings = bindings;
        if (createSetLayout(device_, &setInfo, nullptr, &setLayout_) != VK_SUCCESS) { setLayout_ = VK_NULL_HANDLE; return false; }
        const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        layoutInfo.setLayoutCount = 1; layoutInfo.pSetLayouts = &setLayout_;
        layoutInfo.pushConstantRangeCount = 1; layoutInfo.pPushConstantRanges = &range;
        if (createPipelineLayout(device_, &layoutInfo, nullptr, &pipelineLayout_) != VK_SUCCESS) { pipelineLayout_ = VK_NULL_HANDLE; return false; }
        VkShaderModuleCreateInfo shaderInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        shaderInfo.codeSize = pixels_ ? sizeof(shaders::kEtc2Pixels) : sizeof(shaders::kEtc2Bc);
        shaderInfo.pCode = pixels_ ? shaders::kEtc2Pixels : shaders::kEtc2Bc;
        VkShaderModule shader = VK_NULL_HANDLE;
        if (createShader(device_, &shaderInfo, nullptr, &shader) != VK_SUCCESS) return false;
        VkComputePipelineCreateInfo pipelineInfo{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        pipelineInfo.flags = flags;
        pipelineInfo.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, shader, "main", nullptr};
        pipelineInfo.layout = pipelineLayout_;
        const VkResult result = createPipelines(device_, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline_);
        destroyShader(device_, shader, nullptr);
        if (result == VK_SUCCESS) return true;
        pipeline_ = VK_NULL_HANDLE;
        destroy();  // it may be tried again
        return false;
    }

    static void log(int priority, const char* what) { __android_log_print(priority, "AXRB.Textures", "%s", what); }

    // The picture takes the way of a game's texture: fetched from a buffer,
    // transcoded, and then read, here by the CPU.
    VkResult begin_test(VkQueue queue, uint32_t family, const Staging& staging) {
        using Picture = Etc2TestPicture;
        constexpr uint32_t output = (Picture::kFormats + 1) * Picture::kBytes;  // behind the picture and a copy for each format
        const VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (staging.buffer) test_ = batch(staging.buffer, kTestBytes);
        if (!test_ || !test_->use(family) || createFence_(device_, &info, nullptr, &test_->done_) != VK_SUCCESS) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
        std::memcpy(staging.mapped, Picture::make().data(), Picture::kBytes);
        std::memset(staging.mapped + output, 0xA5, size_t(kTestBytes) - output);
        testOutput_ = staging.mapped + output;
        for (uint32_t codec = 1, to = output; codec <= Picture::kFormats; ++codec) {
            const uint32_t from = codec * Picture::kBytes, bytes = block_bytes(Codec(codec)), row = Picture::kRow * bytes / 4;
            test_->add(staging.buffer, {0, from, Picture::kBytes}, {from / 4, to / 4, row, Picture::kRows * row, Picture::kAcross, Picture::kDown, codec},
                       Picture::kSlices);
            to += Picture::made_bytes(Codec(codec), pixels_);
        }
        const VkCommandBuffer commands = test_->finish();
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1; submit.pCommandBuffers = &commands;
        return commands ? queueSubmit_(queue, 1, &submit, test_->done_) : VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }

    VkDevice device_;
    PFN_vkGetDeviceProcAddr gdpa_;
    PFN_vkSetDeviceLoaderData loader_;
    const bool pixels_;
    std::mutex mutex_;  // of compiler_ and gone_
    std::condition_variable going_;
    std::thread compiler_;
    bool gone_ = false;
    std::atomic<bool> ready_{false};
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    PFN_vkDestroyDescriptorSetLayout destroySetLayout_ = nullptr;
    PFN_vkDestroyPipelineLayout destroyPipelineLayout_ = nullptr;
    PFN_vkDestroyPipeline destroyPipeline_ = nullptr;
    PFN_vkCreateDescriptorPool createDescriptorPool_ = nullptr;
    PFN_vkDestroyDescriptorPool destroyDescriptorPool_ = nullptr;
    PFN_vkAllocateDescriptorSets allocateSets_ = nullptr;
    PFN_vkUpdateDescriptorSets updateSets_ = nullptr;
    PFN_vkCreateCommandPool createCommandPool_ = nullptr;
    PFN_vkDestroyCommandPool destroyCommandPool_ = nullptr;
    PFN_vkResetCommandPool resetCommandPool_ = nullptr;
    PFN_vkAllocateCommandBuffers allocateCommands_ = nullptr;
    PFN_vkBeginCommandBuffer beginCommands_ = nullptr;
    PFN_vkEndCommandBuffer endCommands_ = nullptr;
    PFN_vkCmdCopyBuffer copyBuffer_ = nullptr;
    PFN_vkCmdPipelineBarrier barrier_ = nullptr;
    PFN_vkCmdBindPipeline bindPipeline_ = nullptr;
    PFN_vkCmdBindDescriptorSets bindSets_ = nullptr;
    PFN_vkCmdPushConstants pushConstants_ = nullptr;
    PFN_vkCmdDispatch dispatch_ = nullptr;
    PFN_vkCreateFence createFence_ = nullptr;
    PFN_vkDestroyFence destroyFence_ = nullptr;
    PFN_vkWaitForFences waitForFences_ = nullptr;
    PFN_vkQueueSubmit queueSubmit_ = nullptr;

    enum class Verdict { None, Right, Wrong };
    std::atomic<Verdict> verdict_{Verdict::None};
    std::mutex testing_;  // of the test
    const uint8_t* testOutput_ = nullptr;
    std::shared_ptr<Batch> test_;  // the last member: its end uses the functions above
};

} // namespace axrb::texture
