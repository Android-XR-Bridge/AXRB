// The whole RinCast backend as an application sees it: OpenXR through
// xr_entry(), pictures drawn on a real Vulkan device, and the fake server at
// the other end of the socket. The colours the server would encode come from
// AXRB_RINCAST_PROBE. Exits with 77 where there is no Vulkan device.

#include "check.h"
#include "fake_server.h"
#include "hle/xr/rincast/poses.h"
#include "hle/xr/rincast/runtime.h"
#include "log_capture.h"

#define XR_USE_GRAPHICS_API_VULKAN 1
#if defined(_WIN32)
#include <windows.h>
#include <unknwn.h>
#define XR_USE_PLATFORM_WIN32 1
#else
#include <ctime>
#include <dlfcn.h>
#define XR_USE_TIMESPEC 1
#endif
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

using namespace axrb::hle::rincast;
using namespace std::chrono_literals;

namespace {

constexpr uint32_t kW = 256, kH = 240;  // of an eye
constexpr XrPosef kHere{{0, 0, 0, 1}, {0, 0, 0}};
int64_t now() { return FakeServer::now_ns(); }

void set_env(const char* name, const std::string& value) {
#if defined(_WIN32)
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

XrInstance g_instance = XR_NULL_HANDLE;
template <class F>
F command(const char* name) {
    PFN_xrVoidFunction f = nullptr;
    if (xr_entry()(g_instance, name, &f) != XR_SUCCESS) std::printf("no %s\n", name);
    return reinterpret_cast<F>(f);
}
#define XR(name) command<PFN_##name>(#name)
#define OK(...) CHECK((__VA_ARGS__) == XR_SUCCESS)

PFN_vkGetInstanceProcAddr system_gipa() {
#if defined(_WIN32)
    HMODULE m = LoadLibraryW(L"vulkan-1.dll");
    return m ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(m, "vkGetInstanceProcAddr")) : nullptr;
#else
    if (const char* named = std::getenv("AXRB_VULKAN_LIBRARY"); named && named[0])
        if (void* m = dlopen(named, RTLD_NOW)) return reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(m, "vkGetInstanceProcAddr"));
    for (const char* name : {"libvulkan.so.1", "libvulkan.dylib", "libMoltenVK.dylib",
                             "/opt/homebrew/lib/libMoltenVK.dylib", "/usr/local/lib/libMoltenVK.dylib",
                             "/opt/homebrew/lib/libvulkan.1.dylib", "/usr/local/lib/libvulkan.1.dylib"})
        if (void* m = dlopen(name, RTLD_NOW)) return reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(m, "vkGetInstanceProcAddr"));
    return nullptr;
#endif
}

using Rgb = std::array<int, 3>;
Rgb hex(const std::string& s) {
    const int v = static_cast<int>(std::strtol(s.c_str(), nullptr, 16));
    return {v >> 16 & 255, v >> 8 & 255, v & 255};
}
bool alike(const Rgb& a, const Rgb& b, int by) {
    return std::abs(a[0] - b[0]) <= by && std::abs(a[1] - b[1]) <= by && std::abs(a[2] - b[2]) <= by;
}
float linear(int v) {
    const float f = static_cast<float>(v) / 255;
    return f <= 0.04045f ? f / 12.92f : std::pow((f + 0.055f) / 1.055f, 2.4f);
}
int encoded(float f) { return static_cast<int>(std::lround(255 * (f <= 0.0031308f ? f * 12.92f : 1.055f * std::pow(f, 1 / 2.4f) - 0.055f))); }

constexpr Rgb kRed{200, 10, 20}, kGreen{10, 180, 30}, kBlue{30, 20, 220}, kGrey{128, 128, 128}, kYellow{240, 230, 10};

// The application.
struct App {
    // Vulkan
    PFN_vkGetInstanceProcAddr gipa = system_gipa();
    VkInstance vk_instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    Vulkan vk;
    VkCommandPool pool = VK_NULL_HANDLE;
    std::vector<std::pair<VkBuffer, VkDeviceMemory>> uploads;
    // OpenXR
    XrSystemId system = 0;
    XrSession session = XR_NULL_HANDLE;
    XrSpace stage = XR_NULL_HANDLE, local = XR_NULL_HANDLE, floor = XR_NULL_HANDLE, view = XR_NULL_HANDLE;
    XrSessionState state = XR_SESSION_STATE_UNKNOWN;
    std::vector<XrSessionState> states;
    std::vector<XrEventDataBuffer> events;  // all others
    XrFrameState frame{XR_TYPE_FRAME_STATE, nullptr, 0, 0, XR_FALSE};
    XrView views[2]{};

