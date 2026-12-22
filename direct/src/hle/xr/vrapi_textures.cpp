#include "vrapi_textures.h"

#include "../libgles.h"
#include "xr_api.h"

#include "../../log.h"

#include <algorithm>
#include <cstring>

namespace axrb::hle::vrapi {

namespace {
constexpr uint32_t k2d = 0x0DE1, k2dArray = 0x8C1A, kCube = 0x8513;
constexpr int64_t kRgba8 = 0x8058, kSrgb8 = 0x8C43, kRgba16f = 0x881A, kRgb10a2 = 0x8059, kR11g11b10f = 0x8C3A;

#define GL(name, result, ...) static const auto name = reinterpret_cast<result(__stdcall*)(__VA_ARGS__)>(gles_function(#name))
}  // namespace

bool Textures::offers(int64_t format) const { return std::find(offered_.begin(), offered_.end(), format) != offered_.end(); }

bool Textures::create_target(const Chain& chain, Chain::Target& target, const void* next) {
    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO, next};
    info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
    info.format = target.format;
    info.sampleCount = info.mipCount = 1;
    info.width = chain.width;
    info.height = chain.height;
    info.faceCount = chain.type == kTextureCube ? 6 : 1;
    info.arraySize = chain.type == kTextureCube ? 1 : chain.layers;
    const XrResult r = XR_APP(xrCreateSwapchain)(session_, &info, &target.handle);
    if (XR_FAILED(r)) LOGW("vrapi", "no OpenXR swapchain of %ux%u, format 0x%llx: %d", chain.width, chain.height, static_cast<unsigned long long>(target.format), r);
    return XR_SUCCEEDED(r);
}

void Textures::drop_targets(Chain& chain) {
    for (Chain::Target& t : chain.targets)
        if (t.handle) XR_APP(xrDestroySwapchain)(t.handle);
    chain.targets.clear();
}

bool Textures::show(Chain& chain, int32_t index, bool first_row_up, uint64_t frame, ShownImage* out) {
    if (chain.surface) {  // pictures come with their upper row first
        *out = {chain.surface, false, !first_row_up};
        return true;
    }
    if (!chain.length() || chain.depth) return false;
    index = std::clamp(index, 0, static_cast<int32_t>(chain.length()) - 1);
    Chain::Target* target = nullptr;
    for (Chain::Target& t : chain.targets) {
        if (t.first_row_up != first_row_up) continue;
        if (t.frame == frame && t.index != index) continue;  // shows another one already
        target = &t;
        if (t.frame == frame) break;
    }
    if (!target) {
        Chain::Target t;
        t.first_row_up = first_row_up;
        if (!open(chain, t)) {
            if (t.handle) XR_APP(xrDestroySwapchain)(t.handle);
            return false;
        }
        target = &chain.targets.emplace_back(std::move(t));
    }
    if (target->frame != frame) {
        uint32_t image = 0;
        XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, 1000000000};
        if (XR_FAILED(XR_APP(xrAcquireSwapchainImage)(target->handle, nullptr, &image))) return false;
        const XrResult waited = XR_APP(xrWaitSwapchainImage)(target->handle, &wait);
        const bool ok = waited == XR_SUCCESS && copy(chain, index, *target, image);
        if (XR_FAILED(XR_APP(xrReleaseSwapchainImage)(target->handle, nullptr)) || !ok) return false;
        target->frame = frame;
        target->index = index;
    }
    *out = {target->handle, !chain.images.empty() && !first_row_up, false};
    return true;
}

namespace {

// --- OpenGL ES --------------------------------------------------------------------------

class GlesTextures final : public Textures {
public:
    static std::unique_ptr<Textures> make_for(const xrlayers::GlesBinding& app, xrlayers::GlesBinding* own) {
        GL(eglQueryContext, uint32_t, uint64_t, uint64_t, int, int*);
        GL(eglChooseConfig, uint32_t, uint64_t, const int*, uint64_t*, int, int*);
        GL(eglCreateContext, uint64_t, uint64_t, uint64_t, uint64_t, const int*);
        if (!eglCreateContext || !app.display || !app.context) return nullptr;
        int config_id = 0, version = 3, count = 0;
        eglQueryContext(app.display, app.context, 0x3028, &config_id);
        eglQueryContext(app.display, app.context, 0x3098, &version);
        const int wanted[] = {0x3028, config_id, 0x3038};
        uint64_t config = 0;
        eglChooseConfig(app.display, wanted, &config, 1, &count);
        uint64_t context = 0;
        for (const int v : {3, version}) {
            const int attributes[] = {0x3098, v, 0x3038};
            if (!context) context = eglCreateContext(app.display, count ? config : 0, app.context, attributes);
        }
        if (!context) return nullptr;
        *own = {XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, app.display, config, context};
        std::unique_ptr<GlesTextures> t(new GlesTextures());
        t->display_ = app.display;
        t->context_ = context;
        return t;
    }
    ~GlesTextures() override {
        GL(eglDestroyContext, uint32_t, uint64_t, uint64_t);
        eglDestroyContext(display_, context_);
    }

