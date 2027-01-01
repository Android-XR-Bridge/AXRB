// Controllers and hands of libvrapi.so on OpenXR actions and XR_EXT_hand_tracking.
//
// Device IDs: 1 and 2 are the controllers, 3 and 4 the hands (left first).

#include "vrapi_hands.h"
#include "vrapi_runtime.h"

#include "meta_extensions.h"
#include "xr_libraries.h"

#include "../../log.h"

#include <algorithm>
#include <string>

namespace axrb::hle::vrapi {

namespace {

constexpr uint32_t kRemotes = 1, kHandDevices = 3;
constexpr int kLeft = 0, kRight = 1;
// The Oculus Go controller's trackpad.
constexpr uint16_t kPadX = 299, kPadY = 199;
constexpr uint32_t kHapticSamples = 25, kHapticMs = 2;

struct Hand {
    XrPath path = XR_NULL_PATH;
    XrSpace grip = XR_NULL_HANDLE, aim = XR_NULL_HANDLE;
    XrHandTrackerEXT tracker = XR_NULL_HANDLE;
};
struct Input {
    std::mutex lock;
    bool ready = false;
    XrActionSet set = XR_NULL_HANDLE;
    XrAction trigger, squeeze, stick, stick_click, primary, secondary, menu, touch_primary, touch_secondary, touch_trigger, touch_stick, touch_rest;
    XrAction grip, aim, haptic;
    Hand hands[2];
    XrTime synced = 0;
} g_input;

XrPath path_of(const std::string& text) {
    XrPath path = XR_NULL_PATH;
    XR_APP(xrStringToPath)(runtime().instance, text.c_str(), &path);
    return path;
}

float number(XrAction action, int hand) {
    XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, action, g_input.hands[hand].path};
    XrActionStateFloat state{XR_TYPE_ACTION_STATE_FLOAT};
    return XR_SUCCEEDED(XR_APP(xrGetActionStateFloat)(runtime().session, &info, &state)) && state.isActive ? state.currentState : 0;
}
bool pressed(XrAction action, int hand) {
    XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, action, g_input.hands[hand].path};
    XrActionStateBoolean state{XR_TYPE_ACTION_STATE_BOOLEAN};
    return XR_SUCCEEDED(XR_APP(xrGetActionStateBoolean)(runtime().session, &info, &state)) && state.isActive && state.currentState;
}
XrVector2f stick(int hand) {
    XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, g_input.stick, g_input.hands[hand].path};
    XrActionStateVector2f state{XR_TYPE_ACTION_STATE_VECTOR2F};
    return XR_SUCCEEDED(XR_APP(xrGetActionStateVector2f)(runtime().session, &info, &state)) && state.isActive ? state.currentState : XrVector2f{0, 0};
}
bool connected(int hand) {
    XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, g_input.grip, g_input.hands[hand].path};
    XrActionStatePose state{XR_TYPE_ACTION_STATE_POSE};
    return XR_SUCCEEDED(XR_APP(xrGetActionStatePose)(runtime().session, &info, &state)) && state.isActive;
}

// g_input.lock held. The state is read many times in a frame: synced once in a few milliseconds.
void sync() {
    if (!runtime().session.load() || !g_input.ready) return;
    const XrTime now = static_cast<XrTime>(seconds_now() * 1e9);
    if (now - g_input.synced < 2000000 && now >= g_input.synced) return;
    g_input.synced = now;
    const XrActiveActionSet active{g_input.set, XR_NULL_PATH};
    XrActionsSyncInfo info{XR_TYPE_ACTIONS_SYNC_INFO, nullptr, 1, &active};
    XR_APP(xrSyncActions)(runtime().session, &info);
}

bool joints_of(int hand, double seconds, XrHandJointLocationEXT (&joints)[XR_HAND_JOINT_COUNT_EXT]) {
    Runtime& rt = runtime();
    if (!g_input.hands[hand].tracker) return false;
    XrHandJointsLocateInfoEXT info{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT, nullptr, rt.local, xr_time(seconds)};
    XrHandJointLocationsEXT out{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, nullptr, XR_FALSE, XR_HAND_JOINT_COUNT_EXT, joints};
    if (XR_FAILED(XR_APP(xrLocateHandJointsEXT)(g_input.hands[hand].tracker, &info, &out)) || !out.isActive) return false;
    const XrPosef to_app = inverse(tracking_base());
    for (auto& j : joints) j.pose = compose(to_app, j.pose);
    return true;
}