    static XrResult create_instance(std::vector<const char*> extensions, XrVersion version = XR_API_VERSION_1_0) {
        XrInstanceCreateInfo info{};
        info.type = XR_TYPE_INSTANCE_CREATE_INFO;
        std::strcpy(info.applicationInfo.applicationName, "runtime test");
        info.applicationInfo.apiVersion = version;
        info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
        info.enabledExtensionNames = extensions.data();
        g_instance = XR_NULL_HANDLE;
        return XR(xrCreateInstance)(&info, &g_instance);
    }
    static XrResult get_system(XrSystemId* out) {
        XrSystemGetInfo info{XR_TYPE_SYSTEM_GET_INFO, nullptr, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
        return XR(xrGetSystem)(g_instance, &info, out);
    }

    // The device by way of XR_KHR_vulkan_enable2, or of XR_KHR_vulkan_enable.
    // False: there is no Vulkan here.
    bool create_device(bool enable2) {
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "runtime test", 1, nullptr, 0, VK_API_VERSION_1_1};
        VkInstanceCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ici.pApplicationInfo = &app;
        if (!gipa) return false;
        XrGraphicsRequirementsVulkanKHR needs{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR, nullptr, 0, 0};
        VkResult r = VK_ERROR_INITIALIZATION_FAILED;
        if (enable2) {
            OK(XR(xrGetVulkanGraphicsRequirements2KHR)(g_instance, system, &needs));
            XrVulkanInstanceCreateInfoKHR info{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR, nullptr, system, 0, gipa, &ici, nullptr};
            OK(XR(xrCreateVulkanInstanceKHR)(g_instance, &info, &vk_instance, &r));
            if (r != VK_SUCCESS) return false;
            XrVulkanGraphicsDeviceGetInfoKHR get{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR, nullptr, system, vk_instance};
            if (XR(xrGetVulkanGraphicsDevice2KHR)(g_instance, &get, &physical) != XR_SUCCESS) return false;
        } else {
            OK(XR(xrGetVulkanGraphicsRequirementsKHR)(g_instance, system, &needs));
            uint32_t n = 0;
            char names[256];
            OK(XR(xrGetVulkanInstanceExtensionsKHR)(g_instance, system, sizeof names, &n, names));
            OK(XR(xrGetVulkanDeviceExtensionsKHR)(g_instance, system, sizeof names, &n, names));
            if (reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"))(&ici, nullptr, &vk_instance) != VK_SUCCESS) return false;
            if (XR(xrGetVulkanGraphicsDeviceKHR)(g_instance, system, vk_instance, &physical) != XR_SUCCESS) return false;
        }
        CHECK(needs.maxApiVersionSupported >= XR_MAKE_VERSION(1, 1, 0));
        const auto families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(gipa(vk_instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
        uint32_t n = 0;
        families(physical, &n, nullptr);
        std::vector<VkQueueFamilyProperties> all(n);
        families(physical, &n, all.data());
        uint32_t family = 0;
        while (family < n && !(all[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
        const float priority = 1;
        VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &priority};
        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &queue;
        if (enable2) {
            XrVulkanDeviceCreateInfoKHR info{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR, nullptr, system, 0, gipa, physical, &dci, nullptr};
            OK(XR(xrCreateVulkanDeviceKHR)(g_instance, &info, &vk.device, &r));
        } else {
            r = reinterpret_cast<PFN_vkCreateDevice>(gipa(vk_instance, "vkCreateDevice"))(physical, &dci, nullptr, &vk.device);
        }
        if (r != VK_SUCCESS) return false;
        vk.instance = vk_instance;
        vk.physical = physical;
        vk.family = family;
        if (!vk.load(gipa, 0)) return false;
        std::printf("on %s\n", vk.properties.deviceName);
        const VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, family};
        return vk.CreateCommandPool(vk.device, &pci, nullptr, &pool) == VK_SUCCESS;
    }

    void create_session() {
        XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR, nullptr, vk_instance, physical, vk.device, vk.family, 0};
        XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, system};
        OK(XR(xrCreateSession)(g_instance, &info, &session));
        const auto space = [&](XrReferenceSpaceType type) {
            XrReferenceSpaceCreateInfo create{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, type, kHere};
            XrSpace out = XR_NULL_HANDLE;
            OK(XR(xrCreateReferenceSpace)(session, &create, &out));
            return out;
        };
        stage = space(XR_REFERENCE_SPACE_TYPE_STAGE);
        local = space(XR_REFERENCE_SPACE_TYPE_LOCAL);
        floor = space(XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR);
        view = space(XR_REFERENCE_SPACE_TYPE_VIEW);
    }
    void begin() {
        CHECK(XR(xrBeginSession)(session, nullptr) == XR_ERROR_VALIDATION_FAILURE);
        poll();
        CHECK(state == XR_SESSION_STATE_READY);
        const XrSessionBeginInfo info{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
        OK(XR(xrBeginSession)(session, &info));
    }

    void poll() {
        XrEventDataBuffer e{};
        e.type = XR_TYPE_EVENT_DATA_BUFFER;
        while (XR(xrPollEvent)(g_instance, &e) == XR_SUCCESS) {
            if (e.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                state = reinterpret_cast<const XrEventDataSessionStateChanged&>(e).state;
                states.push_back(state);
            } else {
                events.push_back(e);
            }
            e.type = XR_TYPE_EVENT_DATA_BUFFER;
        }
    }
    bool event(XrStructureType type) const {
        return std::any_of(events.begin(), events.end(), [&](const XrEventDataBuffer& e) { return e.type == type; });
    }

    // --- swapchains and paint
    struct Chain {
        XrSwapchain handle = XR_NULL_HANDLE;
        uint32_t width = 0, height = 0, layers = 1;
        int64_t format = 0;
        std::vector<VkImage> images;
        uint32_t index = 0;
    };
    Chain chain(int64_t format, uint32_t width, uint32_t height, uint32_t layers = 1, XrSwapchainCreateFlags flags = 0) {
        Chain c{XR_NULL_HANDLE, width, height, layers, format, {}, 0};
        XrSwapchainCreateInfo info{};
        info.type = XR_TYPE_SWAPCHAIN_CREATE_INFO;
        info.createFlags = flags;
        info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        info.format = format;
        info.sampleCount = info.faceCount = info.mipCount = 1;
        info.width = width;
        info.height = height;
        info.arraySize = layers;
        OK(XR(xrCreateSwapchain)(session, &info, &c.handle));
        uint32_t n = 0;
        OK(XR(xrEnumerateSwapchainImages)(c.handle, 0, &n, nullptr));
        std::vector<XrSwapchainImageVulkanKHR> images(n, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR, nullptr, VK_NULL_HANDLE});
        OK(XR(xrEnumerateSwapchainImages)(c.handle, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())));
        for (const auto& i : images) c.images.push_back(i.image);
        // Shared images are IOSurfaces on macOS; array, static and small ones
        // are not, and other systems have none.
        const bool shared = layers == 1 && !(flags & XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT) && width * 2 >= kW && height * 2 >= kH;
#if defined(__APPLE__)
        CHECK((iosurface_of(c.handle, 0) != nullptr) == shared);
#else
        CHECK(iosurface_of(c.handle, 0) == nullptr);
#endif
        return c;
    }
    XrResult acquire(Chain& c, XrDuration timeout = XR_INFINITE_DURATION) {
        OK(XR(xrAcquireSwapchainImage)(c.handle, nullptr, &c.index));
        const XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, timeout};
        return XR(xrWaitSwapchainImage)(c.handle, &wait);
    }
    void release(Chain& c) { OK(XR(xrReleaseSwapchainImage)(c.handle, nullptr)); }

