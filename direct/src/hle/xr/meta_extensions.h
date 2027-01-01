// Meta's OpenXR extensions on a PC runtime that lacks them: the parts that
// need no OpenXR runtime, so tests/meta_extensions.cpp can run them alone.
// Written from the OpenXR specification and its headers only
// (registry.khronos.org/OpenXR/specs/1.1): XR_FB_haptic_pcm,
// XR_FB_haptic_amplitude_envelope, XR_FB_hand_tracking_aim, XR_FB_color_space,
// XR_FB_display_refresh_rate, XR_EXT_performance_settings, and what a system
// answers that has no hand tracking or passthrough.

#pragma once

#include <openxr/openxr.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace axrb::hle::xrmeta {

// --- system properties of extensions the PC's runtime was not given ----------------------

// A structure an app chains to XrSystemProperties to learn whether a feature
// exists. A runtime that does not know the structure leaves it as it is,
// uninitialised in most apps, so the answer "no" is written here.
struct SystemReport {
    XrStructureType type;
    const char* extension;
    size_t size;  // of the whole structure
};
inline constexpr SystemReport kSystemReports[] = {
    {XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT, "XR_EXT_eye_gaze_interaction", sizeof(XrSystemEyeGazeInteractionPropertiesEXT)},
    {XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT, "XR_EXT_hand_tracking", sizeof(XrSystemHandTrackingPropertiesEXT)},
    {XR_TYPE_SYSTEM_BODY_TRACKING_PROPERTIES_FB, "XR_FB_body_tracking", sizeof(XrSystemBodyTrackingPropertiesFB)},
    {XR_TYPE_SYSTEM_SPATIAL_ENTITY_PROPERTIES_FB, "XR_FB_spatial_entity", sizeof(XrSystemSpatialEntityPropertiesFB)},
    {XR_TYPE_SYSTEM_KEYBOARD_TRACKING_PROPERTIES_FB, "XR_FB_keyboard_tracking", sizeof(XrSystemKeyboardTrackingPropertiesFB)},
    {XR_TYPE_SYSTEM_PASSTHROUGH_PROPERTIES_FB, "XR_FB_passthrough", sizeof(XrSystemPassthroughPropertiesFB)},
    {XR_TYPE_SYSTEM_PASSTHROUGH_PROPERTIES2_FB, "XR_FB_passthrough", sizeof(XrSystemPassthroughProperties2FB)},
    {XR_TYPE_SYSTEM_RENDER_MODEL_PROPERTIES_FB, "XR_FB_render_model", sizeof(XrSystemRenderModelPropertiesFB)},
    {XR_TYPE_SYSTEM_FOVEATION_EYE_TRACKED_PROPERTIES_META, "XR_META_foveation_eye_tracked", sizeof(XrSystemFoveationEyeTrackedPropertiesMETA)},
    {XR_TYPE_SYSTEM_FACE_TRACKING_PROPERTIES_FB, "XR_FB_face_tracking", sizeof(XrSystemFaceTrackingPropertiesFB)},
    {XR_TYPE_SYSTEM_FACE_TRACKING_PROPERTIES2_FB, "XR_FB_face_tracking2", sizeof(XrSystemFaceTrackingProperties2FB)},
    {XR_TYPE_SYSTEM_EYE_TRACKING_PROPERTIES_FB, "XR_FB_eye_tracking_social", sizeof(XrSystemEyeTrackingPropertiesFB)},
    {XR_TYPE_SYSTEM_VIRTUAL_KEYBOARD_PROPERTIES_META, "XR_META_virtual_keyboard", sizeof(XrSystemVirtualKeyboardPropertiesMETA)},
    {XR_TYPE_SYSTEM_HEADSET_ID_PROPERTIES_META, "XR_META_headset_id", sizeof(XrSystemHeadsetIdPropertiesMETA)},
    {XR_TYPE_SYSTEM_SPACE_DISCOVERY_PROPERTIES_META, "XR_META_spatial_entity_discovery", sizeof(XrSystemSpaceDiscoveryPropertiesMETA)},
    {XR_TYPE_SYSTEM_SPACE_PERSISTENCE_PROPERTIES_META, "XR_META_spatial_entity_persistence", sizeof(XrSystemSpacePersistencePropertiesMETA)},
    {XR_TYPE_SYSTEM_PASSTHROUGH_COLOR_LUT_PROPERTIES_META, "XR_META_passthrough_color_lut", sizeof(XrSystemPassthroughColorLutPropertiesMETA)},
    {XR_TYPE_SYSTEM_PROPERTIES_BODY_TRACKING_FULL_BODY_META, "XR_META_body_tracking_full_body", sizeof(XrSystemPropertiesBodyTrackingFullBodyMETA)},
    {XR_TYPE_SYSTEM_PROPERTIES_BODY_TRACKING_CALIBRATION_META, "XR_META_body_tracking_calibration", sizeof(XrSystemPropertiesBodyTrackingCalibrationMETA)},
    {XR_TYPE_SYSTEM_PROPERTIES_BODY_TRACKING_FIDELITY_META, "XR_META_body_tracking_fidelity", sizeof(XrSystemPropertiesBodyTrackingFidelityMETA)},
    {XR_TYPE_SYSTEM_SPATIAL_ENTITY_SHARING_PROPERTIES_META, "XR_META_spatial_entity_sharing", sizeof(XrSystemSpatialEntitySharingPropertiesMETA)},
    {XR_TYPE_SYSTEM_ENVIRONMENT_DEPTH_PROPERTIES_META, "XR_META_environment_depth", sizeof(XrSystemEnvironmentDepthPropertiesMETA)},
    {XR_TYPE_SYSTEM_USER_PRESENCE_PROPERTIES_EXT, "XR_EXT_user_presence", sizeof(XrSystemUserPresencePropertiesEXT)},
    {XR_TYPE_SYSTEM_BOUNDARY_VISIBILITY_PROPERTIES_META, "XR_META_boundary_visibility", sizeof(XrSystemBoundaryVisibilityPropertiesMETA)},
    {XR_TYPE_SYSTEM_SIMULTANEOUS_HANDS_AND_CONTROLLERS_PROPERTIES_META, "XR_META_simultaneous_hands_and_controllers",
     sizeof(XrSystemSimultaneousHandsAndControllersPropertiesMETA)},
    {XR_TYPE_SYSTEM_FACE_TRACKING_VISEMES_PROPERTIES_META, "XR_META_face_tracking_visemes", sizeof(XrSystemFaceTrackingVisemesPropertiesMETA)},
    {XR_TYPE_SYSTEM_COLOCATION_DISCOVERY_PROPERTIES_META, "XR_META_colocation_discovery", sizeof(XrSystemColocationDiscoveryPropertiesMETA)},
    {XR_TYPE_SYSTEM_SPATIAL_ENTITY_GROUP_SHARING_PROPERTIES_META, "XR_META_spatial_entity_group_sharing",
     sizeof(XrSystemSpatialEntityGroupSharingPropertiesMETA)},
    {XR_TYPE_SYSTEM_ENVIRONMENT_RAYCAST_PROPERTIES_META, "XR_META_environment_raycast", sizeof(XrSystemEnvironmentRaycastPropertiesMETA)},
};
static_assert(sizeof kSystemReports / sizeof kSystemReports[0] <= 64);

