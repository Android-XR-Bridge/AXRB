// ETC2 and EAC textures in OpenGL ES: every format, and the ways blocks reach a
// texture. Each result is the colours of a texture's quarters, which
// test_container.py knows; of random blocks, a sum over all pixels.
#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <GLES3/gl31.h>
#include <GLES2/gl2ext.h>
#include <android/log.h>
#include <android_native_app_glue.h>
#include <string.h>

#include <random>
#include <string>
#include <thread>
#include <vector>

#define RESULT(...) __android_log_print(ANDROID_LOG_INFO, "ContainerTest", "RESULT " __VA_ARGS__)
#define GL_CHECK()                                                                                       \
    do {                                                                                                 \
        if (const GLenum e_ = glGetError()) RESULT("failed=GL 0x%x (line %d)", e_, __LINE__);             \
    } while (0)

using Blocks = std::vector<uint8_t>;
constexpr int kSide = 32;

// One colour in all 16 pixels (the "differential" mode without a difference).
static void colour_block(uint8_t* o, const uint8_t* c, bool opaque) {
    for (int i = 0; i < 3; ++i) o[i] = c[i] & 0xf8;
    o[3] = opaque ? 2 : 0;
    memset(o + 4, opaque ? 0 : 0xff, 2);  // without "opaque" pixels of index 2 are holes
    memset(o + 6, 0, 2);
}
// One value, of alpha or of a channel.
static void value_block(uint8_t* o, uint8_t v) {
    o[0] = v;
    o[1] = 0x1d;  // times 1, a table with 0
    const uint64_t indices = 0x924924924924;  // 4 for each pixel
    for (int i = 0; i < 6; ++i) o[2 + i] = uint8_t(indices >> (40 - 8 * i));
}
static size_t block_bytes(GLenum f) {
    return f == GL_COMPRESSED_RGBA8_ETC2_EAC || f == GL_COMPRESSED_SRGB8_ALPHA8_ETC2_EAC || f == GL_COMPRESSED_RG11_EAC || f == GL_COMPRESSED_SIGNED_RG11_EAC ? 16 : 8;
}
static const uint8_t kColours[4][4] = {{255, 0, 0, 255}, {0, 255, 0, 200}, {0, 0, 255, 100}, {255, 255, 0, 0}};

// A picture with the four colours in its quarters, the first one `turn`.
static Blocks picture(GLenum f, int side, int turn) {
    const int n = (side + 3) / 4;
    const size_t bytes = block_bytes(f);
    Blocks out(n * n * bytes);
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            uint8_t* o = &out[(y * n + x) * bytes];
            const uint8_t* c = kColours[((y >= n / 2) * 2 + (x >= n / 2) + turn) & 3];
            const bool one_bit = f == GL_COMPRESSED_RGB8_PUNCHTHROUGH_ALPHA1_ETC2 || f == GL_COMPRESSED_SRGB8_PUNCHTHROUGH_ALPHA1_ETC2;
            switch (f) {
                case GL_COMPRESSED_R11_EAC: value_block(o, c[0]); break;
                case GL_COMPRESSED_SIGNED_R11_EAC: value_block(o, c[0] >> 1); break;
                case GL_COMPRESSED_RG11_EAC: value_block(o, c[0]), value_block(o + 8, c[1]); break;
                case GL_COMPRESSED_SIGNED_RG11_EAC: value_block(o, c[0] >> 1), value_block(o + 8, c[1] >> 1); break;
                case GL_COMPRESSED_RGBA8_ETC2_EAC:
                case GL_COMPRESSED_SRGB8_ALPHA8_ETC2_EAC: value_block(o, c[3]), colour_block(o + 8, c, true); break;
                default: colour_block(o, c, !one_bit || c[3] >= 128);
            }
        }
    return out;
}

// --- the picture a texture gives --------------------------------------------------

