#pragma once

// OpenXR with the Vulkan and timespec platform bindings, for Linux.
#include <time.h>
#include <vulkan/vulkan.h>
#define XR_USE_GRAPHICS_API_VULKAN
#define XR_USE_TIMESPEC
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include "pose_frame.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>

namespace axrb::linux_host {

const char* xr_result_name(XrResult result);
uint64_t monotonic_time_ns();

inline protocol::Pose to_protocol_pose(const XrPosef& pose)
{
    return {pose.position.x, pose.position.y, pose.position.z,
            pose.orientation.x, pose.orientation.y, pose.orientation.z, pose.orientation.w};
}

inline XrPosef to_xr_pose(const protocol::Pose& pose)
{
    XrPosef out{};
    out.position = {pose.x, pose.y, pose.z};
    out.orientation = {pose.qx, pose.qy, pose.qz, pose.qw};
    return out;
}

// The OpenXR loader is opened at run time, as on Windows, so the host starts
// (and reports a clear error) on systems without one. AXRB_OPENXR_LOADER
// selects a specific loader library.
class OpenXrLoader {
public:
    ~OpenXrLoader()
    {
        if (library_) dlclose(library_);
    }

    bool load()
    {
        auto try_load = [&](const char* name, const char* source) {
            library_ = dlopen(name, RTLD_NOW | RTLD_LOCAL);
            std::fprintf(stderr, "AXRB OpenXR: %s loader \"%s\": %s%s%s\n", source, name,
                library_ ? "loaded" : "failed", library_ ? "" : " - ", library_ ? "" : dlerror());
        };
        if (const char* path = std::getenv("AXRB_OPENXR_LOADER"); path && *path) try_load(path, "AXRB_OPENXR_LOADER");
        if (!library_) try_load("libopenxr_loader.so.1", "system");
        if (!library_) try_load("libopenxr_loader.so", "system");
        if (!library_) {
            std::fprintf(stderr, "AXRB OpenXR: no loader could be loaded; install the OpenXR loader (libopenxr-loader1)\n");
            return false;
        }
        createInstance = reinterpret_cast<PFN_xrCreateInstance>(dlsym(library_, "xrCreateInstance"));
        getInstanceProcAddr = reinterpret_cast<PFN_xrGetInstanceProcAddr>(dlsym(library_, "xrGetInstanceProcAddr"));
        if (!createInstance || !getInstanceProcAddr) {
            std::fprintf(stderr, "AXRB OpenXR: loader is missing required exports\n");
            return false;
        }
        return true;
    }

    PFN_xrCreateInstance createInstance = nullptr;
    PFN_xrGetInstanceProcAddr getInstanceProcAddr = nullptr;

private:
    void* library_ = nullptr;
};

} // namespace axrb::linux_host
