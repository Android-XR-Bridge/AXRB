// Starts HotSpot as the HLE runtime does on macOS and Linux (start_jvm in
// direct/src/hle/jvm.cpp), with a small guest file system behind the framework's
// natives, and runs FrameworkUnixTest in it.
//
// usage: jvm_host JDK_HOME FRAMEWORK_DIR TEST_CLASSES WORK_DIR

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#define LIBJVM "libjvm.dylib"
#else
#define LIBJVM "libjvm.so"
#endif

// A path below WORK_DIR.
enum { kHostPath = 3 * PATH_MAX };

static char g_work[PATH_MAX];       // WORK_DIR/guest holds the guest's files
static char g_roots[8][PATH_MAX];   // Vfs::add_host_root
static int g_root_count;
static int g_mapped;                // calls of hostPath with a guest path

static void add_host_root(const char* path) {
    char real[PATH_MAX];
    const char* const names[] = {path, realpath(path, real)};
    for (int i = 0; i < 2; ++i) {
        if (!names[i]) continue;
        char* root = g_roots[g_root_count++];
        snprintf(root, PATH_MAX, "%s", names[i]);
        for (size_t n = strlen(root); n > 1 && root[n - 1] == '/';) root[--n] = 0;
    }
}

static int under(const char* path, const char* root) {
    const size_t n = strlen(root);
    return strncmp(path, root, n) == 0 && (path[n] == 0 || path[n] == '/');
}

static int is_host_path(const char* path) {
    for (int i = 0; i < g_root_count; ++i)
        if (under(path, g_roots[i])) return 1;
    return 0;
}

// The mounts of direct/src/hle/entry.cpp: /data, the shared storage with its
// link /sdcard, and an empty system root. Devices have no host file.
static int resolve(const char* path, char* host, char* guest) {
    while (path[0] == '/' && path[1] == '/') ++path;
    if (under(path, "/sdcard")) snprintf(guest, PATH_MAX, "/storage/emulated/0%s", path + strlen("/sdcard"));
    else snprintf(guest, PATH_MAX, "%s", path);
    if (under(guest, "/dev")) return 0;
    if (under(guest, "/storage/emulated/0")) snprintf(host, kHostPath, "%s/guest/sdcard%s", g_work, guest + strlen("/storage/emulated/0"));
    else if (under(guest, "/data")) snprintf(host, kHostPath, "%s/guest%s", g_work, guest);
    else snprintf(host, kHostPath, "%s/guest/hle-root%s", g_work, guest);
    return 1;
}

static jboolean JNICALL native_is_host_path(JNIEnv* env, jclass cls, jstring text) {
    (void)cls;
    const char* path = (*env)->GetStringUTFChars(env, text, NULL);
    const int host = is_host_path(path);
    (*env)->ReleaseStringUTFChars(env, text, path);
    return host ? JNI_TRUE : JNI_FALSE;
}

static jstring JNICALL native_host_path(JNIEnv* env, jclass cls, jstring text) {
    (void)cls;
    char host[kHostPath], guest[PATH_MAX];
    const char* path = (*env)->GetStringUTFChars(env, text, NULL);
    jstring out = text;
    if (!is_host_path(path)) {
        ++g_mapped;
        out = resolve(path, host, guest) ? (*env)->NewStringUTF(env, host) : NULL;
    }
    (*env)->ReleaseStringUTFChars(env, text, path);
    return out;
}

// AxrbPaths.query: attributes, length or time of the last change.
static jlong JNICALL native_query(JNIEnv* env, jclass cls, jstring text, jint what) {
    (void)cls;
    char host[kHostPath], guest[PATH_MAX];
    struct stat st;
    const char* path = (*env)->GetStringUTFChars(env, text, NULL);
    const int known = resolve(path, host, guest), found = known && stat(host, &st) == 0;
    (*env)->ReleaseStringUTFChars(env, text, path);
    if (!known || (found && !S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode))) return INT64_MIN;
    if (!found) return 0;
    if (what == 0) return S_ISDIR(st.st_mode) ? 5 : 3;
#ifdef __APPLE__
    const struct timespec modified = st.st_mtimespec;
#else
    const struct timespec modified = st.st_mtim;
#endif
    return what == 1 ? (jlong)st.st_size : (jlong)modified.tv_sec * 1000 + modified.tv_nsec / 1000000;
}

