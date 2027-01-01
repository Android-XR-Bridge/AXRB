// The layer compositor's graphics on the app's Vulkan device (graphics.h).

#define VK_NO_PROTOTYPES 1
#include "graphics_vulkan.h"

#include "../../log.h"
#include "../../vk_host.h"

#include <algorithm>
#include <map>
#include <mutex>

namespace axrb::hle::xrlayers {

namespace {

#include "generated/layer_shaders.inc"

#define AXRB_VK_DEVICE_FUNCTIONS(X)                                                                                                       \
    X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) X(CreateImage) X(DestroyImage)                    \
    X(GetImageMemoryRequirements) X(BindImageMemory) X(AllocateMemory) X(FreeMemory) X(MapMemory) X(CreateImageView) X(DestroyImageView)  \
    X(CreateCommandPool) X(DestroyCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) X(CreateFence)         \
    X(DestroyFence) X(ResetFences) X(WaitForFences) X(GetFenceStatus) X(QueueSubmit) X(CmdPipelineBarrier) X(CmdCopyBufferToImage) X(CmdBlitImage) X(CmdCopyImage) \
    X(CreateRenderPass) X(DestroyRenderPass) X(CreateFramebuffer) X(DestroyFramebuffer) X(CreateShaderModule) X(DestroyShaderModule)      \
    X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) X(CreatePipelineLayout) X(DestroyPipelineLayout)                           \
    X(CreateGraphicsPipelines) X(DestroyPipeline) X(CreateSampler) X(DestroySampler) X(CreateDescriptorPool) X(DestroyDescriptorPool)     \
    X(ResetDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(CmdBeginRenderPass) X(CmdEndRenderPass)                    \
    X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdPushConstants) X(CmdSetViewport) X(CmdSetScissor) X(CmdDraw)

struct Functions {
#define X(name) PFN_vk##name name = nullptr;
    AXRB_VK_DEVICE_FUNCTIONS(X)
#undef X
};

template <class T>
uint64_t bits(T handle) {
    return reinterpret_cast<uint64_t>(handle);
}
VkImage image_of(const Image& image) { return reinterpret_cast<VkImage>(image.handle); }

class VulkanGraphics final : public VulkanDevice {
public:
    static std::unique_ptr<VulkanDevice> make(const XrGraphicsBindingVulkanKHR& binding, std::recursive_mutex* queue_lock) {
        std::unique_ptr<VulkanGraphics> g(new VulkanGraphics());
        g->queue_lock_ = queue_lock;
        return g->start(binding) ? std::move(g) : nullptr;
    }

    ~VulkanGraphics() override {
        if (!device_) return;
        wait();
        for (auto& [key, view] : views_) vk_.DestroyImageView(device_, view, nullptr);
        for (auto& [key, target] : targets_) {
            vk_.DestroyFramebuffer(device_, target.framebuffer, nullptr);
            vk_.DestroyImageView(device_, target.view, nullptr);
        }
        for (auto& [format, p] : pipelines_) {
            vk_.DestroyPipeline(device_, p.pipeline, nullptr);
            vk_.DestroyRenderPass(device_, p.pass, nullptr);
        }
        for (auto& [handle, memory] : owned_) {
            vk_.DestroyImage(device_, reinterpret_cast<VkImage>(handle), nullptr);
            vk_.FreeMemory(device_, memory, nullptr);
        }
        for (Work& w : works_) {
            vk_.DestroyFence(device_, w.fence, nullptr);
            vk_.DestroyDescriptorPool(device_, w.descriptors, nullptr);
        }
        vk_.DestroyPipelineLayout(device_, layout_, nullptr);
        vk_.DestroyDescriptorSetLayout(device_, set_layout_, nullptr);
        vk_.DestroySampler(device_, sampler_, nullptr);
        vk_.DestroyShaderModule(device_, vertex_, nullptr);
        vk_.DestroyShaderModule(device_, fragment_, nullptr);
        vk_.DestroyCommandPool(device_, pool_, nullptr);
    }

