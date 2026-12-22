// A headset app with an OpenXR loader of its own: the Khronos loader for
// Android as published, under a file name the runtime does not replace. The
// loader has to find AXRB's OpenXR runtime the documented way, through the
// runtime broker's content provider and xrNegotiateLoaderRuntimeInterface.
#include <android/log.h>
#include <android_native_app_glue.h>
#include <dlfcn.h>
#include <jni.h>

#include <cstring>
#include <vector>

#define XR_USE_PLATFORM_ANDROID 1
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#define RESULT(...) __android_log_print(ANDROID_LOG_INFO, "XrTest", "RESULT " __VA_ARGS__)

static void use_loader(android_app* app) {
    void* library = dlopen("libown_loader.so", RTLD_NOW);
    if (!library) {
        RESULT("dlopen=%s", dlerror());
        return;
    }
    auto gipa = reinterpret_cast<PFN_xrGetInstanceProcAddr>(dlsym(library, "xrGetInstanceProcAddr"));
    auto get = [&](XrInstance instance, const char* name) {
        PFN_xrVoidFunction fn = nullptr;
        const XrResult r = gipa(instance, name, &fn);
        if (XR_FAILED(r)) RESULT("missing=%s/%d", name, r);
        return fn;
    };
    XrLoaderInitInfoAndroidKHR init{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR, nullptr, app->activity->vm, app->activity->clazz};
    RESULT("init=%d", reinterpret_cast<PFN_xrInitializeLoaderKHR>(get(XR_NULL_HANDLE, "xrInitializeLoaderKHR"))(
                          reinterpret_cast<XrLoaderInitInfoBaseHeaderKHR*>(&init)));
    uint32_t n = 0;
    RESULT("enumerate=%d", reinterpret_cast<PFN_xrEnumerateInstanceExtensionProperties>(
                               get(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties"))(nullptr, 0, &n, nullptr));
    RESULT("extensions=%u", n);
    const char* extensions[] = {XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME, XR_FB_HAPTIC_PCM_EXTENSION_NAME};
    XrInstanceCreateInfoAndroidKHR android{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR, nullptr, app->activity->vm, app->activity->clazz};
    XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO, &android};
    strcpy(info.applicationInfo.applicationName, "own loader");
    info.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 34);
    info.enabledExtensionCount = 2;
    info.enabledExtensionNames = extensions;
    XrInstance instance = XR_NULL_HANDLE;
    RESULT("create=%d", reinterpret_cast<PFN_xrCreateInstance>(get(XR_NULL_HANDLE, "xrCreateInstance"))(&info, &instance));
    if (!instance) return;
    XrInstanceProperties properties{XR_TYPE_INSTANCE_PROPERTIES};
    reinterpret_cast<PFN_xrGetInstanceProperties>(get(instance, "xrGetInstanceProperties"))(instance, &properties);
    RESULT("runtime=%s", properties.runtimeName);
    RESULT("pcm=%s", get(instance, "xrGetDeviceSampleRateFB") ? "yes" : "no");
    RESULT("destroy=%d", reinterpret_cast<PFN_xrDestroyInstance>(get(instance, "xrDestroyInstance"))(instance));
}

void android_main(android_app* app) {
    use_loader(app);
    ANativeActivity_finish(app->activity);
    while (!app->destroyRequested) {
        int events = 0;
        android_poll_source* source = nullptr;
        if (ALooper_pollOnce(-1, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0 && source) source->process(app, source);
    }
}
