#pragma once
// A small OpenXR runtime inside AXRB that shows its frames through the RinCast
// streamer (rincast_axrb_bridge.h), without SteamVR and without any other
// OpenXR runtime. libopenxr.cpp uses it in place of the PC's when
// AXRB_XR_BACKEND says so.
//
//   RINCAST_BRIDGE_SOCKET=<path>   the server's socket (default /tmp/rincast-axrb-bridge.sock)
//   AXRB_RINCAST_WAIT=<seconds>    how long xrGetSystem waits for the server and
//                                  its headset, counted from xrCreateInstance (default 10)
//   AXRB_RINCAST_PROBE=<x,y ...>   logs the colours of the submitted pictures at
//                                  these points (0..1 of each eye) when they change. Slow.

#include "vulkan.h"

#include <openxr/openxr.h>

namespace axrb::hle::rincast {

// The runtime's only entrance.
PFN_xrGetInstanceProcAddr xr_entry();

// The vkGetInstanceProcAddr for applications that do not name one (those of
// XR_KHR_vulkan_enable). Without it the system's Vulkan library is loaded.
void use_vulkan(PFN_vkGetInstanceProcAddr gipa);

// The IOSurfaceRef of a swapchain's image, for drawing into it with another
// API than Vulkan (ANGLE's EGL_ANGLE_iosurface_client_buffer); the swapchain
// owns it. Null: it has none, as it is not one the server can be given, or
// this is not macOS.
void* iosurface_of(XrSwapchain swapchain, uint32_t index);

}  // namespace axrb::hle::rincast
