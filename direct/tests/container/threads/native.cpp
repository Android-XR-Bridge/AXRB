// What native code leaves on a thread, and what it does to threads that end.
#include <android/log.h>
#include <android/looper.h>
#include <dirent.h>
#include <errno.h>
#include <jni.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <set>
#include <thread>

namespace {

JavaVM* g_vm = nullptr;
pthread_key_t g_key;
std::atomic<int> g_keys{0}, g_locals{0}, g_wrong{0}, g_signals{0}, g_pipes{0};
std::atomic<bool> g_signalling{false}, g_exiting{false};
std::thread g_signaller, g_collector;

// What a thread leaves, and the table of all threads that a garbage collector
// like Boehm's keeps: a thread is in it until its key's destructor.
struct Left {
    jobject object;
    bool javas;  // the thread was started by Java
    pthread_t self = pthread_self();
    int tid = gettid();
};
std::mutex g_lock;  // of the table, as everything here
std::set<Left*> g_table;
std::atomic<bool> g_collecting{false};
std::atomic<int> g_stops{0}, g_epoch{1};
std::atomic<int> g_confirmed[1 << 16];  // by thread id: the stop it confirmed last
sem_t g_stopped;

// As engines write it: the thread's last native code takes a lock, uses JNI
// and detaches. Java has let go of the threads it started by then.
void key_destructor(void* value) {
    auto* left = static_cast<Left*>(value);
    if (g_exiting) abort();
    {
        std::lock_guard<std::mutex> held(g_lock);
        g_table.erase(left);
    }
    JNIEnv* env = nullptr;
    const jint attached = g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (attached != (left->javas ? JNI_EDETACHED : JNI_OK)) ++g_wrong;
    if (left->self != pthread_self() || left->tid != gettid()) ++g_wrong;
    if (g_vm->AttachCurrentThread(&env, nullptr) == JNI_OK) env->DeleteGlobalRef(left->object);
    else ++g_wrong;
    g_vm->DetachCurrentThread();
    delete left;
    ++g_keys;
}
void leave(JNIEnv* env, jobject object, bool javas) {
    auto* left = new Left{env->NewGlobalRef(object), javas};
    pthread_setspecific(g_key, left);
    std::lock_guard<std::mutex> held(g_lock);
    g_table.insert(left);
}

struct Local {
    int value = 7;
    ~Local() { ++g_locals; }
};
thread_local Local t_local;

void on_signal(int) { ++g_signals; }
void on_stop(int) {
    const int epoch = g_epoch;
    g_confirmed[gettid() & 0xffff] = epoch;
    sem_post(&g_stopped);
    while (g_collecting && g_epoch == epoch) usleep(50);
}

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
    action.sa_handler = on_stop;
    sigaction(SIGUSR2, &action, nullptr);
    sem_init(&g_stopped, 0, 0);
    return JNI_VERSION_1_6;
}

#define NATIVE(result, name) extern "C" JNIEXPORT result JNICALL Java_axrb_test_threads_MainActivity_##name

NATIVE(jstring, setting)(JNIEnv* env, jclass, jstring name) {
    const char* chars = env->GetStringUTFChars(name, nullptr);
    const char* value = getenv(chars);
    env->ReleaseStringUTFChars(name, chars);
    return value ? env->NewStringUTF(value) : nullptr;
}
NATIVE(jint, use)(JNIEnv* env, jclass, jobject object) {
    if (pthread_getspecific(g_key)) return -1;  // another thread's value
    leave(env, object, true);
    return t_local.value;
}
NATIVE(void, work)(JNIEnv*, jclass, jint microseconds) { usleep(microseconds); }
NATIVE(void, lock)(JNIEnv*, jclass, jboolean on) { on ? g_lock.lock() : g_lock.unlock(); }

// A thread of native code that attaches, calls Java and detaches, `rounds` times.
NATIVE(void, attach)(JNIEnv* env, jclass cls, jint rounds) {
    auto global = static_cast<jclass>(env->NewGlobalRef(cls));
    jmethodID called = env->GetStaticMethodID(cls, "called", "()V");
    std::thread([=] {
        for (int i = 0; i < rounds; ++i) {
            JNIEnv* own = nullptr;
            if (g_vm->AttachCurrentThread(&own, nullptr) != JNI_OK) ++g_wrong;
            own->CallStaticVoidMethod(global, called);
            if (!pthread_getspecific(g_key)) leave(own, global, false);
            t_local.value = 8;
            if (g_vm->DetachCurrentThread() != JNI_OK || t_local.value != 8) ++g_wrong;
        }
        JNIEnv* own = nullptr;
        g_vm->AttachCurrentThread(&own, nullptr);  // the key's destructor detaches
    }).join();
    env->DeleteGlobalRef(global);
}

// The app ends itself: no thread does by that.
NATIVE(void, exiting)(JNIEnv*, jclass) { g_exiting = true; }

NATIVE(jlong, self)(JNIEnv*, jclass) { return static_cast<jlong>(pthread_self()); }
NATIVE(jint, join)(JNIEnv*, jclass, jlong thread) { return pthread_join(static_cast<pthread_t>(thread), nullptr); }
NATIVE(void, sleep)(JNIEnv*, jclass) {
    for (;;) pause();
}

// Signals every thread of the process, asks for its name and sets its priority,
// over and over, until told to stop.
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
                if (const int tid = atoi(e->d_name)) {
                    if (syscall(SYS_tgkill, getpid(), tid, SIGUSR1) != 0 && errno != ESRCH) ++g_wrong;
                    char path[64], name[32];
                    snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
                    if (FILE* f = fopen(path, "r")) {
                        if (!fgets(name, sizeof name, f)) *name = 0;
                        fclose(f);
                    }
                    setpriority(PRIO_PROCESS, tid, 0);
                }
            closedir(tasks);
            usleep(500);
        }
    });
}

// Stops the world and starts it again, over and over, as a garbage collector
// does: every thread of the table has to confirm the signal.
NATIVE(void, collect)(JNIEnv*, jclass, jboolean on) {
    g_collecting = on;
    if (!on) {
        g_collector.join();
        return;
    }
    g_collector = std::thread([] {
        while (g_collecting) {
            {
                std::lock_guard<std::mutex> held(g_lock);
                for (Left* left : g_table) {
                    pthread_setname_np(left->self, "stopped");
                    if (pthread_kill(left->self, SIGUSR2) != 0) ++g_wrong;
                }
                timespec until;
                clock_gettime(CLOCK_REALTIME, &until);
                until.tv_sec += 10;
                for (size_t i = 0; i < g_table.size(); ++i) {
                    int confirmed;  // signalAll signals this thread too
                    do confirmed = sem_timedwait(&g_stopped, &until);
                    while (confirmed != 0 && errno == EINTR);
                    if (confirmed == 0) continue;
                    ++g_wrong;
                    for (Left* left : g_table)
                        if (g_confirmed[left->tid & 0xffff] != g_epoch)
                            __android_log_print(ANDROID_LOG_ERROR, "ContainerTest", "thread %d did not stop", left->tid);
                    g_collecting = false;
                    break;
                }
                g_stops += !g_table.empty();
                ++g_epoch;
            }
            usleep(500);
        }
    });
}
NATIVE(jint, stops)(JNIEnv*, jclass) { return g_stops.load(); }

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
