#pragma once
// What an APK says about itself, read before anything of it runs: its
// manifest and its arm64 libraries. The runtime starts the app by it and
// modules (module.h) recognise their apps by it.

#include "arun/manifest.h"

#include <cstdint>
#include <string>
#include <vector>

namespace axrb::hle {

struct AppTraits {
    std::string package;
    std::string application_class;  // empty: android.app.Application
    std::string launcher_activity;  // empty: none declared
    bool portrait = false;          // it holds the screen upright
    std::string label;              // the manifest's literal label or the resource's default; may be empty
    std::string version_name;
    int64_t version_code = 0;
    int min_sdk = 1, target_sdk = 1;
    std::vector<std::string> features;    // <uses-feature>, required or not
    std::vector<std::string> required_features;
    std::vector<std::string> categories;  // of every activity's intent filters
    std::vector<std::string> permissions;
    std::vector<std::string> libraries;   // file names below lib/arm64-v8a
    std::vector<std::string> other_abis;  // lib/<abi> other than arm64-v8a
    bool has_code = false;                // classes.dex

    bool has_library(const std::string& name) const;
    bool has_category(const std::string& name) const;
    bool has_feature(const std::string& name) const;
    // Native code, but none this runtime can run (it runs arm64 only).
    bool wrong_abi() const { return libraries.empty() && !other_abis.empty(); }
};

// False with a reason when the APK cannot be read.
bool read_app_traits(const std::wstring& apk, AppTraits& traits, std::string& error);

// The app this process runs: set once, before anything of it runs. Empty for
// a library on its own.
struct RunningApp : AppTraits {
    std::wstring data_directory;  // the PC's folder of its /data/data/<package>
};
void set_running_app(const AppTraits& traits, const std::wstring& data_directory);
const RunningApp& running_app();

}  // namespace axrb::hle
