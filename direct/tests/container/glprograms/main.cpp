// OpenGL ES programs across starts: the first one compiles them and keeps their
// binaries (glGetProgramBinary) in a file, later ones load that file. Each
// program draws one tile, with and without blending. test_container.py compares
// the pixels of the starts.
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/log.h>
#include <android_native_app_glue.h>
#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#define RESULT(...) __android_log_print(ANDROID_LOG_INFO, "ContainerTest", "RESULT " __VA_ARGS__)

static const int kPrograms = 16, kTile = 32;

static const char kVertex[] =
    "#version 300 es\nuniform mat2 turn; out vec2 at; flat out int corner;"
    "void main() { at = vec2(gl_VertexID & 1, gl_VertexID >> 1) * 2.0; corner = gl_VertexID; gl_Position = vec4(turn * (at * 2.0 - 1.0), 0, 1); }";

static std::string fragment(int i) {
    const std::string n = std::to_string(i);
    return "#version 300 es\nprecision highp float; in vec2 at; uniform vec4 tint; uniform sampler2D image; layout(std140) uniform Lights { vec4 light[4]; }; out vec4 c;\n"
           "void main() { vec3 sum = vec3(0); for (int i = 0; i < " + std::to_string(1 + i % 4) + "; ++i) sum += light[i].rgb * max(0.0, 1.0 - distance(at, light[i].xy) * light[i].w);\n"
           "vec4 t = " + (i % 3 ? "texture(image, at * " + n + ".5)" : "vec4(fract(at * " + n + ".25), 0.5, 1)") + ";\n" +
           (i % 5 == 4 ? "if (t.r > 0.9) discard;\n" : "") + "c = vec4(sum * 0.5 + t.rgb * tint.rgb + sin(at.x * " + n + ".0) * 0.1, 0.5 + 0.25 * t.a); }";
}

static GLuint compile(int i) {
    const GLuint p = glCreateProgram();
    const std::string text = fragment(i);
    for (auto [type, source] : {std::pair{GL_VERTEX_SHADER, kVertex}, std::pair{GL_FRAGMENT_SHADER, text.c_str()}}) {
        const GLuint s = glCreateShader(type);
        glShaderSource(s, 1, &source, nullptr);
        glCompileShader(s);
        char log[400] = "";
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        if (log[0]) RESULT("failed=shader %s", log);
        glAttachShader(p, s);
        glDeleteShader(s);
    }
    glProgramParameteri(p, GL_PROGRAM_BINARY_RETRIEVABLE_HINT, GL_TRUE);
    glLinkProgram(p);
    return p;
}

struct Binary {
    GLenum format = 0;
    std::vector<uint8_t> bytes;
};

static std::vector<Binary> read(const std::string& path) {
    std::vector<Binary> out;
    FILE* f = fopen(path.c_str(), "rb");
    uint32_t head[2];
    while (f && fread(head, sizeof head, 1, f) == 1) {
        out.push_back({head[0], std::vector<uint8_t>(head[1])});
        if (fread(out.back().bytes.data(), 1, head[1], f) != head[1]) RESULT("failed=short file");
    }
    if (f) fclose(f);
    return out;
}

