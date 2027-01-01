// The geometry and blending of OpenXR composition layers for the layer
// compositor (layers.cpp, shaders/layer.frag), kept free of process state and
// graphics so that tests/xr_layers.cpp can check them.

#pragma once

#include <openxr/openxr.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

namespace axrb::hle::xrlayers {

constexpr float kPi = 3.14159265358979f;

inline XrVector3f rotate(const XrQuaternionf& q, const XrVector3f& v) {
    const auto cross = [](const XrVector3f& a, const XrVector3f& b) {
        return XrVector3f{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
    };
    const XrVector3f u{q.x, q.y, q.z};
    XrVector3f t = cross(u, v);
    t = cross(u, {t.x + q.w * v.x, t.y + q.w * v.y, t.z + q.w * v.z});
    return {v.x + 2 * t.x, v.y + 2 * t.y, v.z + 2 * t.z};
}
inline XrQuaternionf multiply(const XrQuaternionf& a, const XrQuaternionf& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline XrQuaternionf conjugate(const XrQuaternionf& q) { return {-q.x, -q.y, -q.z, q.w}; }

// The push constants of layer.frag.
struct ShaderLayer {
    XrQuaternionf rotation{0, 0, 0, 1};
    float origin[4]{};
    float tangents[4]{};
    float shape[4]{};
    float rect[4]{0, 0, 1, 1};
    float scale[4]{1, 1, 1, 1};
    float bias[4]{};
    int32_t info[4]{};
};
static_assert(sizeof(ShaderLayer) == 128, "what every Vulkan device has room for");

enum Shape : int32_t { kQuad, kCylinder, kEquirect, kCube, kProjection };
enum ShaderFlag : int32_t { kNoEdgeU = 1, kNoEdgeV = 2, kFlip = 4, kOpaque = 8 };

// --- what the structures of a layer's next chain ask for ----------------------------

struct LayerOptions {
    XrBlendFactorFB source = XR_BLEND_FACTOR_ONE_FB, destination = XR_BLEND_FACTOR_ZERO_FB;
    bool opaque = true;        // the image's alpha does not count
    bool other_blend = false;  // not expressible with XrCompositionLayerFlags
    bool flip = false;
    bool coloured = false;     // a scale or bias that changes something
    XrColor4f scale{1, 1, 1, 1}, bias{0, 0, 0, 0};
    XrCompositionLayerFlags flags = 0;  // those that express the blending
};
inline LayerOptions layer_options(const XrCompositionLayerBaseHeader& layer) {
    constexpr XrCompositionLayerFlags kBlend = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT, kStraight = XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;
    LayerOptions o;
    o.flags = layer.layerFlags;
    if (layer.layerFlags & kBlend) {
        o.opaque = false;
        o.source = layer.layerFlags & kStraight ? XR_BLEND_FACTOR_SRC_ALPHA_FB : XR_BLEND_FACTOR_ONE_FB;
        o.destination = XR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA_FB;
    }
    for (auto* s = static_cast<const XrBaseInStructure*>(layer.next); s; s = s->next) {
        if (s->type == XR_TYPE_COMPOSITION_LAYER_ALPHA_BLEND_FB) {
            const auto& b = *reinterpret_cast<const XrCompositionLayerAlphaBlendFB*>(s);
            o.opaque = false;
            o.source = b.srcFactorColor;
            o.destination = b.dstFactorColor;
            const XrCompositionLayerFlags rest = layer.layerFlags & ~(kBlend | kStraight);
            if (o.destination == XR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA_FB && o.source == XR_BLEND_FACTOR_ONE_FB) o.flags = rest | kBlend;
            else if (o.destination == XR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA_FB && o.source == XR_BLEND_FACTOR_SRC_ALPHA_FB) o.flags = rest | kBlend | kStraight;
            else if (o.destination == XR_BLEND_FACTOR_ZERO_FB && o.source == XR_BLEND_FACTOR_ONE_FB) o.flags = rest;
            else o.other_blend = true;
        } else if (s->type == XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB) {
            o.flip = (reinterpret_cast<const XrCompositionLayerImageLayoutFB*>(s)->flags & XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB) != 0;
        } else if (s->type == XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR) {
            const auto& c = *reinterpret_cast<const XrCompositionLayerColorScaleBiasKHR*>(s);
            o.scale = c.colorScale;
            o.bias = c.colorBias;
            const float* values = &o.scale.r;
            const float* biases = &o.bias.r;
            for (int i = 0; i < 4; ++i) o.coloured |= std::fabs(values[i] - 1) > 0.002f || std::fabs(biases[i]) > 0.002f;
        }
    }
    return o;
}

// --- images -------------------------------------------------------------------------

// A rectangle of an image of `width` x `height` as offset and extent of 0..1;
// one of no size is all of it.
inline void set_rect(ShaderLayer* out, const XrRect2Di& rect, uint32_t width, uint32_t height) {
    if (rect.extent.width <= 0 || rect.extent.height <= 0 || !width || !height) return;
    out->rect[0] = static_cast<float>(rect.offset.x) / width;
    out->rect[1] = static_cast<float>(rect.offset.y) / height;
    out->rect[2] = static_cast<float>(rect.extent.width) / width;
    out->rect[3] = static_cast<float>(rect.extent.height) / height;
}

// The same part of an image that has another size than the app was told
// (a Surface's pictures have the size its producer gives them).
inline XrRect2Di rescale(const XrRect2Di& rect, uint32_t from_width, uint32_t from_height, uint32_t to_width, uint32_t to_height) {
    const auto whole = XrRect2Di{{0, 0}, {static_cast<int32_t>(to_width), static_cast<int32_t>(to_height)}};
    if (rect.extent.width <= 0 || rect.extent.height <= 0 || !from_width || !from_height) return whole;
    const auto along = [](int32_t offset, int32_t extent, uint32_t from, uint32_t to, int32_t* out_offset, int32_t* out_extent) {
        const auto at = [&](int64_t v) { return static_cast<int32_t>(std::clamp<int64_t>((v * to + from / 2) / from, 0, to)); };
        const int32_t first = std::min(at(offset), static_cast<int32_t>(to) - 1), last = at(int64_t{offset} + extent);
        *out_offset = first;
        *out_extent = std::max(last - first, 1);
    };
    XrRect2Di out;
    along(rect.offset.x, rect.extent.width, from_width, to_width, &out.offset.x, &out.extent.width);
    along(rect.offset.y, rect.extent.height, from_height, to_height, &out.offset.y, &out.extent.height);
    return out;
}

// --- shapes -------------------------------------------------------------------------

inline float finite_radius(float radius) { return radius > 0 && std::isfinite(radius) ? radius : 0; }

// `layer` as `view` (in the layer's space) sees it, all but its image. Nothing
// for layers that are not seen: of another eye, of no size or of an unknown type.
// `eye` is 0 or 1. Which swapchain image it shows is in `image` (`face_count` 6 for a cube).
struct LayerImage {
    XrSwapchain swapchain = XR_NULL_HANDLE;
    XrRect2Di rect{};
    uint32_t array_index = 0;
    uint32_t face_count = 1;
};
inline std::optional<ShaderLayer> shape_layer(const XrCompositionLayerBaseHeader& layer, uint32_t eye, const XrView& view, LayerImage* image) {
    ShaderLayer s;
    XrPosef pose{{0, 0, 0, 1}, {0, 0, 0}};
    XrEyeVisibility visible = XR_EYE_VISIBILITY_BOTH;
    float radius = 0;
    const auto sub_image = [&](const XrSwapchainSubImage& i) { *image = {i.swapchain, i.imageRect, i.imageArrayIndex, 1}; };
    const auto positive = [](float v) { return std::isfinite(v) && v > 0; };
    switch (layer.type) {
    case XR_TYPE_COMPOSITION_LAYER_QUAD: {
        const auto& l = reinterpret_cast<const XrCompositionLayerQuad&>(layer);
        if (!positive(l.size.width) || !positive(l.size.height)) return {};
        sub_image(l.subImage);
        pose = l.pose;
        visible = l.eyeVisibility;
        s.info[0] = kQuad;
        s.shape[0] = l.size.width;
        s.shape[1] = l.size.height;
        break;
    }
    case XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR: {
        const auto& l = reinterpret_cast<const XrCompositionLayerCylinderKHR&>(layer);
        if (!positive(l.centralAngle) || !positive(l.aspectRatio)) return {};
        sub_image(l.subImage);
        pose = l.pose;
        visible = l.eyeVisibility;
        radius = finite_radius(l.radius);
        s.info[0] = kCylinder;
        s.shape[0] = l.centralAngle;
        s.shape[1] = l.aspectRatio;
        if (l.centralAngle >= 2 * kPi - 0.001f) s.info[2] |= kNoEdgeU;
        break;
    }
    case XR_TYPE_COMPOSITION_LAYER_EQUIRECT_KHR: {
        const auto& l = reinterpret_cast<const XrCompositionLayerEquirectKHR&>(layer);
        sub_image(l.subImage);
        pose = l.pose;
        visible = l.eyeVisibility;
        radius = finite_radius(l.radius);
        s.info[0] = kEquirect;
        s.shape[0] = l.scale.x;
        s.shape[1] = l.scale.y;
        s.shape[2] = l.bias.x;
        s.shape[3] = l.bias.y;
        break;
    }
    case XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR: {
        const auto& l = reinterpret_cast<const XrCompositionLayerEquirect2KHR&>(layer);
        const float height = l.upperVerticalAngle - l.lowerVerticalAngle;
        if (!positive(l.centralHorizontalAngle) || !positive(height)) return {};
        sub_image(l.subImage);
        pose = l.pose;
        visible = l.eyeVisibility;
        radius = finite_radius(l.radius);
        s.info[0] = kEquirect;
        s.shape[0] = 2 * kPi / l.centralHorizontalAngle;
        s.shape[1] = kPi / height;
        s.shape[2] = 0.5f - 0.5f * s.shape[0];
        s.shape[3] = (l.upperVerticalAngle - kPi / 2) / height;
        break;
    }
    case XR_TYPE_COMPOSITION_LAYER_CUBE_KHR: {
        const auto& l = reinterpret_cast<const XrCompositionLayerCubeKHR&>(layer);
        *image = {l.swapchain, {}, l.imageArrayIndex * 6, 6};
        pose.orientation = l.orientation;
        visible = l.eyeVisibility;
        s.info[0] = kCube;
        s.info[2] |= kNoEdgeU | kNoEdgeV;
        break;
    }
    case XR_TYPE_COMPOSITION_LAYER_PROJECTION: {
        const auto& l = reinterpret_cast<const XrCompositionLayerProjection&>(layer);
        if (eye >= l.viewCount || !l.views) return {};
        const XrCompositionLayerProjectionView& v = l.views[eye];
        sub_image(v.subImage);
        pose = v.pose;
        s.info[0] = kProjection;
        s.shape[0] = std::tan(v.fov.angleLeft);
        s.shape[1] = std::tan(v.fov.angleRight);
        s.shape[2] = std::tan(v.fov.angleUp);
        s.shape[3] = std::tan(v.fov.angleDown);
        break;
    }
    default: return {};
    }
    if ((visible == XR_EYE_VISIBILITY_LEFT && eye != 0) || (visible == XR_EYE_VISIBILITY_RIGHT && eye != 1)) return {};
    if (s.info[0] == kEquirect) {  // a whole circle has no border
        if (std::fabs(s.shape[0]) <= 1.001f) s.info[2] |= kNoEdgeU;
        if (std::fabs(s.shape[1]) <= 1.001f) s.info[2] |= kNoEdgeV;
    }
    const XrQuaternionf inverse = conjugate(pose.orientation);
    s.rotation = multiply(inverse, view.pose.orientation);
    const XrVector3f eye_at = rotate(inverse, {view.pose.position.x - pose.position.x, view.pose.position.y - pose.position.y, view.pose.position.z - pose.position.z});
    s.origin[0] = eye_at.x;
    s.origin[1] = eye_at.y;
    s.origin[2] = eye_at.z;
    s.origin[3] = radius;
    s.tangents[0] = std::tan(view.fov.angleLeft);
    s.tangents[1] = std::tan(view.fov.angleRight);
    s.tangents[2] = std::tan(view.fov.angleUp);
    s.tangents[3] = std::tan(view.fov.angleDown);
    s.info[1] = static_cast<int32_t>(image->array_index);
    const LayerOptions o = layer_options(layer);
    if (o.flip) s.info[2] |= kFlip;
    if (o.opaque) s.info[2] |= kOpaque;
    s.info[3] = static_cast<int32_t>(o.source) | static_cast<int32_t>(o.destination) << 4;
    std::copy_n(&o.scale.r, 4, s.scale);
    std::copy_n(&o.bias.r, 4, s.bias);
    return s;
}

}  // namespace axrb::hle::xrlayers