// The hand of a device the app may see now, -1: none. `bare`: a tracked hand rather than a controller.
int device_hand(uint32_t device, bool* bare) {
    *bare = device >= kHandDevices;
    const uint32_t hand = device - (*bare ? kHandDevices : kRemotes);
    if (hand > 1 || !runtime().session.load() || !g_input.ready) return -1;
    if (runtime().go() && (*bare || hand != kRight)) return -1;
    return static_cast<int>(hand);
}
bool present(uint32_t device) {
    bool bare;
    const int hand = device_hand(device, &bare);
    if (hand < 0) return false;
    if (connected(hand)) return !bare;
    XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
    if (bare) return joints_of(hand, 0, joints);
    // The remote of a Go app may be the other controller.
    return runtime().go() && connected(kLeft);
}

int32_t enumerate_devices(uint64_t mobile, uint32_t index, CapabilityHeader* out) {
    if (!mobile || !out) return kErrorInvalidParameter;
    std::lock_guard<std::mutex> held(g_input.lock);
    sync();
    for (uint32_t device = kRemotes; device < kHandDevices + 2; ++device) {
        if (!present(device) || index--) continue;
        *out = {device >= kHandDevices ? kControllerHand : kControllerRemote, device};
        return kSuccess;
    }
    return kErrorDeviceUnavailable;
}

int32_t capabilities(uint64_t mobile, CapabilityHeader* header) {
    if (!mobile || !header) return kErrorInvalidParameter;
    std::lock_guard<std::mutex> held(g_input.lock);
    bool bare;
    const int hand = device_hand(header->device, &bare);
    if (hand < 0) return kErrorDeviceUnavailable;
    if (header->type == kControllerHand) {
        if (!bare) return kErrorInvalidParameter;
        auto* c = reinterpret_cast<HandCapabilities*>(header);
        c->hand = 1u << hand;
        c->state = 0xF;
        return kSuccess;
    }
    if (bare || !(header->type & (kControllerRemote | kControllerRemoteCurrent))) return kErrorInvalidParameter;
    Runtime& rt = runtime();
    auto* c = reinterpret_cast<RemoteCapabilities*>(header);
    const uint32_t side = hand == kLeft ? kCapsLeft : kCapsRight;
    if (rt.go()) {
        c->caps = kCapsOrientation | side | kCapsGo | kCapsTrackpad;
        c->buttons = kButtonA | kButtonEnter | kButtonBack;
        c->trackpad_max_x = kPadX, c->trackpad_max_y = kPadY;
        c->trackpad_size_x = 43.0f, c->trackpad_size_y = 28.7f;
    } else {
        c->caps = kCapsOrientation | kCapsPosition | side | kCapsAnalogTrigger | kCapsAnalogGrip | kCapsSimpleHaptics | kCapsBufferedHaptics | kCapsJoystick | kCapsTouch;
        c->buttons = kButtonGrip | kButtonTrigger | kButtonJoystick | (hand == kLeft ? kButtonX | kButtonY | kButtonEnter | kButtonLThumb : kButtonA | kButtonB | kButtonRThumb);
        c->trackpad_max_x = c->trackpad_max_y = 0;
        c->trackpad_size_x = c->trackpad_size_y = 0;
    }
    const bool current = (header->type & kControllerRemoteCurrent) != 0;
    if (rt.minor >= 13 || current) {
        c->haptic_samples_max = rt.go() ? 0 : kHapticSamples;
        c->haptic_sample_ms = rt.go() ? 0 : kHapticMs;
        c->touches = 0;
        if (!rt.go())
            c->touches = kTouchJoystick | kTouchTrigger | kTouchThumbUp | kTouchPointing | kTouchThumbRest |
                         (hand == kLeft ? kTouchX | kTouchY | kTouchLThumb : kTouchA | kTouchB | kTouchRThumb);
        c->reserved4 = c->reserved5 = 0;
    }
    return kSuccess;
}

