#include "java_stream.h"

#include "../jni_bridge.h"

#include <algorithm>

namespace axrb::hle {

namespace {

// Read from the engine's threads, which host_env() makes known to the JVM.
class JavaSource final : public media::ByteSource {
public:
    JavaSource(JNIEnv* env, jobject source, jmethodID read, jmethodID close, uint64_t size)
        : source_(env->NewGlobalRef(source)), read_(read), close_(close), size_(size) {}
    ~JavaSource() override {
        if (JNIEnv* env = jni::host_env()) {
            env->CallVoidMethod(source_, close_);
            if (env->ExceptionCheck()) env->ExceptionClear();
            env->DeleteGlobalRef(source_);
        }
    }

    uint64_t size() const override { return size_; }
    int64_t read(uint64_t at, void* to, uint64_t size) override {
        JNIEnv* env = jni::host_env();
        if (!env) return -1;
        uint64_t done = 0;
        while (done < size) {
            const jint want = static_cast<jint>(std::min<uint64_t>(size - done, 1u << 18));
            jbyteArray bytes = env->NewByteArray(want);
            const jint n = bytes ? env->CallIntMethod(source_, read_, static_cast<jlong>(at + done), bytes, jint{0}, want) : -1;
            const bool threw = env->ExceptionCheck();
            if (threw) {
                env->ExceptionDescribe();
                env->ExceptionClear();
            } else if (n > 0) {
                env->GetByteArrayRegion(bytes, 0, std::min(n, want), static_cast<jbyte*>(to) + done);
                done += static_cast<uint64_t>(std::min(n, want));
            }
            if (bytes) env->DeleteLocalRef(bytes);
            if (threw) return -1;
            if (n <= 0) break;
        }
        return static_cast<int64_t>(done);
    }

private:
    const jobject source_;
    const jmethodID read_, close_;
    const uint64_t size_;
};

}  // namespace

std::shared_ptr<media::ByteSource> java_stream(JNIEnv* env, jobject source) {
    if (!source) return nullptr;
    const jclass cls = env->GetObjectClass(source);
    const jmethodID size = env->GetMethodID(cls, "getSize", "()J"), read = env->GetMethodID(cls, "readAt", "(J[BII)I"), close = env->GetMethodID(cls, "close", "()V");
    if (!size || !read || !close) return nullptr;
    const jlong bytes = env->CallLongMethod(source, size);
    if (env->ExceptionCheck()) return nullptr;
    // -1 is a stream of unknown length; it ends where readAt says so.
    return std::make_shared<JavaSource>(env, source, read, close, bytes >= 0 ? static_cast<uint64_t>(bytes) : uint64_t{1} << 40);
}

}  // namespace axrb::hle
