// The platform app's native half: what only shows in code of its own.
#include <errno.h>
#include <jni.h>
#include <unistd.h>

// The error of writing to a pipe that nobody reads. SIGPIPE does not end an app.
extern "C" JNIEXPORT jint JNICALL Java_axrb_test_platform_MainActivity_writeToNobody(JNIEnv*, jclass) {
    int ends[2];
    if (pipe(ends) != 0) return -1;
    close(ends[0]);
    const int error = write(ends[1], "x", 1) < 0 ? errno : 0;
    close(ends[1]);
    return error;
}
