// OpenGL ES through the system EGL loader and its driver (ANGLE on the host's
// Vulkan): a pbuffer context, a shader program, a draw into a framebuffer
// object and a read back of its pixels.
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); return 1; } } while (0)

static GLuint shader(GLenum type, const char* source) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &source, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = {0};
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        printf("shader: %s\n", log);
        return 0;
    }
    return s;
}

int main(void) {
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    CHECK(display != EGL_NO_DISPLAY, "eglGetDisplay: %x", eglGetError());
    EGLint major = 0, minor = 0;
    CHECK(eglInitialize(display, &major, &minor), "eglInitialize: %x", eglGetError());
    printf("EGL %d.%d %s / %s\n", major, minor, eglQueryString(display, EGL_VENDOR), eglQueryString(display, EGL_VERSION));
    const EGLint config_attribs[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                                     EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                                     EGL_DEPTH_SIZE, 24, EGL_NONE};
    EGLConfig config;
    EGLint configs = 0;
    CHECK(eglChooseConfig(display, config_attribs, &config, 1, &configs) && configs == 1, "eglChooseConfig: %x %d",
          eglGetError(), configs);
    const EGLint surface_attribs[] = {EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE};
    EGLSurface surface = eglCreatePbufferSurface(display, config, surface_attribs);
    CHECK(surface != EGL_NO_SURFACE, "eglCreatePbufferSurface: %x", eglGetError());
    const EGLint context_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attribs);
    CHECK(context != EGL_NO_CONTEXT, "eglCreateContext: %x", eglGetError());
    CHECK(eglMakeCurrent(display, surface, surface, context), "eglMakeCurrent: %x", eglGetError());
    printf("GL %s / %s / %s\n", glGetString(GL_VENDOR), glGetString(GL_RENDERER), glGetString(GL_VERSION));

    GLuint vs = shader(GL_VERTEX_SHADER,
                       "#version 300 es\n"
                       "in vec2 position;\n"
                       "void main() { gl_Position = vec4(position, 0.0, 1.0); }\n");
    GLuint fs = shader(GL_FRAGMENT_SHADER,
                       "#version 300 es\n"
                       "precision mediump float;\n"
                       "uniform vec4 color;\n"
                       "out vec4 result;\n"
                       "void main() { result = color; }\n");
    CHECK(vs && fs, "shader compilation");
    GLuint program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glBindAttribLocation(program, 0, "position");
    glLinkProgram(program);
    GLint linked = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    CHECK(linked, "link");

    GLuint texture, framebuffer;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 32, 32);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "framebuffer");

    glViewport(0, 0, 32, 32);
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    // Left half: a quad in green.
    static const float quad[] = {-1, -1, 0, -1, -1, 1, 0, 1};
    GLuint buffer;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    glUseProgram(program);
    glUniform4f(glGetUniformLocation(program, "color"), 0.0f, 1.0f, 0.0f, 1.0f);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    unsigned char pixels[32 * 32 * 4];
    memset(pixels, 0x55, sizeof pixels);
    glReadPixels(0, 0, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    CHECK(glGetError() == GL_NO_ERROR, "GL error %x", glGetError());
    const unsigned char* left = pixels + (16 * 32 + 4) * 4;
    const unsigned char* right = pixels + (16 * 32 + 28) * 4;
    printf("left %d %d %d %d right %d %d %d %d\n", left[0], left[1], left[2], left[3], right[0], right[1], right[2], right[3]);
    CHECK(left[0] == 0 && left[1] == 255 && left[2] == 0 && left[3] == 255, "left half not green");
    CHECK(right[0] == 0 && right[1] == 0 && right[2] == 255 && right[3] == 255, "right half not blue");

    // The default framebuffer (the pbuffer) too.
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, 64, 64);
    glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    unsigned char pixel[4] = {0};
    glReadPixels(10, 10, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    CHECK(pixel[0] == 255 && pixel[1] == 0 && pixel[2] == 0, "pbuffer clear %d %d %d", pixel[0], pixel[1], pixel[2]);
    CHECK(eglSwapBuffers(display, surface), "eglSwapBuffers: %x", eglGetError());

    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(display, context);
    eglDestroySurface(display, surface);
    eglTerminate(display);
    printf("GLES_SELFTEST_PASS\n");
    return 0;
}
