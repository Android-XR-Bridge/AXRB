#include "gles_vulkan.h"
#if defined(__ANDROID__)
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <android/log.h>
#include <elf.h>
#include <link.h>
#include <sys/system_properties.h>
#include <cstring>

namespace axrb::runtime {

GlesOnVulkan g_glesVulkan;

namespace {
// EGL_ANGLE_device_vulkan, EGL_ANGLE_vulkan_image, GL_EXT_semaphore layouts.
constexpr EGLint kVulkanInstance = 0x34A9, kVulkanPhysicalDevice = 0x34AB, kVulkanDevice = 0x34AC,
                 kVulkanQueue = 0x34AF, kVulkanQueueFamily = 0x34D0;
constexpr unsigned kVulkanImage = 0x34D3;
constexpr EGLint kVulkanImageCreateInfoHi = 0x34D4, kVulkanImageCreateInfoLo = 0x34D5;
constexpr EGLint kDevice = 0x322C;  // EGL_DEVICE_EXT
constexpr GLenum GL_LAYOUT_GENERAL_EXT = 0x958D, GL_LAYOUT_COLOR_ATTACHMENT_EXT = 0x958E,
                 GL_LAYOUT_SHADER_READ_ONLY_EXT = 0x9591, GL_LAYOUT_TRANSFER_SRC_EXT = 0x9592,
                 GL_LAYOUT_TRANSFER_DST_EXT = 0x9593;

struct SymbolQuery { const char* suffix; const char* name; void* result; };

uint32_t gnu_hash(const char* s) {
    uint32_t h = 5381;
    for (; *s; ++s) h = h * 33 + static_cast<unsigned char>(*s);
    return h;
}

// A symbol of an already loaded library, from its dynamic symbol table,
// regardless of the linker namespace that loaded it.
int find_symbol(dl_phdr_info* info, size_t, void* data) {
    auto* q = static_cast<SymbolQuery*>(data);
    const char* path = info->dlpi_name;
    const size_t n = path ? std::strlen(path) : 0, m = std::strlen(q->suffix);
    if (n < m || std::strcmp(path + n - m, q->suffix) != 0) return 0;
    const ElfW(Dyn)* dyn = nullptr;
    for (int i = 0; i < info->dlpi_phnum; ++i)
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC)
            dyn = reinterpret_cast<const ElfW(Dyn)*>(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
    if (!dyn) return 0;
    const ElfW(Sym)* symbols = nullptr;
    const char* strings = nullptr;
    const uint32_t* hash = nullptr;
    for (; dyn->d_tag != DT_NULL; ++dyn) {
        if (dyn->d_tag == DT_SYMTAB) symbols = reinterpret_cast<const ElfW(Sym)*>(info->dlpi_addr + dyn->d_un.d_ptr);
        else if (dyn->d_tag == DT_STRTAB) strings = reinterpret_cast<const char*>(info->dlpi_addr + dyn->d_un.d_ptr);
        else if (dyn->d_tag == DT_GNU_HASH) hash = reinterpret_cast<const uint32_t*>(info->dlpi_addr + dyn->d_un.d_ptr);
    }
    if (!symbols || !strings || !hash) return 0;
    const uint32_t buckets_count = hash[0], first = hash[1], bloom_words = hash[2];
    const auto* buckets = reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint64_t*>(hash + 4) + bloom_words);
    const uint32_t* chain = buckets + buckets_count;
    const uint32_t h = gnu_hash(q->name);
    for (uint32_t i = buckets[h % buckets_count]; i && i >= first; ++i) {
        const uint32_t entry = chain[i - first];
        if ((entry | 1) == (h | 1) && std::strcmp(strings + symbols[i].st_name, q->name) == 0 &&
            symbols[i].st_shndx != SHN_UNDEF) {
            q->result = reinterpret_cast<void*>(info->dlpi_addr + symbols[i].st_value);
            return 1;
        }
        if (entry & 1) break;
    }
    return 0;
}

void* loaded_symbol(const char* suffix, const char* name) {
    SymbolQuery q{suffix, name, nullptr};
    dl_iterate_phdr(find_symbol, &q);
    return q.result;
}

GLenum gl_layout(VkImageLayout layout) {
    switch (layout) {
    case VK_IMAGE_LAYOUT_GENERAL: return GL_LAYOUT_GENERAL_EXT;
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: return GL_LAYOUT_COLOR_ATTACHMENT_EXT;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: return GL_LAYOUT_SHADER_READ_ONLY_EXT;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: return GL_LAYOUT_TRANSFER_SRC_EXT;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: return GL_LAYOUT_TRANSFER_DST_EXT;
    default: return GL_NONE;
    }
}

VkImageLayout vulkan_layout(GLenum layout) {
    switch (layout) {
    case GL_LAYOUT_GENERAL_EXT: return VK_IMAGE_LAYOUT_GENERAL;
    case GL_LAYOUT_COLOR_ATTACHMENT_EXT: return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    case GL_LAYOUT_SHADER_READ_ONLY_EXT: return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    case GL_LAYOUT_TRANSFER_SRC_EXT: return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    case GL_LAYOUT_TRANSFER_DST_EXT: return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    default: return VK_IMAGE_LAYOUT_UNDEFINED;
    }
}

bool context_current() {
    if (eglGetCurrentContext() != EGL_NO_CONTEXT) return true;
    static bool reported = false;
    if (!reported) {
        __android_log_print(ANDROID_LOG_WARN, "AXRB.GLES", "swapchain image used without a current GLES context");
        reported = true;
    }
    return false;
}
}  // namespace

