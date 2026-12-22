// Frame submission, frame timing and extension-emulation helpers of the HLE
// runtime's OpenXR loader (libopenxr.cpp), kept free of process state so
// tests/xr_frame.cpp can run them without an OpenXR runtime.

#pragma once

#include "../../time_math.h"

#include <openxr/openxr.h>

#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace axrb::hle::xrframe {

// Opt-in seated correction in metres. Reject malformed or excessive lifts.
inline float floor_lift(const char* setting) {
    if (!setting) return 0;
    char* end = nullptr;
    float lift = std::strtof(setting, &end);
    return end != setting && !*end && lift > 0 && lift <= 1.6f ? lift : 0;
}

inline XrReferenceSpaceCreateInfo adjust_floor(XrReferenceSpaceCreateInfo info, float lift) {
    if (info.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_STAGE ||
        info.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR)
        info.poseInReferenceSpace.position.y -= lift;
    return info;
}

// --- performance counter <-> timespec <-> nanoseconds ---------------------------------

constexpr int64_t kNanosecondsPerSecond = 1000000000;

// A CLOCK_MONOTONIC timespec as a performance-counter value. Saturates instead
// of wrapping; times before the counter's origin are 0.
inline int64_t timespec_to_counter(int64_t seconds, int64_t nanoseconds, int64_t frequency) {
    if (frequency <= 0) return 0;
    if (nanoseconds < 0 || nanoseconds >= kNanosecondsPerSecond) {
        // Not normalized: carry into the seconds (floor division).
        int64_t carry = nanoseconds / kNanosecondsPerSecond;
        nanoseconds %= kNanosecondsPerSecond;
        if (nanoseconds < 0) {
            nanoseconds += kNanosecondsPerSecond;
            --carry;
        }
        if (carry > 0 && seconds > std::numeric_limits<int64_t>::max() - carry) return std::numeric_limits<int64_t>::max();
        if (carry < 0 && seconds < std::numeric_limits<int64_t>::min() - carry) return 0;
        seconds += carry;
    }
    if (seconds < 0) return 0;
    return add_time(scale_time(seconds, frequency, 1), scale_time(nanoseconds, frequency, kNanosecondsPerSecond));
}

// A performance-counter value as a normalized timespec (0 <= nanoseconds < 1e9).
inline void counter_to_timespec(int64_t counter, int64_t frequency, int64_t* seconds, int64_t* nanoseconds) {
    if (frequency <= 0) {
        *seconds = *nanoseconds = 0;
        return;
    }
    int64_t whole = counter / frequency, rest = counter % frequency;
    if (rest < 0) {
        rest += frequency;
        --whole;
    }
    *seconds = whole;
    *nanoseconds = scale_time(rest, kNanosecondsPerSecond, frequency);
}

// A performance-counter value in nanoseconds: counter * 1e9 overflows 64 bits
// after 15 minutes of uptime at the usual 10 MHz.
inline int64_t counter_to_nanoseconds(int64_t counter, int64_t frequency) {
    return frequency > 0 ? scale_time(counter, kNanosecondsPerSecond, frequency) : 0;
}

// A performance-counter interval in the 100 ns units of waitable timers.
inline int64_t counter_to_timer_units(int64_t counter, int64_t frequency) {
    return frequency > 0 ? scale_time(counter, 10000000, frequency) : 0;
}

// Whether a requested free-running frame rate can be paced at all.
inline bool freerun_rate_valid(double hz) { return std::isfinite(hz) && hz > 0.0; }

// The frame period in performance-counter ticks: at least one tick, at most a day.
inline int64_t freerun_period(int64_t frequency, double hz) {
    if (frequency <= 0 || !freerun_rate_valid(hz)) return 1;
    const double ticks = static_cast<double>(frequency) / hz;
    const double day = static_cast<double>(frequency) * 86400.0;
    if (!(ticks >= 1.0)) return 1;
    return static_cast<int64_t>(ticks < day ? ticks : day);
}