// Bit i: the PC's runtime was given the extension of kSystemReports[i] and
// answers itself. `enabled(name)`: whether it was.
template <class Enabled>
uint64_t answered_by_host(Enabled&& enabled) {
    uint64_t bits = 0, bit = 1;
    for (const SystemReport& r : kSystemReports) {
        if (enabled(r.extension)) bits |= bit;
        bit <<= 1;
    }
    return bits;
}

// Zeroes the answers in `chain` that no runtime gives: not supported.
inline void report_absent(void* chain, uint64_t answered) {
    for (auto* s = static_cast<XrBaseOutStructure*>(chain); s; s = s->next) {
        uint64_t bit = 1;
        for (const SystemReport& r : kSystemReports) {
            if (r.type == s->type && !(answered & bit))
                std::memset(reinterpret_cast<char*>(s) + sizeof(XrBaseOutStructure), 0, r.size - sizeof(XrBaseOutStructure));
            bit <<= 1;
        }
    }
}

// --- color space, refresh rate, performance hints ------------------------------------------

// What a PC runtime does with an image: shows it uncorrected; the images are
// sRGB, whose primaries are Rec. 709's.
inline constexpr XrColorSpaceFB kColorSpaces[] = {XR_COLOR_SPACE_REC709_FB, XR_COLOR_SPACE_UNMANAGED_FB};

inline XrResult set_color_space(XrColorSpaceFB space) {
    for (XrColorSpaceFB known : kColorSpaces)
        if (known == space) return XR_SUCCESS;
    return XR_ERROR_COLOR_SPACE_UNSUPPORTED_FB;
}

// The display's rate from the frame period the runtime predicts; `fallback`
// before the first frame.
inline float refresh_rate(XrDuration period, float fallback) {
    if (period < 1000000 || period > 1000000000) return fallback;
    return std::round(1e10f / static_cast<float>(period)) / 10.0f;
}
// xrRequestDisplayRefreshRateFB where there is one rate; 0 is "no preference".
inline XrResult request_refresh_rate(float wanted, float only) {
    return wanted == 0.0f || std::fabs(wanted - only) < 0.05f ? XR_SUCCESS : XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB;
}

