// Host test of the OpenXR helpers (src/hle/xr/xr_frame.h): the xrEndFrame rewrite
// that keeps emulated space-warp data from the PC runtime, which extensions
// are emulated for an instance, and the free-running frame clock's arithmetic.

#include "hle/xr/xr_frame.h"
#include "hle/xr/reference_spaces.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>

namespace {

size_t g_allocations = 0;

int g_failures = 0;
void check(bool ok, const char* what, int line) {
    if (ok) return;
    ++g_failures;
    std::printf("FAIL line %d: %s\n", line, what);
}
#define CHECK(x) check((x), #x, __LINE__)

}  // namespace

void* operator new(size_t size) {
    ++g_allocations;
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

namespace {

using namespace axrb::hle::xrframe;

constexpr XrStructureType kDrop = XR_TYPE_COMPOSITION_LAYER_SPACE_WARP_INFO_FB;
// A structure type this code has no size for.
constexpr XrStructureType kUnknown = static_cast<XrStructureType>(1999999001);
struct Unknown {
    XrStructureType type = kUnknown;
    const void* next = nullptr;
    uint64_t payload[5] = {1, 2, 3, 4, 5};
};

int count(const void* chain, XrStructureType type) {
    int n = 0;
    for (auto* s = static_cast<const XrBaseInStructure*>(chain); s; s = s->next) n += s->type == type;
    return n;
}
int length(const void* chain) {
    int n = 0;
    for (auto* s = static_cast<const XrBaseInStructure*>(chain); s; s = s->next) ++n;
    return n;
}

// Two projection layers and a quad, with the chains games submit:
//   layer 0, view 0: space warp
//   layer 0, view 1: depth -> space warp
//   quad
//   layer 2, view 0: space warp -> depth
//   layer 2, view 1: unknown -> space warp -> depth   (the unknown one cannot be copied)
//   layer 3 (projection without space warp): depth
struct Frame {
    XrCompositionLayerSpaceWarpInfoFB warp[4];
    XrCompositionLayerDepthInfoKHR depth[4];
    Unknown unknown;
    XrCompositionLayerProjectionView views0[2], views2[2], views3[1];
    XrCompositionLayerProjection layer0, layer2, layer3;
    XrCompositionLayerQuad quad;
    const XrCompositionLayerBaseHeader* layers[4];
    XrFrameEndInfo info;

    Frame() {
        std::memset(static_cast<void*>(this), 0, sizeof *this);
        unknown = Unknown();
        for (auto& w : warp) w.type = kDrop;
        for (int i = 0; i < 4; ++i) {
            depth[i].type = XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR;
            depth[i].minDepth = 0.25f * static_cast<float>(i);
            depth[i].nearZ = 0.1f;
        }
        for (auto* v : {&views0[0], &views0[1], &views2[0], &views2[1], &views3[0]}) {
            v->type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
            v->pose.orientation.w = 1.0f;
        }
        views0[0].next = &warp[0];
        views0[1].next = &depth[0];
        depth[0].next = &warp[1];
        views2[0].next = &warp[2];
        warp[2].next = &depth[1];
        views2[1].next = &unknown;
        unknown.next = &warp[3];
        warp[3].next = &depth[2];
        views3[0].next = &depth[3];
        auto projection = [](XrCompositionLayerProjection& l, XrCompositionLayerProjectionView* views, uint32_t n) {
            l.type = XR_TYPE_COMPOSITION_LAYER_PROJECTION;
            l.viewCount = n;
            l.views = views;
            l.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        };
        projection(layer0, views0, 2);
        projection(layer2, views2, 2);
        projection(layer3, views3, 1);
        quad.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
        layers[0] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer0);
        layers[1] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad);
        layers[2] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer2);
        layers[3] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer3);
        info.type = XR_TYPE_FRAME_END_INFO;
        info.displayTime = 123456789;
        info.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        info.layerCount = 4;
        info.layers = layers;
    }
};

// Byte for byte (with the padding), for memcmp. The pointers keep pointing into `from`.
void copy(Frame& to, const Frame& from) { std::memcpy(static_cast<void*>(&to), &from, sizeof to); }