static void run(const std::string& path) {
    const EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(display, nullptr, nullptr);
    const EGLint wanted[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig config = nullptr;
    EGLint count = 0;
    eglChooseConfig(display, wanted, &config, 1, &count);
    const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE}, size[] = {EGL_WIDTH, 2 * kTile, EGL_HEIGHT, kPrograms * kTile, EGL_NONE};
    const EGLSurface surface = eglCreatePbufferSurface(display, config, size);
    if (!eglMakeCurrent(display, surface, surface, eglCreateContext(display, config, EGL_NO_CONTEXT, version))) {
        RESULT("failed=eglMakeCurrent 0x%x", eglGetError());
        return;
    }
    const float light[4][4] = {{0.2f, 0.9f, 0.1f, 1}, {0.7f, 0.3f, 0.8f, 2}, {0.5f, 0.5f, 0.5f, 3}, {0.9f, 0.1f, 0.2f, 1.5f}}, turn[] = {1, 0.1f, -0.1f, 1};
    GLuint lights = 0, image = 0;
    glGenBuffers(1, &lights);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, lights);
    glBufferData(GL_UNIFORM_BUFFER, sizeof light, light, GL_STATIC_DRAW);
    glGenTextures(1, &image);
    glBindTexture(GL_TEXTURE_2D, image);
    const uint32_t texels[] = {0xff2040ff, 0x80ff8000, 0xff00ff60, 0x40ffffff};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glClearColor(0.25f, 0.5f, 0.75f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    const std::vector<Binary> kept = read(path);
    std::vector<GLuint> programs;
    int loaded = 0;
    for (int i = 0; i < kPrograms; ++i) {
        GLuint p = glCreateProgram();
        GLint linked = 0;
        if (static_cast<size_t>(i) < kept.size()) {
            glProgramBinary(p, kept[i].format, kept[i].bytes.data(), static_cast<GLsizei>(kept[i].bytes.size()));
            glGetProgramiv(p, GL_LINK_STATUS, &linked);
        }
        loaded += linked;
        if (!linked) glDeleteProgram(p), p = compile(i);
        programs.push_back(p);
        glUseProgram(p);
        glUniformMatrix2fv(glGetUniformLocation(p, "turn"), 1, GL_FALSE, turn);
        glUniform4f(glGetUniformLocation(p, "tint"), 1 - i / 20.0f, i / 20.0f, 0.5f, 1);
        glUniformBlockBinding(p, glGetUniformBlockIndex(p, "Lights"), 0);
        for (int blended = 0; blended < 2; ++blended) {
            blended ? glEnable(GL_BLEND) : glDisable(GL_BLEND);
            glViewport(blended * kTile, i * kTile, kTile, kTile);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
    }
    std::vector<uint32_t> pixels(2 * kTile * kPrograms * kTile);
    glReadPixels(0, 0, 2 * kTile, kPrograms * kTile, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    std::string tiles;  // a hash of each program's
    for (int i = 0; i < kPrograms; ++i) {
        uint32_t hash = 2166136261u;
        for (int k = 0; k < 2 * kTile * kTile; ++k) hash = (hash ^ pixels[i * 2 * kTile * kTile + k]) * 16777619u;
        char text[12];
        snprintf(text, sizeof text, "%s%08x", i ? " " : "", hash);
        tiles += text;
    }
    size_t bytes = 0;
    if (FILE* f = kept.empty() ? fopen(path.c_str(), "wb") : nullptr) {
        for (const GLuint p : programs) {
            GLint length = 0;
            glGetProgramiv(p, GL_PROGRAM_BINARY_LENGTH, &length);
            std::vector<uint8_t> binary(length);
            uint32_t head[2] = {0, static_cast<uint32_t>(length)};
            GLsizei got = 0;
            glGetProgramBinary(p, length, &got, &head[0], binary.data());
            if (got != length || !length) RESULT("failed=binary of %d bytes, got %d", length, got);
            fwrite(head, sizeof head, 1, f);
            fwrite(binary.data(), 1, binary.size(), f);
            bytes += binary.size();
        }
        fclose(f);
    }
    if (const GLenum e = glGetError()) RESULT("failed=GL 0x%x", e);
    RESULT("loaded=%d/%zu", loaded, kept.size());
    RESULT("binaries=%zu", bytes);
    RESULT("tiles=%s", tiles.c_str());
}

void android_main(android_app* app) {
    run(std::string(app->activity->internalDataPath) + "/programs.bin");
    ANativeActivity_finish(app->activity);
    while (!app->destroyRequested) {
        int events;
        android_poll_source* source = nullptr;
        if (ALooper_pollOnce(-1, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0 && source) source->process(app, source);
    }
}