    std::unique_ptr<Staging> staging(uint32_t width, uint32_t height) override {
        auto s = std::make_unique<Buffer>(*this);
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = VkDeviceSize{width} * height * 4;
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if (vk_.CreateBuffer(device_, &info, nullptr, &s->buffer) != VK_SUCCESS) return nullptr;
        VkMemoryRequirements need;
        vk_.GetBufferMemoryRequirements(device_, s->buffer, &need);
        s->memory = allocate(need, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
        void* at = nullptr;
        if (!s->memory || vk_.BindBufferMemory(device_, s->buffer, s->memory, 0) != VK_SUCCESS ||
            vk_.MapMemory(device_, s->memory, 0, VK_WHOLE_SIZE, 0, &at) != VK_SUCCESS)
            return nullptr;
        s->data = static_cast<uint8_t*>(at);
        s->stride = size_t{width} * 4;
        s->width = width;
        s->height = height;
        return s;
    }

    int64_t picture_format(const std::vector<int64_t>& offered, bool* bgra) const override {
        for (const VkFormat f : {VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM})
            if (std::find(offered.begin(), offered.end(), f) != offered.end()) {
                *bgra = f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_B8G8R8A8_UNORM;
                return f;
            }
        return 0;
    }

    XrResult swapchain_images(PFN_xrEnumerateSwapchainImages enumerate, XrSwapchain swapchain, std::vector<uint64_t>* out) override {
        uint32_t n = 0;
        XrResult r = enumerate(swapchain, 0, &n, nullptr);
        if (XR_FAILED(r)) return r;
        std::vector<XrSwapchainImageVulkanKHR> images(n, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR});
        r = enumerate(swapchain, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data()));
        if (XR_FAILED(r)) return r;
        out->clear();
        for (const auto& image : images) out->push_back(bits(image.image));
        return XR_SUCCESS;
    }

    Image create_image(uint32_t width, uint32_t height, int64_t format) override {
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = static_cast<VkFormat>(format);
        info.extent = {width, height, 1};
        info.mipLevels = info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        const VkImage image = create(info);
        return image ? Image{bits(image), format, width, height} : Image{};
    }

    VkImage create_shared(const VkImageCreateInfo& info) override {
        const VkImage image = create(info);
        Work* work = image ? begin() : nullptr;
        if (!work) return image;
        barrier(work->commands, {bits(image)}, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        submit(*work);
        return image;
    }
    void destroy_shared(VkImage image) override { destroy_image({bits(image)}); }

    bool copy(const std::vector<Single>& from, const Image& to, bool flip, const Order* order) override {
        Work* work = begin();
        if (!work) return false;
        barrier(work->commands, to, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        for (uint32_t layer = 0; layer < from.size() && layer < to.layers; ++layer) {
            const Image source{bits(from[layer].image)};
            barrier(work->commands, source, from[layer].layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            std::vector<VkImageBlit> levels;
            for (uint32_t mip = 0; mip < to.mips; ++mip) {
                const auto width = static_cast<int32_t>(std::max(to.width >> mip, 1u)), height = static_cast<int32_t>(std::max(to.height >> mip, 1u));
                VkImageBlit b{};
                b.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, from[layer].layer, 1};
                b.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, layer, 1};
                b.srcOffsets[1] = {width, height, 1};
                b.dstOffsets[0] = {0, flip ? height : 0, 0};
                b.dstOffsets[1] = {width, flip ? 0 : height, 1};
                levels.push_back(b);
            }
            vk_.CmdBlitImage(work->commands, from[layer].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image_of(to), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             static_cast<uint32_t>(levels.size()), levels.data(), VK_FILTER_NEAREST);
            barrier(work->commands, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, from[layer].after);
        }
        barrier(work->commands, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        return submit(*work, order);
    }

    bool copy_bits(const Image& from, VkImageLayout from_layout, const Image& to, VkImageLayout to_layout) override {
        Work* work = begin();
        if (!work) return false;
        barrier(work->commands, from, from_layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        barrier(work->commands, to, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageCopy c{};
        c.srcSubresource = c.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, to.layers};
        c.extent = {to.width, to.height, 1};
        vk_.CmdCopyImage(work->commands, image_of(from), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image_of(to), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        barrier(work->commands, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, from_layout);
        barrier(work->commands, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, to_layout);
        return submit(*work);
    }
    VkImage create_plain(const VkImageCreateInfo& info) override { return create(info); }
    bool transition(const Image& image, VkImageLayout from, VkImageLayout to) override {
        Work* work = begin();
        if (!work) return false;
        barrier(work->commands, image, from, to);
        return submit(*work);
    }

    void destroy_image(const Image& image) override {
        const auto it = owned_.find(image.handle);
        if (it == owned_.end()) return;
        forget({image.handle});
        vk_.DestroyImage(device_, image_of(image), nullptr);
        vk_.FreeMemory(device_, it->second, nullptr);
        owned_.erase(it);
    }

    bool upload(Staging& from, const Image& to) override {
        Work* work = begin();
        if (!work) return false;
        barrier(work->commands, to, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {std::min(from.width, to.width), std::min(from.height, to.height), 1};
        copy.bufferRowLength = from.width;
        vk_.CmdCopyBufferToImage(work->commands, static_cast<Buffer&>(from).buffer, image_of(to), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        barrier(work->commands, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        if (!submit(*work)) return false;
        from.used = work->serial;
        return true;
    }

    bool draw(const Image& to, uint32_t array_layer, const std::vector<Draw>& layers, const XrColor4f& color) override {
        const Pipeline* pipeline = pipeline_for(static_cast<VkFormat>(to.format));
        const Target* target = pipeline ? target_for(to, array_layer, pipeline->pass) : nullptr;
        if (!target) return false;
        Work* work = begin();
        if (!work) return false;
        std::vector<std::pair<const Draw*, VkDescriptorSet>> draws;
        std::map<uint64_t, VkDescriptorSet> sets;
        for (const Draw& draw : layers) {
            VkDescriptorSet& set = sets[draw.image.handle];
            if (!set) {
                const VkImageView view = view_of(draw.image);
                if (!view || sets.size() > kMaxImages) {
                    sets.erase(draw.image.handle);
                    continue;
                }
                VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, work->descriptors, 1, &set_layout_};
                if (vk_.AllocateDescriptorSets(device_, &info, &set) != VK_SUCCESS) {
                    sets.erase(draw.image.handle);
                    continue;
                }
                const VkDescriptorImageInfo image{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                write.dstSet = set;
                write.descriptorCount = 1;
                write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                write.pImageInfo = &image;
                vk_.UpdateDescriptorSets(device_, 1, &write, 0, nullptr);
                barrier(work->commands, draw.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
            draws.emplace_back(&draw, set);
        }
        VkClearValue clear{};
        clear.color = {{color.r, color.g, color.b, color.a}};
        VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        pass.renderPass = pipeline->pass;
        pass.framebuffer = target->framebuffer;
        pass.renderArea.extent = {to.width, to.height};
        pass.clearValueCount = 1;
        pass.pClearValues = &clear;
        vk_.CmdBeginRenderPass(work->commands, &pass, VK_SUBPASS_CONTENTS_INLINE);
        vk_.CmdBindPipeline(work->commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->pipeline);
        const VkViewport viewport{0, 0, static_cast<float>(to.width), static_cast<float>(to.height), 0, 1};
        vk_.CmdSetViewport(work->commands, 0, 1, &viewport);
        vk_.CmdSetScissor(work->commands, 0, 1, &pass.renderArea);
        for (const auto& [draw, set] : draws) {
            vk_.CmdBindDescriptorSets(work->commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
            vk_.CmdPushConstants(work->commands, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof draw->layer, &draw->layer);
            vk_.CmdDraw(work->commands, 3, 1, 0, 0);
        }
        vk_.CmdEndRenderPass(work->commands);
        for (const auto& [handle, set] : sets) {
            const auto it = std::find_if(layers.begin(), layers.end(), [&, h = handle](const Draw& d) { return d.image.handle == h; });
            barrier(work->commands, it->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        }
        return submit(*work);
    }

    bool done(uint64_t work) override {
        for (Work& w : works_)
            if (w.serial == work) return !w.pending || vk_.GetFenceStatus(device_, w.fence) == VK_SUCCESS;
        return true;  // its commands were recorded again since
    }

    void forget(const std::vector<uint64_t>& images) override {
        wait();
        for (const uint64_t image : images) {
            if (const auto it = views_.find(image); it != views_.end()) {
                vk_.DestroyImageView(device_, it->second, nullptr);
                views_.erase(it);
            }
            for (auto it = targets_.lower_bound({image, 0}); it != targets_.end() && it->first.first == image;) {
                vk_.DestroyFramebuffer(device_, it->second.framebuffer, nullptr);
                vk_.DestroyImageView(device_, it->second.view, nullptr);
                it = targets_.erase(it);
            }
        }
    }

private:
    static constexpr uint32_t kMaxImages = 32;  // different ones drawn at once

    struct Buffer final : Staging {
        explicit Buffer(VulkanGraphics& g) : graphics(g) {}
        ~Buffer() override {
            graphics.vk_.DestroyBuffer(graphics.device_, buffer, nullptr);
            graphics.vk_.FreeMemory(graphics.device_, memory, nullptr);  // unmaps it
        }
        VulkanGraphics& graphics;
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
    };
    // A command buffer and what its commands need until they are done.
    struct Work {
        VkCommandBuffer commands = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkDescriptorPool descriptors = VK_NULL_HANDLE;
        uint64_t serial = 0;
        bool pending = false;
    };
    struct Pipeline {
        VkRenderPass pass = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
    };
    struct Target {
        VkImageView view = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
    };

    bool start(const XrGraphicsBindingVulkanKHR& binding) {
        const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vulkan_host_get_instance_proc_addr());
        if (!gipa || !binding.device) return false;
        const auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(binding.instance, "vkGetDeviceProcAddr"));
        const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gipa(binding.instance, "vkGetPhysicalDeviceMemoryProperties"));
        const auto get_queue = gdpa ? reinterpret_cast<PFN_vkGetDeviceQueue>(gdpa(binding.device, "vkGetDeviceQueue")) : nullptr;
        if (!properties || !get_queue) return false;
        properties(binding.physicalDevice, &memory_);
#define X(name)                                                                                 \
    vk_.name = reinterpret_cast<PFN_vk##name>(gdpa(binding.device, "vk" #name));                 \
    if (!vk_.name) return false;
        AXRB_VK_DEVICE_FUNCTIONS(X)
#undef X
        device_ = binding.device;
        get_queue(device_, binding.queueFamilyIndex, binding.queueIndex, &queue_);
        VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT | VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pool.queueFamilyIndex = binding.queueFamilyIndex;
        return vk_.CreateCommandPool(device_, &pool, nullptr, &pool_) == VK_SUCCESS;
    }

    VkImage create(const VkImageCreateInfo& info) {
        VkImage image = VK_NULL_HANDLE;
        if (vk_.CreateImage(device_, &info, nullptr, &image) != VK_SUCCESS) return VK_NULL_HANDLE;
        VkMemoryRequirements need;
        vk_.GetImageMemoryRequirements(device_, image, &need);
        const VkDeviceMemory memory = allocate(need, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (!memory || vk_.BindImageMemory(device_, image, memory, 0) != VK_SUCCESS) {
            vk_.DestroyImage(device_, image, nullptr);
            if (memory) vk_.FreeMemory(device_, memory, nullptr);
            return VK_NULL_HANDLE;
        }
        owned_[bits(image)] = memory;
        return image;
    }

    VkDeviceMemory allocate(const VkMemoryRequirements& need, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred) {
        for (const VkMemoryPropertyFlags flags : {required | preferred, required})
            for (uint32_t i = 0; i < memory_.memoryTypeCount; ++i) {
                if (!(need.memoryTypeBits & 1u << i) || (memory_.memoryTypes[i].propertyFlags & flags) != flags) continue;
                const VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, need.size, i};
                VkDeviceMemory memory = VK_NULL_HANDLE;
                if (vk_.AllocateMemory(device_, &info, nullptr, &memory) == VK_SUCCESS) return memory;
            }
        return VK_NULL_HANDLE;
    }

    void wait() {
        for (Work& w : works_)
            if (w.pending) {
                vk_.WaitForFences(device_, 1, &w.fence, VK_TRUE, UINT64_MAX);
                w.pending = false;
            }
    }

    // The next command buffer, recording; waits for the GPU when it is behind by all of them.
    Work* begin() {
        Work& w = works_[next_];
        next_ = (next_ + 1) % std::size(works_);
        if (!w.commands) {
            const VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
            const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxImages};
            const VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, kMaxImages, 1, &size};
            if ((!w.fence && vk_.CreateFence(device_, &fence, nullptr, &w.fence) != VK_SUCCESS) ||
                (!w.descriptors && vk_.CreateDescriptorPool(device_, &pool, nullptr, &w.descriptors) != VK_SUCCESS) ||
                vk_.AllocateCommandBuffers(device_, &info, &w.commands) != VK_SUCCESS)
                return nullptr;
        }
        if (w.pending) {
            if (vk_.WaitForFences(device_, 1, &w.fence, VK_TRUE, 1000000000) != VK_SUCCESS) return nullptr;
            w.pending = false;
        }
        w.serial = ++serial_;
        vk_.ResetDescriptorPool(device_, w.descriptors, 0);
        const VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        return vk_.BeginCommandBuffer(w.commands, &info) == VK_SUCCESS ? &w : nullptr;
    }
    bool submit(Work& w, const Order* order = nullptr) {
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = 1;
        info.pCommandBuffers = &w.commands;
        VkTimelineSemaphoreSubmitInfo values{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        const VkPipelineStageFlags all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        if (order) {
            info.pNext = &values;
            info.waitSemaphoreCount = values.waitSemaphoreValueCount = order->after ? 1 : 0;
            info.pWaitSemaphores = info.pSignalSemaphores = &order->timeline;
            info.pWaitDstStageMask = &all;
            values.pWaitSemaphoreValues = &order->after;
            info.signalSemaphoreCount = values.signalSemaphoreValueCount = 1;
            values.pSignalSemaphoreValues = &order->done;
        }
        VkResult r = vk_.EndCommandBuffer(w.commands);
        if (r == VK_SUCCESS) r = vk_.ResetFences(device_, 1, &w.fence);
        if (r == VK_SUCCESS) {
            std::unique_lock<std::recursive_mutex> held;
            if (queue_lock_) held = std::unique_lock<std::recursive_mutex>(*queue_lock_);
            r = vk_.QueueSubmit(queue_, 1, &info, w.fence);
        }
        w.pending = r == VK_SUCCESS;
        if (r != VK_SUCCESS && !failed_) LOGW("xr", "layers: Vulkan work failed (%d)", r);
        failed_ |= r != VK_SUCCESS;
        return r == VK_SUCCESS;
    }

    // Memory dependencies on everything before and after: the app's work with
    // the image is in the same queue.
    void barrier(VkCommandBuffer commands, const Image& image, VkImageLayout from, VkImageLayout to) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image_of(image);
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
        vk_.CmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    }

    VkImageView view_of(const Image& image) {
        VkImageView& view = views_[image.handle];
        if (view) return view;
        VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        info.image = image_of(image);
        info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        info.format = static_cast<VkFormat>(image.format);
        info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, image.mips, 0, image.layers};
        if (vk_.CreateImageView(device_, &info, nullptr, &view) != VK_SUCCESS) view = VK_NULL_HANDLE;
        return view;
    }

    const Target* target_for(const Image& image, uint32_t layer, VkRenderPass pass) {
        Target& t = targets_[{image.handle, layer}];
        if (t.framebuffer) return &t;
        VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        info.image = image_of(image);
        info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        info.format = static_cast<VkFormat>(image.format);
        info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, layer, 1};
        if (!t.view && vk_.CreateImageView(device_, &info, nullptr, &t.view) != VK_SUCCESS) return nullptr;
        VkFramebufferCreateInfo f{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        f.renderPass = pass;
        f.attachmentCount = 1;
        f.pAttachments = &t.view;
        f.width = image.width;
        f.height = image.height;
        f.layers = 1;
        return vk_.CreateFramebuffer(device_, &f, nullptr, &t.framebuffer) == VK_SUCCESS ? &t : nullptr;
    }

    bool shared_objects() {
        if (layout_) return true;
        const auto module = [&](const uint32_t* code, size_t size, VkShaderModule* out) {
            const VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, size, code};
            return *out || vk_.CreateShaderModule(device_, &info, nullptr, out) == VK_SUCCESS;
        };
        VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
        sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sampler.maxLod = VK_LOD_CLAMP_NONE;
        if (!module(kLayerVert, sizeof kLayerVert, &vertex_) || !module(kLayerFrag, sizeof kLayerFrag, &fragment_) ||
            (!sampler_ && vk_.CreateSampler(device_, &sampler, nullptr, &sampler_) != VK_SUCCESS))
            return false;
        const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, &sampler_};
        const VkDescriptorSetLayoutCreateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &binding};
        if (!set_layout_ && vk_.CreateDescriptorSetLayout(device_, &set, nullptr, &set_layout_) != VK_SUCCESS) return false;
        const VkPushConstantRange constants{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ShaderLayer)};
        const VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &set_layout_, 1, &constants};
        return vk_.CreatePipelineLayout(device_, &layout, nullptr, &layout_) == VK_SUCCESS;
    }

    const Pipeline* pipeline_for(VkFormat format) {
        Pipeline& p = pipelines_[format];
        if (p.pipeline) return &p;
        if (!shared_objects()) return nullptr;
        VkAttachmentDescription attachment{};
        attachment.format = format;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        attachment.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        const VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &reference;
        const VkRenderPassCreateInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, nullptr, 0, 1, &attachment, 1, &subpass};
        if (!p.pass && vk_.CreateRenderPass(device_, &pass, nullptr, &p.pass) != VK_SUCCESS) return nullptr;

        const VkPipelineShaderStageCreateInfo stages[] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vertex_, "main"},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fragment_, "main"}};
        const VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        const VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount = viewport.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.lineWidth = 1;
        VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState blend{};
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstColorBlendFactor = blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.colorWriteMask = 0xf;
        VkPipelineColorBlendStateCreateInfo blending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blending.attachmentCount = 1;
        blending.pAttachments = &blend;
        const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamics{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, nullptr, 0, 2, dynamic};
        VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &input;
        info.pInputAssemblyState = &assembly;
        info.pViewportState = &viewport;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &samples;
        info.pColorBlendState = &blending;
        info.pDynamicState = &dynamics;
        info.layout = layout_;
        info.renderPass = p.pass;
        return vk_.CreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr, &p.pipeline) == VK_SUCCESS ? &p : nullptr;
    }

    Functions vk_;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    std::recursive_mutex* queue_lock_ = nullptr;
    VkPhysicalDeviceMemoryProperties memory_{};
    VkCommandPool pool_ = VK_NULL_HANDLE;
    Work works_[8];
    size_t next_ = 0;
    uint64_t serial_ = 0;
    bool failed_ = false;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkShaderModule vertex_ = VK_NULL_HANDLE, fragment_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    std::map<VkFormat, Pipeline> pipelines_;
    std::map<uint64_t, VkImageView> views_;                    // per image, all of its layers
    std::map<std::pair<uint64_t, uint32_t>, Target> targets_;  // per image and layer
    std::map<uint64_t, VkDeviceMemory> owned_;
};

}  // namespace

std::unique_ptr<VulkanDevice> vulkan_device(const XrGraphicsBindingVulkanKHR& binding, std::recursive_mutex* queue_lock) {
    return VulkanGraphics::make(binding, queue_lock);
}

}  // namespace axrb::hle::xrlayers