    struct Patch {
        uint32_t layer;
        VkRect2D rect;
        Rgb color;
        int alpha = 255;
    };
    // Copies the patches' texels as they are into the acquired image, and
    // hands it back as an attachment, as OpenXR wants it.
    void paint(const Chain& c, const std::vector<Patch>& patches) {
        const bool bgra = c.format == VK_FORMAT_B8G8R8A8_SRGB || c.format == VK_FORMAT_B8G8R8A8_UNORM;
        size_t texels = 0;
        for (const Patch& p : patches) texels += p.rect.extent.width * p.rect.extent.height;
        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = texels * 4;
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VkBuffer buffer = VK_NULL_HANDLE;
        CHECK(vk.CreateBuffer(vk.device, &info, nullptr, &buffer) == VK_SUCCESS);
        VkMemoryRequirements need;
        vk.GetBufferMemoryRequirements(vk.device, buffer, &need);
        const VkDeviceMemory memory = vk.allocate(need, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
        vk.BindBufferMemory(vk.device, buffer, memory, 0);
        uploads.emplace_back(buffer, memory);
        void* at = nullptr;
        vk.MapMemory(vk.device, memory, 0, VK_WHOLE_SIZE, 0, &at);
        auto* out = static_cast<uint8_t*>(at);
        std::vector<VkBufferImageCopy> copies;
        for (const Patch& p : patches) {
            VkBufferImageCopy copy{};
            copy.bufferOffset = static_cast<VkDeviceSize>(out - static_cast<uint8_t*>(at));
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, p.layer, 1};
            copy.imageOffset = {p.rect.offset.x, p.rect.offset.y, 0};
            copy.imageExtent = {p.rect.extent.width, p.rect.extent.height, 1};
            copies.push_back(copy);
            for (size_t i = 0; i < static_cast<size_t>(p.rect.extent.width) * p.rect.extent.height; ++i, out += 4) {
                for (int k = 0; k < 3; ++k) out[bgra ? 2 - k : k] = static_cast<uint8_t>(p.color[static_cast<size_t>(k)]);
                out[3] = static_cast<uint8_t>(p.alpha);
            }
        }
        VkCommandBuffer commands = VK_NULL_HANDLE;
        const VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        vk.AllocateCommandBuffers(vk.device, &alloc, &commands);
        const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        vk.BeginCommandBuffer(commands, &begin);
        VkImageMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.srcAccessMask = b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = c.images[c.index];
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, c.layers};
        const auto barrier = [&] { vk.CmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b); };
        barrier();
        const auto copy = reinterpret_cast<PFN_vkCmdCopyBufferToImage>(vk.GetDeviceProcAddr(vk.device, "vkCmdCopyBufferToImage"));
        copy(commands, buffer, b.image, b.newLayout, static_cast<uint32_t>(copies.size()), copies.data());
        std::swap(b.oldLayout, b.newLayout);
        barrier();
        vk.EndCommandBuffer(commands);
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &commands;
        CHECK(vk.QueueSubmit(vk.queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS);
    }
    // Four fields of each eye's picture: which way up and which side.
    static std::vector<Patch> fields(uint32_t layer, int32_t x, const std::array<Rgb, 4>& colors) {
        std::vector<Patch> out;
        for (int i = 0; i < 4; ++i)
            out.push_back({layer, {{x + (i & 1) * static_cast<int32_t>(kW / 2), (i >> 1) * static_cast<int32_t>(kH / 2)}, {kW / 2, kH / 2}}, colors[static_cast<size_t>(i)]});
        return out;
    }

    // --- frames
    void wait_frame(XrSpace space = XR_NULL_HANDLE) {
        poll();
        frame.type = XR_TYPE_FRAME_STATE;
        OK(XR(xrWaitFrame)(session, nullptr, &frame));
        OK(XR(xrBeginFrame)(session, nullptr));
        locate(space ? space : stage);
    }
    void locate(XrSpace space) {
        const XrViewLocateInfo info{XR_TYPE_VIEW_LOCATE_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, frame.predictedDisplayTime, space};
        XrViewState vs{XR_TYPE_VIEW_STATE, nullptr, 0};
        uint32_t n = 0;
        OK(XR(xrLocateViews)(session, &info, &vs, 2, &n, views));
        CHECK(n == 2 && (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT));
    }
    XrResult end_frame(std::vector<const XrCompositionLayerBaseHeader*> layers) {
        const XrFrameEndInfo info{XR_TYPE_FRAME_END_INFO, nullptr, frame.predictedDisplayTime, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, static_cast<uint32_t>(layers.size()), layers.data()};
        return XR(xrEndFrame)(session, &info);
    }
    struct Projection {
        XrCompositionLayerProjectionView views[2]{};
        XrCompositionLayerProjection layer{};
        const XrCompositionLayerBaseHeader* base() {
            layer.views = views;
            return reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer);
        }
    };
    // Both eyes in one chain: in two array layers, or side by side.
    Projection projection(const Chain& c, XrSpace space = XR_NULL_HANDLE) const {
        Projection p;
        p.layer.type = XR_TYPE_COMPOSITION_LAYER_PROJECTION;
        p.layer.space = space ? space : stage;
        p.layer.viewCount = 2;
        for (int eye = 0; eye < 2; ++eye) {
            p.views[eye].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
            p.views[eye].pose = views[eye].pose;
            p.views[eye].fov = views[eye].fov;
            p.views[eye].subImage = {c.handle, {{c.layers == 2 ? 0 : eye * static_cast<int32_t>(kW), 0}, {static_cast<int32_t>(kW), static_cast<int32_t>(kH)}}, c.layers == 2 ? static_cast<uint32_t>(eye) : 0};
        }
        return p;
    }

    void destroy() {
        // Its swapchains may not be in use any more.
        reinterpret_cast<PFN_vkQueueWaitIdle>(vk.GetDeviceProcAddr(vk.device, "vkQueueWaitIdle"))(vk.queue);
        if (session) OK(XR(xrDestroySession)(session));
        session = XR_NULL_HANDLE;
    }
    void destroy_device() {
        if (!vk.device) return;
        for (const auto& [buffer, memory] : uploads) {
            vk.DestroyBuffer(vk.device, buffer, nullptr);
            vk.FreeMemory(vk.device, memory, nullptr);
        }
        vk.DestroyCommandPool(vk.device, pool, nullptr);
        reinterpret_cast<PFN_vkDestroyDevice>(vk.GetDeviceProcAddr(vk.device, "vkDestroyDevice"))(vk.device, nullptr);
        reinterpret_cast<PFN_vkDestroyInstance>(gipa(vk_instance, "vkDestroyInstance"))(vk_instance, nullptr);
        vk.device = VK_NULL_HANDLE;
    }
};

// The ten colours of the last probe: five points of the left eye, five of the right.
struct Probe {
    std::string head;
    std::vector<Rgb> colors;
};
Probe last_probe() {
    const std::string line = last_line_with("probe ");
    Probe p{line.substr(0, line.find(": ")), {}};
    for (size_t at = line.find(": "); (at = line.find(' ', at + 1)) != std::string::npos;)
        if (line.compare(at + 1, 5, "right") != 0 && line.compare(at + 1, 4, "left") != 0) p.colors.push_back(hex(line.substr(at + 1, 6)));
    return p;
}
constexpr const char* kProbe = "0.25,0.25 0.75,0.25 0.25,0.75 0.75,0.75 0.5,0.5";

void check_fields(const std::array<Rgb, 4>& left, const std::array<Rgb, 4>& right, int by) {
    const Probe p = last_probe();
    CHECK(p.colors.size() == 10);
    if (p.colors.size() != 10) return;
    for (size_t i = 0; i < 4; ++i) {
        CHECK(alike(p.colors[i], left[i], by));
        CHECK(alike(p.colors[5 + i], right[i], by));
    }
}

FakeOptions options(const std::string& path) {
    FakeOptions o;
    o.path = path;
    o.config = FakeOptions::default_config();
    o.config.eye_width = kW;
    o.config.eye_height = kH;
    return o;
}

// --- tests -------------------------------------------------------------------------------