static jstring JNICALL native_canonical_path(JNIEnv* env, jclass cls, jstring text) {
    (void)cls;
    char host[kHostPath], guest[PATH_MAX];
    const char* path = (*env)->GetStringUTFChars(env, text, NULL);
    jstring out = text;
    if (!is_host_path(path)) {
        resolve(path, host, guest);
        out = (*env)->NewStringUTF(env, guest);
    }
    (*env)->ReleaseStringUTFChars(env, text, path);
    return out;
}

// Guest descriptors: numbers that are not the host's.
enum { kFirstFd = 5000, kFds = 16 };
static int g_fds[kFds];

static jint JNICALL pfd_open(JNIEnv* env, jclass cls, jstring text, jint mode) {
    (void)cls;
    char host[kHostPath], guest[PATH_MAX];
    const char* path = (*env)->GetStringUTFChars(env, text, NULL);
    const int access = (mode & 0x30000000) == 0x10000000 ? O_RDONLY : (mode & 0x30000000) == 0x20000000 ? O_WRONLY : O_RDWR;
    const int fd = resolve(path, host, guest) ? open(host, access | (mode & 0x08000000 ? O_CREAT : 0) | (mode & 0x04000000 ? O_TRUNC : 0), 0660) : -1;
    const int error = errno;
    (*env)->ReleaseStringUTFChars(env, text, path);
    if (fd < 0) return -error;
    for (int i = 0; i < kFds; ++i)
        if (!g_fds[i]) return g_fds[i] = fd, kFirstFd + i;
    return -EMFILE;
}

static void JNICALL pfd_close(JNIEnv* env, jclass cls, jint fd) {
    (void)env, (void)cls;
    if (fd < kFirstFd || fd >= kFirstFd + kFds || !g_fds[fd - kFirstFd]) return;
    close(g_fds[fd - kFirstFd]);
    g_fds[fd - kFirstFd] = 0;
}

static jlong JNICALL fd_host_handle(JNIEnv* env, jclass cls, jint fd) {
    (void)env, (void)cls;
    return fd >= kFirstFd && fd < kFirstFd + kFds && g_fds[fd - kFirstFd] ? dup(g_fds[fd - kFirstFd]) : -1;
}

static jint JNICALL test_mapped(JNIEnv* env, jclass cls) {
    (void)env, (void)cls;
    return g_mapped;
}

// What the guest's GetIntField/SetIntField of "descriptor" do with the JDK's field.
static jfieldID descriptor_field(JNIEnv* env, jobject fd) { return (*env)->GetFieldID(env, (*env)->GetObjectClass(env, fd), "handle", "J"); }
static jint JNICALL test_get_descriptor(JNIEnv* env, jclass cls, jobject fd) {
    (void)cls;
    return (*env)->GetIntField(env, fd, descriptor_field(env, fd));
}
static void JNICALL test_set_descriptor(JNIEnv* env, jclass cls, jobject fd, jint value) {
    (void)cls;
    (*env)->SetIntField(env, fd, descriptor_field(env, fd), value);
}

static int failed(JNIEnv* env, const char* what) {
    fprintf(stderr, "jvm_host: %s\n", what);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionDescribe(env);
    return 1;
}

static int register_all(JNIEnv* env, const char* name, const JNINativeMethod* methods, int count) {
    jclass cls = (*env)->FindClass(env, name);
    return cls && (*env)->RegisterNatives(env, cls, methods, count) == JNI_OK;
}

static int run_test(JNIEnv* env, const char* method) {
    jclass test = (*env)->FindClass(env, "FrameworkUnixTest");
    jmethodID id = test ? (*env)->GetStaticMethodID(env, test, method, "(Ljava/lang/String;)V") : NULL;
    if (!id) return failed(env, method);
    (*env)->CallStaticVoidMethod(env, test, id, (*env)->NewStringUTF(env, g_work));
    return (*env)->ExceptionCheck(env) ? failed(env, method) : 0;
}

