// Ends of the process that Java does not see (MainActivity's "native_..." modes).

#include <jni.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <string>

namespace {

void end_process(const std::string& how) {
    if (how == "exit") exit(5);
    if (how == "_exit") _exit(5);
    if (how == "quick_exit") quick_exit(5);
    if (how == "exit_group") syscall(SYS_exit_group, 5);
    if (how == "abort") abort();
    if (how == "fault") *static_cast<volatile int*>(nullptr) = 1;
    if (how == "kill") kill(getpid(), SIGKILL);
}

}  // namespace

extern "C" JNIEXPORT void JNICALL Java_axrb_test_prefs_MainActivity_nativeEnd(JNIEnv* env, jclass, jstring name) {
    const char* text = env->GetStringUTFChars(name, nullptr);
    static std::string how = text;
    env->ReleaseStringUTFChars(name, text);
    if (how != "thread") end_process(how);
    // On a thread Java has never seen, while Java waits for this call.
    pthread_t thread;
    pthread_create(&thread, nullptr, [](void*) -> void* { exit(5); }, nullptr);
    pthread_join(thread, nullptr);
}