// The frame period in nanoseconds, for XrFrameState::predictedDisplayPeriod.
inline int64_t freerun_period_nanoseconds(double hz) {
    if (!freerun_rate_valid(hz)) return 1;
    const double ns = 1e9 / hz;
    if (!(ns >= 1.0)) return 1;
    return static_cast<int64_t>(ns < 86400e9 ? ns : 86400e9);
}

// When the next free-running frame is due. `next` is the previous frame's due
// time (0 before the first). A game that fell more than a period behind
// restarts from now: no burst of frames to catch up.
inline int64_t freerun_advance(int64_t* next, int64_t now, int64_t period) {
    if (*next < now - period) *next = now;
    *next = add_time(*next, period);
    return *next;
}

// --- extensions implemented here when the PC's runtime lacks them -----------------------

// What is emulated for one instance. It is decided from the extensions a
// xrCreateInstance call enables and belongs to the instance that call created:
// a call that fails leaves nothing behind, and xrDestroyInstance ends it.
struct Emulation {
    bool foveation = false;               // XR_FB_foveation
    bool swapchain_update = false;        // XR_FB_swapchain_update_state
    bool space_warp = false;              // XR_FB_space_warp
    bool recommended_resolution = false;  // XR_META_recommended_layer_resolution
    bool haptic_envelope = false;         // XR_FB_haptic_amplitude_envelope
    bool haptic_pcm = false;              // XR_FB_haptic_pcm
    bool hand_aim = false;                // XR_FB_hand_tracking_aim
    bool hand_mesh = false;               // XR_FB_hand_tracking_mesh
    bool hand_capsules = false;           // XR_FB_hand_tracking_capsules
    bool hand_source = false;             // XR_EXT_hand_tracking_data_source
    bool color_space = false;             // XR_FB_color_space
    bool refresh_rate = false;            // XR_FB_display_refresh_rate
    bool performance = false;             // XR_EXT_performance_settings
    // Composition layers (layers.h): drawn here when the PC's runtime cannot show them.
    bool surfaces = false;                // XR_KHR_android_surface_swapchain
    bool layer_cylinder = false;          // XR_KHR_composition_layer_cylinder
    bool layer_equirect = false;          // XR_KHR_composition_layer_equirect
    bool layer_equirect2 = false;         // XR_KHR_composition_layer_equirect2
    bool layer_cube = false;              // XR_KHR_composition_layer_cube
    bool layer_colour = false;            // XR_KHR_composition_layer_color_scale_bias
    bool layer_blend = false;             // XR_FB_composition_layer_alpha_blend
    bool layer_flip = false;              // XR_FB_composition_layer_image_layout
    bool gles = false;                    // XR_KHR_opengl_es_enable, on XR_KHR_vulkan_enable
    // Extensions that exist while the system lacks what they are for.
    bool no_hands = false;                // XR_EXT_hand_tracking
    bool no_passthrough = false;          // XR_FB_passthrough
    // Mixed reality (mixed_reality.h), for apps that ask for it.
    bool passthrough = false;             // XR_FB_passthrough and what goes with it
    bool layer_resumed = false;           // XR_META_passthrough_layer_resumed_event
    bool anchors = false;                 // XR_FB_spatial_entity, XR_FB_scene and what goes with them
};

// Emulated extensions that can be turned off (then they are neither listed nor emulated).
struct EmulationOffer {
    bool space_warp = true;
    bool recommended_resolution = true;
    bool absent_features = true;  // the "no_" ones above
    bool gles = false;            // there is an OpenGL ES to share images with
    bool layers = true;           // Surface swapchains and drawn layers
    bool passthrough = false;     // the app asks for passthrough
    bool anchors = false;         // the app asks for anchors or the scene
};