    int64_t format_of(int32_t format) const override {
        switch (format) {
        // (The small ones have no counterpart in OpenXR: more bits for them.)
        case kFormat565: case kFormat5551: case kFormat4444: case kFormat8888: return kRgba8;
        case kFormatSrgb: return kSrgb8;
        case kFormat16F: return kRgba16f;
        case kFormatDepth16: return 0x81A5;
        case kFormatDepth24: return 0x81A6;
        case kFormatDepth24Stencil8: return 0x88F0;
        default: return 0;
        }
    }
    std::vector<int64_t> formats() const override { return {kSrgb8, kRgba8, kRgba16f, kRgb10a2, kR11g11b10f}; }

    // In the app's context, which is current here.
    bool make(Chain& chain, uint32_t count) override {
        GL(glGenTextures, void, int, uint32_t*);
        GL(glBindTexture, void, uint32_t, uint32_t);
        GL(glGetIntegerv, void, uint32_t, int*);
        GL(glTexParameteri, void, uint32_t, uint32_t, int);
        GL(glTexStorage2D, void, uint32_t, int, uint32_t, int, int);
        GL(glTexStorage3D, void, uint32_t, int, uint32_t, int, int, int);
        GL(glGetError, uint32_t, void);
        const auto known = formats();
        chain.depth = chain.format == 0x81A5 || chain.format == 0x81A6 || chain.format == 0x88F0 || chain.format == 0x8CAC || chain.format == 0x8CAD;
        if (!chain.depth && std::find(known.begin(), known.end(), chain.format) == known.end()) return false;
        const uint32_t target = target_of(chain);
        int bound = 0;
        glGetIntegerv(target == k2d ? 0x8069 : target == k2dArray ? 0x8C1D : 0x8514, &bound);
        for (int i = 0; i < 16 && glGetError(); ++i) {}
        chain.names.resize(count);
        glGenTextures(static_cast<int>(count), chain.names.data());
        chain.owned = chain.names;
        const auto levels = static_cast<int>(chain.levels), width = static_cast<int>(chain.width), height = static_cast<int>(chain.height);
        for (const uint32_t name : chain.names) {
            glBindTexture(target, name);
            if (target == k2dArray) glTexStorage3D(target, levels, static_cast<uint32_t>(chain.format), width, height, static_cast<int>(chain.layers));
            else glTexStorage2D(target, levels, static_cast<uint32_t>(chain.format), width, height);
            glTexParameteri(target, 0x2801, levels > 1 ? 0x2703 : 0x2601);
            glTexParameteri(target, 0x2800, 0x2601);
            glTexParameteri(target, 0x2802, 0x812F);
            glTexParameteri(target, 0x2803, 0x812F);
        }
        glBindTexture(target, static_cast<uint32_t>(bound));
        const uint32_t error = glGetError();
        if (!error) return true;
        LOGW("vrapi", "no textures of %ux%u, format 0x%llx: GL 0x%x", chain.width, chain.height, static_cast<unsigned long long>(chain.format), error);
        drop(chain);
        return false;
    }
    void drop(Chain& chain) override {
        GL(glDeleteTextures, void, int, const uint32_t*);
        GL(eglGetCurrentContext, uint64_t, void);
        if (!chain.owned.empty()) {
            const bool mine = !eglGetCurrentContext() && begin(0);
            glDeleteTextures(static_cast<int>(chain.owned.size()), chain.owned.data());
            if (mine) end();
        }
        chain.owned.clear();
        chain.names.clear();
    }
    bool fill(Chain& chain, const std::vector<uint32_t>& pixels) override {
        GL(glBindTexture, void, uint32_t, uint32_t);
        GL(glTexSubImage2D, void, uint32_t, int, int, int, int, int, uint32_t, uint32_t, const void*);
        glBindTexture(k2d, chain.names.at(0));
        glTexSubImage2D(k2d, 0, 0, 0, static_cast<int>(chain.width), static_cast<int>(chain.height), 0x1908, 0x1401, pixels.data());
        glBindTexture(k2d, 0);
        return true;
    }