inline XrResult performance_hint(uint32_t domain, uint32_t level) {
    if (domain != XR_PERF_SETTINGS_DOMAIN_CPU_EXT && domain != XR_PERF_SETTINGS_DOMAIN_GPU_EXT) return XR_ERROR_VALIDATION_FAILURE;
    switch (level) {
        case XR_PERF_SETTINGS_LEVEL_POWER_SAVINGS_EXT:
        case XR_PERF_SETTINGS_LEVEL_SUSTAINED_LOW_EXT:
        case XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT:
        case XR_PERF_SETTINGS_LEVEL_BOOST_EXT: return XR_SUCCESS;
        default: return XR_ERROR_VALIDATION_FAILURE;
    }
}

// The two-call idiom of OpenXR's enumerations.
template <class T>
XrResult enumerate(const T* values, uint32_t n, uint32_t capacity, uint32_t* count, T* out) {
    if (!count) return XR_ERROR_VALIDATION_FAILURE;
    *count = n;
    if (!capacity) return XR_SUCCESS;
    if (capacity < n) return XR_ERROR_SIZE_INSUFFICIENT;
    if (!out) return XR_ERROR_VALIDATION_FAILURE;
    std::copy(values, values + n, out);
    return XR_SUCCESS;
}

// --- haptics -------------------------------------------------------------------------------

// A stretch of an effect at one strength, as the core specification's
// XrHapticVibration plays it.
struct HapticSegment {
    float amplitude;      // 0..1
    XrDuration duration;  // ns, or XR_MIN_HAPTIC_DURATION
};
// The shortest stretch sent on its own: the strength changes 50 times a second.
constexpr XrDuration kHapticStep = 20000000;
// The rate reported to apps that fill PCM buffers; any rate is taken.
constexpr float kHapticSampleRate = 2000.0f;

inline float haptic_strength(float v) { return std::isfinite(v) ? std::min(std::fabs(v), 1.0f) : 0.0f; }

// Adds a segment, joined to the last one if that has the same strength or is
// too short to stand alone.
inline void add_segment(std::vector<HapticSegment>& to, HapticSegment s) {
    if (!to.empty() && to.back().duration > 0 && s.duration > 0 &&
        (std::fabs(to.back().amplitude - s.amplitude) < 0.004f || to.back().duration < kHapticStep)) {
        to.back().amplitude = std::max(to.back().amplitude, s.amplitude);
        to.back().duration += s.duration;
        return;
    }
    to.push_back(s);
}

// XrHapticAmplitudeEnvelopeVibrationFB: `count` strengths spread over `duration`.
inline std::vector<HapticSegment> envelope_segments(const float* amplitudes, uint32_t count, XrDuration duration) {
    std::vector<HapticSegment> out;
    if (!amplitudes || !count) return out;
    count = std::min<uint32_t>(count, XR_MAX_HAPTIC_AMPLITUDE_ENVELOPE_SAMPLES_FB);
    if (duration <= 0) {  // XR_MIN_HAPTIC_DURATION: one pulse, as strong as the strongest
        float peak = 0;
        for (uint32_t i = 0; i < count; ++i) peak = std::max(peak, haptic_strength(amplitudes[i]));
        out.push_back({peak, XR_MIN_HAPTIC_DURATION});
        return out;
    }
    const XrDuration step = std::max<XrDuration>(kHapticStep, duration / 4000 + 1);
    for (XrDuration at = 0; at < duration; at += step) {
        const XrDuration end = std::min(at + step, duration);
        const double scale = static_cast<double>(count) / static_cast<double>(duration);
        const uint32_t first = std::min(static_cast<uint32_t>(static_cast<double>(at) * scale), count - 1);
        const uint32_t last = std::clamp(static_cast<uint32_t>(std::ceil(static_cast<double>(end) * scale)), first + 1, count);
        float sum = 0;
        for (uint32_t i = first; i < last; ++i) sum += haptic_strength(amplitudes[i]);
        add_segment(out, {sum / static_cast<float>(last - first), end - at});
    }
    return out;
}

