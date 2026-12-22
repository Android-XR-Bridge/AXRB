// The OpenXR side of the layers test: a Vulkan session whose frames show the
// Surface swapchains of MainActivity in the kinds of layers a Quest has.
// test_xr.py knows what each case has to look like.
#include <android/log.h>
#include <dlfcn.h>
#include <jni.h>
#include <math.h>
#include <string.h>

#include <string>
#include <vector>

#define XR_USE_PLATFORM_ANDROID 1
#define XR_USE_GRAPHICS_API_VULKAN 1
#include <vulkan/vulkan.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#define RESULT(...) __android_log_print(ANDROID_LOG_INFO, "XrTest", "RESULT " __VA_ARGS__)
#define CHECK(x)                                                                    \
    do {                                                                            \
        const auto r_ = (x);                                                        \
        if (r_ < 0) RESULT("failed=%s = %d (line %d)", #x, static_cast<int>(r_), __LINE__); \
    } while (0)

static PFN_xrGetInstanceProcAddr gipa;
static XrInstance instance;
static XrSession session;
static XrSystemId system_id;
static XrSpace local, head;
static VkDevice device;
static VkQueue queue;
static VkCommandPool pool;
static std::vector<XrSwapchain> surfaces;
static XrSwapchain cube, plain;

template <class T>
static T fn(const char* name) {
    PFN_xrVoidFunction f = nullptr;
    if (XR_FAILED(gipa(instance, name, &f)) || !f) RESULT("failed=no %s", name);
    return reinterpret_cast<T>(f);
}
#define XR(name) (fn<PFN_##name>(#name))

// A swapchain with an array layer of each colour.
static XrSwapchain coloured(uint32_t faces, const std::vector<VkClearColorValue>& colours) {
    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    info.createFlags = XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT;
    info.usageFlags = XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    info.format = VK_FORMAT_R8G8B8A8_SRGB;
    info.sampleCount = info.mipCount = 1;
    info.width = info.height = 32;
    info.faceCount = faces;
    info.arraySize = colours.size() / faces;
    XrSwapchain chain = XR_NULL_HANDLE;
    CHECK(XR(xrCreateSwapchain)(session, &info, &chain));
    uint32_t n = 0, index = 0;
    CHECK(XR(xrEnumerateSwapchainImages)(chain, 0, &n, nullptr));
    std::vector<XrSwapchainImageVulkanKHR> images(n, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR});
    CHECK(XR(xrEnumerateSwapchainImages)(chain, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())));
    CHECK(XR(xrAcquireSwapchainImage)(chain, nullptr, &index));
    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
    CHECK(XR(xrWaitSwapchainImage)(chain, &wait));
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer commands;
    CHECK(vkAllocateCommandBuffers(device, &ai, &commands));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(vkBeginCommandBuffer(commands, &begin));
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = images[index].image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS};
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    for (uint32_t i = 0; i < colours.size(); ++i) {
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, i, 1};
        vkCmdClearColorImage(commands, b.image, b.newLayout, &colours[i], 1, &range);
    }
    b.srcAccessMask = b.dstAccessMask;
    b.dstAccessMask = 0;
    b.oldLayout = b.newLayout;
    b.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    CHECK(vkEndCommandBuffer(commands));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
    CHECK(XR(xrReleaseSwapchainImage)(chain, nullptr));
    return chain;
}

static bool wait_state(XrSessionState wanted) {
    for (int i = 0; i < 100; ++i) {
        XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
        if (XR(xrPollEvent)(instance, &event) != XR_SUCCESS) continue;
        if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED && reinterpret_cast<XrEventDataSessionStateChanged&>(event).state == wanted) return true;
    }
    return false;
}

