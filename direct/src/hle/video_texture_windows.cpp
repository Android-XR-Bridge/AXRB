#include "video_texture.h"

#include "gles_buffers.h"
#include "libgles.h"
#include "video_layer_windows.h"

#include "../log.h"
#include "../media_engine.h"
#include "../vk_host.h"

#define VK_NO_PROTOTYPES 1
#define VK_USE_PLATFORM_WIN32_KHR 1
#include <vulkan/vulkan.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <list>
#include <mutex>
#include <vector>

namespace axrb::hle {

namespace {

using media::Com;

#define EGL(name, result, ...) static const auto name = reinterpret_cast<result(__stdcall*)(__VA_ARGS__)>(gles_function(#name))

constexpr size_t kShared = 3;  // of a size: OpenGL ES may be two pictures behind

// Memory of both: Direct3D's texture is ANGLE's image.
struct Shared {
    int width = 0, height = 0;
    Com<ID3D11Texture2D> texture;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint64_t egl = 0;      // EGLImage
    uint32_t layout = 0;   // as ANGLE left it
    uint64_t reading = 0;  // EGLSync: signalled once OpenGL ES has read it
    ULONGLONG used = 0;    // when, in milliseconds
};

struct Textures {
    std::mutex lock;  // everything below
    uint64_t display = 0;
    uint32_t serial = 0;  // of the device
    VkDevice device = VK_NULL_HANDLE;
    PFN_vkCreateImage create_image = nullptr;
    PFN_vkDestroyImage destroy_image = nullptr;
    PFN_vkGetImageMemoryRequirements requirements = nullptr;
    PFN_vkGetMemoryWin32HandlePropertiesKHR handle_properties = nullptr;
    PFN_vkAllocateMemory allocate = nullptr;
    PFN_vkFreeMemory free = nullptr;
    PFN_vkBindImageMemory bind = nullptr;
    Com<ID3D11DeviceContext4> context;
    Com<ID3D11Fence> fence;  // Direct3D has written
    HANDLE event = nullptr;
    UINT64 written = 0;
    std::list<Shared> shared;
    int checked = 0;  // pictures
};
Textures& textures() {
    static Textures& t = *new Textures();
    return t;
}

std::atomic<bool> g_work{true};

HRESULT called(HRESULT hr) { return media::gpu_pictures().called(hr); }
bool failed(const char* what, long code = 0) {
    if (g_work.exchange(false)) LOGW("gles", "SurfaceTexture: video goes through the CPU: %s (0x%08lx)", what, static_cast<unsigned long>(code));
    return false;
}

// textures().lock held for the rest.

bool prepare(Textures& t, uint64_t display) {
    AngleVulkan v;
    if (!angle_vulkan(&v)) return failed("ANGLE does not use Vulkan");
    if (t.event && t.serial == v.serial) return true;
    t.shared.clear();  // went with the device
    t.serial = v.serial;
    if (!gles_function("glAcquireTexturesANGLE") || !gles_function("glReleaseTexturesANGLE") || !gles_function("eglCreateSyncKHR")) return failed("ANGLE is too old");
    const auto instance = reinterpret_cast<VkInstance>(v.instance);
    const auto get = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vulkan_host_get_instance_proc_addr());
    const auto get_device = reinterpret_cast<PFN_vkGetDeviceProcAddr>(get(instance, "vkGetDeviceProcAddr"));
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(get(instance, "vkGetPhysicalDeviceProperties2KHR"));
    t.device = reinterpret_cast<VkDevice>(v.device);
    const auto find = [&](auto& function, const char* name) {
        function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(get_device(t.device, name));
        return function != nullptr;
    };
    if (!properties || !find(t.create_image, "vkCreateImage") || !find(t.destroy_image, "vkDestroyImage") || !find(t.requirements, "vkGetImageMemoryRequirements") ||
        !find(t.handle_properties, "vkGetMemoryWin32HandlePropertiesKHR") || !find(t.allocate, "vkAllocateMemory") || !find(t.free, "vkFreeMemory") ||
        !find(t.bind, "vkBindImageMemory"))
        return failed("no Vulkan function to share memory with");

