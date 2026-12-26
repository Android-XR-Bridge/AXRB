// JNI between guest native code and HotSpot.
//
// Guest code gets a JNIEnv*/JavaVM* whose function tables are host-call
// trampolines; each forwards to the calling thread's HotSpot JNIEnv (object
// references, field and method IDs pass through unchanged). Calls with
// variadic or va_list arguments are converted to the jvalue-array forms using
// the method signature recorded when the ID was looked up. Java calls guest
// natives through a generated x64 stub per method (native_entry.asm).

#include "jni_bridge.h"

#include "hle.h"
#include "libc.h"
#include "loader.h"

#include "../cpu.h"
#include "../log.h"
#include "../platform/os.h"

#include <jni.h>
#include <jvmti.h>

#include <mutex>
#include <set>
#include <shared_mutex>
#include <unordered_map>

namespace axrb::hle::jni {

namespace {

JavaVM* g_vm = nullptr;
jobject g_app_loader = nullptr;   // global reference to the app's PathClassLoader
uint64_t g_guest_vm = 0;      // JavaVM* for guest code
uint64_t g_guest_table = 0;   // const JNINativeInterface* for guest code

// The calling thread's HotSpot JNIEnv; cleared when the thread detaches.
thread_local JNIEnv* t_env = nullptr;

JNIEnv* env() {
    if (t_env) return t_env;
    if (g_vm->GetEnv(reinterpret_cast<void**>(&t_env), JNI_VERSION_1_6) != JNI_OK) {
        // Guest threads that call JNI without attaching: Android would abort;
        // attaching keeps the game running.
        JavaVMAttachArgs args{JNI_VERSION_1_6, const_cast<char*>(current_thread() ? current_thread()->name.c_str() : "native"), nullptr};
        g_vm->AttachCurrentThreadAsDaemon(reinterpret_cast<void**>(&t_env), &args);
    }
    return t_env;
}

// --- method signatures ---------------------------------------------------------

struct Signature {
    std::string params;  // one character per parameter: ZBCSIJFDL
    char result = 'V';
};

std::shared_mutex g_signatures_lock;
std::unordered_map<jmethodID, Signature> g_signatures;

Signature parse_signature(const char* text) {
    Signature sig;
    const char* p = text ? std::strchr(text, '(') : nullptr;
    if (!p) return sig;
    for (++p; *p && *p != ')'; ++p) {
        char kind = *p;
        if (kind == '[') {
            while (*p == '[') ++p;
            if (*p == 'L') p = std::strchr(p, ';');
            kind = 'L';
        } else if (kind == 'L') {
            p = std::strchr(p, ';');
        }
        if (!p) break;
        sig.params += kind;
    }
    if (p && *p == ')') sig.result = p[1] == '[' ? 'L' : p[1];
    return sig;
}

void remember(jmethodID id, const char* signature) {
    if (!id) return;
    std::unique_lock<std::shared_mutex> held(g_signatures_lock);
    g_signatures[id] = parse_signature(signature);
}

// The signature of a method ID from elsewhere (FromReflectedMethod, IDs from
// another thread before it was recorded): asked from reflection.
Signature signature_of(jmethodID id, jclass cls_hint, jobject object, bool is_static) {
    {
        std::shared_lock<std::shared_mutex> held(g_signatures_lock);
        auto it = g_signatures.find(id);
        if (it != g_signatures.end()) return it->second;
    }
    JNIEnv* e = env();
    jclass cls = cls_hint ? cls_hint : e->GetObjectClass(object);
    jobject method = e->ToReflectedMethod(cls, id, is_static ? JNI_TRUE : JNI_FALSE);
    Signature sig;
    if (method) {
        jclass helper = e->FindClass("com/axrb/runtime/Reflection");
        jmethodID describe = helper ? e->GetStaticMethodID(helper, "descriptor", "(Ljava/lang/Object;)Ljava/lang/String;") : nullptr;
        if (describe) {
            auto text = static_cast<jstring>(e->CallStaticObjectMethod(helper, describe, method));
            if (text) {
                const char* chars = e->GetStringUTFChars(text, nullptr);
                sig = parse_signature(chars);
                e->ReleaseStringUTFChars(text, chars);
            }
        }
    }
    if (e->ExceptionCheck()) e->ExceptionClear();
    remember(id, nullptr);
    std::unique_lock<std::shared_mutex> held(g_signatures_lock);
    g_signatures[id] = sig;
    return sig;
}

std::vector<jvalue> collect(const Signature& sig, ArgSource& args) {
    std::vector<jvalue> values(sig.params.size() + 1);
    for (size_t i = 0; i < sig.params.size(); ++i) {
        jvalue& v = values[i];
        switch (sig.params[i]) {
            case 'Z': v.z = static_cast<jboolean>(args.next_int()); break;
            case 'B': v.b = static_cast<jbyte>(args.next_int()); break;
            case 'C': v.c = static_cast<jchar>(args.next_int()); break;
            case 'S': v.s = static_cast<jshort>(args.next_int()); break;
            case 'I': v.i = static_cast<jint>(args.next_int()); break;
            case 'J': v.j = static_cast<jlong>(args.next_int()); break;
            case 'F': v.f = static_cast<jfloat>(args.next_double()); break;  // promoted to double
            case 'D': v.d = args.next_double(); break;
            default: v.l = reinterpret_cast<jobject>(args.next_int()); break;
        }
    }
    return values;
}

// A member native code looked up and the framework does not have: Android's
// would, so these are framework gaps. Logged once each; the pending
// NoSuchFieldError/NoSuchMethodError is kept for the caller.
void report_missing_member(jclass cls, const char* kind, const char* name, const char* sig) {
    JNIEnv* e = env();
    jthrowable pending = e->ExceptionOccurred();
    if (pending) e->ExceptionClear();
    std::string owner = "?";
    if (cls) {
        jclass class_class = e->FindClass("java/lang/Class");
        jmethodID get_name = class_class ? e->GetMethodID(class_class, "getName", "()Ljava/lang/String;") : nullptr;
        auto s = get_name ? static_cast<jstring>(e->CallObjectMethod(cls, get_name)) : nullptr;
        if (s) {
            const char* chars = e->GetStringUTFChars(s, nullptr);
            owner = chars;
            e->ReleaseStringUTFChars(s, chars);
            e->DeleteLocalRef(s);
        }
        if (e->ExceptionCheck()) e->ExceptionClear();
    }
    static std::mutex lock;
    static std::set<std::string> seen;
    const std::string key = owner + "." + (name ? name : "") + (sig ? sig : "");
    bool first;
    {
        std::lock_guard<std::mutex> held(lock);
        first = seen.insert(key).second;
    }
    if (first) LOGW("jni", "native code looked up missing %s %s", kind, key.c_str());
    if (pending) {
        e->Throw(pending);
        e->DeleteLocalRef(pending);
    }
}

// --- hand-written slots ----------------------------------------------------

jmethodID jni_GetMethodID(JNIEnv*, jclass cls, const char* name, const char* sig) {
    jmethodID id = env()->GetMethodID(cls, name, sig);
    TRACE("jni", "GetMethodID %s%s -> %p", name, sig, static_cast<void*>(id));
    if (!id) report_missing_member(cls, "method", name, sig);
    remember(id, sig);
    return id;
}
jmethodID jni_GetStaticMethodID(JNIEnv*, jclass cls, const char* name, const char* sig) {
    // Native code loading libraries through java.lang.System (Unity's plugin
    // manager) gets AXRB's loader: the JDK's would look for a Windows DLL.
    if (name && (std::strcmp(name, "load") == 0 || std::strcmp(name, "loadLibrary") == 0 || std::strcmp(name, "mapLibraryName") == 0)) {
        JNIEnv* e = env();
        jclass system = e->FindClass("java/lang/System");
        if (system && e->IsSameObject(cls, system)) {
            jclass loader = e->FindClass("com/axrb/runtime/NativeLoader");
            jmethodID id = loader ? e->GetStaticMethodID(loader, name, sig) : nullptr;
            if (id) {
                remember(id, sig);
                return id;
            }
            e->ExceptionClear();
        }
    }
    jmethodID id = env()->GetStaticMethodID(cls, name, sig);
    TRACE("jni", "GetStaticMethodID %s%s -> %p", name, sig, static_cast<void*>(id));
    if (!id) report_missing_member(cls, "static method", name, sig);
    remember(id, sig);
    return id;
}
jmethodID jni_FromReflectedMethod(JNIEnv*, jobject method) { return env()->FromReflectedMethod(method); }

// HotSpot's FindClass uses the loader of the calling Java method; native
// threads and JNI_OnLoad (called by the framework) would only see framework
// classes. Android resolves those through the app's loader, so this does too.
jclass jni_FindClass(JNIEnv*, const char* name) {
    JNIEnv* e = env();
    TRACE("jni", "FindClass %s", name);
    jclass found = e->FindClass(name);
    if (found || !g_app_loader) return found;
    e->ExceptionClear();
    std::string binary = name ? name : "";
    for (char& c : binary)
        if (c == '/') c = '.';
    static jmethodID load_class = e->GetMethodID(e->FindClass("java/lang/ClassLoader"), "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
    jstring text = e->NewStringUTF(binary.c_str());
    found = static_cast<jclass>(e->CallObjectMethod(g_app_loader, load_class, text));
    e->DeleteLocalRef(text);
    if (!found && e->ExceptionCheck()) {
        // Report it as FindClass would: NoClassDefFoundError.
        e->ExceptionClear();
        e->ThrowNew(e->FindClass("java/lang/NoClassDefFoundError"), name);
    }
    return found;
}

// With AXRB_DIRECT_TRACE=jni, pending exceptions are logged when native code asks.
jthrowable jni_ExceptionOccurred(JNIEnv*) {
    JNIEnv* e = env();
    jthrowable t = e->ExceptionOccurred();
    static const bool trace = trace_enabled("jni");
    if (t && trace) {
        e->ExceptionClear();
        jclass object = e->FindClass("java/lang/Object");
        auto text = static_cast<jstring>(e->CallObjectMethod(t, e->GetMethodID(object, "toString", "()Ljava/lang/String;")));
        if (text) {
            const char* chars = e->GetStringUTFChars(text, nullptr);
            log_write(LogLevel::Trace, "jni", "pending exception: %s", chars);
            e->ReleaseStringUTFChars(text, chars);
        }
        if (e->ExceptionCheck()) e->ExceptionClear();
        e->Throw(t);
    }
    return t;
}

// java.io.FileDescriptor's descriptor is "descriptor" on Android. In the JDK
// it is "fd", which on Windows only the guest's have. Elsewhere that is the
// host's descriptor, and the guest's number is in the field the JDK has for
// Windows, a long (com.axrb.runtime.FileDescriptors): GetIntField reads its
// lower half.
jfieldID jni_GetFieldID(JNIEnv*, jclass cls, const char* name, const char* sig) {
    JNIEnv* e = env();
    jfieldID id = e->GetFieldID(cls, name, sig);
    if (!id && name && std::strcmp(name, "descriptor") == 0 && sig && std::strcmp(sig, "I") == 0) {
        e->ExceptionClear();
#ifdef _WIN32
        id = e->GetFieldID(cls, "fd", "I");
#else
        id = e->GetFieldID(cls, "handle", "J");
#endif
    }
    if (!id) report_missing_member(cls, "field", name, sig);
    return id;
}
jfieldID jni_GetStaticFieldID(JNIEnv*, jclass cls, const char* name, const char* sig) {
    jfieldID id = env()->GetStaticFieldID(cls, name, sig);
    if (!id) report_missing_member(cls, "static field", name, sig);
    return id;
}
void jni_FatalError(CallArg call, JNIEnv*, const char* message) {
    LOGE("jni", "FatalError: %s (from %s)", message ? message : "", describe_guest_address(call->lr()).c_str());
    dump_thread_state(call->thread(), "JNI FatalError");
    libc::process_exit(134);
}

jobject jni_NewObjectA(JNIEnv*, jclass cls, jmethodID id, const jvalue* args) { return env()->NewObjectA(cls, id, args); }
jobject jni_NewObject(JNIEnv*, jclass cls, jmethodID id, VarArgs& args) {
    const auto values = collect(signature_of(id, cls, nullptr, false), args);
    return env()->NewObjectA(cls, id, values.data());
}
jobject jni_NewObjectV(JNIEnv*, jclass cls, jmethodID id, va_list_arg list) {
    GuestVaList args(list.address);
    const auto values = collect(signature_of(id, cls, nullptr, false), args);
    return env()->NewObjectA(cls, id, values.data());
}

// Call<Type>Method[V|A], CallNonvirtual..., CallStatic...
#define CALLS(Type, R)                                                                                              \
    R jni_Call##Type##MethodA(JNIEnv*, jobject obj, jmethodID id, const jvalue* args) {                             \
        return static_cast<R>(env()->Call##Type##MethodA(obj, id, args));                                           \
    }                                                                                                               \
    R jni_Call##Type##Method(JNIEnv*, jobject obj, jmethodID id, VarArgs& args) {                                   \
        const auto values = collect(signature_of(id, nullptr, obj, false), args);                     \
        return static_cast<R>(env()->Call##Type##MethodA(obj, id, values.data()));                                  \
    }                                                                                                               \
    R jni_Call##Type##MethodV(JNIEnv*, jobject obj, jmethodID id, va_list_arg list) {                               \
        GuestVaList args(list.address);                                                                             \
        const auto values = collect(signature_of(id, nullptr, obj, false), args);                     \
        return static_cast<R>(env()->Call##Type##MethodA(obj, id, values.data()));                                  \
    }                                                                                                               \
    R jni_CallNonvirtual##Type##MethodA(JNIEnv*, jobject obj, jclass cls, jmethodID id, const jvalue* args) {       \
        return static_cast<R>(env()->CallNonvirtual##Type##MethodA(obj, cls, id, args));                            \
    }                                                                                                               \
    R jni_CallNonvirtual##Type##Method(JNIEnv*, jobject obj, jclass cls, jmethodID id, VarArgs& args) {             \
        const auto values = collect(signature_of(id, cls, nullptr, false), args);                                            \
        return static_cast<R>(env()->CallNonvirtual##Type##MethodA(obj, cls, id, values.data()));                   \
    }                                                                                                               \
    R jni_CallNonvirtual##Type##MethodV(JNIEnv*, jobject obj, jclass cls, jmethodID id, va_list_arg list) {         \
        GuestVaList args(list.address);                                                                             \
        const auto values = collect(signature_of(id, cls, nullptr, false), args);                                            \
        return static_cast<R>(env()->CallNonvirtual##Type##MethodA(obj, cls, id, values.data()));                   \
    }                                                                                                               \
    R jni_CallStatic##Type##MethodA(JNIEnv*, jclass cls, jmethodID id, const jvalue* args) {                        \
        return static_cast<R>(env()->CallStatic##Type##MethodA(cls, id, args));                                     \
    }                                                                                                               \
    R jni_CallStatic##Type##Method(JNIEnv*, jclass cls, jmethodID id, VarArgs& args) {                              \
        const auto values = collect(signature_of(id, cls, nullptr, true), args);                                             \
        return static_cast<R>(env()->CallStatic##Type##MethodA(cls, id, values.data()));                            \
    }                                                                                                               \
    R jni_CallStatic##Type##MethodV(JNIEnv*, jclass cls, jmethodID id, va_list_arg list) {                          \
        GuestVaList args(list.address);                                                                             \
        const auto values = collect(signature_of(id, cls, nullptr, true), args);                                             \
        const R r = static_cast<R>(env()->CallStatic##Type##MethodA(cls, id, values.data()));                       \
        TRACE("jni", "CallStatic" #Type "MethodV(%p) -> %llx", static_cast<void*>(id), (unsigned long long)(uint64_t)r); \
        return r;                                                                                                   \
    }

CALLS(Object, jobject)
CALLS(Boolean, jboolean)
CALLS(Byte, jbyte)
CALLS(Char, jchar)
CALLS(Short, jshort)
CALLS(Int, jint)
CALLS(Long, jlong)
CALLS(Float, jfloat)
CALLS(Double, jdouble)
#undef CALLS

void jni_CallVoidMethodA(JNIEnv*, jobject obj, jmethodID id, const jvalue* args) { env()->CallVoidMethodA(obj, id, args); }
void jni_CallVoidMethod(JNIEnv*, jobject obj, jmethodID id, VarArgs& args) {
    const auto values = collect(signature_of(id, nullptr, obj, false), args);
    env()->CallVoidMethodA(obj, id, values.data());
}
void jni_CallVoidMethodV(JNIEnv*, jobject obj, jmethodID id, va_list_arg list) {
    GuestVaList args(list.address);
    const auto values = collect(signature_of(id, nullptr, obj, false), args);
    env()->CallVoidMethodA(obj, id, values.data());
}
void jni_CallNonvirtualVoidMethodA(JNIEnv*, jobject obj, jclass cls, jmethodID id, const jvalue* args) {
    env()->CallNonvirtualVoidMethodA(obj, cls, id, args);
}
void jni_CallNonvirtualVoidMethod(JNIEnv*, jobject obj, jclass cls, jmethodID id, VarArgs& args) {
    const auto values = collect(signature_of(id, cls, nullptr, false), args);
    env()->CallNonvirtualVoidMethodA(obj, cls, id, values.data());
}
void jni_CallNonvirtualVoidMethodV(JNIEnv*, jobject obj, jclass cls, jmethodID id, va_list_arg list) {
    GuestVaList args(list.address);
    const auto values = collect(signature_of(id, cls, nullptr, false), args);
    env()->CallNonvirtualVoidMethodA(obj, cls, id, values.data());
}
void jni_CallStaticVoidMethodA(JNIEnv*, jclass cls, jmethodID id, const jvalue* args) { env()->CallStaticVoidMethodA(cls, id, args); }
void jni_CallStaticVoidMethod(JNIEnv*, jclass cls, jmethodID id, VarArgs& args) {
    const auto values = collect(signature_of(id, cls, nullptr, true), args);
    env()->CallStaticVoidMethodA(cls, id, values.data());
}
void jni_CallStaticVoidMethodV(JNIEnv*, jclass cls, jmethodID id, va_list_arg list) {
    GuestVaList args(list.address);
    const auto values = collect(signature_of(id, cls, nullptr, true), args);
    env()->CallStaticVoidMethodA(cls, id, values.data());
}

jint jni_GetJavaVM(JNIEnv*, uint64_t* out) {
    *out = g_guest_vm;
    return JNI_OK;
}

jint jni_RegisterNatives(JNIEnv*, jclass cls, const uint64_t* methods, jint count) {
    // JNINativeMethod: name, signature, fnPtr (guest code).
    std::vector<JNINativeMethod> host(static_cast<size_t>(count));
    for (jint i = 0; i < count; ++i) {
        const char* name = reinterpret_cast<const char*>(methods[i * 3]);
        const char* signature = reinterpret_cast<const char*>(methods[i * 3 + 1]);
        host[i].name = const_cast<char*>(name);
        host[i].signature = const_cast<char*>(signature);
        host[i].fnPtr = native_stub(methods[i * 3 + 2], signature, false);
    }
    const jint r = env()->RegisterNatives(cls, host.data(), count);
    if (r != JNI_OK) {
        if (env()->ExceptionCheck()) env()->ExceptionDescribe();
        LOGW("jni", "RegisterNatives failed for %d method(s), first %s%s", count, count ? host[0].name : "", count ? host[0].signature : "");
    }
    return r;
}
jint jni_UnregisterNatives(JNIEnv*, jclass cls) { return env()->UnregisterNatives(cls); }

#include "generated/jni_functions.inc"

// --- JavaVM -----------------------------------------------------------------

jint vm_DestroyJavaVM(uint64_t) { return JNI_ERR; }
jint vm_AttachCurrentThread(uint64_t, uint64_t* out, const JavaVMAttachArgs* args) {
    JNIEnv* host = nullptr;
    const jint r = g_vm->AttachCurrentThread(reinterpret_cast<void**>(&host), const_cast<JavaVMAttachArgs*>(args));
    if (r == JNI_OK) {
        t_env = host;
        *out = guest_env(*current_thread());
    }
    return r;
}
jint vm_AttachCurrentThreadAsDaemon(uint64_t, uint64_t* out, const JavaVMAttachArgs* args) {
    JNIEnv* host = nullptr;
    const jint r = g_vm->AttachCurrentThreadAsDaemon(reinterpret_cast<void**>(&host), const_cast<JavaVMAttachArgs*>(args));
    if (r == JNI_OK) {
        t_env = host;
        *out = guest_env(*current_thread());
    }
    return r;
}
jint vm_DetachCurrentThread(uint64_t) {
    t_env = nullptr;
    return g_vm->DetachCurrentThread();
}
jint vm_GetEnv(uint64_t, uint64_t* out, jint version) {
    JNIEnv* host = nullptr;
    const jint r = g_vm->GetEnv(reinterpret_cast<void**>(&host), version > JNI_VERSION_1_6 ? JNI_VERSION_1_6 : version);
    *out = r == JNI_OK ? guest_env(*current_thread()) : 0;
    return r;
}

// HotSpot's notice that the calling thread ends: a Java thread returned from
// run() (its uncaught exception is handled, Thread.join still waits) or a
// native thread detaches. No lock is held here. A thread that calls System.exit
// is reported too, but it has not returned: it stays, as on Android.
void JNICALL thread_ended(jvmtiEnv* tools, JNIEnv*, jthread thread) {
    jint frames = 0;
    if (tools->GetFrameCount(thread, &frames) == JVMTI_ERROR_NONE && frames > 0) return;
    libc::release_adopted_thread();
}
void watch_thread_ends(JavaVM* vm) {
    jvmtiEnv* tools = nullptr;
    jvmtiEventCallbacks callbacks{};
    callbacks.ThreadEnd = &thread_ended;
    if (vm->GetEnv(reinterpret_cast<void**>(&tools), JVMTI_VERSION_1_2) != JNI_OK ||
        tools->SetEventCallbacks(&callbacks, sizeof callbacks) != JVMTI_ERROR_NONE ||
        tools->SetEventNotificationMode(JVMTI_ENABLE, JVMTI_EVENT_THREAD_END, nullptr) != JVMTI_ERROR_NONE)
        LOGW("jni", "the JVM does not tell when threads end: those that called native code are never released");
}

// --- natives called by Java -------------------------------------------------------

struct NativeStub {
    uint64_t guest_function;
    Signature signature;
    std::string name;
};

uint8_t* g_stub_memory = nullptr;
size_t g_stub_used = 0;
std::mutex g_stub_lock;

}  // namespace

}  // namespace axrb::hle::jni

extern "C" void axrb_native_entry();

namespace {
// The arguments HotSpot called a native method with, taken in order.
#ifdef _WIN32
// One slot per argument, whatever its type (native_entry.asm).
struct HostArguments {
    const uint64_t* slots;
    const double* fps;
    size_t next = 0;

