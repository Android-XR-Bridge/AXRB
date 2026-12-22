#pragma once

#include "container_plan.h"

#include <map>
#include <string>
#include <vector>

namespace axrb::hle {

struct HleOptions {
    std::string library;                 // guest path of the first library
    std::string entry;                   // symbol called after loading (int f(argc, argv, envp))
    std::string companion;               // guest path of the libc companion
    std::vector<std::string> library_paths;
    std::vector<std::string> args;       // argv
    std::vector<std::string> env;
    std::map<std::string, std::string> props;
    std::string thread_name = "main";

    // App mode: an APK whose DEX code was converted to `app_jar`. Package,
    // activity and label default to what the manifest says.
    std::wstring apk, app_jar, jdk, framework_dir, obb_dir, data_root;
    std::string package, activity, label;
    // The device, the modules, the display and the audio output.
    ContainerRequest container;
    std::vector<std::string> input_script;  // lines of input for the display (input_script.h)
    std::wstring screenshot_dir;            // where the script's screenshots go
    int time_limit = 0;                     // seconds until the session is asked to end; 0: none
};

// Runs the HLE runtime on a new main guest thread; returns the exit code.
int hle_main(const HleOptions& options);

}  // namespace axrb::hle