VkFormat gles_vulkan_format(int64_t glFormat) {
    switch (glFormat) {
    case GL_RGBA8: return VK_FORMAT_R8G8B8A8_UNORM;
    case GL_SRGB8_ALPHA8: return VK_FORMAT_R8G8B8A8_SRGB;
    case GL_RGBA16F: return VK_FORMAT_R16G16B16A16_SFLOAT;
    default: return VK_FORMAT_UNDEFINED;
    }
}

bool GlesOnVulkan::attach(XrGraphicsBindingVulkanKHR& binding) {
    detach();
    char setting[PROP_VALUE_MAX]{};
    __system_property_get("debug.axrb.gles_vulkan", setting);
    if (std::strcmp(setting, "0") == 0) return false;
    auto* proc = reinterpret_cast<void* (*)(const char*)>(loaded_symbol("/libEGL_angle.so", "eglGetProcAddress"));
    if (!proc) return false;
    auto current_display = reinterpret_cast<EGLDisplay (*)()>(proc("eglGetCurrentDisplay"));
    auto query_display = reinterpret_cast<EGLBoolean (*)(EGLDisplay, EGLint, EGLAttrib*)>(proc("eglQueryDisplayAttribEXT"));
    auto query_device = reinterpret_cast<EGLBoolean (*)(void*, EGLint, EGLAttrib*)>(proc("eglQueryDeviceAttribEXT"));
    create_image_ = reinterpret_cast<decltype(create_image_)>(proc("eglCreateImageKHR"));
    destroy_image_ = reinterpret_cast<decltype(destroy_image_)>(proc("eglDestroyImageKHR"));
    lock_ = reinterpret_cast<decltype(lock_)>(proc("eglLockVulkanQueueANGLE"));
    unlock_ = reinterpret_cast<decltype(unlock_)>(proc("eglUnlockVulkanQueueANGLE"));
    acquire_textures_ = reinterpret_cast<decltype(acquire_textures_)>(eglGetProcAddress("glAcquireTexturesANGLE"));
    release_textures_ = reinterpret_cast<decltype(release_textures_)>(eglGetProcAddress("glReleaseTexturesANGLE"));
    image_target_storage_ = reinterpret_cast<decltype(image_target_storage_)>(eglGetProcAddress("glEGLImageTargetTexStorageEXT"));
    copy_image_ = reinterpret_cast<decltype(copy_image_)>(eglGetProcAddress("glCopyImageSubData"));
    if (!current_display || !query_display || !query_device || !create_image_ || !destroy_image_ || !lock_ ||
        !unlock_ || !acquire_textures_ || !release_textures_ || !image_target_storage_ || !copy_image_) {
        __android_log_print(ANDROID_LOG_WARN, "AXRB.GLES", "ANGLE lacks Vulkan interop; frames use glReadPixels");
        return false;
    }
    const EGLDisplay display = current_display();
    EGLAttrib device = 0, instance = 0, physical = 0, vkDevice = 0, queue = 0, family = 0;
    if (display == EGL_NO_DISPLAY || !query_display(display, kDevice, &device) || !device ||
        !query_device(reinterpret_cast<void*>(device), kVulkanInstance, &instance) ||
        !query_device(reinterpret_cast<void*>(device), kVulkanPhysicalDevice, &physical) ||
        !query_device(reinterpret_cast<void*>(device), kVulkanDevice, &vkDevice) ||
        !query_device(reinterpret_cast<void*>(device), kVulkanQueue, &queue) ||
        !query_device(reinterpret_cast<void*>(device), kVulkanQueueFamily, &family)) {
        __android_log_print(ANDROID_LOG_WARN, "AXRB.GLES", "no ANGLE Vulkan device (display %p); frames use glReadPixels", display);
        return false;
    }
    binding.type = XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR;
    binding.next = nullptr;
    binding.instance = reinterpret_cast<VkInstance>(instance);
    binding.physicalDevice = reinterpret_cast<VkPhysicalDevice>(physical);
    binding.device = reinterpret_cast<VkDevice>(vkDevice);
    binding.queueFamilyIndex = static_cast<uint32_t>(family);
    binding.queueIndex = 0;
    for (uint32_t index = 0; index < 16; ++index) {
        VkQueue candidate = VK_NULL_HANDLE;
        vkGetDeviceQueue(binding.device, binding.queueFamilyIndex, index, &candidate);
        if (candidate == reinterpret_cast<VkQueue>(queue)) { binding.queueIndex = index; break; }
    }
    display_ = display;
    __android_log_print(ANDROID_LOG_INFO, "AXRB.GLES", "OpenGL ES on ANGLE's Vulkan device: frames take the Vulkan path (queue %u.%u)",
                        binding.queueFamilyIndex, binding.queueIndex);
    return true;
}