struct EmulatedExtension {
    const char* name;
    uint32_t version;
    bool Emulation::*flag;             // what enabling it turns on (null: nothing to do)
    bool EmulationOffer::*offer;       // null: always offered
    const char* needs = nullptr;       // an extension the PC's runtime must have for it
    const char* unless = nullptr;      // the one it belongs to: the PC's own goes with the PC's own
};
// (A name may be listed twice: the first entry that is offered counts. Several
// extensions may share a flag.)
inline constexpr EmulatedExtension kEmulatedExtensions[] = {
    {"XR_FB_foveation", XR_FB_foveation_SPEC_VERSION, &Emulation::foveation, nullptr},
    {"XR_FB_foveation_configuration", XR_FB_foveation_configuration_SPEC_VERSION, nullptr, nullptr},
    {"XR_FB_swapchain_update_state", XR_FB_swapchain_update_state_SPEC_VERSION, &Emulation::swapchain_update, nullptr},
    {"XR_FB_space_warp", XR_FB_space_warp_SPEC_VERSION, &Emulation::space_warp, &EmulationOffer::space_warp},
    {"XR_META_recommended_layer_resolution", XR_META_recommended_layer_resolution_SPEC_VERSION, &Emulation::recommended_resolution,
     &EmulationOffer::recommended_resolution},
    {"XR_FB_haptic_amplitude_envelope", XR_FB_haptic_amplitude_envelope_SPEC_VERSION, &Emulation::haptic_envelope, nullptr},
    {"XR_FB_haptic_pcm", XR_FB_haptic_pcm_SPEC_VERSION, &Emulation::haptic_pcm, nullptr},
    {"XR_FB_hand_tracking_aim", XR_FB_hand_tracking_aim_SPEC_VERSION, &Emulation::hand_aim, nullptr, "XR_EXT_hand_tracking"},
    {"XR_FB_hand_tracking_mesh", XR_FB_hand_tracking_mesh_SPEC_VERSION, &Emulation::hand_mesh, nullptr, "XR_EXT_hand_tracking"},
    {"XR_FB_hand_tracking_capsules", XR_FB_hand_tracking_capsules_SPEC_VERSION, &Emulation::hand_capsules, nullptr, "XR_EXT_hand_tracking"},
    {"XR_EXT_hand_tracking_data_source", XR_EXT_hand_tracking_data_source_SPEC_VERSION, &Emulation::hand_source, nullptr, "XR_EXT_hand_tracking"},
    {"XR_FB_color_space", XR_FB_color_space_SPEC_VERSION, &Emulation::color_space, nullptr},
    {"XR_FB_display_refresh_rate", XR_FB_display_refresh_rate_SPEC_VERSION, &Emulation::refresh_rate, nullptr},
    {"XR_EXT_performance_settings", XR_EXT_performance_settings_SPEC_VERSION, &Emulation::performance, nullptr},
    {"XR_KHR_android_surface_swapchain", 4, &Emulation::surfaces, &EmulationOffer::layers},
    // How the pictures of a Surface are buffered: here each is shown at its time either way.
    {"XR_FB_android_surface_swapchain_create", 1, nullptr, &EmulationOffer::layers},
    {"XR_FB_swapchain_update_state_android_surface", 1, nullptr, &EmulationOffer::layers},
    {"XR_KHR_composition_layer_cylinder", XR_KHR_composition_layer_cylinder_SPEC_VERSION, &Emulation::layer_cylinder, &EmulationOffer::layers},
    {"XR_KHR_composition_layer_equirect", XR_KHR_composition_layer_equirect_SPEC_VERSION, &Emulation::layer_equirect, &EmulationOffer::layers},
    {"XR_KHR_composition_layer_equirect2", XR_KHR_composition_layer_equirect2_SPEC_VERSION, &Emulation::layer_equirect2, &EmulationOffer::layers},
    {"XR_KHR_composition_layer_cube", XR_KHR_composition_layer_cube_SPEC_VERSION, &Emulation::layer_cube, &EmulationOffer::layers},
    {"XR_KHR_composition_layer_color_scale_bias", XR_KHR_composition_layer_color_scale_bias_SPEC_VERSION, &Emulation::layer_colour, &EmulationOffer::layers},
    {"XR_FB_composition_layer_alpha_blend", XR_FB_composition_layer_alpha_blend_SPEC_VERSION, &Emulation::layer_blend, &EmulationOffer::layers},
    {"XR_FB_composition_layer_image_layout", XR_FB_composition_layer_image_layout_SPEC_VERSION, &Emulation::layer_flip, &EmulationOffer::layers},
    // Hints about filtering and screen capture: a layer is right without them.
    {"XR_FB_composition_layer_settings", XR_FB_composition_layer_settings_SPEC_VERSION, nullptr, &EmulationOffer::layers},
    {"XR_FB_composition_layer_secure_content", XR_FB_composition_layer_secure_content_SPEC_VERSION, nullptr, &EmulationOffer::layers},
    {"XR_KHR_opengl_es_enable", 8, &Emulation::gles, &EmulationOffer::gles, "XR_KHR_vulkan_enable"},
    {"XR_EXT_hand_tracking", XR_EXT_hand_tracking_SPEC_VERSION, &Emulation::no_hands, &EmulationOffer::absent_features},
    {"XR_FB_passthrough", XR_FB_passthrough_SPEC_VERSION, &Emulation::passthrough, &EmulationOffer::passthrough, nullptr, "XR_FB_passthrough"},
    {"XR_FB_triangle_mesh", XR_FB_triangle_mesh_SPEC_VERSION, &Emulation::passthrough, &EmulationOffer::passthrough, nullptr, "XR_FB_passthrough"},
    {"XR_FB_passthrough_keyboard_hands", XR_FB_passthrough_keyboard_hands_SPEC_VERSION, &Emulation::passthrough, &EmulationOffer::passthrough, nullptr, "XR_FB_passthrough"},
    {"XR_META_passthrough_preferences", XR_META_passthrough_preferences_SPEC_VERSION, &Emulation::passthrough, &EmulationOffer::passthrough, nullptr, "XR_FB_passthrough"},
    {"XR_META_passthrough_color_lut", XR_META_passthrough_color_lut_SPEC_VERSION, &Emulation::passthrough, &EmulationOffer::passthrough, nullptr, "XR_FB_passthrough"},
    {"XR_META_passthrough_layer_resumed_event", XR_META_passthrough_layer_resumed_event_SPEC_VERSION, &Emulation::layer_resumed, &EmulationOffer::passthrough, nullptr, "XR_FB_passthrough"},
    {"XR_FB_spatial_entity", XR_FB_spatial_entity_SPEC_VERSION, &Emulation::anchors, &EmulationOffer::anchors, nullptr, "XR_FB_spatial_entity"},
    {"XR_FB_spatial_entity_query", XR_FB_spatial_entity_query_SPEC_VERSION, &Emulation::anchors, &EmulationOffer::anchors, nullptr, "XR_FB_spatial_entity"},
    {"XR_FB_spatial_entity_storage", XR_FB_spatial_entity_storage_SPEC_VERSION, &Emulation::anchors, &EmulationOffer::anchors, nullptr, "XR_FB_spatial_entity"},
    {"XR_FB_spatial_entity_storage_batch", XR_FB_spatial_entity_storage_batch_SPEC_VERSION, &Emulation::anchors, &EmulationOffer::anchors, nullptr, "XR_FB_spatial_entity"},
    {"XR_FB_spatial_entity_container", XR_FB_spatial_entity_container_SPEC_VERSION, &Emulation::anchors, &EmulationOffer::anchors, nullptr, "XR_FB_spatial_entity"},
    {"XR_FB_scene", XR_FB_scene_SPEC_VERSION, &Emulation::anchors, &EmulationOffer::anchors, nullptr, "XR_FB_spatial_entity"},
    {"XR_FB_scene_capture", XR_FB_scene_capture_SPEC_VERSION, &Emulation::anchors, &EmulationOffer::anchors, nullptr, "XR_FB_spatial_entity"},
    {"XR_META_spatial_entity_discovery", XR_META_spatial_entity_discovery_SPEC_VERSION, &Emulation::anchors, &EmulationOffer::anchors, nullptr, "XR_FB_spatial_entity"},
    {"XR_META_spatial_entity_persistence", XR_META_spatial_entity_persistence_SPEC_VERSION, &Emulation::anchors, &EmulationOffer::anchors, nullptr, "XR_FB_spatial_entity"},
    {"XR_META_spatial_entity_mesh", XR_META_spatial_entity_mesh_SPEC_VERSION, &Emulation::anchors, &EmulationOffer::anchors, nullptr, "XR_FB_spatial_entity"},
    {"XR_FB_passthrough", XR_FB_passthrough_SPEC_VERSION, &Emulation::no_passthrough, &EmulationOffer::absent_features},
};

