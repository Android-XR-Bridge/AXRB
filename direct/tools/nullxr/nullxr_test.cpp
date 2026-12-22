// Tests of the headless OpenXR runtime (nullxr.cpp) through its own entry
// points: object lifetime against a counting Vulkan stand-in that can be told
// to fail, swapchain image order, frame pacing (and its grid by itself,
// frame_pacing.h), action sets and actions, and
// a pass over the real Vulkan driver when there is one.
//
//   axrb_nullxr_test [<path to axrb_nullxr.dll>]

#define XR_USE_GRAPHICS_API_VULKAN 1
#define XR_USE_PLATFORM_WIN32 1
#define VK_NO_PROTOTYPES 1
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <unknwn.h>
#include <psapi.h>

#include <vulkan/vulkan.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <openxr/openxr_loader_negotiation.h>

#include "frame_pacing.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failed = 0;
int g_checked = 0;
#define CHECK(condition)                                                        \
    do {                                                                        \
        ++g_checked;                                                            \
        if (!(condition)) {                                                     \
            ++g_failed;                                                         \
            std::printf("FAILED line %d: %s\n", __LINE__, #condition);          \
        }                                                                       \
    } while (0)
#define CHECK_XR(expression, expected)                                                                    \
    do {                                                                                                  \
        ++g_checked;                                                                                      \
        const XrResult result_ = (expression);                                                            \
        if (result_ != (expected)) {                                                                      \
            ++g_failed;                                                                                   \
            std::printf("FAILED line %d: %s = %d, expected %s\n", __LINE__, #expression, result_, #expected); \
        }                                                                                                 \
    } while (0)

// --- the runtime ----------------------------------------------------------------

PFN_xrGetInstanceProcAddr g_gipa = nullptr;
template <class F>
F xr(const char* name) {
    PFN_xrVoidFunction f = nullptr;
    if (g_gipa(XR_NULL_HANDLE, name, &f) != XR_SUCCESS || !f) {
        std::printf("runtime lacks %s\n", name);
        std::exit(2);
    }
    return reinterpret_cast<F>(f);
}
#define XR(name) xr<PFN_xr##name>("xr" #name)

// --- a counting Vulkan ----------------------------------------------------------

struct Mock {
    std::mutex lock;
    std::set<uint64_t> images, memory;
    std::set<uint64_t> bound;  // memory that has an image bound
    uint64_t next = 0x1000;
    int fail_create = 0, fail_allocate = 0, fail_bind = 0;  // fail the nth call from now; 0 never
    int errors = 0;                                         // misuse the runtime committed
    VkDevice device = VK_NULL_HANDLE;                       // the one that may be used
    VkExtent3D last_extent{};
    uint32_t last_layers = 0;
} g_mock;

bool countdown(int& n) { return n > 0 && --n == 0; }
template <class H>
uint64_t id(H handle) {
    return reinterpret_cast<uint64_t>(handle);
}

VkResult VKAPI_CALL mock_create_image(VkDevice device, const VkImageCreateInfo* info, const VkAllocationCallbacks*, VkImage* out) {
    std::lock_guard<std::mutex> held(g_mock.lock);
    if (device != g_mock.device) ++g_mock.errors;
    if (countdown(g_mock.fail_create)) return VK_ERROR_INITIALIZATION_FAILED;
    g_mock.last_extent = info->extent;
    g_mock.last_layers = info->arrayLayers;
    const uint64_t handle = g_mock.next++;
    g_mock.images.insert(handle);
    *out = reinterpret_cast<VkImage>(handle);
    return VK_SUCCESS;
}
void VKAPI_CALL mock_destroy_image(VkDevice device, VkImage image, const VkAllocationCallbacks*) {
    std::lock_guard<std::mutex> held(g_mock.lock);
    if (device != g_mock.device) ++g_mock.errors;
    if (!g_mock.images.erase(id(image))) ++g_mock.errors;  // unknown, or destroyed twice
}
void VKAPI_CALL mock_requirements(VkDevice, VkImage, VkMemoryRequirements* out) {
    out->size = 4096;
    out->alignment = 4096;
    out->memoryTypeBits = 1;
}
VkResult VKAPI_CALL mock_allocate(VkDevice device, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks*, VkDeviceMemory* out) {
    std::lock_guard<std::mutex> held(g_mock.lock);
    if (device != g_mock.device || info->memoryTypeIndex != 0) ++g_mock.errors;
    if (countdown(g_mock.fail_allocate)) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    const uint64_t handle = g_mock.next++;
    g_mock.memory.insert(handle);
    *out = reinterpret_cast<VkDeviceMemory>(handle);
    return VK_SUCCESS;
}
void VKAPI_CALL mock_free(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks*) {
    std::lock_guard<std::mutex> held(g_mock.lock);
    if (device != g_mock.device) ++g_mock.errors;
    if (!g_mock.memory.erase(id(memory))) ++g_mock.errors;
    g_mock.bound.erase(id(memory));
}
VkResult VKAPI_CALL mock_bind(VkDevice device, VkImage image, VkDeviceMemory memory, VkDeviceSize) {
    std::lock_guard<std::mutex> held(g_mock.lock);
    if (device != g_mock.device || !g_mock.images.count(id(image)) || !g_mock.memory.count(id(memory))) ++g_mock.errors;
    if (countdown(g_mock.fail_bind)) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    g_mock.bound.insert(id(memory));
    return VK_SUCCESS;
}
void VKAPI_CALL mock_memory_properties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* out) {
    *out = {};
    out->memoryTypeCount = 1;
    out->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    out->memoryHeapCount = 1;
    out->memoryHeaps[0].size = 1ull << 32;
}
VkResult VKAPI_CALL mock_create_instance(const VkInstanceCreateInfo*, const VkAllocationCallbacks*, VkInstance* out) {
    *out = reinterpret_cast<VkInstance>(uintptr_t{0xA000});
    return VK_SUCCESS;
}
PFN_vkVoidFunction VKAPI_CALL mock_gdpa(VkDevice, const char* name) {
    const struct {
        const char* name;
        void* fn;
    } table[] = {
        {"vkCreateImage", &mock_create_image},       {"vkDestroyImage", &mock_destroy_image}, {"vkGetImageMemoryRequirements", &mock_requirements},
        {"vkAllocateMemory", &mock_allocate},        {"vkFreeMemory", &mock_free},            {"vkBindImageMemory", &mock_bind},
    };
    for (const auto& e : table)
        if (std::strcmp(e.name, name) == 0) return reinterpret_cast<PFN_vkVoidFunction>(e.fn);
    return nullptr;
}
PFN_vkVoidFunction VKAPI_CALL mock_gipa(VkInstance, const char* name) {
    if (std::strcmp(name, "vkCreateInstance") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&mock_create_instance);
    if (std::strcmp(name, "vkGetDeviceProcAddr") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&mock_gdpa);
    if (std::strcmp(name, "vkGetPhysicalDeviceMemoryProperties") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&mock_memory_properties);
    return nullptr;
}
size_t live_images() {
    std::lock_guard<std::mutex> held(g_mock.lock);
    return g_mock.images.size();
}
size_t live_memory() {
    std::lock_guard<std::mutex> held(g_mock.lock);
    return g_mock.memory.size();
}

// --- helpers --------------------------------------------------------------------

XrSwapchainCreateInfo eye_swapchain(XrSwapchainCreateFlags flags = 0) {
    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    info.createFlags = flags;
    info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    info.format = VK_FORMAT_R8G8B8A8_SRGB;
    info.sampleCount = 1;
    info.width = 2064;
    info.height = 2208;
    info.faceCount = 1;
    info.arraySize = 2;
    info.mipCount = 1;
    return info;
}
XrInstance make_instance() {
    XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO};
    std::strcpy(info.applicationInfo.applicationName, "nullxr_test");
    info.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    XrInstance instance = XR_NULL_HANDLE;
    CHECK_XR(XR(CreateInstance)(&info, &instance), XR_SUCCESS);
    return instance;
}
XrSession make_session(XrInstance instance, VkInstance vk_instance, VkPhysicalDevice physical, VkDevice device, XrResult expected = XR_SUCCESS) {
    XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
    binding.instance = vk_instance;
    binding.physicalDevice = physical;
    binding.device = device;
    XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO};
    info.next = &binding;
    info.systemId = 1;
    XrSession session = XR_NULL_HANDLE;
    CHECK_XR(XR(CreateSession)(instance, &info, &session), expected);
    return session;
}
// How many session state events are queued for a session; empties the queue.
int drain_state_events(XrInstance instance, XrSession session) {
    int n = 0;
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (XR(PollEvent)(instance, &event) == XR_SUCCESS) {
        if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED &&
            reinterpret_cast<XrEventDataSessionStateChanged*>(&event)->session == session)
            ++n;
        event = {XR_TYPE_EVENT_DATA_BUFFER};
    }
    return n;
}
XrSpace make_space(XrSession session, XrReferenceSpaceType type, XrResult expected = XR_SUCCESS) {
    XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    info.referenceSpaceType = type;
    info.poseInReferenceSpace.orientation.w = 1;
    XrSpace space = XR_NULL_HANDLE;
    CHECK_XR(XR(CreateReferenceSpace)(session, &info, &space), expected);
    return space;
}