void GlesOnVulkan::detach() {
    display_ = EGL_NO_DISPLAY;
    wrapped_.clear();
}

void GlesOnVulkan::lock_queue() { if (lock_ && display_ != EGL_NO_DISPLAY) lock_(display_); }
void GlesOnVulkan::unlock_queue() { if (unlock_ && display_ != EGL_NO_DISPLAY) unlock_(display_); }

GlesOnVulkan::Wrapped* GlesOnVulkan::find(const VulkanSwapchain& sc) {
    for (auto& entry : wrapped_) if (entry.first == &sc) return &entry.second;
    return nullptr;
}

bool GlesOnVulkan::wrap(VulkanSwapchain& sc, uint32_t count, GLuint textures[3]) {
    if (!active()) return false;
    Wrapped wrapped;
    wrapped.copy = sc.perLayer;
    const uint32_t layers = sc.perLayer ? sc.layers : 1;
    const uint64_t info = reinterpret_cast<uintptr_t>(&sc.createInfo);
    const EGLint attributes[] = {kVulkanImageCreateInfoHi, static_cast<EGLint>(info >> 32),
                                 kVulkanImageCreateInfoLo, static_cast<EGLint>(info & 0xffffffffu), EGL_NONE};
    GLint previous2D = 0, previousArray = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous2D);
    glGetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &previousArray);
    bool ok = true;
    for (uint32_t i = 0; i < count && ok; ++i) {
        for (uint32_t layer = 0; layer < layers && ok; ++layer) {
            VkImage image = sc.image(i, layer);
            void* egl = create_image_(display_, EGL_NO_CONTEXT, kVulkanImage, reinterpret_cast<EGLClientBuffer>(&image), attributes);
            if (!egl) { ok = false; break; }
            wrapped.images[i][layer] = egl;
            glGenTextures(1, &wrapped.imported[i][layer]);
            glBindTexture(GL_TEXTURE_2D, wrapped.imported[i][layer]);
            image_target_storage_(GL_TEXTURE_2D, egl, nullptr);
            ok = glGetError() == GL_NO_ERROR;
        }
        if (!ok) break;
        if (!wrapped.copy) {
            textures[i] = wrapped.imported[i][0];
            continue;
        }
        // The application renders into a texture array; release() copies it.
        glGenTextures(1, &textures[i]);
        glBindTexture(GL_TEXTURE_2D_ARRAY, textures[i]);
        const GLenum format = sc.format == VK_FORMAT_R8G8B8A8_SRGB ? GL_SRGB8_ALPHA8 :
                              sc.format == VK_FORMAT_R16G16B16A16_SFLOAT ? GL_RGBA16F : GL_RGBA8;
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, format, static_cast<GLsizei>(sc.createInfo.extent.width),
                       static_cast<GLsizei>(sc.createInfo.extent.height), static_cast<GLsizei>(sc.layers));
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        ok = glGetError() == GL_NO_ERROR;
        wrapped.application[i] = textures[i];
    }
    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous2D));
    glBindTexture(GL_TEXTURE_2D_ARRAY, static_cast<GLuint>(previousArray));
    if (!ok) {
        __android_log_print(ANDROID_LOG_ERROR, "AXRB.GLES", "could not use the Vulkan swapchain images as GL textures (EGL 0x%x)", eglGetError());
        wrapped_.emplace_back(&sc, wrapped);
        unwrap(sc, count, textures);
        return false;
    }
    wrapped_.emplace_back(&sc, wrapped);
    __android_log_print(ANDROID_LOG_INFO, "AXRB.GLES", "swapchain %ux%u layers=%u: %s", sc.createInfo.extent.width,
                        sc.createInfo.extent.height, sc.layers, wrapped.copy ? "GL arrays copied to Vulkan images" : "Vulkan images as GL textures");
    return true;
}

