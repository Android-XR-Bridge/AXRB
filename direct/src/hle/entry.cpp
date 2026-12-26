#include "../platform/sockets.h"  // before windows.h

#include "entry.h"

#include "native_libs.h"
#include "render.h"
#include "system_fonts.h"

#include "../code_store.h"
#include "../files.h"
#include "../file_watch.h"
#include "../jit_warm.h"
#include "../log.h"
#include "../platform/host_fs.h"
#include "../sysroot.h"
#include "../vfs.h"

#include "arun/zip_reader.h"
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace axrb::hle {

const char kOptionsUsage[] =
    "  --profile NAME      the device it sees (auto, desktop, phone, or a module's)\n"
    "  --module NAMES      optional parts of the runtime: auto (by what the APK contains), none, xr\n"
    "  --display KIND      auto, window, headless or none\n"
    "  --textures KIND     ETC2 textures of OpenGL ES: exact, small (less memory, a little loss) or off (by ANGLE)\n"
    "  --size WxH, --density DPI, --audio auto|device|none, --time-limit SECONDS\n"
    "  --code-cache on|off experimental, off by default: keeps translated code between starts\n"
    "  --input-script FILE input for the display, one command per line; screenshots go beside it\n"
    "  --hle-jit-warm (or AXRB_DIRECT_HLE_JIT_WARM=1) translates ahead of execution in the HLE\n"
    "  runtime, with a profile per version of the game's native libraries.\n";

Parsed parse_option(const std::wstring& a, const std::function<std::wstring()>& next, LaunchOptions& o) {
    auto number = [&](int& out) {
        out = static_cast<int>(std::wcstol(next().c_str(), nullptr, 10));
        return out > 0 ? Parsed::Taken : Parsed::Invalid;
    };
    HleOptions& h = o.hle;
    if (a == L"--data") o.data = next();
    else if (a == L"--env") o.env.push_back(narrow(next()));
    else if (a == L"--mount-ro") {
        const std::wstring mapping = next();
        const size_t eq = mapping.find(L'=');
        if (eq == std::wstring::npos || eq == 0 || mapping[0] != L'/' || eq + 1 == mapping.size()) return Parsed::Invalid;
        o.read_only_mounts.emplace_back(narrow(mapping.substr(0, eq)), mapping.substr(eq + 1));
    }
    else if (a == L"--prop") {
        const std::string kv = narrow(next());
        const size_t eq = kv.find('=');
        if (eq != std::string::npos) o.props[kv.substr(0, eq)] = kv.substr(eq + 1);
    }
    else if (a == L"--hle") h.library = narrow(next());
    else if (a == L"--hle-apk") h.apk = next();
    else if (a == L"--package") h.package = narrow(next());
    else if (a == L"--launch") h.activity = narrow(next());
    else if (a == L"--label") h.label = narrow(next());
    else if (a == L"--jdk") h.jdk = next();
    else if (a == L"--framework") h.framework_dir = next();
    else if (a == L"--app-jar") h.app_jar = next();
    else if (a == L"--hle-obb") h.obb_dir = next();
    else if (a == L"--hle-entry") h.entry = narrow(next());
    else if (a == L"--hle-companion") h.companion = narrow(next());
    else if (a == L"--lib-path") h.library_paths.push_back(narrow(next()));
    else if (a == L"--profile") h.container.profile = narrow(next());
    else if (a == L"--module") h.container.module = narrow(next());
    else if (a == L"--display") return parse_display_kind(narrow(next()).c_str(), h.container.display) ? Parsed::Taken : Parsed::Invalid;
    else if (a == L"--textures") return parse_etc2_textures(narrow(next()), h.container.textures) ? Parsed::Taken : Parsed::Invalid;
    else if (a == L"--size") return parse_size(narrow(next()), h.container.width, h.container.height) ? Parsed::Taken : Parsed::Invalid;
    else if (a == L"--density") return number(h.container.density);
    else if (a == L"--audio") h.container.audio = narrow(next());
    else if (a == L"--code-cache") {
        h.container.code_cache = narrow(next());
        return h.container.code_cache == "on" || h.container.code_cache == "off" ? Parsed::Taken : Parsed::Invalid;
    }
    else if (a == L"--input-script") o.input_script = next();
    else if (a == L"--time-limit") return number(h.time_limit);
    else if (a == L"--hle-jit-warm") o.jit_warm = true;
    else return Parsed::Unknown;
    return Parsed::Taken;
}

bool share_files_wanted() {
    const char* setting = std::getenv("AXRB_DIRECT_SHARED_FILES");
    return !setting || setting[0] != '0';
}

std::vector<std::string> default_environment() {
    return {
        "PATH=/product/bin:/apex/com.android.runtime/bin:/system/bin:/system/xbin",
        "ANDROID_ROOT=/system",
        "ANDROID_DATA=/data",
        "ANDROID_STORAGE=/storage",
        "EXTERNAL_STORAGE=/sdcard",
        "ANDROID_ART_ROOT=/apex/com.android.art",
        "ANDROID_I18N_ROOT=/apex/com.android.i18n",
        "ANDROID_TZDATA_ROOT=/apex/com.android.tzdata",
        "HOME=/data/local/tmp",
        "TMPDIR=/data/local/tmp",
        "LANG=en_US.UTF-8",
    };
}

namespace {

// Whether `path` names a file of the host. On Windows guest paths are those
// that begin with a slash; elsewhere the host's do as well, so it must exist.
bool is_host_file(const std::string& path) {
#ifdef _WIN32
    if (path.empty() || path[0] == '/') return false;
#endif
    return !path.empty() && os::path_exists(widen(path));
}

// What the HLE runtime's translation profile is named after: the app and its
// native code, so that another version of the app does not use (or write to)
// this one's profile. False when the code cannot be identified.
bool profile_name(const HleOptions& h, std::string& name) {
    if (!h.apk.empty()) {
        // The arm64 libraries as the APK's directory has them: the fingerprint
        // their extracted copies are keyed by as well (hle/native_libs.h).
        NativeLibraries libraries;
        if (!apk_native_libraries(h.apk, libraries) || libraries.libraries.empty()) return false;
        const uint64_t fingerprint = libraries.fingerprint;
        std::string app = h.package;
        if (app.empty()) {
            app = narrow(h.apk);
            app = app.substr(app.find_last_of("/\\") + 1);
        }
        name = warm_profile_name(app, fingerprint);
        return true;
    }
    // A library of the host: its full path, size and time of the last change.
    uint64_t fingerprint = kWarmFingerprintSeed;
    os::FileInfo file;
    if (!is_host_file(h.library)) return false;
    const std::wstring full = os::full_path(widen(h.library));
    if (os::path_info(full, file) != 0 || file.directory) return false;
    const std::string path = narrow(full);
    fingerprint = warm_fingerprint(fingerprint, path);
    fingerprint = warm_fingerprint(fingerprint, file.size);
    fingerprint = warm_fingerprint(fingerprint, static_cast<uint64_t>(file.modified_ns));
    name = warm_profile_name(path.substr(path.find_last_of("/\\") + 1), fingerprint);
    return true;
}

// Off unless asked for: --hle-jit-warm or AXRB_DIRECT_HLE_JIT_WARM=1 (the
// variable set to anything else overrides the option; AXRB_DIRECT_JIT_WARM=0
// disables it as well). Called while the library's path is still the host's.
void warm_start_profile(const LaunchOptions& options, const std::wstring& data) {
    const char* setting = std::getenv("AXRB_DIRECT_HLE_JIT_WARM");
    if (setting ? setting[0] != '1' : !options.jit_warm) return;
    // The HLE loader relocates libraries itself: see WarmOptions.
    WarmOptions warm;
    warm.settled_code_only = true;
    std::string name;
    if (!profile_name(options.hle, name)) {
        // Still what threads of the same name share in this run.
        LOGW("main", "HLE translation ahead of execution without a profile: the game's native code cannot be identified");
        warm_start(L"", warm);
        return;
    }
    os::make_directories(data + L"\\jit-profiles");
    LOGI("main", "HLE translation ahead of execution, profile %s", name.c_str());
    warm_start(data + L"\\jit-profiles\\" + widen(name) + L".hle.axrbjit", warm);
}

// Translated code kept between starts (code_store.h), if the app has that on: a
// folder per app, outside of what is mounted for the app, with one file for its
// version. Called while the library's path is still the host's.
void code_store_start_for(const LaunchOptions& options, const std::wstring& data) {
    std::string name;
    if (!code_store_wanted(options.hle.container.code_cache == "on") || !profile_name(options.hle, name)) return;
    const size_t fingerprint = name.rfind('-');
    code_store_start(data + L"\\code-cache", name.substr(0, fingerprint), name.substr(fingerprint + 1));
}

}  // namespace

int launch(LaunchOptions& options) {
    arun::pkg::UseFastZipReading(true);
    os::set_file_read_ahead(true);  // before the first file
    os::keep_timer_resolution_when_hidden();
    const char* pipe_blocks = std::getenv("AXRB_DIRECT_PIPE_BLOCKS");
    use_pipe_blocks(!(pipe_blocks && pipe_blocks[0] == '0'));
    std::wstring data = options.data.empty() ? data_root() : options.data;
    os::make_directories(data + L"\\hle-root");
    os::make_directories(data + L"\\data\\local\\tmp");
    os::make_directories(data + L"\\data\\cache");  // Environment.getDownloadCacheDirectory()
    os::make_directories(data + L"\\sdcard");
    // AXRB_DIRECT_QUICK_PATHS=0 asks the host as the ART-based mode does.
    const char* quick = std::getenv("AXRB_DIRECT_QUICK_PATHS");
    vfs().set_quick(!(quick && quick[0] == '0'));
    vfs().add_mount("/", data + L"\\hle-root", true);
    vfs().add_mount("/data", data + L"\\data", false);
    vfs().add_mount("/storage/emulated/0", data + L"\\sdcard", false);
    vfs().add_symlink("/sdcard", "/storage/emulated/0");
    mount_system_fonts();
    // AXRB_DIRECT_LINUX_LOOPBACK=0: local connects as in the ART-based mode.
    const char* loopback = std::getenv("AXRB_DIRECT_LINUX_LOOPBACK");
    if (!loopback || loopback[0] != '0') os::use_linux_loopback();
    for (const auto& [guest, host] : options.read_only_mounts) {
        bool directory = false;
        if (!os::path_exists(host, &directory)) {
            LOGE("main", "read-only mount does not exist: %s", narrow(host).c_str());
            return 4;
        }
        vfs().add_mount(guest, host, true, !directory);
    }
    proc_init();
    // Pictures are loaded and saved beside the drawing. AXRB_DIRECT_PARALLEL_IMAGES=0: with the canvas's one lock.
    const char* images = std::getenv("AXRB_DIRECT_PARALLEL_IMAGES");
    arun::fw::Graphics::parallel_images = !(images && images[0] == '0');
    arun::fw::Graphics::on_retry = [](const char* why) { LOGW("graphics", "%s; it is made again with the lock", why); };
    HleOptions& h = options.hle;
    // A host library file is mounted read-only with its directory.
    auto mount_host = [&](std::string& path, const char* at) {
        if (!is_host_file(path)) return;
        const std::wstring file = os::full_path(widen(path));
        const size_t slash = file.find_last_of(L"\\/");
        vfs().add_mount(at, file.substr(0, slash), true);
        path = std::string(at) + "/" + narrow(file.substr(slash + 1));
    };
    mount_host(h.companion, "/system/lib64/axrb");
    // AXRB's guest builds of NDK libraries the runtime does not implement
    // on the host (libaaudio.so, libOpenSLES.so on direct/src/audio.cpp)
    // sit beside the companion; host libraries of the same name win.
    if (!h.companion.empty() && h.companion[0] == '/')
        h.library_paths.push_back(h.companion.substr(0, h.companion.rfind('/')));
    if (!options.input_script.empty()) {
        std::ifstream file(os::fs_path(options.input_script));
        if (!file) {
            LOGE("main", "cannot read %s", narrow(options.input_script).c_str());
            return 4;
        }
        for (std::string line; std::getline(file, line);) h.input_script.push_back(line);
        h.screenshot_dir = std::filesystem::absolute(os::fs_path(options.input_script)).parent_path().wstring();
    }
    h.data_root = data;
    code_store_start_for(options, data);
    warm_start_profile(options, data);
    if (h.apk.empty()) {
        mount_host(h.library, "/data/local/tmp/axrb-host");
        h.library_paths.insert(h.library_paths.begin(), h.library.substr(0, h.library.rfind('/')));
        h.args.insert(h.args.begin(), h.library);
    } else {
        h.args.insert(h.args.begin(), "/system/bin/app_process64");
    }
    h.args.insert(h.args.end(), options.args.begin(), options.args.end());
    h.env = default_environment();
    for (auto& e : options.env) h.env.push_back(e);
    h.props = options.props;
    // inotify and android.os.FileObserver. 0: they never report anything.
    const char* watches = std::getenv("AXRB_DIRECT_FILE_WATCHES");
    if (!watches || std::strcmp(watches, "0") != 0) use_file_watches();
    const int code = hle_main(h);
    code_store_report();
    if (code == 0) code_store_ended();
    LOGI("main", "HLE runtime exited (%d)", code);
    log_flush();
    return code;
}

}  // namespace axrb::hle