// An instance's emulation in one word (bit i: kEmulatedExtensions[i]), which
// threads can read without a lock.
static_assert(sizeof kEmulatedExtensions / sizeof kEmulatedExtensions[0] <= 64);
constexpr uint64_t emulation_bit(bool Emulation::*flag) {
    uint64_t bit = 1;
    for (const EmulatedExtension& e : kEmulatedExtensions) {
        if (e.flag && e.flag == flag) return bit;
        bit <<= 1;
    }
    return 0;
}
constexpr uint64_t emulation_bits(const Emulation& emulation) {
    uint64_t bits = 0;
    for (const EmulatedExtension& e : kEmulatedExtensions)
        if (e.flag && emulation.*e.flag) bits |= emulation_bit(e.flag);
    return bits;
}
constexpr Emulation emulation_from_bits(uint64_t bits) {
    Emulation emulation;
    for (const EmulatedExtension& e : kEmulatedExtensions)
        if (e.flag) emulation.*e.flag = (bits & emulation_bit(e.flag)) != 0;
    return emulation;
}

// The commands of an extension whose feature the system lacks. Creating the
// feature is what the specification lets fail (XR_ERROR_FEATURE_UNSUPPORTED);
// everything else takes a handle that cannot exist.
struct AbsentCommand {
    const char* name;
    bool Emulation::*flag;
    XrResult result;
};
inline constexpr AbsentCommand kAbsentCommands[] = {
    {"xrCreateHandTrackerEXT", &Emulation::no_hands, XR_ERROR_FEATURE_UNSUPPORTED},
    {"xrDestroyHandTrackerEXT", &Emulation::no_hands, XR_ERROR_HANDLE_INVALID},
    {"xrLocateHandJointsEXT", &Emulation::no_hands, XR_ERROR_HANDLE_INVALID},
    {"xrCreatePassthroughFB", &Emulation::no_passthrough, XR_ERROR_FEATURE_UNSUPPORTED},
    {"xrDestroyPassthroughFB", &Emulation::no_passthrough, XR_ERROR_HANDLE_INVALID},
    {"xrPassthroughStartFB", &Emulation::no_passthrough, XR_ERROR_HANDLE_INVALID},
    {"xrPassthroughPauseFB", &Emulation::no_passthrough, XR_ERROR_HANDLE_INVALID},
    {"xrCreatePassthroughLayerFB", &Emulation::no_passthrough, XR_ERROR_FEATURE_UNSUPPORTED},
    {"xrDestroyPassthroughLayerFB", &Emulation::no_passthrough, XR_ERROR_HANDLE_INVALID},
    {"xrPassthroughLayerPauseFB", &Emulation::no_passthrough, XR_ERROR_HANDLE_INVALID},
    {"xrPassthroughLayerResumeFB", &Emulation::no_passthrough, XR_ERROR_HANDLE_INVALID},
    {"xrPassthroughLayerSetStyleFB", &Emulation::no_passthrough, XR_ERROR_HANDLE_INVALID},
    {"xrCreateGeometryInstanceFB", &Emulation::no_passthrough, XR_ERROR_FEATURE_UNSUPPORTED},
    {"xrDestroyGeometryInstanceFB", &Emulation::no_passthrough, XR_ERROR_HANDLE_INVALID},
    {"xrGeometryInstanceSetTransformFB", &Emulation::no_passthrough, XR_ERROR_HANDLE_INVALID},
};