void GlesOnVulkan::unwrap(VulkanSwapchain& sc, uint32_t count, GLuint textures[3]) {
    Wrapped* wrapped = find(sc);
    if (!wrapped) return;
    // ANGLE's commands must not use the images after they are destroyed.
    glFinish();
    for (uint32_t i = 0; i < count && i < 3; ++i) {
        for (uint32_t layer = 0; layer < 4; ++layer) {
            if (wrapped->imported[i][layer]) glDeleteTextures(1, &wrapped->imported[i][layer]);
            if (wrapped->images[i][layer]) destroy_image_(display_, wrapped->images[i][layer]);
        }
        if (wrapped->copy && textures[i]) glDeleteTextures(1, &textures[i]);
        textures[i] = 0;
    }
    for (auto it = wrapped_.begin(); it != wrapped_.end(); ++it)
        if (it->first == &sc) { wrapped_.erase(it); break; }
}

void GlesOnVulkan::acquire(VulkanSwapchain& sc, uint32_t index) {
    Wrapped* wrapped = find(sc);
    if (!wrapped || wrapped->copy || index >= 3 || !context_current()) return;
    const GLenum layout = gl_layout(sc.layout(index, 0));
    acquire_textures_(1, &wrapped->imported[index][0], &layout);
}

void GlesOnVulkan::release(VulkanSwapchain& sc, uint32_t index) {
    Wrapped* wrapped = find(sc);
    if (!wrapped || index >= 3 || !context_current()) return;
    if (!wrapped->copy) {
        GLenum layout = GL_NONE;
        release_textures_(1, &wrapped->imported[index][0], &layout);
        sc.layout(index, 0) = vulkan_layout(layout);
        return;
    }
    const uint32_t layers = sc.layers;
    GLenum layouts[4]{};
    for (uint32_t layer = 0; layer < layers; ++layer) layouts[layer] = gl_layout(sc.layout(index, layer));
    acquire_textures_(layers, wrapped->imported[index], layouts);
    const GLuint source = wrapped->application[index];
    for (uint32_t layer = 0; layer < layers; ++layer)
        copy_image_(source, GL_TEXTURE_2D_ARRAY, 0, 0, 0, static_cast<GLint>(layer), wrapped->imported[index][layer],
                    GL_TEXTURE_2D, 0, 0, 0, 0, static_cast<GLsizei>(sc.createInfo.extent.width),
                    static_cast<GLsizei>(sc.createInfo.extent.height), 1);
    release_textures_(layers, wrapped->imported[index], layouts);
    for (uint32_t layer = 0; layer < layers; ++layer) sc.layout(index, layer) = vulkan_layout(layouts[layer]);
}

}  // namespace axrb::runtime
#endif
