#include "container_store.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iterator>
#include <system_error>

namespace axrb::hle {

namespace fs = std::filesystem;

namespace {

// The record's texts, in one place for reading and writing; the settings follow them.
struct Field {
    const char* key;
    std::string Container::*text;
};
constexpr Field kFields[] = {
    {"package", &Container::package},
    {"label", &Container::label},
    {"version_name", &Container::version_name},
    {"converter", &Container::converter},
};

constexpr LaunchSetting kSettings[] = {
    {"profile", "--profile", "auto|desktop|phone|...", &LaunchSettings::profile},
    {"module", "--module", "auto|none|...", &LaunchSettings::module},
    {"display", "--display", "auto|window|headless|none", &LaunchSettings::display},
    {"textures", "--textures", "exact|small|off", &LaunchSettings::textures},
    {"size", "--size", "WIDTHxHEIGHT", &LaunchSettings::size},
    {"density", "--density", "DPI", &LaunchSettings::density},
    {"audio", "--audio", "auto|device|none", &LaunchSettings::audio},
    {"code_cache", "--code-cache", "on|off (experimental)", &LaunchSettings::code_cache},
    {"activity", "--launch", "ACTIVITY", &LaunchSettings::activity},
};

bool failed(const std::error_code& ec, const fs::path& path, std::string& error) {
    if (!ec) return false;
    const auto name = path.u8string();
    error = std::string(name.begin(), name.end()) + ": " + ec.message();
    return true;
}

}  // namespace

std::span<const LaunchSetting> launch_settings() { return kSettings; }

void LaunchSettings::override_with(const LaunchSettings& other) {
    for (const LaunchSetting& s : kSettings)
        if (!(other.*s.text).empty()) this->*s.text = other.*s.text;
}

std::vector<std::string> LaunchSettings::arguments() const {
    std::vector<std::string> out;
    for (const LaunchSetting& s : kSettings) {
        if ((this->*s.text).empty()) continue;
        out.push_back(s.option);
        out.push_back(this->*s.text);
    }
    return out;
}

bool LaunchSettings::request(ContainerRequest& request, std::string& error) const {
    ContainerRequest r;
    if (!profile.empty()) r.profile = profile;
    if (!module.empty()) r.module = module;
    if (!audio.empty()) r.audio = audio;
    if (!code_cache.empty()) r.code_cache = code_cache;
    if (!display.empty() && !parse_display_kind(display.c_str(), r.display)) {
        error = "unknown display \"" + display + "\" (auto, window, headless, none)";
        return false;
    }
    if (!textures.empty() && !parse_etc2_textures(textures, r.textures)) {
        error = "unknown textures \"" + textures + "\" (exact, small, off)";
        return false;
    }
    if (!size.empty() && !parse_size(size, r.width, r.height)) {
        error = "size \"" + size + "\" is not WIDTHxHEIGHT";
        return false;
    }
    if (!density.empty()) {
        const char* end = density.data() + density.size();
        const auto [p, ec] = std::from_chars(density.data(), end, r.density);
        if (ec != std::errc() || p != end || r.density <= 0) {
            error = "density \"" + density + "\" is not a number";
            return false;
        }
    }
    request = std::move(r);
    return true;
}

bool valid_container_name(const std::string& name) {
    if (name.empty() || name.size() > 128) return false;
    auto alphanumeric = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); };
    if (!alphanumeric(name.front()) || name.back() == '.') return false;
    if (!std::all_of(name.begin(), name.end(), [&](char c) { return alphanumeric(c) || c == '.' || c == '_' || c == '-'; })) return false;
    std::string stem = name.substr(0, name.find('.'));
    std::transform(stem.begin(), stem.end(), stem.begin(), [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c; });
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL") return false;
    return !(stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] >= '0' && stem[3] <= '9');
}

std::string write_record(const Container& container) {
    std::string out = "version_code=" + std::to_string(container.version_code) + "\n";
    const auto add = [&out](const char* key, std::string value) {
        // A label may hold anything; a line may not.
        std::erase_if(value, [](char ch) { return static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f; });
        if (!value.empty()) out += std::string(key) + "=" + value + "\n";
    };
    for (const Field& f : kFields) add(f.key, container.*f.text);
    for (const LaunchSetting& s : kSettings) add(s.key, container.settings.*s.text);
    return out;
}