RemoteState read_remote(int hand) {
    RemoteState s{};
    s.battery = 100;
    s.recenter_count = recenter_count();
    if (!runtime().focused) return s;
    if (runtime().go()) {
        if (!connected(hand) && connected(1 - hand)) hand = 1 - hand;
        const XrVector2f at = stick(hand);
        const bool touched = std::hypot(at.x, at.y) > 0.1f || pressed(g_input.touch_stick, hand);
        s.trigger = number(g_input.trigger, hand);
        if (s.trigger > 0.5f) s.buttons |= kButtonA;
        if (pressed(g_input.stick_click, hand) || pressed(g_input.primary, hand)) s.buttons |= kButtonEnter;
        if (pressed(g_input.secondary, hand)) s.buttons |= kButtonBack;
        s.trackpad_status = touched || (s.buttons & kButtonEnter);
        s.trackpad = {(0.5f + at.x / 2) * kPadX, (0.5f - at.y / 2) * kPadY};  // from the upper left corner
        return s;
    }
    s.trigger = number(g_input.trigger, hand);
    s.grip = number(g_input.squeeze, hand);
    const XrVector2f at = stick(hand);
    s.joystick_raw = {at.x, at.y};
    if (std::hypot(at.x, at.y) >= 0.1f) s.joystick = s.joystick_raw;
    const auto on = [&](XrAction action, uint32_t bits, uint32_t* to) {
        if (pressed(action, hand)) *to |= bits;
    };
    const bool left = hand == kLeft;
    if (s.trigger > 0.5f) s.buttons |= kButtonTrigger;
    if (s.grip > 0.5f) s.buttons |= kButtonGrip;
    on(g_input.primary, left ? kButtonX : kButtonA, &s.buttons);
    on(g_input.secondary, left ? kButtonY : kButtonB, &s.buttons);
    on(g_input.stick_click, kButtonJoystick | (left ? kButtonLThumb : kButtonRThumb), &s.buttons);
    if (left) on(g_input.menu, kButtonEnter, &s.buttons);
    on(g_input.touch_primary, left ? kTouchX : kTouchA, &s.touches);
    on(g_input.touch_secondary, left ? kTouchY : kTouchB, &s.touches);
    on(g_input.touch_stick, kTouchJoystick | (left ? kTouchLThumb : kTouchRThumb), &s.touches);
    on(g_input.touch_rest, kTouchThumbRest, &s.touches);
    if (!s.touches) s.touches |= kTouchThumbUp;
    on(g_input.touch_trigger, kTouchTrigger, &s.touches);
    if (!(s.touches & kTouchTrigger)) s.touches |= s.trigger > 0 ? kTouchTrigger : kTouchPointing;
    return s;
}

int32_t read_hand(int hand, HandState* out) {
    XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
    std::memset(out->pinch, 0, sizeof out->pinch);
    out->pointer = {{0, 0, 0, 1}, {0, 0, 0}};
    out->status = 0;
    if (!joints_of(hand, 0, joints)) return kSuccess;
    const XrHandJointLocationsEXT all{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, nullptr, XR_TRUE, XR_HAND_JOINT_COUNT_EXT, joints};
    XrHandTrackingAimStateFB aim{XR_TYPE_HAND_TRACKING_AIM_STATE_FB};
    xrmeta::aim_from_joints(all, aim);
    if (!(aim.status & XR_HAND_TRACKING_AIM_VALID_BIT_FB)) return kSuccess;
    out->pointer = from_xr(aim.aimPose);
    out->status = kPointerValid;
    const float strength[4] = {aim.pinchStrengthIndex, aim.pinchStrengthMiddle, aim.pinchStrengthRing, aim.pinchStrengthLittle};
    for (int i = 0; i < 4; ++i) {
        out->pinch[i] = strength[i];
        if (strength[i] >= 0.9f) out->status |= kIndexPinching << i;
    }
    return kSuccess;
}