void before_a_session() {
    uint32_t n = 0;
    OK(XR(xrEnumerateInstanceExtensionProperties)(nullptr, 0, &n, nullptr));
    std::vector<XrExtensionProperties> all(n, {XR_TYPE_EXTENSION_PROPERTIES, nullptr, {}, 0});
    OK(XR(xrEnumerateInstanceExtensionProperties)(nullptr, n, &n, all.data()));
    for (size_t i = 0; i < all.size(); ++i)
        for (size_t j = 0; j < i; ++j) CHECK(std::strcmp(all[i].extensionName, all[j].extensionName) != 0);
    CHECK(App::create_instance({"XR_NOT_an_extension"}) == XR_ERROR_EXTENSION_NOT_PRESENT);
    CHECK(App::create_instance({}, XR_MAKE_VERSION(1, 9, 0)) == XR_ERROR_API_VERSION_UNSUPPORTED);

    // Without a server: a second's patience (AXRB_RINCAST_WAIT), once.
    const int64_t start = now();
    OK(App::create_instance({}));
    XrSystemId system = 0;
    CHECK(App::get_system(&system) == XR_ERROR_FORM_FACTOR_UNAVAILABLE);
    const int64_t waited = now() - start;
    CHECK(waited > 900'000'000 && waited < 3'000'000'000);
    const int64_t again = now();
    CHECK(App::get_system(&system) == XR_ERROR_FORM_FACTOR_UNAVAILABLE && now() - again < 200'000'000);
    PFN_xrVoidFunction f = nullptr;
    CHECK(xr_entry()(g_instance, "xrGetDisplayRefreshRateFB", &f) == XR_ERROR_FUNCTION_UNSUPPORTED && !f);
    CHECK(xr_entry()(g_instance, "xrNoSuchThing", &f) == XR_ERROR_FUNCTION_UNSUPPORTED);
    char text[XR_MAX_RESULT_STRING_SIZE];
    OK(XR(xrResultToString)(g_instance, XR_ERROR_FORM_FACTOR_UNAVAILABLE, text));
    CHECK(std::string(text) == "XR_ERROR_FORM_FACTOR_UNAVAILABLE");
    OK(XR(xrDestroyInstance)(g_instance));
    CHECK(XR(xrGetSystem)(g_instance, nullptr, nullptr) == XR_ERROR_HANDLE_INVALID);
}

const std::vector<const char*> kAll = {
    XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME,
    XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME,
    XR_EXT_HAND_TRACKING_EXTENSION_NAME,
    XR_EXT_LOCAL_FLOOR_EXTENSION_NAME,
#if defined(_WIN32)
    XR_KHR_WIN32_CONVERT_PERFORMANCE_COUNTER_TIME_EXTENSION_NAME,
#else
    XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME,
#endif
};

void the_system(App& app) {
    XrSystemHandTrackingPropertiesEXT hands{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT, nullptr, XR_FALSE};
    XrSystemProperties p{};
    p.type = XR_TYPE_SYSTEM_PROPERTIES;
    p.next = &hands;
    OK(XR(xrGetSystemProperties)(g_instance, app.system, &p));
    CHECK(std::string(p.systemName) == "Fake Quest" && hands.supportsHandTracking && p.trackingProperties.positionTracking);
    XrViewConfigurationView v[2]{};
    uint32_t n = 0;
    OK(XR(xrEnumerateViewConfigurationViews)(g_instance, app.system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &n, v));
    CHECK(n == 2 && v[1].recommendedImageRectWidth == kW && v[1].recommendedImageRectHeight == kH && v[0].maxImageRectWidth == 4096);

    // One clock with the server.
    XrTime time = 0;
#if defined(_WIN32)
    LARGE_INTEGER c, back;
    QueryPerformanceCounter(&c);
    OK(XR(xrConvertWin32PerformanceCounterToTimeKHR)(g_instance, &c, &time));
    CHECK(std::llabs(time - now()) < 50'000'000);
    OK(XR(xrConvertTimeToWin32PerformanceCounterKHR)(g_instance, time, &back));
    CHECK(std::llabs(back.QuadPart - c.QuadPart) <= 1);
#else
    timespec c{}, back{};
#if defined(__APPLE__)
    c.tv_sec = now() / 1'000'000'000;
#else
    clock_gettime(CLOCK_MONOTONIC, &c);
#endif
    OK(XR(xrConvertTimespecTimeToTimeKHR)(g_instance, &c, &time));
    CHECK(std::llabs(time - now()) < 1'050'000'000);
    OK(XR(xrConvertTimeToTimespecTimeKHR)(g_instance, time, &back));
    CHECK(back.tv_sec == c.tv_sec && back.tv_nsec == c.tv_nsec);
#endif
}

// The application's own images, both eyes in one: nothing is copied.
void zero_copy(App& app, FakeServer& server) {
    server.clear();
    App::Chain c = app.chain(VK_FORMAT_B8G8R8A8_SRGB, 2 * kW, kH);
    const std::array<Rgb, 4> left{kRed, kGreen, kBlue, kGrey}, right{kGrey, kBlue, kGreen, kYellow};
    XrTime last = 0;
    std::vector<XrTime> times;
    std::vector<XrView> eyes;
    int64_t began = 0;
    for (int i = 0; i < 60; ++i) {
        app.wait_frame();
        CHECK(app.frame.shouldRender);
        CHECK(app.frame.predictedDisplayTime > last && app.frame.predictedDisplayTime > now());
        last = app.frame.predictedDisplayTime;
        if (i == 10) began = now();
        OK(app.acquire(c));
        std::vector<App::Patch> patches = App::fields(0, 0, left);
        for (const App::Patch& p : App::fields(0, kW, right)) patches.push_back(p);
        app.paint(c, patches);
        app.release(c);
        App::Projection p = app.projection(c);
        times.push_back(app.frame.predictedDisplayTime);
        eyes.push_back(app.views[0]);
        OK(app.end_frame({p.base()}));
    }
    const double rate = 49 / (static_cast<double>(now() - began) * 1e-9);
    std::printf("  %.1f frames a second\n", rate);
    CHECK(rate < 100);  // 90 asked for; a busy computer may do fewer
    // Whatever was missed, frames are for the headset's beats.
    int on_beat = 0;
    for (size_t i = 11; i < times.size(); ++i) {
        const double beats = static_cast<double>(times[i] - times[i - 1]) * 90e-9;
        on_beat += std::fabs(beats - std::round(beats)) < 0.2;
    }
    CHECK(on_beat >= 45);  // of 49
    // The first ones may come before the server has the images.
    CHECK(server.wait_for([](const FakeServer::Seen& s) { return s.frames.size() >= 55; }));
    const FakeServer::Seen s = server.look();
    const auto chain = std::find_if(s.registered.begin(), s.registered.end(), [&](const RcaxSwapchainRegister& r) { return r.swapchain_id == s.frames.back().eye[0].swapchain_id; });
    CHECK(chain != s.registered.end() && chain->width == 2 * kW && chain->height == kH && chain->format == RCAX_FORMAT_BGRA8_UNORM && chain->image_count == c.images.size());
    for (const RcaxFrameSubmit& f : s.frames) {
        const auto at = std::find(times.begin(), times.end(), f.predicted_display_time_ns);
        CHECK(at != times.end());
        CHECK(f.eye[0].x == 0 && f.eye[1].x == int(kW) && f.eye[0].width == kW && f.eye[1].height == kH && f.eye[0].y == 0);
        CHECK(f.eye[0].swapchain_id == f.eye[1].swapchain_id && f.eye[0].image_index == f.eye[1].image_index);
        CHECK(f.tracking_sample_id != 0 && f.recenter_epoch == 0 && f.submit_time_ns > 0);
        if (at == times.end()) continue;
        const XrView& v = eyes[static_cast<size_t>(at - times.begin())];
        CHECK(std::fabs(f.eye[0].pose.position[0] - v.pose.position.x) < 1e-4f && std::fabs(f.eye[0].pose.orientation[1] - v.pose.orientation.y) < 1e-4f);
        CHECK(f.eye[0].fov.left == v.fov.angleLeft && f.eye[0].fov.up == v.fov.angleUp);
        // The head is between the eyes, which are 64 mm apart.
        const float dx = f.eye[1].pose.position[0] - f.eye[0].pose.position[0], dz = f.eye[1].pose.position[2] - f.eye[0].pose.position[2];
        CHECK(std::fabs(std::hypot(dx, dz) - 0.064f) < 1e-3f);
        CHECK(std::fabs((f.eye[0].pose.position[0] + f.eye[1].pose.position[0]) / 2 - f.head.position[0]) < 1e-3f && std::fabs(f.head.position[1] - 1.6f) < 0.01f);
    }
    CHECK(last_probe().head.find("256x240 format 1") != std::string::npos);
    check_fields(left, right, 0);
    CHECK(s.problems.empty());

    // An image that is shown again while the server has it is copied.
    const size_t before = server.look().registered.size();
    server.hold_frames(true);
    for (int i = 0; i < 3; ++i) {
        app.wait_frame();
        App::Projection p = app.projection(c);
        OK(app.end_frame({p.base()}));
        std::this_thread::sleep_for(20ms);  // for the ring to be registered
    }
    CHECK(server.wait_for([&](const FakeServer::Seen& seen) { return seen.registered.size() == before + 1; }));
    server.hold_frames(false);

    // While the server holds every image the application waits, and not for ever.
    server.hold_frames(true);
    XrResult r = XR_SUCCESS;
    int given = 0;
    while (given < 8 && (r = app.acquire(c, 30'000'000)) == XR_SUCCESS) {
        app.wait_frame();
        app.release(c);
        App::Projection p = app.projection(c);
        OK(app.end_frame({p.base()}));
        ++given;
    }
    CHECK(r == XR_TIMEOUT_EXPIRED && given >= 2 && given <= static_cast<int>(c.images.size()));
    server.hold_frames(false);
    const XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
    OK(XR(xrWaitSwapchainImage)(c.handle, &wait));
    CHECK(XR(xrWaitSwapchainImage)(c.handle, &wait) == XR_ERROR_CALL_ORDER_INVALID);
    app.release(c);
    CHECK(XR(xrReleaseSwapchainImage)(c.handle, nullptr) == XR_ERROR_CALL_ORDER_INVALID);
    OK(XR(xrDestroySwapchain)(c.handle));
    CHECK(XR(xrDestroySwapchain)(c.handle) == XR_ERROR_HANDLE_INVALID);
    // Its images live until the queue has done what was in it at the next frame.
    app.wait_frame();
    OK(app.end_frame({}));
    CHECK(server.wait_for([](const FakeServer::Seen& seen) { return seen.unregistered.size() == 1; }));
}

// Several frames, all alike, after black ones: the probe only speaks when the
// colours change.
template <class Draw>
void show(App& app, FakeServer& server, Draw&& draw, size_t frames = 4) {
    for (int i = 0; i < 3; ++i) {
        app.wait_frame();
        OK(app.end_frame({}));
    }
    std::this_thread::sleep_for(30ms);
    server.clear();
    clear_log();
    const int64_t end = now() + 5'000'000'000;
    while (now() < end) {
        app.wait_frame();
        draw();
        if (server.look().frames.size() >= frames) break;
    }
    CHECK(server.wait_for([&](const FakeServer::Seen& s) { return s.frames.size() >= frames; }));
    std::this_thread::sleep_for(30ms);  // the probe is read after the frame is sent
}

// Both eyes in an array texture, which no server takes as it is.
void array_textures(App& app, FakeServer& server) {
    const std::array<Rgb, 4> left{kRed, kGreen, kBlue, kGrey}, right{kGrey, kBlue, kGreen, kYellow};
    for (const VkFormat format : {VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB}) {
        App::Chain c = app.chain(format, kW, kH, 2);
        show(app, server, [&] {
            OK(app.acquire(c));
            std::vector<App::Patch> patches = App::fields(0, 0, left);
            for (const App::Patch& p : App::fields(1, 0, right)) patches.push_back(p);
            app.paint(c, patches);
            app.release(c);
            App::Projection p = app.projection(c, app.local);
            app.locate(app.local);
            for (int eye = 0; eye < 2; ++eye) p.views[eye].pose = app.views[eye].pose;
            OK(app.end_frame({p.base()}));
        });
        check_fields(left, right, format == VK_FORMAT_B8G8R8A8_SRGB ? 0 : 1);
        const FakeServer::Seen s = server.look();
        const RcaxFrameSubmit f = s.frames.back();
        CHECK(f.eye[0].width == kW && f.eye[1].x == int(kW) && f.eye[0].swapchain_id == f.eye[1].swapchain_id);
        CHECK(std::fabs(f.head.position[1] - 1.6f) < 0.01f);  // LOCAL's poses in the stage
        OK(XR(xrDestroySwapchain)(c.handle));
    }
    // A _UNORM format has linear values (OpenXR 10.1), which the server wants encoded.
    App::Chain c = app.chain(VK_FORMAT_R8G8B8A8_UNORM, kW, kH, 2);
    show(app, server, [&] {
        OK(app.acquire(c));
        app.paint(c, {{0, {{0, 0}, {kW, kH}}, {55, 128, 0}}, {1, {{0, 0}, {kW, kH}}, {55, 128, 0}}});
        app.release(c);
        App::Projection p = app.projection(c);
        OK(app.end_frame({p.base()}));
    });
    const Rgb lighter{encoded(55 / 255.0f), encoded(128 / 255.0f), 0};
    check_fields({lighter, lighter, lighter, lighter}, {lighter, lighter, lighter, lighter}, 1);
    OK(XR(xrDestroySwapchain)(c.handle));
}

// Two projections, the front one half transparent, and a quad in the middle.
void several_layers(App& app, FakeServer& server) {
    App::Chain back = app.chain(VK_FORMAT_R8G8B8A8_SRGB, kW, kH, 2), front = app.chain(VK_FORMAT_B8G8R8A8_SRGB, kW, kH, 2), sign = app.chain(VK_FORMAT_R8G8B8A8_SRGB, 32, 32, 1, XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT);
    CHECK(sign.images.size() == 1);
    OK(app.acquire(sign));
    app.paint(sign, {{0, {{0, 0}, {32, 32}}, kYellow}});
    app.release(sign);
    uint32_t index = 0;
    CHECK(XR(xrAcquireSwapchainImage)(sign.handle, nullptr, &index) == XR_ERROR_CALL_ORDER_INVALID);
    const VkRect2D all{{0, 0}, {kW, kH}};
    // Premultiplied: half of a green, encoded.
    const Rgb half{0, encoded(0.5f * linear(200)), 0};
    show(app, server, [&] {
        OK(app.acquire(back));
        app.paint(back, {{0, all, kRed}, {1, all, kBlue}});
        app.release(back);
        OK(app.acquire(front));
        app.paint(front, {{0, all, half, 128}, {1, all, half, 128}});
        app.release(front);
        App::Projection b = app.projection(back), f = app.projection(front);
        f.layer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        XrCompositionLayerQuad quad{};
        quad.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
        quad.space = app.view;
        quad.subImage = {sign.handle, {{0, 0}, {32, 32}}, 0};
        quad.pose = {{0, 0, 0, 1}, {0, 0, -1}};
        quad.size = {0.7f, 0.7f};
        OK(app.end_frame({b.base(), f.base(), reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad)}));
    });
    const auto over = [&](const Rgb& under) {
        Rgb out;
        for (size_t i = 0; i < 3; ++i) out[i] = encoded(linear(half[i]) + linear(under[i]) * (1 - 128 / 255.0f));
        return out;
    };
    const Rgb left = over(kRed), right = over(kBlue);
    check_fields({left, left, left, left}, {right, right, right, right}, 2);
    const Probe p = last_probe();
    CHECK(p.colors.size() == 10 && alike(p.colors[4], kYellow, 1) && alike(p.colors[9], kYellow, 1));

    // Only the quad: black around it, seen from the predicted eyes.
    show(app, server, [&] {
        XrCompositionLayerQuad quad{};
        quad.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
        quad.space = app.view;
        quad.eyeVisibility = XR_EYE_VISIBILITY_LEFT;
        quad.subImage = {sign.handle, {{0, 0}, {32, 32}}, 0};
        quad.pose = {{0, 0, 0, 1}, {0, 0, -1}};
        quad.size = {0.7f, 0.7f};
        OK(app.end_frame({reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad)}));
    });
    const Probe q = last_probe();
    CHECK(q.colors.size() == 10 && alike(q.colors[4], kYellow, 1) && alike(q.colors[0], {0, 0, 0}, 0) && alike(q.colors[9], {0, 0, 0}, 0));
    // No layers: black.
    clear_log();
    app.wait_frame();
    OK(app.end_frame({}));
    std::this_thread::sleep_for(30ms);
    check_fields({}, {}, 0);

    // The server's other format: linear half floats.
    RcaxConfig c = options("").config;
    c.flags |= RCAX_CONFIG_HAND_TRACKING;
    c.preferred_format = RCAX_FORMAT_RGBA16_FLOAT;
    server.configure(c);
    std::this_thread::sleep_for(50ms);
    show(app, server, [&] {
        App::Projection b = app.projection(back), f = app.projection(front);
        f.layer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        OK(app.end_frame({b.base(), f.base()}));
    });
    CHECK(last_probe().head.find("format 2") != std::string::npos);
    check_fields({left, left, left, left}, {right, right, right, right}, 2);
    c.preferred_format = RCAX_FORMAT_BGRA8_UNORM;
    server.configure(c);

    CHECK(app.end_frame({}) == XR_ERROR_CALL_ORDER_INVALID);
    for (const App::Chain& chain : {back, front, sign}) OK(XR(xrDestroySwapchain)(chain.handle));
}