// --- tests ----------------------------------------------------------------------

void test_mock() {
    std::printf("lifetime and image order (counting Vulkan)\n");
    const XrInstance instance = make_instance();

    VkInstance vk_instance = VK_NULL_HANDLE;
    VkResult vk_result = VK_ERROR_UNKNOWN;
    VkInstanceCreateInfo vk_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    XrVulkanInstanceCreateInfoKHR create{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
    create.systemId = 1;
    create.pfnGetInstanceProcAddr = &mock_gipa;
    create.vulkanCreateInfo = &vk_info;
    CHECK_XR(XR(CreateVulkanInstanceKHR)(instance, &create, &vk_instance, &vk_result), XR_SUCCESS);
    CHECK(vk_result == VK_SUCCESS);

    const VkPhysicalDevice physical = reinterpret_cast<VkPhysicalDevice>(uintptr_t{0xB000});
    const VkDevice device_a = reinterpret_cast<VkDevice>(uintptr_t{0xC000});
    const VkDevice device_b = reinterpret_cast<VkDevice>(uintptr_t{0xD000});

    // A session without a usable device is refused and leaves nothing behind.
    make_session(instance, vk_instance, physical, VK_NULL_HANDLE, XR_ERROR_GRAPHICS_DEVICE_INVALID);

    g_mock.device = device_a;
    XrSession session = make_session(instance, vk_instance, physical, device_a);
    make_session(instance, vk_instance, physical, device_b, XR_ERROR_LIMIT_REACHED);

    // The recommended size is what images are made with.
    {
        XrViewConfigurationView views[2] = {{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
        uint32_t n = 0;
        CHECK_XR(XR(EnumerateViewConfigurationViews)(instance, 1, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &n, views), XR_SUCCESS);
        CHECK(n == 2 && views[0].recommendedImageRectWidth == 2064 && views[0].recommendedImageRectHeight == 2208);
    }

    // A swapchain owns three images and their memory and gives them back.
    XrSwapchainCreateInfo info = eye_swapchain();
    XrSwapchain chain = XR_NULL_HANDLE;
    CHECK_XR(XR(CreateSwapchain)(session, &info, &chain), XR_SUCCESS);
    CHECK(live_images() == 3 && live_memory() == 3 && g_mock.bound.size() == 3);
    CHECK(g_mock.last_extent.width == 2064 && g_mock.last_extent.height == 2208 && g_mock.last_layers == 2);
    {
        uint32_t n = 0;
        XrSwapchainImageVulkanKHR images[3] = {{XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR}, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR}, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR}};
        CHECK_XR(XR(EnumerateSwapchainImages)(chain, 0, &n, nullptr), XR_SUCCESS);
        CHECK(n == 3);
        CHECK_XR(XR(EnumerateSwapchainImages)(chain, 3, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(images)), XR_SUCCESS);
        CHECK(images[0].image != images[1].image && images[1].image != images[2].image && images[0].image != images[2].image);
    }
    CHECK_XR(XR(DestroySwapchain)(chain), XR_SUCCESS);
    CHECK(live_images() == 0 && live_memory() == 0);
    CHECK_XR(XR(DestroySwapchain)(chain), XR_ERROR_HANDLE_INVALID);

    // Whichever step fails on whichever image, everything made so far goes back.
    for (int nth = 1; nth <= 3; ++nth) {
        XrSwapchain failed = XR_NULL_HANDLE;
        g_mock.fail_create = nth;
        CHECK_XR(XR(CreateSwapchain)(session, &info, &failed), XR_ERROR_RUNTIME_FAILURE);
        CHECK(live_images() == 0 && live_memory() == 0);
        g_mock.fail_allocate = nth;
        CHECK_XR(XR(CreateSwapchain)(session, &info, &failed), XR_ERROR_OUT_OF_MEMORY);
        CHECK(live_images() == 0 && live_memory() == 0);
        g_mock.fail_bind = nth;
        CHECK_XR(XR(CreateSwapchain)(session, &info, &failed), XR_ERROR_OUT_OF_MEMORY);
        CHECK(live_images() == 0 && live_memory() == 0);
        CHECK(failed == XR_NULL_HANDLE);
    }
    CHECK(g_mock.fail_create == 0 && g_mock.fail_allocate == 0 && g_mock.fail_bind == 0);

    // Images go out in order, each once, and come back acquired and waited on.
    CHECK_XR(XR(CreateSwapchain)(session, &info, &chain), XR_SUCCESS);
    {
        uint32_t index = 99;
        CHECK_XR(XR(ReleaseSwapchainImage)(chain, nullptr), XR_ERROR_CALL_ORDER_INVALID);  // nothing acquired
        CHECK_XR(XR(WaitSwapchainImage)(chain, nullptr), XR_ERROR_CALL_ORDER_INVALID);
        for (uint32_t i = 0; i < 3; ++i) {
            CHECK_XR(XR(AcquireSwapchainImage)(chain, nullptr, &index), XR_SUCCESS);
            CHECK(index == i);
        }
        index = 99;
        CHECK_XR(XR(AcquireSwapchainImage)(chain, nullptr, &index), XR_ERROR_CALL_ORDER_INVALID);  // all three are out
        CHECK(index == 99);
        CHECK_XR(XR(ReleaseSwapchainImage)(chain, nullptr), XR_ERROR_CALL_ORDER_INVALID);  // not waited on
        XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wait.timeout = XR_INFINITE_DURATION;
        CHECK_XR(XR(WaitSwapchainImage)(chain, &wait), XR_SUCCESS);
        CHECK_XR(XR(WaitSwapchainImage)(chain, &wait), XR_ERROR_CALL_ORDER_INVALID);  // waited on already
        CHECK_XR(XR(ReleaseSwapchainImage)(chain, nullptr), XR_SUCCESS);
        CHECK_XR(XR(ReleaseSwapchainImage)(chain, nullptr), XR_ERROR_CALL_ORDER_INVALID);  // the next one is not waited on
        CHECK_XR(XR(AcquireSwapchainImage)(chain, nullptr, &index), XR_SUCCESS);  // image 0 is free again
        CHECK(index == 0);
        // The loop a game runs: acquire, wait, release, round and round.
        for (int i = 0; i < 3; ++i) {
            CHECK_XR(XR(WaitSwapchainImage)(chain, &wait), XR_SUCCESS);
            CHECK_XR(XR(ReleaseSwapchainImage)(chain, nullptr), XR_SUCCESS);
        }
        for (uint32_t i = 0; i < 7; ++i) {
            CHECK_XR(XR(AcquireSwapchainImage)(chain, nullptr, &index), XR_SUCCESS);
            CHECK(index == (i + 1) % 3);
            CHECK_XR(XR(WaitSwapchainImage)(chain, &wait), XR_SUCCESS);
            CHECK_XR(XR(ReleaseSwapchainImage)(chain, nullptr), XR_SUCCESS);
        }
    }

    // A static swapchain has one image, acquired once.
    XrSwapchainCreateInfo static_info = eye_swapchain(XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT);
    XrSwapchain fixed = XR_NULL_HANDLE;
    CHECK_XR(XR(CreateSwapchain)(session, &static_info, &fixed), XR_SUCCESS);
    CHECK(live_images() == 4 && live_memory() == 4);
    {
        uint32_t index = 99;
        CHECK_XR(XR(AcquireSwapchainImage)(fixed, nullptr, &index), XR_SUCCESS);
        CHECK(index == 0);
        CHECK_XR(XR(AcquireSwapchainImage)(fixed, nullptr, &index), XR_ERROR_CALL_ORDER_INVALID);
        CHECK_XR(XR(WaitSwapchainImage)(fixed, nullptr), XR_SUCCESS);
        CHECK_XR(XR(ReleaseSwapchainImage)(fixed, nullptr), XR_SUCCESS);
        CHECK_XR(XR(AcquireSwapchainImage)(fixed, nullptr, &index), XR_ERROR_CALL_ORDER_INVALID);
    }

    // Spaces.
    const XrSpace stage = make_space(session, XR_REFERENCE_SPACE_TYPE_STAGE);
    const XrSpace view = make_space(session, XR_REFERENCE_SPACE_TYPE_VIEW);
    const XrSpace extra = make_space(session, XR_REFERENCE_SPACE_TYPE_LOCAL);
    {
        XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
        CHECK_XR(XR(LocateSpace)(view, stage, 0, &location), XR_SUCCESS);
        CHECK(std::fabs(location.pose.position.y - 1.6f) < 1e-5f && location.pose.orientation.w == 1.0f);
        XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};
        locate.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        locate.space = stage;
        XrViewState state{XR_TYPE_VIEW_STATE};
        XrView views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
        uint32_t n = 0;
        CHECK_XR(XR(LocateViews)(session, &locate, &state, 2, &n, views), XR_SUCCESS);
        CHECK(n == 2 && std::fabs(views[1].pose.position.x - views[0].pose.position.x - 0.064f) < 1e-5f);
    }
    CHECK_XR(XR(DestroySpace)(extra), XR_SUCCESS);
    CHECK_XR(XR(DestroySpace)(extra), XR_ERROR_HANDLE_INVALID);
    {
        XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
        CHECK_XR(XR(LocateSpace)(extra, stage, 0, &location), XR_ERROR_HANDLE_INVALID);
    }

    // The session takes its swapchains and spaces along, on its own device.
    CHECK_XR(XR(BeginSession)(session, nullptr), XR_SUCCESS);
    CHECK_XR(XR(DestroySession)(session), XR_SUCCESS);
    CHECK(live_images() == 0 && live_memory() == 0);
    CHECK(drain_state_events(instance, session) == 0);  // nothing is left to say about it
    CHECK_XR(XR(DestroySession)(session), XR_ERROR_HANDLE_INVALID);
    CHECK_XR(XR(DestroySwapchain)(chain), XR_ERROR_HANDLE_INVALID);
    CHECK_XR(XR(DestroySwapchain)(fixed), XR_ERROR_HANDLE_INVALID);
    CHECK_XR(XR(DestroySpace)(stage), XR_ERROR_HANDLE_INVALID);
    {
        uint32_t index = 0;
        XrFrameState frame{XR_TYPE_FRAME_STATE};
        CHECK_XR(XR(AcquireSwapchainImage)(chain, nullptr, &index), XR_ERROR_HANDLE_INVALID);
        CHECK_XR(XR(WaitFrame)(session, nullptr, &frame), XR_ERROR_HANDLE_INVALID);
        CHECK_XR(XR(CreateSwapchain)(session, &info, &chain), XR_ERROR_HANDLE_INVALID);
        make_space(session, XR_REFERENCE_SPACE_TYPE_LOCAL, XR_ERROR_HANDLE_INVALID);
    }
    CHECK(live_images() == 0 && live_memory() == 0);

    // A second session on another device: its swapchains use that device, and
    // an instance that goes takes a session left behind along.
    g_mock.device = device_b;
    session = make_session(instance, vk_instance, physical, device_b);
    CHECK(drain_state_events(instance, session) == 2);  // idle and ready, of the new session only
    CHECK_XR(XR(CreateSwapchain)(session, &info, &chain), XR_SUCCESS);
    make_space(session, XR_REFERENCE_SPACE_TYPE_LOCAL);
    CHECK(live_images() == 3 && live_memory() == 3);
    CHECK_XR(XR(DestroyInstance)(instance), XR_SUCCESS);
    CHECK(live_images() == 0 && live_memory() == 0);
    CHECK(g_mock.errors == 0);
    CHECK_XR(XR(DestroyInstance)(instance), XR_ERROR_HANDLE_INVALID);
}

