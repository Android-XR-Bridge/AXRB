#include "container_plan.h"

#include <charconv>

namespace axrb::hle {

bool ContainerPlan::has_module(const std::string& name) const {
    for (const Module* m : modules)
        if (m->name == name) return true;
    return false;
}

const char* etc2_textures_name(Etc2Textures textures) {
    switch (textures) {
        case Etc2Textures::kSmall: return "small";
        case Etc2Textures::kOff: return "off";
        default: return "exact";
    }
}

bool parse_etc2_textures(const std::string& name, Etc2Textures& textures) {
    for (Etc2Textures t : {Etc2Textures::kExact, Etc2Textures::kSmall, Etc2Textures::kOff})
        if (name == etc2_textures_name(t)) {
            textures = t;
            return true;
        }
    return false;
}

bool parse_size(const std::string& text, int& width, int& height) {
    const size_t x = text.find('x');
    if (x == std::string::npos) return false;
    int w = 0, h = 0;
    const char* begin = text.data();
    const char* end = begin + text.size();
    auto [p, ec] = std::from_chars(begin, begin + x, w);
    if (ec != std::errc() || p != begin + x) return false;
    auto [q, ec2] = std::from_chars(begin + x + 1, end, h);
    if (ec2 != std::errc() || q != end) return false;
    if (w < 64 || h < 64 || w > 16384 || h > 16384) return false;
    width = w;
    height = h;
    return true;
}

bool plan_container(const ContainerRequest& request, const AppTraits& app, ContainerPlan& plan, std::string& error) {
    ContainerPlan p;
    if (request.module == "auto") {
        for (const Module& m : modules()) {
            std::string why;
            if (!m.detect || !m.detect(app, why)) continue;
            p.modules.push_back(&m);
            p.reason += (p.reason.empty() ? "" : "; ") + m.name + ": " + why;
        }
        if (p.modules.empty()) p.reason = "no module needed";
    } else if (request.module == "none") {
        p.reason = "modules turned off";
    } else {
        for (size_t at = 0; at <= request.module.size();) {
            size_t end = request.module.find(',', at);
            if (end == std::string::npos) end = request.module.size();
            const std::string name = request.module.substr(at, end - at);
            at = end + 1;
            const Module* m = find_module(name);
            if (!m) {
                error = "unknown module \"" + name + "\" (in this build:";
                for (const Module& known : modules()) error += " " + known.name;
                error += modules().empty() ? " none)" : ")";
                return false;
            }
            if (!p.has_module(name)) p.modules.push_back(m);
        }
        p.reason = "asked for";
    }

    // The device and the display are the first module's that has a say.
    DisplayKind display = DisplayKind::kAuto;
    for (const Module* m : p.modules) {
        if (m->profile && request.profile == "auto") {
            p.profile = m->profile();
            display = m->display;
            break;
        }
        if (display == DisplayKind::kAuto) display = m->display;
    }
    if (request.profile == "auto" && app.portrait && display == DisplayKind::kAuto) p.profile = phone_profile();
    if (request.profile != "auto") {
        bool found = false;
        std::string names;
        for (const DeviceProfile& known : device_profiles()) {
            names += " " + known.name;
            if (known.name != request.profile) continue;
            p.profile = known;
            found = true;
        }
        if (!found) {
            error = "unknown profile \"" + request.profile + "\" (in this build:" + names + ")";
            return false;
        }
    }
    if (request.display != DisplayKind::kAuto) display = request.display;
    p.display = display == DisplayKind::kAuto ? DisplayKind::kWindow : display;
    p.textures = request.textures;

    if (request.width > 0 && request.height > 0) {
        p.profile.width = request.width;
        p.profile.height = request.height;
        p.sized = true;
    }
    if (request.density > 0) {
        if (request.density < 72 || request.density > 960) {
            error = "density " + std::to_string(request.density) + " is not 72..960";
            return false;
        }
        p.profile.density = request.density;
        p.sized = true;
    }
    if (request.audio != "auto" && request.audio != "device" && request.audio != "wasapi" && request.audio != "none") {
        error = "unknown audio output \"" + request.audio + "\" (auto, device, none)";
        return false;
    }
    p.audio = request.audio != "none";
    if (request.code_cache != "on" && request.code_cache != "off") {
        error = "unknown setting for the experimental code cache \"" + request.code_cache + "\" (on, off)";
        return false;
    }
    p.code_cache = request.code_cache == "on";
    plan = std::move(p);
    return true;
}

}  // namespace axrb::hle
