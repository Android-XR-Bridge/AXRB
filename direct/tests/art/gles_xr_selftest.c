// An OpenXR OpenGL ES application against AXRB's runtime, loaded directly
// (no loader): a GLES session on the system EGL driver, a 2D swapchain for
// the left eye and a texture array (layer 1) for the right eye, frames with
// a known pattern. A receiver on the host (gles_xr_receiver.py) checks what
// arrives. Usage: gles_xr_selftest <runtime.so> [frames]
#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <jni.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <openxr/openxr_loader_negotiation.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); return 1; } } while (0)
#define XR(call) do { XrResult r_ = (call); CHECK(XR_SUCCEEDED(r_), "%s = %d", #call, r_); } while (0)

static PFN_xrGetInstanceProcAddr gpa;
static XrInstance instance;
#define FN(name) PFN_##name name = NULL; gpa(instance, #name, (PFN_xrVoidFunction*)&name)

// Quadrants in GL coordinates (origin bottom-left): bottom half red, top half
// green in the left eye; bottom blue, top white in the right eye.
static void paint(int eye, int w, int h) {
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, w, h / 2);
    if (eye == 0) glClearColor(1, 0, 0, 1); else glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glScissor(0, h / 2, w, h - h / 2);
    if (eye == 0) glClearColor(0, 1, 0, 1); else glClearColor(1, 1, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
}

