#include "layers.h"

#include "../../log.h"

#include <algorithm>
#include <cmath>

namespace axrb::hle::xrlayers {

SessionLayers::SessionLayers(const HostXr& xr, std::unique_ptr<Graphics> graphics, XrInstance instance, XrSystemId system, XrSession session, Missing missing)
    : xr_(xr), graphics_(std::move(graphics)), instance_(instance), system_(system), session_(session), missing_(missing) {
    uint32_t n = 0;
    if (XR_FAILED(xr_.enumerate_formats(session_, 0, &n, nullptr)) || !n) return;
    std::vector<int64_t> formats(n);
    if (XR_FAILED(xr_.enumerate_formats(session_, n, &n, formats.data()))) return;
    formats.resize(n);
    format_ = graphics_->picture_format(formats, &bgra_);
}

SessionLayers::~SessionLayers() {
    surfaces_.clear();
    drawn_.clear();
    backdrop_.swapchain.reset();
    for (auto& [handle, s] : swapchains_)
        if (s.drawn) graphics_->forget(s.images);
    if (space_) xr_.destroy_space(space_);
}

// --- swapchains -------------------------------------------------------------------------

XrResult SessionLayers::create_surface(const XrSwapchainCreateInfo& info, XrSwapchain* out, jobject* surface) {
    if (!format_) return XR_ERROR_RUNTIME_FAILURE;
    auto s = std::make_unique<SurfaceSwapchain>(xr_, *graphics_, session_, info.width, info.height, format_, bgra_);
    if (!s->surface()) return XR_ERROR_RUNTIME_FAILURE;
    *out = s->id();
    *surface = s->surface();
    std::lock_guard<std::mutex> held(lock_);
    surfaces_[*out] = std::move(s);
    return XR_SUCCESS;
}
bool SessionLayers::destroy_surface(XrSwapchain swapchain) {
    std::lock_guard<std::mutex> held(lock_);
    return surfaces_.erase(swapchain) != 0;
}
bool SessionLayers::is_surface(XrSwapchain swapchain) {
    std::lock_guard<std::mutex> held(lock_);
    return surfaces_.count(swapchain) != 0;
}
bool SessionLayers::resize_surface(XrSwapchain swapchain, uint32_t width, uint32_t height) {
    std::lock_guard<std::mutex> held(lock_);
    const auto it = surfaces_.find(swapchain);
    if (it == surfaces_.end()) return false;
    it->second->resize(width, height);
    return true;
}

void SessionLayers::created(XrSwapchain swapchain, const XrSwapchainCreateInfo& info) {
    std::lock_guard<std::mutex> held(lock_);
    AppSwapchain& s = swapchains_[swapchain];
    s = {};
    s.info = info;
    s.info.next = nullptr;
}
void SessionLayers::acquired(XrSwapchain swapchain, uint32_t index) {
    std::lock_guard<std::mutex> held(lock_);
    if (const auto it = swapchains_.find(swapchain); it != swapchains_.end()) it->second.acquired.push_back(index);
}
void SessionLayers::released(XrSwapchain swapchain) {
    std::lock_guard<std::mutex> held(lock_);
    const auto it = swapchains_.find(swapchain);
    if (it == swapchains_.end() || it->second.acquired.empty()) return;
    it->second.last = it->second.acquired.front();
    it->second.acquired.pop_front();
}
void SessionLayers::destroying(XrSwapchain swapchain) {
    std::lock_guard<std::mutex> held(lock_);
    const auto it = swapchains_.find(swapchain);
    if (it == swapchains_.end()) return;
    if (it->second.drawn) graphics_->forget(it->second.images);
    swapchains_.erase(it);
}

// --- layers -----------------------------------------------------------------------------

bool SessionLayers::lacks(XrStructureType type) const {
    switch (type) {
    case XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR: return missing_.cylinder;
    case XR_TYPE_COMPOSITION_LAYER_EQUIRECT_KHR: return missing_.equirect;
    case XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR: return missing_.equirect2;
    case XR_TYPE_COMPOSITION_LAYER_CUBE_KHR: return missing_.cube;
    default: return false;
    }
}

bool SessionLayers::copy_layer(const XrCompositionLayerBaseHeader& layer, Layer* out) {
    size_t size = 0;
    switch (layer.type) {
    case XR_TYPE_COMPOSITION_LAYER_QUAD: size = sizeof out->quad; break;
    case XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR: size = sizeof out->cylinder; break;
    case XR_TYPE_COMPOSITION_LAYER_EQUIRECT_KHR: size = sizeof out->equirect; break;
    case XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR: size = sizeof out->equirect2; break;
    case XR_TYPE_COMPOSITION_LAYER_CUBE_KHR: size = sizeof out->cube; break;
    case XR_TYPE_COMPOSITION_LAYER_PROJECTION: size = sizeof out->projection; break;
    default: return false;
    }
    std::memcpy(static_cast<void*>(out), &layer, size);
    return true;
}
XrSwapchainSubImage* SessionLayers::sub_image(Layer& layer) {
    switch (layer.base.type) {
    case XR_TYPE_COMPOSITION_LAYER_QUAD: return &layer.quad.subImage;
    case XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR: return &layer.cylinder.subImage;
    case XR_TYPE_COMPOSITION_LAYER_EQUIRECT_KHR: return &layer.equirect.subImage;
    case XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR: return &layer.equirect2.subImage;
    default: return nullptr;
    }
}
SurfaceSwapchain* SessionLayers::surface_of(const XrCompositionLayerBaseHeader& layer) {
    if (surfaces_.empty()) return nullptr;
    Layer copy;
    if (!copy_layer(layer, &copy)) return nullptr;
    XrSwapchain swapchain = XR_NULL_HANDLE;
    if (const XrSwapchainSubImage* image = sub_image(copy)) swapchain = image->swapchain;
    else if (copy.base.type == XR_TYPE_COMPOSITION_LAYER_PROJECTION && copy.projection.viewCount && copy.projection.views) swapchain = copy.projection.views[0].subImage.swapchain;
    const auto it = surfaces_.find(swapchain);
    return it == surfaces_.end() ? nullptr : it->second.get();
}

const XrFrameEndInfo* SessionLayers::prepare(const XrFrameEndInfo* info) {
    if (!info || !info->layers || !info->layerCount) return info;
    std::lock_guard<std::mutex> held(lock_);
    if (surfaces_.empty() && !missing_.any()) return info;
    for (auto& [id, surface] : surfaces_) surface->update();
    out_.clear();
    copies_.clear();
    copies_.reserve(info->layerCount);  // the copies are linked: they must not move
    located_.clear();
    runs_ = 0;
    bool changed = false;
    for (uint32_t i = 0; i < info->layerCount; ++i) {
        const XrCompositionLayerBaseHeader* layer = info->layers[i];
        if (!layer) {
            out_.push_back(layer);
            continue;
        }
        const LayerOptions options = layer_options(*layer);
        const bool draw = lacks(layer->type) || (options.flip && missing_.flip) || (options.coloured && missing_.colour) || (options.other_blend && missing_.blend) ||
                          // A video on a projection layer's views, which have no other way.
                          (layer->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION && surface_of(*layer));
        if (draw) {
            changed = true;
            add_draws(*layer, info->displayTime);
            continue;
        }
        SurfaceSwapchain* surface = surface_of(*layer);
        const bool flags = missing_.blend && options.flags != layer->layerFlags;
        if (!surface && !flags) {
            finish_run(info->displayTime);
            out_.push_back(layer);
            continue;
        }
        Layer copy;
        if (!copy_layer(*layer, &copy)) {
            finish_run(info->displayTime);
            out_.push_back(layer);
            continue;
        }
        changed = true;
        if (flags) copy.base.layerFlags = options.flags;
        if (surface) {
            const HostSwapchain* host = surface->host();
            if (!host) continue;  // no picture yet: nothing to see
            XrSwapchainSubImage& image = *sub_image(copy);
            image.swapchain = host->handle();
            image.imageRect = rescale(image.imageRect, surface->width(), surface->height(), host->like().width, host->like().height);
            image.imageArrayIndex = 0;
        }
        finish_run(info->displayTime);
        copies_.push_back(copy);
        out_.push_back(&copies_.back().base);
    }
    finish_run(info->displayTime);
    if (!changed) return info;
    info_ = *info;
    info_.layers = out_.data();
    info_.layerCount = static_cast<uint32_t>(out_.size());
    return &info_;
}

// --- drawing ----------------------------------------------------------------------------

const XrView* SessionLayers::views_in(XrSpace space, XrTime time) {
    for (const Located& l : located_)
        if (l.space == space) return l.valid ? l.views : nullptr;
    Located& l = located_.emplace_back();
    l.space = space;
    l.views[0] = l.views[1] = {XR_TYPE_VIEW};
    XrViewLocateInfo info{XR_TYPE_VIEW_LOCATE_INFO};
    info.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    info.displayTime = time;
    info.space = space;
    XrViewState state{XR_TYPE_VIEW_STATE};
    uint32_t n = 0;
    const XrResult r = xr_.locate_views(session_, &info, &state, 2, &n, l.views);
    l.valid = XR_SUCCEEDED(r) && n == 2 && (state.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT);
    if (l.valid && !(state.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT)) l.views[0].pose.position = l.views[1].pose.position = {0, 0, 0};
    return l.valid ? l.views : nullptr;
}

void SessionLayers::add_draws(const XrCompositionLayerBaseHeader& layer, XrTime time) {
    const XrView* views = views_in(layer.space, time);
    if (!views) return;
    for (uint32_t eye = 0; eye < 2; ++eye) {
        LayerImage image;
        auto shaped = shape_layer(layer, eye, views[eye], &image);
        if (!shaped) continue;
        Draw draw{*shaped, {}};
        if (const auto it = surfaces_.find(image.swapchain); it != surfaces_.end()) {
            const Image* picture = it->second->image();
            if (!picture) continue;
            draw.image = *picture;
            draw.layer.info[1] = 0;
            set_rect(&draw.layer, image.rect, it->second->width(), it->second->height());
        } else {
            const auto own = swapchains_.find(image.swapchain);
            if (own == swapchains_.end() || own->second.last < 0 || own->second.info.sampleCount > 1) continue;
            AppSwapchain& s = own->second;
            if (s.images.empty() && XR_FAILED(graphics_->swapchain_images(xr_.enumerate_images, image.swapchain, &s.images))) continue;
            if (static_cast<size_t>(s.last) >= s.images.size()) continue;
            s.drawn = true;
            const uint32_t layers = std::max(s.info.arraySize, 1u) * std::max(s.info.faceCount, 1u);
            if (image.array_index + image.face_count > layers) continue;
            draw.image = {s.images[static_cast<size_t>(s.last)], s.info.format, s.info.width, s.info.height, layers, std::max(s.info.mipCount, 1u)};
            set_rect(&draw.layer, image.rect, s.info.width, s.info.height);
        }
        draws_[eye].push_back(draw);
    }
}

bool SessionLayers::prepare_space() {
    if (!space_) {
        XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        info.poseInReferenceSpace.orientation.w = 1;
        if (XR_FAILED(xr_.create_space(session_, &info, &space_))) return false;
    }
    return true;
}
bool SessionLayers::prepare_target(Drawn& target) {
    if (!prepare_space()) return false;
    if (!eye_size_.width) {
        XrViewConfigurationView views[2] = {{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
        uint32_t n = 0;
        if (XR_FAILED(xr_.enumerate_views(instance_, system_, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &n, views)) || n < 2) return false;
        eye_size_ = {static_cast<int32_t>(views[0].recommendedImageRectWidth), static_cast<int32_t>(views[0].recommendedImageRectHeight)};
        LOGI("xr", "layers the PC's runtime lacks are drawn at %dx%d per eye", eye_size_.width, eye_size_.height);
    }
    if (target.swapchain && target.swapchain->handle()) return true;
    target.swapchain = std::make_unique<HostSwapchain>(xr_, *graphics_, session_);
    return target.swapchain->open(static_cast<uint32_t>(eye_size_.width), static_cast<uint32_t>(eye_size_.height), 2, format_,
                                  XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT);
}

void SessionLayers::show(Drawn& target, const XrView* views, XrExtent2Di size) {
    for (uint32_t eye = 0; eye < 2; ++eye) {
        XrCompositionLayerProjectionView& v = target.views[eye];
        v = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
        v.pose = views[eye].pose;
        v.fov = views[eye].fov;
        v.subImage = {target.swapchain->handle(), {{0, 0}, size}, eye};
    }
    target.layer = {XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    target.layer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    target.layer.space = space_;
    target.layer.viewCount = 2;
    target.layer.views = target.views;
}

// One small image for both eyes, filled once.
const XrFrameEndInfo* SessionLayers::put_behind(const XrFrameEndInfo* info, const XrColor4f& color) {
    constexpr int32_t kSize = 16;
    if (!info) return info;
    std::lock_guard<std::mutex> held(lock_);
    if (!prepare_space()) return info;
    if (!backdrop_.swapchain) {
        backdrop_.swapchain = std::make_unique<HostSwapchain>(xr_, *graphics_, session_);
        bool ok = format_ && backdrop_.swapchain->open(kSize, kSize, 2, format_, XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT);
        if (const Image* image = ok ? backdrop_.swapchain->acquire(100000000) : nullptr) {
            // The formats are sRGB ones: what is cleared to is linear.
            const auto linear = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
            const XrColor4f fill{linear(color.r), linear(color.g), linear(color.b), 1};
            for (uint32_t eye = 0; eye < 2; ++eye) ok &= graphics_->draw(*image, eye, {}, fill);
            ok &= backdrop_.swapchain->release();
        } else {
            ok = false;
        }
        if (!ok) {
            LOGW("xr", "no backdrop for passthrough");
            backdrop_.swapchain->close();
        }
    }
    located_.clear();
    const XrView* views = backdrop_.swapchain->handle() ? views_in(space_, info->displayTime) : nullptr;
    if (!views) return info;
    show(backdrop_, views, {kSize, kSize});
    stack_.assign(1, reinterpret_cast<const XrCompositionLayerBaseHeader*>(&backdrop_.layer));
    if (info->layers) stack_.insert(stack_.end(), info->layers, info->layers + info->layerCount);
    behind_ = *info;
    behind_.layers = stack_.data();
    behind_.layerCount = static_cast<uint32_t>(stack_.size());
    return &behind_;
}

// The layers added since the last run, which are next to each other, as one.
void SessionLayers::finish_run(XrTime time) {
    if (draws_[0].empty() && draws_[1].empty()) return;
    if (drawn_.size() <= runs_) drawn_.push_back(std::make_unique<Drawn>());
    Drawn& target = *drawn_[runs_];
    bool ok = format_ && prepare_target(target);
    const XrView* views = ok ? views_in(space_, time) : nullptr;
    const Image* image = views ? target.swapchain->acquire(100000000) : nullptr;
    if (image) {
        for (uint32_t eye = 0; eye < 2; ++eye) ok &= graphics_->draw(*image, eye, draws_[eye]);
        ok &= target.swapchain->release();
    }
    draws_[0].clear();
    draws_[1].clear();
    if (!image || !ok) {
        if (!warned_) LOGW("xr", "layers the PC's runtime lacks could not be drawn");
        warned_ = true;
        return;
    }
    show(target, views, eye_size_);
    out_.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&target.layer));
    ++runs_;
}

}  // namespace axrb::hle::xrlayers
