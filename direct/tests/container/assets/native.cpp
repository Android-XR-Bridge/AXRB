// AAsset on the assets build_apps.py makes: byte p of every one is byte p of
// the numbers 0, 1, 2... as 32-bit integers.
#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>
#include <jni.h>
#include <unistd.h>

#include <cstdio>
#include <string>
#include <vector>

static bool numbers(const void* data, int64_t at, int64_t count) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (int64_t p = at; p < at + count; ++p)
        if (bytes[p - at] != static_cast<uint8_t>(p >> 2 >> 8 * (p & 3))) return false;
    return true;
}

#define CHECK(condition) \
    if (!(condition)) return std::string(name) + " line " + std::to_string(__LINE__)

static std::string good(AAssetManager* assets, const char* name, int64_t size, bool compressed) {
    AAsset* a = AAssetManager_open(assets, name, AASSET_MODE_RANDOM);
    CHECK(a);
    CHECK(AAsset_getLength(a) == size && AAsset_getLength64(a) == size && AAsset_getRemainingLength64(a) == size);
    std::vector<uint8_t> b(100000);
    CHECK(AAsset_read(a, b.data(), 16) == 16 && numbers(b.data(), 0, 16) && AAsset_getRemainingLength(a) == size - 16);
    CHECK(!AAsset_isAllocated(a) || size < 100000);
    CHECK(AAsset_seek(a, -10, SEEK_END) == size - 10 && AAsset_read(a, b.data(), 100) == 10 && numbers(b.data(), size - 10, 10));
    CHECK(AAsset_read(a, b.data(), 100) == 0 && AAsset_getRemainingLength64(a) == 0);
    CHECK(AAsset_seek64(a, 1, SEEK_CUR) == -1 && AAsset_seek64(a, -1, SEEK_SET) == -1 && AAsset_seek64(a, 0, SEEK_CUR) == size);
    CHECK(AAsset_seek64(a, 100, SEEK_SET) == 100 && AAsset_seek64(a, -50, SEEK_CUR) == 50);
    for (int64_t at = 50; at < size;) {
        const int got = AAsset_read(a, b.data(), b.size());
        CHECK(got == std::min<int64_t>(b.size(), size - at) && numbers(b.data(), at, got));
        at += got;
    }
    for (int i = 0; i < 300; ++i) {
        const int64_t at = (i * 7919LL * 104729) % (size - 100);
        CHECK(AAsset_seek64(a, at, SEEK_SET) == at && AAsset_read(a, b.data(), 100) == 100 && numbers(b.data(), at, 100));
    }
    const int64_t position = AAsset_seek64(a, 0, SEEK_CUR);
    const void* buffer = AAsset_getBuffer(a);
    CHECK(buffer && numbers(buffer, 0, size) && AAsset_getBuffer(a) == buffer && AAsset_seek64(a, 0, SEEK_CUR) == position);
    off64_t start = -1, length = -1;
    const int fd = AAsset_openFileDescriptor64(a, &start, &length);
    CHECK(compressed == (fd < 0));
    if (!compressed) CHECK(length == size && pread(fd, b.data(), 1000, start + 4000) == 1000 && numbers(b.data(), 4000, 1000));
    if (fd >= 0) close(fd);
    AAsset_close(a);
    return {};
}

// `readable` bytes are fine, and all of it is not.
static std::string damaged(AAssetManager* assets, const char* name, int64_t readable) {
    AAsset* a = AAssetManager_open(assets, name, AASSET_MODE_STREAMING);
    CHECK(a);
    std::vector<uint8_t> b(AAsset_getLength64(a));
    CHECK(AAsset_read(a, b.data(), readable) == readable && numbers(b.data(), 0, readable));
    int got;
    while ((got = AAsset_read(a, b.data(), 1000)) > 0) {}
    CHECK(got == -1);
    AAsset_seek(a, 0, SEEK_SET);
    CHECK(AAsset_read(a, b.data(), b.size()) == -1);
    AAsset_close(a);
    return {};
}

static std::string others(AAssetManager* assets) {
    const char* name = "others";
    CHECK(!AAssetManager_open(assets, "missing.bin", AASSET_MODE_UNKNOWN) && !AAssetManager_open(assets, "", AASSET_MODE_UNKNOWN));
    AAsset* a = AAssetManager_open(assets, "empty.bin", AASSET_MODE_BUFFER);
    CHECK(a);
    char byte;
    CHECK(AAsset_getLength(a) == 0 && AAsset_read(a, &byte, 1) == 0 && AAsset_seek(a, 0, SEEK_END) == 0);
    AAsset_close(a);
    return {};
}

extern "C" JNIEXPORT jstring JNICALL Java_axrb_test_assets_MainActivity_nativeTest(JNIEnv* env, jclass, jobject manager) {
    AAssetManager* assets = AAssetManager_fromJava(env, manager);
    std::string failed;
    for (const std::string& f : {good(assets, "stored.bin", 1200002, false), good(assets, "packed.bin", 1200002, true),
                                 good(assets, "small_stored.bin", 5001, false), good(assets, "small_packed.bin", 5001, true),
                                 damaged(assets, "crc_stored.bin", 1200001), damaged(assets, "crc_packed.bin", 1000000),
                                 damaged(assets, "cut.bin", 400000), damaged(assets, "small_crc.bin", 0), others(assets)})
        if (!f.empty()) failed += f + "; ";
    return env->NewStringUTF(failed.empty() ? "ok" : failed.c_str());
}
