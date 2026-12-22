// AHardwareBuffers in Vulkan: pictures of a decoded video and pixels the CPU
// wrote, sampled as an app does on a headset. test_container.py knows the colours.
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <android_native_app_glue.h>
#include <media/NdkImageReader.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <string.h>
#include <unistd.h>

#include <string>
#include <vector>

#define VK_USE_PLATFORM_ANDROID_KHR 1
#include <vulkan/vulkan.h>

#define RESULT(...) __android_log_print(ANDROID_LOG_INFO, "ContainerTest", "RESULT " __VA_ARGS__)
#define CHECK(x)                                                                                     \
    do {                                                                                             \
        const auto r_ = (x);                                                                         \
        if (r_ != 0) RESULT("failed=%s = %d (line %d)", #x, static_cast<int>(r_), __LINE__);          \
    } while (0)

static const uint32_t kShader[] =
#include "sample.inc"
    ;

static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static VkCommandPool pool;
static VkBuffer colours;
static float* seen;
static PFN_vkGetAndroidHardwareBufferPropertiesANDROID get_properties;

static uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags flags) {
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        if (bits & 1u << i && (memory.memoryTypes[i].propertyFlags & flags) == flags) return i;
    RESULT("failed=no memory type");
    return 0;
}

static bool start() {
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "buffers", 1, "", 1, VK_API_VERSION_1_1};
    VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app};
    CHECK(vkCreateInstance(&ii, nullptr, &instance));
    uint32_t n = 1;
    vkEnumeratePhysicalDevices(instance, &n, &physical);
    n = 0;
    CHECK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &n, nullptr));
    std::vector<VkExtensionProperties> offered(n);
    CHECK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &n, offered.data()));
    const char* names[] = {VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME};
    for (const char* name : names) {
        bool found = false;
        for (auto& e : offered) found |= !strcmp(e.extensionName, name);
        if (!found) return RESULT("failed=no %s", name), false;
    }
    const float one = 1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, 0, 1, &one};
    VkPhysicalDeviceSamplerYcbcrConversionFeatures ycbcr{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES, nullptr, VK_TRUE};
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &ycbcr, 0, 1, &qi, 0, nullptr, 2, names};
    CHECK(vkCreateDevice(physical, &di, nullptr, &device));
    vkGetDeviceQueue(device, 0, 0, &queue);
    get_properties = reinterpret_cast<PFN_vkGetAndroidHardwareBufferPropertiesANDROID>(vkGetDeviceProcAddr(device, "vkGetAndroidHardwareBufferPropertiesANDROID"));
    if (!get_properties) return RESULT("failed=no properties"), false;
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    CHECK(vkCreateCommandPool(device, &pi, nullptr, &pool));
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, 64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    CHECK(vkCreateBuffer(device, &bi, nullptr, &colours));
    VkMemoryRequirements need;
    vkGetBufferMemoryRequirements(device, colours, &need);
    VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, need.size,
                            memory_type(need.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    VkDeviceMemory memory;
    CHECK(vkAllocateMemory(device, &mi, nullptr, &memory));
    CHECK(vkBindBufferMemory(device, colours, memory, 0));
    CHECK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(&seen)));
    return true;
}

// A buffer as something a shader samples. `external`: by its external format,
// with the conversion the driver suggests, as video has to be.
struct Picture {
    AHardwareBuffer* buffer;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkSamplerYcbcrConversion conversion = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout layout;
    VkPipeline pipeline;
    VkDescriptorPool descriptors;
    VkDescriptorSet set;
    bool drawn = false;