void test_end_frame() {
    EndFrameRewrite rewrite;
    CHECK(rewrite.prepare(nullptr, kDrop) == nullptr);

    // Nothing to drop: the guest's own frame, untouched and uncopied.
    {
        Frame f;
        f.views0[0].next = nullptr;
        f.depth[0].next = nullptr;
        f.views2[0].next = &f.depth[1];
        f.unknown.next = &f.depth[2];
        CHECK(rewrite.prepare(&f.info, kDrop) == &f.info);
        CHECK(rewrite.omitted() == 0);
        XrFrameEndInfo none = f.info;
        none.layerCount = 0;
        CHECK(rewrite.prepare(&none, kDrop) == &none);
        none = f.info;
        none.layers = nullptr;
        CHECK(rewrite.prepare(&none, kDrop) == &none);
    }

    // The guest's frame is const: whatever is submitted, not a byte of it changes.
    Frame f;
    Frame before;
    copy(before, f);

    const XrFrameEndInfo* host = rewrite.prepare(&f.info, kDrop);
    CHECK(host != &f.info);
    CHECK(host->type == XR_TYPE_FRAME_END_INFO && host->displayTime == f.info.displayTime &&
          host->environmentBlendMode == f.info.environmentBlendMode && host->layerCount == 4 && host->next == f.info.next);
    CHECK(std::memcmp(&f, &before, sizeof f) == 0);
    // The structure of unknown type in front of a space warp one cannot be
    // copied: it is left out of the host's chain, and that is reported.
    CHECK(rewrite.omitted() == 1);

    // Layers without space warp are passed as they are, in their place.
    CHECK(host->layers[1] == f.layers[1]);
    CHECK(host->layers[3] == f.layers[3]);
    CHECK(host->layers[0] != f.layers[0] && host->layers[2] != f.layers[2]);

    auto* l0 = reinterpret_cast<const XrCompositionLayerProjection*>(host->layers[0]);
    CHECK(l0->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION && l0->viewCount == 2 && l0->layerFlags == f.layer0.layerFlags &&
          l0->space == f.layer0.space);
    CHECK(l0->views != f.views0);
    CHECK(l0->views[0].next == nullptr);
    CHECK(l0->views[0].pose.orientation.w == 1.0f);
    // depth -> space warp: the depth info is a copy that ends the chain.
    auto* d0 = static_cast<const XrCompositionLayerDepthInfoKHR*>(l0->views[1].next);
    CHECK(d0 && d0 != &f.depth[0] && d0->type == XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR && d0->next == nullptr &&
          d0->nearZ == 0.1f && d0->minDepth == f.depth[0].minDepth);

    auto* l2 = reinterpret_cast<const XrCompositionLayerProjection*>(host->layers[2]);
    // space warp -> depth: the guest's depth info is shared, nothing in front of it is copied.
    CHECK(l2->views[0].next == &f.depth[1]);
    // unknown -> space warp -> depth: the depth info is kept (the guest's own), the unknown one is not passed.
    CHECK(l2->views[1].next == &f.depth[2]);
    CHECK(f.views2[1].next == &f.unknown && f.unknown.next == &f.warp[3]);
    for (uint32_t i = 0; i < host->layerCount; ++i) {
        if (host->layers[i]->type != XR_TYPE_COMPOSITION_LAYER_PROJECTION) continue;
        auto* l = reinterpret_cast<const XrCompositionLayerProjection*>(host->layers[i]);
        for (uint32_t v = 0; v < l->viewCount; ++v) CHECK(count(l->views[v].next, kDrop) == 0 && count(l->views[v].next, kUnknown) == 0);
    }
    CHECK(length(l0->views[1].next) == 1 && length(l2->views[0].next) == 1 && length(l2->views[1].next) == 1);

    // Frame after frame: the storage is reused, the guest's frame stays as it is.
    const size_t allocations = g_allocations;
    for (int i = 0; i < 100; ++i) {
        const XrFrameEndInfo* again = rewrite.prepare(&f.info, kDrop);
        CHECK(again != &f.info && again->layerCount == 4 && rewrite.omitted() == 1);
    }
    CHECK(g_allocations == allocations);
    CHECK(std::memcmp(&f, &before, sizeof f) == 0);
    // The count is of the last prepare() only.
    rewrite.prepare(nullptr, kDrop);
    CHECK(rewrite.omitted() == 0);

    // Unknown structures around recognized ones:
    // depth -> unknown -> warp -> unknown -> depth. The depth info in front is
    // copied, the unknown one in front is omitted; behind the last space warp
    // the chain is the guest's, whatever it holds.
    {
        Frame g;
        Unknown behind;
        g.info.layerCount = 1;
        g.layer0.viewCount = 1;
        g.views0[0].next = &g.depth[0];
        g.depth[0].next = &g.unknown;
        g.unknown.next = &g.warp[0];
        g.warp[0].next = &behind;
        behind.next = &g.depth[1];
        g.depth[1].next = nullptr;
        Frame saved;
        copy(saved, g);
        const Unknown behind_saved = behind;
        const XrFrameEndInfo* h = rewrite.prepare(&g.info, kDrop);
        auto* l = reinterpret_cast<const XrCompositionLayerProjection*>(h->layers[0]);
        auto* first = static_cast<const XrCompositionLayerDepthInfoKHR*>(l->views[0].next);
        CHECK(first && first != &g.depth[0] && first->type == XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR &&
              first->minDepth == g.depth[0].minDepth);
        CHECK(first->next == &behind);
        CHECK(length(l->views[0].next) == 3 && count(l->views[0].next, kDrop) == 0 && count(l->views[0].next, kUnknown) == 1 &&
              count(l->views[0].next, XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR) == 2);
        CHECK(rewrite.omitted() == 1);
        CHECK(std::memcmp(&g, &saved, sizeof g) == 0);
        CHECK(std::memcmp(&behind, &behind_saved, sizeof behind) == 0);
    }

    // Only unknown structures in front, in both views: an empty chain for the host.
    {
        Frame g;
        Unknown second;
        g.info.layerCount = 1;
        g.views0[0].next = &g.unknown;
        g.unknown.next = &g.warp[0];
        g.warp[0].next = nullptr;
        g.views0[1].next = &second;
        second.next = &g.warp[1];
        g.warp[1].next = nullptr;
        Frame saved;
        copy(saved, g);
        const XrFrameEndInfo* h = rewrite.prepare(&g.info, kDrop);
        auto* l = reinterpret_cast<const XrCompositionLayerProjection*>(h->layers[0]);
        CHECK(l->views[0].next == nullptr && l->views[1].next == nullptr);
        CHECK(rewrite.omitted() == 2);
        CHECK(std::memcmp(&g, &saved, sizeof g) == 0 && second.next == &g.warp[1]);
    }

    // Several dropped structures and copies in one chain:
    // depth -> warp -> depth -> warp -> depth.
    {
        Frame g;
        g.info.layerCount = 1;
        g.layer0.viewCount = 1;
        g.views0[0].next = &g.depth[0];
        g.depth[0].next = &g.warp[0];
        g.warp[0].next = &g.depth[1];
        g.depth[1].next = &g.warp[1];
        g.warp[1].next = &g.depth[2];
        g.depth[2].next = nullptr;
        Frame saved;
        copy(saved, g);
        const XrFrameEndInfo* h = rewrite.prepare(&g.info, kDrop);
        auto* l = reinterpret_cast<const XrCompositionLayerProjection*>(h->layers[0]);
        const void* chain = l->views[0].next;
        CHECK(length(chain) == 3 && count(chain, kDrop) == 0 && count(chain, XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR) == 3);
        auto* first = static_cast<const XrCompositionLayerDepthInfoKHR*>(chain);
        auto* second = static_cast<const XrCompositionLayerDepthInfoKHR*>(first->next);
        CHECK(first != &g.depth[0] && second != &g.depth[1] && second->next == &g.depth[2]);
        CHECK(first->minDepth == g.depth[0].minDepth && second->minDepth == g.depth[1].minDepth);
        CHECK(rewrite.omitted() == 0);
        CHECK(std::memcmp(&g, &saved, sizeof g) == 0);
    }

    // A projection layer without views, and a null layer, are passed through.
    {
        Frame g;
        g.layer3.viewCount = 0;
        g.layer3.views = nullptr;
        g.layers[1] = nullptr;
        const XrFrameEndInfo* h = rewrite.prepare(&g.info, kDrop);
        CHECK(h != &g.info && h->layers[1] == nullptr && h->layers[3] == g.layers[3]);
    }
}

