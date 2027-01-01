// OpenGL ES with pixels of others: AHardwareBuffers as external textures, an
// ImageReader as the window, and GL_EXT_multisampled_render_to_texture.
// test_container.py knows the colours.
#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <android/hardware_buffer.h>
#include <android/log.h>
#include <android_native_app_glue.h>
#include <media/NdkImageReader.h>
#include <string.h>

#include <string>
#include <vector>

#define RESULT(...) __android_log_print(ANDROID_LOG_INFO, "ContainerTest", "RESULT " __VA_ARGS__)
#define GL_CHECK()                                                                                       \
    do {                                                                                                 \
        if (const GLenum e_ = glGetError()) RESULT("failed=GL 0x%x (line %d)", e_, __LINE__);             \
    } while (0)
template <class T>
static T fn(const char* name) {
    const auto f = reinterpret_cast<T>(eglGetProcAddress(name));
    if (!f) RESULT("failed=no %s", name);
    return f;
}

static const uint32_t kColours[] = {0xff0000ff, 0xff00ff00, 0xffff0000, 0xff00ffff};

static void paint(AHardwareBuffer* buffer, int turn) {
    AHardwareBuffer_Desc desc;
    AHardwareBuffer_describe(buffer, &desc);
    void* pixels = nullptr;
    if (AHardwareBuffer_lock(buffer, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, nullptr, &pixels)) RESULT("failed=lock");
    for (uint32_t y = 0; y < desc.height; ++y)
        for (uint32_t x = 0; x < desc.width; ++x)
            static_cast<uint32_t*>(pixels)[desc.stride * y + x] = kColours[((y >= desc.height / 2) * 2 + (x >= desc.width / 2) + turn) & 3];
    AHardwareBuffer_unlock(buffer, nullptr);
}

static GLuint program(const char* vertex, const char* fragment) {
    const GLuint p = glCreateProgram();
    for (auto [type, text] : {std::pair{GL_VERTEX_SHADER, vertex}, std::pair{GL_FRAGMENT_SHADER, fragment}}) {
        const GLuint s = glCreateShader(type);
        glShaderSource(s, 1, &text, nullptr);
        glCompileShader(s);
        char log[400] = "";
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        if (log[0]) RESULT("failed=shader %s", log);
        glAttachShader(p, s);
    }
    glLinkProgram(p);
    return p;
}

static std::string text(const uint8_t* p) {
    char out[40];
    snprintf(out, sizeof out, "%d,%d,%d", p[0], p[1], p[2]);
    return out;
}