void spaces_and_hands(App& app) {
    app.wait_frame(app.view);
    // The eyes in the head, as CONFIG has them.
    CHECK(std::fabs(app.views[0].pose.position.x + 0.032f) < 1e-4f && std::fabs(app.views[1].pose.position.x - 0.032f) < 1e-4f && std::fabs(app.views[0].pose.position.y) < 1e-4f);
    CHECK(app.views[0].fov.angleLeft == -0.94f && app.views[1].fov.angleRight == 0.94f);
    XrSpaceVelocity v{XR_TYPE_SPACE_VELOCITY, nullptr, 0, {}, {}};
    XrSpaceLocation at{XR_TYPE_SPACE_LOCATION, &v, 0, {}};
    OK(XR(xrLocateSpace)(app.view, app.stage, app.frame.predictedDisplayTime, &at));
    CHECK(at.locationFlags == 15 && v.velocityFlags == 3 && std::fabs(at.pose.position.y - 1.6f) < 1e-3f);
    OK(XR(xrLocateSpace)(app.local, app.stage, app.frame.predictedDisplayTime, &at));
    // Where the head was when it was seen first, which sways by 0.1 m; upright.
    CHECK(std::fabs(at.pose.position.y - 1.6f) < 1e-3f && std::fabs(at.pose.position.x) <= 0.1f && at.pose.orientation.x == 0 && at.pose.orientation.z == 0);
    CHECK(XR(xrLocateSpace)(app.view, app.stage, 0, &at) == XR_ERROR_TIME_INVALID);

    XrHandTrackerCreateInfoEXT info{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT, nullptr, XR_HAND_RIGHT_EXT, XR_HAND_JOINT_SET_DEFAULT_EXT};
    XrHandTrackerEXT tracker = XR_NULL_HANDLE;
    OK(XR(xrCreateHandTrackerEXT)(app.session, &info, &tracker));
    XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT]{};
    XrHandJointLocationsEXT hand{XR_TYPE_HAND_JOINT_LOCATIONS_EXT, nullptr, XR_FALSE, XR_HAND_JOINT_COUNT_EXT, joints};
    const XrHandJointsLocateInfoEXT locate{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT, nullptr, app.stage, app.frame.predictedDisplayTime};
    OK(XR(xrLocateHandJointsEXT)(tracker, &locate, &hand));
    CHECK(hand.isActive && std::fabs(joints[5].pose.position.x - 0.205f) < 1e-3f && joints[5].radius == 0.008f && joints[25].locationFlags == 15);
    OK(XR(xrDestroyHandTrackerEXT)(tracker));
    OK(app.end_frame({}));
}

