#include "frame_plan.h"

#include <utility>

namespace axrb::hle::rincast {

namespace {

using xrlayers::LayerImage;
using xrlayers::ShaderLayer;

// All of the image if it has no size.
XrRect2Di whole(XrRect2Di rect, const ChainView& chain) {
    if (rect.extent.width <= 0 || rect.extent.height <= 0) return {{0, 0}, {static_cast<int32_t>(chain.width), static_cast<int32_t>(chain.height)}};
    return rect;
}
bool inside(const XrRect2Di& rect, const ChainView& chain) {
    return rect.offset.x >= 0 && rect.offset.y >= 0 && rect.extent.width > 0 && rect.extent.height > 0 &&
           int64_t{rect.offset.x} + rect.extent.width <= chain.width && int64_t{rect.offset.y} + rect.extent.height <= chain.height;
}
bool upright(const XrFovf& f) { return f.angleLeft < f.angleRight && f.angleDown < f.angleUp; }
bool finite(const XrFovf& f) {
    const auto angle = [](float v) { return std::isfinite(v) && std::fabs(v) < 1.57f; };
    return angle(f.angleLeft) && angle(f.angleRight) && angle(f.angleUp) && angle(f.angleDown) && f.angleLeft != f.angleRight && f.angleUp != f.angleDown;
}
XrPosef normal(const XrPosef& p) { return {normalize(p.orientation), p.position}; }

struct Projection {
    const XrCompositionLayerProjection* layer = nullptr;
    const ChainView* chains[2] = {nullptr, nullptr};
    XrRect2Di rects[2]{};
    int64_t area = 0;
};

}  // namespace

XrPosef head_of(const XrPosef (&views)[2], const XrPosef (&eye_in_head)[2]) {
    XrPosef a = compose(views[0], inverse(eye_in_head[0]));
    const XrPosef b = compose(views[1], inverse(eye_in_head[1]));
    a.position = scale(add(a.position, b.position), 0.5f);
    return a;
}

Plan plan_frame(const FrameInput& in) {
    Plan plan;
    const auto note = [&](uint32_t layer, const char* what) { plan.notes.push_back("layer " + std::to_string(layer) + ": " + what); };

    // The layers with a picture to show, and the projection that is the frame.
    std::vector<uint32_t> shown;
    Projection base;
    for (uint32_t i = 0; i < in.count; ++i) {
        const XrCompositionLayerBaseHeader* layer = in.layers[i];
        if (!layer) {
            note(i, "null");
            continue;
        }
        if (layer->type != XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
            shown.push_back(i);
            continue;
        }
        Projection p;
        p.layer = reinterpret_cast<const XrCompositionLayerProjection*>(layer);
        if (p.layer->viewCount < 2 || !p.layer->views) {
            note(i, "a projection without two views");
            continue;
        }
        const char* wrong = nullptr;
        for (int eye = 0; eye < 2; ++eye) {
            const XrCompositionLayerProjectionView& view = p.layer->views[eye];
            p.chains[eye] = in.chain(view.subImage.swapchain);
            if (!p.chains[eye] || !p.chains[eye]->color) wrong = "no colour swapchain";
            else if (!p.chains[eye]->drawable) wrong = "no image was released";
            else if (view.subImage.imageArrayIndex >= p.chains[eye]->layers || p.chains[eye]->faces != 1) wrong = "no such array layer";
            else if (!inside(p.rects[eye] = whole(view.subImage.imageRect, *p.chains[eye]), *p.chains[eye])) wrong = "a rectangle outside of its image";
            else if (!finite(view.fov)) wrong = "a field of view that is none";
            if (wrong) break;
        }
        if (wrong) {
            note(i, wrong);
            continue;
        }
        shown.push_back(i);
        p.area = int64_t{p.rects[0].extent.width} * p.rects[0].extent.height;
        XrPosef space;
        if (p.area > base.area && in.space(p.layer->space, nullptr, &space)) base = p;
    }

    // The eyes the picture is of.
    if (base.layer) {
        XrPosef space;
        XrPosef views[2];
        in.space(base.layer->space, nullptr, &space);
        for (int eye = 0; eye < 2; ++eye) {
            const XrCompositionLayerProjectionView& view = base.layer->views[eye];
            views[eye] = plan.eyes[eye].pose = compose(space, normal(view.pose));
            XrFovf& fov = plan.eyes[eye].fov = view.fov;
            if (fov.angleLeft > fov.angleRight) std::swap(fov.angleLeft, fov.angleRight);
            if (fov.angleDown > fov.angleUp) std::swap(fov.angleDown, fov.angleUp);
        }
        plan.head = head_of(views, in.eye_in_head);
    } else {
        const XrPosef views[2] = {in.predicted[0].pose, in.predicted[1].pose};
        for (int eye = 0; eye < 2; ++eye) plan.eyes[eye].pose = views[eye], plan.eyes[eye].fov = in.predicted[eye].fov;
        plan.head = head_of(views, in.eye_in_head);
    }

    // The size of the picture: the application's, unless its projection is only
    // a backdrop for other layers.
    const uint32_t most_wide = std::min(in.config.max_eye_width ? in.config.max_eye_width : in.max_size, in.max_size / 2);
    const uint32_t most_high = std::min(in.config.max_eye_height ? in.config.max_eye_height : in.max_size, in.max_size);
    const auto extent = [&](int eye) { return base.rects[eye].extent; };
    const bool full = base.layer && static_cast<uint32_t>(extent(0).width) * 2 >= in.config.eye_width && static_cast<uint32_t>(extent(0).height) * 2 >= in.config.eye_height;
    plan.width = std::min(full ? static_cast<uint32_t>(extent(0).width) : in.config.eye_width, most_wide);
    plan.height = std::min(full ? static_cast<uint32_t>(extent(0).height) : in.config.eye_height, most_high);
    if (!full) plan.width = std::max(plan.width & ~1u, 2u), plan.height = std::max(plan.height & ~1u, 2u);  // video codecs want even sizes

    // One projection and nothing that changes it: its images are the picture.
    if (full && shown.size() == 1) {
        const xrlayers::LayerOptions options = xrlayers::layer_options(*in.layers[shown[0]]);
        // Premultiplied colours over nothing are the colours.
        bool plain = !options.flip && !options.coloured && !options.other_blend && options.source == XR_BLEND_FACTOR_ONE_FB;
        bool direct = true, waiting = false;
        for (int eye = 0; eye < 2; ++eye) {
            const ChainView& chain = *base.chains[eye];
            plain &= chain.bits != 0 && chain.bits == base.chains[0]->bits && (in.config.formats & 1u << chain.bits) != 0 && upright(base.layer->views[eye].fov) &&
                     static_cast<uint32_t>(extent(eye).width) == plan.width && static_cast<uint32_t>(extent(eye).height) == plan.height;
            direct &= chain.shared != ChainView::Shared::No && base.layer->views[eye].subImage.imageArrayIndex == 0;
            waiting |= chain.shared == ChainView::Shared::Waiting;
            plan.eyes[eye].chain = &chain;
            plan.eyes[eye].layer = base.layer->views[eye].subImage.imageArrayIndex;
            plan.eyes[eye].rect = base.rects[eye];
        }
        if (plain && direct) {
            plan.kind = waiting ? Plan::Kind::Nothing : Plan::Kind::Direct;
            return plan;
        }
        if (plain) {
            plan.kind = Plan::Kind::Compose;
            plan.copy = true;
            return plan;
        }
    }

    plan.kind = Plan::Kind::Compose;
    for (const uint32_t i : shown) {
        const XrCompositionLayerBaseHeader& layer = *in.layers[i];
        XrPosef space;
        if (!in.space(layer.space, &plan.head, &space)) {
            note(i, "its space is nowhere");
            continue;
        }
        const XrPosef stage_in_space = inverse(space);
        for (uint32_t eye = 0; eye < 2; ++eye) {
            XrView view{};
            view.pose = compose(stage_in_space, plan.eyes[eye].pose);
            view.fov = plan.eyes[eye].fov;
            LayerImage image;
            std::optional<ShaderLayer> shader = xrlayers::shape_layer(layer, eye, view, &image);
            if (!shader) continue;  // of the other eye, or of no size
            const ChainView* chain = in.chain(image.swapchain);
            const char* wrong = nullptr;
            if (!chain || !chain->color) wrong = "no colour swapchain";
            else if (!chain->drawable) wrong = "no image was released";
            else if (image.face_count != chain->faces || image.array_index + image.face_count > chain->layers * chain->faces) wrong = "no such array layer";
            else if (image.face_count == 1 && !inside(whole(image.rect, *chain), *chain)) wrong = "a rectangle outside of its image";
            if (wrong) {
                note(i, wrong);
                break;
            }
            if (image.face_count == 1) xrlayers::set_rect(&*shader, image.rect, chain->width, chain->height);
            plan.draws.push_back({eye, chain, *shader});
        }
    }
    return plan;
}

}  // namespace axrb::hle::rincast
