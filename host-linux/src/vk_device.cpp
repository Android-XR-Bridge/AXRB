#include "vk_device.h"

#include <algorithm>
#include <cstring>
#include <sstream>

namespace axrb::linux_host {

namespace {

template <typename T>
bool load_xr(XrInstance instance, PFN_xrGetInstanceProcAddr getProcAddr, const char* name, T* out)
{
    PFN_xrVoidFunction function = nullptr;
    const XrResult result = getProcAddr(instance, name, &function);
    if (result != XR_SUCCESS || !function) {
        std::fprintf(stderr, "AXRB Vulkan: runtime does not provide %s: %s (%d)\n", name, xr_result_name(result), result);
        return false;
    }
    *out = reinterpret_cast<T>(function);
    return true;
}

std::vector<std::string> split_extensions(const std::string& text)
{
    std::vector<std::string> out;
    std::istringstream stream(text);
    std::string item;
    while (stream >> item) out.push_back(item);
    return out;
}

// Vulkan 1.1 when the runtime accepts it (core external-memory support),
// otherwise the closest version within its range.
uint32_t choose_api_version(XrVersion minimum, XrVersion maximum)
{
    XrVersion desired = XR_MAKE_VERSION(1, 1, 0);
    if (desired < minimum) desired = minimum;
    if (maximum && desired > maximum) desired = maximum;
    uint32_t loaderVersion = VK_API_VERSION_1_0;
    auto enumerateVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
    if (enumerateVersion) enumerateVersion(&loaderVersion);
    uint32_t version = VK_MAKE_API_VERSION(0, XR_VERSION_MAJOR(desired), XR_VERSION_MINOR(desired), 0);
    return std::min(version, VK_MAKE_API_VERSION(0, VK_API_VERSION_MAJOR(loaderVersion), VK_API_VERSION_MINOR(loaderVersion), 0));
}

uint32_t find_graphics_queue_family(VkPhysicalDevice physical)
{
    uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
    for (uint32_t i = 0; i < count; ++i)
        if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) return i;
    return UINT32_MAX;
}

} // namespace

