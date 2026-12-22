#pragma once
// The device an app sees: its identity (android.os.Build, ro.product.*), its
// screen, its memory and its system features. The core of the runtime knows
// one kind of device, a Windows PC running a container; modules (module.h)
// bring others, such as the XR module's headset.
//
// Pure data: no guest, no JVM. Shared by the runtime, the container tool and
// their tests.

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace axrb::hle {

// The Android version the framework (direct/framework) implements, whatever
// the device: Android 12L.
constexpr int kAndroidSdk = 32;
constexpr const char* kAndroidRelease = "12";

struct SystemFeature {
    std::string name;
    int version = 0;
};

// AConfiguration's values when they are not derived from the display.
struct NativeConfiguration {
    int32_t orientation, screen_size, width_dp, height_dp, smallest_dp;
};

struct DeviceProfile {
    std::string name;  // what --profile takes
    std::string manufacturer, brand, model, device, product, board, hardware, platform;
    std::string soc_manufacturer, soc_model, build_id, fingerprint;

    // The default display.
    int width = 1280, height = 800, density = 160;
    float refresh_rate = 60.0f;

    // The most memory reported, as engines pick quality tiers by it; 0: the PC's.
    uint64_t max_memory = 0;
    int gles_version = 0x00030000;  // FeatureInfo.reqGlEsVersion
    std::vector<SystemFeature> features;
    std::vector<std::pair<std::string, std::string>> properties;  // system properties beside the ones above
    std::optional<NativeConfiguration> native_configuration;
};

// The core's own devices.
DeviceProfile desktop_profile();  // a landscape window
DeviceProfile phone_profile();    // the same device with a portrait, phone-sized window

// The system properties (__system_property_get, getprop) of a device.
std::vector<std::pair<std::string, std::string>> system_properties(const DeviceProfile& profile);
// JVM options that give the framework's Java side the same device.
std::vector<std::string> framework_options(const DeviceProfile& profile);
// "name=version;name=version", as the framework reads it (axrb.features).
std::string feature_list(const DeviceProfile& profile);

}  // namespace axrb::hle