// The frame grid by itself (frame_pacing.h), on a counter the test moves.
void test_pacing_model() {
    std::printf("frame grid\n");
    using namespace frame_pacing;
    const int64_t f = 10000000;
    CHECK(period_ticks(f, 72.0f) == 138888 && period_ticks(f, 80.0f) == 125000);
    CHECK(period_ticks(f, 90.0f) == 111111 && period_ticks(f, 120.0f) == 83333);
    CHECK(period_ticks(1, 90.0f) == 1);  // never no time at all
    const int64_t period = period_ticks(f, 90.0f);

    // A session's first frame starts the grid one period from now.
    int64_t next = 0, now = 5 * f;
    Slot slot = next_slot(next, now, period);
    CHECK(slot.rebased && slot.due == now + period && next == slot.due);
    const int64_t origin = slot.due;

    // A caller back as each frame is due stays on that grid, without drift.
    int off = 0;
    for (int i = 1; i <= 100000; ++i) {
        now = slot.due + i % 7;  // woken a little late
        slot = next_slot(next, now, period);
        if (slot.rebased || slot.due != origin + i * period) ++off;
    }
    CHECK(off == 0 && slot.due == origin + 100000 * period);

    // So does one that calls early: frames are handed out one period apart.
    now = slot.due - 3 * period;
    for (int i = 1; i <= 4; ++i) {
        const int64_t before = slot.due;
        slot = next_slot(next, now, period);
        CHECK(!slot.rebased && slot.due == before + period);
    }

    // Up to one period late the frame that is due now is still handed out.
    int64_t before = slot.due;
    slot = next_slot(next, before + period, period);
    CHECK(!slot.rebased && slot.due == before + period);
    // One tick later it was missed, and the grid starts over at now.
    before = slot.due;
    now = before + period + 1;
    slot = next_slot(next, now, period);
    CHECK(slot.rebased && slot.due == now + period && slot.due - before == 2 * period + 1);
    // The new grid holds like the first.
    before = slot.due;
    slot = next_slot(next, before, period);
    CHECK(!slot.rebased && slot.due == before + period);

    // Another rate steps on from the last frame.
    const int64_t faster = period_ticks(f, 120.0f);
    before = slot.due;
    slot = next_slot(next, before, faster);
    CHECK(!slot.rebased && slot.due == before + faster);

    // What a caller sees of it. On time:
    const int64_t due = 100 * period;
    CHECK(classify({due, due + period, due + 10, due + period + 5}, period) == Step::on_grid);
    CHECK(classify({due, due + period, due - 2 * period, due + period}, period) == Step::on_grid);  // early
    CHECK(classify({due, due + period, due + period, due + period}, period) == Step::on_grid);      // the last tick that catches up
    // A call that late cannot have stayed on the grid.
    CHECK(classify({due, due + period, due + period + 1, due + period + 2}, period) == Step::wrong);
    // A restart at a now within the call, more than a period past the frame before.
    const int64_t entered = due + period + 1;
    CHECK(classify({due, entered + period, entered, entered + period}, period) == Step::rebased);
    CHECK(classify({due, entered + 40 + period, entered, entered + 40 + period}, period) == Step::rebased);
    // Held up inside the call, before the runtime read the counter.
    CHECK(classify({due, due + 5 * period, due + 10, due + 5 * period + 3}, period) == Step::rebased);
    // Restarts nothing explains: from before the call, from after it, or without being late.
    CHECK(classify({due, entered + period - 1, entered, entered + period}, period) == Step::wrong);
    CHECK(classify({due, entered + 2 * period + 1, entered, entered + period}, period) == Step::wrong);
    CHECK(classify({due, due + period + 1, due + 1, due + period + 1}, period) == Step::wrong);
    CHECK(classify({due, due + period - 1, due - 1, due + period}, period) == Step::wrong);
    CHECK(classify({due, due + 2 * period, due + 1, due + 2 * period}, period) == Step::wrong);  // a frame dropped on the grid
    CHECK(classify({due, due, due, due}, period) == Step::wrong);
    CHECK(classify({due, due - period, due - 3 * period, due}, period) == Step::wrong);
    // Ticks that came through nanoseconds may be one off, and no more.
    CHECK(classify({due, due + period + 1, due + 1, due + period + 1}, period, 1) == Step::on_grid);
    CHECK(classify({due, due + period - 1, due + 1, due + period + 1}, period, 1) == Step::on_grid);
    CHECK(classify({due, due + period + 2, due + 1, due + period + 2}, period, 1) == Step::wrong);
    CHECK(classify({due, entered + period - 1, entered, entered + period}, period, 1) == Step::rebased);
    CHECK(classify({due, entered + period - 2, entered, entered + period}, period, 1) == Step::wrong);

    // A run whose thread the host holds up now and then: every frame is one the
    // grid allows, the display times alone give a lower rate, and the rate is
    // exact once what the restarts skipped is left out.
    next = 0;
    now = 7 * f;
    int64_t last = next_slot(next, now, period).due, skipped = 0;
    const int64_t start = last;
    int restarts = 0;
    const int frames = 90;
    for (int i = 0; i < frames; ++i) {
        now = last + 20;                          // back from the wait, and working
        if (i == 30) now += period - 20;          // late, but in time
        if (i == 50) now += period + period / 2;  // held up between two frames
        const int64_t called = now;
        if (i == 70) now += 3 * period;  // held up inside the call
        slot = next_slot(next, now, period);
        CHECK(classify({last, slot.due, called, slot.due + 20}, period) == (slot.rebased ? Step::rebased : Step::on_grid));
        CHECK(slot.rebased == (i == 50 || i == 70));
        if (slot.rebased) {
            ++restarts;
            skipped += slot.due - last - period;
        }
        last = slot.due;
    }
    CHECK(restarts == 2 && skipped == period + period / 2 + 20 + 3 * period + 20);
    const double raw_hz = frames / (static_cast<double>(last - start) / static_cast<double>(f));
    const double kept_hz = frames / (static_cast<double>(last - start - skipped) / static_cast<double>(f));
    CHECK(std::fabs(raw_hz - 90.0) > 90.0 * 0.01);  // what such a host does to the plain rate
    CHECK(last - start - skipped == frames * period);
    CHECK(std::fabs(kept_hz - 90.0) < 90.0 * 0.0001);
}

