// The views app's native half: libjnigraphics, files, threads and sockets as
// ordinary NDK code uses them.
#include <android/bitmap.h>
#include <android/choreographer.h>
#include <android/log.h>
#include <android/looper.h>
#include <arpa/inet.h>
#include <jni.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

extern "C" JNIEXPORT jint JNICALL Java_axrb_test_views_MainActivity_fillBitmap(JNIEnv* env, jclass, jobject bitmap, jint argb) {
    AndroidBitmapInfo info;
    if (AndroidBitmap_getInfo(env, bitmap, &info) != 0 || info.format != ANDROID_BITMAP_FORMAT_RGBA_8888) return -1;
    void* pixels = nullptr;
    if (AndroidBitmap_lockPixels(env, bitmap, &pixels) != 0) return -2;
    const uint32_t c = static_cast<uint32_t>(argb);
    const uint32_t rgba = (c & 0xff00ff00) | (c & 0xff) << 16 | (c >> 16 & 0xff);
    for (uint32_t y = 0; y < info.height; ++y)
        for (uint32_t x = 0; x < info.width; ++x) reinterpret_cast<uint32_t*>(static_cast<char*>(pixels) + y * info.stride)[x] = rgba;
    return AndroidBitmap_unlockPixels(env, bitmap) == 0 ? static_cast<jint>(info.width) : -3;
}

// Locked twice, as nested code does: both see the same memory.
extern "C" JNIEXPORT jint JNICALL Java_axrb_test_views_PixelCopies_changeBitmap(JNIEnv* env, jclass, jobject bitmap, jint seed) {
    AndroidBitmapInfo info;
    void *pixels = nullptr, *again = nullptr;
    if (AndroidBitmap_getInfo(env, bitmap, &info) != 0 || AndroidBitmap_lockPixels(env, bitmap, &pixels) != 0) return -1;
    if (AndroidBitmap_lockPixels(env, bitmap, &again) != 0 || again != pixels || AndroidBitmap_unlockPixels(env, bitmap) != 0) return -2;
    uint32_t hash = info.flags;
    const uint32_t size = info.stride / info.width;
    for (uint32_t i = 0; i < info.width * info.height; ++i) {
        uint64_t pixel = 0;
        memcpy(&pixel, static_cast<char*>(pixels) + i * size, size);
        hash = hash * 16777619u ^ static_cast<uint32_t>(pixel ^ pixel >> 32);
        if (i % 3 != 0) continue;
        pixel = seed ? hash : 0xff000000u;
        memcpy(static_cast<char*>(pixels) + i * size, &pixel, size);
    }
    return AndroidBitmap_unlockPixels(env, bitmap) == 0 ? static_cast<jint>(hash) : -3;
}

extern "C" JNIEXPORT jintArray JNICALL Java_axrb_test_views_BitmapConfigs_info(JNIEnv* env, jclass, jobject bitmap) {
    AndroidBitmapInfo info;
    if (AndroidBitmap_getInfo(env, bitmap, &info) != 0) return nullptr;
    const jint values[] = {static_cast<jint>(info.width), static_cast<jint>(info.height), static_cast<jint>(info.stride), info.format,
                           static_cast<jint>(info.flags)};
    jintArray out = env->NewIntArray(5);
    env->SetIntArrayRegion(out, 0, 5, values);
    return out;
}

extern "C" JNIEXPORT jbyteArray JNICALL Java_axrb_test_views_BitmapConfigs_exchange(JNIEnv* env, jclass, jobject bitmap, jbyteArray replacement) {
    AndroidBitmapInfo info;
    void* pixels = nullptr;
    if (AndroidBitmap_getInfo(env, bitmap, &info) != 0 || AndroidBitmap_lockPixels(env, bitmap, &pixels) != 0) return nullptr;
    const auto size = static_cast<jsize>(info.stride * info.height);
    jbyteArray out = env->NewByteArray(size);
    env->SetByteArrayRegion(out, 0, size, static_cast<const jbyte*>(pixels));
    if (replacement && env->GetArrayLength(replacement) <= size)
        env->GetByteArrayRegion(replacement, 0, env->GetArrayLength(replacement), static_cast<jbyte*>(pixels));
    return AndroidBitmap_unlockPixels(env, bitmap) == 0 ? out : nullptr;
}

extern "C" JNIEXPORT jstring JNICALL Java_axrb_test_views_BitmapReuse_reconfigureLocked(JNIEnv* env, jclass, jobject bitmap, jint width, jint height,
                                                                                       jobject config) {
    void *pixels = nullptr, *again = nullptr;
    const int locked = AndroidBitmap_lockPixels(env, bitmap, &pixels);
    jclass type = env->GetObjectClass(bitmap);
    env->CallVoidMethod(bitmap, env->GetMethodID(type, "reconfigure", "(IILandroid/graphics/Bitmap$Config;)V"), width, height, config);
    if (env->ExceptionCheck()) return nullptr;
    char results[64];
    const int second = AndroidBitmap_lockPixels(env, bitmap, &again);
    const int unlocked = AndroidBitmap_unlockPixels(env, bitmap);
    snprintf(results, sizeof results, "%d %d %d", locked, second, unlocked);
    return env->NewStringUTF(results);
}