int32_t input_state(uint64_t mobile, uint32_t device, StateHeader* header) {
    if (!mobile || !header) return kErrorInvalidParameter;
    std::lock_guard<std::mutex> held(g_input.lock);
    bool bare;
    const int hand = device_hand(device, &bare);
    if (hand < 0) return kErrorDeviceUnavailable;
    sync();
    header->time = seconds_now();
    if (header->type == kControllerHand) return bare ? read_hand(hand, reinterpret_cast<HandState*>(header)) : kErrorInvalidParameter;
    if (bare || !(header->type & (kControllerRemote | kControllerRemoteCurrent))) return kErrorInvalidParameter;
    RemoteState state = read_remote(hand);
    // Apps built with older versions have less room.
    const int32_t minor = header->type & kControllerRemoteCurrent ? INT32_MAX : runtime().minor;
    const size_t size = minor >= 15 ? sizeof state : minor >= 13 ? offsetof(RemoteState, touches) : offsetof(RemoteState, trigger);
    state.header = *header;
    std::memcpy(header, &state, size);
    return kSuccess;
}
// The structure with a type of its own in front of the controller's.
int32_t input_state2(uint64_t mobile, uint32_t device, int32_t* header) {
    if (!mobile || !header || !(header[1] & kControllerRemote)) return kErrorInvalidParameter;
    std::lock_guard<std::mutex> held(g_input.lock);
    bool bare;
    const int hand = device_hand(device, &bare);
    if (hand < 0 || bare) return kErrorDeviceUnavailable;
    sync();
    const double now = seconds_now();
    const RemoteState state = read_remote(hand);
    std::memcpy(reinterpret_cast<char*>(header) + 8, &now, 8);
    std::memcpy(reinterpret_cast<char*>(header) + 16, reinterpret_cast<const char*>(&state) + 16, offsetof(RemoteState, touches) - 16);
    return kSuccess;
}

int32_t tracking_state(uint64_t mobile, uint32_t device, double seconds, Tracking* out) {
    if (!mobile || !out) return kErrorInvalidParameter;
    std::lock_guard<std::mutex> held(g_input.lock);
    bool bare;
    int hand = device_hand(device, &bare);
    if (hand < 0) return kErrorDeviceUnavailable;
    *out = {};
    out->head.pose.orientation.w = 1;
    out->head.time = seconds > 0 ? seconds : seconds_now();
    if (bare) {
        XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
        HandPose pose{};
        if (joints_of(hand, seconds, joints) && fill_hand(hand == kLeft, joints, &pose)) {
            out->head.pose = pose.root;
            out->status = kOrientationTracked | kPositionTracked | kOrientationValid | kPositionValid;
        }
        return kSuccess;
    }
    if (runtime().go() && !connected(hand) && connected(1 - hand)) hand = 1 - hand;
    // Held where the grip is, pointing where the ray does.
    RigidBodyPose aim{};
    uint32_t aim_status = 0;
    locate(g_input.hands[hand].grip, seconds, &out->head, &out->status);
    if (locate(g_input.hands[hand].aim, seconds, &aim, &aim_status) && (aim_status & kOrientationValid)) out->head.pose.orientation = aim.pose.orientation;
    return kSuccess;
}

// --- vibration --------------------------------------------------------------------------