void test_time() {
    std::printf("time and frame pacing\n");
    const XrInstance instance = make_instance();
    LARGE_INTEGER frequency, now;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);

    // Counter and XrTime convert both ways, also decades after boot.
    const int64_t f = frequency.QuadPart;
    const int64_t samples[] = {0, 1, f - 1, f, now.QuadPart, f * 86400 * 365 * 30 + 12345, std::numeric_limits<int64_t>::max() / 1000000000 * f / f};
    for (int64_t ticks : samples) {
        LARGE_INTEGER counter, back;
        counter.QuadPart = ticks;
        XrTime time = 0;
        CHECK_XR(XR(ConvertWin32PerformanceCounterToTimeKHR)(instance, &counter, &time), XR_SUCCESS);
        CHECK(time >= 0);
        const long double exact = static_cast<long double>(ticks) * 1e9L / static_cast<long double>(f);
        CHECK(std::fabs(static_cast<double>(static_cast<long double>(time) - exact)) <= 1.0 + static_cast<double>(exact) * 1e-15);
        CHECK_XR(XR(ConvertTimeToWin32PerformanceCounterKHR)(instance, time, &back), XR_SUCCESS);
        // One tick may be finer than a nanosecond.
        CHECK(std::llabs(back.QuadPart - ticks) <= std::max<int64_t>(f / 1000000000 + 1, 1));
    }

    VkInstance vk_instance = VK_NULL_HANDLE;
    VkResult vk_result = VK_ERROR_UNKNOWN;
    VkInstanceCreateInfo vk_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    XrVulkanInstanceCreateInfoKHR create{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
    create.pfnGetInstanceProcAddr = &mock_gipa;
    create.vulkanCreateInfo = &vk_info;
    CHECK_XR(XR(CreateVulkanInstanceKHR)(instance, &create, &vk_instance, &vk_result), XR_SUCCESS);
    const VkDevice device = reinterpret_cast<VkDevice>(uintptr_t{0xE000});
    g_mock.device = device;
    const XrSession session = make_session(instance, vk_instance, reinterpret_cast<VkPhysicalDevice>(uintptr_t{0xB000}), device);
    CHECK_XR(XR(BeginSession)(session, nullptr), XR_SUCCESS);

    float rate = 0;
    CHECK_XR(XR(GetDisplayRefreshRateFB)(session, &rate), XR_SUCCESS);
    CHECK(rate == 90.0f);

    // Frames come one period apart, on the grid of the first one. A host that
    // keeps the thread from running for more than a period makes the runtime
    // start the grid over; such a frame has to be one the call's own timing
    // explains (frame_pacing.h), and only what it skipped is left out of the rates.
    // held_up is a frame the test itself comes too late for.
    const auto pace = [&](double hz, int frames, int held_up = -1) {
        const int64_t period = frame_pacing::period_ticks(f, static_cast<float>(hz));
        // Display times are whole nanoseconds; ticks come back exact where a tick is.
        const int64_t slack = 1000000000 % f == 0 ? 0 : f / 1000000000 + 1;
        struct Seen {
            XrFrameState frame{XR_TYPE_FRAME_STATE};
            int64_t entered = 0, returned = 0, due = 0;
        };
        const auto wait = [&] {
            Seen seen;
            LARGE_INTEGER counter;
            QueryPerformanceCounter(&counter);
            seen.entered = counter.QuadPart;
            CHECK_XR(XR(WaitFrame)(session, nullptr, &seen.frame), XR_SUCCESS);
            QueryPerformanceCounter(&counter);
            seen.returned = counter.QuadPart;
            CHECK_XR(XR(ConvertTimeToWin32PerformanceCounterKHR)(instance, seen.frame.predictedDisplayTime, &counter), XR_SUCCESS);
            seen.due = counter.QuadPart - period;  // shown one period after it is due
            return seen;
        };
        const double ms = 1e3 / static_cast<double>(f);
        const Seen first = wait();  // wherever the grid was before
        Seen last = first;
        int restarts = 0;
        int64_t skipped = 0;  // ticks the grid moved beyond one period a frame
        std::vector<int64_t> late;
        for (int i = 0; i < frames; ++i) {
            if (i == held_up) Sleep(static_cast<DWORD>(2500.0 / hz) + 1);  // two and a half periods
            const Seen seen = wait();
            CHECK(seen.frame.predictedDisplayTime > last.frame.predictedDisplayTime);
            const frame_pacing::Step step = frame_pacing::classify({last.due, seen.due, seen.entered, seen.returned}, period, slack);
            CHECK(step != frame_pacing::Step::wrong);
            if (i == held_up) {
                // The missed frames are not handed out late: this one is due a
                // period after the call, not on the old grid.
                CHECK(step == frame_pacing::Step::rebased);
                CHECK(seen.due - last.due > 2 * period);
            }
            if (step != frame_pacing::Step::on_grid) {
                std::printf("  frame %d: %s, due %.3f ms after the last one, called %.3f ms after that, back %.3f ms later\n", i,
                            step == frame_pacing::Step::rebased ? "grid started over" : "OFF THE GRID", static_cast<double>(seen.due - last.due) * ms,
                            static_cast<double>(seen.entered - last.due) * ms, static_cast<double>(seen.returned - seen.entered) * ms);
                ++restarts;
                skipped += seen.due - last.due - period;
            }
            // The wait lasts until the frame is due, which is no earlier than the call.
            CHECK(seen.due + slack >= seen.entered);
            CHECK(seen.returned >= seen.due - period / 4);
            CHECK(seen.frame.predictedDisplayPeriod == static_cast<XrDuration>(1e9 / static_cast<float>(hz)));
            CHECK(seen.frame.shouldRender == XR_TRUE);
            late.push_back(seen.returned - seen.due);
            last = seen;
        }
        const double seconds = static_cast<double>(last.returned - first.returned - skipped) / static_cast<double>(f);
        const double measured = frames / seconds;
        const double skipped_ns = static_cast<double>(skipped) * 1e9 / static_cast<double>(f);
        const double predicted = frames / ((static_cast<double>(last.frame.predictedDisplayTime - first.frame.predictedDisplayTime) - skipped_ns) * 1e-9);
        std::nth_element(late.begin(), late.begin() + late.size() / 2, late.end());
        const int64_t median_late = late[late.size() / 2];
        std::printf("  %g Hz: %d frames in %.2f ms, %.3f Hz measured, %.3f Hz in display times, period %lld ns, back %.3f ms after due in the median, "
                    "%d grid restarts skipping %.2f ms\n",
                    hz, frames, static_cast<double>(last.returned - first.returned) * ms, measured, predicted,
                    static_cast<long long>(last.frame.predictedDisplayPeriod), static_cast<double>(median_late) * ms, restarts, skipped_ns * 1e-6);
        CHECK(std::fabs(measured - hz) < hz * 0.02);
        CHECK(std::fabs(predicted - hz) < hz * 0.0001);
        // The timer itself is on time: a late return is the exception, so the
        // display time lies most of a period ahead as a rule. A timer that is
        // late every time would also start the grid over every time.
        CHECK(median_late < period / 4);
    };
    pace(90, 90);
    pace(90, 45, 20);

    // A rate frames cannot be paced at is refused and changes nothing.
    CHECK_XR(XR(RequestDisplayRefreshRateFB)(session, std::numeric_limits<float>::infinity()), XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB);
    CHECK_XR(XR(RequestDisplayRefreshRateFB)(session, std::numeric_limits<float>::quiet_NaN()), XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB);
    CHECK_XR(XR(RequestDisplayRefreshRateFB)(session, 1e-30f), XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB);
    CHECK_XR(XR(RequestDisplayRefreshRateFB)(session, -72.0f), XR_ERROR_DISPLAY_REFRESH_RATE_UNSUPPORTED_FB);
    CHECK_XR(XR(RequestDisplayRefreshRateFB)(session, 0.0f), XR_SUCCESS);
    CHECK_XR(XR(GetDisplayRefreshRateFB)(session, &rate), XR_SUCCESS);
    CHECK(rate == 90.0f);
    CHECK_XR(XR(RequestDisplayRefreshRateFB)(session, 120.0f), XR_SUCCESS);
    CHECK_XR(XR(GetDisplayRefreshRateFB)(session, &rate), XR_SUCCESS);
    CHECK(rate == 120.0f);
    pace(120, 120);
    CHECK_XR(XR(RequestDisplayRefreshRateFB)(session, 90.0f), XR_SUCCESS);

    // Threads that pace frames give their timer back when they end.
    const auto burst = [&](int threads) {
        for (int i = 0; i < threads; ++i)
            std::thread([&] {
                XrFrameState frame{XR_TYPE_FRAME_STATE};
                XR(WaitFrame)(session, nullptr, &frame);
            }).join();
    };
    burst(4);  // whatever a first thread sets up once
    DWORD before = 0, after = 0;
    GetProcessHandleCount(GetCurrentProcess(), &before);
    burst(48);
    GetProcessHandleCount(GetCurrentProcess(), &after);
    std::printf("  handles before %lu, after 48 pacing threads %lu\n", before, after);
    CHECK(after < before + 8);

    CHECK_XR(XR(DestroySession)(session), XR_SUCCESS);
    CHECK_XR(XR(DestroyInstance)(instance), XR_SUCCESS);
    CHECK(g_mock.errors == 0);
}

