// OpenGL ES buffer objects, whatever memory they are in: random sequences of
// filling, mapping, copying and drawing, many of them what makes the runtime
// change a buffer's usage hint (src/hle/gles_streams.h). Every byte is known
// here, so everything that comes back is compared at once: maps, copies and
// what is drawn, against the picture of a buffer that is never changed. The
// sums let test_container.py compare runs with and without the change.
#define EGL_EGLEXT_PROTOTYPES 1
#define GL_GLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl31.h>
#include <GLES2/gl2ext.h>
#include <android/log.h>
#include <android_native_app_glue.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#define RESULT(...) __android_log_print(ANDROID_LOG_INFO, "ContainerTest", "RESULT " __VA_ARGS__)

static EGLDisplay display;
static EGLConfig config;
static std::atomic<int> failures{0};
#define WANT(condition, ...)                                                                              \
    do {                                                                                                  \
        if (!(condition) && failures++ < 20) RESULT("failed=%s (line %d) seed %u step %d", #condition, __LINE__, seed, step); \
    } while (0)

struct Context {
    EGLContext context;
    EGLSurface surface;
    explicit Context(EGLContext shared) {
        const EGLint attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE}, size[] = {EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE};
        context = eglCreateContext(display, config, shared, attributes);
        surface = eglCreatePbufferSurface(display, config, size);
    }
    ~Context() {
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(display, surface);
        eglDestroyContext(display, context);
    }
    void use() const { eglMakeCurrent(display, surface, surface, context); }
};

static GLuint program(const char* vertex, const char* fragment, const char* captured = nullptr) {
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
    if (captured) glTransformFeedbackVaryings(p, 1, &captured, GL_INTERLEAVED_ATTRIBS);
    glLinkProgram(p);
    return p;
}

class Sequence {
public:
    Sequence(unsigned s) : seed(s), random_(s * 2654435761u + 1) {
        glDisable(GL_DITHER);
        const char* const colour = "#version 300 es\nprecision highp float; flat in vec4 c; out vec4 o; void main() { o = c; }";
        // A point per four bytes: two say where it is and all of them its colour.
        points_ = program("#version 300 es\nlayout(location = 0) in uvec4 a; flat out vec4 c;"
                          "void main() { gl_Position = vec4((vec2(a.xy & 63u) + 0.5) / 32.0 - 1.0, 0, 1); gl_PointSize = 1.0; c = vec4(a) / 255.0; }", colour);
        // The same with three bytes of each vertex, which many GPUs cannot read from a buffer.
        three_ = program("#version 300 es\nlayout(location = 0) in uvec3 a; flat out vec4 c;"
                         "void main() { gl_Position = vec4((vec2(a.xy & 63u) + 0.5) / 32.0 - 1.0, 0, 1); gl_PointSize = 1.0; c = vec4(a, 255) / 255.0; }", colour);
        capture_ = program("#version 300 es\nuniform uint k; flat out uint v; void main() { v = uint(gl_VertexID) * k + 7u; gl_Position = vec4(0, 0, 0, 1); }",
                           "#version 300 es\nprecision mediump float; void main() {}", "v");
        for (Buffer& b : buffers_) make(b);
        glGenBuffers(1, &fixed_);
    }
    ~Sequence() {
        for (Buffer& b : buffers_) glDeleteBuffers(1, &b.name);
        glDeleteBuffers(1, &fixed_);
        for (GLuint p : {points_, three_, capture_}) glDeleteProgram(p);
        WANT(glGetError() == 0);
    }

    void run(int steps) {
        for (step = 0; step < steps; ++step) {
            Buffer& b = buffers_[pick(std::size(buffers_))];
            switch (pick(16)) {
                case 0: case 1: case 2: case 3: stream(b, false); break;
                case 4: stream(b, true); break;
                case 5: fill(b); break;
                case 6: part(b); break;
                case 7: map_part(b, pick(3)); break;
                case 8: read(b); break;
                case 9: copy(b); break;
                case 10: feedback(b); break;
                case 11: pixels(b); break;
                case 12: glDeleteBuffers(1, &b.name), make(b); break;
                case 13: storage(b); break;
                case 14: usage(b); break;
                default: draw(b); break;
            }
            const GLenum error = glGetError();
            WANT(!error);
        }
        for (Buffer& b : buffers_) read(b);
    }
    uint64_t sum() const { return sum_; }

private:
    struct Buffer {
        GLuint name = 0;
        GLint usage = GL_STATIC_DRAW;
        bool immutable = false;
        std::vector<uint8_t> bytes;
    };

