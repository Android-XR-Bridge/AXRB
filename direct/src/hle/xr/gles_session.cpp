#include "gles_session.h"

#include "../libgles.h"

#include "../../log.h"

#include <algorithm>

namespace axrb::hle::xrlayers {

namespace {

struct Format {
    int64_t gl, vulkan;
    bool depth;
};
constexpr Format kFormats[] = {
    {0x8C43, VK_FORMAT_R8G8B8A8_SRGB, false},            // GL_SRGB8_ALPHA8
    {0x8058, VK_FORMAT_R8G8B8A8_UNORM, false},           // GL_RGBA8
    {0x8059, VK_FORMAT_A2B10G10R10_UNORM_PACK32, false}, // GL_RGB10_A2
    {0x881A, VK_FORMAT_R16G16B16A16_SFLOAT, false},      // GL_RGBA16F
    {0x8C3A, VK_FORMAT_B10G11R11_UFLOAT_PACK32, false},  // GL_R11F_G11F_B10F
    {0x81A5, VK_FORMAT_D16_UNORM, true},                 // GL_DEPTH_COMPONENT16
    {0x81A6, VK_FORMAT_X8_D24_UNORM_PACK32, true},       // GL_DEPTH_COMPONENT24
    {0x8CAC, VK_FORMAT_D32_SFLOAT, true},                // GL_DEPTH_COMPONENT32F
    {0x88F0, VK_FORMAT_D24_UNORM_S8_UINT, true},         // GL_DEPTH24_STENCIL8
    {0x8CAD, VK_FORMAT_D32_SFLOAT_S8_UINT, true},        // GL_DEPTH32F_STENCIL8
};
bool is_depth(int64_t vulkan) {
    for (const Format& f : kFormats)
        if (f.vulkan == vulkan) return f.depth;
    return false;
}

constexpr uint32_t kTexture2d = 0x0DE1, kTexture2dArray = 0x8C1A, kTextureCube = 0x8513, kTextureCubeArray = 0x9009;

#define GL(name, result, ...) static const auto name = reinterpret_cast<result(__stdcall*)(__VA_ARGS__)>(gles_function(#name))

}  // namespace

const GlesBinding* gles_binding(const void* next) {
    for (auto* s = static_cast<const XrBaseInStructure*>(next); s; s = s->next)
        if (s->type == XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR) return reinterpret_cast<const GlesBinding*>(s);
    return nullptr;
}

class GlesSession::Current {
public:
    explicit Current(const GlesBinding& app) : display_(app.display) {
        GL(eglGetCurrentContext, uint64_t, void);
        GL(eglMakeCurrent, uint32_t, uint64_t, uint64_t, uint64_t, uint64_t);
        ok_ = eglGetCurrentContext() != 0;
        if (!ok_) ok_ = made_ = (eglMakeCurrent(app.display, 0, 0, app.context) & 1) != 0;
    }
    ~Current() {
        GL(eglMakeCurrent, uint32_t, uint64_t, uint64_t, uint64_t, uint64_t);
        if (made_) eglMakeCurrent(display_, 0, 0, 0);
    }
    explicit operator bool() const { return ok_; }

private:
    const uint64_t display_;
    bool ok_ = false, made_ = false;
};

std::unique_ptr<GlesSession> GlesSession::make(const GlesBinding& app, const VulkanWishes& wishes, XrGraphicsBindingVulkanKHR* binding) {
    std::unique_ptr<GlesSession> s(new GlesSession());
    s->app_ = app;
    s->share_ = GlesShare::make(app.display, wishes, binding);
    return s->share_ ? std::move(s) : nullptr;
}

GlesSession::~GlesSession() {
    Current current(app_);
    for (auto& [handle, chain] : chains_) drop(chain);
}

int64_t GlesSession::to_vulkan(int64_t gl) {
    for (const Format& f : kFormats)
        if (f.gl == gl) return f.vulkan;
    return 0;
}
int64_t GlesSession::to_gl(int64_t vulkan) {
    for (const Format& f : kFormats)
        if (f.vulkan == vulkan) return f.gl;
    return 0;
}

XrResult GlesSession::formats(uint32_t capacity, uint32_t* count, int64_t* out) {
    if (!count) return XR_ERROR_VALIDATION_FAILURE;
    uint32_t n = 0;
    XrResult r = xr_.enumerate_formats(session_, 0, &n, nullptr);
    if (XR_FAILED(r)) return r;
    std::vector<int64_t> host(n), gl;
    r = xr_.enumerate_formats(session_, n, &n, host.data());
    if (XR_FAILED(r)) return r;
    host.resize(n);
    for (const int64_t f : host)
        if (const int64_t mapped = to_gl(f)) gl.push_back(mapped);
    // Of a runtime that only has B, G, R, A: the copy converts the order (see create).
    for (const auto& [bgra, name] : {std::pair<int64_t, int64_t>{VK_FORMAT_B8G8R8A8_SRGB, 0x8C43}, {VK_FORMAT_B8G8R8A8_UNORM, 0x8058}})
        if (std::find(host.begin(), host.end(), bgra) != host.end() && std::find(gl.begin(), gl.end(), name) == gl.end()) gl.push_back(name);
    *count = static_cast<uint32_t>(gl.size());
    if (!capacity) return XR_SUCCESS;
    if (capacity < gl.size()) return XR_ERROR_SIZE_INSUFFICIENT;
    std::copy(gl.begin(), gl.end(), out);
    return XR_SUCCESS;
}

// A 2D texture on an image of its own.
bool GlesSession::make_shared(const XrSwapchainCreateInfo& info, Shared* out) {
    GL(glEGLImageTargetTexture2DOES, void, uint32_t, uint64_t);
    GL(glEGLImageTargetTexStorageEXT, void, uint32_t, uint64_t, const int*);
    GL(glGenTextures, void, int, uint32_t*);
    GL(glBindTexture, void, uint32_t, uint32_t);
    GL(glTexParameteri, void, uint32_t, uint32_t, int);
    GL(glGetError, uint32_t, void);
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;  // GL_EXT_sRGB_write_control and _decode
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = static_cast<VkFormat>(to_vulkan(info.format));
    ci.extent = {info.width, info.height, 1};
    ci.mipLevels = std::max(info.mipCount, 1u);
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    out->image = share_->create(ci, &out->egl);
    if (!out->image || !out->egl) return false;
    glGenTextures(1, &out->name);
    glBindTexture(kTexture2d, out->name);
    if (ci.mipLevels == 1) glEGLImageTargetTexture2DOES(kTexture2d, out->egl);
    else if (glEGLImageTargetTexStorageEXT) glEGLImageTargetTexStorageEXT(kTexture2d, out->egl, nullptr);  // all levels
    else LOGW("xr", "gles: no glEGLImageTargetTexStorageEXT");
    if (ci.mipLevels > 1 && glGetError() == 0x502) {
        // Metal's exported texture may have only the base level.
        while (glGetError()) {}
        glEGLImageTargetTexture2DOES(kTexture2d, out->egl);
    }
    glTexParameteri(kTexture2d, 0x2801, ci.mipLevels > 1 ? 0x2703 : 0x2601);
    glTexParameteri(kTexture2d, 0x2800, 0x2601);
    glTexParameteri(kTexture2d, 0x2802, 0x812F);
    glTexParameteri(kTexture2d, 0x2803, 0x812F);
    return true;
}

bool GlesSession::make_texture(const Chain& chain, Texture* out) {
    GL(glGenTextures, void, int, uint32_t*);
    GL(glBindTexture, void, uint32_t, uint32_t);
    GL(glGetIntegerv, void, uint32_t, int*);
    GL(glTexParameteri, void, uint32_t, uint32_t, int);
    GL(glTexStorage2D, void, uint32_t, int, uint32_t, int, int);
    GL(glTexStorage3D, void, uint32_t, int, uint32_t, int, int, int);
    GL(glGetError, uint32_t, void);
    const XrSwapchainCreateInfo& info = chain.info;
    const uint32_t layers = std::max(info.arraySize, 1u) * std::max(info.faceCount, 1u);
    const bool single = chain.target == kTexture2d;
    int bound_2d = 0, bound = 0;
    glGetIntegerv(0x8069, &bound_2d);
    glGetIntegerv(single ? 0x8069 : chain.target == kTexture2dArray ? 0x8C1D : chain.target == kTextureCube ? 0x8514 : 0x900A, &bound);
    while (glGetError()) {}
    bool ok = true;
    if (!chain.depth)
        for (uint32_t i = 0; ok && i < layers; ++i) ok = make_shared(info, &out->layers.emplace_back());
    if (ok && !chain.depth && single) {
        out->name = out->layers[0].name;
    } else if (ok) {
        glGenTextures(1, &out->name);
        glBindTexture(chain.target, out->name);
        const auto levels = static_cast<int>(std::max(info.mipCount, 1u)), width = static_cast<int>(info.width), height = static_cast<int>(info.height);
        const auto format = static_cast<uint32_t>(info.format);
        if (single || chain.target == kTextureCube) glTexStorage2D(chain.target, levels, format, width, height);
        else glTexStorage3D(chain.target, levels, format, width, height, static_cast<int>(layers));
        glTexParameteri(chain.target, 0x2802, 0x812F);
        glTexParameteri(chain.target, 0x2803, 0x812F);
    }
    glBindTexture(chain.target, static_cast<uint32_t>(bound));
    glBindTexture(kTexture2d, static_cast<uint32_t>(bound_2d));
    const uint32_t error = glGetError();
    if (error || !ok) LOGW("xr", "gles: no texture for a swapchain image (target 0x%x): 0x%x", chain.target, error);
    return ok && !error;
}

void GlesSession::drop(Chain& chain) {
    GL(glDeleteTextures, void, int, const uint32_t*);
    GL(eglDestroyImageKHR, uint32_t, uint64_t, uint64_t);
    GL(glFinish, void, void);
    for (Texture& t : chain.textures) {
        if (t.name) glDeleteTextures(1, &t.name);
        for (const Shared& s : t.layers) {
            if (s.name && s.name != t.name) glDeleteTextures(1, &s.name);
            if (s.egl) eglDestroyImageKHR(app_.display, s.egl);
        }
    }
    glFinish();  // ANGLE lets go of its views once the GPU has
    for (const Texture& t : chain.textures)
        for (const Shared& s : t.layers)
            if (s.image) share_->destroy(s.image);
    share_->device().forget(chain.images);
    chain.textures.clear();
}

XrResult GlesSession::create(const XrSwapchainCreateInfo& info, XrSwapchainCreateInfo* host, XrSwapchain* out) {
    const int64_t format = to_vulkan(info.format);
    if (!format) return XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED;
    if (info.sampleCount > 1) return XR_ERROR_FEATURE_UNSUPPORTED;
    *host = info;
    host->next = nullptr;
    host->format = format;
    Chain chain;
    chain.info = info;
    chain.info.next = nullptr;
    chain.depth = is_depth(format);
    chain.turn = info.faceCount != 6;  // a cube map's faces have the same rows in both APIs
    for (auto* s = static_cast<const XrBaseInStructure*>(info.next); s; s = s->next)
        if (s->type == kFirstRowUp) chain.turn = false;
    if (!chain.depth) host->usageFlags |= XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
    uint32_t n = 0;
    XrResult r = xr_.enumerate_formats(session_, 0, &n, nullptr);
    std::vector<int64_t> offered(n);
    if (XR_SUCCEEDED(r)) r = xr_.enumerate_formats(session_, n, &n, offered.data());
    if (XR_FAILED(r)) return r;
    if (std::find(offered.begin(), offered.end(), format) == offered.end()) {
        if (format == VK_FORMAT_R8G8B8A8_SRGB) host->format = VK_FORMAT_B8G8R8A8_SRGB;
        else if (format == VK_FORMAT_R8G8B8A8_UNORM) host->format = VK_FORMAT_B8G8R8A8_UNORM;
        else return XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED;
    }
    r = xr_.create_swapchain(session_, host, out);
    if (XR_FAILED(r)) return r;
    chain.target = info.faceCount == 6 ? (info.arraySize > 1 ? kTextureCubeArray : kTextureCube) : info.arraySize > 1 ? kTexture2dArray : kTexture2d;
    Current current(app_);
    std::lock_guard<std::mutex> held(lock_);
    bool ok = current && XR_SUCCEEDED(share_->device().swapchain_images(xr_.enumerate_images, *out, &chain.images));
    for (size_t i = 0; ok && i < chain.images.size(); ++i) ok = make_texture(chain, &chain.textures.emplace_back());
    if (!ok) {
        LOGW("xr", "gles: a swapchain of %ux%ux%u, format 0x%llx, failed", info.width, info.height, info.arraySize, static_cast<unsigned long long>(info.format));
        if (current) drop(chain);
        xr_.destroy_swapchain(*out);
        *out = XR_NULL_HANDLE;
        return XR_ERROR_RUNTIME_FAILURE;
    }
    chains_[*out] = std::move(chain);
    return r;
}

bool GlesSession::images(XrSwapchain swapchain, uint32_t capacity, uint32_t* count, GlesImage* out, XrResult* result) {
    std::lock_guard<std::mutex> held(lock_);
    const auto it = chains_.find(swapchain);
    if (it == chains_.end()) return false;
    const auto& textures = it->second.textures;
    *result = XR_SUCCESS;
    if (!count) {
        *result = XR_ERROR_VALIDATION_FAILURE;
        return true;
    }
    *count = static_cast<uint32_t>(textures.size());
    if (!capacity) return true;
    if (capacity < textures.size()) *result = XR_ERROR_SIZE_INSUFFICIENT;
    else for (size_t i = 0; i < textures.size(); ++i) out[i].image = textures[i].name;
    return true;
}

std::vector<GlesShare::Part> GlesSession::parts_of(const Texture& texture) {
    std::vector<GlesShare::Part> out;
    for (const Shared& s : texture.layers) out.push_back({s.image, s.name});
    return out;
}

void GlesSession::acquired(XrSwapchain swapchain, uint32_t index) {
    Current current(app_);
    std::lock_guard<std::mutex> held(lock_);
    const auto it = chains_.find(swapchain);
    if (it == chains_.end() || index >= it->second.textures.size()) return;
    Chain& chain = it->second;
    chain.acquired.push_back(index);
    if (current) share_->acquire(parts_of(chain.textures[index]));
}

void GlesSession::releasing(XrSwapchain swapchain) {
    GL(glCopyImageSubDataEXT, void, uint32_t, uint32_t, int, int, int, int, uint32_t, uint32_t, int, int, int, int, int, int, int);
    Current current(app_);
    std::lock_guard<std::mutex> held(lock_);
    const auto it = chains_.find(swapchain);
    if (it == chains_.end() || it->second.acquired.empty()) return;
    Chain& chain = it->second;
    const uint32_t index = chain.acquired.front();
    chain.acquired.pop_front();
    if (chain.depth || !current) return;
    const Texture& texture = chain.textures[index];
    const uint32_t mips = std::max(chain.info.mipCount, 1u);
    for (size_t i = 0; i < texture.layers.size(); ++i) {
        const Shared& s = texture.layers[i];
        for (uint32_t mip = 0; s.name != texture.name && mip < mips; ++mip)
            glCopyImageSubDataEXT(texture.name, chain.target, static_cast<int>(mip), 0, 0, static_cast<int>(i), s.name, kTexture2d, static_cast<int>(mip), 0, 0, 0,
                               static_cast<int>(std::max(chain.info.width >> mip, 1u)), static_cast<int>(std::max(chain.info.height >> mip, 1u)), 1);
    }
    const Image to{chain.images[index], 0, chain.info.width, chain.info.height, static_cast<uint32_t>(texture.layers.size()), mips};
    share_->copy(parts_of(texture), to, chain.turn);
}

void GlesSession::destroying(XrSwapchain swapchain) {
    Current current(app_);
    std::lock_guard<std::mutex> held(lock_);
    const auto it = chains_.find(swapchain);
    if (it == chains_.end()) return;
    drop(it->second);
    chains_.erase(it);
}

// Whether it had to change. lock_ held.
bool GlesSession::flip(XrSwapchainSubImage* image) const {
    const auto it = chains_.find(image->swapchain);
    if (it == chains_.end() || !it->second.turn) return false;
    XrRect2Di& r = image->imageRect;
    const int32_t y = static_cast<int32_t>(it->second.info.height) - r.offset.y - r.extent.height;
    if (y == r.offset.y) return false;
    r.offset.y = y;
    return true;
}

const XrFrameEndInfo* GlesSession::prepare(const XrFrameEndInfo* info) {
    if (!info || !info->layers || !info->layerCount) return info;
    std::lock_guard<std::mutex> held(lock_);
    layers_.assign(info->layers, info->layers + info->layerCount);
    projections_.clear();
    views_.clear();
    quads_.clear();
    cylinders_.clear();
    equirects_.clear();
    equirects2_.clear();
    bool changed = false;
    const auto flat = [&](auto& copies, const XrCompositionLayerBaseHeader*& layer) {
        using Layer = typename std::remove_reference_t<decltype(copies)>::value_type;
        Layer copy = *reinterpret_cast<const Layer*>(layer);
        if (!flip(&copy.subImage)) return;
        copies.push_back(copy);
        layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&copies.back());
        changed = true;
    };
    for (const XrCompositionLayerBaseHeader*& layer : layers_) {
        if (!layer) continue;
        switch (layer->type) {
        case XR_TYPE_COMPOSITION_LAYER_QUAD: flat(quads_, layer); break;
        case XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR: flat(cylinders_, layer); break;
        case XR_TYPE_COMPOSITION_LAYER_EQUIRECT_KHR: flat(equirects_, layer); break;
        case XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR: flat(equirects2_, layer); break;
        case XR_TYPE_COMPOSITION_LAYER_PROJECTION: {
            const auto& p = *reinterpret_cast<const XrCompositionLayerProjection*>(layer);
            std::vector<XrCompositionLayerProjectionView> views(p.views, p.views + p.viewCount);
            bool differs = false;
            for (auto& v : views) {
                differs |= flip(&v.subImage);
                for (auto* s = static_cast<const XrBaseInStructure*>(v.next); s; s = s->next)
                    if (s->type == XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR) {
                        v.next = nullptr;
                        differs = true;
                        break;
                    }
            }
            if (!differs) break;
            views_.push_back(std::move(views));
            projections_.push_back(p);
            projections_.back().views = views_.back().data();
            layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projections_.back());
            changed = true;
            break;
        }
        default: break;
        }
    }
    if (!changed) return info;
    info_ = *info;
    info_.layers = layers_.data();
    return &info_;
}

}  // namespace axrb::hle::xrlayers