// The entry of an extension that is emulated with this host runtime: one of
// the table that the host lacks (the host's own is passed through instead)
// and that is offered. xrEnumerateInstanceExtensionProperties lists exactly
// the extensions xrCreateInstance emulates, as both ask here.
// `host_has(name)`: whether the PC's runtime has the extension.
template <class HostHas>
const EmulatedExtension* emulated_extension(const char* name, HostHas&& host_has, const EmulationOffer& offer) {
    if (!name) return nullptr;
    for (const EmulatedExtension& e : kEmulatedExtensions) {
        if (std::strcmp(e.name, name) != 0) continue;
        if (e.offer && !(offer.*e.offer)) continue;
        if (e.needs && !host_has(e.needs)) continue;
        if (e.unless && host_has(e.unless)) continue;
        return host_has(e.name) ? nullptr : &e;
    }
    return nullptr;
}

// Turns on what enabling `name` emulates; false if the extension is not emulated.
template <class HostHas>
bool enable_emulated(const char* name, HostHas&& host_has, const EmulationOffer& offer, Emulation* emulation) {
    const EmulatedExtension* e = emulated_extension(name, host_has, offer);
    if (!e) return false;
    if (e->flag) emulation->*e->flag = true;
    return true;
}

// The commands of mixed_reality.h, by the flag that turns them on.
inline constexpr const char* kPassthroughCommands[] = {
    "xrCreatePassthroughFB", "xrDestroyPassthroughFB", "xrPassthroughStartFB", "xrPassthroughPauseFB", "xrCreatePassthroughLayerFB",
    "xrDestroyPassthroughLayerFB", "xrPassthroughLayerPauseFB", "xrPassthroughLayerResumeFB", "xrPassthroughLayerSetStyleFB",
    "xrPassthroughLayerSetKeyboardHandsIntensityFB", "xrCreateGeometryInstanceFB", "xrDestroyGeometryInstanceFB", "xrGeometryInstanceSetTransformFB",
    "xrGetPassthroughPreferencesMETA", "xrCreatePassthroughColorLutMETA", "xrDestroyPassthroughColorLutMETA", "xrUpdatePassthroughColorLutMETA",
    "xrCreateTriangleMeshFB", "xrDestroyTriangleMeshFB", "xrTriangleMeshGetVertexBufferFB", "xrTriangleMeshGetIndexBufferFB",
    "xrTriangleMeshBeginUpdateFB", "xrTriangleMeshEndUpdateFB", "xrTriangleMeshBeginVertexBufferUpdateFB", "xrTriangleMeshEndVertexBufferUpdateFB",
};
inline constexpr const char* kAnchorCommands[] = {
    "xrCreateSpatialAnchorFB", "xrGetSpaceUuidFB", "xrEnumerateSpaceSupportedComponentsFB", "xrSetSpaceComponentStatusFB",
    "xrGetSpaceComponentStatusFB", "xrQuerySpacesFB", "xrRetrieveSpaceQueryResultsFB", "xrSaveSpaceFB", "xrEraseSpaceFB", "xrSaveSpaceListFB",
    "xrGetSpaceContainerFB", "xrGetSpaceBoundingBox2DFB", "xrGetSpaceBoundingBox3DFB", "xrGetSpaceSemanticLabelsFB", "xrGetSpaceBoundary2DFB",
    "xrGetSpaceRoomLayoutFB", "xrRequestSceneCaptureFB", "xrDiscoverSpacesMETA", "xrRetrieveSpaceDiscoveryResultsMETA", "xrSaveSpacesMETA",
    "xrEraseSpacesMETA", "xrGetSpaceTriangleMeshMETA",
};
inline bool Emulation::*mixed_flag(const char* name) {
    for (const char* c : kPassthroughCommands)
        if (std::strcmp(c, name) == 0) return &Emulation::passthrough;
    for (const char* c : kAnchorCommands)
        if (std::strcmp(c, name) == 0) return &Emulation::anchors;
    return nullptr;
}

