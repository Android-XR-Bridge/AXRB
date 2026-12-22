// The XR module: apps made for Meta Quest and other OpenXR headsets. This is
// its description; its libraries (libopenxr_loader.so on the PC's OpenXR
// runtime, Meta's Platform SDK) are in xr_libraries.cpp.

#include "xr_libraries.h"

#include "../module.h"

namespace axrb::hle {

namespace {

// A Meta Quest 3 (Horizon OS on Android 12L), as the games this module runs
// were made for; Meta's SDKs refuse to start on other devices.
DeviceProfile quest3_profile() {
    DeviceProfile p;
    p.name = "quest3";
    p.manufacturer = "Oculus";
    p.brand = "oculus";
    p.model = "Quest 3";
    p.device = p.product = p.board = p.hardware = "eureka";
    p.platform = "kalama";
    p.soc_manufacturer = "QTI";
    p.soc_model = "SXR2230P";
    p.build_id = "SQ3A.220605.009.A1";
    p.fingerprint = "oculus/eureka/eureka:12/SQ3A.220605.009.A1/1:user/release-keys";
    // An eye buffer's worth of portrait panel, at the density Quest reports.
    p.width = 1832;
    p.height = 1920;
    p.density = 320;
    p.refresh_rate = 90.0f;
    // A Quest 3 has 8 GiB; far more changes engine quality tiers, far less
    // makes them refuse to start.
    p.max_memory = 8ull << 30;
    p.gles_version = 0x00030002;
    // VR head tracking, Vulkan 1.1 at hardware level 1 (engines choose their
    // renderer by these), and the input and screens the runtime offers.
    p.features = {
        {"android.hardware.touchscreen"}, {"android.hardware.faketouch"}, {"android.hardware.screen.landscape"},
        {"android.hardware.vr.headtracking", 1}, {"android.hardware.vr.high_performance"},
        {"android.software.vr.mode"}, {"oculus.software.handtracking"}, {"oculus.software.overlay_keyboard"},
        {"android.hardware.vulkan.level", 1}, {"android.hardware.vulkan.version", 0x00401000},
        {"android.hardware.vulkan.compute"}, {"android.hardware.opengles.aep"},
        {"android.hardware.audio.output"}, {"android.hardware.microphone"}, {"android.hardware.wifi"}, {"android.software.webview"},
    };
    p.properties = {{"sys.oculus.device_name", "Quest 3"}};
    // Native code sees the landscape panel Quest's launcher gives 2D apps.
    p.native_configuration = NativeConfiguration{2 /* landscape */, 3 /* large */, 1280, 720, 720};
    return p;
}

bool detect(const AppTraits& app, std::string& reason) {
    for (const char* category : {"com.oculus.intent.category.VR", "org.khronos.openxr.intent.category.IMMERSIVE_HMD"})
        if (app.has_category(category)) {
            reason = std::string("activity category ") + category;
            return true;
        }
    for (const char* library : {"libopenxr_loader.so", "libopenxr_forwardloader.so", "libOVRPlugin.so", "libvrapi.so",
                                "libovrplatformloader.so"})
        if (app.has_library(library)) {
            reason = library;
            return true;
        }
    // Only when the app cannot do without: phone apps list VR features as optional.
    for (const std::string& feature : app.required_features)
        if (feature == "android.hardware.vr.headtracking" || feature == "android.hardware.xr.immersive" ||
            feature.rfind("oculus.", 0) == 0 || feature.rfind("com.oculus.", 0) == 0) {
            reason = "required feature " + feature;
            return true;
        }
    return false;
}

}  // namespace

Module xr_module() {
    Module m;
    m.name = "xr";
    m.description = "OpenXR headsets: libopenxr_loader.so on the PC's OpenXR runtime, Meta's Platform SDK";
    m.detect = &detect;
    m.profile = &quest3_profile;
    m.display = DisplayKind::kNone;
    // (Host libraries are found by their file name in any directory.)
    m.jvm_options = {"-Daxrb.providers=com.axrb.xr.OpenXrRuntimeBroker",
                     std::string("-Daxrb.openxr.runtime=/system/lib64/") + xr::kRuntimeLibrary};
    return m;
}

}  // namespace axrb::hle
