#include "device_profile.h"

namespace axrb::hle {

DeviceProfile desktop_profile() {
    DeviceProfile p;
    p.name = "desktop";
    p.manufacturer = "AXRB";
    p.brand = "axrb";
    p.model = "AXRB Container";
    p.device = p.product = "axrb_arm64";
    p.board = p.hardware = p.platform = "axrb";
    p.soc_manufacturer = p.soc_model = "unknown";
    p.build_id = "AXRB.12";
    p.fingerprint = "axrb/axrb_arm64/axrb_arm64:12/AXRB.12/1:user/release-keys";
    p.features = {
        // One pointer (the mouse), so no multitouch.
        {"android.hardware.touchscreen"}, {"android.hardware.faketouch"}, {"android.hardware.type.pc"},
        {"android.hardware.screen.landscape"}, {"android.hardware.screen.portrait"},
        {"android.hardware.vulkan.level", 1}, {"android.hardware.vulkan.version", 0x00401000},
        {"android.hardware.vulkan.compute"}, {"android.hardware.audio.output"}, {"android.hardware.microphone"},
        {"android.hardware.ethernet"}, {"android.hardware.wifi"},
    };
    return p;
}

DeviceProfile phone_profile() {
    DeviceProfile p = desktop_profile();
    p.name = "phone";
    p.width = 450;
    p.height = 900;
    p.density = 180;  // 400 x 800 dp
    std::erase_if(p.features, [](const SystemFeature& f) { return f.name == "android.hardware.type.pc"; });
    return p;
}

std::vector<std::pair<std::string, std::string>> system_properties(const DeviceProfile& p) {
    std::vector<std::pair<std::string, std::string>> all = {
        {"ro.product.manufacturer", p.manufacturer},
        {"ro.product.brand", p.brand},
        {"ro.product.model", p.model},
        {"ro.product.device", p.device},
        {"ro.product.name", p.product},
        {"ro.product.board", p.board},
        {"ro.hardware", p.hardware},
        {"ro.board.platform", p.platform},
        {"ro.build.version.sdk", std::to_string(kAndroidSdk)},
        {"ro.build.version.release", kAndroidRelease},
        {"ro.product.cpu.abi", "arm64-v8a"},
        {"ro.product.cpu.abilist", "arm64-v8a"},
        {"ro.product.cpu.abilist64", "arm64-v8a"},
        {"ro.build.fingerprint", p.fingerprint},
        {"ro.build.type", "user"},
        {"ro.debuggable", "0"},
        {"ro.opengles.version", std::to_string(p.gles_version)},
        {"ro.product.vendor.manufacturer", p.manufacturer},
        {"ro.product.vendor.model", p.model},
        {"ro.sf.lcd_density", std::to_string(p.density)},
    };
    all.insert(all.end(), p.properties.begin(), p.properties.end());
    return all;
}

std::string feature_list(const DeviceProfile& p) {
    std::string list;
    for (const SystemFeature& f : p.features) {
        if (!list.empty()) list += ';';
        list += f.name + "=" + std::to_string(f.version);
    }
    return list;
}

std::vector<std::string> framework_options(const DeviceProfile& p) {
    return {
        "-Daxrb.build.manufacturer=" + p.manufacturer,
        "-Daxrb.build.brand=" + p.brand,
        "-Daxrb.build.model=" + p.model,
        "-Daxrb.build.device=" + p.device,
        "-Daxrb.build.product=" + p.product,
        "-Daxrb.build.board=" + p.board,
        "-Daxrb.build.hardware=" + p.hardware,
        "-Daxrb.build.soc_manufacturer=" + p.soc_manufacturer,
        "-Daxrb.build.soc_model=" + p.soc_model,
        "-Daxrb.build.display=" + p.build_id,
        "-Daxrb.build.id=" + p.build_id,
        "-Daxrb.build.fingerprint=" + p.fingerprint,
        "-Daxrb.density=" + std::to_string(p.density),
        "-Daxrb.refreshRate=" + std::to_string(p.refresh_rate),
        "-Daxrb.gles=" + std::to_string(p.gles_version),
        "-Daxrb.features=" + feature_list(p),
    };
}

}  // namespace axrb::hle