    uint32_t next() { return random_ ^= random_ << 13, random_ ^= random_ >> 17, random_ ^= random_ << 5; }
    int pick(size_t n) { return static_cast<int>((next() >> 8) % n); }
    void add(const void* p, size_t n) {
        for (size_t i = 0; i < n; ++i) sum_ = (sum_ ^ static_cast<const uint8_t*>(p)[i]) * 0x100000001b3;
    }
    std::vector<uint8_t> noise(size_t n) {
        std::vector<uint8_t> out(n);
        for (size_t i = 0; i < n; ++i) out[i] = static_cast<uint8_t>(next() >> 9);
        return out;
    }
    GLenum target() { return pick(4) ? GL_ARRAY_BUFFER : GL_ELEMENT_ARRAY_BUFFER; }
    size_t size() { return 4 * (1 + pick(pick(8) ? 1000 : 60000)); }
    void make(Buffer& b) {
        glGenBuffers(1, &b.name);
        b.immutable = false;
        fill(b);
    }
    void changeable(Buffer& b) {
        if (b.immutable) glDeleteBuffers(1, &b.name), make(b);
    }

    void fill(Buffer& b) {
        if (b.immutable) return;
        static const GLenum usages[] = {GL_STATIC_DRAW, GL_DYNAMIC_DRAW, GL_STREAM_DRAW, GL_STATIC_READ, GL_DYNAMIC_COPY};
        const GLenum t = target();
        b.usage = usages[pick(5)], b.bytes = noise(size());
        glBindBuffer(t, b.name);
        glBufferData(t, b.bytes.size(), b.bytes.data(), b.usage);
    }
    // What cocos2d-x does for every batch, with every way to say so.
    void stream(Buffer& b, bool other_usage) {
        changeable(b);
        const GLenum t = target();
        const int times = 4 + pick(20), way = pick(6);
        size_t n = size();
        glBindBuffer(t, b.name);
        b.usage = other_usage ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW;
        for (int i = 0; i < times; ++i) {
            if (!pick(4)) n = size();
            b.bytes = noise(n);
            glBufferData(t, n, nullptr, b.usage);
            static const GLbitfield accesses[] = {0, GL_MAP_INVALIDATE_BUFFER_BIT, GL_MAP_INVALIDATE_RANGE_BIT, GL_MAP_UNSYNCHRONIZED_BIT, 0};
            if (way == 5) {  // piece by piece
                for (size_t at = 0; at < n; at += n / 4 + 4) write(t, b, at, std::min(n - at, n / 4 + 4), GL_MAP_UNSYNCHRONIZED_BIT);
            } else if (way) {
                write(t, b, 0, n, accesses[way]);
            } else if (void* p = glMapBufferOES(t, GL_WRITE_ONLY_OES)) {
                memcpy(p, b.bytes.data(), n);
                WANT(glUnmapBufferOES(t));
            } else {
                WANT(!"glMapBufferOES");
            }
            if (pick(4)) draw(b), glBindBuffer(t, b.name);
        }
        if (pick(2)) usage(b);
    }
    void write(GLenum t, const Buffer& b, size_t at, size_t n, GLbitfield flags) {
        void* p = pick(2) ? glMapBufferRange(t, at, n, GL_MAP_WRITE_BIT | flags) : glMapBufferRangeEXT(t, at, n, GL_MAP_WRITE_BIT | flags);
        WANT(p);
        if (!p) return;
        memcpy(p, b.bytes.data() + at, n);
        WANT(glUnmapBuffer(t));
    }
    std::pair<size_t, size_t> range(const Buffer& b) {
        const size_t at = pick(b.bytes.size());
        return {at, 1 + pick(b.bytes.size() - at)};
    }
    void part(Buffer& b) {
        if (b.immutable) return;
        const GLenum t = target();
        const auto [at, n] = range(b);
        const std::vector<uint8_t> data = noise(n);
        std::copy(data.begin(), data.end(), b.bytes.begin() + at);
        glBindBuffer(t, b.name);
        glBufferSubData(t, at, n, data.data());
    }
    void map_part(Buffer& b, int times) {
        const GLenum t = target();
        glBindBuffer(t, b.name);
        for (int i = 0; i <= times; ++i) {
            const auto [at, n] = range(b);
            const std::vector<uint8_t> data = noise(n);
            if (pick(3)) {
                std::copy(data.begin(), data.end(), b.bytes.begin() + at);
                write(t, b, at, n, pick(2) ? GL_MAP_INVALIDATE_RANGE_BIT : 0);
            } else if (auto* p = static_cast<uint8_t*>(glMapBufferRange(t, at, n, GL_MAP_READ_BIT | GL_MAP_WRITE_BIT))) {
                WANT(!memcmp(p, b.bytes.data() + at, n));
                memcpy(p, data.data(), n);
                std::copy(data.begin(), data.end(), b.bytes.begin() + at);
                WANT(glUnmapBuffer(t));
            }
            if (pick(2)) draw(b), glBindBuffer(t, b.name);
        }
    }
    void read(const Buffer& b) {
        const GLenum t = pick(2) ? GL_ARRAY_BUFFER : GL_COPY_READ_BUFFER;
        glBindBuffer(t, b.name);
        const void* p = glMapBufferRange(t, 0, b.bytes.size(), GL_MAP_READ_BIT);
        WANT(p);
        if (!p) return;
        WANT(!memcmp(p, b.bytes.data(), b.bytes.size()));
        add(p, b.bytes.size());
        glUnmapBuffer(t);
    }
    void copy(Buffer& b) {
        const Buffer& from = buffers_[pick(std::size(buffers_))];
        if (&from == &b || b.immutable) return;
        const size_t n = 1 + pick(std::min(b.bytes.size(), from.bytes.size())), to = pick(b.bytes.size() - n + 1), at = pick(from.bytes.size() - n + 1);
        glBindBuffer(GL_COPY_READ_BUFFER, from.name);
        glBindBuffer(GL_COPY_WRITE_BUFFER, b.name);
        glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, at, to, n);
        std::copy(from.bytes.begin() + at, from.bytes.begin() + at + n, b.bytes.begin() + to);
    }
    // The GPU writes into the buffer.
    void feedback(Buffer& b) {
        const uint32_t k = next(), n = static_cast<uint32_t>(b.bytes.size() / 4);
        if (b.immutable) return;
        glUseProgram(capture_);
        glUniform1ui(glGetUniformLocation(capture_, "k"), k);
        glDisableVertexAttribArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, b.name);
        glEnable(GL_RASTERIZER_DISCARD);
        glBeginTransformFeedback(GL_POINTS);
        glDrawArrays(GL_POINTS, 0, n);
        glEndTransformFeedback();
        glDisable(GL_RASTERIZER_DISCARD);
        glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, 0);
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t v = i * k + 7;
            memcpy(&b.bytes[size_t{4} * i], &v, 4);
        }
    }
    // The buffer as the source of a texture, and of glReadPixels.
    void pixels(Buffer& b) {
        const int height = std::min<int>(b.bytes.size() / 256, 64);
        if (!height) return;
        GLuint texture, frame;
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 64, height);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, b.name);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 64, height, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        glGenFramebuffers(1, &frame);
        glBindFramebuffer(GL_FRAMEBUFFER, frame);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        std::vector<uint8_t> seen(size_t{256} * height);
        glReadPixels(0, 0, 64, height, GL_RGBA, GL_UNSIGNED_BYTE, seen.data());
        WANT(!memcmp(seen.data(), b.bytes.data(), seen.size()));
        add(seen.data(), seen.size());
        if (!b.immutable) {
            const size_t at = 4 * pick((b.bytes.size() - seen.size()) / 4 + 1);
            glBindBuffer(GL_PIXEL_PACK_BUFFER, b.name);
            glReadPixels(0, 0, 64, height, GL_RGBA, GL_UNSIGNED_BYTE, reinterpret_cast<void*>(at));
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
            std::copy(seen.begin(), seen.end(), b.bytes.begin() + at);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &frame);
        glDeleteTextures(1, &texture);
    }
    void storage(Buffer& b) {
        if (b.immutable) return;
        const GLenum t = target();
        b.bytes = noise(size()), b.immutable = true, b.usage = GL_DYNAMIC_DRAW;
        glBindBuffer(t, b.name);
        glBufferStorageEXT(t, b.bytes.size(), b.bytes.data(), GL_MAP_READ_BIT | GL_MAP_WRITE_BIT);
        usage(b);
    }
    void usage(const Buffer& b) {
        const GLenum t = pick(2) ? target() : GL_COPY_WRITE_BUFFER;
        GLint got = 0, bytes = 0, mapped = 1;
        GLint64 wide = 0;
        glBindBuffer(t, b.name);
        if (b.immutable) {
            got = wide = b.usage;  // ANGLE's assertions end the process when asked for it
        } else {
            glGetBufferParameteriv(t, GL_BUFFER_USAGE, &got);
            glGetBufferParameteri64v(t, GL_BUFFER_USAGE, &wide);
        }
        glGetBufferParameteriv(t, GL_BUFFER_SIZE, &bytes);
        glGetBufferParameteriv(t, GL_BUFFER_MAPPED, &mapped);
        WANT(got == b.usage);
        WANT(wide == b.usage);
        WANT(bytes == static_cast<GLint>(b.bytes.size()));
        WANT(!mapped);
    }

    std::vector<uint32_t> picture(GLuint name, size_t n, int way) {
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        glEnableVertexAttribArray(0);
        const int points = static_cast<int>(std::min<size_t>(n / 4, 4096));
        if (way == 0) {
            glUseProgram(points_);
            glBindBuffer(GL_ARRAY_BUFFER, name);
            glVertexAttribIPointer(0, 4, GL_UNSIGNED_BYTE, 4, nullptr);
            glDrawArrays(GL_POINTS, 0, points);
        } else if (way == 1) {
            glUseProgram(three_);
            glBindBuffer(GL_ARRAY_BUFFER, name);
            glVertexAttribIPointer(0, 3, GL_UNSIGNED_BYTE, 3, nullptr);
            glDrawArrays(GL_POINTS, 0, points);
        } else {  // indices, bytes and wider
            static const std::vector<uint8_t> all = [] {
                std::vector<uint8_t> out(size_t{4} * 65536);
                for (uint32_t i = 0; i < 65536; ++i) {
                    const uint32_t v = i * 2654435761u;
                    memcpy(&out[size_t{4} * i], &v, 4);
                }
                return out;
            }();
            glUseProgram(points_);
            glBindBuffer(GL_ARRAY_BUFFER, fixed_);
            glBufferData(GL_ARRAY_BUFFER, all.size(), all.data(), GL_STATIC_DRAW);
            glVertexAttribIPointer(0, 4, GL_UNSIGNED_BYTE, 4, nullptr);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, name);
            glDrawElements(GL_POINTS, points, way == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE, nullptr);
        }
        std::vector<uint32_t> out(64 * 64);
        glReadPixels(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
        return out;
    }
    void draw(const Buffer& b) {
        const int way = pick(pick(3) ? 2 : 4);
        const std::vector<uint32_t> seen = picture(b.name, b.bytes.size(), way);
        GLuint reference;
        glGenBuffers(1, &reference);
        glBindBuffer(GL_COPY_WRITE_BUFFER, reference);
        glBufferData(GL_COPY_WRITE_BUFFER, b.bytes.size(), b.bytes.data(), GL_STATIC_DRAW);
        WANT(seen == picture(reference, b.bytes.size(), way));
        glDeleteBuffers(1, &reference);
        add(seen.data(), seen.size() * 4);
    }

    unsigned seed;
    int step = -1;
    uint32_t random_;
    uint64_t sum_ = 0xcbf29ce484222325;
    GLuint points_, three_, capture_, fixed_;
    Buffer buffers_[4];
};