    bool begin(uint64_t fence) override {
        GL(eglGetCurrentContext, uint64_t, void);
        GL(eglGetCurrentDisplay, uint64_t, void);
        GL(eglGetCurrentSurface, uint64_t, int);
        GL(eglMakeCurrent, uint32_t, uint64_t, uint64_t, uint64_t, uint64_t);
        GL(eglWaitSyncKHR, int, uint64_t, uint64_t, int);
        GL(eglGetError, int, void);
        GL(glFlush, void, void);
        app_context_ = eglGetCurrentContext();
        app_display_ = eglGetCurrentDisplay();
        app_draw_ = eglGetCurrentSurface(0x3059);
        app_read_ = eglGetCurrentSurface(0x305A);
        // What is flushed comes before what follows: contexts of ANGLE share a queue.
        if (app_context_) glFlush();
        if (!(eglMakeCurrent(display_, 0, 0, context_) & 1)) {
            LOGW("vrapi", "no OpenGL ES context for the frame: EGL 0x%x", eglGetError());
            return false;
        }
        if (fence && eglWaitSyncKHR && !eglWaitSyncKHR(display_, fence, 0)) eglGetError();
        return true;
    }
    void end() override {
        GL(eglMakeCurrent, uint32_t, uint64_t, uint64_t, uint64_t, uint64_t);
        if (app_context_) eglMakeCurrent(app_display_, app_draw_, app_read_, app_context_);
        else eglMakeCurrent(display_, 0, 0, 0);
    }

protected:
    static uint32_t target_of(const Chain& c) { return c.type == kTextureCube ? kCube : c.type == kTextureArray ? k2dArray : k2d; }

    bool open(Chain& chain, Chain::Target& target) override {
        // 8-bit textures hold colours as displays take them, whether or not
        // their format says so: a layer's image has to say it.
        target.format = chain.format == kRgba8 ? kSrgb8 : chain.format;
        if (!offers(target.format)) target.format = offers(kSrgb8) ? kSrgb8 : kRgba8;
        XrBaseInStructure up{xrlayers::kFirstRowUp, nullptr};
        if (!create_target(chain, target, target.first_row_up ? &up : nullptr)) return false;
        uint32_t n = 0;
        if (XR_FAILED(XR_APP(xrEnumerateSwapchainImages)(target.handle, 0, &n, nullptr))) return false;
        std::vector<xrlayers::GlesImage> images(n, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
        if (XR_FAILED(XR_APP(xrEnumerateSwapchainImages)(target.handle, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())))) return false;
        for (const auto& i : images) target.names.push_back(i.image);
        return true;
    }