int main(int argc, char** argv) {
    CHECK(argc >= 2, "usage: gles_xr_selftest <runtime.so> [frames]");
    const int frames = argc > 2 ? atoi(argv[2]) : 120;
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    CHECK(eglInitialize(display, NULL, NULL), "eglInitialize %x", eglGetError());
    const EGLint config_attribs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                                     EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE};
    EGLConfig config;
    EGLint count = 0;
    CHECK(eglChooseConfig(display, config_attribs, &config, 1, &count) && count == 1, "config");
    const EGLint context_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attribs);
    CHECK(context != EGL_NO_CONTEXT, "context");
    const EGLint pbuffer_attribs[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    EGLSurface pbuffer = eglCreatePbufferSurface(display, config, pbuffer_attribs);
    CHECK(eglMakeCurrent(display, pbuffer, pbuffer, context), "make current");
    printf("GL renderer: %s\n", glGetString(GL_RENDERER));

    void* runtime = dlopen(argv[1], RTLD_NOW);
    CHECK(runtime, "dlopen %s: %s", argv[1], dlerror());
    PFN_xrNegotiateLoaderRuntimeInterface negotiate = (PFN_xrNegotiateLoaderRuntimeInterface)dlsym(runtime, "xrNegotiateLoaderRuntimeInterface");
    CHECK(negotiate, "negotiate entry");
    XrNegotiateLoaderInfo loader = {XR_LOADER_INTERFACE_STRUCT_LOADER_INFO, XR_LOADER_INFO_STRUCT_VERSION, sizeof loader,
                                    XR_CURRENT_LOADER_RUNTIME_VERSION, XR_CURRENT_LOADER_RUNTIME_VERSION,
                                    XR_MAKE_VERSION(1, 0, 0), XR_MAKE_VERSION(1, 1, 0xffffffff)};
    XrNegotiateRuntimeRequest request = {XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST, XR_RUNTIME_INFO_STRUCT_VERSION, sizeof request};
    XR(negotiate(&loader, &request));
    gpa = request.getInstanceProcAddr;

    FN(xrCreateInstance);
    const char* extensions[] = {"XR_KHR_opengl_es_enable"};
    XrInstanceCreateInfo create = {XR_TYPE_INSTANCE_CREATE_INFO};
    strcpy(create.applicationInfo.applicationName, "gles_xr_selftest");
    create.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
    create.enabledExtensionCount = 1;
    create.enabledExtensionNames = extensions;
    XR(xrCreateInstance(&create, &instance));
    FN(xrGetSystem); FN(xrGetOpenGLESGraphicsRequirementsKHR); FN(xrCreateSession); FN(xrEnumerateSwapchainFormats);
    FN(xrCreateSwapchain); FN(xrEnumerateSwapchainImages); FN(xrAcquireSwapchainImage); FN(xrWaitSwapchainImage);
    FN(xrReleaseSwapchainImage); FN(xrPollEvent); FN(xrBeginSession); FN(xrWaitFrame); FN(xrBeginFrame); FN(xrEndFrame);
    FN(xrCreateReferenceSpace); FN(xrLocateViews); FN(xrDestroySession); FN(xrDestroySwapchain); FN(xrEnumerateViewConfigurationViews);
    XrSystemGetInfo system_info = {XR_TYPE_SYSTEM_GET_INFO, NULL, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
    XrSystemId system;
    XR(xrGetSystem(instance, &system_info, &system));
    XrGraphicsRequirementsOpenGLESKHR requirements = {XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
    XR(xrGetOpenGLESGraphicsRequirementsKHR(instance, system, &requirements));
    XrGraphicsBindingOpenGLESAndroidKHR binding = {XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR, NULL, display, config, context};
    XrSessionCreateInfo session_info = {XR_TYPE_SESSION_CREATE_INFO, &binding, 0, system};
    XrSession session;
    XR(xrCreateSession(instance, &session_info, &session));

    uint32_t format_count = 0;
    int64_t formats[32];
    XR(xrEnumerateSwapchainFormats(session, 32, &format_count, formats));
    int64_t color = 0;
    for (uint32_t i = 0; i < format_count; ++i) {
        printf("swapchain format 0x%llx\n", (long long)formats[i]);
        if (formats[i] == GL_RGBA8) color = GL_RGBA8;
    }
    CHECK(color, "no GL_RGBA8");
    uint32_t view_count = 0;
    XrViewConfigurationView views[2] = {{XR_TYPE_VIEW_CONFIGURATION_VIEW}, {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
    XR(xrEnumerateViewConfigurationViews(instance, system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &view_count, views));
    const int w = (int)views[0].recommendedImageRectWidth, h = (int)views[0].recommendedImageRectHeight;
    printf("eye %dx%d\n", w, h);
    XrSwapchain chains[2];
    GLuint textures[2][3];
    uint32_t image_counts[2];
    for (int eye = 0; eye < 2; ++eye) {
        XrSwapchainCreateInfo info = {XR_TYPE_SWAPCHAIN_CREATE_INFO};
        info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        info.format = color; info.sampleCount = 1; info.width = w; info.height = h;
        info.faceCount = 1; info.arraySize = eye == 0 ? 1 : 2; info.mipCount = 1;
        XR(xrCreateSwapchain(session, &info, &chains[eye]));
        XrSwapchainImageOpenGLESKHR images[3] = {{XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR}, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR},
                                                 {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR}};
        XR(xrEnumerateSwapchainImages(chains[eye], 3, &image_counts[eye], (XrSwapchainImageBaseHeader*)images));
        for (uint32_t i = 0; i < image_counts[eye]; ++i) textures[eye][i] = images[i].image;
    }
    XrReferenceSpaceCreateInfo space_info = {XR_TYPE_REFERENCE_SPACE_CREATE_INFO, NULL, XR_REFERENCE_SPACE_TYPE_LOCAL, {{0, 0, 0, 1}, {0, 0, 0}}};
    XrSpace space;
    XR(xrCreateReferenceSpace(session, &space_info, &space));

    GLuint framebuffer;
    glGenFramebuffers(1, &framebuffer);
    int running = 0, submitted = 0;
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (int iteration = 0; submitted < frames && iteration < frames * 20; ++iteration) {
        XrEventDataBuffer event = {XR_TYPE_EVENT_DATA_BUFFER};
        while (xrPollEvent(instance, &event) == XR_SUCCESS) {
            if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                const XrSessionState state = ((XrEventDataSessionStateChanged*)&event)->state;
                if (state == XR_SESSION_STATE_READY && !running) {
                    XrSessionBeginInfo begin = {XR_TYPE_SESSION_BEGIN_INFO, NULL, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
                    XR(xrBeginSession(session, &begin));
                    running = 1;
                }
            }
            event = (XrEventDataBuffer){XR_TYPE_EVENT_DATA_BUFFER};
        }
        if (!running) continue;
        XrFrameState frame = {XR_TYPE_FRAME_STATE};
        XR(xrWaitFrame(session, NULL, &frame));
        XR(xrBeginFrame(session, NULL));
        XrView located[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
        XrViewState view_state = {XR_TYPE_VIEW_STATE};
        XrViewLocateInfo locate = {XR_TYPE_VIEW_LOCATE_INFO, NULL, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, frame.predictedDisplayTime, space};
        uint32_t located_count = 0;
        XR(xrLocateViews(session, &locate, &view_state, 2, &located_count, located));
        XrCompositionLayerProjectionView projection_views[2];
        for (int eye = 0; eye < 2; ++eye) {
            uint32_t index;
            XR(xrAcquireSwapchainImage(chains[eye], NULL, &index));
            XrSwapchainImageWaitInfo wait = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, NULL, XR_INFINITE_DURATION};
            XR(xrWaitSwapchainImage(chains[eye], &wait));
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            if (eye == 0) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[eye][index], 0);
            else glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, textures[eye][index], 0, 1);
            CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "framebuffer eye %d", eye);
            glViewport(0, 0, w, h);
            paint(eye, w, h);
            XR(xrReleaseSwapchainImage(chains[eye], NULL));
            projection_views[eye] = (XrCompositionLayerProjectionView){XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW, NULL,
                located[eye].pose, located[eye].fov, {chains[eye], {{0, 0}, {w, h}}, eye == 0 ? 0 : 1}};
        }
        XrCompositionLayerProjection layer = {XR_TYPE_COMPOSITION_LAYER_PROJECTION, NULL, 0, space, 2, projection_views};
        const XrCompositionLayerBaseHeader* layers[] = {(const XrCompositionLayerBaseHeader*)&layer};
        XrFrameEndInfo end = {XR_TYPE_FRAME_END_INFO, NULL, frame.predictedDisplayTime, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, 1, layers};
        XR(xrEndFrame(session, &end));
        ++submitted;
    }
    struct timespec stop;
    clock_gettime(CLOCK_MONOTONIC, &stop);
    const double seconds = (stop.tv_sec - start.tv_sec) + (stop.tv_nsec - start.tv_nsec) / 1e9;
    printf("submitted %d frames in %.2f s (%.1f per second)\n", submitted, seconds, submitted / seconds);
    CHECK(submitted == frames, "frames");
    for (int eye = 0; eye < 2; ++eye) XR(xrDestroySwapchain(chains[eye]));
    XR(xrDestroySession(session));
    printf("GLES_XR_SELFTEST_PASS\n");
    return 0;
}
