// A headset app that draws with OpenGL ES, in a session made with
// XR_KHR_opengl_es_enable: swapchains of one image, of an array drawn with
// multiview, with depth, of a cube map, and a Surface's drawn by native code.
// test_xr.py knows the colours.
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>
#include <android/log.h>
#include <android/native_window_jni.h>
#include <android_native_app_glue.h>
#include <dlfcn.h>
#include <jni.h>

#include <cstring>
#include <vector>

#define XR_USE_PLATFORM_ANDROID 1
#define XR_USE_GRAPHICS_API_OPENGL_ES 1
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#define RESULT(...) __android_log_print(ANDROID_LOG_INFO, "XrTest", "RESULT " __VA_ARGS__)
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        const auto r_ = (x);                                                                       \
        if (r_ < 0) RESULT("failed=%s = %d (line %d)", #x, static_cast<int>(r_), __LINE__);        \
    } while (0)
#define GL_CHECK()                                                                      \
    do {                                                                                \
        if (const GLenum e_ = glGetError()) RESULT("failed=GL 0x%x (line %d)", e_, __LINE__); \
    } while (0)

static PFN_xrGetInstanceProcAddr gipa;
static XrInstance instance;
static XrSession session;
template <class T>
static T fn(const char* name) {
    PFN_xrVoidFunction f = nullptr;
    if (XR_FAILED(gipa(instance, name, &f)) || !f) RESULT("failed=no %s", name);
    return reinterpret_cast<T>(f);
}
#define XR(name) (fn<PFN_##name>(#name))

struct Chain {
    XrSwapchain handle = XR_NULL_HANDLE;
    std::vector<XrSwapchainImageOpenGLESKHR> images;
    uint32_t acquire() {
        uint32_t index = 0;
        CHECK(XR(xrAcquireSwapchainImage)(handle, nullptr, &index));
        XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
        CHECK(XR(xrWaitSwapchainImage)(handle, &wait));
        return images[index].image;
    }
    void release() { CHECK(XR(xrReleaseSwapchainImage)(handle, nullptr)); }
};
static Chain make(int64_t format, uint32_t size, uint32_t layers, uint32_t faces, uint32_t mips, XrSwapchainUsageFlags usage) {
    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    info.usageFlags = usage | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    info.format = format;
    info.sampleCount = 1;
    info.width = info.height = size;
    info.faceCount = faces;
    info.arraySize = layers;
    info.mipCount = mips;
    Chain c;
    CHECK(XR(xrCreateSwapchain)(session, &info, &c.handle));
    if (!c.handle) return c;
    uint32_t n = 0;
    CHECK(XR(xrEnumerateSwapchainImages)(c.handle, 0, &n, nullptr));
    c.images.resize(n, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
    CHECK(XR(xrEnumerateSwapchainImages)(c.handle, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(c.images.data())));
    for (auto& i : c.images)
        if (!i.image) RESULT("failed=no texture");
    return c;
}

static void quarter(int x, int y, int size, float r, float g, float b) {
    glScissor(x, y, size, size);
    glClearColor(r, g, b, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}
static GLuint shader(GLenum type, const char* text) {
    const GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &text, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    char log[500] = "";
    glGetShaderInfoLog(s, sizeof log, nullptr, log);
    if (!ok) RESULT("failed=shader %s", log);
    return s;
}
static GLuint program(const char* vertex, const char* fragment) {
    const GLuint p = glCreateProgram();
    glAttachShader(p, shader(GL_VERTEX_SHADER, vertex));
    glAttachShader(p, shader(GL_FRAGMENT_SHADER, fragment));
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) RESULT("failed=link");
    return p;
}

static bool wait_state(XrSessionState wanted) {
    for (int i = 0; i < 100; ++i) {
        XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
        if (XR(xrPollEvent)(instance, &event) != XR_SUCCESS) continue;
        if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED && reinterpret_cast<XrEventDataSessionStateChanged&>(event).state == wanted) return true;
    }
    return false;
}

