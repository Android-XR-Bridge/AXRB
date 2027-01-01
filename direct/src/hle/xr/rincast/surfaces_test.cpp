// Shared images for platforms without IOSurfaces: only this process has them
// and the server is told ids that are made up. For tests.

#include "surfaces.h"

#include <atomic>

namespace axrb::hle::rincast {

namespace {

class PlainImages final : public SurfaceExport {
public:
    uint32_t transfers() const override { return RCAX_TRANSFER_SURFACE_ID; }
    bool create(const Vulkan& vk, const VkImageCreateInfo& info, uint32_t, SharedImage* out) override {
        static std::atomic<uint32_t> last{0x1000};
        if (!vk.create_image(info, &out->image, &out->memory)) return false;
        out->id = ++last;
        return true;
    }
    bool send_ports(const Surfaces&, const std::string&, const RcaxSurfaceTag&) override { return false; }
};

}  // namespace

std::unique_ptr<SurfaceExport> make_surface_export(Log) { return std::make_unique<PlainImages>(); }
std::vector<const char*> surface_device_extensions() { return {}; }

}  // namespace axrb::hle::rincast