static GLuint program(const char* stage, GLenum type) {
    const GLuint p = glCreateProgram();
    const char* whole = "#version 310 es\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0, 1); }";
    for (auto [t, text] : {std::pair{GLenum(GL_VERTEX_SHADER), whole}, std::pair{type, stage}}) {
        if (type == GL_COMPUTE_SHADER && t != type) continue;
        const GLuint s = glCreateShader(t);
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
static void show(const std::string& name, GLuint texture, GLenum target = GL_TEXTURE_2D, int level = 0) {
    const char* const head = "#version 310 es\nprecision highp float; precision highp sampler2DArray; uniform float level; out vec4 c;";
    static const GLuint programs[] = {
        program((std::string(head) + "uniform sampler2D t; void main() { c = textureLod(t, gl_FragCoord.xy / 16.0, level); }").c_str(), GL_FRAGMENT_SHADER),
        program((std::string(head) + "uniform sampler2DArray t; void main() { c = textureLod(t, vec3(gl_FragCoord.xy / 16.0, 2), level); }").c_str(), GL_FRAGMENT_SHADER),
        program((std::string(head) + "uniform samplerCube t; void main() { vec2 p = gl_FragCoord.xy / 8.0 - 1.0; c = textureLod(t, vec3(p.x, -1, -p.y), level); }").c_str(), GL_FRAGMENT_SHADER)};
    const GLuint p = programs[target == GL_TEXTURE_2D ? 0 : target == GL_TEXTURE_2D_ARRAY ? 1 : 2];
    glUseProgram(p);
    glUniform1f(glGetUniformLocation(p, "level"), float(level));
    glBindTexture(target, texture);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    uint8_t pixels[16][16][4];
    glReadPixels(0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    std::string seen;
    for (int i = 0; i < 4; ++i) {
        const uint8_t* q = pixels[i & 2 ? 12 : 4][i & 1 ? 12 : 4];
        char text[40];
        snprintf(text, sizeof text, "%s%d,%d,%d,%d", i ? " " : "", q[0], q[1], q[2], q[3]);
        seen += text;
    }
    RESULT("%s=%s", name.c_str(), seen.c_str());
    if (const GLenum e = glGetError()) RESULT("failed=GL 0x%x (%s)", e, name.c_str());
}

static GLuint texture(GLenum f, int levels = 1, GLenum target = GL_TEXTURE_2D) {
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(target, t);
    if (target == GL_TEXTURE_2D_ARRAY) glTexStorage3D(target, levels, f, kSide, kSide, 3);
    else glTexStorage2D(target, levels, f, kSide, kSide);
    return t;
}
static void upload(GLenum f, const void* data, int level = 0, int side = kSide, int x = 0, int y = 0, GLenum target = GL_TEXTURE_2D) {
    const GLsizei size = GLsizei((side + 3) / 4 * ((side + 3) / 4) * block_bytes(f));
    glCompressedTexSubImage2D(target, level, x, y, side, side, f, size, data);
}

// --- the cases ------------------------------------------------------------------------

static constexpr GLenum kRgb = GL_COMPRESSED_RGB8_ETC2, kRgba = GL_COMPRESSED_RGBA8_ETC2_EAC;

static const std::pair<const char*, GLenum> kFormats[] = {
    {"rgb", kRgb}, {"rgba", kRgba}, {"a1", GL_COMPRESSED_RGB8_PUNCHTHROUGH_ALPHA1_ETC2}, {"r11", GL_COMPRESSED_R11_EAC}, {"rg11", GL_COMPRESSED_RG11_EAC},
    {"srgb", GL_COMPRESSED_SRGB8_ETC2}, {"srgba", GL_COMPRESSED_SRGB8_ALPHA8_ETC2_EAC}, {"sa1", GL_COMPRESSED_SRGB8_PUNCHTHROUGH_ALPHA1_ETC2},
    {"signed_r11", GL_COMPRESSED_SIGNED_R11_EAC}, {"signed_rg11", GL_COMPRESSED_SIGNED_RG11_EAC}};

static void formats() {
    for (const auto& [name, f] : kFormats) {
        const GLuint t = texture(f, 3);
        for (int level = 0; level < 3; ++level) upload(f, picture(f, kSide >> level, level).data(), level, kSide >> level);
        for (int level = 0; level < 3; ++level) show(name + std::string("_") + std::to_string(level), t, GL_TEXTURE_2D, level);
        glDeleteTextures(1, &t);
    }
}

// 1024 random blocks of each format, every pixel.
static void random_blocks() {
    constexpr int kWide = 128;
    GLuint target = 0, frame = 0;
    glGenTextures(1, &target);
    glBindTexture(GL_TEXTURE_2D, target);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, kWide, kWide);
    glGenFramebuffers(1, &frame);
    glBindFramebuffer(GL_FRAMEBUFFER, frame);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
    glViewport(0, 0, kWide, kWide);
    glUseProgram(program("#version 310 es\nprecision highp float; uniform highp sampler2D t; out vec4 c; void main() { c = texelFetch(t, ivec2(gl_FragCoord.xy), 0); }", GL_FRAGMENT_SHADER));
    std::mt19937 random(1);
    for (const auto& [name, f] : kFormats) {
        std::vector<uint32_t> blocks(kWide * kWide / 16 * block_bytes(f) / 4), pixels(kWide * kWide);
        for (uint32_t& word : blocks) word = random();
        GLuint t = 0;
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexStorage2D(GL_TEXTURE_2D, 1, f, kWide, kWide);
        upload(f, blocks.data(), 0, kWide);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glReadPixels(0, 0, kWide, kWide, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        uint64_t sum = 0;
        for (uint32_t p : pixels) sum = (sum ^ p) * 1099511628211ull;
        RESULT("random_%s=%016llx", name, (unsigned long long)sum);
        glDeleteTextures(1, &t);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &frame);
    glDeleteTextures(1, &target);
    glViewport(0, 0, 16, 16);
    GL_CHECK();
}

static void shapes() {
    // A level at a time, and another picture after the first was drawn.
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    for (int turn = 0; turn < 2; ++turn) {
        const Blocks b = picture(kRgba, kSide, turn);
        glCompressedTexImage2D(GL_TEXTURE_2D, 0, kRgba, kSide, kSide, 0, GLsizei(b.size()), b.data());
        show(turn ? "image_again" : "image", t);
    }
    GLuint copy = texture(kRgba);
    if (const auto f = reinterpret_cast<PFNGLCOPYIMAGESUBDATAEXTPROC>(eglGetProcAddress("glCopyImageSubDataEXT"))) {
        f(t, GL_TEXTURE_2D, 0, 0, 0, 0, copy, GL_TEXTURE_2D, 0, 0, 0, 0, kSide, kSide, 1);
        // The blocks themselves, to and from a texture of integers.
        GL_CHECK();
        GLuint integers = 0;
        glGenTextures(1, &integers);
        glBindTexture(GL_TEXTURE_2D, integers);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32UI, kSide / 4, kSide / 4);
        glBindTexture(GL_TEXTURE_2D, t);
        f(t, GL_TEXTURE_2D, 0, 0, 0, 0, integers, GL_TEXTURE_2D, 0, 0, 0, 0, kSide, kSide, 1);
        const GLenum from = glGetError();
        f(integers, GL_TEXTURE_2D, 0, 0, 0, 0, copy, GL_TEXTURE_2D, 0, 0, 0, 0, kSide / 4, kSide / 4, 1);
        const GLenum to = glGetError();
        GLint bound = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        RESULT("copy_of_integers=%x %x %s", from, to, GLuint(bound) == t ? "bound" : "other");
        glDeleteTextures(1, &integers);
    }
    show("copied", copy);
    // The last quarter becomes red.
    t = texture(kRgb);
    upload(kRgb, picture(kRgb, kSide, 0).data());
    show("whole", t);
    Blocks red(16 * 8);
    for (int i = 0; i < 16; ++i) colour_block(&red[i * 8], kColours[0], true);
    upload(kRgb, red.data(), 0, 16, 16, 16);
    show("part", t);
    t = texture(kRgba, 1, GL_TEXTURE_2D_ARRAY);
    for (int layer = 0; layer < 3; ++layer) {
        const Blocks b = picture(kRgba, kSide, layer);
        glCompressedTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, layer, kSide, kSide, 1, kRgba, GLsizei(b.size()), b.data());
    }
    show("layer_2", t, GL_TEXTURE_2D_ARRAY);
    t = texture(kRgb, 1, GL_TEXTURE_CUBE_MAP);
    for (int face = 0; face < 6; ++face) upload(kRgb, picture(kRgb, kSide, face).data(), 0, kSide, 0, 0, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face);
    show("face_3", t, GL_TEXTURE_CUBE_MAP);
    GL_CHECK();
}

// Blocks in a pixel buffer object, some of them written by the GPU in the same
// frame as the upload.
static void buffers() {
    const Blocks a = picture(kRgba, kSide, 0), b = picture(kRgba, kSide, 1);
    const auto size = GLsizeiptr(a.size());
    GLuint p[4];
    glGenBuffers(4, p);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, p[0]);
    glBufferData(GL_PIXEL_UNPACK_BUFFER, 64 * size, nullptr, GL_STATIC_DRAW);
    glBufferSubData(GL_PIXEL_UNPACK_BUFFER, 16, size, a.data());
    const GLuint first = texture(kRgba);
    upload(kRgba, reinterpret_cast<void*>(16));
    glFlush();
    glBufferSubData(GL_PIXEL_UNPACK_BUFFER, 16, size, b.data());
    const GLuint second = texture(kRgba);
    upload(kRgba, reinterpret_cast<void*>(16));
    show("buffer", first);
    show("buffer_rewritten", second);

    glUseProgram(program("#version 310 es\nlayout(local_size_x = 4) in; layout(std430, binding = 0) readonly buffer A { uint a[]; }; layout(std430, binding = 1) writeonly buffer B { uint b[]; };"
                         "void main() { b[gl_GlobalInvocationID.x] = a[gl_GlobalInvocationID.x]; }", GL_COMPUTE_SHADER));
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, p[1]);
    glBufferData(GL_SHADER_STORAGE_BUFFER, size, b.data(), GL_STATIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, p[2]);
    glBufferData(GL_SHADER_STORAGE_BUFFER, size, a.data(), GL_DYNAMIC_COPY);
    glDispatchCompute(GLuint(size / 16), 1, 1);
    glMemoryBarrier(GL_ALL_BARRIER_BITS);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, p[2]);
    const GLuint computed = texture(kRgba);
    upload(kRgba, nullptr);
    show("buffer_computed", computed);

    // One that may not be read.
    if (const auto storage = reinterpret_cast<PFNGLBUFFERSTORAGEEXTPROC>(eglGetProcAddress("glBufferStorageEXT"))) {
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, p[3]);
        storage(GL_PIXEL_UNPACK_BUFFER, size, a.data(), GL_DYNAMIC_STORAGE_BIT_EXT);
        glBindBuffer(GL_COPY_READ_BUFFER, p[1]);
        glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_PIXEL_UNPACK_BUFFER, 0, 0, size);
        const GLuint t = texture(kRgba);
        upload(kRgba, nullptr);
        show("buffer_unreadable", t);
    }
    // Errors stay errors, and the buffer stays bound and unmapped.
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, p[2]);
    upload(kRgba, reinterpret_cast<void*>(16));
    GLenum errors[2] = {glGetError(), 0};
    glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kSide, kSide, kRgba, 100, nullptr);
    errors[1] = glGetError();
    GLint bound = 0, mapped = 1;
    glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &bound);
    glGetBufferParameteriv(GL_PIXEL_UNPACK_BUFFER, GL_BUFFER_MAPPED, &mapped);
    RESULT("buffer_errors=%x %x %s %d", errors[0], errors[1], GLuint(bound) == p[2] ? "bound" : "other", mapped);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    glDeleteBuffers(4, p);
}