static void run(android_app* app) {
    gipa = reinterpret_cast<PFN_xrGetInstanceProcAddr>(dlsym(dlopen("libopenxr_loader.so", RTLD_NOW), "xrGetInstanceProcAddr"));
    const EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint major = 0, minor = 0, count = 0;
    if (!eglInitialize(display, &major, &minor)) RESULT("failed=eglInitialize");
    const EGLint wanted[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig config = nullptr;
    eglChooseConfig(display, wanted, &config, 1, &count);
    const EGLint attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    const EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, attributes);
    const EGLint tiny[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    const EGLSurface surface = eglCreatePbufferSurface(display, config, tiny);
    if (!eglMakeCurrent(display, surface, surface, context)) RESULT("failed=eglMakeCurrent 0x%x", eglGetError());
    RESULT("version=%s", glGetString(GL_VERSION));

    const char* extensions[] = {"XR_KHR_android_create_instance", "XR_KHR_opengl_es_enable", "XR_KHR_composition_layer_cube", "XR_KHR_composition_layer_depth",
                                "XR_KHR_android_surface_swapchain"};
    XrInstanceCreateInfoAndroidKHR android{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR, nullptr, app->activity->vm, app->activity->clazz};
    XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO, &android};
    strcpy(info.applicationInfo.applicationName, "gles");
    info.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 34);
    info.enabledExtensionCount = sizeof extensions / sizeof extensions[0];
    info.enabledExtensionNames = extensions;
    CHECK(XR(xrCreateInstance)(&info, &instance));
    XrSystemGetInfo get{XR_TYPE_SYSTEM_GET_INFO, nullptr, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
    XrSystemId system = 0;
    CHECK(XR(xrGetSystem)(instance, &get, &system));
    XrGraphicsRequirementsOpenGLESKHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
    CHECK(XR(xrGetOpenGLESGraphicsRequirementsKHR)(instance, system, &requirements));
    RESULT("requirements=%u.%u", static_cast<unsigned>(XR_VERSION_MAJOR(requirements.minApiVersionSupported)), static_cast<unsigned>(XR_VERSION_MINOR(requirements.minApiVersionSupported)));
    XrGraphicsBindingOpenGLESAndroidKHR binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, nullptr, display, config, context};
    XrSessionCreateInfo si{XR_TYPE_SESSION_CREATE_INFO, &binding, 0, system};
    CHECK(XR(xrCreateSession)(instance, &si, &session));
    if (!session || !wait_state(XR_SESSION_STATE_READY)) return;
    XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO, nullptr, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
    CHECK(XR(xrBeginSession)(session, &bi));
    XrSpace local = XR_NULL_HANDLE;
    XrReferenceSpaceCreateInfo rs{XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {0, 0, 0}}};
    CHECK(XR(xrCreateReferenceSpace)(session, &rs, &local));
    uint32_t n = 0;
    CHECK(XR(xrEnumerateSwapchainFormats)(session, 0, &n, nullptr));
    std::vector<int64_t> formats(n);
    CHECK(XR(xrEnumerateSwapchainFormats)(session, n, &n, formats.data()));
    bool srgb = false, depth = false;
    for (int64_t f : formats) srgb |= f == GL_SRGB8_ALPHA8, depth |= f == GL_DEPTH_COMPONENT24 || f == GL_DEPTH24_STENCIL8;
    RESULT("formats=%d%d", srgb, depth);

    Chain eyes = make(GL_SRGB8_ALPHA8, 128, 2, 1, 1, XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT);
    Chain depths = make(GL_DEPTH24_STENCIL8, 128, 2, 1, 1, XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    Chain flat = make(GL_RGBA8, 64, 1, 1, 3, XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT);
    Chain cube = make(GL_SRGB8_ALPHA8, 32, 1, 6, 1, XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT);
    GL_CHECK();
    // Surface swapchain, drawn by the CPU: orange.
    XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    ci.width = ci.height = 32;
    XrSwapchain drawn = XR_NULL_HANDLE;
    jobject java_surface = nullptr;
    CHECK(XR(xrCreateSwapchainAndroidSurfaceKHR)(session, &ci, &drawn, &java_surface));
    JNIEnv* env = nullptr;
    app->activity->vm->AttachCurrentThread(&env, nullptr);
    if (java_surface) {
        ANativeWindow* window = ANativeWindow_fromSurface(env, java_surface);
        ANativeWindow_setBuffersGeometry(window, 32, 32, WINDOW_FORMAT_RGBA_8888);
        ANativeWindow_Buffer buffer;
        if (ANativeWindow_lock(window, &buffer, nullptr) == 0) {
            for (int y = 0; y < buffer.height; ++y)
                for (int x = 0; x < buffer.width; ++x) static_cast<uint32_t*>(buffer.bits)[y * buffer.stride + x] = 0xff0080ff;
            ANativeWindow_unlockAndPost(window);
        }
        ANativeWindow_release(window);
    }

    auto multiview = reinterpret_cast<PFNGLFRAMEBUFFERTEXTUREMULTIVIEWOVRPROC>(eglGetProcAddress("glFramebufferTextureMultiviewOVR"));
    const GLuint stereo = program("#version 300 es\n#extension GL_OVR_multiview2 : require\nlayout(num_views = 2) in;\nflat out int view;\n"
                                  "void main() { view = int(gl_ViewID_OVR); vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2); gl_Position = vec4(p * 2.0 - 1.0, 0.25, 1.0); }",
                                  "#version 300 es\nprecision highp float;\nflat in int view;\nout vec4 colour;\n"
                                  // Left eye: green above red. Right eye: blue above white.
                                  "void main() { bool up = gl_FragCoord.y > 64.0; colour = view == 0 ? (up ? vec4(0, 1, 0, 1) : vec4(1, 0, 0, 1)) : (up ? vec4(0, 0, 1, 1) : vec4(1)); }");
    GLuint fbo = 0, vao = 0;
    glGenFramebuffers(1, &fbo);
    glGenVertexArrays(1, &vao);
    for (int frame = 0; frame < 12; ++frame) {
        XrFrameState state{XR_TYPE_FRAME_STATE};
        CHECK(XR(xrWaitFrame)(session, nullptr, &state));
        CHECK(XR(xrBeginFrame)(session, nullptr));
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);

        const GLuint both = eyes.acquire(), z = depths.acquire();
        multiview(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, both, 0, 0, 2);
        multiview(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, z, 0, 0, 2);
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) RESULT("failed=multiview framebuffer 0x%x", glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER));
        glViewport(0, 0, 128, 128);
        glDisable(GL_SCISSOR_TEST);
        glEnable(GL_DEPTH_TEST);
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glBindVertexArray(vao);
        glUseProgram(stereo);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDisable(GL_DEPTH_TEST);
        GL_CHECK();
        glFramebufferTextureLayer(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, 0, 0, 0);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        depths.release();
        eyes.release();

        const GLuint one = flat.acquire();
        glEnable(GL_SCISSOR_TEST);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, one, 0);
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) RESULT("failed=framebuffer");
        quarter(0, 0, 32, 1, 0, 0);
        quarter(32, 0, 32, 0, 1, 0);
        quarter(0, 32, 32, 0, 0, 1);
        quarter(32, 32, 32, 1, 1, 0);
        glBindTexture(GL_TEXTURE_2D, one);
        glGenerateMipmap(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, 0);
        GL_CHECK();
        flat.release();

        const GLuint box = cube.acquire();
        for (int face = 0; face < 6; ++face) {
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, box, 0);
            quarter(0, 0, 32, (face + 1) & 1, (face + 1) >> 1 & 1, (face + 1) >> 2 & 1);
        }
        GL_CHECK();
        cube.release();

        XrCompositionLayerCubeKHR sky{XR_TYPE_COMPOSITION_LAYER_CUBE_KHR, nullptr, 0, local, XR_EYE_VISIBILITY_BOTH, cube.handle, 0, {0, 0, 0, 1}};
        XrCompositionLayerDepthInfoKHR depth_info[2];
        XrCompositionLayerProjectionView views[2];
        for (uint32_t eye = 0; eye < 2; ++eye) {
            depth_info[eye] = {XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR, nullptr, {depths.handle, {{0, 0}, {128, 128}}, eye}, 0, 1, 0.1f, 100};
            views[eye] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW, &depth_info[eye], {{0, 0, 0, 1}, {0, 0, 0}}, {-0.8f, 0.8f, 0.8f, -0.8f}, {eyes.handle, {{0, 0}, {128, 128}}, eye}};
        }
        XrCompositionLayerProjection scene{XR_TYPE_COMPOSITION_LAYER_PROJECTION, nullptr, 0, local, 2, views};
        // The upper half: blue and yellow.
        XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD, nullptr, 0, local, XR_EYE_VISIBILITY_BOTH, {flat.handle, {{0, 32}, {64, 32}}, 0}, {{0, 0, 0, 1}, {0, 0, -2}}, {1, 1}};
        XrCompositionLayerQuad panel{XR_TYPE_COMPOSITION_LAYER_QUAD, nullptr, 0, local, XR_EYE_VISIBILITY_BOTH, {drawn, {{0, 0}, {32, 32}}, 0}, {{0, 0, 0, 1}, {0, 0, -2}}, {1, 1}};
        const void* layers[] = {&sky, &scene, &quad, &panel};
        XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO, nullptr, state.predictedDisplayTime, XR_ENVIRONMENT_BLEND_MODE_OPAQUE};
        end.layerCount = 4;
        end.layers = reinterpret_cast<const XrCompositionLayerBaseHeader* const*>(layers);
        CHECK(XR(xrEndFrame)(session, &end));
    }
    CHECK(XR(xrDestroySwapchain)(drawn));
    CHECK(XR(xrDestroySwapchain)(cube.handle));
    CHECK(XR(xrDestroySession)(session));
    CHECK(XR(xrDestroyInstance)(instance));
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(display, context);
    eglTerminate(display);
    app->activity->vm->DetachCurrentThread();
    RESULT("done=true");
}

void android_main(android_app* app) {
    run(app);
    ANativeActivity_finish(app->activity);
    while (!app->destroyRequested) {
        int events = 0;
        android_poll_source* source = nullptr;
        if (ALooper_pollOnce(-1, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0 && source) source->process(app, source);
    }
}