void input(App& app, FakeServer& server) {
    XrActionSetCreateInfo set_info{};
    set_info.type = XR_TYPE_ACTION_SET_CREATE_INFO;
    std::strcpy(set_info.actionSetName, "game");
    std::strcpy(set_info.localizedActionSetName, "Game");
    XrActionSet set = XR_NULL_HANDLE;
    OK(XR(xrCreateActionSet)(g_instance, &set_info, &set));
    const auto path = [](const char* text) {
        XrPath p = XR_NULL_PATH;
        OK(XR(xrStringToPath)(g_instance, text, &p));
        return p;
    };
    const XrPath hands[2] = {path("/user/hand/left"), path("/user/hand/right")};
    const auto action = [&](const char* name, XrActionType type) {
        XrActionCreateInfo info{};
        info.type = XR_TYPE_ACTION_CREATE_INFO;
        std::strcpy(info.actionName, name);
        std::strcpy(info.localizedActionName, name);
        info.actionType = type;
        info.countSubactionPaths = 2;
        info.subactionPaths = hands;
        XrAction out = XR_NULL_HANDLE;
        OK(XR(xrCreateAction)(set, &info, &out));
        return out;
    };
    const XrAction fire = action("fire", XR_ACTION_TYPE_FLOAT_INPUT), grip = action("grip", XR_ACTION_TYPE_POSE_INPUT), buzz = action("buzz", XR_ACTION_TYPE_VIBRATION_OUTPUT);
    const XrActionSuggestedBinding bindings[] = {{fire, path("/user/hand/left/input/trigger/value")},  {fire, path("/user/hand/right/input/trigger/value")},
                                                 {grip, path("/user/hand/left/input/grip/pose")},      {grip, path("/user/hand/right/input/grip/pose")},
                                                 {buzz, path("/user/hand/left/output/haptic")},        {buzz, path("/user/hand/right/output/haptic")}};
    const XrPath touch = path("/interaction_profiles/oculus/touch_controller");
    const XrInteractionProfileSuggestedBinding suggest{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, nullptr, touch, 6, bindings};
    OK(XR(xrSuggestInteractionProfileBindings)(g_instance, &suggest));
    const XrActionSpaceCreateInfo space_info{XR_TYPE_ACTION_SPACE_CREATE_INFO, nullptr, grip, hands[1], kHere};
    XrSpace right = XR_NULL_HANDLE;
    OK(XR(xrCreateActionSpace)(app.session, &space_info, &right));
    const XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, nullptr, 1, &set};
    OK(XR(xrAttachSessionActionSets)(app.session, &attach));

    server.change_tracking([](RcaxTrackingState* s) { s->controller[1].trigger = 0.5f; });
    std::this_thread::sleep_for(50ms);
    const XrActiveActionSet active{set, XR_NULL_PATH};
    const XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO, nullptr, 1, &active};
    app.events.clear();
    OK(XR(xrSyncActions)(app.session, &sync));
    app.poll();
    CHECK(app.event(XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED));
    XrInteractionProfileState profile{XR_TYPE_INTERACTION_PROFILE_STATE, nullptr, XR_NULL_PATH};
    OK(XR(xrGetCurrentInteractionProfile)(app.session, hands[0], &profile));
    CHECK(profile.interactionProfile == touch);
    const XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO, nullptr, fire, hands[1]};
    XrActionStateFloat value{};
    value.type = XR_TYPE_ACTION_STATE_FLOAT;
    OK(XR(xrGetActionStateFloat)(app.session, &get, &value));
    CHECK(value.isActive && value.currentState == 0.5f);
    XrSpaceLocation at{XR_TYPE_SPACE_LOCATION, nullptr, 0, {}};
    OK(XR(xrLocateSpace)(right, app.stage, now() + 20'000'000, &at));
    CHECK(at.locationFlags == 15 && std::fabs(at.pose.position.x - 0.2f) < 1e-3f && std::fabs(at.pose.position.y - 1.3f) < 0.06f);

    server.clear();
    const XrHapticActionInfo haptic{XR_TYPE_HAPTIC_ACTION_INFO, nullptr, buzz, hands[1]};
    const XrHapticVibration vibration{XR_TYPE_HAPTIC_VIBRATION, nullptr, 30'000'000, 160, 0.75f};
    OK(XR(xrApplyHapticFeedback)(app.session, &haptic, reinterpret_cast<const XrHapticBaseHeader*>(&vibration)));
    OK(XR(xrStopHapticFeedback)(app.session, &haptic));
    CHECK(server.wait_for([](const FakeServer::Seen& s) { return s.haptics.size() == 2; }));
    const FakeServer::Seen s = server.look();
    if (s.haptics.size() == 2) {
        CHECK(s.haptics[0].hand == RCAX_RIGHT && s.haptics[0].amplitude == 0.75f && s.haptics[0].frequency == 160 && s.haptics[0].duration_ns == 30'000'000);
        CHECK(s.haptics[1].amplitude == 0);
    }
    server.change_tracking(nullptr);
}