// How xrGetInstanceProcAddr answers for the commands of the extensions above:
// a command exists when its extension is emulated for the instance; otherwise
// it is the host's to have or not (it has it when its own extension is enabled).
enum class CommandSource {
    Other,     // not a command of an emulated extension
    Emulated,  // implemented here for this instance
    Host,      // only if the PC's runtime has it
};
inline CommandSource emulated_command(const char* name, const Emulation& emulation) {
    struct Command {
        const char* name;
        bool on;
    };
    const Command commands[] = {
        {"xrCreateFoveationProfileFB", emulation.foveation},
        {"xrDestroyFoveationProfileFB", emulation.foveation},
        {"xrUpdateSwapchainFB", emulation.foveation || emulation.swapchain_update},
        {"xrGetSwapchainStateFB", emulation.foveation || emulation.swapchain_update},
        {"xrGetRecommendedLayerResolutionMETA", emulation.recommended_resolution},
        {"xrGetDeviceSampleRateFB", emulation.haptic_pcm},
        {"xrGetHandMeshFB", emulation.hand_mesh},
        {"xrEnumerateColorSpacesFB", emulation.color_space},
        {"xrSetColorSpaceFB", emulation.color_space},
        {"xrEnumerateDisplayRefreshRatesFB", emulation.refresh_rate},
        {"xrGetDisplayRefreshRateFB", emulation.refresh_rate},
        {"xrRequestDisplayRefreshRateFB", emulation.refresh_rate},
        {"xrPerfSettingsSetPerformanceLevelEXT", emulation.performance},
        {"xrCreateSwapchainAndroidSurfaceKHR", emulation.surfaces},
        {"xrGetOpenGLESGraphicsRequirementsKHR", emulation.gles},
    };
    for (const Command& c : commands)
        if (std::strcmp(c.name, name) == 0) return c.on ? CommandSource::Emulated : CommandSource::Host;
    bool Emulation::*const mixed = mixed_flag(name);
    if (mixed && emulation.*mixed) return CommandSource::Emulated;
    for (const AbsentCommand& c : kAbsentCommands)
        if (std::strcmp(c.name, name) == 0) return emulation.*c.flag ? CommandSource::Emulated : CommandSource::Host;
    return mixed ? CommandSource::Host : CommandSource::Other;
}

