#pragma once
// Which device, modules, display and audio an app gets: what was asked for,
// completed by what the APK is. Pure, so the runtime and the container tool
// come to the same answer and tests can check it.

#include "module.h"

#include <string>
#include <vector>

namespace axrb::hle {

// How OpenGL ES keeps ETC2 and EAC textures, which PC GPUs do not read
// (angle_vulkan.cpp).
enum class Etc2Textures {
    kExact,  // decoded by the GPU, without loss
    kSmall,  // as BC, in the size they have in the app, with a little loss
    kOff,    // by ANGLE, which decodes them on the app's thread
};
const char* etc2_textures_name(Etc2Textures textures);
bool parse_etc2_textures(const std::string& name, Etc2Textures& textures);

struct ContainerRequest {
    std::string profile = "auto";  // or a device profile's name
    std::string module = "auto";   // "none", or module names separated by commas
    DisplayKind display = DisplayKind::kAuto;
    Etc2Textures textures = Etc2Textures::kExact;
    int width = 0, height = 0, density = 0;  // 0: the profile's
    std::string audio = "auto";    // "device" (or its old name "wasapi") or "none"; auto is the device
    std::string code_cache = "off";  // or "on": translated code is kept between starts (../code_store.h). Experimental
};

struct ContainerPlan {
    DeviceProfile profile = desktop_profile();
    std::vector<const Module*> modules;
    std::string reason;     // why the modules were chosen
    DisplayKind display = DisplayKind::kWindow;
    Etc2Textures textures = Etc2Textures::kExact;
    bool sized = false;     // the display's size or density was asked for: use it as it is
    bool audio = true;
    bool code_cache = false;

    bool has_module(const std::string& name) const;
};

// False with an error for a request that names something unknown.
bool plan_container(const ContainerRequest& request, const AppTraits& app, ContainerPlan& plan, std::string& error);

// "1280x800"; false unless both are 64..16384.
bool parse_size(const std::string& text, int& width, int& height);

}  // namespace axrb::hle