int32_t vibrate(uint64_t mobile, uint32_t device, float strength, XrDuration duration) {
    std::lock_guard<std::mutex> held(g_input.lock);
    bool bare;
    const int hand = mobile ? device_hand(device, &bare) : -1;
    if (hand < 0 || bare) return mobile ? kErrorDeviceUnavailable : kErrorInvalidParameter;
    XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO, nullptr, g_input.haptic, g_input.hands[hand].path};
    XrResult r;
    if (strength > 0) {
        XrHapticVibration effect{XR_TYPE_HAPTIC_VIBRATION, nullptr, duration, XR_FREQUENCY_UNSPECIFIED, std::min(strength, 1.0f)};
        r = XR_APP(xrApplyHapticFeedback)(runtime().session, &info, reinterpret_cast<const XrHapticBaseHeader*>(&effect));
    } else {
        r = XR_APP(xrStopHapticFeedback)(runtime().session, &info);
    }
    return XR_SUCCEEDED(r) ? kSuccess : kErrorInvalidOperation;
}
// Lasts until the app sets another one: longer than any app leaves it.
int32_t vibrate_simple(uint64_t mobile, uint32_t device, float strength) { return vibrate(mobile, device, strength, 2000000000); }
int32_t vibrate_buffer(uint64_t mobile, uint32_t device, const HapticBuffer* buffer) {
    if (!mobile || !buffer || !buffer->data || buffer->samples > kHapticSamples) return kErrorInvalidParameter;
    if (!buffer->samples) return buffer->terminated ? vibrate(mobile, device, 0, 0) : kSuccess;
    std::lock_guard<std::mutex> held(g_input.lock);
    bool bare;
    const int hand = device_hand(device, &bare);
    if (hand < 0 || bare) return kErrorDeviceUnavailable;
    float amplitudes[kHapticSamples];
    for (uint32_t i = 0; i < buffer->samples; ++i) amplitudes[i] = static_cast<float>(buffer->data[i]) / 255;
    XrHapticAmplitudeEnvelopeVibrationFB effect{XR_TYPE_HAPTIC_AMPLITUDE_ENVELOPE_VIBRATION_FB, nullptr,
                                                static_cast<XrDuration>(buffer->samples) * kHapticMs * 1000000, buffer->samples, amplitudes};
    XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO, nullptr, g_input.haptic, g_input.hands[hand].path};
    const XrResult r = XR_APP(xrApplyHapticFeedback)(runtime().session, &info, reinterpret_cast<const XrHapticBaseHeader*>(&effect));
    return XR_SUCCEEDED(r) ? kSuccess : kErrorInvalidOperation;
}
int32_t vibrate_channel(uint64_t mobile, uint32_t device, const HapticBuffer* buffer, uint8_t) { return vibrate_buffer(mobile, device, buffer); }

// --- hands --------------------------------------------------------------------------------

int32_t hand_pose(uint64_t mobile, uint32_t device, double seconds, HandPose* out) {
    if (!mobile || !out || out->version != kHandVersion1) return kErrorInvalidParameter;
    std::lock_guard<std::mutex> held(g_input.lock);
    bool bare;
    const int hand = device_hand(device, &bare);
    if (hand < 0 || !bare) return kErrorDeviceUnavailable;
    HandPose pose{};
    pose.version = kHandVersion1;
    pose.root.orientation.w = pose.scale = 1;
    for (Quat& q : pose.bones) q.w = 1;
    XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
    if (joints_of(hand, seconds, joints)) fill_hand(hand == kLeft, joints, &pose);
    pose.sample_time = seconds_now();
    pose.requested_time = seconds > 0 ? seconds : pose.sample_time;
    *out = pose;
    return kSuccess;
}
int32_t hand_skeleton(uint64_t mobile, int32_t handedness, HandSkeleton* out) {
    if (!mobile || !out || out->version != kHandVersion1 || (handedness != 1 && handedness != 2)) return kErrorInvalidParameter;
    fill_skeleton(handedness == 1, out);
    return kSuccess;
}
int32_t hand_mesh(uint64_t mobile, int32_t handedness, HandMesh* out) {
    if (!mobile || !out || out->version != kHandVersion1 || (handedness != 1 && handedness != 2)) return kErrorInvalidParameter;
    fill_mesh(handedness == 1, out);
    return kSuccess;
}
int32_t device_skeleton(uint64_t mobile, uint32_t device, HandSkeleton* out) { return hand_skeleton(mobile, static_cast<int32_t>(device - kHandDevices + 1), out); }
int32_t device_mesh(uint64_t mobile, uint32_t device, HandMesh* out) { return hand_mesh(mobile, static_cast<int32_t>(device - kHandDevices + 1), out); }

int32_t accept(uint64_t, uint64_t) { return kSuccess; }
int32_t no_device(uint64_t, uint64_t, uint64_t) { return kErrorNoDevice; }

}  // namespace