extern "C" JNIEXPORT jboolean JNICALL Java_axrb_test_layers_MainActivity_start(JNIEnv* env, jclass, jobject activity) {
    gipa = reinterpret_cast<PFN_xrGetInstanceProcAddr>(dlsym(dlopen("libopenxr_loader.so", RTLD_NOW), "xrGetInstanceProcAddr"));
    if (!gipa) return false;
    const char* extensions[] = {"XR_KHR_android_create_instance", "XR_KHR_vulkan_enable2", "XR_KHR_android_surface_swapchain",
                                "XR_KHR_composition_layer_cylinder", "XR_KHR_composition_layer_equirect", "XR_KHR_composition_layer_equirect2",
                                "XR_KHR_composition_layer_cube", "XR_KHR_composition_layer_color_scale_bias", "XR_FB_composition_layer_alpha_blend",
                                "XR_FB_composition_layer_image_layout", "XR_FB_composition_layer_settings", "XR_FB_android_surface_swapchain_create"};
    uint32_t n = 0;
    auto enumerate = XR(xrEnumerateInstanceExtensionProperties);
    CHECK(enumerate(nullptr, 0, &n, nullptr));
    std::vector<XrExtensionProperties> list(n, {XR_TYPE_EXTENSION_PROPERTIES});
    CHECK(enumerate(nullptr, n, &n, list.data()));
    for (const char* e : extensions) {
        int found = 0;
        for (const auto& p : list) found += !strcmp(p.extensionName, e);
        if (found != 1) RESULT("failed=%s is listed %d times", e, found);
    }
    XrInstanceCreateInfoAndroidKHR android{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
    JavaVM* vm = nullptr;
    env->GetJavaVM(&vm);
    android.applicationVM = vm;
    android.applicationActivity = activity;
    XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO, &android};
    strcpy(info.applicationInfo.applicationName, "layers");
    info.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 34);
    info.enabledExtensionCount = sizeof extensions / sizeof extensions[0];
    info.enabledExtensionNames = extensions;
    CHECK(XR(xrCreateInstance)(&info, &instance));
    XrSystemGetInfo get{XR_TYPE_SYSTEM_GET_INFO, nullptr, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
    CHECK(XR(xrGetSystem)(instance, &get, &system_id));
    XrGraphicsRequirementsVulkanKHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
    CHECK(XR(xrGetVulkanGraphicsRequirements2KHR)(instance, system_id, &requirements));

    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &application;
    XrVulkanInstanceCreateInfoKHR xici{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
    xici.systemId = system_id;
    xici.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    xici.vulkanCreateInfo = &ici;
    VkInstance vk = VK_NULL_HANDLE;
    VkResult vr = VK_SUCCESS;
    CHECK(XR(xrCreateVulkanInstanceKHR)(instance, &xici, &vk, &vr));
    CHECK(vr);
    XrVulkanGraphicsDeviceGetInfoKHR gi{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR, nullptr, system_id, vk};
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    CHECK(XR(xrGetVulkanGraphicsDevice2KHR)(instance, &gi, &physical));
    const float priority = 1;
    VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    q.queueCount = 1;
    q.pQueuePriorities = &priority;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &q;
    XrVulkanDeviceCreateInfoKHR xdci{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
    xdci.systemId = system_id;
    xdci.pfnGetInstanceProcAddr = vkGetInstanceProcAddr;
    xdci.vulkanPhysicalDevice = physical;
    xdci.vulkanCreateInfo = &dci;
    CHECK(XR(xrCreateVulkanDeviceKHR)(instance, &xdci, &device, &vr));
    CHECK(vr);
    if (!device) return false;
    vkGetDeviceQueue(device, 0, 0, &queue);
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    CHECK(vkCreateCommandPool(device, &pi, nullptr, &pool));

    XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR, nullptr, vk, physical, device, 0, 0};
    XrSessionCreateInfo si{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, system_id};
    CHECK(XR(xrCreateSession)(instance, &si, &session));
    if (!session || !wait_state(XR_SESSION_STATE_READY)) return false;
    XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
    CHECK(XR(xrBeginSession)(session, &bi));
    XrReferenceSpaceCreateInfo rs{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {0, 0, 0}}};
    CHECK(XR(xrCreateReferenceSpace)(session, &rs, &local));
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    CHECK(XR(xrCreateReferenceSpace)(session, &rs, &head));
    // +x -x +y -y +z -z
    cube = coloured(6, {{{1, 0, 0, 1}}, {{0, 1, 0, 1}}, {{0, 0, 1, 1}}, {{1, 1, 0, 1}}, {{1, 0, 1, 1}}, {{0, 1, 1, 1}}});
    plain = coloured(1, {{{0, 0, 0, 0}}, {{1, 0, 0, 1}}});
    return true;
}

