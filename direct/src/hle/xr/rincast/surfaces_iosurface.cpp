// Shared images on macOS: an IOSurface per image, which MoltenVK uses as the
// storage of a VkImage (VK_EXT_metal_objects), and which the server gets as a
// Mach port or, if that fails, by its global id.

#define VK_USE_PLATFORM_METAL_EXT 1
#include "surfaces.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <mach/mach.h>
#include <servers/bootstrap.h>

namespace axrb::hle::rincast {

namespace {

// A server that does not receive is not waited for longer: a port queues only
// a few messages, and mach_msg would block for ever on a full one.
constexpr mach_msg_timeout_t kSendTimeout = 1000;  // ms

constexpr uint32_t code(const char (&c)[5]) {
    return static_cast<uint32_t>(c[0]) << 24 | static_cast<uint32_t>(c[1]) << 16 | static_cast<uint32_t>(c[2]) << 8 | static_cast<uint32_t>(c[3]);
}

IOSurfaceRef make_surface(uint32_t width, uint32_t height, uint32_t format) {
    const uint32_t pixel = format == RCAX_FORMAT_RGBA16_FLOAT ? code("RGhA") : format == RCAX_FORMAT_RGBA8_UNORM ? code("RGBA") : code("BGRA");
    const int64_t texel = format == RCAX_FORMAT_RGBA16_FLOAT ? 8 : 4;
    const int64_t row = static_cast<int64_t>(IOSurfaceAlignProperty(kIOSurfaceBytesPerRow, static_cast<size_t>(width * texel)));
    const int64_t size = static_cast<int64_t>(IOSurfaceAlignProperty(kIOSurfaceAllocSize, static_cast<size_t>(row * height)));
    CFMutableDictionaryRef properties = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!properties) return nullptr;
    const auto set = [&](CFStringRef key, int64_t value) {
        CFNumberRef number = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &value);
        CFDictionarySetValue(properties, key, number);
        CFRelease(number);
    };
    set(kIOSurfaceWidth, width);
    set(kIOSurfaceHeight, height);
    set(kIOSurfaceBytesPerElement, texel);
    set(kIOSurfaceBytesPerRow, row);
    set(kIOSurfaceAllocSize, size);
    set(kIOSurfacePixelFormat, pixel);
    // For RCAX_TRANSFER_SURFACE_ID: whether that is needed is known only when a
    // server has answered, and a surface cannot be made global later.
    // Deprecated since macOS 10.11, but there is no other way to share by id.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    CFDictionarySetValue(properties, kIOSurfaceIsGlobal, kCFBooleanTrue);
#pragma clang diagnostic pop
    IOSurfaceRef surface = IOSurfaceCreate(properties);
    CFRelease(properties);
    return surface;
}

class IOSurfaces final : public SurfaceExport {
public:
    explicit IOSurfaces(Log log) : log_(std::move(log)) {}

    uint32_t transfers() const override { return RCAX_TRANSFER_MACH_PORT | RCAX_TRANSFER_SURFACE_ID; }

    bool create(const Vulkan& vk, const VkImageCreateInfo& info, uint32_t format, SharedImage* out) override {
        IOSurfaceRef surface = make_surface(info.extent.width, info.extent.height, format);
        if (!surface) {
            log_(Level::Error, "IOSurfaceCreate failed for " + std::to_string(info.extent.width) + "x" + std::to_string(info.extent.height));
            return false;
        }
        std::shared_ptr<void> held(surface, [](void* s) { CFRelease(static_cast<IOSurfaceRef>(s)); });
        VkImportMetalIOSurfaceInfoEXT import{};
        import.sType = VK_STRUCTURE_TYPE_IMPORT_METAL_IO_SURFACE_INFO_EXT;
        import.pNext = info.pNext;
        import.ioSurface = surface;
        VkImageCreateInfo with = info;
        with.pNext = &import;
        // The memory is bound because Vulkan wants it; the texels are the surface's.
        if (!vk.create_image(with, &out->image, &out->memory)) {
            log_(Level::Error, "the Vulkan device makes no image of an IOSurface (VK_EXT_metal_objects)");
            return false;
        }
        out->id = IOSurfaceGetID(surface);
        out->surface = std::move(held);
        return true;
    }

    bool send_ports(const Surfaces& surfaces, const std::string& service, const RcaxSurfaceTag& first) override {
        mach_port_t server = MACH_PORT_NULL;
        const kern_return_t found = bootstrap_look_up(bootstrap_port, service.c_str(), &server);
        if (found != KERN_SUCCESS) {
            log_(Level::Warn, "no Mach service " + service + " (" + std::to_string(found) + ")");
            return false;
        }
        bool ok = true;
        for (size_t i = 0; ok && i < surfaces.images.size(); ++i) {
            const auto surface = static_cast<IOSurfaceRef>(surfaces.images[i].surface.get());
            const mach_port_t port = surface ? IOSurfaceCreateMachPort(surface) : MACH_PORT_NULL;
            if (port == MACH_PORT_NULL) {
                ok = false;
                break;
            }
            RcaxMachSurfaceMessage message{};
            message.header.msgh_bits = MACH_MSGH_BITS_SET(MACH_MSG_TYPE_COPY_SEND, 0, 0, MACH_MSGH_BITS_COMPLEX);
            message.header.msgh_size = sizeof message;
            message.header.msgh_remote_port = server;
            message.header.msgh_local_port = MACH_PORT_NULL;
            message.header.msgh_id = RCAX_MACH_MESSAGE_ID;
            message.body.msgh_descriptor_count = 1;
            message.surface.name = port;
            message.surface.disposition = MACH_MSG_TYPE_MOVE_SEND;
            message.surface.type = MACH_MSG_PORT_DESCRIPTOR;
            message.tag = first;
            message.tag.image_index = first.image_index + static_cast<uint32_t>(i);
            const mach_msg_return_t sent = mach_msg(&message.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof message, 0, MACH_PORT_NULL, kSendTimeout, MACH_PORT_NULL);
            if (sent != MACH_MSG_SUCCESS) {
                log_(Level::Warn, "surface " + std::to_string(i) + " not sent to " + service + " (" + std::to_string(sent) + ")");
                // After a timeout the kernel hands the message back as if it was
                // received, with rights of its own in it; after other errors the
                // right is still the one it was made with.
                if (sent == MACH_SEND_TIMED_OUT) mach_msg_destroy(&message.header);
                else mach_port_deallocate(mach_task_self(), port);
                ok = false;
            }
        }
        mach_port_deallocate(mach_task_self(), server);
        return ok;
    }

private:
    const Log log_;
};

}  // namespace

std::unique_ptr<SurfaceExport> make_surface_export(Log log) { return std::make_unique<IOSurfaces>(std::move(log)); }
std::vector<const char*> surface_device_extensions() { return {VK_EXT_METAL_OBJECTS_EXTENSION_NAME}; }

}  // namespace axrb::hle::rincast