void start_input() {
    Runtime& rt = runtime();
    std::lock_guard<std::mutex> held(g_input.lock);
    if (g_input.ready) return;
    Input& in = g_input;
    in.hands[kLeft].path = path_of("/user/hand/left");
    in.hands[kRight].path = path_of("/user/hand/right");
    const XrPath both[2] = {in.hands[0].path, in.hands[1].path};
    XrActionSetCreateInfo set{XR_TYPE_ACTION_SET_CREATE_INFO, nullptr, "vrapi", "Controls", 0};
    if (XR_FAILED(XR_APP(xrCreateActionSet)(rt.instance, &set, &in.set))) return;
    std::vector<XrActionSuggestedBinding> bindings;
    const auto add = [&](XrAction* action, const char* name, const char* shown, XrActionType type, std::initializer_list<const char*> paths) {
        XrActionCreateInfo info{XR_TYPE_ACTION_CREATE_INFO};
        std::strncpy(info.actionName, name, sizeof info.actionName - 1);
        std::strncpy(info.localizedActionName, shown, sizeof info.localizedActionName - 1);
        info.actionType = type;
        info.countSubactionPaths = 2;
        info.subactionPaths = both;
        *action = XR_NULL_HANDLE;
        if (XR_FAILED(XR_APP(xrCreateAction)(in.set, &info, action))) return;
        for (const char* path : paths) {
            if (path[0] == '/') bindings.push_back({*action, path_of(path)});
            else for (const char* side : {"/user/hand/left/", "/user/hand/right/"}) bindings.push_back({*action, path_of(std::string(side) + path)});
        }
    };
    const char* const x = "/user/hand/left/input/x/", *const y = "/user/hand/left/input/y/", *const a = "/user/hand/right/input/a/", *const b = "/user/hand/right/input/b/";
    const auto with = [](const char* base, const char* what) { return std::string(base) + what; };
    add(&in.trigger, "trigger", "Trigger", XR_ACTION_TYPE_FLOAT_INPUT, {"input/trigger/value"});
    add(&in.squeeze, "grip", "Grip", XR_ACTION_TYPE_FLOAT_INPUT, {"input/squeeze/value"});
    add(&in.stick, "thumbstick", "Thumbstick", XR_ACTION_TYPE_VECTOR2F_INPUT, {"input/thumbstick"});
    add(&in.stick_click, "thumbstick_click", "Thumbstick click", XR_ACTION_TYPE_BOOLEAN_INPUT, {"input/thumbstick/click"});
    add(&in.primary, "primary", "A / X", XR_ACTION_TYPE_BOOLEAN_INPUT, {with(x, "click").c_str(), with(a, "click").c_str()});
    add(&in.secondary, "secondary", "B / Y", XR_ACTION_TYPE_BOOLEAN_INPUT, {with(y, "click").c_str(), with(b, "click").c_str()});
    add(&in.menu, "menu", "Menu", XR_ACTION_TYPE_BOOLEAN_INPUT, {"/user/hand/left/input/menu/click"});
    add(&in.touch_primary, "primary_touch", "A / X touch", XR_ACTION_TYPE_BOOLEAN_INPUT, {with(x, "touch").c_str(), with(a, "touch").c_str()});
    add(&in.touch_secondary, "secondary_touch", "B / Y touch", XR_ACTION_TYPE_BOOLEAN_INPUT, {with(y, "touch").c_str(), with(b, "touch").c_str()});
    add(&in.touch_trigger, "trigger_touch", "Trigger touch", XR_ACTION_TYPE_BOOLEAN_INPUT, {"input/trigger/touch"});
    add(&in.touch_stick, "thumbstick_touch", "Thumbstick touch", XR_ACTION_TYPE_BOOLEAN_INPUT, {"input/thumbstick/touch"});
    add(&in.touch_rest, "thumbrest_touch", "Thumb rest touch", XR_ACTION_TYPE_BOOLEAN_INPUT, {"input/thumbrest/touch"});
    add(&in.grip, "grip_pose", "Hand", XR_ACTION_TYPE_POSE_INPUT, {"input/grip/pose"});
    add(&in.aim, "aim_pose", "Pointer", XR_ACTION_TYPE_POSE_INPUT, {"input/aim/pose"});
    add(&in.haptic, "haptic", "Vibration", XR_ACTION_TYPE_VIBRATION_OUTPUT, {"output/haptic"});
    XrInteractionProfileSuggestedBinding suggested{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, nullptr, path_of("/interaction_profiles/oculus/touch_controller"),
                                                   static_cast<uint32_t>(bindings.size()), bindings.data()};
    XrResult r = XR_APP(xrSuggestInteractionProfileBindings)(rt.instance, &suggested);
    if (XR_FAILED(r)) LOGW("vrapi", "controller bindings refused: %d", r);
    XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, nullptr, 1, &in.set};
    r = XR_APP(xrAttachSessionActionSets)(rt.session, &attach);
    if (XR_FAILED(r)) {
        LOGW("vrapi", "no controllers: %d", r);
        return;
    }
    for (int hand = 0; hand < 2; ++hand) {
        XrActionSpaceCreateInfo space{XR_TYPE_ACTION_SPACE_CREATE_INFO, nullptr, in.grip, in.hands[hand].path, {{0, 0, 0, 1}, {0, 0, 0}}};
        XR_APP(xrCreateActionSpace)(rt.session, &space, &in.hands[hand].grip);
        space.action = in.aim;
        XR_APP(xrCreateActionSpace)(rt.session, &space, &in.hands[hand].aim);
        if (!rt.has_hands) continue;
        XrHandTrackerCreateInfoEXT tracker{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT, nullptr, hand == kLeft ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT, XR_HAND_JOINT_SET_DEFAULT_EXT};
        if (XR_FAILED(XR_APP(xrCreateHandTrackerEXT)(rt.session, &tracker, &in.hands[hand].tracker))) in.hands[hand].tracker = XR_NULL_HANDLE;
    }
    in.ready = true;
}