// What xrCreateInstance does with the extensions a game enables (libopenxr.cpp):
// the emulation of one call, which becomes the instance's only on success.
struct Host {
    std::initializer_list<const char*> extensions;
    bool operator()(const char* name) const {
        for (const char* e : extensions)
            if (std::strcmp(e, name) == 0) return true;
        return false;
    }
};
Emulation enable(const Host& host, const EmulationOffer& offer, std::initializer_list<const char*> names, int* emulated = nullptr) {
    Emulation e;
    int n = 0;
    for (const char* name : names) n += enable_emulated(name, host, offer, &e);
    if (emulated) *emulated = n;
    return e;
}
// What xrEnumerateInstanceExtensionProperties adds to the host's list.
int listed(const Host& host, const EmulationOffer& offer, const char* name) {
    int n = 0;
    for (const auto& e : kEmulatedExtensions)
        if (emulated_extension(e.name, host, offer) == &e) n += std::strcmp(e.name, name) == 0;
    return n;
}

void test_emulation() {
    const char* const kFoveation = "XR_FB_foveation";
    const char* const kConfiguration = "XR_FB_foveation_configuration";
    const char* const kUpdate = "XR_FB_swapchain_update_state";
    const char* const kWarp = "XR_FB_space_warp";
    const char* const kResolution = "XR_META_recommended_layer_resolution";
    const EmulationOffer all;
    const Host steamvr{{"XR_KHR_vulkan_enable2", "XR_KHR_composition_layer_depth"}};

    // A PC runtime with none of them: all are listed, once each, and emulated when enabled.
    for (const char* name : {kFoveation, kConfiguration, kUpdate, kWarp, kResolution}) CHECK(listed(steamvr, all, name) == 1);
    int n = 0;
    Emulation e = enable(steamvr, all, {"XR_KHR_vulkan_enable2", kFoveation, kConfiguration, kUpdate, kWarp, kResolution}, &n);
    CHECK(n == 5);  // not passed to the host; XR_KHR_vulkan_enable2 is
    CHECK(e.foveation && e.swapchain_update && e.space_warp && e.recommended_resolution);

    // Only what the game enables is emulated: a new Emulation per call, nothing carried over.
    e = enable(steamvr, all, {"XR_KHR_vulkan_enable2"}, &n);
    CHECK(n == 0 && !e.foveation && !e.swapchain_update && !e.space_warp && !e.recommended_resolution);
    e = enable(steamvr, all, {kResolution}, &n);
    CHECK(n == 1 && e.recommended_resolution && !e.foveation && !e.swapchain_update && !e.space_warp);
    e = enable(steamvr, all, {kConfiguration}, &n);  // accepted, nothing to emulate
    CHECK(n == 1 && !e.foveation && !e.swapchain_update && !e.space_warp && !e.recommended_resolution);

    // A PC runtime that has an extension: its own is used (listed by the host, enabled in the host).
    const Host meta{{"XR_FB_foveation", "XR_FB_swapchain_update_state", "XR_META_recommended_layer_resolution"}};
    CHECK(listed(meta, all, kResolution) == 0 && listed(meta, all, kFoveation) == 0 && listed(meta, all, kUpdate) == 0);
    CHECK(listed(meta, all, kWarp) == 1 && listed(meta, all, kConfiguration) == 1);
    e = enable(meta, all, {kFoveation, kConfiguration, kUpdate, kWarp, kResolution}, &n);
    CHECK(n == 2 && e.space_warp && !e.foveation && !e.swapchain_update && !e.recommended_resolution);
    CHECK(emulated_extension(kResolution, meta, all) == nullptr);

    // Turned off: not listed, and not emulated for a game that enables it anyway.
    EmulationOffer off;
    off.space_warp = false;
    off.recommended_resolution = false;
    CHECK(listed(steamvr, off, kWarp) == 0 && listed(steamvr, off, kResolution) == 0 && listed(steamvr, off, kFoveation) == 1);
    e = enable(steamvr, off, {kFoveation, kWarp, kResolution}, &n);
    CHECK(n == 1 && e.foveation && !e.space_warp && !e.recommended_resolution);

    CHECK(emulated_extension(nullptr, steamvr, all) == nullptr);
    CHECK(emulated_extension("XR_KHR_vulkan_enable2", steamvr, all) == nullptr);
    CHECK(emulated_extension("XR_FB_foveation_vulkan", steamvr, all) == nullptr);  // a prefix is not a match
    const EmulatedExtension* entry = emulated_extension(kResolution, steamvr, all);
    CHECK(entry && entry->version == XR_META_recommended_layer_resolution_SPEC_VERSION && std::strcmp(entry->name, kResolution) == 0);

    // xrGetInstanceProcAddr: a command exists as its extension does for the instance.
    const Emulation none;  // no instance, another instance, or after xrDestroyInstance
    for (const char* name : {"xrCreateFoveationProfileFB", "xrDestroyFoveationProfileFB", "xrUpdateSwapchainFB", "xrGetSwapchainStateFB",
                             "xrGetRecommendedLayerResolutionMETA"})
        CHECK(emulated_command(name, none) == CommandSource::Host);
    CHECK(emulated_command("xrEndFrame", none) == CommandSource::Other);
    CHECK(emulated_command("xrCreateInstance", none) == CommandSource::Other);
    Emulation resolution;
    resolution.recommended_resolution = true;
    CHECK(emulated_command("xrGetRecommendedLayerResolutionMETA", resolution) == CommandSource::Emulated);
    CHECK(emulated_command("xrCreateFoveationProfileFB", resolution) == CommandSource::Host);
    CHECK(emulated_command("xrUpdateSwapchainFB", resolution) == CommandSource::Host);
    Emulation foveation;
    foveation.foveation = true;
    CHECK(emulated_command("xrCreateFoveationProfileFB", foveation) == CommandSource::Emulated);
    CHECK(emulated_command("xrDestroyFoveationProfileFB", foveation) == CommandSource::Emulated);
    CHECK(emulated_command("xrUpdateSwapchainFB", foveation) == CommandSource::Emulated);
    CHECK(emulated_command("xrGetSwapchainStateFB", foveation) == CommandSource::Emulated);
    CHECK(emulated_command("xrGetRecommendedLayerResolutionMETA", foveation) == CommandSource::Host);
    Emulation update;
    update.swapchain_update = true;
    CHECK(emulated_command("xrUpdateSwapchainFB", update) == CommandSource::Emulated);
    CHECK(emulated_command("xrGetSwapchainStateFB", update) == CommandSource::Emulated);
    CHECK(emulated_command("xrCreateFoveationProfileFB", update) == CommandSource::Host);
    Emulation warp;
    warp.space_warp = true;  // has no commands
    CHECK(emulated_command("xrGetRecommendedLayerResolutionMETA", warp) == CommandSource::Host);
    // Every command that is listed with an emulated extension is found when all are on.
    e = enable(steamvr, all, {kFoveation, kUpdate, kWarp, kResolution});
    for (const char* name : {"xrCreateFoveationProfileFB", "xrDestroyFoveationProfileFB", "xrUpdateSwapchainFB", "xrGetSwapchainStateFB",
                             "xrGetRecommendedLayerResolutionMETA"})
        CHECK(emulated_command(name, e) == CommandSource::Emulated);
}

