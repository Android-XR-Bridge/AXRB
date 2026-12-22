#pragma once

namespace axrb::hle::xr {

// The OpenXR runtime as a library of its own, for loaders the app brings:
// xr_module.cpp gives the runtime broker its path.
inline constexpr const char* kRuntimeLibrary = "libaxrb_openxr_runtime.so";

// Registers the XR module's libraries: libopenxr_loader.so, the runtime behind
// it, libovrplatformloader.so and libvrapi.so.
void register_libraries();

void register_libopenxr();
void register_libovrplatform();
void register_libvrapi();

}  // namespace axrb::hle::xr