// xrGetRecommendedLayerResolutionMETA of the emulated extension: there is no
// recommendation (isValid XR_FALSE, as the extension provides for), so the
// game keeps the resolution it renders at.
inline XrResult no_recommended_layer_resolution(const XrRecommendedLayerResolutionGetInfoMETA* info,
                                                XrRecommendedLayerResolutionMETA* resolution) {
    if (!info || !resolution) return XR_ERROR_VALIDATION_FAILURE;
    if (info->type != XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_GET_INFO_META || resolution->type != XR_TYPE_RECOMMENDED_LAYER_RESOLUTION_META)
        return XR_ERROR_VALIDATION_FAILURE;
    resolution->recommendedImageDimensions = {0, 0};
    resolution->isValid = XR_FALSE;
    return XR_SUCCESS;
}

// --- xrEndFrame -----------------------------------------------------------------------

// The frame-end info for the host runtime with structures of one type (the
// emulated XR_FB_space_warp's per-view info) left out of the next chains of
// the projection layers' views.
//
// The guest's structures are its own memory (const here, possibly read-only,
// possibly read by its other threads while the frame is submitted) and are
// never written: the layers concerned, their views and the chain structures in
// front of a dropped one are copied, and the copies are linked instead. What
// follows the last dropped structure of a chain is the guest's, shared as it is.
//
// A structure in front of a dropped one can only be copied if its size is
// known here (the depth info of XR_KHR_composition_layer_depth). One of any
// other type is left out of the host's chain along with the dropped one;
// omitted() counts them. (It belongs to an extension this runtime knows
// nothing of; the alternative would be relinking the guest's chain.)
//
// The storage is reused from frame to frame: after the first frames, prepare()
// allocates nothing.
class EndFrameRewrite {
public:
    EndFrameRewrite() = default;
    EndFrameRewrite(const EndFrameRewrite&) = delete;
    EndFrameRewrite& operator=(const EndFrameRewrite&) = delete;