    Picture(AHardwareBuffer* b, bool external) : buffer(b) {
        AHardwareBuffer_Desc desc;
        AHardwareBuffer_describe(b, &desc);
        VkAndroidHardwareBufferFormatPropertiesANDROID format{VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID};
        VkAndroidHardwareBufferPropertiesANDROID properties{VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID, &format};
        CHECK(get_properties(device, b, &properties));
        if (!external && format.format == VK_FORMAT_UNDEFINED) RESULT("failed=no format");
        VkExternalFormatANDROID ef{VK_STRUCTURE_TYPE_EXTERNAL_FORMAT_ANDROID, nullptr, external ? format.externalFormat : 0};
        VkExternalMemoryImageCreateInfo em{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, &ef, VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
        VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &em};
        ii.imageType = VK_IMAGE_TYPE_2D;
        ii.format = external ? VK_FORMAT_UNDEFINED : format.format;
        ii.extent = {desc.width, desc.height, 1};
        ii.mipLevels = ii.arrayLayers = 1;
        ii.samples = VK_SAMPLE_COUNT_1_BIT;
        ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
        CHECK(vkCreateImage(device, &ii, nullptr, &image));
        VkImportAndroidHardwareBufferInfoANDROID import{VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, nullptr, b};
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &import, image, VK_NULL_HANDLE};
        VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &dedicated, properties.allocationSize, memory_type(properties.memoryTypeBits, 0)};
        CHECK(vkAllocateMemory(device, &mi, nullptr, &memory));
        VkBindImageMemoryInfo bind{VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO, nullptr, image, memory, 0};
        CHECK(vkBindImageMemory2(device, 1, &bind));

        VkSamplerYcbcrConversionInfo ci{VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO};
        if (external) {
            VkSamplerYcbcrConversionCreateInfo cc{VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_CREATE_INFO, &ef, VK_FORMAT_UNDEFINED, format.suggestedYcbcrModel,
                                                  format.suggestedYcbcrRange, format.samplerYcbcrConversionComponents, format.suggestedXChromaOffset,
                                                  format.suggestedYChromaOffset, VK_FILTER_NEAREST, VK_FALSE};
            CHECK(vkCreateSamplerYcbcrConversion(device, &cc, nullptr, &conversion));
            ci.conversion = conversion;
        }
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, external ? &ci : nullptr};
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        CHECK(vkCreateSampler(device, &si, nullptr, &sampler));
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, external ? &ci : nullptr, 0, image, VK_IMAGE_VIEW_TYPE_2D, ii.format, {},
                                 {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        CHECK(vkCreateImageView(device, &vi, nullptr, &view));

        const VkDescriptorSetLayoutBinding bindings[] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, &sampler},
                                                         {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 2, bindings};
        CHECK(vkCreateDescriptorSetLayout(device, &li, nullptr, &set_layout));
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &set_layout};
        CHECK(vkCreatePipelineLayout(device, &pl, nullptr, &layout));
        VkShaderModuleCreateInfo sm{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, sizeof kShader, kShader};
        VkShaderModule module;
        CHECK(vkCreateShaderModule(device, &sm, nullptr, &module));
        VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        cp.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main"};
        cp.layout = layout;
        CHECK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cp, nullptr, &pipeline));
        vkDestroyShaderModule(device, module, nullptr);
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
        VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1, 2, sizes};
        CHECK(vkCreateDescriptorPool(device, &dp, nullptr, &descriptors));
        VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, descriptors, 1, &set_layout};
        CHECK(vkAllocateDescriptorSets(device, &da, &set));
        const VkDescriptorImageInfo image_info{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkDescriptorBufferInfo buffer_info{colours, 0, VK_WHOLE_SIZE};
        const VkWriteDescriptorSet writes[] = {
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &image_info},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &buffer_info}};
        vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
    }
    ~Picture() {
        vkDestroyDescriptorPool(device, descriptors, nullptr);
        vkDestroyPipeline(device, pipeline, nullptr);
        vkDestroyPipelineLayout(device, layout, nullptr);
        vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
        vkDestroyImageView(device, view, nullptr);
        vkDestroySampler(device, sampler, nullptr);
        if (conversion) vkDestroySamplerYcbcrConversion(device, conversion, nullptr);
        vkDestroyImage(device, image, nullptr);
        vkFreeMemory(device, memory, nullptr);
    }

    std::string colours_seen() {
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VkCommandBuffer commands;
        CHECK(vkAllocateCommandBuffers(device, &ai, &commands));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        CHECK(vkBeginCommandBuffer(commands, &begin));
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_SHADER_READ_BIT, drawn ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_QUEUE_FAMILY_FOREIGN_EXT, 0, image, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
        vkCmdDispatch(commands, 1, 1, 1);
        b.srcAccessMask = b.dstAccessMask;
        b.dstAccessMask = 0;
        b.oldLayout = b.newLayout;
        b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        std::swap(b.srcQueueFamilyIndex, b.dstQueueFamilyIndex);
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        CHECK(vkEndCommandBuffer(commands));
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &commands;
        CHECK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
        CHECK(vkQueueWaitIdle(queue));
        vkFreeCommandBuffers(device, pool, 1, &commands);
        drawn = true;
        std::string out;
        for (int i = 0; i < 4; ++i) {
            char text[40];
            snprintf(text, sizeof text, "%s%d,%d,%d", i ? " " : "", static_cast<int>(seen[i * 4] * 255 + 0.5f), static_cast<int>(seen[i * 4 + 1] * 255 + 0.5f), static_cast<int>(seen[i * 4 + 2] * 255 + 0.5f));
            out += text;
        }
        return out;
    }
};

// Four quarters of colours, turned by `turn`.
static void paint(AHardwareBuffer* buffer, int turn) {
    static const uint32_t kColours[] = {0xff0000ff, 0xff00ff00, 0xffff0000, 0xff00ffff};
    AHardwareBuffer_Desc desc;
    AHardwareBuffer_describe(buffer, &desc);
    void* pixels = nullptr;
    CHECK(AHardwareBuffer_lock(buffer, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, nullptr, &pixels));
    for (uint32_t y = 0; y < desc.height; ++y)
        for (uint32_t x = 0; x < desc.width; ++x)
            static_cast<uint32_t*>(pixels)[desc.stride * y + x] = kColours[((y >= desc.height / 2) * 2 + (x >= desc.width / 2) + turn) & 3];
    CHECK(AHardwareBuffer_unlock(buffer, nullptr));
}