    bool copy(Chain& chain, int32_t index, Chain::Target& target, uint32_t image) override {
        GL(glCopyImageSubDataEXT, void, uint32_t, uint32_t, int, int, int, int, uint32_t, uint32_t, int, int, int, int, int, int, int);
        GL(glGetError, uint32_t, void);
        if (image >= target.names.size()) return false;
        const uint32_t from = chain.names[static_cast<size_t>(index)], to = target.names[image];
        const auto width = static_cast<int>(chain.width), height = static_cast<int>(chain.height);
        const uint32_t layers = chain.type == kTextureCube ? 6 : chain.layers;
        for (int i = 0; i < 16 && glGetError(); ++i) {}
        const auto eight = [](int64_t f) { return f == kRgba8 || f == kSrgb8; };
        if (chain.format == target.format || (eight(chain.format) && eight(target.format))) {
            const uint32_t what = target_of(chain);
            // (An array of one layer is a plain texture in OpenXR.)
            const uint32_t into = chain.type == kTextureArray && chain.layers == 1 ? k2d : what;
            glCopyImageSubDataEXT(from, what, 0, 0, 0, 0, to, into, 0, 0, 0, 0, width, height, static_cast<int>(layers));
        } else {
            convert(chain, from, to, layers);
        }
        const uint32_t error = glGetError();
        if (error && !warned_) LOGW("vrapi", "a layer's image could not be copied: GL 0x%x", error);
        warned_ |= error != 0;
        return !error;
    }

private:
    void convert(const Chain& chain, uint32_t from, uint32_t to, uint32_t layers) {
        GL(glGenFramebuffers, void, int, uint32_t*);
        GL(glBindFramebuffer, void, uint32_t, uint32_t);
        GL(glFramebufferTexture2D, void, uint32_t, uint32_t, uint32_t, uint32_t, int);
        GL(glFramebufferTextureLayer, void, uint32_t, uint32_t, uint32_t, int, int);
        GL(glBlitFramebuffer, void, int, int, int, int, int, int, int, int, uint32_t, uint32_t);
        if (!framebuffers_[0]) glGenFramebuffers(2, framebuffers_);
        glBindFramebuffer(0x8CA8, framebuffers_[0]);
        glBindFramebuffer(0x8CA9, framebuffers_[1]);
        for (uint32_t i = 0; i < layers; ++i) {
            for (const auto& [target, name] : {std::pair<uint32_t, uint32_t>{0x8CA8, from}, {0x8CA9, to}}) {
                if (chain.type == kTextureCube) glFramebufferTexture2D(target, 0x8CE0, 0x8515 + i, name, 0);
                else if (chain.type == kTextureArray && (target == 0x8CA8 || chain.layers > 1)) glFramebufferTextureLayer(target, 0x8CE0, name, 0, static_cast<int>(i));
                else glFramebufferTexture2D(target, 0x8CE0, k2d, name, 0);
            }
            const auto width = static_cast<int>(chain.width), height = static_cast<int>(chain.height);
            glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, 0x4000, 0x2600);
        }
        glBindFramebuffer(0x8CA8, 0);
        glBindFramebuffer(0x8CA9, 0);
    }

    uint64_t display_ = 0, context_ = 0;
    uint64_t app_display_ = 0, app_context_ = 0, app_draw_ = 0, app_read_ = 0;
    uint32_t framebuffers_[2]{};
    bool warned_ = false;
};

// --- Vulkan -------------------------------------------------------------------------------

class VulkanTextures final : public Textures {
public:
    explicit VulkanTextures(std::unique_ptr<xrlayers::VulkanDevice> device) : device_(std::move(device)) {}

    int64_t format_of(int32_t format) const override {
        switch (format) {
        case kFormat565: case kFormat5551: case kFormat4444: case kFormat8888: return VK_FORMAT_R8G8B8A8_UNORM;
        case kFormatSrgb: return VK_FORMAT_R8G8B8A8_SRGB;
        case kFormat16F: return VK_FORMAT_R16G16B16A16_SFLOAT;
        case kFormatDepth16: return VK_FORMAT_D16_UNORM;
        case kFormatDepth24: case kFormatDepth24Stencil8: return VK_FORMAT_D24_UNORM_S8_UINT;
        default: return 0;
        }
    }
    std::vector<int64_t> formats() const override {
        return {VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_A2B10G10R10_UNORM_PACK32};
    }