// Native methods bound by name: two of one name, told apart by the parameters
// in the symbol, one whose name has an underscore, one no class declares.
extern "C" JNIEXPORT jint JNICALL Java_axrb_test_views_MainActivity_00024Names_pick__I(JNIEnv*, jclass, jint) { return 1; }
extern "C" JNIEXPORT jint JNICALL Java_axrb_test_views_MainActivity_00024Names_pick__Ljava_lang_String_2_3I(JNIEnv*, jclass, jstring, jintArray) { return 2; }
extern "C" JNIEXPORT jint JNICALL Java_axrb_test_views_MainActivity_00024Names_under_1score(JNIEnv*, jclass) { return 3; }
extern "C" JNIEXPORT jint JNICALL Java_axrb_test_views_MainActivity_00024Names_undeclared(JNIEnv*, jclass) { return 4; }

static std::string files(const std::string& directory) {
    const std::string path = directory + "/native.txt";
    FILE* f = fopen(path.c_str(), "w");
    if (!f) return "fopen";
    fprintf(f, "%d %s", 42, "native");
    fclose(f);
    int number = 0;
    char word[16] = {};
    f = fopen(path.c_str(), "r");
    if (!f || fscanf(f, "%d %15s", &number, word) != 2) return "fscanf";
    fclose(f);
    return number == 42 && !strcmp(word, "native") ? "" : "content";
}

static std::string threads() {
    std::atomic<int> sum{0};
    std::vector<std::thread> all;
    for (int i = 1; i <= 8; ++i) all.emplace_back([&sum, i] { sum += i; });
    for (auto& t : all) t.join();
    return sum == 36 ? "" : "threads";
}

static std::string sockets() {
    const int server = socket(AF_INET, SOCK_STREAM, 0), client = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof at;
    if (bind(server, reinterpret_cast<sockaddr*>(&at), sizeof at) || listen(server, 1) ||
        getsockname(server, reinterpret_cast<sockaddr*>(&at), &size))
        return "listen";
    if (connect(client, reinterpret_cast<sockaddr*>(&at), sizeof at)) return "connect";
    const int peer = accept(server, nullptr, nullptr);
    char buffer[5] = {};
    if (send(client, "pong", 4, 0) != 4 || recv(peer, buffer, 4, MSG_WAITALL) != 4) return "send";
    close(peer);
    close(client);
    close(server);
    return strcmp(buffer, "pong") ? "received" : "";
}

// The main thread's looper from native code, served by Java's message loop:
// a pipe another thread writes to, and three frames of the choreographer.
static int g_pipe[2];
static int g_frames = 0;

static int on_pipe(int fd, int events, void*) {
    char text[8] = {};
    const bool ok = read(fd, text, sizeof text) == 4 && events == ALOOPER_EVENT_INPUT;
    __android_log_print(ANDROID_LOG_INFO, "ContainerTest", "RESULT looper=%s", ok ? text : "wrong");
    close(g_pipe[0]);
    close(g_pipe[1]);
    return 0;  // done with it
}

static void on_frame(int64_t time, void* first) {
    if (++g_frames < 3) {
        AChoreographer_postFrameCallback64(AChoreographer_getInstance(), on_frame, first ? first : reinterpret_cast<void*>(time));
        return;
    }
    const long two = time - reinterpret_cast<long>(first);
    __android_log_print(ANDROID_LOG_INFO, "ContainerTest", "RESULT frames=%s", two > 20000000 && two < 500000000 ? "ok" : "wrong times");
}

extern "C" JNIEXPORT void JNICALL Java_axrb_test_views_MainActivity_watchLooper(JNIEnv*, jclass) {
    ALooper* looper = ALooper_forThread();
    if (!looper || pipe(g_pipe) || ALooper_addFd(looper, g_pipe[0], ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_pipe, nullptr) != 1) return;
    AChoreographer_postFrameCallback64(AChoreographer_getInstance(), on_frame, nullptr);
    std::thread([] {
        usleep(50000);
        write(g_pipe[1], "ping", 4);
    }).detach();
}

extern "C" JNIEXPORT jstring JNICALL Java_axrb_test_views_MainActivity_selfTest(JNIEnv* env, jclass, jstring directory) {
    const char* dir = env->GetStringUTFChars(directory, nullptr);
    std::string failed;
    for (const std::string& f : {files(dir), threads(), sockets()})
        if (!f.empty()) failed += f + " ";
    env->ReleaseStringUTFChars(directory, dir);
    __android_log_print(ANDROID_LOG_INFO, "ContainerTest", "native self test done");
    return env->NewStringUTF(failed.empty() ? "ok" : failed.c_str());
}