XrActionSet make_action_set(XrInstance instance, const char* name, XrResult expected = XR_SUCCESS) {
    XrActionSetCreateInfo info{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::strcpy(info.actionSetName, name);
    std::strcpy(info.localizedActionSetName, name);
    XrActionSet set = XR_NULL_HANDLE;
    CHECK_XR(XR(CreateActionSet)(instance, &info, &set), expected);
    return set;
}
XrAction make_action(XrActionSet set, const char* name, std::vector<XrPath> hands = {}, XrResult expected = XR_SUCCESS) {
    XrActionCreateInfo info{XR_TYPE_ACTION_CREATE_INFO};
    std::strcpy(info.actionName, name);
    std::strcpy(info.localizedActionName, name);
    info.actionType = XR_ACTION_TYPE_POSE_INPUT;
    info.countSubactionPaths = static_cast<uint32_t>(hands.size());
    info.subactionPaths = hands.empty() ? nullptr : hands.data();
    XrAction action = XR_NULL_HANDLE;
    CHECK_XR(XR(CreateAction)(set, &info, &action), expected);
    return action;
}
XrSpace make_action_space(XrSession session, XrAction action, XrPath hand = XR_NULL_PATH, XrResult expected = XR_SUCCESS) {
    XrActionSpaceCreateInfo info{XR_TYPE_ACTION_SPACE_CREATE_INFO};
    info.action = action;
    info.subactionPath = hand;
    info.poseInActionSpace.orientation.w = 1;
    XrSpace space = XR_NULL_HANDLE;
    CHECK_XR(XR(CreateActionSpace)(session, &info, &space), expected);
    return space;
}
size_t private_bytes() {
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof counters;
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof counters);
    return counters.PrivateUsage;
}