    uint64_t take(char) { return slots[next++]; }
    uint64_t take_fp(char) {
        const size_t slot = next++;
        uint64_t bits;
        if (slot < 4) std::memcpy(&bits, &fps[slot], 8);
        else bits = slots[slot];
        return bits;
    }
};
#else
// Integer and floating-point registers are counted apart; what they do not
// hold is on the stack (native_entry.S). Apple's arm64 ABI packs the arguments
// there by their size, the others give each eight bytes.
struct HostArguments {
#if defined(__aarch64__)
    static constexpr size_t kIntegers = 8;
#else
    static constexpr size_t kIntegers = 6;
#endif
    const uint64_t* ints;
    const uint64_t* fps;
    const uint8_t* stack;
    size_t next_int = 0, next_fp = 0;

    uint64_t from_stack(char kind) {
        uint64_t v = 0;
#if defined(__APPLE__) && defined(__aarch64__)
        const size_t size = kind == 'Z' || kind == 'B' ? 1 : kind == 'C' || kind == 'S' ? 2 : kind == 'I' || kind == 'F' ? 4 : 8;
        stack = reinterpret_cast<const uint8_t*>((reinterpret_cast<uintptr_t>(stack) + size - 1) & ~(size - 1));
#else
        (void)kind;
        const size_t size = 8;
#endif
        std::memcpy(&v, stack, size);
        stack += size;
        return v;
    }
    uint64_t take(char kind) { return next_int < kIntegers ? ints[next_int++] : from_stack(kind); }
    uint64_t take_fp(char kind) { return next_fp < 8 ? fps[next_fp++] : from_stack(kind); }
};
#endif
}  // namespace

// Called by native_entry.asm (native_entry.S) on the Java thread.
#ifdef _WIN32
extern "C" uint64_t axrb_native_dispatch(axrb::hle::jni::NativeStub* stub, uint64_t* slots, double* xmm) {
    HostArguments from{slots, xmm};
#else
extern "C" uint64_t axrb_native_dispatch(axrb::hle::jni::NativeStub* stub, const uint64_t* ints, const uint64_t* fps, const uint8_t* stack) {
    HostArguments from{ints, fps, stack};
#endif
    using namespace axrb;
    using namespace axrb::hle;
    auto* env = reinterpret_cast<JNIEnv*>(from.take('L'));  // HotSpot's own
    GuestThread* thread = jni::java_guest_thread(env);
    if (!thread) return 0;
    GuestArgs args;
    auto push_int = [&](uint64_t v) {
        if (args.ints.size() < 8) args.ints.push_back(v);
        else args.stack.push_back(v);
    };
    auto push_fp = [&](uint64_t bits) {
        if (args.fps.size() < 8) args.fps.push_back({bits, 0});
        else args.stack.push_back(bits);
    };
    TRACE("jni", "native method -> %s", describe_guest_address(stub->guest_function).c_str());
    push_int(jni::guest_env(*thread));
    push_int(from.take('L'));  // jobject or jclass
    const std::string& params = stub->signature.params;
    for (const char kind : params) {
        if (kind == 'F' || kind == 'D') {
            uint64_t bits = from.take_fp(kind);
            if (kind == 'F') bits &= 0xffffffffull;
            push_fp(bits);
            continue;
        }
        uint64_t v = from.take(kind);
        // Narrow arguments: the upper bits of a register or slot are undefined.
        switch (kind) {
            case 'Z': v &= 0xff; break;
            case 'B': v = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int8_t>(v))); break;
            case 'C': v &= 0xffff; break;
            case 'S': v = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int16_t>(v))); break;
            case 'I': v = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))); break;
            default: break;
        }
        push_int(v);
    }
    Vec128 fp{};
    const uint64_t result = call_guest_args(*thread, stub->guest_function, args, &fp);
    switch (stub->signature.result) {
        case 'F': return fp[0] & 0xffffffffull;
        case 'D': return fp[0];
        case 'Z': return result & 0xff;
        case 'B': return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int8_t>(result)));
        case 'C': return result & 0xffff;
        case 'S': return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int16_t>(result)));
        case 'I': return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(result)));
        default: return result;
    }
}