// The extensions of meta_extensions.h, and the ones whose feature is absent.
void test_meta_extensions() {
    const EmulationOffer all;
    const Host bare{{"XR_KHR_vulkan_enable2"}};
    for (const char* name : {"XR_FB_haptic_pcm", "XR_FB_haptic_amplitude_envelope", "XR_FB_color_space", "XR_FB_display_refresh_rate",
                             "XR_EXT_performance_settings", "XR_EXT_hand_tracking", "XR_FB_passthrough"})
        CHECK(listed(bare, all, name) == 1);
    // Aiming needs hands: only where the PC's runtime tracks them.
    CHECK(listed(bare, all, "XR_FB_hand_tracking_aim") == 0);
    const Host hands{{"XR_EXT_hand_tracking"}};
    CHECK(listed(hands, all, "XR_FB_hand_tracking_aim") == 1 && listed(hands, all, "XR_EXT_hand_tracking") == 0);
    CHECK(emulated_command("xrCreateHandTrackerEXT", enable(hands, all, {"XR_EXT_hand_tracking", "XR_FB_hand_tracking_aim"})) == CommandSource::Host);

    EmulationOffer off;
    off.absent_features = false;
    CHECK(listed(bare, off, "XR_EXT_hand_tracking") == 0 && listed(bare, off, "XR_FB_passthrough") == 0 && listed(bare, off, "XR_FB_haptic_pcm") == 1);

    const Emulation e = enable(bare, all, {"XR_FB_passthrough", "XR_FB_haptic_pcm"});
    CHECK(e.no_passthrough && e.haptic_pcm && !e.no_hands && !e.haptic_envelope);
    CHECK(emulated_command("xrCreatePassthroughFB", e) == CommandSource::Emulated && emulated_command("xrGetDeviceSampleRateFB", e) == CommandSource::Emulated);
    CHECK(emulated_command("xrCreateHandTrackerEXT", e) == CommandSource::Host && emulated_command("xrSetColorSpaceFB", e) == CommandSource::Host);

    // Mixed reality, for apps that ask for it, and all of it from one side.
    CHECK(listed(bare, all, "XR_FB_spatial_entity") == 0 && listed(bare, all, "XR_FB_triangle_mesh") == 0);
    EmulationOffer mixed;
    mixed.passthrough = mixed.anchors = true;
    for (const char* name : {"XR_FB_passthrough", "XR_FB_triangle_mesh", "XR_FB_spatial_entity", "XR_FB_scene", "XR_META_spatial_entity_discovery"})
        CHECK(listed(bare, mixed, name) == 1);
    const Emulation m = enable(bare, mixed, {"XR_FB_passthrough", "XR_FB_spatial_entity_query"});
    CHECK(m.passthrough && !m.no_passthrough && m.anchors && !m.layer_resumed);
    CHECK(emulated_command("xrCreatePassthroughFB", m) == CommandSource::Emulated && emulated_command("xrQuerySpacesFB", m) == CommandSource::Emulated);
    CHECK(emulated_command("xrQuerySpacesFB", e) == CommandSource::Host && emulated_command("xrPollEvent", m) == CommandSource::Other);
    const Host own{{"XR_FB_passthrough", "XR_FB_spatial_entity"}};
    CHECK(listed(own, mixed, "XR_FB_triangle_mesh") == 0 && listed(own, mixed, "XR_FB_scene") == 0 && listed(own, mixed, "XR_FB_passthrough") == 0);
    CHECK(emulated_command("xrCreatePassthroughFB", enable(own, mixed, {"XR_FB_passthrough"})) == CommandSource::Host);

    // One word carries the whole of it.
    uint64_t seen = 0;
    for (const EmulatedExtension& x : kEmulatedExtensions) {
        if (!x.flag || (seen & emulation_bit(x.flag))) continue;
        Emulation one;
        one.*x.flag = true;
        const uint64_t bits = emulation_bits(one);
        CHECK(bits && !(bits & (bits - 1)) && !(bits & seen));
        seen |= bits;
        CHECK(emulation_bits(emulation_from_bits(bits)) == bits && emulation_from_bits(bits).*x.flag);
    }
    CHECK(emulation_bits({}) == 0 && emulation_bits(emulation_from_bits(~0ull)) == seen);
}