// XrHapticPcmVibrationFB: a waveform; its peaks are the strength.
inline std::vector<HapticSegment> pcm_segments(const float* samples, uint32_t count, float rate) {
    std::vector<HapticSegment> out;
    if (!samples || !count || !std::isfinite(rate) || rate <= 0) return out;
    const auto window = static_cast<uint32_t>(std::clamp(std::ceil(rate * 0.02f), 1.0f, 1e6f));
    for (uint32_t at = 0; at < count; at += std::min(window, count - at)) {
        const uint32_t n = std::min(window, count - at);
        float peak = 0;
        for (uint32_t i = at; i < at + n; ++i) peak = std::max(peak, haptic_strength(samples[i]));
        add_segment(out, {peak, std::max<XrDuration>(1, static_cast<XrDuration>(static_cast<double>(n) * 1e9 / rate))});
    }
    return out;
}

// How many of `count` samples fit while `pending` nanoseconds are still to be played.
inline uint32_t pcm_room(uint32_t count, XrDuration pending, float rate) {
    const double queued = static_cast<double>(pending) * rate / 1e9;
    const double room = static_cast<double>(XR_MAX_HAPTIC_PCM_BUFFER_SIZE_FB) - queued;
    return room <= 0 ? 0 : static_cast<uint32_t>(std::min(static_cast<double>(count), room));
}

// --- XR_FB_hand_tracking_aim ------------------------------------------------------------------

// The aim state from the joints of XR_EXT_hand_tracking: the ray starts at the
// index finger's knuckle and points where the palm's joint does (its -Z, by
// the extension's joint convention, runs from the wrist to the fingers). A
// finger pinches when its tip touches the thumb's. The system gesture, menu
// and dominant-hand flags belong to a system this is not: never set.
inline void aim_from_joints(const XrHandJointLocationsEXT& hand, XrHandTrackingAimStateFB& aim) {
    aim.status = 0;
    aim.aimPose = {{0, 0, 0, 1}, {0, 0, 0}};
    aim.pinchStrengthIndex = aim.pinchStrengthMiddle = aim.pinchStrengthRing = aim.pinchStrengthLittle = 0;
    if (!hand.isActive || !hand.jointLocations || hand.jointCount < XR_HAND_JOINT_COUNT_EXT) return;
    const auto* joints = hand.jointLocations;
    constexpr XrSpaceLocationFlags kPosition = XR_SPACE_LOCATION_POSITION_VALID_BIT, kOrientation = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    const auto& palm = joints[XR_HAND_JOINT_PALM_EXT];
    const auto& knuckle = joints[XR_HAND_JOINT_INDEX_PROXIMAL_EXT];
    if (!(palm.locationFlags & kOrientation) || !(knuckle.locationFlags & kPosition)) return;
    aim.aimPose = {palm.pose.orientation, knuckle.pose.position};
    aim.status = XR_HAND_TRACKING_AIM_COMPUTED_BIT_FB | XR_HAND_TRACKING_AIM_VALID_BIT_FB;
    const auto& thumb = joints[XR_HAND_JOINT_THUMB_TIP_EXT];
    if (!(thumb.locationFlags & kPosition)) return;
    const struct {
        int joint;
        float* strength;
        XrHandTrackingAimFlagsFB flag;
    } fingers[] = {
        {XR_HAND_JOINT_INDEX_TIP_EXT, &aim.pinchStrengthIndex, XR_HAND_TRACKING_AIM_INDEX_PINCHING_BIT_FB},
        {XR_HAND_JOINT_MIDDLE_TIP_EXT, &aim.pinchStrengthMiddle, XR_HAND_TRACKING_AIM_MIDDLE_PINCHING_BIT_FB},
        {XR_HAND_JOINT_RING_TIP_EXT, &aim.pinchStrengthRing, XR_HAND_TRACKING_AIM_RING_PINCHING_BIT_FB},
        {XR_HAND_JOINT_LITTLE_TIP_EXT, &aim.pinchStrengthLittle, XR_HAND_TRACKING_AIM_LITTLE_PINCHING_BIT_FB},
    };
    for (const auto& finger : fingers) {
        const auto& tip = joints[finger.joint];
        if (!(tip.locationFlags & kPosition)) continue;
        const float x = tip.pose.position.x - thumb.pose.position.x, y = tip.pose.position.y - thumb.pose.position.y,
                    z = tip.pose.position.z - thumb.pose.position.z;
        // Between the skins, not the joints: touching is a gap of nothing.
        const float gap = std::max(0.0f, std::sqrt(x * x + y * y + z * z) - tip.radius - thumb.radius);
        const float strength = std::clamp(1.0f - (gap - 0.005f) / 0.045f, 0.0f, 1.0f);  // full within 5 mm, none beyond 5 cm
        if (!std::isfinite(strength)) continue;
        *finger.strength = strength;
        if (strength >= 0.9f) aim.status |= finger.flag;
    }
}

}  // namespace axrb::hle::xrmeta