static void video(AAssetManager* assets, int32_t format, const char* name) {
    AAsset* asset = AAssetManager_open(assets, "clip.mp4", AASSET_MODE_UNKNOWN);
    off_t from = 0, length = 0;
    const int fd = AAsset_openFileDescriptor(asset, &from, &length);
    AMediaExtractor* extractor = AMediaExtractor_new();
    CHECK(AMediaExtractor_setDataSourceFd(extractor, fd, from, length));
    AMediaCodec* codec = nullptr;
    AImageReader* reader = nullptr;
    for (size_t i = 0; !codec && i < AMediaExtractor_getTrackCount(extractor); ++i) {
        AMediaFormat* track = AMediaExtractor_getTrackFormat(extractor, i);
        const char* mime = nullptr;
        AMediaFormat_getString(track, AMEDIAFORMAT_KEY_MIME, &mime);
        if (strncmp(mime, "video/", 6)) continue;
        int32_t width = 0, height = 0;
        AMediaFormat_getInt32(track, AMEDIAFORMAT_KEY_WIDTH, &width);
        AMediaFormat_getInt32(track, AMEDIAFORMAT_KEY_HEIGHT, &height);
        CHECK(AMediaExtractor_selectTrack(extractor, i));
        CHECK(AImageReader_newWithUsage(width, height, format, AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE, 3, &reader));
        ANativeWindow* window = nullptr;
        CHECK(AImageReader_getWindow(reader, &window));
        codec = AMediaCodec_createDecoderByType(mime);
        CHECK(AMediaCodec_configure(codec, track, window, nullptr, 0));
        CHECK(AMediaCodec_start(codec));
    }
    std::string last;
    int pictures = 0;
    std::vector<std::pair<AHardwareBuffer*, Picture*>> known;  // an image is made once per buffer, as players do
    AImage* previous = nullptr;
    for (bool ended = false; !ended && pictures < 60;) {
        const ssize_t in = AMediaCodec_dequeueInputBuffer(codec, 5000);
        if (in >= 0) {
            size_t size = 0;
            uint8_t* data = AMediaCodec_getInputBuffer(codec, in, &size);
            const ssize_t n = AMediaExtractor_readSampleData(extractor, data, size);
            AMediaCodec_queueInputBuffer(codec, in, 0, n < 0 ? 0 : n, AMediaExtractor_getSampleTime(extractor), n < 0 ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0);
            AMediaExtractor_advance(extractor);
        }
        AMediaCodecBufferInfo info;
        const ssize_t out = AMediaCodec_dequeueOutputBuffer(codec, &info, 5000);
        if (out < 0) continue;
        ended = info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM;
        AMediaCodec_releaseOutputBuffer(codec, out, info.size > 0);
        AImage* image = nullptr;
        for (int i = 0; info.size > 0 && i < 200 && AImageReader_acquireNextImage(reader, &image) != AMEDIA_OK; ++i) usleep(1000);
        if (!image) continue;
        AHardwareBuffer* buffer = nullptr;
        CHECK(AImage_getHardwareBuffer(image, &buffer));
        Picture* picture = nullptr;
        for (auto& k : known)
            if (k.first == buffer) picture = k.second;
        if (!picture) known.emplace_back(buffer, picture = new Picture(buffer, true));
        last = picture->colours_seen();
        if (previous) AImage_delete(previous);
        previous = image;
        ++pictures;
    }
    if (previous) AImage_delete(previous);
    for (auto& k : known) delete k.second;
    AMediaCodec_delete(codec);
    AImageReader_delete(reader);
    AMediaExtractor_delete(extractor);
    AAsset_close(asset);
    close(fd);
    RESULT("%s=%s", name, last.c_str());
    RESULT("%s_images=%d of %d", name, static_cast<int>(known.size()), pictures);
}

void android_main(android_app* app) {
    if (start()) {
        const AHardwareBuffer_Desc desc{100, 60, 1, AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE};
        AHardwareBuffer* buffer = nullptr;
        CHECK(AHardwareBuffer_allocate(&desc, &buffer));
        paint(buffer, 0);
        {
            Picture picture(buffer, false), external(buffer, true);
            RESULT("written=%s", picture.colours_seen().c_str());
            paint(buffer, 1);
            RESULT("again=%s", picture.colours_seen().c_str());
            RESULT("external=%s", external.colours_seen().c_str());
        }
        AHardwareBuffer_release(buffer);
        video(app->activity->assetManager, AIMAGE_FORMAT_PRIVATE, "private");
        video(app->activity->assetManager, AIMAGE_FORMAT_YUV_420_888, "yuv");
        RESULT("done=true");
    }
    ANativeActivity_finish(app->activity);
    while (!app->destroyRequested) {
        int events;
        android_poll_source* source = nullptr;
        if (ALooper_pollOnce(-1, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0 && source) source->process(app, source);
    }
}
