// OpenGL ES sessions where ANGLE draws with Metal (gles_share.h).
//
// The host's session is on a device of MoltenVK's that is made here. An image
// of it is a Metal texture on the GPU ANGLE uses as well: ANGLE gets that
// texture (EGL_ANGLE_metal_texture_client_buffer), so that nothing is copied
// between the two. Each has a queue of its own. A timeline semaphore, whose
// Metal event ANGLE signals (EGL_ANGLE_metal_shared_event_sync), makes the
// copies come after the app's drawing without the CPU waiting for the GPU.

#define VK_USE_PLATFORM_METAL_EXT 1
#define VK_NO_PROTOTYPES 1
#include "gles_share.h"

#include "../libgles.h"

#include "../../log.h"
#include "../../vk_host.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <sstream>

namespace axrb::hle {

// ANGLE's own device is Metal's: there is none of Vulkan to share.
bool angle_hook_vulkan(void*) { return true; }
bool angle_vulkan(AngleVulkan*) { return false; }
void angle_etc2_textures(Etc2Textures) {}
bool angle_etc2_on_gpu() { return false; }
std::recursive_mutex& angle_queue_lock() {
    static std::recursive_mutex lock;
    return lock;
}

}  // namespace axrb::hle

namespace axrb::hle::xrlayers {

namespace {

#define GL(name, result, ...) static const auto name = reinterpret_cast<result(__stdcall*)(__VA_ARGS__)>(gles_function(#name))

constexpr int kNone = 0x3038, kExtensions = 0x3055;
constexpr uint32_t kMetalTexture = 0x34A7;
constexpr uint32_t kMetalSync = 0x34D8;
constexpr intptr_t kSyncEvent = 0x34D9, kSyncValueLow = 0x34DA, kSyncValueHigh = 0x34DB;

bool has_word(const char* list, const char* word) {
    std::istringstream in(list ? list : "");
    for (std::string w; in >> w;)
        if (w == word) return true;
    return false;
}

// The names in `wanted` once each, and those of `optional` that are offered.
class Extensions {
public:
    explicit Extensions(std::vector<VkExtensionProperties> offered) : offered_(std::move(offered)) {}
    void want(const std::string& names) {
        std::istringstream in(names);
        for (std::string w; in >> w;)
            if (std::find(names_.begin(), names_.end(), w) == names_.end()) names_.push_back(w);
    }
    bool offers(const char* name) const {
        return std::any_of(offered_.begin(), offered_.end(), [&](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, name) == 0; });
    }
    bool want_if_offered(const char* name) {
        if (!offers(name)) return false;
        want(name);
        return true;
    }
    template <class Info>
    void put(Info& info) {
        pointers_.clear();
        for (const std::string& n : names_) pointers_.push_back(n.c_str());
        info.enabledExtensionCount = static_cast<uint32_t>(pointers_.size());
        info.ppEnabledExtensionNames = pointers_.data();
    }

private:
    const std::vector<VkExtensionProperties> offered_;
    std::vector<std::string> names_;
    std::vector<const char*> pointers_;
};

class MetalShare final : public GlesShare {
public:
    explicit MetalShare(uint64_t display) : display_(display) {}
    ~MetalShare() override {
        if (vk_device_) {
            const auto idle = device_function<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle");
            const auto destroy_semaphore = device_function<PFN_vkDestroySemaphore>("vkDestroySemaphore");
            const auto destroy = device_function<PFN_vkDestroyDevice>("vkDestroyDevice");
            idle(vk_device_);
            graphics_.reset();
            if (timeline_) destroy_semaphore(vk_device_, timeline_, nullptr);
            destroy(vk_device_, nullptr);
        }
        if (instance_) instance_function<PFN_vkDestroyInstance>("vkDestroyInstance")(instance_, nullptr);
    }

