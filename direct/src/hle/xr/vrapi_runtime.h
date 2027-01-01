#pragma once
// What the parts of libvrapi.so share: the OpenXR instance and session VrApi
// is built on (libvrapi.cpp) and its controllers and hands (vrapi_input.cpp).

#include "vrapi_layers.h"
#include "xr_api.h"

#include "../hle.h"

#include <atomic>
#include <mutex>

namespace axrb::hle::vrapi {

constexpr uint64_t kMobile = 0x4F56524D;  // the one ovrMobile: apps only pass it back

struct Runtime {
    // Changes of what follows. Not held while a frame is waited for.
    std::recursive_mutex lock;
    int32_t users = 0;  // vrapi_Initialize without vrapi_Shutdown
    int32_t minor = 0;  // of the VrApi version the app was built with
    XrInstance instance = XR_NULL_HANDLE;
    XrSystemId system = XR_NULL_SYSTEM_ID;
    std::atomic<XrSession> session{XR_NULL_HANDLE};
    std::atomic<bool> focused{false};
    XrSpace local = XR_NULL_HANDLE, view = XR_NULL_HANDLE, floor = XR_NULL_HANDLE, stage = XR_NULL_HANDLE;
    bool has_hands = false;

    // An Oculus Go app: it knows one remote with a trackpad.
    bool go() const { return minor > 0 && minor < 19; }
};
Runtime& runtime();

double seconds_now();
XrTime xr_time(double seconds);  // 0: now
double seconds_of(XrTime time);

// The app's space in LOCAL.
XrPosef tracking_base();
// Where `space` is in the app's space, as VrApi reports it.
bool locate(XrSpace space, double seconds, RigidBodyPose* out, uint32_t* status);

uint8_t recenter_count();

// vrapi_input.cpp. Once per session, before it begins.
void start_input();
void stop_input();  // its objects went with the session or instance
void register_input(HostLibrary& lib);

}  // namespace axrb::hle::vrapi
