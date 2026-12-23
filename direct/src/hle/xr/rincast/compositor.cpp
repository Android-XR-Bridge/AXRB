#include "compositor.h"

#include "clock.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

namespace axrb::hle::rincast {

namespace {

#include "../generated/layer_shaders.inc"

constexpr VkImageLayout kAttachment = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

struct Format {
    VkFormat vk;
    // The RcaxPixelFormat with the same texels. Only formats whose meaning is
    // the same too: OpenXR takes _UNORM for linear values, the server takes
    // 8 bits for sRGB-encoded ones.
    uint32_t bits;
    bool depth;
};
// In the order of preference, those that need no conversion first.
constexpr Format kFormats[] = {
    {VK_FORMAT_B8G8R8A8_SRGB, RCAX_FORMAT_BGRA8_UNORM, false},
    {VK_FORMAT_R8G8B8A8_SRGB, RCAX_FORMAT_RGBA8_UNORM, false},
    {VK_FORMAT_R16G16B16A16_SFLOAT, RCAX_FORMAT_RGBA16_FLOAT, false},
    {VK_FORMAT_A2B10G10R10_UNORM_PACK32, 0, false},
    {VK_FORMAT_B10G11R11_UFLOAT_PACK32, 0, false},
    {VK_FORMAT_R8G8B8A8_UNORM, 0, false},
    {VK_FORMAT_B8G8R8A8_UNORM, 0, false},
    {VK_FORMAT_D32_SFLOAT, 0, true},
    {VK_FORMAT_X8_D24_UNORM_PACK32, 0, true},
    {VK_FORMAT_D24_UNORM_S8_UINT, 0, true},
    {VK_FORMAT_D32_SFLOAT_S8_UINT, 0, true},
    {VK_FORMAT_D16_UNORM, 0, true},
};
const Format* format_of(int64_t vk) {
    for (const Format& f : kFormats)
        if (f.vk == vk) return &f;
    return nullptr;
}

// Apple GPUs have no D24. Quest apps still ask for GL_DEPTH24_STENCIL8 and
// GL_DEPTH_COMPONENT24; those images are made as D32.
VkFormat device_format(VkPhysicalDevice physical, PFN_vkGetPhysicalDeviceFormatProperties get, int64_t vk) {
    VkFormatProperties can{};
    get(physical, static_cast<VkFormat>(vk), &can);
    const VkFormatFeatureFlags depth = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if ((can.optimalTilingFeatures & depth) == depth) return static_cast<VkFormat>(vk);
    if (vk == VK_FORMAT_D24_UNORM_S8_UINT) return VK_FORMAT_D32_SFLOAT_S8_UINT;
    if (vk == VK_FORMAT_X8_D24_UNORM_PACK32) return VK_FORMAT_D32_SFLOAT;
    return static_cast<VkFormat>(vk);
}
// What a shared image of the server's format is on this device: a view that
// encodes sRGB where the server wants encoded values.
VkFormat vk_format_of(uint32_t bits) {
    for (const Format& f : kFormats)
        if (bits && f.bits == bits) return f.vk;
    return VK_FORMAT_UNDEFINED;
}

VkImageAspectFlags aspect_of(int64_t format) {
    switch (format) {
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_X8_D24_UNORM_PACK32:
    case VK_FORMAT_D16_UNORM: return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT: return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default: return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

VkImageCreateInfo image_info(VkFormat format, uint32_t width, uint32_t height, VkImageUsageFlags usage) {
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {width, height, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.usage = usage;
    return info;
}

// How many images: enough for one with the application, one with the GPU and
// one with the server. No more than a Mach port's queue has room for, where
// they are sent to one: the server may start to receive after the last.
uint32_t image_count(const RcaxConfig& config, const SurfaceExport& surfaces) {
    const uint32_t most = surfaces.transfers() & RCAX_TRANSFER_MACH_PORT ? 5 : RCAX_MAX_SWAPCHAIN_IMAGES;
    return std::clamp(config.image_count, 3u, most);
}

float from_half(uint16_t h) {
    const int exponent = h >> 10 & 31;
    const float mantissa = static_cast<float>(h & 1023);
    const float v = exponent == 0 ? std::ldexp(mantissa, -24) : exponent == 31 ? 65504.0f : std::ldexp(mantissa + 1024, exponent - 25);
    return h & 0x8000 ? -v : v;
}
int encoded(float linear) {
    const float v = std::clamp(linear, 0.0f, 1.0f);
    return static_cast<int>(std::lround(255 * (v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f)));
}

const Chain& chain_of(const ChainView* view) { return *static_cast<const Chain*>(view); }

}  // namespace

// --- swapchains ------------------------------------------------------------------------

Chain::~Chain() {
    if (id) client.remove_swapchain(id);
    for (const Image& image : images) {
        if (image.view) vk.DestroyImageView(vk.device, image.view, nullptr);
        if (image.shared.image) vk.DestroyImage(vk.device, image.shared.image, nullptr);
        if (image.shared.memory) vk.FreeMemory(vk.device, image.shared.memory, nullptr);
    }
}

Compositor::Ring::~Ring() {
    if (id) client.remove_swapchain(id);
    for (const Image& image : images) {
        if (image.framebuffer) vk.DestroyFramebuffer(vk.device, image.framebuffer, nullptr);
        if (image.view) vk.DestroyImageView(vk.device, image.view, nullptr);
        if (image.shared.image) vk.DestroyImage(vk.device, image.shared.image, nullptr);
        if (image.shared.memory) vk.FreeMemory(vk.device, image.shared.memory, nullptr);
    }
}

XrResult Compositor::create_chain(const XrSwapchainCreateInfo& info, const RcaxConfig& config, std::shared_ptr<Chain>* out) {
    const Format* format = format_of(info.format);
    if (!format || std::find(formats_.begin(), formats_.end(), info.format) == formats_.end()) return XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED;
    if (info.sampleCount > 1 || info.createFlags & XR_SWAPCHAIN_CREATE_PROTECTED_CONTENT_BIT) return XR_ERROR_FEATURE_UNSUPPORTED;
    if (!info.width || !info.height || !info.arraySize || !info.mipCount || !info.sampleCount || (info.faceCount != 1 && info.faceCount != 6) ||
        info.width > max_size() || info.height > max_size() || info.arraySize * info.faceCount > vk_.properties.limits.maxImageArrayLayers ||
        info.mipCount > 32 || std::max(info.width, info.height) >> (info.mipCount - 1) == 0)
        return XR_ERROR_VALIDATION_FAILURE;

    VkImageCreateInfo image = image_info(device_format(vk_.physical, vk_.GetPhysicalDeviceFormatProperties, format->vk), info.width, info.height,
                                         VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    image.mipLevels = info.mipCount;
    image.arrayLayers = info.arraySize * info.faceCount;
    if (info.faceCount == 6) image.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    if (info.usageFlags & XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT) image.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    if (info.usageFlags & XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT) image.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (info.usageFlags & XR_SWAPCHAIN_USAGE_INPUT_ATTACHMENT_BIT_KHR) image.usage |= VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT;
    // Always one of the attachments: images are handed out in its layout.
    image.usage |= format->depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (info.usageFlags & XR_SWAPCHAIN_USAGE_UNORDERED_ACCESS_BIT) {
        VkFormatProperties can{};
        vk_.GetPhysicalDeviceFormatProperties(vk_.physical, image.format, &can);
        if (!(can.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) {
            // Through a view of another format, if at all.
            if (!(image.flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)) return XR_ERROR_FEATURE_UNSUPPORTED;
            image.flags |= VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
        }
        image.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    }

    auto chain = std::make_shared<Chain>(vk_, client_);
    chain->width = info.width;
    chain->height = info.height;
    chain->layers = info.arraySize;
    chain->faces = info.faceCount;
    chain->color = !format->depth;
    chain->bits = format->bits;
    chain->format = info.format;
    chain->is_static = (info.createFlags & XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT) != 0;
    // Images the server can have as they are: one eye, or both side by side.
    const uint32_t most_wide = config.max_eye_width ? config.max_eye_width * 2 : UINT32_MAX, most_high = config.max_eye_height ? config.max_eye_height : UINT32_MAX;
    const bool shared = format->bits && config.formats & 1u << format->bits && !chain->is_static && image.arrayLayers == 1 && info.mipCount == 1 &&
                        info.width * 2 >= config.eye_width && info.height * 2 >= config.eye_height && info.width <= most_wide && info.height <= most_high;
    chain->images.resize(chain->is_static ? 1 : image_count(config, surfaces_));
    bool made = shared;
    for (Chain::Image& i : chain->images)
        if (made && !surfaces_.create(vk_, image, format->bits, &i.shared)) made = false;
    if (shared && !made) {
        for (Chain::Image& i : chain->images) {
            if (i.shared.image) vk_.DestroyImage(vk_.device, i.shared.image, nullptr);
            if (i.shared.memory) vk_.FreeMemory(vk_.device, i.shared.memory, nullptr);
            i.shared = {};
        }
        log_(Level::Warn, "a swapchain without shared images: its frames are copied");
    }
    if (!made)
        for (Chain::Image& i : chain->images)
            if (!vk_.create_image(image, &i.shared.image, &i.shared.memory)) return XR_ERROR_OUT_OF_MEMORY;
    if (made) {
        Surfaces surfaces{format->bits, info.width, info.height, {}};
        for (const Chain::Image& i : chain->images) surfaces.images.push_back({i.shared.id, i.shared.surface});
        chain->id = client_.add_swapchain(std::move(surfaces));
    }
    *out = std::move(chain);
    return XR_SUCCESS;
}

XrResult Compositor::acquire(Chain& chain, uint32_t* index) {
    std::unique_lock<std::mutex> held(lock_);
    if (chain.acquired.size() >= chain.images.size() || (chain.is_static && (chain.releases || !chain.acquired.empty()))) return XR_ERROR_CALL_ORDER_INVALID;
    if (std::any_of(chain.images.begin(), chain.images.end(), [](const Chain::Image& i) { return !i.ready; })) {
        // Applications get images as attachments (XR_KHR_vulkan_enable). Now,
        // because xrCreateSwapchain may not use the queue.
        Work* work = begin(held);
        if (!work) return XR_ERROR_RUNTIME_FAILURE;
        const VkImageAspectFlags aspect = aspect_of(chain.format);
        for (const Chain::Image& i : chain.images)
            if (!i.ready)
                barrier(work->commands, i.shared.image, aspect, VK_IMAGE_LAYOUT_UNDEFINED, chain.color ? kAttachment : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        if (!submit(work, true)) return XR_ERROR_RUNTIME_FAILURE;
        for (Chain::Image& i : chain.images) i.ready = true;
    }
    // Not the last one released, which later frames may show again, and not one
    // the server has, as long as there are others; of those the oldest.
    int best = -1;
    int best_rank = 0;
    for (uint32_t i = 0; i < chain.images.size(); ++i) {
        if (std::find(chain.acquired.begin(), chain.acquired.end(), i) != chain.acquired.end()) continue;
        const int rank = (static_cast<int>(i) == chain.current ? 2 : 0) + (chain.id && client_.taken({chain.id, i}) ? 1 : 0);
        if (best < 0 || rank < best_rank || (rank == best_rank && chain.images[i].released < chain.images[best].released)) best = static_cast<int>(i), best_rank = rank;
    }
    chain.acquired.push_back(static_cast<uint32_t>(best));
    *index = static_cast<uint32_t>(best);
    return XR_SUCCESS;
}

XrResult Compositor::wait(Chain& chain, XrDuration timeout) {
    Client::ImageName name;
    {
        std::lock_guard<std::mutex> held(lock_);
        if (chain.acquired.empty() || chain.waited) return XR_ERROR_CALL_ORDER_INVALID;
        name = {chain.id, chain.acquired.front()};
        chain.waited = !chain.id || !client_.taken(name);
        if (chain.waited) return XR_SUCCESS;
    }
    const auto a_while = std::chrono::nanoseconds(std::chrono::seconds(2));
    std::chrono::nanoseconds left(std::max<XrDuration>(timeout, 0));
    while (!client_.wait_free(name, std::min(left, a_while))) {
        if (timeout != XR_INFINITE_DURATION) left -= std::min(left, a_while);
        if (left.count() <= 0) return XR_TIMEOUT_EXPIRED;
        once("the server keeps an image for seconds: the application waits for it");
    }
    std::lock_guard<std::mutex> held(lock_);
    chain.waited = true;
    return XR_SUCCESS;
}

XrResult Compositor::release(Chain& chain) {
    std::lock_guard<std::mutex> held(lock_);
    if (chain.acquired.empty() || !chain.waited) return XR_ERROR_CALL_ORDER_INVALID;
    chain.current = static_cast<int>(chain.acquired.front());
    chain.images[chain.current].released = ++chain.releases;
    chain.acquired.pop_front();
    chain.waited = false;
    chain.drawable = true;
    return XR_SUCCESS;
}

void Compositor::retire(std::shared_ptr<Chain> chain) {
    std::lock_guard<std::mutex> held(lock_);
    retired_.push_back(std::move(chain));
}

void Compositor::look_at(Chain& chain) {
    std::lock_guard<std::mutex> held(lock_);
    chain.shared = ChainView::Shared::No;
    if (!chain.id || chain.current < 0) return;
    // An image that is shown again while the server still has it is copied.
    if (client_.taken({chain.id, static_cast<uint32_t>(chain.current)})) return;
    const Registration state = client_.registration(chain.id);
    chain.shared = state == Registration::Registered ? ChainView::Shared::Yes : state == Registration::Waiting ? ChainView::Shared::Waiting : ChainView::Shared::No;
}

// --- frames ----------------------------------------------------------------------------

std::shared_ptr<Compositor::Ring> Compositor::ring_for(uint32_t format, uint32_t width, uint32_t height, const RcaxConfig& config) {
    if (ring_ && ring_->format == format && ring_->width >= width && ring_->height >= height) return ring_;
    auto ring = std::make_shared<Ring>(vk_, client_);
    ring->format = format;
    ring->vk_format = vk_format_of(format);
    ring->width = width;
    ring->height = height;
    if (ring_ && ring_->format == format) {  // sizes that go up and down settle at the largest
        ring->width = std::max(width, ring_->width);
        ring->height = std::max(height, ring_->height);
    }
    const Pipeline* pipeline = pipeline_for(ring->vk_format);
    if (!pipeline) return nullptr;
    const VkImageCreateInfo info = image_info(ring->vk_format, ring->width, ring->height,
                                              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    Surfaces surfaces{format, ring->width, ring->height, {}};
    ring->images.resize(image_count(config, surfaces_));
    for (Ring::Image& i : ring->images) {
        if (!surfaces_.create(vk_, info, format, &i.shared)) return nullptr;
        VkImageViewCreateInfo view{};
        view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view.image = i.shared.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = ring->vk_format;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vk_.CreateImageView(vk_.device, &view, nullptr, &i.view) != VK_SUCCESS) return nullptr;
        VkFramebufferCreateInfo f{};
        f.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        f.renderPass = pipeline->pass;
        f.attachmentCount = 1;
        f.pAttachments = &i.view;
        f.width = ring->width;
        f.height = ring->height;
        f.layers = 1;
        if (vk_.CreateFramebuffer(vk_.device, &f, nullptr, &i.framebuffer) != VK_SUCCESS) return nullptr;
        surfaces.images.push_back({i.shared.id, i.shared.surface});
    }
    ring->id = client_.add_swapchain(std::move(surfaces));
    log_(Level::Info, "composing pictures of " + std::to_string(ring->width) + "x" + std::to_string(ring->height) + ", format " + std::to_string(format));
    ring_ = ring;  // frames that are under way hold the old one
    return ring;
}

void Compositor::present(const Plan& plan, const RcaxFrameSubmit& frame, const RcaxConfig& config, std::vector<std::shared_ptr<Chain>> chains) {
    if (plan.kind == Plan::Kind::Nothing) return;
    RcaxFrameSubmit out = frame;
    std::vector<Client::ImageName> names;
    VkImage images[2];
    uint32_t format = 0;
    std::shared_ptr<Ring> ring;
    uint32_t slot = 0;

    std::unique_lock<std::mutex> held(lock_);
    // Before anything is looked at: begin() would let go of the lock to wait.
    changed_.wait_for(held, std::chrono::seconds(2), [&] { return !free_.empty(); });
    const auto put_eye = [&](int eye, Client::ImageName name, const XrRect2Di& rect) {
        out.eye[eye] = {name.swapchain,
                        name.index,
                        rect.offset.x,
                        rect.offset.y,
                        static_cast<uint32_t>(rect.extent.width),
                        static_cast<uint32_t>(rect.extent.height),
                        to_rcax(plan.eyes[eye].pose),
                        to_rcax(plan.eyes[eye].fov)};
        if (std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
    };
    std::shared_ptr<void> mirrored;  // the left eye's
    if (plan.kind == Plan::Kind::Direct) {
        for (int eye = 0; eye < 2; ++eye) {
            const Chain& chain = chain_of(plan.eyes[eye].chain);
            put_eye(eye, {chain.id, static_cast<uint32_t>(chain.current)}, plan.eyes[eye].rect);
            images[eye] = chain.images[chain.current].shared.image;
            if (eye == 0) mirrored = chain.images[chain.current].shared.surface;
            format = chain.bits;
        }
    } else {
        format = plan.copy ? plan.eyes[0].chain->bits : config.preferred_format;
        ring = ring_for(format, plan.width * 2, plan.height, config);
        if (!ring) return once("no pictures to compose frames in");
        const Registration state = client_.registration(ring->id);
        if (state == Registration::Refused) return once("the server refused the composed pictures: nothing is shown");
        if (state != Registration::Registered) return;  // a moment later
        const uint32_t n = static_cast<uint32_t>(ring->images.size());
        uint32_t tried = 0;
        for (slot = ring->next; tried < n && client_.taken({ring->id, slot}); ++tried) slot = (slot + 1) % n;
        if (tried == n) return;  // the server has them all: this frame is one too many
        ring->next = (slot + 1) % n;
        for (int eye = 0; eye < 2; ++eye) {
            put_eye(eye, {ring->id, slot}, {{static_cast<int32_t>(plan.width) * eye, 0}, {static_cast<int32_t>(plan.width), static_cast<int32_t>(plan.height)}});
            images[eye] = ring->images[slot].shared.image;
            mirrored = ring->images[slot].shared.surface;
        }
    }

    // The server has them from here on, as far as others are concerned.
    for (const Client::ImageName& name : names) client_.take(name);
    const auto give_up = [&] {
        for (const Client::ImageName& name : names) client_.give_back(name);
    };
    Work* work = begin(held);
    if (!work) return give_up();
    if (ring && plan.copy) {
        copy(*work, ring->images[slot], plan);
    } else if (ring) {
        const Pipeline* pipeline = pipeline_for(ring->vk_format);
        if (!pipeline || !draw(*work, *pipeline, ring->images[slot], *ring, plan)) once("a layer of the frame could not be drawn");
    }
    work->probe_format = 0;
    if (!points_.empty()) {
        work->frame = out;  // whose rectangles it looks at
        probe(*work, images, format);
    }
    work->has_frame = true;
    work->frame = out;
    work->mirror = {};
    if (mirror_ && mirrored) {
        const XrRect2Di rect = plan.eyes[0].rect;
        if (ring) work->mirror = {std::move(mirrored), format, 0, 0, plan.width, plan.height};
        else work->mirror = {std::move(mirrored), format, rect.offset.x, rect.offset.y, static_cast<uint32_t>(rect.extent.width), static_cast<uint32_t>(rect.extent.height)};
    }
    work->taken = names;
    for (auto& chain : chains) work->holds.push_back(std::move(chain));
    if (ring) work->holds.push_back(ring);
    // Without commands of its own the fence is that of the application's work,
    // which is in the queue by now.
    if (!submit(work, ring || work->probe_format)) give_up();
}

bool Compositor::draw(Work& work, const Pipeline& pipeline, const Ring::Image& target, const Ring& ring, const Plan& plan) {
    // Each image that is drawn from once: a view, a descriptor and its layout.
    std::map<const ChainView*, VkDescriptorSet> sets;
    bool all = true;
    for (const Plan::Draw& d : plan.draws) {
        if (sets.count(d.chain)) continue;
        VkDescriptorSet set = VK_NULL_HANDLE;
        Chain& chain = const_cast<Chain&>(chain_of(d.chain));
        Chain::Image& image = chain.images[chain.current];
        if (!image.view) {
            VkImageViewCreateInfo info{};
            info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            info.image = image.shared.image;
            info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
            info.format = static_cast<VkFormat>(chain.format);
            info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
            if (vk_.CreateImageView(vk_.device, &info, nullptr, &image.view) != VK_SUCCESS) image.view = VK_NULL_HANDLE;
        }
        const VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, work.descriptors, 1, &set_layout_};
        if (image.view && sets.size() < kMaxImages && vk_.AllocateDescriptorSets(vk_.device, &info, &set) == VK_SUCCESS) {
            const VkDescriptorImageInfo from{VK_NULL_HANDLE, image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet write{};
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstSet = set;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &from;
            vk_.UpdateDescriptorSets(vk_.device, 1, &write, 0, nullptr);
            barrier(work.commands, image.shared.image, VK_IMAGE_ASPECT_COLOR_BIT, kAttachment, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        } else {
            set = VK_NULL_HANDLE;
            all = false;
        }
        sets[d.chain] = set;
    }
    VkClearValue clear{};
    clear.color.float32[3] = 1;
    VkRenderPassBeginInfo pass{};
    pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    pass.renderPass = pipeline.pass;
    pass.framebuffer = target.framebuffer;
    pass.renderArea.extent = {ring.width, ring.height};
    pass.clearValueCount = 1;
    pass.pClearValues = &clear;
    vk_.CmdBeginRenderPass(work.commands, &pass, VK_SUBPASS_CONTENTS_INLINE);
    vk_.CmdBindPipeline(work.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline.pipeline);
    for (uint32_t eye = 0; eye < 2; ++eye) {
        const VkViewport viewport{static_cast<float>(plan.width * eye), 0, static_cast<float>(plan.width), static_cast<float>(plan.height), 0, 1};
        const VkRect2D scissor{{static_cast<int32_t>(plan.width * eye), 0}, {plan.width, plan.height}};
        vk_.CmdSetViewport(work.commands, 0, 1, &viewport);
        vk_.CmdSetScissor(work.commands, 0, 1, &scissor);
        for (const Plan::Draw& d : plan.draws) {
            const VkDescriptorSet set = sets[d.chain];
            if (d.eye != eye || !set) continue;
            vk_.CmdBindDescriptorSets(work.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
            vk_.CmdPushConstants(work.commands, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof d.shader, &d.shader);
            vk_.CmdDraw(work.commands, 3, 1, 0, 0);
        }
    }
    vk_.CmdEndRenderPass(work.commands);
    for (const auto& [view, set] : sets) {
        const Chain& chain = chain_of(view);
        if (set) barrier(work.commands, chain.images[chain.current].shared.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kAttachment);
    }
    return all;
}

void Compositor::copy(Work& work, const Ring::Image& target, const Plan& plan) {
    VkImage from[2];
    for (int eye = 0; eye < 2; ++eye) {
        const Chain& chain = chain_of(plan.eyes[eye].chain);
        from[eye] = chain.images[chain.current].shared.image;
        if (eye == 0 || from[1] != from[0]) barrier(work.commands, from[eye], VK_IMAGE_ASPECT_COLOR_BIT, kAttachment, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    }
    barrier(work.commands, target.shared.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    for (int eye = 0; eye < 2; ++eye) {
        const Plan::Eye& e = plan.eyes[eye];
        VkImageCopy c{};
        c.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, e.layer, 1};
        c.srcOffset = {e.rect.offset.x, e.rect.offset.y, 0};
        c.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        c.dstOffset = {static_cast<int32_t>(plan.width) * eye, 0, 0};
        c.extent = {plan.width, plan.height, 1};
        vk_.CmdCopyImage(work.commands, from[eye], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target.shared.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    }
    for (int eye = 0; eye < 2; ++eye)
        if (eye == 0 || from[1] != from[0]) barrier(work.commands, from[eye], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kAttachment);
    barrier(work.commands, target.shared.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kAttachment);
}

// Memory dependencies on everything before and after: the application's work
// with the image is in the same queue.
void Compositor::barrier(VkCommandBuffer commands, VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to) const {
    VkImageMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    vk_.CmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}

// --- the GPU's work ----------------------------------------------------------------------

Compositor::Work* Compositor::begin(std::unique_lock<std::mutex>& held) {
    if (!changed_.wait_for(held, std::chrono::seconds(2), [&] { return !free_.empty(); })) {
        once("the GPU is behind by seconds");
        return nullptr;
    }
    Work* work = free_.back();
    if (!work->commands) {
        const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxImages};
        const VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, kMaxImages, 1, &size};
        const VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        if ((!work->fence && vk_.CreateFence(vk_.device, &fence, nullptr, &work->fence) != VK_SUCCESS) ||
            (!work->descriptors && vk_.CreateDescriptorPool(vk_.device, &pool, nullptr, &work->descriptors) != VK_SUCCESS) ||
            vk_.AllocateCommandBuffers(vk_.device, &info, &work->commands) != VK_SUCCESS) {
            work->commands = VK_NULL_HANDLE;
            once("the Vulkan device is out of memory");
            return nullptr;
        }
    }
    vk_.ResetDescriptorPool(vk_.device, work->descriptors, 0);
    const VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    if (vk_.BeginCommandBuffer(work->commands, &info) != VK_SUCCESS) return nullptr;
    free_.pop_back();
    work->has_frame = false;
    work->probe_format = 0;
    return work;
}

bool Compositor::submit(Work* work, bool commands) {
    VkSubmitInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    info.commandBufferCount = 1;
    info.pCommandBuffers = &work->commands;
    VkResult r = vk_.EndCommandBuffer(work->commands);
    if (r == VK_SUCCESS) r = vk_.ResetFences(vk_.device, 1, &work->fence);
    if (r == VK_SUCCESS) r = vk_.QueueSubmit(vk_.queue, commands ? 1 : 0, commands ? &info : nullptr, work->fence);
    if (r == VK_SUCCESS) {
        pending_.push_back(work);
        for (std::shared_ptr<Chain>& chain : retired_) work->holds.push_back(std::move(chain));
        retired_.clear();
    } else {
        once("Vulkan work failed (" + std::to_string(r) + ")");
        work->holds.clear();
        work->taken.clear();
        free_.push_back(work);
    }
    changed_.notify_all();
    return r == VK_SUCCESS;
}

void Compositor::wait_for_gpu() {
    std::unique_lock<std::mutex> held(lock_);
    for (;;) {
        changed_.wait(held, [&] { return stop_ || !pending_.empty(); });
        if (pending_.empty()) return;
        Work* work = pending_.front();
        held.unlock();
        VkResult r;
        while ((r = vk_.WaitForFences(vk_.device, 1, &work->fence, VK_TRUE, 2'000'000'000)) == VK_TIMEOUT) once("a frame takes the GPU seconds");
        if (work->has_frame && r == VK_SUCCESS) {
            work->frame.submit_time_ns = now_ns();
            client_.submit(work->frame);
            if (work->mirror.surface) mirror_(work->mirror);
            if (work->probe_format) read_probe(*work);
        } else if (work->has_frame) {
            once("the Vulkan device is lost (" + std::to_string(r) + ")");
            for (const Client::ImageName& name : work->taken) client_.give_back(name);
        }
        work->mirror = {};
        work->holds.clear();  // may free a swapchain
        work->taken.clear();
        held.lock();
        pending_.pop_front();
        free_.push_back(work);
        changed_.notify_all();
    }
}

bool Compositor::wait_behind(size_t frames, std::chrono::nanoseconds timeout) {
    std::unique_lock<std::mutex> held(lock_);
    return changed_.wait_for(held, timeout, [&] {
        return static_cast<size_t>(std::count_if(pending_.begin(), pending_.end(), [](const Work* w) { return w->has_frame; })) <= frames;
    });
}

void Compositor::once(const std::string& text) {
    {
        std::lock_guard<std::mutex> held(said_lock_);
        if (!said_.insert(text).second) return;
    }
    log_(Level::Warn, text);
}

// --- probe: the colours the server is given, for tests --------------------------------------

void Compositor::probe(Work& work, const VkImage (&images)[2], uint32_t format) {
    constexpr VkDeviceSize kTexel = 8;  // of the largest format
    if (!work.buffer) {
        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = kTexel * 2 * points_.size();
        info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (vk_.CreateBuffer(vk_.device, &info, nullptr, &work.buffer) != VK_SUCCESS) return;
        VkMemoryRequirements need;
        vk_.GetBufferMemoryRequirements(vk_.device, work.buffer, &need);
        work.memory = vk_.allocate(need, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        void* at = nullptr;
        if (work.memory && vk_.BindBufferMemory(vk_.device, work.buffer, work.memory, 0) == VK_SUCCESS &&
            vk_.MapMemory(vk_.device, work.memory, 0, VK_WHOLE_SIZE, 0, &at) == VK_SUCCESS)
            work.texels = static_cast<const uint8_t*>(at);
    }
    if (!work.texels) return;
    for (int eye = 0; eye < 2; ++eye) {
        const RcaxFrameEye& e = work.frame.eye[eye];
        std::vector<VkBufferImageCopy> copies;
        for (size_t i = 0; i < points_.size(); ++i) {
            const auto along = [](float at, uint32_t size) { return static_cast<int32_t>(std::min(static_cast<uint32_t>(at * static_cast<float>(size)), size - 1)); };
            VkBufferImageCopy c{};
            c.bufferOffset = kTexel * (static_cast<size_t>(eye) * points_.size() + i);
            c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            c.imageOffset = {e.x + along(points_[i].first, e.width), e.y + along(points_[i].second, e.height), 0};
            c.imageExtent = {1, 1, 1};
            copies.push_back(c);
        }
        barrier(work.commands, images[eye], VK_IMAGE_ASPECT_COLOR_BIT, kAttachment, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        vk_.CmdCopyImageToBuffer(work.commands, images[eye], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, work.buffer, static_cast<uint32_t>(copies.size()), copies.data());
        barrier(work.commands, images[eye], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kAttachment);
    }
    const VkMemoryBarrier read{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vk_.CmdPipelineBarrier(work.commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &read, 0, nullptr, 0, nullptr);
    work.probe_format = format;
}

void Compositor::read_probe(const Work& work) {
    std::string text;
    char part[64];
    for (size_t i = 0; i < 2 * points_.size(); ++i) {
        const uint8_t* at = work.texels + 8 * i;
        int rgb[3];
        if (work.probe_format == RCAX_FORMAT_RGBA16_FLOAT) {
            uint16_t h[3];
            std::memcpy(h, at, sizeof h);
            for (int c = 0; c < 3; ++c) rgb[c] = encoded(from_half(h[c]));
        } else {
            const bool bgr = work.probe_format == RCAX_FORMAT_BGRA8_UNORM;
            for (int c = 0; c < 3; ++c) rgb[c] = at[bgr ? 2 - c : c];
        }
        if (i % points_.size() == 0) text += i ? " right" : "left";
        std::snprintf(part, sizeof part, " %02x%02x%02x", rgb[0], rgb[1], rgb[2]);
        text += part;
    }
    const RcaxFrameEye& e = work.frame.eye[0];
    std::snprintf(part, sizeof part, "probe %ux%u format %u: ", e.width, e.height, work.probe_format);
    text = part + text;
    if (text == last_probe_) return;
    last_probe_ = text;
    log_(Level::Info, text);
}

// --- set-up ------------------------------------------------------------------------------

std::unique_ptr<Compositor> Compositor::make(PFN_vkGetInstanceProcAddr gipa, const Vulkan& binding, uint32_t queue_index, Client& client, SurfaceExport& surfaces, Log log) {
    std::unique_ptr<Compositor> c(new Compositor(client, surfaces, std::move(log)));
    c->vk_.instance = binding.instance;
    c->vk_.physical = binding.physical;
    c->vk_.device = binding.device;
    c->vk_.family = binding.family;
    if (!c->start(gipa, queue_index)) return nullptr;
    return c;
}

bool Compositor::start(PFN_vkGetInstanceProcAddr gipa, uint32_t queue_index) {
    if (!vk_.load(gipa, queue_index)) {
        vk_.device = VK_NULL_HANDLE;
        log_(Level::Error, "the application's Vulkan device lacks functions this runtime needs");
        return false;
    }
    const VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                       VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT | VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, vk_.family};
    if (vk_.CreateCommandPool(vk_.device, &pool, nullptr, &pool_) != VK_SUCCESS) {
        log_(Level::Error, "no command pool for the application's queue family");
        return false;
    }
    for (const Format& f : kFormats) {
        VkFormatProperties can{};
        vk_.GetPhysicalDeviceFormatProperties(vk_.physical, f.vk, &can);
        const VkFormatFeatureFlags need = f.depth ? VkFormatFeatureFlags{VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT}
                                                  : VkFormatFeatureFlags{VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT};
        if ((can.optimalTilingFeatures & need) == need) {
            formats_.push_back(f.vk);
        } else if (f.vk == VK_FORMAT_D24_UNORM_S8_UINT || f.vk == VK_FORMAT_X8_D24_UNORM_PACK32) {
            const VkFormat fallback = device_format(vk_.physical, vk_.GetPhysicalDeviceFormatProperties, f.vk);
            VkFormatProperties alt{};
            vk_.GetPhysicalDeviceFormatProperties(vk_.physical, fallback, &alt);
            if (fallback != static_cast<VkFormat>(f.vk) && (alt.optimalTilingFeatures & need) == need) formats_.push_back(f.vk);
        }
    }
    for (Work& w : works_) free_.push_back(&w);
    // AXRB_RINCAST_PROBE=<x,y x,y ...>: with 0..1 of each eye's picture, 0,0 at
    // its top left. Slow.
    if (const char* at = std::getenv("AXRB_RINCAST_PROBE")) {
        float x, y;
        int n = 0;
        while (std::sscanf(at, "%f,%f%n", &x, &y, &n) == 2) {
            points_.emplace_back(std::clamp(x, 0.0f, 1.0f), std::clamp(y, 0.0f, 1.0f));
            at += n;
        }
    }
    waiter_ = std::thread([this] { wait_for_gpu(); });
    return true;
}

Compositor::~Compositor() {
    if (waiter_.joinable()) {
        {
            std::lock_guard<std::mutex> held(lock_);
            stop_ = true;
        }
        changed_.notify_all();
        waiter_.join();
    }
    if (!vk_.device) return;
    retired_.clear();
    ring_.reset();
    for (auto& [format, p] : pipelines_) {
        if (p.pipeline) vk_.DestroyPipeline(vk_.device, p.pipeline, nullptr);
        if (p.pass) vk_.DestroyRenderPass(vk_.device, p.pass, nullptr);
    }
    for (Work& w : works_) {
        if (w.fence) vk_.DestroyFence(vk_.device, w.fence, nullptr);
        if (w.descriptors) vk_.DestroyDescriptorPool(vk_.device, w.descriptors, nullptr);
        if (w.buffer) vk_.DestroyBuffer(vk_.device, w.buffer, nullptr);
        if (w.memory) vk_.FreeMemory(vk_.device, w.memory, nullptr);  // unmaps it
    }
    if (layout_) vk_.DestroyPipelineLayout(vk_.device, layout_, nullptr);
    if (set_layout_) vk_.DestroyDescriptorSetLayout(vk_.device, set_layout_, nullptr);
    if (sampler_) vk_.DestroySampler(vk_.device, sampler_, nullptr);
    if (vertex_) vk_.DestroyShaderModule(vk_.device, vertex_, nullptr);
    if (fragment_) vk_.DestroyShaderModule(vk_.device, fragment_, nullptr);
    if (pool_) vk_.DestroyCommandPool(vk_.device, pool_, nullptr);
}

bool Compositor::shared_objects() {
    if (layout_) return true;
    const auto module = [&](const uint32_t* code, size_t size, VkShaderModule* out) {
        const VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, size, code};
        return *out || vk_.CreateShaderModule(vk_.device, &info, nullptr, out) == VK_SUCCESS;
    };
    VkSamplerCreateInfo sampler{};
    sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.maxLod = VK_LOD_CLAMP_NONE;
    if (!module(kLayerVert, sizeof kLayerVert, &vertex_) || !module(kLayerFrag, sizeof kLayerFrag, &fragment_) ||
        (!sampler_ && vk_.CreateSampler(vk_.device, &sampler, nullptr, &sampler_) != VK_SUCCESS))
        return false;
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, &sampler_};
    const VkDescriptorSetLayoutCreateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &binding};
    if (!set_layout_ && vk_.CreateDescriptorSetLayout(vk_.device, &set, nullptr, &set_layout_) != VK_SUCCESS) return false;
    const VkPushConstantRange constants{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(xrlayers::ShaderLayer)};
    const VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &set_layout_, 1, &constants};
    return vk_.CreatePipelineLayout(vk_.device, &layout, nullptr, &layout_) == VK_SUCCESS;
}

// Draws layers over each other, with the premultiplied colours of layer.frag.
const Compositor::Pipeline* Compositor::pipeline_for(VkFormat format) {
    auto it = std::find_if(pipelines_.begin(), pipelines_.end(), [&](const auto& p) { return p.first == format; });
    if (it == pipelines_.end()) it = pipelines_.insert(pipelines_.end(), {format, Pipeline{}});
    Pipeline& p = it->second;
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
    attachment.finalLayout = kAttachment;
    const VkAttachmentReference reference{0, kAttachment};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    VkRenderPassCreateInfo pass{};
    pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    pass.attachmentCount = 1;
    pass.pAttachments = &attachment;
    pass.subpassCount = 1;
    pass.pSubpasses = &subpass;
    if (!p.pass && vk_.CreateRenderPass(vk_.device, &pass, nullptr, &p.pass) != VK_SUCCESS) return nullptr;

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex_;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment_;
    stages[0].pName = stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo input{};
    input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{};
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo samples{};
    samples.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend{};
    blend.blendEnable = VK_TRUE;
    blend.srcColorBlendFactor = blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstColorBlendFactor = blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.colorWriteMask = 0xf;
    VkPipelineColorBlendStateCreateInfo blending{};
    blending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blending.attachmentCount = 1;
    blending.pAttachments = &blend;
    const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamics{};
    dynamics.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamics.dynamicStateCount = 2;
    dynamics.pDynamicStates = dynamic;
    VkGraphicsPipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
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
    return vk_.CreateGraphicsPipelines(vk_.device, VK_NULL_HANDLE, 1, &info, nullptr, &p.pipeline) == VK_SUCCESS ? &p : nullptr;
}

}  // namespace axrb::hle::rincast