void test_recommended_resolution() {
    XrCompositionLayerProjection layer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    XrRecommendedLayerResolutionGetInfoMETA info{XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_GET_INFO_META};
    info.layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer);
    info.predictedDisplayTime = 1234;
    int chained = 7;
    XrRecommendedLayerResolutionMETA out{XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_META};
    out.next = &chained;
    out.recommendedImageDimensions = {2064, 2208};  // what the game renders at: must not come back as a recommendation
    out.isValid = XR_TRUE;
    const XrRecommendedLayerResolutionGetInfoMETA info_before = info;
    CHECK(no_recommended_layer_resolution(&info, &out) == XR_SUCCESS);
    CHECK(out.isValid == XR_FALSE);
    CHECK(out.recommendedImageDimensions.width == 0 && out.recommendedImageDimensions.height == 0);
    CHECK(out.type == XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_META && out.next == &chained);
    CHECK(std::memcmp(&info, &info_before, sizeof info) == 0);
    // The same answer every frame.
    for (int i = 0; i < 3; ++i) {
        info.predictedDisplayTime += 13888888;
        CHECK(no_recommended_layer_resolution(&info, &out) == XR_SUCCESS && out.isValid == XR_FALSE);
    }

    // Invalid calls fail and write nothing.
    XrRecommendedLayerResolutionMETA untouched{XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_META};
    untouched.recommendedImageDimensions = {11, 22};
    untouched.isValid = XR_TRUE;
    CHECK(no_recommended_layer_resolution(nullptr, &untouched) == XR_ERROR_VALIDATION_FAILURE);
    CHECK(no_recommended_layer_resolution(&info, nullptr) == XR_ERROR_VALIDATION_FAILURE);
    XrRecommendedLayerResolutionGetInfoMETA wrong = info;
    wrong.type = XR_TYPE_FRAME_END_INFO;
    CHECK(no_recommended_layer_resolution(&wrong, &untouched) == XR_ERROR_VALIDATION_FAILURE);
    untouched.type = XR_TYPE_UNKNOWN;
    CHECK(no_recommended_layer_resolution(&info, &untouched) == XR_ERROR_VALIDATION_FAILURE);
    CHECK(untouched.isValid == XR_TRUE && untouched.recommendedImageDimensions.width == 11 &&
          untouched.recommendedImageDimensions.height == 22);
}