    ID3D11Device* const device = media::decoder_gpu().device;
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 all{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
    properties(reinterpret_cast<VkPhysicalDevice>(v.physical), &all);
    Com<IDXGIDevice> dxgi;
    Com<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(dxgi.put()))) || FAILED(dxgi->GetAdapter(adapter.put())) || FAILED(adapter->GetDesc(&desc)) ||
        !id.deviceLUIDValid || std::memcmp(id.deviceLUID, &desc.AdapterLuid, sizeof desc.AdapterLuid))
        return failed("another GPU decodes than draws");

    Com<ID3D11Device5> device5;
    HRESULT hr = called(device->QueryInterface(IID_PPV_ARGS(device5.put())));
    if (SUCCEEDED(hr)) hr = called(media::decoder_gpu().context->QueryInterface(IID_PPV_ARGS(t.context.put())));
    if (SUCCEEDED(hr)) hr = called(device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(t.fence.put())));
    if (FAILED(hr)) return failed("no fence", hr);
    t.display = display;
    if (!t.event && !(t.event = CreateEventW(nullptr, FALSE, FALSE, nullptr))) return failed("no event");
    LOGI("gles", "SurfaceTexture: video stays on the GPU");
    return true;
}

// Once neither reads or writes it.
void destroy(Textures& t, Shared& s) {
    EGL(eglDestroyImageKHR, unsigned, uint64_t, uint64_t);
    EGL(eglDestroySyncKHR, unsigned, uint64_t, uint64_t);
    if (s.reading) eglDestroySyncKHR(t.display, s.reading);
    if (s.egl) eglDestroyImageKHR(t.display, s.egl);
    if (s.image) t.destroy_image(t.device, s.image, nullptr);
    if (s.memory) t.free(t.device, s.memory, nullptr);
}

bool share(Textures& t, Shared& s, int width, int height) {
    const auto w = static_cast<UINT>(width), h = static_cast<UINT>(height);
    s.width = width, s.height = height;
    const D3D11_TEXTURE2D_DESC desc{w, h, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0,
                                    D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE};
    Com<IDXGIResource1> resource;
    HANDLE handle = nullptr;
    HRESULT hr = called(media::decoder_gpu().device->CreateTexture2D(&desc, nullptr, s.texture.put()));
    if (SUCCEEDED(hr)) hr = s.texture->QueryInterface(IID_PPV_ARGS(resource.put()));
    if (SUCCEEDED(hr)) hr = called(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &handle));
    if (FAILED(hr)) return failed("no texture to share", hr);

    constexpr auto kType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
    const VkExternalMemoryImageCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, nullptr, kType};
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &external};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R8G8B8A8_UNORM;
    info.extent = {w, h, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkResult r = t.create_image(t.device, &info, nullptr, &s.image);
    if (r == VK_SUCCESS) {
        VkMemoryRequirements needs{};
        t.requirements(t.device, s.image, &needs);
        VkMemoryWin32HandlePropertiesKHR can{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
        r = t.handle_properties(t.device, kType, handle, &can);
        unsigned long type = 0;
        if (r == VK_SUCCESS && !_BitScanForward(&type, needs.memoryTypeBits & can.memoryTypeBits)) r = VK_ERROR_INVALID_EXTERNAL_HANDLE;
        const VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, s.image, VK_NULL_HANDLE};
        const VkImportMemoryWin32HandleInfoKHR import{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR, &dedicated, kType, handle, nullptr};
        const VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &import, needs.size, type};
        if (r == VK_SUCCESS) r = t.allocate(t.device, &allocation, nullptr, &s.memory);
        if (r == VK_SUCCESS) r = t.bind(t.device, s.image, s.memory, 0);
    }
    CloseHandle(handle);
    if (FAILED(called(r == VK_SUCCESS ? S_OK : E_FAIL))) return failed("Vulkan does not take the texture", r);

    EGL(eglCreateImageKHR, uint64_t, uint64_t, uint64_t, uint32_t, const void*, const int*);
    info.pNext = nullptr;
    const auto address = reinterpret_cast<uint64_t>(&info);
    const int attributes[] = {0x34D4, static_cast<int>(address >> 32), 0x34D5, static_cast<int>(address), 0x3038};  // EGL_VULKAN_IMAGE_CREATE_INFO_*
    s.egl = eglCreateImageKHR(t.display, 0, 0x34D3 /* EGL_VULKAN_IMAGE_ANGLE */, &s.image, attributes);
    s.layout = 0x958D;  // GL_LAYOUT_GENERAL_EXT
    return SUCCEEDED(called(s.egl ? S_OK : E_FAIL)) || failed("no EGLImage");
}

// Whether OpenGL ES has read it, after waiting for so long.
bool is_free(Textures& t, Shared& s, uint64_t wait_ns) {
    EGL(eglClientWaitSyncKHR, int, uint64_t, uint64_t, int, uint64_t);
    EGL(eglDestroySyncKHR, unsigned, uint64_t, uint64_t);
    if (!s.reading) return true;
    if (eglClientWaitSyncKHR(t.display, s.reading, wait_ns ? 1 : 0 /* flush */, wait_ns) != 0x30F6) return false;  // EGL_CONDITION_SATISFIED
    eglDestroySyncKHR(t.display, s.reading);
    s.reading = 0;
    return true;
}

