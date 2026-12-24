// What native code leaves on a thread, and what it does to threads that end.
#include <android/looper.h>
#include <dirent.h>
#include <errno.h>
#include <jni.h>
#include <pthread.h>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {

JavaVM* g_vm = nullptr;
pthread_key_t g_key;
std::atomic<int> g_keys{0}, g_locals{0}, g_wrong{0}, g_signals{0}, g_pipes{0};
std::atomic<bool> g_signalling{false};
std::thread g_signaller;
thread_local bool t_javas = false;  // the thread was started by Java

// As engines write it: the thread's last native code uses JNI and detaches.
void key_destructor(void* value) {
    JNIEnv* env = nullptr;
    if (g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK) {
        env->DeleteGlobalRef(static_cast<jobject>(value));
        if (t_javas) env->ThrowNew(env->FindClass("java/lang/IllegalStateException"), "left by a destructor");
    } else {
        ++g_wrong;
    }
    g_vm->DetachCurrentThread();
    ++g_keys;
}

struct Local {
    int value = 7;
    ~Local() { ++g_locals; }
};
thread_local Local t_local;

void on_signal(int) { ++g_signals; }

int on_pipe(int fd, int, void* other) {
    char c = 0;
    if (read(fd, &c, 1) == 1 && c == 'p') ++g_pipes;
    close(fd);
    close(static_cast<int>(reinterpret_cast<intptr_t>(other)));
    return 0;  // done with it
}

}  // namespace

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*) {
    g_vm = vm;
    pthread_key_create(&g_key, key_destructor);
    struct sigaction action{};
    action.sa_handler = on_signal;
    action.sa_flags = SA_RESTART;
    sigaction(SIGUSR1, &action, nullptr);
    return JNI_VERSION_1_6;
}

#define NATIVE(result, name) extern "C" JNIEXPORT result JNICALL Java_axrb_test_threads_MainActivity_##name

NATIVE(jint, use)(JNIEnv* env, jclass, jobject object) {
    if (pthread_getspecific(g_key)) return -1;  // another thread's value
    pthread_setspecific(g_key, env->NewGlobalRef(object));
    t_javas = true;
    return t_local.value;
}

// A thread of native code that attaches, calls Java and detaches, `rounds` times.
NATIVE(void, attach)(JNIEnv* env, jclass cls, jint rounds) {
    auto global = static_cast<jclass>(env->NewGlobalRef(cls));
    jmethodID called = env->GetStaticMethodID(cls, "called", "()V");
    std::thread([=] {
        for (int i = 0; i < rounds; ++i) {
            JNIEnv* own = nullptr;
            if (g_vm->AttachCurrentThread(&own, nullptr) != JNI_OK) ++g_wrong;
            own->CallStaticVoidMethod(global, called);
            if (!pthread_getspecific(g_key)) pthread_setspecific(g_key, own->NewGlobalRef(global));
            t_local.value = 8;
            if (g_vm->DetachCurrentThread() != JNI_OK || t_local.value != 8) ++g_wrong;
        }
        JNIEnv* own = nullptr;
        g_vm->AttachCurrentThread(&own, nullptr);  // the key's destructor detaches
    }).join();
    env->DeleteGlobalRef(global);
}

NATIVE(jlong, self)(JNIEnv*, jclass) { return static_cast<jlong>(pthread_self()); }
NATIVE(jint, join)(JNIEnv*, jclass, jlong thread) { return pthread_join(static_cast<pthread_t>(thread), nullptr); }
NATIVE(void, sleep)(JNIEnv*, jclass) {
    for (;;) pause();
}

// Signals every thread of the process, over and over, until told to stop.
NATIVE(void, signalAll)(JNIEnv*, jclass, jboolean on) {
    g_signalling = on;
    if (!on) {
        g_signaller.join();
        return;
    }
    g_signaller = std::thread([] {
        while (g_signalling) {
            DIR* tasks = opendir("/proc/self/task");
            if (!tasks) break;
            while (dirent* e = readdir(tasks))
                if (const int tid = atoi(e->d_name))
                    if (syscall(SYS_tgkill, getpid(), tid, SIGUSR1) != 0 && errno != ESRCH) ++g_wrong;
            closedir(tasks);
            usleep(500);
        }
    });
}

// A pipe with something in it, on the calling thread's looper.
NATIVE(void, addPipe)(JNIEnv*, jclass) {
    int ends[2];
    if (pipe(ends) || write(ends[1], "p", 1) != 1 ||
        ALooper_addFd(ALooper_prepare(0), ends[0], ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_pipe,
                      reinterpret_cast<void*>(static_cast<intptr_t>(ends[1]))) != 1)
        ++g_wrong;
}
NATIVE(jint, pipes)(JNIEnv*, jclass) { return g_pipes.load(); }

// The process's guest threads.
NATIVE(jint, count)(JNIEnv*, jclass) {
    int threads = -1;
    char line[128];
    if (FILE* f = fopen("/proc/self/status", "r")) {
        while (fgets(line, sizeof line, f))
            if (sscanf(line, "Threads: %d", &threads) == 1) break;
        fclose(f);
    }
    return threads;
}

NATIVE(jstring, left)(JNIEnv* env, jclass) {
    char text[96];
    snprintf(text, sizeof text, "%d keys, %d locals, %d wrong", g_keys.exchange(0), g_locals.exchange(0), g_wrong.exchange(0));
    return env->NewStringUTF(text);
}
NATIVE(jint, signals)(JNIEnv*, jclass) { return g_signals.load(); }