void test_clock() {
    constexpr int64_t maximum = std::numeric_limits<int64_t>::max();
    constexpr int64_t f = 10000000;  // the usual performance-counter frequency
    CHECK(timespec_to_counter(0, 0, f) == 0);
    CHECK(timespec_to_counter(1, 500000000, f) == 15000000);
    CHECK(timespec_to_counter(3, 100, f) == 30000001);
    // 30 years of uptime: seconds * 1e9 * frequency / 1e9 the naive way wraps.
    CHECK(timespec_to_counter(946080000, 999999999, f) == 946080000LL * f + 9999999);
    CHECK(timespec_to_counter(1, 2000000000, f) == 3 * f);    // not normalized
    CHECK(timespec_to_counter(2, -500000000, f) == 15000000); // not normalized
    CHECK(timespec_to_counter(-1, 0, f) == 0);
    CHECK(timespec_to_counter(0, -1, f) == 0);
    CHECK(timespec_to_counter(maximum, 999999999, f) == maximum);
    CHECK(timespec_to_counter(maximum, maximum, f) == maximum);
    CHECK(timespec_to_counter(5, 5, 0) == 0);

    int64_t s = -1, ns = -1;
    counter_to_timespec(15000000, f, &s, &ns);
    CHECK(s == 1 && ns == 500000000);
    counter_to_timespec(946080000LL * f + 9999999, f, &s, &ns);
    CHECK(s == 946080000 && ns == 999999900);
    counter_to_timespec(maximum, f, &s, &ns);
    CHECK(s == maximum / f && ns >= 0 && ns < kNanosecondsPerSecond);
    counter_to_timespec(-1, f, &s, &ns);
    CHECK(s == -1 && ns == 999999900);
    counter_to_timespec(7, 0, &s, &ns);
    CHECK(s == 0 && ns == 0);
    // Round trips, also at frequencies that do not divide a second.
    for (int64_t frequency : {10000000LL, 24000000LL, 3579545LL, 2999999999LL}) {
        for (int64_t counter : {0LL, 1LL, 999LL, 123456789012LL, 86400LL * 365 * frequency + 12345}) {
            counter_to_timespec(counter, frequency, &s, &ns);
            CHECK(ns >= 0 && ns < kNanosecondsPerSecond);
            const int64_t back = timespec_to_counter(s, ns, frequency);
            // To the nanosecond: a tick, or the ticks of a nanosecond above 1 GHz.
            CHECK(back <= counter && counter - back <= frequency / kNanosecondsPerSecond + 1);
        }
    }

    // A day of uptime at 10 MHz: counter * 1e9 is 8.64e20, far past 64 bits.
    CHECK(counter_to_nanoseconds(864000000000LL, f) == 86400LL * 1000000000);
    CHECK(counter_to_nanoseconds(1, f) == 100);
    CHECK(counter_to_nanoseconds(maximum, 1) == maximum);
    CHECK(counter_to_nanoseconds(-5, f) == 0);
    CHECK(counter_to_timer_units(138888, f) == 138888);
    CHECK(counter_to_timer_units(24000000, 24000000) == 10000000);
    CHECK(counter_to_timer_units(1, 3000000000LL) == 0);

    CHECK(freerun_rate_valid(72.0) && freerun_rate_valid(0.5));
    CHECK(!freerun_rate_valid(0.0) && !freerun_rate_valid(-90.0));
    CHECK(!freerun_rate_valid(std::numeric_limits<double>::infinity()));
    CHECK(!freerun_rate_valid(std::numeric_limits<double>::quiet_NaN()));
    CHECK(freerun_period(f, 72.0) == 138888);
    CHECK(freerun_period(f, 1e12) == 1);                    // faster than the counter
    CHECK(freerun_period(f, 1e-12) == 86400LL * f);         // slower than a frame a day
    CHECK(freerun_period(f, 0.0) == 1 && freerun_period(0, 72.0) == 1);
    CHECK(freerun_period_nanoseconds(72.0) == 13888888);
    CHECK(freerun_period_nanoseconds(1e12) == 1);
    CHECK(freerun_period_nanoseconds(1e-12) == 86400LL * 1000000000);

    // Pacing: one period per frame while the game keeps up.
    int64_t next = 0;
    CHECK(freerun_advance(&next, 1000, 100) == 1100);
    CHECK(freerun_advance(&next, 1050, 100) == 1200);
    CHECK(freerun_advance(&next, 1290, 100) == 1300);  // late by less than a period: still on the grid
    CHECK(freerun_advance(&next, 5000, 100) == 5100);  // fell behind: no burst
    next = maximum - 10;
    CHECK(freerun_advance(&next, maximum - 20, 100) == maximum);
}

}  // namespace