// A buffer that one context streams, seen from others.
static void shared(const Context& one, const Context& two, const Context& stranger) {
    const unsigned seed = 0;
    int step = 0;
    const auto usage = [] {
        GLint u = 0;
        glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_USAGE, &u);
        return u;
    };
    const auto stream = [&](char value) {
        for (step = 0; step < 30; ++step) {
            glBufferData(GL_ARRAY_BUFFER, 4096, nullptr, GL_STATIC_DRAW);
            void* p = glMapBufferRange(GL_ARRAY_BUFFER, 0, 4096, GL_MAP_WRITE_BIT);
            if (p) memset(p, value, 4096);
            WANT(p && glUnmapBuffer(GL_ARRAY_BUFFER));
        }
    };
    GLuint name, strange;
    one.use();
    glGenBuffers(1, &name);
    glBindBuffer(GL_ARRAY_BUFFER, name);
    stream(1);
    WANT(usage() == GL_STATIC_DRAW);
    glFinish();

    two.use();
    glBindBuffer(GL_ARRAY_BUFFER, name);
    WANT(usage() == GL_STATIC_DRAW);
    const char* p = static_cast<const char*>(glMapBufferRange(GL_ARRAY_BUFFER, 0, 4096, GL_MAP_READ_BIT));
    WANT(p && p[0] == 1 && p[4095] == 1);
    glUnmapBuffer(GL_ARRAY_BUFFER);

    stranger.use();
    do glGenBuffers(1, &strange); while (strange < name);
    glBindBuffer(GL_ARRAY_BUFFER, name);
    glBufferData(GL_ARRAY_BUFFER, 4096, nullptr, GL_DYNAMIC_DRAW);
    WANT(usage() == GL_DYNAMIC_DRAW);  // its own buffer of the same name

    two.use();
    glBufferData(GL_ARRAY_BUFFER, 4096, nullptr, GL_DYNAMIC_DRAW);
    one.use();
    glBindBuffer(GL_ARRAY_BUFFER, name);
    WANT(usage() == GL_DYNAMIC_DRAW);
    stream(2);
    WANT(usage() == GL_STATIC_DRAW);
    glDeleteBuffers(1, &name);
    glBindBuffer(GL_ARRAY_BUFFER, name);  // the name again: a new buffer
    glBufferData(GL_ARRAY_BUFFER, 4096, nullptr, GL_DYNAMIC_DRAW);
    WANT(usage() == GL_DYNAMIC_DRAW);
    WANT(glGetError() == 0);
}