static void run() {
    const EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(display, nullptr, nullptr);
    if (!strstr(eglQueryString(display, EGL_EXTENSIONS), "EGL_ANDROID_get_native_client_buffer")) RESULT("failed=no extension");
    const EGLint wanted[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_RECORDABLE_ANDROID, 1, EGL_NONE};
    EGLConfig config = nullptr;
    EGLint count = 0;
    eglChooseConfig(display, wanted, &config, 1, &count);
    const EGLint attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    const EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, attributes);
    AImageReader* reader = nullptr;
    ANativeWindow* window = nullptr;
    AImageReader_new(80, 40, AIMAGE_FORMAT_RGBA_8888, 2, &reader);
    AImageReader_getWindow(reader, &window);
    const EGLSurface surface = eglCreateWindowSurface(display, config, window, nullptr);
    if (!eglMakeCurrent(display, surface, surface, context)) {
        RESULT("failed=eglMakeCurrent 0x%x", eglGetError());
        return;
    }

    // The window: four colours, y up.
    glEnable(GL_SCISSOR_TEST);
    for (int i = 0; i < 4; ++i) {
        glScissor(i & 1 ? 40 : 0, i & 2 ? 0 : 20, 40, 20);
        glClearColor(kColours[i] & 1, kColours[i] >> 8 & 1, kColours[i] >> 16 & 1, 1);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    glDisable(GL_SCISSOR_TEST);
    fn<PFNEGLPRESENTATIONTIMEANDROIDPROC>("eglPresentationTimeANDROID")(display, surface, 1234000);
    eglSwapBuffers(display, surface);
    GL_CHECK();
    AImage* image = nullptr;
    if (AImageReader_acquireLatestImage(reader, &image) == AMEDIA_OK) {
        uint8_t* data = nullptr;
        int length = 0, stride = 0;
        int64_t time = 0;
        AImage_getPlaneData(image, 0, &data, &length);
        AImage_getPlaneRowStride(image, 0, &stride);
        AImage_getTimestamp(image, &time);
        std::string seen;
        for (int i = 0; i < 4; ++i) seen += text(data + stride * (i & 2 ? 30 : 10) + 4 * (i & 1 ? 60 : 20)) + " ";
        RESULT("reader=%s%lld", seen.c_str(), static_cast<long long>(time));
        AImage_delete(image);
    } else {
        RESULT("failed=no image");
    }

    GLuint target = 0, frame = 0;
    glGenTextures(1, &target);
    glBindTexture(GL_TEXTURE_2D, target);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 64, 64);
    glGenFramebuffers(1, &frame);
    glBindFramebuffer(GL_FRAMEBUFFER, frame);
    glViewport(0, 0, 64, 64);

    // An edge from corner to corner.
    if (!strstr(reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS)), "GL_EXT_multisampled_render_to_texture")) RESULT("failed=no multisampling");
    fn<PFNGLFRAMEBUFFERTEXTURE2DMULTISAMPLEEXTPROC>("glFramebufferTexture2DMultisampleEXT")(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0, 4);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) RESULT("failed=framebuffer");
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(program("#version 300 es\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 1.0 : -1.0, gl_VertexID == 2 ? 0.7 : -1.0, 0, 1); }",
                         "#version 300 es\nprecision mediump float; out vec4 c; void main() { c = vec4(1); }"));
    glDrawArrays(GL_TRIANGLES, 0, 3);
    std::vector<uint8_t> pixels(64 * 64 * 4);
    glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    GL_CHECK();
    int between = 0;
    for (size_t i = 0; i < pixels.size(); i += 4) between += pixels[i] > 0 && pixels[i] < 255;
    RESULT("edge=%d", between);

    // A buffer as an external texture, drawn twice.
    const AHardwareBuffer_Desc desc{100, 60, 1, AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE};
    AHardwareBuffer* buffer = nullptr;
    AHardwareBuffer_allocate(&desc, &buffer);
    paint(buffer, 0);
    const EGLint keep[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    const EGLImageKHR shared = fn<PFNEGLCREATEIMAGEKHRPROC>("eglCreateImageKHR")(
        display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, fn<PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC>("eglGetNativeClientBufferANDROID")(buffer), keep);
    if (!shared) RESULT("failed=eglCreateImageKHR 0x%x", eglGetError());
    GLuint external = 0;
    glGenTextures(1, &external);
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, external);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
    glUseProgram(program("#version 300 es\nout vec2 at; void main() { at = vec2(gl_VertexID == 1 ? 2.0 : 0.0, gl_VertexID == 2 ? 2.0 : 0.0); gl_Position = vec4(at * 2.0 - 1.0, 0, 1); }",
                         "#version 300 es\n#extension GL_OES_EGL_image_external_essl3 : require\nprecision mediump float; in vec2 at; uniform samplerExternalOES t; out vec4 c;"
                         "void main() { c = texture(t, at); }"));
    for (const char* name : {"written", "again"}) {
        fn<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>("glEGLImageTargetTexture2DOES")(GL_TEXTURE_EXTERNAL_OES, shared);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        std::string seen;
        for (int i = 0; i < 4; ++i) seen += (i ? " " : "") + text(pixels.data() + 4 * (64 * (i & 2 ? 48 : 16) + (i & 1 ? 48 : 16)));
        RESULT("%s=%s", name, seen.c_str());
        paint(buffer, 1);
    }
    GL_CHECK();
    fn<PFNEGLDESTROYIMAGEKHRPROC>("eglDestroyImageKHR")(display, shared);
    AHardwareBuffer_release(buffer);
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(display, surface);
    AImageReader_delete(reader);
    RESULT("done=true");
}

void android_main(android_app* app) {
    run();
    ANativeActivity_finish(app->activity);
    while (!app->destroyRequested) {
        int events;
        android_poll_source* source = nullptr;
        if (ALooper_pollOnce(-1, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0 && source) source->process(app, source);
    }
}