static void test_reference_spaces() {
    axrb::hle::xrframe::ReferenceSpaces spaces;
    auto first = reinterpret_cast<XrSession>(1);
    auto second = reinterpret_cast<XrSession>(2);
    auto old = reinterpret_cast<XrSpace>(3);
    auto action = reinterpret_cast<XrSpace>(4);
    std::vector<XrSpace> destroyed;
    auto destroy = [&](XrSpace s) { destroyed.push_back(s); return XR_SUCCESS; };
    spaces.add(first, old);
    CHECK(spaces.retire(old, destroy) == XR_SUCCESS);
    CHECK(spaces.retire(old, destroy) == XR_ERROR_HANDLE_INVALID);
    spaces.submitted(second, destroy);
    spaces.submitted(first, destroy);
    CHECK(destroyed.empty());
    CHECK(spaces.retire(action, destroy) == XR_SUCCESS);
    CHECK(destroyed.size() == 1 && destroyed[0] == action);
    spaces.submitted(first, destroy);
    CHECK(destroyed.size() == 2 && destroyed[1] == old);
    for (uintptr_t n = 10; n < 75; ++n) {
        auto space = reinterpret_cast<XrSpace>(n);
        spaces.add(first, space);
        CHECK(spaces.retire(space, destroy) == XR_SUCCESS);
    }
    CHECK(destroyed.size() == 3 && destroyed.back() == reinterpret_cast<XrSpace>(10));
    spaces.forget(first);
    spaces.submitted(first, destroy);
    spaces.submitted(first, destroy);
    CHECK(destroyed.size() == 3);
}

