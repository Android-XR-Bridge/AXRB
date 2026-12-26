#pragma once

#define VK_NO_PROTOTYPES 1
#include <vulkan/vulkan.h>

#include <cstdint>
#include <utility>
#include <vector>

namespace axrb::vkpipe {

// Graphics pipelines compiled in the background. A game that creates its
// pipelines ahead (Unreal: thousands, on its render thread) would stand still
// while a driver without them in its cache compiles one after the other.
//
//   - The driver is asked first, with a flag that lets it say no. A pipeline
//     it has goes to the app as it is, and nothing below applies to it.
//   - For another one the app gets a stand-in handle at once. Its description
//     is copied and compiled on a thread of ours.
//   - Binding it waits for the real one, or compiles it on the spot if nobody
//     has begun. So what is drawn never differs.
//
// Whatever is not known here in every detail is compiled in the app's own
// call. What may see a stand-in, and what may not, is listed at overrides().

using Override = uint64_t (*)(const uint64_t* args);
using Lookup = PFN_vkVoidFunction (*)(VkInstance instance, const char* name);

// lookup resolves host commands (instance-level, through the system loader).
// threads: how many compile, 0 for as many as suit the processors.
void init(Lookup lookup, int threads = 0);

// Overrides for the commands that make, take or outlive pipelines.
std::vector<std::pair<const char*, Override>> overrides();

// vkCreateDevice: turns on the feature the question to the driver needs
// (pipelineCreationCacheControl), for the duration of the call where the app's
// own structures are concerned. A device without it compiles as before.
struct DeviceFeatures {
    VkPhysicalDevicePipelineCreationCacheControlFeatures own{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES};
    VkBool32* app = nullptr;  // the field in the app's structure, if that has one
    VkBool32 app_value = VK_FALSE;
    const void* chain = nullptr;  // info.pNext and the number of extensions as they were
    size_t extensions = 0;
    bool active = false;
};
void prepare_device(VkInstance instance, VkPhysicalDevice physical, VkDeviceCreateInfo& info, std::vector<const char*>& extensions,
                    DeviceFeatures& state);
// Takes it back. True if there was something: the device can be tried without.
bool withdraw(VkDeviceCreateInfo& info, std::vector<const char*>& extensions, DeviceFeatures& state);
void finish_device(DeviceFeatures& state, VkResult result, VkDevice device);
// Before the device is destroyed: drops what nobody has begun to compile and
// waits for what is being compiled.
void remove_device(VkDevice device);

// For tests: nothing is waiting or being compiled.
bool idle();
bool is_stand_in(VkPipeline pipeline);

}  // namespace axrb::vkpipe