    bool start(const VulkanWishes& wishes, XrGraphicsBindingVulkanKHR* binding) {
        GL(eglQueryString, const char*, uint64_t, int);
        const char* offered = eglQueryString ? eglQueryString(display_, kExtensions) : nullptr;
        if (!has_word(offered, "EGL_ANGLE_metal_texture_client_buffer")) {
            LOGW("xr", "gles: this ANGLE does not draw to Metal textures of others (EGL_ANGLE_metal_texture_client_buffer)");
            return false;
        }
        signals_ = has_word(offered, "EGL_ANGLE_metal_shared_event_sync") && gles_function("eglCreateSync") && gles_function("eglDestroySync");
        if (!signals_) LOGW("xr", "gles: without EGL_ANGLE_metal_shared_event_sync the CPU waits for each frame's drawing");
        if (!make_instance(wishes) || !make_device(wishes) || !make_timeline()) return false;
        *binding = {XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
        binding->instance = instance_;
        binding->physicalDevice = physical_;
        binding->device = vk_device_;
        binding->queueFamilyIndex = family_;
        graphics_ = vulkan_device(*binding, &angle_queue_lock());
        return graphics_ != nullptr;
    }

    VulkanDevice& device() override { return *graphics_; }

    VkImage create(const VkImageCreateInfo& info, uint64_t* egl) override {
        GL(eglCreateImageKHR, uint64_t, uint64_t, uint64_t, uint32_t, const void*, const int*);
        VkExportMetalObjectCreateInfoEXT exports{VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECT_CREATE_INFO_EXT, info.pNext, VK_EXPORT_METAL_OBJECT_TYPE_METAL_TEXTURE_BIT_EXT};
        VkImageCreateInfo with = info;
        with.pNext = &exports;
        const VkImage image = graphics_->create_shared(with);
        if (!image) return image;
        VkExportMetalTextureInfoEXT texture{VK_STRUCTURE_TYPE_EXPORT_METAL_TEXTURE_INFO_EXT};
        texture.image = image;
        texture.plane = VK_IMAGE_ASPECT_PLANE_0_BIT;
        const VkExportMetalObjectsInfoEXT objects{VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT, &texture};
        export_objects_(vk_device_, const_cast<VkExportMetalObjectsInfoEXT*>(&objects));
        const int attributes[] = {kNone};
        *egl = texture.mtlTexture ? eglCreateImageKHR(display_, 0, kMetalTexture, texture.mtlTexture, attributes) : 0;
        return image;
    }
    void destroy(VkImage image) override {
        copied_.erase(image);
        graphics_->destroy_shared(image);
    }

    // The copy of what was drawn last must have been done. It has been for
    // long, except when the runtime gave the image back unused.
    void acquire(const std::vector<Part>& parts) override {
        uint64_t value = 0;
        for (const Part& p : parts)
            if (const auto it = copied_.find(p.image); it != copied_.end()) value = std::max(value, it->second);
        if (!value) return;
        VkSemaphoreWaitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        info.semaphoreCount = 1;
        info.pSemaphores = &timeline_;
        info.pValues = &value;
        if (wait_(vk_device_, &info, 1000000000) != VK_SUCCESS) LOGW("xr", "gles: the copy of an image takes over a second");
    }

    bool copy(const std::vector<Part>& parts, const Image& to, bool flip) override {
        GL(glFlush, void, void);
        GL(glFinish, void, void);
        VulkanDevice::Order order;
        order.timeline = timeline_;
        const uint64_t drawn = ++value_;
        if (signal(drawn)) {
            order.after = drawn;
            glFlush();
        } else {
            glFinish();
        }
        order.done = ++value_;
        std::vector<VulkanDevice::Single> from;
        for (const Part& p : parts) from.push_back({p.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL});
        if (!graphics_->copy(from, to, flip, &order)) return false;
        for (const Part& p : parts) copied_[p.image] = order.done;
        return true;
    }

private:
    PFN_vkGetInstanceProcAddr gipa() const { return reinterpret_cast<PFN_vkGetInstanceProcAddr>(vulkan_host_get_instance_proc_addr()); }
    template <class F>
    F instance_function(const char* name) const {
        return reinterpret_cast<F>(gipa()(instance_, name));
    }
    template <class F>
    F device_function(const char* name) const {
        return reinterpret_cast<F>(instance_function<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr")(vk_device_, name));
    }

    bool make_instance(const VulkanWishes& wishes) {
        if (!gipa()) return false;
        const auto enumerate = instance_function<PFN_vkEnumerateInstanceExtensionProperties>("vkEnumerateInstanceExtensionProperties");
        const auto create = instance_function<PFN_vkCreateInstance>("vkCreateInstance");
        if (!enumerate || !create) return false;
        uint32_t n = 0;
        enumerate(nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> offered(n);
        enumerate(nullptr, &n, offered.data());
        offered.resize(n);
        Extensions extensions(std::move(offered));
        extensions.want(wishes.instance_extensions);
        const VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "AXRB", 1, "ANGLE", 1, VK_API_VERSION_1_1};
        VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        info.pApplicationInfo = &app;
        // A loader lists MoltenVK only for who asks for such devices.
        if (extensions.want_if_offered(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) info.flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
        extensions.put(info);
        const VkResult r = create(&info, nullptr, &instance_);
        if (r != VK_SUCCESS) {
            instance_ = VK_NULL_HANDLE;
            LOGW("xr", "gles: no Vulkan instance for the session (%d)", r);
        }
        return r == VK_SUCCESS;
    }

    bool make_device(const VulkanWishes& wishes) {
        physical_ = wishes.physical ? wishes.physical(instance_) : VK_NULL_HANDLE;
        if (!physical_) return false;
        uint32_t n = 0;
        const auto families = instance_function<PFN_vkGetPhysicalDeviceQueueFamilyProperties>("vkGetPhysicalDeviceQueueFamilyProperties");
        families(physical_, &n, nullptr);
        std::vector<VkQueueFamilyProperties> family(n);
        families(physical_, &n, family.data());
        const auto graphics = std::find_if(family.begin(), family.end(), [](const VkQueueFamilyProperties& f) { return f.queueFlags & VK_QUEUE_GRAPHICS_BIT; });
        if (graphics == family.end()) return false;
        family_ = static_cast<uint32_t>(graphics - family.begin());
        const auto enumerate = instance_function<PFN_vkEnumerateDeviceExtensionProperties>("vkEnumerateDeviceExtensionProperties");
        n = 0;
        enumerate(physical_, nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> offered(n);
        enumerate(physical_, nullptr, &n, offered.data());
        offered.resize(n);
        Extensions extensions(std::move(offered));
        for (const char* needed : {VK_EXT_METAL_OBJECTS_EXTENSION_NAME, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME})
            if (!extensions.want_if_offered(needed)) {
                LOGW("xr", "gles: the Vulkan device has no %s", needed);
                return false;
            }
        extensions.want(wishes.device_extensions);
        extensions.want_if_offered("VK_KHR_portability_subset");  // must be enabled where there is one
        const float priority = 1.0f;
        const VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family_, 1, &priority};
        VkPhysicalDeviceTimelineSemaphoreFeatures timeline{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES, nullptr, VK_TRUE};
        VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &timeline};
        info.queueCreateInfoCount = 1;
        info.pQueueCreateInfos = &queue;
        extensions.put(info);
        const VkResult r = instance_function<PFN_vkCreateDevice>("vkCreateDevice")(physical_, &info, nullptr, &vk_device_);
        if (r != VK_SUCCESS) {
            vk_device_ = VK_NULL_HANDLE;
            LOGW("xr", "gles: no Vulkan device for the session (%d)", r);
            return false;
        }
        export_objects_ = device_function<PFN_vkExportMetalObjectsEXT>("vkExportMetalObjectsEXT");
        wait_ = device_function<PFN_vkWaitSemaphoresKHR>("vkWaitSemaphoresKHR");
        return export_objects_ && wait_;
    }

    bool make_timeline() {
        VkExportMetalObjectCreateInfoEXT exports{VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECT_CREATE_INFO_EXT, nullptr, VK_EXPORT_METAL_OBJECT_TYPE_METAL_SHARED_EVENT_BIT_EXT};
        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, &exports, VK_SEMAPHORE_TYPE_TIMELINE, 0};
        const VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
        if (device_function<PFN_vkCreateSemaphore>("vkCreateSemaphore")(vk_device_, &info, nullptr, &timeline_) != VK_SUCCESS) {
            timeline_ = VK_NULL_HANDLE;
            return false;
        }
        VkExportMetalSharedEventInfoEXT event{VK_STRUCTURE_TYPE_EXPORT_METAL_SHARED_EVENT_INFO_EXT};
        event.semaphore = timeline_;
        VkExportMetalObjectsInfoEXT objects{VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECTS_INFO_EXT, &event};
        export_objects_(vk_device_, &objects);
        event_ = event.mtlSharedEvent;
        signals_ = signals_ && event_;
        return true;
    }

    // The event gets `value` when the current context's commands so far are done.
    bool signal(uint64_t value) {
        GL(eglCreateSync, uint64_t, uint64_t, uint32_t, const intptr_t*);
        GL(eglDestroySync, uint32_t, uint64_t, uint64_t);
        if (!signals_) return false;
        const intptr_t attributes[] = {kSyncEvent,     reinterpret_cast<intptr_t>(event_),    kSyncValueLow, static_cast<intptr_t>(value & 0xFFFFFFFF),
                                       kSyncValueHigh, static_cast<intptr_t>(value >> 32), kNone};
        const uint64_t sync = eglCreateSync(display_, kMetalSync, attributes);
        if (!sync) {
            LOGW("xr", "gles: ANGLE signals no Metal event; the CPU waits for each frame's drawing instead");
            signals_ = false;
            return false;
        }
        eglDestroySync(display_, sync);
        return true;
    }

    const uint64_t display_;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice vk_device_ = VK_NULL_HANDLE;
    uint32_t family_ = 0;
    std::unique_ptr<VulkanDevice> graphics_;
    PFN_vkExportMetalObjectsEXT export_objects_ = nullptr;
    PFN_vkWaitSemaphoresKHR wait_ = nullptr;
    VkSemaphore timeline_ = VK_NULL_HANDLE;
    MTLSharedEvent_id event_ = nullptr;
    bool signals_ = false;
    uint64_t value_ = 0;
    std::map<VkImage, uint64_t> copied_;  // the timeline's value once the last copy is done
};

}  // namespace

std::unique_ptr<GlesShare> GlesShare::make(uint64_t display, const VulkanWishes& wishes, XrGraphicsBindingVulkanKHR* binding) {
    auto share = std::make_unique<MetalShare>(display);
    return share->start(wishes, binding) ? std::move(share) : nullptr;
}

}  // namespace axrb::hle::xrlayers
