#pragma once
// Optional parts of the runtime. The core runs Android apps; a module adds
// what one family of apps needs on top: libraries that replace the ones in
// the APK, a device to report, and Java-side providers. Modules are compiled
// in (CMake options) and chosen per app: by what the APK contains, or by
// name (--module).
//
// This file is the declarative half, usable without a running guest (the
// container tool prints it). A module's libraries are registered by
// register_module_libraries (module_libraries.cpp).

#include "app_traits.h"
#include "device_profile.h"
#include "display_kind.h"

#include <string>
#include <vector>

namespace axrb::hle {

struct Module {
    std::string name;
    std::string description;
    // Whether an app needs the module, with the reason ("libfoo.so").
    bool (*detect)(const AppTraits& app, std::string& reason);
    // The device its apps expect, and where their windows go.
    DeviceProfile (*profile)();
    DisplayKind display;
    // System properties of the JVM that announce the module to the framework
    // (axrb.providers: the classes of its content providers).
    std::vector<std::string> jvm_options;
};

// The modules in this build.
const std::vector<Module>& modules();
const Module* find_module(const std::string& name);

// Every profile of this build: the core's and the modules'.
std::vector<DeviceProfile> device_profiles();

}  // namespace axrb::hle