    bool make(Chain& chain, uint32_t count) override {
        const auto known = formats();
        chain.depth = chain.format == VK_FORMAT_D16_UNORM || chain.format == VK_FORMAT_D24_UNORM_S8_UINT || chain.format == VK_FORMAT_D32_SFLOAT;
        if (!chain.depth && std::find(known.begin(), known.end(), chain.format) == known.end()) return false;
        for (uint32_t i = 0; i < count; ++i) {
            const uint64_t image = create(chain, chain.format);
            if (!image) {
                drop(chain);
                return false;
            }
            chain.images.push_back(image);
            if (chain.depth) continue;
            device_->transition(whole(chain, image, chain.format), VK_IMAGE_LAYOUT_UNDEFINED, kRest);
        }
        if (srgb_of(chain.format) != chain.format) chain.staged = create(chain, srgb_of(chain.format));
        return true;
    }
    void settle() override { device_->forget({}); }
    void drop(Chain& chain) override {
        if (chain.images.empty()) return;
        device_->forget(chain.images);
        for (const uint64_t image : chain.images) device_->destroy_shared(reinterpret_cast<VkImage>(image));
        if (chain.staged) device_->destroy_shared(reinterpret_cast<VkImage>(chain.staged));
        chain.images.clear();
        chain.staged = 0;
    }
    bool fill(Chain& chain, const std::vector<uint32_t>& pixels) override {
        fill_ = device_->staging(chain.width, chain.height);
        if (!fill_) return false;
        for (uint32_t y = 0; y < chain.height; ++y) std::memcpy(fill_->data + y * fill_->stride, &pixels[static_cast<size_t>(y) * chain.width], chain.width * 4);
        const xrlayers::Image to = whole(chain, chain.images.at(0), chain.format);
        const bool ok = device_->upload(*fill_, to) && device_->transition(to, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, kRest);
        device_->forget({});  // waits
        fill_.reset();
        return ok;
    }
    bool begin(uint64_t) override { return true; }  // one queue: what was submitted comes first
    void end() override {}

protected:
    // The layout an app leaves its textures in for the headset.
    static constexpr VkImageLayout kRest = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    static xrlayers::Image whole(const Chain& c, uint64_t image, int64_t format) {
        return {image, format, c.width, c.height, c.type == kTextureCube ? 6 : c.layers, 1};
    }
    uint64_t create(const Chain& chain, int64_t format) {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.flags = (chain.type == kTextureCube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0) | (chain.depth ? 0 : VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT);
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = static_cast<VkFormat>(format);
        ci.extent = {chain.width, chain.height, 1};
        ci.mipLevels = chain.levels;
        ci.arrayLayers = chain.type == kTextureCube ? 6 : chain.layers;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                   (chain.depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        return reinterpret_cast<uint64_t>(device_->create_plain(ci));
    }
    static int64_t srgb_of(int64_t f) { return f == VK_FORMAT_R8G8B8A8_UNORM ? VK_FORMAT_R8G8B8A8_SRGB : f == VK_FORMAT_B8G8R8A8_UNORM ? VK_FORMAT_B8G8R8A8_SRGB : f; }

    bool open(Chain& chain, Chain::Target& target) override {
        target.format = srgb_of(chain.format);
        if (!offers(target.format))
            for (const int64_t f : {VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM})
                if (offers(f)) {
                    target.format = f;
                    break;
                }
        return create_target(chain, target, nullptr) && XR_SUCCEEDED(device_->swapchain_images([](XrSwapchain s, uint32_t n, uint32_t* count, XrSwapchainImageBaseHeader* out) {
                   return XR_APP(xrEnumerateSwapchainImages)(s, n, count, out);
               }, target.handle, &target.images));
    }
    bool copy(Chain& chain, int32_t index, Chain::Target& target, uint32_t image) override {
        if (image >= target.images.size()) return false;
        uint64_t from = chain.images[static_cast<size_t>(index)];
        // Without a name for it, 8-bit colours are what displays take all the
        // same: their bits go to an image that says so, as copies convert.
        if (srgb_of(chain.format) != chain.format) {
            if (!chain.staged || !device_->copy_bits(whole(chain, from, chain.format), kRest, whole(chain, chain.staged, srgb_of(chain.format)), kRest)) return false;
            from = chain.staged;
        }
        const xrlayers::Image to = whole(chain, target.images[image], target.format);
        std::vector<xrlayers::VulkanDevice::Single> layers;
        for (uint32_t i = 0; i < to.layers; ++i) layers.push_back({reinterpret_cast<VkImage>(from), kRest, i, kRest});
        return device_->copy(layers, to, !target.first_row_up && chain.type != kTextureCube);
    }

private:
    const std::unique_ptr<xrlayers::VulkanDevice> device_;
    std::unique_ptr<xrlayers::Graphics::Staging> fill_;
};

}  // namespace

std::unique_ptr<Textures> gles_textures(const xrlayers::GlesBinding& app, xrlayers::GlesBinding* own) { return GlesTextures::make_for(app, own); }
std::unique_ptr<Textures> vulkan_textures(const XrGraphicsBindingVulkanKHR& binding) {
    auto device = xrlayers::vulkan_device(binding, nullptr);
    return device ? std::make_unique<VulkanTextures>(std::move(device)) : nullptr;
}

}  // namespace axrb::hle::vrapi