namespace axrb::hle::jni {

void* native_stub(uint64_t guest_function, const char* signature, bool) {
    std::lock_guard<std::mutex> held(g_stub_lock);
    constexpr size_t kChunk = 1 << 20, kStubSize = 32;
    if (!g_stub_memory || g_stub_used + kStubSize > kChunk) {
        g_stub_memory = static_cast<uint8_t*>(os::code_allocate(kChunk));
        if (!g_stub_memory) fatal("cannot allocate JNI native stubs");
        g_stub_used = 0;
    }
    auto* stub = new NativeStub{guest_function, parse_signature(signature), ""};
    uint8_t* const at = g_stub_memory + g_stub_used;
    g_stub_used += kStubSize;
    uint8_t code[kStubSize] = {};
    const uint64_t descriptor = reinterpret_cast<uint64_t>(stub), entry = reinterpret_cast<uint64_t>(&axrb_native_entry);
#if defined(__aarch64__)
    const uint32_t instructions[] = {
        0x58000091,  // ldr x17, descriptor
        0x580000b0,  // ldr x16, entry
        0xd61f0200,  // br x16
        0xd503201f,  // nop
    };
    std::memcpy(code, instructions, 16);
    std::memcpy(code + 16, &descriptor, 8);
    std::memcpy(code + 24, &entry, 8);
#else
    // mov r10, imm64 ; mov r11, imm64 ; jmp r11
    code[0] = 0x49; code[1] = 0xba;
    std::memcpy(code + 2, &descriptor, 8);
    code[10] = 0x49; code[11] = 0xbb;
    std::memcpy(code + 12, &entry, 8);
    code[20] = 0x41; code[21] = 0xff; code[22] = 0xe3;
#endif
    os::write_code(at, code, kStubSize);
    return at;
}

GuestThread* java_guest_thread(JNIEnv* env) {
    GuestThread* thread = current_thread();
    if (!thread) thread = libc::adopt_current_thread(true);
    if (!thread)
        if (jclass error = env->FindClass("java/lang/OutOfMemoryError"))
            env->ThrowNew(error, "pthread_create (1040KB stack) failed: Try again");
    return thread;
}

uint64_t guest_env(GuestThread& thread) {
    if (!thread.jni_env) {
        auto* object = static_cast<uint64_t*>(libc::gcalloc(1, 16));
        object[0] = g_guest_table;
        thread.jni_env = object;
    }
    return reinterpret_cast<uint64_t>(thread.jni_env);
}

uint64_t guest_vm() { return g_guest_vm; }
void set_app_class_loader(void* loader) {
    if (!g_app_loader && loader) g_app_loader = env()->NewGlobalRef(static_cast<jobject>(loader));
}
JavaVM* host_vm() { return g_vm; }
JNIEnv* host_env() { return env(); }

namespace {
// libnativehelper's JNI_GetCreatedJavaVMs (Meta XR Audio's telemetry looks it up).
int32_t get_created_vms(uint64_t* vms, int32_t size, int32_t* count) {
    if (!g_guest_vm) {
        if (count) *count = 0;
        return JNI_OK;
    }
    if (size > 0 && vms) vms[0] = g_guest_vm;
    if (count) *count = 1;
    return JNI_OK;
}
}  // namespace

void register_libnativehelper() { host_library("libnativehelper.so").fn<&get_created_vms>("JNI_GetCreatedJavaVMs"); }

void install(JavaVM* vm) {
    g_vm = vm;
    watch_thread_ends(vm);
    const std::vector<JniSlot> slots = jni_slots();
    g_guest_table = guest_static(slots.size() * 8, 16);
    auto* table = reinterpret_cast<uint64_t*>(g_guest_table);
    for (size_t i = 0; i < slots.size(); ++i) {
        if (!slots[i].name) continue;
        table[i] = host_trampoline(std::string("jni:") + slots[i].name, slots[i].fn, slots[i].mode);
    }
    // struct JNIInvokeInterface: three reserved, then six functions.
    const uint64_t invoke = guest_static(9 * 8, 16);
    auto* functions = reinterpret_cast<uint64_t*>(invoke);
    constexpr auto R = HostCallMode::RunLoop;
    functions[3] = host_trampoline("jni:DestroyJavaVM", bind<&vm_DestroyJavaVM>(), R);
    functions[4] = host_trampoline("jni:AttachCurrentThread", bind<&vm_AttachCurrentThread>(), R);
    functions[5] = host_trampoline("jni:DetachCurrentThread", bind<&vm_DetachCurrentThread>(), R);
    functions[6] = host_trampoline("jni:GetEnv", bind<&vm_GetEnv>(), HostCallMode::InJit);
    functions[7] = host_trampoline("jni:AttachCurrentThreadAsDaemon", bind<&vm_AttachCurrentThreadAsDaemon>(), R);
    g_guest_vm = guest_static(16, 16);
    *reinterpret_cast<uint64_t*>(g_guest_vm) = invoke;
}

}  // namespace axrb::hle::jni
