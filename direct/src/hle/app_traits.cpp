#include "app_traits.h"

#include "arun/res_table.h"
#include "arun/asset_set.h"
#include "arun/zip_reader.h"

#include <algorithm>
#include <set>

namespace axrb::hle {

namespace {

bool contains(const std::vector<std::string>& list, const std::string& name) {
    return std::find(list.begin(), list.end(), name) != list.end();
}

std::string utf8(const std::u16string& text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        uint32_t c = text[i];
        if (c >= 0xd800 && c < 0xdc00 && i + 1 < text.size() && text[i + 1] >= 0xdc00 && text[i + 1] < 0xe000)
            c = 0x10000 + ((c - 0xd800) << 10) + (text[++i] - 0xdc00);
        if (c < 0x80) out += static_cast<char>(c);
        else if (c < 0x800) out += {static_cast<char>(0xc0 | c >> 6), static_cast<char>(0x80 | (c & 63))};
        else if (c < 0x10000)
            out += {static_cast<char>(0xe0 | c >> 12), static_cast<char>(0x80 | (c >> 6 & 63)), static_cast<char>(0x80 | (c & 63))};
        else
            out += {static_cast<char>(0xf0 | c >> 18), static_cast<char>(0x80 | (c >> 12 & 63)),
                    static_cast<char>(0x80 | (c >> 6 & 63)), static_cast<char>(0x80 | (c & 63))};
    }
    return out;
}

// @string/x in the APK's own table, in the default configuration.
std::string string_resource(const arun::pkg::ZipReader& zip, uint32_t id) {
    const auto* entry = zip.Find("resources.arsc");
    if (!entry) return {};
    auto bytes = zip.Extract(*entry);
    if (!bytes.ok()) return {};
    auto table = arun::res::ResourceTable::Load(*bytes);
    if (!table.ok()) return {};
    arun::res::AssetSet assets;
    if (!assets.AddTable(table->get()).ok()) return {};
    arun::res::Config config;
    config.language = "en";
    config.sdk_version = 32;
    assets.SetConfig(config);
    auto value = assets.GetResource(id, true, 0);
    if (!value.ok() || !*value) return {};
    arun::res::Resolved resolved = **value;
    if (!assets.ResolveReference(&resolved).ok() || resolved.value.type != 3 /* TYPE_STRING */) return {};
    auto text = assets.PooledString(resolved.cookie, resolved.value.data);
    return text.ok() ? utf8(std::u16string(text->begin(), text->end())) : std::string();
}

}  // namespace

RunningApp& the_app() {
    static RunningApp app;
    return app;
}
void set_running_app(const AppTraits& traits, const std::wstring& data_directory) {
    static_cast<AppTraits&>(the_app()) = traits;
    the_app().data_directory = data_directory;
}
const RunningApp& running_app() { return the_app(); }

bool AppTraits::has_library(const std::string& name) const { return contains(libraries, name); }
bool AppTraits::has_category(const std::string& name) const { return contains(categories, name); }
bool AppTraits::has_feature(const std::string& name) const { return contains(features, name); }

bool read_app_traits(const std::wstring& apk, AppTraits& traits, std::string& error) {
    auto zip = arun::pkg::ZipReader::Open(apk);
    if (!zip.ok()) {
        error = "not a readable APK: " + std::string(zip.status().message());
        return false;
    }
    const auto* entry = zip->Find("AndroidManifest.xml");
    if (!entry) {
        error = "no AndroidManifest.xml in it";
        return false;
    }
    auto bytes = zip->Extract(*entry);
    if (!bytes.ok()) {
        error = "AndroidManifest.xml: " + std::string(bytes.status().message());
        return false;
    }
    auto manifest = arun::manifest::Parse(*bytes);
    if (!manifest.ok()) {
        error = std::string(manifest.status().message());
        return false;
    }
    AppTraits t;
    t.package = manifest->package;
    t.application_class = manifest->application_class;
    if (auto launcher = manifest->LauncherActivity(); launcher.ok()) t.launcher_activity = *launcher;
    t.version_name = manifest->version_name;
    t.version_code = manifest->version_code;
    t.min_sdk = manifest->min_sdk;
    t.target_sdk = manifest->target_sdk;
    t.features = manifest->uses_features;
    t.required_features = manifest->required_features;
    t.permissions = manifest->uses_permissions;
    for (const auto& activity : manifest->activities) {
        // ActivityInfo.SCREEN_ORIENTATION_{PORTRAIT, SENSOR_, REVERSE_, USER_PORTRAIT}
        const int o = activity.screen_orientation;
        if (!activity.is_alias && activity.name == t.launcher_activity) t.portrait = o == 1 || o == 7 || o == 9 || o == 12;
        for (const auto& filter : activity.intent_filters)
            for (const std::string& category : filter.categories)
                if (!contains(t.categories, category)) t.categories.push_back(category);
    }
    const auto& label = manifest->application_label;
    if (label.literal) t.label = *label.literal;
    else if (label.resource_id) t.label = string_resource(*zip, label.resource_id);

    std::set<std::string> abis;
    for (const auto& e : zip->entries()) {
        if (e.is_directory) continue;
        if (e.name == "classes.dex") t.has_code = true;
        if (e.name.rfind("lib/", 0) != 0) continue;
        const size_t slash = e.name.find('/', 4);
        if (slash == std::string::npos) continue;
        const std::string abi = e.name.substr(4, slash - 4);
        if (abi != "arm64-v8a") abis.insert(abi);
        else if (e.name.find('/', slash + 1) == std::string::npos) t.libraries.push_back(e.name.substr(slash + 1));
    }
    t.other_abis.assign(abis.begin(), abis.end());
    traits = std::move(t);
    return true;
}

}  // namespace axrb::hle