void test_actions() {
    std::printf("action sets and actions\n");
    XrInstance instance = make_instance();
    VkInstance vk_instance = VK_NULL_HANDLE;
    VkResult vk_result = VK_ERROR_UNKNOWN;
    VkInstanceCreateInfo vk_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    XrVulkanInstanceCreateInfoKHR create{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
    create.pfnGetInstanceProcAddr = &mock_gipa;
    create.vulkanCreateInfo = &vk_info;
    CHECK_XR(XR(CreateVulkanInstanceKHR)(instance, &create, &vk_instance, &vk_result), XR_SUCCESS);
    const VkPhysicalDevice physical = reinterpret_cast<VkPhysicalDevice>(uintptr_t{0xB000});
    const VkDevice device = reinterpret_cast<VkDevice>(uintptr_t{0xF000});
    g_mock.device = device;
    XrSession session = make_session(instance, vk_instance, physical, device);
    const XrSpace stage = make_space(session, XR_REFERENCE_SPACE_TYPE_STAGE);
    XrPath left = XR_NULL_PATH, right = XR_NULL_PATH;
    CHECK_XR(XR(StringToPath)(instance, "/user/hand/left", &left), XR_SUCCESS);
    CHECK_XR(XR(StringToPath)(instance, "/user/hand/right", &right), XR_SUCCESS);
    // Which hand a space follows: -0.2 m is the left one, 0.2 m the right one.
    const auto hand_x = [&](XrSpace space) {
        XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
        CHECK_XR(XR(LocateSpace)(space, stage, 0, &location), XR_SUCCESS);
        return location.pose.position.x;
    };

    // Handles that never named an action set or an action.
    int nothing = 0;
    const XrActionSet no_set = reinterpret_cast<XrActionSet>(&nothing);
    const XrAction no_action = reinterpret_cast<XrAction>(&nothing);
    make_action_set(reinterpret_cast<XrInstance>(&nothing), "nowhere", XR_ERROR_HANDLE_INVALID);
    make_action_set(XR_NULL_HANDLE, "nowhere", XR_ERROR_HANDLE_INVALID);
    make_action(no_set, "nothing", {}, XR_ERROR_HANDLE_INVALID);
    make_action(XR_NULL_HANDLE, "nothing", {}, XR_ERROR_HANDLE_INVALID);
    make_action_space(session, no_action, XR_NULL_PATH, XR_ERROR_HANDLE_INVALID);
    make_action_space(session, XR_NULL_HANDLE, XR_NULL_PATH, XR_ERROR_HANDLE_INVALID);
    CHECK_XR(XR(DestroyActionSet)(no_set), XR_ERROR_HANDLE_INVALID);
    CHECK_XR(XR(DestroyAction)(no_action), XR_ERROR_HANDLE_INVALID);

    // An action belongs to the set it was made from, and a space takes its hand from it.
    const XrActionSet first = make_action_set(instance, "first");
    const XrActionSet second = make_action_set(instance, "second");
    const XrAction both = make_action(first, "grip", {left, right});
    const XrAction only_right = make_action(first, "aim", {right});
    const XrAction named = make_action(first, "right_pose");
    const XrAction plain = make_action(first, "pose");
    const XrAction other = make_action(second, "grip", {left, right});
    CHECK(both && only_right && named && plain && other);
    {
        XrActionCreateInfo bad{XR_TYPE_ACTION_CREATE_INFO};
        bad.countSubactionPaths = 2;  // and no paths
        XrAction none = XR_NULL_HANDLE;
        CHECK_XR(XR(CreateAction)(first, &bad, &none), XR_ERROR_VALIDATION_FAILURE);
        CHECK_XR(XR(CreateAction)(first, nullptr, &none), XR_ERROR_VALIDATION_FAILURE);
        CHECK(none == XR_NULL_HANDLE);
    }
    const XrSpace left_grip = make_action_space(session, both, left);
    CHECK(hand_x(left_grip) == -0.2f);
    CHECK(hand_x(make_action_space(session, both, right)) == 0.2f);
    CHECK(hand_x(make_action_space(session, only_right)) == 0.2f);
    CHECK(hand_x(make_action_space(session, named)) == 0.2f);
    CHECK(hand_x(make_action_space(session, plain)) == -0.2f);
    CHECK(hand_x(make_action_space(session, other, right)) == 0.2f);

    // A destroyed action is no handle any more; the spaces made from it stay.
    CHECK_XR(XR(DestroyAction)(only_right), XR_SUCCESS);
    CHECK_XR(XR(DestroyAction)(only_right), XR_ERROR_HANDLE_INVALID);
    make_action_space(session, only_right, XR_NULL_PATH, XR_ERROR_HANDLE_INVALID);
    make_action_space(session, only_right, right, XR_ERROR_HANDLE_INVALID);

    // A set takes its actions along, and only its own.
    CHECK_XR(XR(DestroyActionSet)(first), XR_SUCCESS);
    CHECK_XR(XR(DestroyActionSet)(first), XR_ERROR_HANDLE_INVALID);
    make_action(first, "late", {}, XR_ERROR_HANDLE_INVALID);
    for (XrAction gone : {both, named, plain}) {
        make_action_space(session, gone, left, XR_ERROR_HANDLE_INVALID);
        CHECK_XR(XR(DestroyAction)(gone), XR_ERROR_HANDLE_INVALID);
    }
    CHECK(hand_x(left_grip) == -0.2f);
    CHECK(hand_x(make_action_space(session, other, left)) == -0.2f);
    const XrAction late = make_action(second, "late", {left});
    CHECK(hand_x(make_action_space(session, late)) == -0.2f);

    // The instance takes the sets and actions left behind along.
    CHECK_XR(XR(DestroyInstance)(instance), XR_SUCCESS);
    instance = make_instance();
    CHECK_XR(XR(CreateVulkanInstanceKHR)(instance, &create, &vk_instance, &vk_result), XR_SUCCESS);
    session = make_session(instance, vk_instance, physical, device);
    make_action(second, "after", {}, XR_ERROR_HANDLE_INVALID);
    for (XrAction gone : {other, late}) {
        make_action_space(session, gone, XR_NULL_PATH, XR_ERROR_HANDLE_INVALID);
        CHECK_XR(XR(DestroyAction)(gone), XR_ERROR_HANDLE_INVALID);
    }
    CHECK_XR(XR(DestroyActionSet)(second), XR_ERROR_HANDLE_INVALID);
    CHECK_XR(XR(DestroySession)(session), XR_SUCCESS);
    CHECK_XR(XR(DestroyInstance)(instance), XR_SUCCESS);
    make_action_set(instance, "orphan", XR_ERROR_HANDLE_INVALID);  // no instance at all

    // Nothing stays behind: the same sets and actions over and over, left to
    // their set in one half of the rounds and to their instance in the other.
    // Leaked, every round would keep some 2 KB.
    const std::string long_name(XR_MAX_ACTION_NAME_SIZE - 2, 'a');
    const auto round = [&](bool leave_to_instance) {
        const XrInstance owner = make_instance();
        XrPath hands[2] = {XR_NULL_PATH, XR_NULL_PATH};
        XR(StringToPath)(owner, "/user/hand/left", &hands[0]);
        XR(StringToPath)(owner, "/user/hand/right", &hands[1]);
        const XrActionSet set = make_action_set(owner, "round");
        for (int i = 0; i < 8; ++i) make_action(set, (long_name + static_cast<char>('a' + i)).c_str(), {hands[0], hands[1]});
        if (!leave_to_instance) CHECK_XR(XR(DestroyActionSet)(set), XR_SUCCESS);
        CHECK_XR(XR(DestroyInstance)(owner), XR_SUCCESS);
    };
    const int rounds = 20000;
    for (int i = 0; i < 200; ++i) round(i % 2 != 0);  // what the heap keeps for itself
    const size_t before = private_bytes();
    for (int i = 0; i < rounds; ++i) round(i % 2 != 0);
    const size_t after = private_bytes();
    const long long grown = static_cast<long long>(after) - static_cast<long long>(before);
    std::printf("  %d rounds of a set with 8 actions: private bytes %+lld\n", rounds, grown);
    CHECK(before != 0 && grown < 4 * 1024 * 1024);
    CHECK(g_mock.errors == 0);
}

// The same calls on the real driver, with the images a game asks for.
void test_real() {
    HMODULE vulkan = LoadLibraryW(L"vulkan-1.dll");
    auto gipa = vulkan ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(vulkan, "vkGetInstanceProcAddr")) : nullptr;
    if (!gipa) {
        std::printf("real Vulkan: skipped, no vulkan-1.dll\n");
        return;
    }
    auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance_info.pApplicationInfo = &app;
    VkInstance vk_instance = VK_NULL_HANDLE;
    if (!create_instance || create_instance(&instance_info, nullptr, &vk_instance) != VK_SUCCESS) {
        std::printf("real Vulkan: skipped, no instance\n");
        return;
    }
    auto destroy_instance = reinterpret_cast<PFN_vkDestroyInstance>(gipa(vk_instance, "vkDestroyInstance"));
    auto create_device = reinterpret_cast<PFN_vkCreateDevice>(gipa(vk_instance, "vkCreateDevice"));
    auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(vk_instance, "vkGetPhysicalDeviceProperties"));
    auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(vk_instance, "vkGetDeviceProcAddr"));

    const XrInstance instance = make_instance();
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    if (XR(GetVulkanGraphicsDeviceKHR)(instance, 1, vk_instance, &physical) != XR_SUCCESS || !physical) {
        std::printf("real Vulkan: skipped, no device\n");
        XR(DestroyInstance)(instance);
        destroy_instance(vk_instance, nullptr);
        return;
    }
    VkPhysicalDeviceProperties gpu{};
    properties(physical, &gpu);
    std::printf("real Vulkan: %s\n", gpu.deviceName);

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = 0;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue;
    VkDevice device = VK_NULL_HANDLE;
    CHECK(create_device(physical, &device_info, nullptr, &device) == VK_SUCCESS);
    if (device) {
        auto destroy_device = reinterpret_cast<PFN_vkDestroyDevice>(gdpa(device, "vkDestroyDevice"));
        const XrSession session = make_session(instance, vk_instance, physical, device);
        for (int round = 0; round < 3; ++round) {
            XrSwapchainCreateInfo color = eye_swapchain();
            XrSwapchainCreateInfo depth = eye_swapchain();
            depth.format = VK_FORMAT_D32_SFLOAT;
            depth.usageFlags = XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
            XrSwapchain chains[2] = {XR_NULL_HANDLE, XR_NULL_HANDLE};
            CHECK_XR(XR(CreateSwapchain)(session, &color, &chains[0]), XR_SUCCESS);
            CHECK_XR(XR(CreateSwapchain)(session, &depth, &chains[1]), XR_SUCCESS);
            for (XrSwapchain chain : chains) {
                if (!chain) continue;
                uint32_t n = 0;
                XrSwapchainImageVulkanKHR images[3] = {{XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR}, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR}, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR}};
                CHECK_XR(XR(EnumerateSwapchainImages)(chain, 3, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(images)), XR_SUCCESS);
                CHECK(n == 3 && images[0].image && images[1].image && images[2].image);
                for (uint32_t i = 0; i < 6; ++i) {
                    uint32_t index = 99;
                    CHECK_XR(XR(AcquireSwapchainImage)(chain, nullptr, &index), XR_SUCCESS);
                    CHECK(index == i % 3);
                    CHECK_XR(XR(WaitSwapchainImage)(chain, nullptr), XR_SUCCESS);
                    CHECK_XR(XR(ReleaseSwapchainImage)(chain, nullptr), XR_SUCCESS);
                }
            }
            // An image no driver makes fails cleanly; the validation layers would tell a leak.
            XrSwapchainCreateInfo bad = eye_swapchain();
            bad.width = 1u << 20;
            bad.height = 1u << 20;
            XrSwapchain none = XR_NULL_HANDLE;
            CHECK(XR(CreateSwapchain)(session, &bad, &none) != XR_SUCCESS && none == XR_NULL_HANDLE);
            // Odd rounds leave the swapchains to the session.
            if (round % 2 == 0)
                for (XrSwapchain chain : chains)
                    if (chain) CHECK_XR(XR(DestroySwapchain)(chain), XR_SUCCESS);
        }
        CHECK_XR(XR(DestroySession)(session), XR_SUCCESS);
        destroy_device(device, nullptr);
    }
    CHECK_XR(XR(DestroyInstance)(instance), XR_SUCCESS);
    destroy_instance(vk_instance, nullptr);
}

}  // namespace

