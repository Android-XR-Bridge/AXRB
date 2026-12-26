// One library for all cases of the test: the app writes copies of it with another
// digit in the name, in the soname as well as in kName, and JNI_OnLoad does what
// the digit says.
#include <dlfcn.h>
#include <jni.h>
#include <pthread.h>
#include <unistd.h>

#include <cstring>

static const volatile char kName[] = "libonloadtest0.so";

// Each of these needs the dynamic linker, as starting the thread may.
static void* work(void* done) {
    bool good = dlsym(RTLD_DEFAULT, "malloc") && dlopen("libonloadtest0.so", RTLD_NOW);
    try {
        throw 1;
    } catch (int) {
        *static_cast<bool*>(done) = good;
    }
    return nullptr;
}
static bool work_in_thread() {
    bool done = false;
    pthread_t thread;
    return pthread_create(&thread, nullptr, work, &done) == 0 && pthread_join(thread, nullptr) == 0 && done;
}

extern "C" JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void*) {
    JNIEnv* env = nullptr;
    vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    jclass activity = env->FindClass("axrb/test/onload/MainActivity");
    auto call = [&](const char* method, int digit) { env->CallStaticVoidMethod(activity, env->GetStaticMethodID(activity, method, "(I)V"), digit); };
    const int digit = kName[strlen("libonloadtest")] - '0';
    call("called", digit);
    switch (digit) {
    case 1: return JNI_ERR;
    case 2: return 0;
    case 3: return 0x00010008;  // JNI_VERSION_1_8 of a desktop JVM
    case 4: env->ThrowNew(env->FindClass("java/lang/IllegalStateException"), "from JNI_OnLoad"); return JNI_ERR;
    case 5: env->ThrowNew(env->FindClass("java/lang/IllegalStateException"), "from JNI_OnLoad"); return JNI_VERSION_1_4;
    case 6: call("loadInside", 6); return JNI_VERSION_1_6;
    case 7: return work_in_thread() ? JNI_VERSION_1_2 : JNI_ERR;
    case 8: usleep(500000); call("ended", 8); return JNI_ERR;
    case 9: usleep(500000); call("ended", 9); return JNI_VERSION_1_6;
    default: return JNI_VERSION_1_6;
    }
}