// LOCAL and LOCAL_FLOOR are where the user was when the headset was put on, not
// in the middle of the room: games that end their world some metres from their
// origin show nothing else to somebody at the wall.
void away_from_the_middle(App& app, FakeServer& server) {
    const auto stands = [&](float x, float z, float yaw) {
        server.change_tracking([=](RcaxTrackingState* s) {
            s->recenter_epoch = 9;
            s->hmd = {{{0, std::sin(yaw / 2), 0, std::cos(yaw / 2)}, {x, 1.5f, z}}, {0, 0, 0}, {0, 0, 0}, s->hmd.flags};
        });
        std::this_thread::sleep_for(100ms);
        app.poll();
    };
    const auto head_in = [&](XrSpace space) {
        app.wait_frame();
        XrSpaceLocation at{XR_TYPE_SPACE_LOCATION, nullptr, 0, {}};
        OK(XR(xrLocateSpace)(app.view, space, app.frame.predictedDisplayTime, &at));
        OK(app.end_frame({}));
        return at.pose;
    };
    const auto is = [](const XrPosef& p, float x, float y, float z, float yaw) {
        const bool ok = std::fabs(p.position.x - x) < 1e-3f && std::fabs(p.position.y - y) < 1e-3f && std::fabs(p.position.z - z) < 1e-3f &&
                        std::fabs(2 * std::atan2(p.orientation.y, p.orientation.w) - yaw) < 1e-3f;
        if (!ok) std::printf("at %f %f %f, yaw %f\n", p.position.x, p.position.y, p.position.z, 2 * std::atan2(p.orientation.y, p.orientation.w));
        return ok;
    };
    const float quarter = 1.5707963f;
    stands(2.5f, -1, quarter);
    CHECK(is(head_in(app.stage), 2.5f, 1.5f, -1, quarter));
    CHECK(is(head_in(app.floor), 0, 1.5f, 0, 0));
    CHECK(is(head_in(app.local), 0, 0, 0, 0));
    // They stay there: a step ahead, which is to the room's left, and a look back.
    stands(1.5f, -1, 0);
    CHECK(is(head_in(app.stage), 1.5f, 1.5f, -1, 0));
    CHECK(is(head_in(app.floor), 0, 1.5f, -1, -quarter));
    CHECK(is(head_in(app.local), 0, 0, -1, -quarter));
    server.change_tracking(nullptr);
    std::this_thread::sleep_for(100ms);
    app.poll();
}

