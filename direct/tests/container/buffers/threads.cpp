// OpenGL ES on several threads whose contexts share nothing, as with two
// GLSurfaceViews: each changes, replaces and draws textures of its own colour.
// ANGLE before 2.1.25992 has one table of samplers for all of them and ends
// the process, unless the contexts take turns (eglCreateContext_ in
// src/hle/libgles.cpp).
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <android_native_app_glue.h>

#include <atomic>
#include <thread>
#include <utility>
#include <vector>

#define RESULT(...) __android_log_print(ANDROID_LOG_INFO, "ContainerTest", "RESULT " __VA_ARGS__)

static constexpr int kThreads = 4, kSteps = 6000;
static std::atomic<int> ready{0}, wrong{0};

static GLuint texture(const std::vector<uint32_t>& pixels, int step) {
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 8, 8);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, step & 1 ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    return t;
}

static void draw(EGLDisplay display, EGLSurface surface, EGLContext context, uint32_t colour) {
    eglMakeCurrent(display, surface, surface, context);
    const GLuint program = glCreateProgram();
    for (auto [type, text] : {std::pair{GL_VERTEX_SHADER, "#version 300 es\nvoid main() { gl_Position = vec4(gl_VertexID % 2 * 4 - 1, gl_VertexID / 2 * 4 - 1, 0, 1); }"},
                              std::pair{GL_FRAGMENT_SHADER, "#version 300 es\nprecision mediump float; uniform sampler2D t; out vec4 o; void main() { o = texture(t, vec2(0.5)); }"}}) {
        const GLuint shader = glCreateShader(type);
        glShaderSource(shader, 1, &text, nullptr);
        glCompileShader(shader);
        glAttachShader(program, shader);
    }
    glLinkProgram(program);
    glUseProgram(program);

    const std::vector<uint32_t> pixels(64, colour);
    GLuint textures[4];
    for (int i = 0; i < 4; ++i) textures[i] = texture(pixels, i);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glFinish();
    for (++ready; ready < kThreads;) std::this_thread::yield();
    for (int step = 0; step < kSteps; ++step) {
        GLuint& t = textures[step % 4];
        if (step % 8 == 7) {
            glDeleteTextures(1, &t);
            t = texture(pixels, step / 8);
        }
        glBindTexture(GL_TEXTURE_2D, t);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, step % 3 ? GL_LINEAR : GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, step % 5 ? GL_LINEAR : GL_NEAREST);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        if (step % 100 == 99) {
            uint32_t seen = 0;
            glReadPixels(3, 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, &seen);
            wrong += seen != colour;
        }
    }
    glDeleteTextures(4, textures);
    wrong += glGetError() != 0;
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
}

static void run() {
    const EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(display, nullptr, nullptr);
    const EGLint wanted[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                             EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE}, size[] = {EGL_WIDTH, 8, EGL_HEIGHT, 8, EGL_NONE};
    EGLConfig config;
    EGLint n = 0;
    eglChooseConfig(display, wanted, &config, 1, &n);
    std::vector<std::thread> threads;
    std::vector<std::pair<EGLSurface, EGLContext>> all;
    for (int i = 0; i < kThreads; ++i) all.emplace_back(eglCreatePbufferSurface(display, config, size), eglCreateContext(display, config, EGL_NO_CONTEXT, version));
    // Contexts that share, and what eglCreateContext says to nonsense.
    const EGLContext shared = eglCreateContext(display, config, all[0].second, version);
    RESULT("shared=%d %x", shared != EGL_NO_CONTEXT, eglGetError());
    eglDestroyContext(display, shared);
    const EGLint nonsense[] = {EGL_CONTEXT_CLIENT_VERSION, 9, EGL_NONE};
    const EGLContext none = eglCreateContext(display, config, EGL_NO_CONTEXT, nonsense);
    RESULT("nonsense=%d %x", none != EGL_NO_CONTEXT, eglGetError());
    for (int i = 0; i < kThreads; ++i) threads.emplace_back(draw, display, all[i].first, all[i].second, 0xff000000u | 0x3060c0u << i);
    for (auto& t : threads) t.join();
    for (auto [surface, context] : all) {
        eglDestroySurface(display, surface);
        eglDestroyContext(display, context);
    }
    RESULT("wrong=%d", wrong.load());
}

void android_main(android_app* app) {
    run();
    ANativeActivity_finish(app->activity);
    while (!app->destroyRequested) {
        android_poll_source* source = nullptr;
        if (ALooper_pollOnce(-1, nullptr, nullptr, reinterpret_cast<void**>(&source)) >= 0 && source) source->process(app, source);
    }
}
