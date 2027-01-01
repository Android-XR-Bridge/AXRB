#include "module.h"

#include <cstring>

namespace axrb::hle {

#if AXRB_HLE_XR
Module xr_module();  // xr/xr_module.cpp
#endif

const std::vector<Module>& modules() {
    static const std::vector<Module> all = {
#if AXRB_HLE_XR
        xr_module(),
#endif
    };
    return all;
}

const Module* find_module(const std::string& name) {
    for (const Module& m : modules())
        if (m.name == name) return &m;
    return nullptr;
}

std::vector<DeviceProfile> device_profiles() {
    std::vector<DeviceProfile> all = {desktop_profile(), phone_profile()};
    for (const Module& m : modules())
        if (m.profile) all.push_back(m.profile());
    return all;
}

const char* display_kind_name(DisplayKind kind) {
    switch (kind) {
        case DisplayKind::kWindow: return "window";
        case DisplayKind::kHeadless: return "headless";
        case DisplayKind::kNone: return "none";
        default: return "auto";
    }
}

bool parse_display_kind(const char* text, DisplayKind& kind) {
    for (DisplayKind k : {DisplayKind::kAuto, DisplayKind::kWindow, DisplayKind::kHeadless, DisplayKind::kNone})
        if (std::strcmp(text, display_kind_name(k)) == 0) {
            kind = k;
            return true;
        }
    return false;
}

}  // namespace axrb::hle