void what_the_server_changes(App& app, FakeServer& server) {
    const auto until = [&](XrSessionState state) {
        const int64_t end = now() + 5'000'000'000;
        while (now() < end) {
            app.wait_frame();
            OK(app.end_frame({}));
            app.poll();
            if (app.state == state) return true;
        }
        return false;
    };
    CHECK(until(XR_SESSION_STATE_FOCUSED));
    // Recentered.
    app.events.clear();
    server.change_tracking([](RcaxTrackingState* s) { s->recenter_epoch = 1; });
    std::this_thread::sleep_for(50ms);
    server.clear();
    until(XR_SESSION_STATE_FOCUSED);
    app.poll();
    CHECK(app.event(XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING));
    CHECK(server.wait_for([](const FakeServer::Seen& s) { return !s.frames.empty() && s.frames.back().recenter_epoch == 1; }));
    // The headset is taken off, and put on.
    server.change_tracking([](RcaxTrackingState* s) { s->recenter_epoch = 1, s->flags = 0; });
    CHECK(until(XR_SESSION_STATE_VISIBLE));
    server.change_tracking([](RcaxTrackingState* s) { s->recenter_epoch = 1; });
    CHECK(until(XR_SESSION_STATE_FOCUSED));
    // Another refresh rate.
    RcaxConfig c = options("").config;
    c.flags |= RCAX_CONFIG_HAND_TRACKING;
    c.refresh_rate = 72;
    app.events.clear();
    server.configure(c);
    std::this_thread::sleep_for(50ms);
    app.poll();
    CHECK(app.event(XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB));
    float rate = 0;
    OK(XR(xrGetDisplayRefreshRateFB)(app.session, &rate));
    CHECK(rate == 72 && XR(xrRequestDisplayRefreshRateFB)(app.session, 120) == XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB);
    OK(XR(xrRequestDisplayRefreshRateFB)(app.session, 72));

    // The connection breaks: frames go on in their rhythm, for nobody.
    server.close_connection();
    app.states.clear();
    CHECK(until(XR_SESSION_STATE_SYNCHRONIZED));
    CHECK((app.states == std::vector<XrSessionState>{XR_SESSION_STATE_VISIBLE, XR_SESSION_STATE_SYNCHRONIZED}));
    // It comes back by itself, with all swapchains.
    CHECK(until(XR_SESSION_STATE_FOCUSED));
    server.clear();
    show(app, server, [&] { OK(app.end_frame({})); });
    // Without its server for longer.
    server.stop();
    CHECK(until(XR_SESSION_STATE_SYNCHRONIZED));
    int64_t start = now();
    XrTime last = 0;
    for (int i = 0; i < 20; ++i) {
        app.wait_frame();
        CHECK(!app.frame.shouldRender && app.frame.predictedDisplayTime > last);
        last = app.frame.predictedDisplayTime;
        OK(app.end_frame({}));
    }
    const double period = static_cast<double>(now() - start) / 20e6;
    std::printf("  %.1f ms a frame without the server\n", period);
    CHECK(period > 12 && period < 20);
    CHECK(server.start());
    CHECK(until(XR_SESSION_STATE_FOCUSED));
}

void the_end(App& app, FakeServer& server) {
    CHECK(XR(xrEndSession)(app.session) == XR_ERROR_SESSION_NOT_STOPPING);
    server.clear();
    OK(XR(xrRequestExitSession)(app.session));
    app.states.clear();
    app.poll();
    CHECK((app.states == std::vector<XrSessionState>{XR_SESSION_STATE_VISIBLE, XR_SESSION_STATE_SYNCHRONIZED, XR_SESSION_STATE_STOPPING}));
    OK(XR(xrEndSession)(app.session));
    app.poll();
    CHECK(app.state == XR_SESSION_STATE_EXITING);
    CHECK(server.wait_for([](const FakeServer::Seen& s) { return !s.sessions.empty() && s.sessions.back() == 0; }));
    // With images in every state: the session takes them along.
    App::Chain c = app.chain(VK_FORMAT_B8G8R8A8_SRGB, 2 * kW, kH);
    OK(app.acquire(c));
    app.destroy();
    CHECK(XR(xrDestroySession)(app.session) == XR_ERROR_HANDLE_INVALID);
    OK(XR(xrDestroyInstance)(g_instance));
    CHECK(server.wait_for([](const FakeServer::Seen& s) { return s.byes == 1; }));
}

// XR_KHR_vulkan_enable, and a server that cannot take the images.
void the_other_way(const std::string& path) {
    FakeOptions o = options(path);
    o.refuse = RCAX_SWAPCHAIN_BAD_FORMAT;
    FakeServer server(o);
    CHECK(server.start());
    App app;
    OK(App::create_instance({XR_KHR_VULKAN_ENABLE_EXTENSION_NAME}, XR_API_VERSION_1_1));
    OK(App::get_system(&app.system));
    CHECK(app.create_device(false));
    app.create_session();
    app.begin();
    App::Chain c = app.chain(VK_FORMAT_B8G8R8A8_SRGB, 2 * kW, kH);
    for (int i = 0; i < 10; ++i) {
        app.wait_frame();
        OK(app.acquire(c));
        app.paint(c, App::fields(0, 0, {kRed, kRed, kRed, kRed}));
        app.release(c);
        App::Projection p = app.projection(c);
        OK(app.end_frame({p.base()}));
    }
    const FakeServer::Seen s = server.look();
    CHECK(s.frames.empty() && s.problems.empty() && s.registered.size() == 2);  // its own, then the composed ones
    CHECK(!last_line_with("refused the composed pictures").empty());
    app.destroy();
    OK(XR(xrDestroyInstance)(g_instance));
    app.destroy_device();
}

}  // namespace

int main() {
    const std::string path = (std::filesystem::temp_directory_path() / ("axrb-rincast-" + std::to_string(now() % 1'000'000'000) + ".sock")).string();
    set_env(RCAX_SOCKET_ENV, path);
    set_env("AXRB_RINCAST_WAIT", "1");
    set_env("AXRB_RINCAST_PROBE", kProbe);
    before_a_session();
    if (g_failed) return checks_done("rincast-runtime");

    FakeOptions o = options(path);
    o.config.flags |= RCAX_CONFIG_HAND_TRACKING;
    o.shm = path + ".shm";
    o.drop_every = 7;
    FakeServer server(o);
    if (!server.start()) return 1;
    App app;
    OK(App::create_instance(kAll));
    OK(App::get_system(&app.system));
    if (!app.create_device(true)) {
        std::printf("skipped: there is no Vulkan device here\n");
        XR(xrDestroyInstance)(g_instance);
        return 77;
    }
    the_system(app);
    app.create_session();
    app.begin();
    zero_copy(app, server);
    array_textures(app, server);
    several_layers(app, server);
    spaces_and_hands(app);
    input(app, server);
    away_from_the_middle(app, server);
    what_the_server_changes(app, server);
    the_end(app, server);
    const FakeServer::Seen s = server.look();
    CHECK(s.problems.empty() && s.errors.empty());
    server.stop();
    app.destroy_device();
    the_other_way(path);
    return checks_done("rincast-runtime");
}
