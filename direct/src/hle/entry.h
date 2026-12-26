#pragma once
// The HLE runtime's command line and process set-up, shared by axrb-direct
// (Windows, main.cpp) and axrb-hle (macOS and Linux, main_hle.cpp).

#include "runtime.h"

#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace axrb::hle {

struct LaunchOptions {
    std::wstring data;  // empty: the default (sysroot.h)
    std::vector<std::string> env;
    std::map<std::string, std::string> props;
    std::vector<std::string> args;
    std::vector<std::pair<std::string, std::wstring>> read_only_mounts;
    HleOptions hle;
    bool jit_warm = false;      // translation ahead of execution
    std::wstring input_script;  // a file of input_script.h lines
};

enum class Parsed { Unknown, Taken, Invalid };
// One argument the runtime has in all its programs; `next` gives the one after it.
Parsed parse_option(const std::wstring& argument, const std::function<std::wstring()>& next, LaunchOptions& options);
// The usage text of those options.
extern const char kOptionsUsage[];

std::vector<std::string> default_environment();

// Whether shared mappings of a file see each other's writes (AddressSpace::init):
// yes, unless AXRB_DIRECT_SHARED_FILES=0.
bool share_files_wanted();

// Mounts the app's file system and runs it; the program's exit code. The
// guest's memory, the fault handler and the sockets are ready.
int launch(LaunchOptions& options);

}  // namespace axrb::hle