// Those nobody has used for a second; with now = 0 all that can go.
void drop(Textures& t, ULONGLONG now) {
    std::erase_if(t.shared, [&](Shared& s) {
        const bool gone = (!now || now - s.used > 1000) && is_free(t, s, 0);
        if (gone) destroy(t, s);
        return gone;
    });
}

Shared* take(Textures& t, int width, int height) {
    const ULONGLONG now = GetTickCount64();
    drop(t, now);
    Shared *found = nullptr, *oldest = nullptr;
    size_t count = 0;
    for (Shared& s : t.shared) {
        if (s.width != width || s.height != height) continue;
        ++count;
        if (!oldest || s.used < oldest->used) oldest = &s;
        if (!found && is_free(t, s, 0)) found = &s;
    }
    if (!found && count < kShared) {
        found = &t.shared.emplace_back();
        if (!share(t, *found, width, height)) {
            destroy(t, *found);
            t.shared.pop_back();
            return nullptr;
        }
    }
    if (!found && is_free(t, *oldest, 1000000000)) found = oldest;
    if (!found) return failed("OpenGL ES hangs"), nullptr;
    found->used = now;
    return found;
}

// Whether the texture has the pixels the CPU would have put there. Drivers share
// memory in ways of their own: the first picture shows whether these two agree on
// it, and the fourth whether they still do once the memory is used again.
bool is_right(const media::PicturePtr& picture, uint32_t texture) {
    const media::PicturePtr whole = media::picture_in_memory(picture);
    if (!whole || !whole->valid()) return true;  // not to be found out
    std::vector<uint8_t> wanted(size_t{4} * whole->crop_width * whole->crop_height), got(wanted.size());
    media::picture_to_rgba(*whole, wanted.data(), size_t{4} * whole->crop_width);
    if (!gles_read_texture(texture, whole->crop_width, whole->crop_height, got.data())) return false;
    for (size_t i = 0; i < got.size(); ++i)
        if (got[i] - wanted[i] > 1 || wanted[i] - got[i] > 1) return false;
    return true;
}

}  // namespace

bool video_textures_work() {
    static const bool wanted = [] {
        const char* setting = std::getenv("AXRB_DIRECT_VIDEO_TEXTURE");
        return !setting || std::strcmp(setting, "0") != 0;
    }();
    return wanted && g_work && media::decoder_gpu().manager && media::gpu_pictures().work;
}

bool video_texture_update(uint64_t display, const media::PicturePtr& picture, uint32_t texture) {
    if (!picture->gpu || !video_textures_work()) return false;
    if (!gles_can_copy()) return failed("OpenGL ES 1 draws it");
    const int width = static_cast<int>(picture->crop_width), height = static_cast<int>(picture->crop_height);
    Textures& t = textures();
    std::lock_guard<std::mutex> held(t.lock);
    if (!prepare(t, display)) return false;
    Shared* const s = take(t, width, height);
    if (!s) return false;
    if (!video_layer_draw(*picture, s->texture.p, width, height)) return failed("the picture is not drawn");
    HRESULT hr = called(t.context->Signal(t.fence.p, ++t.written));
    t.context->Flush();
    if (SUCCEEDED(hr) && t.fence->GetCompletedValue() < t.written) {
        hr = called(t.fence->SetEventOnCompletion(t.written, t.event));
        if (SUCCEEDED(hr) && WaitForSingleObject(t.event, 1000) != WAIT_OBJECT_0) hr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    }
    if (FAILED(hr)) return failed("Direct3D does not finish", hr);
    if (FAILED(called(gles_copy_image(s->egl, &s->layout, texture, picture->crop_width, picture->crop_height) ? S_OK : E_FAIL))) return failed("OpenGL ES does not take the picture");
    EGL(eglCreateSyncKHR, uint64_t, uint64_t, unsigned, const int*);
    s->reading = eglCreateSyncKHR(display, 0x30F9 /* EGL_SYNC_FENCE_KHR */, nullptr);
    if (!s->reading) return failed("no EGLSync");
    if (t.checked < 4 && (++t.checked == 1 || t.checked == 4) && FAILED(called(is_right(picture, texture) ? S_OK : E_FAIL))) return failed("the pixels are wrong");
    return true;
}

void video_textures_trim() {
    Textures& t = textures();
    std::lock_guard<std::mutex> held(t.lock);
    AngleVulkan v;
    if (angle_vulkan(&v) && v.serial == t.serial) drop(t, 0);
}

}  // namespace axrb::hle
