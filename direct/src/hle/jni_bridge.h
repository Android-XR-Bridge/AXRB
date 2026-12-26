#pragma once
// HotSpot inside the HLE runtime: the JVM, the JNI bridge for guest native
// code (jni_guest.cpp) and the framework's host natives (framework_natives.cpp).

#include "device_profile.h"

#include "../kernel.h"

#include <cstdint>
#include <string>
#include <vector>

struct JavaVM_;
struct JNIEnv_;
typedef JavaVM_ JavaVM;
typedef JNIEnv_ JNIEnv;

namespace axrb::hle {

struct Library;

namespace jni {

// libnativehelper.so (JNI_GetCreatedJavaVMs), registered at start-up.
void register_libnativehelper();
// Installs the guest JNIEnv/JavaVM tables for a created VM.
void install(JavaVM* vm);
// The guest JNIEnv* of a thread (made on first use) and the guest JavaVM*.
uint64_t guest_env(GuestThread& thread);
uint64_t guest_vm();
JavaVM* host_vm();
// The app's class loader (a jobject), used for FindClass from native code.
void set_app_class_loader(void* loader);
// The calling thread's HotSpot JNIEnv (attached on first use).
JNIEnv* host_env();
// The calling Java thread as a guest thread. Null, with an OutOfMemoryError
// thrown, if there are too many threads: Android throws it when the thread is
// started (art/runtime/thread.cc, CreateNativeThread), here a Java thread needs
// a guest thread from its first call of native code.
GuestThread* java_guest_thread(JNIEnv* env);
// An x64 function HotSpot can call for a guest native method with this JNI
// signature.
void* native_stub(uint64_t guest_function, const char* signature, bool is_static);

}  // namespace jni

struct JvmOptions {
    std::wstring jdk;                     // JDK or JRE directory (bin/server/jvm.dll)
    std::vector<std::wstring> classpath;  // framework.jar, the converted app
    std::vector<std::string> options;     // extra -X/-D options
    std::wstring app_jar;                 // the app's converted code (axrb.appJar)
    std::wstring java_base_patch;         // java-base-patch.jar
    std::string temporary_directory;      // the guest's, where File.createTempFile() puts its files
};

// Creates the JVM on the calling (main guest) thread and registers the
// framework's natives. False (logged) on failure.
bool start_jvm(const JvmOptions& options);

// What the framework needs to know about the app and the device.
struct AppEnvironment {
    std::string package;
    std::string application_class;  // empty: android.app.Application
    std::string activity;           // launcher activity class
    std::string label;
    std::string guest_apk;          // /data/app/<pkg>/base.apk
    std::wstring host_apk;
    std::wstring framework_res;     // host path of framework-res.apk
    std::string data_dir;           // /data/data/<pkg>
    int target_sdk = kAndroidSdk;
    int min_sdk = 1;
    DeviceProfile device;           // the device the app sees
};
void set_app_environment(const AppEnvironment& app);
const AppEnvironment& app_environment();
// Registers the framework natives with the created VM.
bool register_framework_natives(JNIEnv* env);
// Runs android.app.ActivityThread.main on the calling thread until the session ends.
int run_activity_thread();

// After a guest library is loaded for Java: binds its Java_* exports to native
// methods of classes visible to `loader` (a jobject ClassLoader), then calls
// JNI_OnLoad. Empty on success, else an error text.
std::string bind_library(GuestThread& thread, Library* library, void* loader);

}  // namespace axrb::hle
