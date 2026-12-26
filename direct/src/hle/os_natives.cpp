// com.axrb.runtime.OsHost: android.system.Os, answered by the system-call
// layer and the environment that the game's native code sees.

#include "jni_bridge.h"
#include "jni_util.h"
#include "libc.h"

#include "../files.h"
#include "../kernel.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <vector>

namespace axrb::hle {

namespace {

// The threads whose read or write for Java may wait, so that wake() finds them.
// They are woken as on Android: libcore interrupts them with a signal that
// bionic keeps for itself, so no app has a handler for it or blocks it.
struct Wait {
    enum Woken { kNo, kInterrupted, kClosed };
    GuestThread& thread;
    const int fd;
    Woken woken = kNo;

    static inline std::mutex lock;
    static inline std::vector<Wait*> all;
    static constexpr uint64_t kSignal = 1ull << (34 - 1);

    Wait(GuestThread& t, int descriptor) : thread(t), fd(descriptor), mask_(t.sigmask) {
        thread.sigmask &= ~kSignal;
        std::lock_guard<std::mutex> held(lock);
        all.push_back(this);
    }
    ~Wait() {
        std::lock_guard<std::mutex> held(lock);
        all.erase(std::find(all.begin(), all.end(), this));
        if (woken) thread.pending.fetch_and(~kSignal);
        thread.sigmask = mask_;
    }

private:
    const uint64_t mask_;
};

int64_t wakeable_syscall(GuestThread& t, uint32_t number, const uint64_t (&a)[6]) {
    Wait wait(t, static_cast<int>(a[0]));
    const int64_t result = do_syscall(t, number, a[0], a[1], a[2], a[3], a[4], a[5]);
    std::lock_guard<std::mutex> held(Wait::lock);
    return wait.woken == Wait::kClosed ? -linux_abi::ECANCELED_ : result;
}

void JNICALL wake(JNIEnv*, jclass, jint fd, jboolean closed) {
    std::lock_guard<std::mutex> held(Wait::lock);
    for (Wait* wait : Wait::all) {
        if (wait->fd != fd) continue;
        wait->woken = std::max(wait->woken, closed ? Wait::kClosed : Wait::kInterrupted);
        wait->thread.pending.fetch_or(Wait::kSignal);
        os::event_set(wait->thread.event);
    }
}

jlong JNICALL call(JNIEnv* env, jclass, jint number, jobjectArray arguments) {
    const jclass string = env->FindClass("java/lang/String");
    const jclass bytes = env->FindClass("[B");
    const jclass boxed = env->FindClass("java/lang/Number");
    const jmethodID long_value = env->GetMethodID(boxed, "longValue", "()J");

    struct Memory {
        jbyteArray array;
        std::vector<uint8_t> data;  // one byte more, so that an empty one has an address
    };
    uint64_t values[6] = {};
    std::string texts[6];
    Memory memory[6] = {};
    const jsize count = std::min<jsize>(env->GetArrayLength(arguments), 6);
    for (jsize i = 0; i < count; ++i) {
        const jobject argument = env->GetObjectArrayElement(arguments, i);
        if (!argument) continue;
        if (env->IsInstanceOf(argument, string)) {
            const auto encoded = static_cast<jbyteArray>(env->CallObjectMethod(
                argument, env->GetMethodID(string, "getBytes", "(Ljava/lang/String;)[B"), env->NewStringUTF("UTF-8")));
            if (env->ExceptionCheck()) return 0;
            texts[i].resize(static_cast<size_t>(env->GetArrayLength(encoded)));
            env->GetByteArrayRegion(encoded, 0, static_cast<jsize>(texts[i].size()), reinterpret_cast<jbyte*>(texts[i].data()));
            values[i] = reinterpret_cast<uint64_t>(texts[i].c_str());
        } else if (env->IsInstanceOf(argument, bytes)) {
            Memory& m = memory[i];
            m.array = static_cast<jbyteArray>(argument);
            const jsize size = env->GetArrayLength(m.array);
            m.data.resize(static_cast<size_t>(size) + 1);
            env->GetByteArrayRegion(m.array, 0, size, reinterpret_cast<jbyte*>(m.data.data()));
            values[i] = reinterpret_cast<uint64_t>(m.data.data());
        } else {
            values[i] = static_cast<uint64_t>(env->CallLongMethod(argument, long_value));
        }
    }
    GuestThread* t = jni::java_guest_thread(env);
    if (!t) return 0;
    const int64_t result = number == 63 || number == 64  // read, write
                               ? wakeable_syscall(*t, static_cast<uint32_t>(number), values)
                               : do_syscall(*t, static_cast<uint32_t>(number), values[0], values[1], values[2], values[3], values[4], values[5]);
    if (number == 43 || number == 44) {
        if (const int64_t error = libc::statfs_error(static_cast<uint64_t>(number), values[0])) return error;
    }
    for (const Memory& m : memory) {
        if (m.array) env->SetByteArrayRegion(m.array, 0, static_cast<jsize>(m.data.size() - 1), reinterpret_cast<const jbyte*>(m.data.data()));
    }
    return result;
}

jstring JNICALL get_env(JNIEnv* env, jclass, jstring name) {
    const char* value = libc::env_get(utf8(env, name).c_str());
    return value ? env->NewStringUTF(value) : nullptr;
}

jint JNICALL set_env(JNIEnv* env, jclass, jstring name, jstring value, jboolean overwrite) {
    const std::string n = utf8(env, name);
    if (n.empty() || n.find('=') != std::string::npos) return -22;  // EINVAL
    libc::env_set(n.c_str(), value ? utf8(env, value).c_str() : nullptr, overwrite);
    return 0;
}

jobjectArray JNICALL environment(JNIEnv* env, jclass) {
    const auto* entries = reinterpret_cast<const char* const*>(libc::environ_address());
    jsize count = 0;
    while (entries && entries[count]) ++count;
    const jobjectArray out = env->NewObjectArray(count, env->FindClass("java/lang/String"), nullptr);
    for (jsize i = 0; out && i < count; ++i) {
        const jstring entry = env->NewStringUTF(entries[i]);
        env->SetObjectArrayElement(out, i, entry);
        env->DeleteLocalRef(entry);
    }
    return out;
}

jstring JNICALL error_text(JNIEnv* env, jclass, jint error) { return env->NewStringUTF(libc::error_string(error).c_str()); }
jlong JNICALL sysconf(JNIEnv*, jclass, jint name) { return libc::system_limit(name); }

}  // namespace

bool register_os_natives(JNIEnv* env) {
    const char* host = "com/axrb/runtime/OsHost";
    const Native natives[] = {
        {host, "call", "(I[Ljava/lang/Object;)J", (void*)&call},
        {host, "wake", "(IZ)V", (void*)&wake},
        {host, "getenv", "(Ljava/lang/String;)Ljava/lang/String;", (void*)&get_env},
        {host, "setenv", "(Ljava/lang/String;Ljava/lang/String;Z)I", (void*)&set_env},
        {host, "environ", "()[Ljava/lang/String;", (void*)&environment},
        {host, "strerror", "(I)Ljava/lang/String;", (void*)&error_text},
        {host, "sysconf", "(I)J", (void*)&sysconf},
    };
    return register_natives(env, natives, std::size(natives));
}

}  // namespace axrb::hle