int main(int argc, char** argv) {
    if (argc != 5) return fprintf(stderr, "usage: jvm_host JDK_HOME FRAMEWORK_DIR TEST_CLASSES WORK_DIR\n"), 2;
    const char *jdk = argv[1], *framework = argv[2], *classes = argv[3];
    snprintf(g_work, sizeof g_work, "%s", argv[4]);
    const char* temporary = getenv("TMPDIR") && *getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
    add_host_root(jdk);
    add_host_root(framework);
    add_host_root(temporary);
    add_host_root(g_work);

    char library[PATH_MAX];
    snprintf(library, sizeof library, "%s/lib/server/" LIBJVM, jdk);
    void* jvm = dlopen(library, RTLD_NOW | RTLD_GLOBAL);
    if (!jvm) return fprintf(stderr, "jvm_host: %s\n", dlerror()), 1;
    jint(JNICALL * create)(JavaVM**, void**, void*) = (jint(JNICALL*)(JavaVM**, void**, void*))dlsym(jvm, "JNI_CreateJavaVM");

    static char classpath[3 * PATH_MAX], app_jar[2 * PATH_MAX], patch[2 * PATH_MAX], temp[2 * PATH_MAX];
    snprintf(classpath, sizeof classpath, "-Djava.class.path=%s/framework.jar:%s", framework, classes);
    snprintf(app_jar, sizeof app_jar, "-Daxrb.appJar=%s/framework.jar", framework);
    snprintf(patch, sizeof patch, "--patch-module=java.base=%s/java-base-patch.jar", framework);
    snprintf(temp, sizeof temp, "-Djava.io.tmpdir=%s", temporary);
    char* const texts[] = {
        classpath,
        app_jar,
        "-Dfile.encoding=UTF-8",
        "-Djava.awt.headless=true",
        "-Djava.nio.file.spi.DefaultFileSystemProvider=com.axrb.runtime.GuestFileSystemProvider",
        "-Xrs",
        "-XX:-UsePerfData",
        "-XX:+UseG1GC",
        "-Xss2m",
        "-XX:+UnlockDiagnosticVMOptions",
        "-XX:-BytecodeVerificationRemote",
        "--add-opens=java.base/java.io=ALL-UNNAMED",
        "--add-opens=java.base/java.lang=ALL-UNNAMED",
        "--add-opens=java.base/java.lang.reflect=ALL-UNNAMED",
        "--add-opens=java.base/java.nio=ALL-UNNAMED",
        "--add-opens=java.base/java.net=ALL-UNNAMED",
        "--enable-native-access=ALL-UNNAMED",
        "-Xlog:jni+resolve=off",
        patch,
        temp,
    };
    enum { kOptions = sizeof texts / sizeof *texts };
    JavaVMOption options[kOptions] = {{0}};
    for (int i = 0; i < kOptions; ++i) options[i].optionString = texts[i];
    JavaVMInitArgs args = {JNI_VERSION_21, kOptions, options, JNI_FALSE};
    JavaVM* vm = NULL;
    JNIEnv* env = NULL;
    const jint result = create(&vm, (void**)&env, &args);
    if (result != JNI_OK) return fprintf(stderr, "jvm_host: JNI_CreateJavaVM failed (%d)\n", result), 1;

    // Before the natives are there, every path is the host's.
    if (run_test(env, "beforeMapping")) return 1;

    const JNINativeMethod paths[] = {
        {"hostPath", "(Ljava/lang/String;)Ljava/lang/String;", (void*)native_host_path},
        {"canonicalPath", "(Ljava/lang/String;)Ljava/lang/String;", (void*)native_canonical_path},
        {"queryPath", "(Ljava/lang/String;I)J", (void*)native_query},
        {"isHostPath", "(Ljava/lang/String;)Z", (void*)native_is_host_path},
    };
    const JNINativeMethod files[] = {{"nativeHostPath", "(Ljava/lang/String;)Ljava/lang/String;", (void*)native_host_path}};
    const JNINativeMethod descriptors[] = {{"nativeHostHandle", "(I)J", (void*)fd_host_handle}};
    const JNINativeMethod parcel[] = {{"nativeOpen", "(Ljava/lang/String;I)I", (void*)pfd_open}, {"nativeClose", "(I)V", (void*)pfd_close}};
    const JNINativeMethod test[] = {
        {"mapped", "()I", (void*)test_mapped},
        {"getDescriptor", "(Ljava/io/FileDescriptor;)I", (void*)test_get_descriptor},
        {"setDescriptor", "(Ljava/io/FileDescriptor;I)V", (void*)test_set_descriptor},
    };
    if (!register_all(env, "java/io/AxrbPaths", paths, 4) || !register_all(env, "com/axrb/runtime/GuestFiles", files, 1) ||
        !register_all(env, "com/axrb/runtime/FileDescriptors", descriptors, 1) ||
        !register_all(env, "android/os/ParcelFileDescriptor", parcel, 2) || !register_all(env, "FrameworkUnixTest", test, 3))
        return failed(env, "a native has no method");
    jclass mapping = (*env)->FindClass(env, "java/io/AxrbPaths");
    (*env)->SetStaticBooleanField(env, mapping, (*env)->GetStaticFieldID(env, mapping, "enabled", "Z"), JNI_TRUE);
    if (run_test(env, "run")) return 1;
    (*vm)->DestroyJavaVM(vm);
    return 0;
}