bool read_record(const std::string& text, Container& container) {
    Container c;
    c.name = container.name;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "version_code") std::from_chars(value.data(), value.data() + value.size(), c.version_code);
        for (const Field& f : kFields)
            if (key == f.key) c.*f.text = value;
        for (const LaunchSetting& s : kSettings)
            if (key == s.key) c.settings.*s.text = value;
    }
    if (c.package.empty()) return false;
    container = std::move(c);
    return true;
}

namespace {
bool load(const ContainerStore& store, const std::string& name, Container& container) {
    if (!valid_container_name(name)) return false;
    std::ifstream file(store.directory(name) / "container.txt", std::ios::binary);
    if (!file) return false;
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    container.name = name;
    return read_record(text, container);
}
}  // namespace

std::vector<Container> ContainerStore::list() const {
    std::vector<Container> out;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(root_, ec)) {
        const auto name = entry.path().filename().u8string();
        Container c;
        if (load(*this, std::string(name.begin(), name.end()), c)) out.push_back(std::move(c));
    }
    std::sort(out.begin(), out.end(), [](const Container& a, const Container& b) { return a.name < b.name; });
    return out;
}

bool ContainerStore::find(const std::string& name_or_package, Container& container, std::string& error) const {
    if (load(*this, name_or_package, container)) return true;
    int found = 0;
    for (Container& c : list()) {
        if (c.package != name_or_package) continue;
        container = std::move(c);
        ++found;
    }
    if (found == 1) return true;
    error = found ? "several containers have " + name_or_package + "; name one of them" : "no container " + name_or_package;
    return false;
}

bool ContainerStore::save(const Container& c, std::string& error) const {
    const fs::path path = directory(c.name) / "container.txt", next = directory(c.name) / "container.new";
    {
        std::ofstream file(next, std::ios::binary | std::ios::trunc);
        file << write_record(c);
        file.close();
        if (!file) {
            error = "cannot write the container's record";
            return false;
        }
    }
    std::error_code ec;
    fs::rename(next, path, ec);
    return !failed(ec, path, error);
}

bool ContainerStore::commit(const Container& c, std::string& error, const fs::path& obb) const {
    const fs::path app = directory(c.name) / "app", old = directory(c.name) / "app.old";
    std::error_code ec;
    // Back from a commit that was cut short: the version, or its expansion files.
    if (!fs::exists(app, ec)) fs::rename(old, app, ec);
    else if (!fs::exists(app / "obb", ec)) fs::rename(old / "obb", app / "obb", ec);
    fs::remove_all(old, ec);
    if (failed(ec, old, error)) return false;
    const bool update = fs::exists(app, ec);
    if (update) {
        fs::rename(app, old, ec);
        if (failed(ec, app, error)) return false;
    }
    fs::rename(staging(c.name), app, ec);
    bool ok = !failed(ec, app, error), moved = false;
    const fs::path from = obb.empty() ? old / "obb" : obb;
    if (ok && !fs::exists(app / "obb", ec) && (!obb.empty() || fs::exists(from, ec))) {
        fs::rename(from, app / "obb", ec);
        ok = moved = !failed(ec, from, error);
    }
    if (!ok || !save(c, error)) {
        std::error_code ignored;
        if (moved) fs::rename(app / "obb", from, ec);
        if (moved && ec) return false;  // not without the expansion files
        fs::remove_all(app, ignored);
        if (update) fs::rename(old, app, ignored);  // back to the version that was there
        return false;
    }
    fs::remove_all(old, ec);  // left for the next time if something still reads it
    return true;
}

bool ContainerStore::remove(const std::string& name, std::string& error) const {
    Container c;
    if (!load(*this, name, c)) {
        error = "no container " + name;
        return false;
    }
    // The record goes last: what cannot be removed stays a container.
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(directory(name), ec)) {
        if (entry.path().filename() == "container.txt") continue;
        fs::remove_all(entry.path(), ec);
        if (failed(ec, entry.path(), error)) return false;
    }
    fs::remove_all(directory(name), ec);
    return !failed(ec, directory(name), error);
}

bool ContainerStore::clear_data(const std::string& name, std::string& error) const {
    Container c;
    if (!load(*this, name, c)) {
        error = "no container " + name;
        return false;
    }
    std::error_code ec;
    fs::remove_all(data(name), ec);
    return !failed(ec, data(name), error);
}

}  // namespace axrb::hle