int main(int argc, char** argv) {
    // The defaults are what is tested: 90 Hz, 2064x2208.
    SetEnvironmentVariableW(L"AXRB_NULLXR_HZ", nullptr);
    SetEnvironmentVariableW(L"AXRB_NULLXR_SIZE", nullptr);
    std::string path = argc > 1 ? argv[1] : "";
    if (path.empty()) {
        char self[MAX_PATH];
        GetModuleFileNameA(nullptr, self, MAX_PATH);
        path = self;
        path = path.substr(0, path.find_last_of("\\/") + 1) + "axrb_nullxr.dll";
    }
    HMODULE runtime = LoadLibraryA(path.c_str());
    if (!runtime) {
        std::printf("cannot load %s (%lu)\n", path.c_str(), GetLastError());
        return 2;
    }
    using Negotiate = XrResult(XRAPI_CALL*)(const XrNegotiateLoaderInfo*, XrNegotiateRuntimeRequest*);
    auto negotiate = reinterpret_cast<Negotiate>(GetProcAddress(runtime, "xrNegotiateLoaderRuntimeInterface"));
    XrNegotiateLoaderInfo loader{XR_LOADER_INTERFACE_STRUCT_LOADER_INFO, XR_LOADER_INFO_STRUCT_VERSION, sizeof(XrNegotiateLoaderInfo)};
    loader.minInterfaceVersion = 1;
    loader.maxInterfaceVersion = XR_CURRENT_LOADER_RUNTIME_VERSION;
    loader.minApiVersion = XR_MAKE_VERSION(1, 0, 0);
    loader.maxApiVersion = XR_MAKE_VERSION(1, 1, 0);
    XrNegotiateRuntimeRequest request{XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST, XR_RUNTIME_INFO_STRUCT_VERSION, sizeof(XrNegotiateRuntimeRequest)};
    if (!negotiate || negotiate(&loader, &request) != XR_SUCCESS || !request.getInstanceProcAddr) {
        std::printf("%s does not negotiate\n", path.c_str());
        return 2;
    }
    g_gipa = request.getInstanceProcAddr;

    test_pacing_model();
    test_mock();
    test_time();
    test_actions();
    test_real();
    std::printf("%d checks, %d failed\n", g_checked, g_failed);
    return g_failed ? 1 : 0;
}