// Many at once, deleted before the GPU has got to them; and from a second
// context on a thread of its own at the same time.
static void many(EGLDisplay display, EGLConfig config, EGLContext context) {
    std::vector<GLuint> theirs(200);
    std::thread other([&] {
        const EGLint attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE}, size[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
        const EGLContext mine = eglCreateContext(display, config, context, attributes);
        const EGLSurface surface = eglCreatePbufferSurface(display, config, size);
        if (!eglMakeCurrent(display, surface, surface, mine)) RESULT("failed=second context 0x%x", eglGetError());
        for (size_t i = 0; i < theirs.size(); ++i) {
            theirs[i] = texture(kRgb);
            upload(kRgb, picture(kRgb, kSide, int(i)).data());
            if (i % 50 == 0) glFlush();
        }
        glFinish();
        GL_CHECK();
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(display, surface);
        eglDestroyContext(display, mine);
    });
    for (int i = 0; i < 300; ++i) {
        const GLuint t = texture(kRgba, 3);
        for (int level = 0; level < 3; ++level) upload(kRgba, picture(kRgba, kSide >> level, i).data(), level, kSide >> level);
        if (i == 299) show("last_of_many", t, GL_TEXTURE_2D, 2);
        else if (i % 3 == 0) glDrawArrays(GL_TRIANGLES, 0, 3);
        glDeleteTextures(1, &t);
    }
    other.join();
    for (int i : {0, 77, 199}) show("other_thread_" + std::to_string(i), theirs[size_t(i)]);
    glDeleteTextures(GLsizei(theirs.size()), theirs.data());
}

static void run() {
    const EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(display, nullptr, nullptr);
    const EGLint wanted[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RED_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLConfig config = nullptr;
    EGLint count = 0;
    eglChooseConfig(display, wanted, &config, 1, &count);
    const EGLint attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE}, size[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
    const EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, attributes);
    const EGLSurface surface = eglCreatePbufferSurface(display, config, size);
    if (!eglMakeCurrent(display, surface, surface, context)) {
        RESULT("failed=eglMakeCurrent 0x%x", eglGetError());
        return;
    }
    glViewport(0, 0, 16, 16);
    formats();
    random_blocks();
    shapes();
    buffers();
    many(display, config, context);
    GL_CHECK();
    // The context goes with uploads under way.
    for (int i = 0; i < 50; ++i) {
        texture(kRgba);
        upload(kRgba, picture(kRgba, kSide, i).data());
    }
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(display, context);
    eglDestroySurface(display, surface);
    RESULT("done=true");
}

void android_main(android_app* app) {
    run();
    while (!app->destroyRequested) {
        int events;
        android_poll_source* source = nullptr;
        if (ALooper_pollOnce(-1, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0 && source) source->process(app, source);
    }
}