    // `info` itself when nothing has to be dropped, otherwise the rewritten
    // copy (valid until the next prepare()).
    const XrFrameEndInfo* prepare(const XrFrameEndInfo* info, XrStructureType drop) {
        omitted_ = 0;
        if (!info || !info->layers || !info->layerCount) return info;
        // Pass 1: what has to be copied (so that the storage never moves while linked).
        size_t layers = 0, views = 0, nodes = 0;
        for (uint32_t i = 0; i < info->layerCount; ++i) {
            const auto* projection = projection_layer(info->layers[i]);
            if (!projection) continue;
            bool layer_dropped = false;
            for (uint32_t v = 0; v < projection->viewCount; ++v) {
                size_t before = 0, pending = 0;
                for (auto* s = static_cast<const XrBaseInStructure*>(projection->views[v].next); s; s = s->next) {
                    if (s->type == drop) {
                        layer_dropped = true;
                        before += pending;  // copyable structures in front of a dropped one
                        pending = 0;
                    } else if (node_size(s->type)) {
                        ++pending;
                    }
                }
                nodes += before;
            }
            if (!layer_dropped) continue;
            ++layers;
            views += projection->viewCount;
        }
        if (!layers) return info;

        layers_.assign(info->layers, info->layers + info->layerCount);
        projections_.resize(layers);
        views_.resize(views);
        nodes_.resize(nodes);
        size_t next_layer = 0, next_view = 0, next_node = 0;
        for (uint32_t i = 0; i < info->layerCount; ++i) {
            const auto* projection = projection_layer(info->layers[i]);
            if (!projection || !has_dropped(*projection, drop)) continue;
            XrCompositionLayerProjection& layer = projections_[next_layer++];
            layer = *projection;
            XrCompositionLayerProjectionView* copies = views_.data() + next_view;
            next_view += projection->viewCount;
            std::memcpy(copies, projection->views, projection->viewCount * sizeof *copies);
            layer.views = copies;
            layers_[i] = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer);
            for (uint32_t v = 0; v < projection->viewCount; ++v) rewrite_chain(&copies[v].next, drop, &next_node);
        }
        info_ = *info;
        info_.layers = layers_.data();
        return &info_;
    }

    // Structures of types unknown here that the last prepare() left out of the
    // host's chains because they were in front of a dropped one.
    size_t omitted() const { return omitted_; }

private:
    // Chain structures of projection views that can be copied: their sizes.
    union Node {
        XrBaseInStructure base;
        XrCompositionLayerDepthInfoKHR depth;
    };
    static size_t node_size(XrStructureType type) {
        return type == XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR ? sizeof(XrCompositionLayerDepthInfoKHR) : 0;
    }

    static const XrCompositionLayerProjection* projection_layer(const XrCompositionLayerBaseHeader* layer) {
        if (!layer || layer->type != XR_TYPE_COMPOSITION_LAYER_PROJECTION) return nullptr;
        const auto* projection = reinterpret_cast<const XrCompositionLayerProjection*>(layer);
        return projection->views && projection->viewCount ? projection : nullptr;
    }
    static bool has_dropped(const XrCompositionLayerProjection& projection, XrStructureType drop) {
        for (uint32_t v = 0; v < projection.viewCount; ++v)
            for (auto* s = static_cast<const XrBaseInStructure*>(projection.views[v].next); s; s = s->next)
                if (s->type == drop) return true;
        return false;
    }

    // `head` is the next pointer of a copied view (this object's memory, as is
    // every link written here).
    void rewrite_chain(const void** head, XrStructureType drop, size_t* next_node) {
        const XrBaseInStructure* last = nullptr;
        for (auto* s = static_cast<const XrBaseInStructure*>(*head); s; s = s->next)
            if (s->type == drop) last = s;
        if (!last) return;
        const void** link = head;
        for (auto* s = static_cast<const XrBaseInStructure*>(*head); s != last; s = s->next) {
            if (s->type == drop) continue;
            const size_t size = node_size(s->type);
            if (!size) {
                ++omitted_;
                continue;
            }
            Node& copy = nodes_[(*next_node)++];
            std::memcpy(&copy, s, size);
            *link = &copy;
            link = reinterpret_cast<const void**>(&copy.base.next);
        }
        *link = last->next;  // the rest of the chain is the guest's, as it is
    }

    XrFrameEndInfo info_{};
    std::vector<const XrCompositionLayerBaseHeader*> layers_;
    std::vector<XrCompositionLayerProjection> projections_;
    std::vector<XrCompositionLayerProjectionView> views_;
    std::vector<Node> nodes_;
    size_t omitted_ = 0;
};

}  // namespace axrb::hle::xrframe