bool VulkanContext::create(XrInstance xrInstance, XrSystemId system, PFN_xrGetInstanceProcAddr getProcAddr, Binding binding)
{
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "AXRB host bridge";
    app.applicationVersion = 1;
    app.pEngineName = "AXRB";
    app.engineVersion = 1;

    VkInstanceCreateInfo instanceInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instanceInfo.pApplicationInfo = &app;
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queueInfo.queueCount = 1;
    queueInfo.pQueuePriorities = &priority;
    VkDeviceCreateInfo deviceInfo{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    deviceInfo.queueCreateInfoCount = 1;
    deviceInfo.pQueueCreateInfos = &queueInfo;

    if (binding == Binding::Enable2) {
        PFN_xrGetVulkanGraphicsRequirements2KHR getRequirements = nullptr;
        PFN_xrCreateVulkanInstanceKHR createInstance = nullptr;
        PFN_xrGetVulkanGraphicsDevice2KHR getDevice = nullptr;
        PFN_xrCreateVulkanDeviceKHR createDevice = nullptr;
        if (!load_xr(xrInstance, getProcAddr, "xrGetVulkanGraphicsRequirements2KHR", &getRequirements) ||
            !load_xr(xrInstance, getProcAddr, "xrCreateVulkanInstanceKHR", &createInstance) ||
            !load_xr(xrInstance, getProcAddr, "xrGetVulkanGraphicsDevice2KHR", &getDevice) ||
            !load_xr(xrInstance, getProcAddr, "xrCreateVulkanDeviceKHR", &createDevice)) return false;
        XrGraphicsRequirementsVulkan2KHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
        XrResult result = getRequirements(xrInstance, system, &requirements);
        if (result != XR_SUCCESS) {
            std::fprintf(stderr, "AXRB Vulkan: xrGetVulkanGraphicsRequirements2KHR failed: %s (%d)\n", xr_result_name(result), result);
            return false;
        }
        app.apiVersion = choose_api_version(requirements.minApiVersionSupported, requirements.maxApiVersionSupported);

        XrVulkanInstanceCreateInfoKHR xrInstanceInfo{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
        xrInstanceInfo.systemId = system;
        xrInstanceInfo.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
        xrInstanceInfo.vulkanCreateInfo = &instanceInfo;
        VkResult vkResult = VK_SUCCESS;
        result = createInstance(xrInstance, &xrInstanceInfo, &instance, &vkResult);
        if (result != XR_SUCCESS || vkResult != VK_SUCCESS) {
            std::fprintf(stderr, "AXRB Vulkan: xrCreateVulkanInstanceKHR failed: %s (%d), VkResult %d\n",
                xr_result_name(result), result, vkResult);
            return false;
        }
        XrVulkanGraphicsDeviceGetInfoKHR deviceGetInfo{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
        deviceGetInfo.systemId = system;
        deviceGetInfo.vulkanInstance = instance;
        result = getDevice(xrInstance, &deviceGetInfo, &physical);
        if (result != XR_SUCCESS || physical == VK_NULL_HANDLE) {
            std::fprintf(stderr, "AXRB Vulkan: xrGetVulkanGraphicsDevice2KHR failed: %s (%d)\n", xr_result_name(result), result);
            return false;
        }
        queueFamily = find_graphics_queue_family(physical);
        if (queueFamily == UINT32_MAX) {
            std::fprintf(stderr, "AXRB Vulkan: the runtime's device has no graphics queue\n");
            return false;
        }
        queueInfo.queueFamilyIndex = queueFamily;
        XrVulkanDeviceCreateInfoKHR xrDeviceInfo{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
        xrDeviceInfo.systemId = system;
        xrDeviceInfo.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
        xrDeviceInfo.vulkanPhysicalDevice = physical;
        xrDeviceInfo.vulkanCreateInfo = &deviceInfo;
        result = createDevice(xrInstance, &xrDeviceInfo, &device, &vkResult);
        if (result != XR_SUCCESS || vkResult != VK_SUCCESS) {
            std::fprintf(stderr, "AXRB Vulkan: xrCreateVulkanDeviceKHR failed: %s (%d), VkResult %d\n",
                xr_result_name(result), result, vkResult);
            return false;
        }
    } else if (binding == Binding::Enable1) {
        PFN_xrGetVulkanGraphicsRequirementsKHR getRequirements = nullptr;
        PFN_xrGetVulkanInstanceExtensionsKHR getInstanceExtensions = nullptr;
        PFN_xrGetVulkanGraphicsDeviceKHR getDevice = nullptr;
        PFN_xrGetVulkanDeviceExtensionsKHR getDeviceExtensions = nullptr;
        if (!load_xr(xrInstance, getProcAddr, "xrGetVulkanGraphicsRequirementsKHR", &getRequirements) ||
            !load_xr(xrInstance, getProcAddr, "xrGetVulkanInstanceExtensionsKHR", &getInstanceExtensions) ||
            !load_xr(xrInstance, getProcAddr, "xrGetVulkanGraphicsDeviceKHR", &getDevice) ||
            !load_xr(xrInstance, getProcAddr, "xrGetVulkanDeviceExtensionsKHR", &getDeviceExtensions)) return false;
        XrGraphicsRequirementsVulkanKHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
        XrResult result = getRequirements(xrInstance, system, &requirements);
        if (result != XR_SUCCESS) {
            std::fprintf(stderr, "AXRB Vulkan: xrGetVulkanGraphicsRequirementsKHR failed: %s (%d)\n", xr_result_name(result), result);
            return false;
        }
        app.apiVersion = choose_api_version(requirements.minApiVersionSupported, requirements.maxApiVersionSupported);
        auto read_string = [&](auto function, auto&&... args) {
            uint32_t size = 0;
            if (function(args..., 0, &size, nullptr) != XR_SUCCESS || size == 0) return std::string();
            std::string text(size, '\0');
            if (function(args..., size, &size, text.data()) != XR_SUCCESS) return std::string();
            text.resize(std::strlen(text.c_str()));
            return text;
        };
        const auto instanceExtensions = split_extensions(read_string(getInstanceExtensions, xrInstance, system));
        std::vector<const char*> instanceNames;
        for (const auto& name : instanceExtensions) instanceNames.push_back(name.c_str());
        instanceInfo.enabledExtensionCount = static_cast<uint32_t>(instanceNames.size());
        instanceInfo.ppEnabledExtensionNames = instanceNames.data();
        VkResult vkResult = vkCreateInstance(&instanceInfo, nullptr, &instance);
        if (vkResult != VK_SUCCESS) {
            std::fprintf(stderr, "AXRB Vulkan: vkCreateInstance failed: %d\n", vkResult);
            return false;
        }
        result = getDevice(xrInstance, system, instance, &physical);
        if (result != XR_SUCCESS || physical == VK_NULL_HANDLE) {
            std::fprintf(stderr, "AXRB Vulkan: xrGetVulkanGraphicsDeviceKHR failed: %s (%d)\n", xr_result_name(result), result);
            return false;
        }
        queueFamily = find_graphics_queue_family(physical);
        if (queueFamily == UINT32_MAX) {
            std::fprintf(stderr, "AXRB Vulkan: the runtime's device has no graphics queue\n");
            return false;
        }
        queueInfo.queueFamilyIndex = queueFamily;
        const auto deviceExtensions = split_extensions(read_string(getDeviceExtensions, xrInstance, system));
        // Runtimes list everything they could use; request only what this
        // device has (e.g. lavapipe lacks the external fence/semaphore fds).
        uint32_t availableCount = 0;
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &availableCount, nullptr);
        std::vector<VkExtensionProperties> availableExtensions(availableCount);
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &availableCount, availableExtensions.data());
        std::vector<const char*> deviceNames;
        for (const auto& name : deviceExtensions) {
            const bool present = std::any_of(availableExtensions.begin(), availableExtensions.end(),
                [&](const VkExtensionProperties& p) { return name == p.extensionName; });
            if (present) deviceNames.push_back(name.c_str());
            else std::fprintf(stderr, "AXRB Vulkan: device lacks %s requested by the runtime; continuing without it\n", name.c_str());
        }
        deviceInfo.enabledExtensionCount = static_cast<uint32_t>(deviceNames.size());
        deviceInfo.ppEnabledExtensionNames = deviceNames.data();
        vkResult = vkCreateDevice(physical, &deviceInfo, nullptr, &device);
        if (vkResult != VK_SUCCESS) {
            std::fprintf(stderr, "AXRB Vulkan: vkCreateDevice failed: %d\n", vkResult);
            return false;
        }
    } else {
        return false;
    }

    vkGetDeviceQueue(device, queueFamily, 0, &queue);
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    deviceName = properties.deviceName;
    std::fprintf(stderr, "AXRB Vulkan: device \"%s\" (Vulkan %u.%u) via %s, queue family %u\n", properties.deviceName,
        VK_API_VERSION_MAJOR(app.apiVersion), VK_API_VERSION_MINOR(app.apiVersion),
        binding == Binding::Enable2 ? XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME : XR_KHR_VULKAN_ENABLE_EXTENSION_NAME,
        queueFamily);
    return create_command_objects();
}

bool VulkanContext::create_command_objects()
{
    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = queueFamily;
    if (vkCreateCommandPool(device, &poolInfo, nullptr, &pool_) != VK_SUCCESS) return false;
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = pool_;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(device, &allocate, &cmd_) != VK_SUCCESS) return false;
    VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    return vkCreateFence(device, &fenceInfo, nullptr, &fence_) == VK_SUCCESS;
}

void VulkanContext::destroy()
{
    if (device) {
        vkDeviceWaitIdle(device);
        if (fence_) vkDestroyFence(device, fence_, nullptr);
        if (pool_) vkDestroyCommandPool(device, pool_, nullptr);
        vkDestroyDevice(device, nullptr);
    }
    if (instance) vkDestroyInstance(instance, nullptr);
    fence_ = VK_NULL_HANDLE;
    pool_ = VK_NULL_HANDLE;
    cmd_ = VK_NULL_HANDLE;
    device = VK_NULL_HANDLE;
    instance = VK_NULL_HANDLE;
}

bool VulkanContext::wait_idle_upload()
{
    return wait_upload();
}

bool VulkanContext::wait_upload()
{
    if (!fencePending_) return true;
    const VkResult result = vkWaitForFences(device, 1, &fence_, VK_TRUE, 2'000'000'000ull);
    if (result != VK_SUCCESS) {
        std::fprintf(stderr, "AXRB Vulkan: upload fence wait failed: %d\n", result);
        return false;
    }
    vkResetFences(device, 1, &fence_);
    fencePending_ = false;
    return true;
}

VkCommandBuffer VulkanContext::begin_upload()
{
    if (!wait_upload()) return VK_NULL_HANDLE;
    vkResetCommandBuffer(cmd_, 0);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(cmd_, &begin) != VK_SUCCESS) return VK_NULL_HANDLE;
    recording_ = true;
    return cmd_;
}

bool VulkanContext::submit_upload()
{
    if (!recording_) return false;
    recording_ = false;
    if (vkEndCommandBuffer(cmd_) != VK_SUCCESS) return false;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd_;
    const VkResult result = vkQueueSubmit(queue, 1, &submit, fence_);
    if (result != VK_SUCCESS) {
        std::fprintf(stderr, "AXRB Vulkan: vkQueueSubmit failed: %d\n", result);
        return false;
    }
    fencePending_ = true;
    return true;
}

uint32_t VulkanContext::memory_type(uint32_t typeBits, VkMemoryPropertyFlags properties) const
{
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        if ((typeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & properties) == properties) return i;
    return UINT32_MAX;
}

XrGraphicsBindingVulkanKHR VulkanContext::graphics_binding() const
{
    XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
    binding.instance = instance;
    binding.physicalDevice = physical;
    binding.device = device;
    binding.queueFamilyIndex = queueFamily;
    binding.queueIndex = 0;
    return binding;
}

bool StagingBuffer::ensure(const VulkanContext& context, VkDeviceSize bytes, VkBufferUsageFlags usage)
{
    if (mapped && size >= bytes) return true;
    destroy(context);
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = bytes;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(context.device, &info, nullptr, &buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(context.device, buffer, &requirements);
    const uint32_t type = context.memory_type(requirements.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (type == UINT32_MAX) { destroy(context); return false; }
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = type;
    if (vkAllocateMemory(context.device, &allocate, nullptr, &memory) != VK_SUCCESS ||
        vkBindBufferMemory(context.device, buffer, memory, 0) != VK_SUCCESS ||
        vkMapMemory(context.device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
        destroy(context);
        return false;
    }
    size = bytes;
    return true;
}

void StagingBuffer::destroy(const VulkanContext& context)
{
    if (!context.device) return;
    if (mapped) vkUnmapMemory(context.device, memory);
    if (buffer) vkDestroyBuffer(context.device, buffer, nullptr);
    if (memory) vkFreeMemory(context.device, memory, nullptr);
    mapped = nullptr;
    buffer = VK_NULL_HANDLE;
    memory = VK_NULL_HANDLE;
    size = 0;
}

} // namespace axrb::linux_host