void stop_input() {
    std::lock_guard<std::mutex> held(g_input.lock);
    g_input.ready = false;
    for (Hand& h : g_input.hands) {
        if (h.tracker) XR_APP(xrDestroyHandTrackerEXT)(h.tracker);
        h = {};
    }
    if (g_input.set) XR_APP(xrDestroyActionSet)(g_input.set);
    g_input.set = XR_NULL_HANDLE;
    g_input.synced = 0;
}

void register_input(HostLibrary& lib) {
    lib.fn<&enumerate_devices>("vrapi_EnumerateInputDevices");
    lib.fn<&capabilities>("vrapi_GetInputDeviceCapabilities");
    lib.fn<&input_state>("vrapi_GetCurrentInputState");
    lib.fn<&input_state2>("vrapi_GetCurrentInputState2");
    lib.fn<&tracking_state>("vrapi_GetInputTrackingState");
    lib.fn<&vibrate_simple>("vrapi_SetHapticVibrationSimple");
    lib.fn<&vibrate_buffer>("vrapi_SetHapticVibrationBuffer");
    lib.fn<&vibrate_channel>("vrapi_SetHapticVibrationBufferChannel");
    for (const char* name : {"vrapi_GetHandPose", "vrapi_HandGetPose"}) lib.fn<&hand_pose>(name);
    for (const char* name : {"vrapi_GetHandSkeleton", "vrapi_GetSkeletonForHand"}) lib.fn<&hand_skeleton>(name);
    for (const char* name : {"vrapi_GetHandMesh", "vrapi_GetMeshForHand"}) lib.fn<&hand_mesh>(name);
    lib.fn<&device_skeleton>("vrapi_HandGetSkeleton");
    lib.fn<&device_mesh>("vrapi_HandGetMesh");
    lib.fn<&accept>("vrapi_SetRemoteEmulation");
    lib.fn<&accept>("vrapi_RecenterInputPose");
    lib.fn<&no_device>("vrapi_EnumerateSupportedTrackedObjectTypes_V1");
    lib.fn<&no_device>("vrapi_StartTrackingObjectType_V1");
    lib.fn<&no_device>("vrapi_StopTrackingObjectType_V1");
}

}  // namespace axrb::hle::vrapi
