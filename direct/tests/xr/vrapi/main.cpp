// A headset app of the time before OpenXR: it links libvrapi.so and shows each
// kind of VrApi layer, drawn with OpenGL ES or, built as APP_VRAPIVK, with Vulkan.
// Written against Meta's public VrApi reference. test_xr.py knows the colours.
//
// Every image is made of four colours by its rows in memory: red and green in
// the first half, blue and yellow in the second.
#include <android/log.h>
#include <android/native_window_jni.h>
#include <android_native_app_glue.h>
#include <jni.h>
#include <math.h>
#include <string.h>
#include <time.h>

#include <string>
#include <vector>

#include "vrapi_types.h"

using namespace axrb::hle::vrapi;

#define RESULT(...) __android_log_print(ANDROID_LOG_INFO, "XrTest", "RESULT " __VA_ARGS__)
#define CHECK(x)                                                         \
    do {                                                                 \
        if (!(x)) RESULT("failed=%s (line %d)", #x, __LINE__);           \
    } while (0)

struct Mobile;
struct TextureChain;
extern "C" {
const char* vrapi_GetVersionString();
double vrapi_GetTimeInSeconds();
int32_t vrapi_Initialize(const InitParms*);
void vrapi_Shutdown();
int vrapi_GetSystemPropertyInt(const Java*, int);
float vrapi_GetSystemPropertyFloat(const Java*, int);
int vrapi_GetSystemPropertyFloatArray(const Java*, int, float*, int);
int vrapi_GetSystemStatusInt(const Java*, int);
Mobile* vrapi_EnterVrMode(const ModeParms*);
void vrapi_LeaveVrMode(Mobile*);
double vrapi_GetPredictedDisplayTime(Mobile*, long long);
Tracking2 vrapi_GetPredictedTracking2(Mobile*, double);
Tracking vrapi_GetPredictedTracking(Mobile*, double);
int32_t vrapi_SetTrackingSpace(Mobile*, int);
Pose vrapi_LocateTrackingSpace(Mobile*, int);
Pose vrapi_GetTrackingTransform(Mobile*, int);
void vrapi_SetTrackingTransform(Mobile*, Pose);
int32_t vrapi_TestPointIsInBoundary(Mobile*, Vector3, bool*, BoundaryTrigger*);
int32_t vrapi_GetBoundaryGeometry(Mobile*, uint32_t, uint32_t*, Vector3*);
TextureChain* vrapi_CreateTextureSwapChain(int type, int format, int width, int height, int levels, bool buffered);
TextureChain* vrapi_CreateTextureSwapChain3(int type, int64_t format, int width, int height, int levels, int count);
TextureChain* vrapi_CreateAndroidSurfaceSwapChain(int width, int height);
void vrapi_DestroyTextureSwapChain(TextureChain*);
int vrapi_GetTextureSwapChainLength(TextureChain*);
unsigned vrapi_GetTextureSwapChainHandle(TextureChain*, int);
jobject vrapi_GetTextureSwapChainAndroidSurface(TextureChain*);
void vrapi_SubmitFrame(Mobile*, const FrameParms*);
int32_t vrapi_SubmitFrame2(Mobile*, const SubmitFrameDescription*);
int32_t vrapi_EnumerateInputDevices(Mobile*, uint32_t, CapabilityHeader*);
int32_t vrapi_GetInputDeviceCapabilities(Mobile*, CapabilityHeader*);
int32_t vrapi_GetCurrentInputState(Mobile*, uint32_t, StateHeader*);
int32_t vrapi_GetInputTrackingState(Mobile*, uint32_t, double, Tracking*);
int32_t vrapi_SetHapticVibrationSimple(Mobile*, uint32_t, float);
int32_t vrapi_GetHandPose(Mobile*, uint32_t, double, HandPose*);
int32_t vrapi_GetInstanceExtensionsVulkan(char*, uint32_t*);
int32_t vrapi_GetDeviceExtensionsVulkan(char*, uint32_t*);
int32_t vrapi_CreateSystemVulkan(SystemVulkan*);
void vrapi_DestroySystemVulkan();
}

// --- graphics ---------------------------------------------------------------------

constexpr int kSize = 64;
static uint32_t pixel(int x, int y, int layer) {
    const uint32_t colours[] = {0xff0000ff, 0xff00ff00, 0xffff0000, 0xff00ffff};  // A, B, G, R
    const int which = (x >= kSize / 2) + 2 * (y >= kSize / 2);
    return colours[layer ? 3 - which : which];  // the second layer's are the other way round
}

#ifdef APP_VRAPIVK
#include <vulkan/vulkan.h>
static VkInstance vk;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static VkCommandPool pool;
constexpr int64_t kColour = VK_FORMAT_R8G8B8A8_UNORM;
extern "C" VkImage vrapi_GetTextureSwapChainBufferVulkan(TextureChain*, int);

static std::vector<const char*> split(char* text) {
    std::vector<const char*> out;
    for (char* save = nullptr, *at = strtok_r(text, " ", &save); at; at = strtok_r(nullptr, " ", &save)) out.push_back(at);
    return out;
}
static bool start_graphics() {
    static char instance_names[4096], device_names[4096];
    uint32_t size = sizeof instance_names;
    CHECK(vrapi_GetInstanceExtensionsVulkan(instance_names, &size) == 0);
    size = sizeof device_names;
    CHECK(vrapi_GetDeviceExtensionsVulkan(device_names, &size) == 0);
    const auto for_instance = split(instance_names), for_device = split(device_names);
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &application;
    ici.enabledExtensionCount = for_instance.size();
    ici.ppEnabledExtensionNames = for_instance.data();
    CHECK(vkCreateInstance(&ici, nullptr, &vk) == VK_SUCCESS);
    uint32_t n = 1;
    CHECK(vkEnumeratePhysicalDevices(vk, &n, &physical) >= 0);
    const float priority = 1;
    VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    q.queueCount = 1;
    q.pQueuePriorities = &priority;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &q;
    dci.enabledExtensionCount = for_device.size();
    dci.ppEnabledExtensionNames = for_device.data();
    CHECK(vkCreateDevice(physical, &dci, nullptr, &device) == VK_SUCCESS);
    if (!device) return false;
    vkGetDeviceQueue(device, 0, 0, &queue);
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    CHECK(vkCreateCommandPool(device, &pi, nullptr, &pool) == VK_SUCCESS);
    SystemVulkan system{reinterpret_cast<uint64_t>(vk), reinterpret_cast<uint64_t>(physical), reinterpret_cast<uint64_t>(device)};
    CHECK(vrapi_CreateSystemVulkan(&system) == 0);
    return true;
}
static void stop_graphics() {
    vrapi_DestroySystemVulkan();
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(vk, nullptr);
}
static void paint(TextureChain* chain, int index, int layers) {
    const VkImage image = vrapi_GetTextureSwapChainBufferVulkan(chain, index);
    CHECK(image);
    const VkDeviceSize bytes = kSize * kSize * 4 * layers;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = bytes;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VkBuffer buffer;
    CHECK(vkCreateBuffer(device, &bi, nullptr, &buffer) == VK_SUCCESS);
    VkMemoryRequirements need;
    vkGetBufferMemoryRequirements(device, buffer, &need);
    VkPhysicalDeviceMemoryProperties types;
    vkGetPhysicalDeviceMemoryProperties(physical, &types);
    VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, need.size, 0};
    constexpr VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    while (!(need.memoryTypeBits & 1u << mi.memoryTypeIndex) || (types.memoryTypes[mi.memoryTypeIndex].propertyFlags & visible) != visible) ++mi.memoryTypeIndex;
    VkDeviceMemory memory;
    CHECK(vkAllocateMemory(device, &mi, nullptr, &memory) == VK_SUCCESS);
    vkBindBufferMemory(device, buffer, memory, 0);
    uint32_t* to = nullptr;
    vkMapMemory(device, memory, 0, bytes, 0, reinterpret_cast<void**>(&to));
    for (int l = 0; l < layers; ++l)
        for (int y = 0; y < kSize; ++y)
            for (int x = 0; x < kSize; ++x) *to++ = pixel(x, y, l);
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer commands;
    CHECK(vkAllocateCommandBuffers(device, &ai, &commands) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(commands, &begin);
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, static_cast<uint32_t>(layers)};
    copy.imageExtent = {kSize, kSize, 1};
    vkCmdCopyBufferToImage(commands, buffer, image, b.newLayout, 1, &copy);
    b.srcAccessMask = b.dstAccessMask;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    b.oldLayout = b.newLayout;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    vkEndCommandBuffer(commands);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS);
    vkQueueWaitIdle(queue);
    vkDestroyBuffer(device, buffer, nullptr);
    vkFreeMemory(device, memory, nullptr);
}
static void paint_cube(TextureChain*) {}
static Mobile* enter(const Java& java, ANativeWindow* window) {
    ModeParmsVulkan mode{{kModeParmsVulkan, 0x10000, java, 0, reinterpret_cast<uint64_t>(window), 0}, reinterpret_cast<uint64_t>(queue)};
    return vrapi_EnterVrMode(&mode.mode);
}
constexpr int kApi = kApiVulkan;
#else
#include <EGL/egl.h>
#include <GLES3/gl3.h>
static EGLDisplay display;
static EGLContext context;
constexpr int64_t kColour = GL_SRGB8_ALPHA8;
static bool start_graphics() {
    display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint major = 0, minor = 0, count = 0;
    CHECK(eglInitialize(display, &major, &minor));
    const EGLint wanted[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig config = nullptr;
    eglChooseConfig(display, wanted, &config, 1, &count);
    const EGLint attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE}, tiny[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    context = eglCreateContext(display, config, EGL_NO_CONTEXT, attributes);
    const EGLSurface surface = eglCreatePbufferSurface(display, config, tiny);
    CHECK(eglMakeCurrent(display, surface, surface, context));
    return true;
}
static void stop_graphics() {
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(display, context);
    eglTerminate(display);
}
static void paint(TextureChain* chain, int index, int layers) {
    const GLuint name = vrapi_GetTextureSwapChainHandle(chain, index);
    CHECK(name);
    std::vector<uint32_t> pixels(kSize * kSize);
    for (int l = 0; l < layers; ++l) {
        for (int i = 0; i < kSize * kSize; ++i) pixels[i] = pixel(i % kSize, i / kSize, l);
        if (layers > 1) {
            glBindTexture(GL_TEXTURE_2D_ARRAY, name);
            glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, l, kSize, kSize, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        } else {
            glBindTexture(GL_TEXTURE_2D, name);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kSize, kSize, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        }
    }
    if (const GLenum e = glGetError()) RESULT("failed=GL 0x%x", e);
}
static void paint_cube(TextureChain* chain) {
    glBindTexture(GL_TEXTURE_CUBE_MAP, vrapi_GetTextureSwapChainHandle(chain, 0));
    for (uint32_t face = 0; face < 6; ++face) {
        const uint32_t n = face + 1, colour = 0xff000000 | (n & 1 ? 0xff : 0) | (n & 2 ? 0xff00 : 0) | (n & 4 ? 0xff0000 : 0);
        const std::vector<uint32_t> pixels(kSize * kSize, colour);
        glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, 0, 0, kSize, kSize, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    }
    if (const GLenum e = glGetError()) RESULT("failed=GL 0x%x", e);
}
static Mobile* enter(const Java& java, ANativeWindow* window) {
    const ModeParms mode{kModeParms, 0x10000, java, reinterpret_cast<uint64_t>(display), reinterpret_cast<uint64_t>(window), reinterpret_cast<uint64_t>(context)};
    Mobile* mobile = vrapi_EnterVrMode(&mode);
    CHECK(eglGetCurrentContext() == context);
    return mobile;
}
constexpr int kApi = kApiEs;
#endif

// --- matrices: what the documented helper functions of VrApi_Helpers.h give -----------------

static Matrix4 times(const Matrix4& a, const Matrix4& b) {
    Matrix4 r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            for (int k = 0; k < 4; ++k) r.m[i][j] += a.m[i][k] * b.m[k][j];
    return r;
}
static Matrix4 scaling(float x, float y, float z) { return {{{x, 0, 0, 0}, {0, y, 0, 0}, {0, 0, z, 0}, {0, 0, 0, 1}}}; }
static Matrix4 translation(float x, float y, float z) { return {{{1, 0, 0, x}, {0, 1, 0, y}, {0, 0, 1, z}, {0, 0, 0, 1}}}; }
static Matrix4 rigid_inverse(const Matrix4& m) {
    Matrix4 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r.m[i][j] = m.m[j][i], r.m[i][3] -= m.m[j][i] * m.m[j][3];
    r.m[3][3] = 1;
    return r;
}
static Matrix4 tan_from_projection(const Matrix4& p) {
    return {{{0.5f * p.m[0][0], 0, 0.5f * p.m[0][2] - 0.5f, 0}, {0, 0.5f * p.m[1][1], 0.5f * p.m[1][2] - 0.5f, 0}, {0, 0, -1, 0}, {0, 0, -1, 0}}};
}
// A piece of 2 * w by 2 * h metres at a distance ahead of the origin.
static Matrix4 tan_from_square(const Matrix4& view, float w, float h, float distance) {
    const Matrix4 inv = times(scaling(1 / w, 1 / h, 1), times(translation(0, 0, distance), rigid_inverse(view)));
    Matrix4 t{};
    for (int j = 0; j < 3; ++j) {
        const float mx = inv.m[0][j] * inv.m[2][3] - inv.m[0][3] * inv.m[2][j], my = inv.m[1][j] * inv.m[2][3] - inv.m[1][3] * inv.m[2][j], mz = -inv.m[2][j];
        t.m[0][j] = 0.5f * mx + 0.5f * mz, t.m[1][j] = -0.5f * my + 0.5f * mz, t.m[2][j] = mz;
    }
    return t;
}

// --- the app -------------------------------------------------------------------------------------

static Mobile* mobile;
static long long frame_index;
static Tracking2 tracking;

static void begin(const char* name) {
    __android_log_print(ANDROID_LOG_INFO, "XrTest", "CASE %s", name);
}
template <class F>
static void frames(const char* name, F&& submit) {
    begin(name);
    for (int i = 0; i < 3; ++i) {
        ++frame_index;
        const double at = vrapi_GetPredictedDisplayTime(mobile, frame_index);
        CHECK(at > vrapi_GetTimeInSeconds() - 0.1 && at < vrapi_GetTimeInSeconds() + 0.5);
        tracking = vrapi_GetPredictedTracking2(mobile, at);
        submit();
    }
}
static void submit2(std::vector<const LayerHeader*> layers) {
    SubmitFrameDescription d{};
    d.swap_interval = 1;
    d.frame_index = frame_index;
    d.layer_count = layers.size();
    d.layers = layers.data();
    CHECK(vrapi_SubmitFrame2(mobile, &d) == 0);
}
static LayerHeader header(int type, int src = kBlendOne, int dst = kBlendZero) { return {type, 0, {1, 1, 1, 1}, src, dst, nullptr}; }
static uint64_t id(TextureChain* c) { return reinterpret_cast<uint64_t>(c); }
constexpr Rect kAll{0, 0, 1, 1};

static void run(android_app* app) {
    JNIEnv* env = nullptr;
    app->activity->vm->AttachCurrentThread(&env, nullptr);
    const Java java{app->activity->vm, env, app->activity->clazz};
    const InitParms init{kInitParms, 1, 1, 23, 0, kApi, java};
    CHECK(vrapi_GetVersionString()[0]);
    const int initialized = vrapi_Initialize(&init);
    CHECK(initialized == 0);
    if (initialized || !start_graphics()) return;
    timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    CHECK(fabs(vrapi_GetTimeInSeconds() - now.tv_sec - now.tv_nsec * 1e-9) < 0.05);
    RESULT("device=%d", vrapi_GetSystemPropertyInt(&java, kPropDeviceType));
    CHECK(vrapi_GetSystemPropertyInt(&java, kPropEyeWidth) > 500);
    CHECK(vrapi_GetSystemPropertyFloat(&java, kPropFovX) > 80);

    // Before the headset is entered, as most apps do.
    TextureChain* const eyes = vrapi_CreateTextureSwapChain3(kTextureArray, kColour, kSize, kSize, 1, 3);
    TextureChain* const flat = vrapi_CreateTextureSwapChain(kTexture2D, kFormat8888, kSize, kSize, 1, true);
    CHECK(eyes && flat && vrapi_GetTextureSwapChainLength(eyes) == 3);
    if (!eyes || !flat) return;
    for (int i = 0; i < 3; ++i) paint(eyes, i, 2), paint(flat, i, 1);

    mobile = enter(java, app->window);
    CHECK(mobile);
    if (!mobile) return;
    TextureChain* const cube = kApi == kApiEs ? vrapi_CreateTextureSwapChain(kTextureCube, kFormat8888, kSize, kSize, 1, false) : nullptr;
    if (cube) paint_cube(cube);

    LayerProjection scene{header(kLayerProjection)};
    const auto show_eyes = [&] {
        scene.head = tracking.head;
        for (int eye = 0; eye < 2; ++eye) scene.textures[eye] = {id(eyes), static_cast<int>(frame_index % 3), tan_from_projection(tracking.eye[eye].projection), kAll};
    };
    frames("eyes", [&] {
        show_eyes();
        submit2({&scene.header});
    });
    CHECK(vrapi_GetSystemStatusInt(&java, kStatusMounted) == 1);

    // The first interface: layers in one structure, here with a panel in front.
    frames("old", [&] {
        static FrameParms p;
        p = {};
        p.type = kFrameParms;
        p.frame_index = frame_index;
        p.swap_interval = 1;
        p.layer_count = 2;
        for (int l = 0; l < 2; ++l) {
            FrameLayer& layer = p.layers[l];
            layer.colour_scale = 1;
            layer.src_blend = l ? kBlendSrcAlpha : kBlendOne, layer.dst_blend = l ? kBlendOneMinusSrcAlpha : kBlendZero;
            for (int eye = 0; eye < 2; ++eye) {
                FrameLayerTexture& t = layer.textures[eye];
                t.colour = id(flat), t.index = eye;
                t.rect = kAll;
                t.head = tracking.head;
                t.tex_from_tan = l ? tan_from_square(rigid_inverse(tracking.eye[eye].view), 0.5f, 0.5f, 2) : tan_from_projection(tracking.eye[eye].projection);
            }
        }
        vrapi_SubmitFrame(mobile, &p);
    });

    frames("cylinder", [&] {
        LayerCylinder c{header(kLayerCylinder)};
        c.head = tracking.head;
        for (int eye = 0; eye < 2; ++eye)
            c.textures[eye] = {id(flat), 0, times(scaling(0.5f, 0.5f, 0.5f), rigid_inverse(tracking.eye[eye].view)), kAll, scaling(1, 1, 1)};
        submit2({&c.header});
    });
    LayerEquirect sphere{header(kLayerEquirect)};
    const auto around = [&](TextureChain* left) {
        sphere.head = tracking.head;
        sphere.tex_from_tan = rigid_inverse(tracking.eye[0].view);
        for (int i = 0; i < 3; ++i) sphere.tex_from_tan.m[i][3] = 0;
        for (int eye = 0; eye < 2; ++eye) sphere.textures[eye] = {id(left), 0, kAll, scaling(1, 1, 1)};
    };
    frames("sphere", [&] {
        around(flat);
        submit2({&sphere.header});
    });
    if (cube)
        frames("cube", [&] {
            LayerCube c{header(kLayerCube)};
            c.head = tracking.head;
            c.tex_from_tan = scaling(1, 1, 1);
            for (auto& t : c.textures) t = {id(cube), 0};
            submit2({&c.header});
        });
    // What an app shows while it loads: black and the icon that turns.
    LayerProjection black{header(kLayerProjection)};
    black.header.colour_scale = {0, 0, 0, 0};
    for (auto& t : black.textures) t = {kDefaultSwapchain, 0, scaling(1, 1, 1), kAll};
    frames("loading", [&] {
        show_eyes();
        LayerLoadingIcon icon{header(kLayerLoadingIcon, kBlendSrcAlpha, kBlendOneMinusSrcAlpha), 1, 16, kLoadingIconSwapchain, 0};
        submit2({&scene.header, &black.header, &icon.header});
    });

    // Video: a Surface that something else draws to.
    TextureChain* const video = vrapi_CreateAndroidSurfaceSwapChain(kSize, kSize);
    const jobject surface = video ? vrapi_GetTextureSwapChainAndroidSurface(video) : nullptr;
    CHECK(surface);
    if (surface) {
        ANativeWindow* window = ANativeWindow_fromSurface(env, surface);
        ANativeWindow_setBuffersGeometry(window, kSize, kSize, WINDOW_FORMAT_RGBA_8888);
        ANativeWindow_Buffer buffer;
        if (ANativeWindow_lock(window, &buffer, nullptr) == 0) {
            for (int y = 0; y < buffer.height; ++y)
                for (int x = 0; x < buffer.width; ++x) static_cast<uint32_t*>(buffer.bits)[y * buffer.stride + x] = pixel(x, y, 0);
            ANativeWindow_unlockAndPost(window);
        }
        ANativeWindow_release(window);
        const timespec moment{0, 100000000};
        nanosleep(&moment, nullptr);
        frames("video", [&] {
            around(video);
            submit2({&sphere.header});
        });
        frames("screen", [&] {  // the same as a flat screen, under OpenGL's matrices of the view
            LayerProjection s{header(kLayerProjection)};
            s.head = tracking.head;
            for (int eye = 0; eye < 2; ++eye) s.textures[eye] = {id(video), 0, tan_from_square(rigid_inverse(tracking.eye[eye].view), 1, 1, 2), kAll};
            submit2({&s.header});
        });
    }

    // --- tracking ---
    CHECK((tracking.status & 0xF) == 0xF);
    CHECK(fabsf(tracking.head.pose.position.y) < 0.01f && fabsf(tracking.eye[0].view.m[0][3] - 0.032f) < 1e-4f);
    const Pose floor = vrapi_LocateTrackingSpace(mobile, kSpaceLocalFloor);
    CHECK(floor.position.y < -1 && floor.position.y > -2);
    CHECK(vrapi_SetTrackingSpace(mobile, kSpaceLocalFloor) == 0);
    const float standing = vrapi_GetPredictedTracking(mobile, 0).head.pose.position.y;
    CHECK(fabsf(standing + floor.position.y) < 0.01f);
    CHECK(vrapi_SetTrackingSpace(mobile, kSpaceLocal) == 0);
    vrapi_SetTrackingTransform(mobile, vrapi_GetTrackingTransform(mobile, kTransformFloorLevel));
    CHECK(fabsf(vrapi_GetPredictedTracking(mobile, 0).head.pose.position.y - standing) < 0.01f);
    bool inside = false;
    BoundaryTrigger trigger;
    uint32_t points = 0;
    const int known = vrapi_GetBoundaryGeometry(mobile, 0, &points, nullptr);
    CHECK(vrapi_TestPointIsInBoundary(mobile, {0.1f, 1, 0.2f}, &inside, &trigger) == known && inside);
    CHECK(known || points == 4);

    // --- controllers and hands ---
    CapabilityHeader device{};
    int remotes = 0, hands = 0;
    for (uint32_t i = 0; vrapi_EnumerateInputDevices(mobile, i, &device) >= 0; ++i) {
        if (device.type == kControllerRemote) {
            ++remotes;
            RemoteCapabilities caps{device};
            CHECK(vrapi_GetInputDeviceCapabilities(mobile, &caps.header) == 0 && caps.caps & kCapsTouch);
            RemoteState state{};
            state.header.type = kControllerRemote;
            state.reserved5 = 77;
            CHECK(vrapi_GetCurrentInputState(mobile, device.device, &state.header) == 0 && state.battery == 100);
            CHECK(state.header.time > 0 && !state.buttons);
            Tracking at{};
            CHECK(vrapi_GetInputTrackingState(mobile, device.device, 0, &at) == 0);
            const bool left = caps.caps & kCapsLeft;
            CHECK((at.status & 0xF) == 0xF && (at.head.pose.position.x < 0) == left);
            CHECK(vrapi_SetHapticVibrationSimple(mobile, device.device, 0.5f) == 0);
        } else if (device.type == kControllerHand) {
            ++hands;
        }
    }
    HandPose hand{};
    hand.version = kHandVersion1;
    CHECK(vrapi_GetHandPose(mobile, 3, 0, &hand) == 0);
    RESULT("devices=%d/%d %d", remotes, hands, hand.status);

    vrapi_LeaveVrMode(mobile);
    mobile = enter(java, app->window);  // as after a pause; the swapchains are still there
    CHECK(mobile);
    frames("again", [&] {
        show_eyes();
        submit2({&scene.header});
    });
    vrapi_DestroyTextureSwapChain(video);
    vrapi_DestroyTextureSwapChain(flat);
    if (cube) vrapi_DestroyTextureSwapChain(cube);
    vrapi_LeaveVrMode(mobile);
    vrapi_DestroyTextureSwapChain(eyes);
    if (kApi == kApiVulkan) stop_graphics();
    vrapi_Shutdown();
    if (kApi != kApiVulkan) stop_graphics();
    app->activity->vm->DetachCurrentThread();
    RESULT("done=true");
}

static void handle(android_app* app, int32_t command) {
    static bool ran = false;
    if (command != APP_CMD_INIT_WINDOW || ran) return;
    ran = true;
    run(app);
    ANativeActivity_finish(app->activity);
}

void android_main(android_app* app) {
    app->onAppCmd = handle;
    while (!app->destroyRequested) {
        int events = 0;
        android_poll_source* source = nullptr;
        if (ALooper_pollOnce(-1, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0 && source) source->process(app, source);
    }
}