static void run() {
    display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(display, nullptr, nullptr);
    const EGLint wanted[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                             EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLint n = 0;
    eglChooseConfig(display, wanted, &config, 1, &n);
    if (!n) {
        RESULT("failed=config");
        return;
    }
    std::vector<uint64_t> sums(3);
    {
        const Context one(EGL_NO_CONTEXT), two(one.context), stranger(EGL_NO_CONTEXT);
        one.use();
        RESULT("renderer=%s", reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
        shared(one, two, stranger);
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        const Context* const contexts[] = {&one, &two, &stranger};
        const auto sequence = [&](int t) {
            contexts[t]->use();
            {
                Sequence s(1 + t);
                s.run(150);
                sums[t] = s.sum();
            }
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        };
        // Two threads that share objects. The third context comes after them: ANGLE before
        // 2.1.25992 does not bear textures of contexts that share nothing on two threads.
        std::thread first(sequence, 0), second(sequence, 1);
        first.join();
        second.join();
        sequence(2);
    }
    for (const uint64_t sum : sums) RESULT("sum=%016llx", static_cast<unsigned long long>(sum));
    RESULT("done=true");
}

void android_main(android_app* app) {
    run();
    ANativeActivity_finish(app->activity);
    while (!app->destroyRequested) {
        android_poll_source* source = nullptr;
        if (ALooper_pollOnce(-1, nullptr, nullptr, reinterpret_cast<void**>(&source)) >= 0 && source) source->process(app, source);
    }
}