extern "C" JNIEXPORT jobject JNICALL Java_axrb_test_layers_MainActivity_surface(JNIEnv*, jclass, jint width, jint height) {
    XrAndroidSurfaceSwapchainCreateInfoFB flags{XR_TYPE_ANDROID_SURFACE_SWAPCHAIN_CREATE_INFO_FB, nullptr, XR_ANDROID_SURFACE_SWAPCHAIN_USE_TIMESTAMPS_BIT_FB};
    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO, &flags};
    info.usageFlags = XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    info.width = width;
    info.height = height;
    XrSwapchain chain = XR_NULL_HANDLE;
    jobject surface = nullptr;
    CHECK(XR(xrCreateSwapchainAndroidSurfaceKHR)(session, &info, &chain, &surface));
    surfaces.push_back(chain);
    return surface;
}

static XrQuaternionf yaw(float degrees) {
    const float half = degrees * static_cast<float>(M_PI) / 360;
    return {0, sinf(half), 0, cosf(half)};
}

extern "C" JNIEXPORT void JNICALL Java_axrb_test_layers_MainActivity_show(JNIEnv* env, jclass, jstring jname, jint frames) {
    const char* text = env->GetStringUTFChars(jname, nullptr);
    const std::string name = text;
    env->ReleaseStringUTFChars(jname, text);
    __android_log_print(ANDROID_LOG_INFO, "XrTest", "CASE %s", name.c_str());
    const auto wait = XR(xrWaitFrame);
    const auto begin = XR(xrBeginFrame);
    const auto end = XR(xrEndFrame);
    const XrPosef ahead{{0, 0, 0, 1}, {0, 0, -2}}, here{{0, 0, 0, 1}, {0, 0, 0}};
    const XrSwapchainSubImage video{surfaces[0], {{0, 0}, {640, 480}}, 0}, canvas{surfaces[1], {{0, 0}, {64, 32}}, 0};
    const float pi = static_cast<float>(M_PI);

    XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD, nullptr, 0, local, XR_EYE_VISIBILITY_BOTH, video, ahead, {2, 1.5f}};
    XrCompositionLayerQuad second = quad;
    XrCompositionLayerCylinderKHR cylinder{XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR, nullptr, 0, local, XR_EYE_VISIBILITY_BOTH, video, here, 2, pi / 2, 1.5f};
    XrCompositionLayerEquirect2KHR sphere{XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR, nullptr, 0, local, XR_EYE_VISIBILITY_BOTH, video, here, 0, 2 * pi, pi / 2, -pi / 2};
    XrCompositionLayerEquirectKHR old{XR_TYPE_COMPOSITION_LAYER_EQUIRECT_KHR, nullptr, 0, local, XR_EYE_VISIBILITY_BOTH, video, here, 0, {2, 1}, {-0.5f, 0}};
    XrCompositionLayerCubeKHR box{XR_TYPE_COMPOSITION_LAYER_CUBE_KHR, nullptr, 0, local, XR_EYE_VISIBILITY_BOTH, cube, 0, yaw(-45)};
    XrCompositionLayerImageLayoutFB flip{XR_TYPE_COMPOSITION_LAYER_IMAGE_LAYOUT_FB, nullptr, XR_COMPOSITION_LAYER_IMAGE_LAYOUT_VERTICAL_FLIP_BIT_FB};
    XrCompositionLayerColorScaleBiasKHR tint{XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR, nullptr, {1, 1, 1, 1}, {0, 0, 0, 0}};
    XrCompositionLayerAlphaBlendFB blend{XR_TYPE_COMPOSITION_LAYER_ALPHA_BLEND_FB, &tint, XR_BLEND_FACTOR_SRC_ALPHA_FB, XR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA_FB,
                                         XR_BLEND_FACTOR_ONE_FB, XR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA_FB};
    std::vector<const void*> layers;
    if (name == "empty" || name == "video") {
        layers = {&quad};
    } else if (name == "canvas") {  // blending that a quad's flags can say
        quad.subImage = canvas;
        quad.next = &blend;
        layers = {&quad};
    } else if (name == "part") {  // the right half
        quad.subImage.imageRect = {{320, 0}, {320, 480}};
        layers = {&quad};
    } else if (name == "sphere") {
        layers = {&sphere};
    } else if (name == "turned") {
        sphere.pose.orientation = yaw(180);
        layers = {&sphere};
    } else if (name == "half") {  // 180 degrees, over nothing
        sphere.centralHorizontalAngle = pi;
        sphere.pose.orientation = yaw(90);  // to the left: it ends straight ahead
        layers = {&sphere};
    } else if (name == "dome") {  // a small sphere, its middle one metre to the right
        sphere.radius = 2;
        sphere.pose.position = {1, 0, 0};
        layers = {&sphere};
    } else if (name == "old") {
        layers = {&old};
    } else if (name == "cube") {
        layers = {&box};
    } else if (name == "cylinder") {
        layers = {&cylinder};
    } else if (name == "flipped") {
        cylinder.next = &flip;
        layers = {&cylinder};
    } else if (name == "tinted") {
        tint.colorScale = {0.5f, 1, 1, 0.5f};
        blend.srcFactorColor = XR_BLEND_FACTOR_SRC_ALPHA_FB;
        quad.next = &blend;
        layers = {&quad};
    } else if (name == "added") {  // red light on the video, without covering it
        second.subImage = {plain, {{0, 0}, {32, 32}}, 1};
        blend.srcFactorColor = blend.dstFactorColor = XR_BLEND_FACTOR_ONE_FB;
        second.next = &blend;
        layers = {&quad, &second};
    } else if (name == "order") {  // drawn, native, drawn, drawn
        second.size = {0.5f, 0.5f};
        second.next = &flip;
        layers = {&sphere, &quad, &second, &second};
    } else if (name == "eyes") {
        sphere.eyeVisibility = XR_EYE_VISIBILITY_LEFT;
        layers = {&sphere};
    }
    for (int i = 0; i < frames; ++i) {
        XrFrameState state{XR_TYPE_FRAME_STATE};
        CHECK(wait(session, nullptr, &state));
        CHECK(begin(session, nullptr));
        XrFrameEndInfo info{XR_TYPE_FRAME_END_INFO, nullptr, state.predictedDisplayTime, XR_ENVIRONMENT_BLEND_MODE_OPAQUE};
        info.layerCount = layers.size();
        info.layers = reinterpret_cast<const XrCompositionLayerBaseHeader* const*>(layers.data());
        CHECK(end(session, &info));
    }
}

extern "C" JNIEXPORT void JNICALL Java_axrb_test_layers_MainActivity_stop(JNIEnv*, jclass) {
    CHECK(vkDeviceWaitIdle(device));
    CHECK(XR(xrDestroySwapchain)(surfaces[1]));  // the other goes with the session
    CHECK(XR(xrDestroySwapchain)(cube));
    CHECK(XR(xrRequestExitSession)(session));
    if (!wait_state(XR_SESSION_STATE_STOPPING)) RESULT("failed=no stopping state");
    CHECK(XR(xrEndSession)(session));
    CHECK(XR(xrDestroySession)(session));
    CHECK(XR(xrDestroyInstance)(instance));
}