int main() {
    test_reference_spaces();
    using namespace axrb::hle::xrframe;
    CHECK(floor_lift(nullptr) == 0);
    for (auto bad : {"", "nan", "inf", "0.9m", "-1", "1.61"}) CHECK(floor_lift(bad) == 0);
    XrReferenceSpaceCreateInfo space{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    space.poseInReferenceSpace.position.y = 0.25f;
    for (auto type : {XR_REFERENCE_SPACE_TYPE_STAGE, XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR,
                      XR_REFERENCE_SPACE_TYPE_LOCAL, XR_REFERENCE_SPACE_TYPE_VIEW}) {
        space.referenceSpaceType = type;
        auto shifted = adjust_floor(space, floor_lift("0.9"));
        bool floor = type == XR_REFERENCE_SPACE_TYPE_STAGE || type == XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR;
        CHECK(std::fabs(shifted.poseInReferenceSpace.position.y - (floor ? -0.65f : 0.25f)) < 0.0001f);
        CHECK(adjust_floor(space, 0).poseInReferenceSpace.position.y == 0.25f);
    }
    test_end_frame();
    test_emulation();
    test_meta_extensions();
    test_recommended_resolution();
    test_clock();
    if (g_failures) {
        std::printf("XR_FRAME_FAIL (%d)\n", g_failures);
        return 1;
    }
    std::puts("XR_FRAME_PASS");
    return 0;
}
