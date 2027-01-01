#pragma once
// Images another process can read: how one is made, and how it gets there.
// surfaces_iosurface.cpp does it with IOSurfaces (macOS); surfaces_test.cpp,
// for every other platform, makes plain images with ids nobody can look up, so
// that the rest of the runtime runs and is tested there.

#include "client.h"
#include "vulkan.h"

#include <memory>
#include <string>
#include <vector>

namespace axrb::hle::rincast {

struct SharedImage {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint32_t id = 0;                // IOSurfaceGetID
    std::shared_ptr<void> surface;  // the IOSurfaceRef, retained; null in tests
};

class SurfaceExport {
public:
    virtual ~SurfaceExport() = default;
    virtual uint32_t transfers() const = 0;  // RCAX_TRANSFER_* it can do
    // `info` is a 2D image with one mip and one array layer; its VkFormat has
    // the texels of `format`.
    virtual bool create(const Vulkan& vk, const VkImageCreateInfo& info, uint32_t format, SharedImage* out) = 0;
    // Outside::send_ports of the client.
    virtual bool send_ports(const Surfaces& surfaces, const std::string& service, const RcaxSurfaceTag& first) = 0;
};
std::unique_ptr<SurfaceExport> make_surface_export(Log log);

// Device extensions create() needs where there are any.
std::vector<const char*> surface_device_extensions();

}  // namespace axrb::hle::rincast
