// Start-up of the HLE runtime: the main guest thread, the host libraries and
// the first guest library.

#include "runtime.h"

#include "app_traits.h"
#include "display.h"
#include "hle.h"
#include "libc.h"
#include "libgles.h"
#include "loader.h"
#include "native_libs.h"
#include "jni_bridge.h"

#include "../app.h"
#include "../audio.h"
#include "../cpu.h"
#include "../files.h"
#include "../linux_sockets.h"
#include "../log.h"
#include "../memory.h"
#include "../platform/host_fs.h"
#include "../platform/os.h"
#include "../vfs.h"
#include "../vk_host.h"

#include <cstring>
#include <thread>

namespace axrb::hle {
using namespace linux_abi;

int run(const HleOptions& o, const ContainerPlan& plan);

namespace {

constexpr uint64_t kMainStack = 8ull << 20;

struct Start {
    const HleOptions* options;
    const ContainerPlan* plan;
    GuestThread* thread;
    int result = 0;
};

// argv for guest code (constructors, the entry point), with what the kernel
// puts behind it on a program's first stack: envp and the auxiliary vector.
// Go's runtime finds the last by walking over the others (sysargs in its
// os_linux.go), or else in /proc/self/auxv.
uint64_t startup_vectors(const std::vector<std::string>& args) {
    std::vector<uint64_t> v;
    for (const std::string& arg : args) v.push_back(reinterpret_cast<uint64_t>(libc::gstrdup(arg.c_str())));
    v.push_back(0);
    for (auto* env = reinterpret_cast<const uint64_t*>(libc::environ_address()); env && *env; ++env) v.push_back(*env);
    v.push_back(0);
    process().auxv = libc::auxiliary_vector();
    v.insert(v.end(), process().auxv.begin(), process().auxv.end());
    void* at = libc::gcalloc(v.size(), sizeof(uint64_t));
    std::memcpy(at, v.data(), v.size() * sizeof(uint64_t));
    return reinterpret_cast<uint64_t>(at);
}

void main_thread(void* param) {
    auto* start = static_cast<Start*>(param);
    const HleOptions& o = *start->options;
    GuestThread& thread = *start->thread;
    set_current_thread(&thread);
    attach_cpu(thread);
    const int64_t stack = address_space().mmap(0, kMainStack, PROT_READ_ | PROT_WRITE_, MAP_PRIVATE_ | MAP_ANONYMOUS_ | MAP_STACK_,
                                               nullptr, 0, "[stack]");
    if (stack < 0) fatal("cannot map the main stack");
    libc::init_main_thread(thread, static_cast<uint64_t>(stack), kMainStack);
    CpuContext context{};
    context.sp = static_cast<uint64_t>(stack) + kMainStack - 64;
    load_context(thread, context);

    libc::env_init(o.env);
    const uint64_t argv = startup_vectors(o.args);
    loader_set_startup(o.args.size(), argv, libc::environ_address(),
                       libc::getauxval_hwcap(), libc::getauxval_hwcap2());
    for (const std::string& dir : o.library_paths) loader_add_search_path(dir);

    try {
        // Opened with RTLD_GLOBAL, as what app_process needs: the libc companion
        // first (its functions override the host's), then the system libraries.
        Library* companion = nullptr;
        if (!o.companion.empty()) {
            std::string error;
            companion = load_library(thread, o.companion, kRtldNow | kRtldGlobal, error);
            if (!companion) LOGW("hle", "libc companion not loaded: %s", error.c_str());
        }
        for (const char* name : {"libc.so", "libm.so", "libdl.so", "liblog.so", "libnativehelper.so", "libsigchain.so"}) {
            std::string error;
            load_library(thread, name, kRtldNow | kRtldGlobal, error);
        }
        if (companion) set_companion(companion);
        // Beside the companion: guest versions of what those libraries lack.
        if (!o.companion.empty()) {
            std::string error;
            const std::string path = o.companion.substr(0, o.companion.rfind('/') + 1) + "libaxrb_extra.so";
            if (Library* extra = load_library(thread, path, kRtldNow, error)) set_last_resort(extra);
            else LOGW("hle", "rarely used libc functions not loaded: %s", error.c_str());
        }
        if (!o.apk.empty()) {
            JvmOptions jvm;
            jvm.jdk = o.jdk;
            jvm.classpath = {o.framework_dir + L"\\framework.jar"};
            jvm.app_jar = o.app_jar;
            jvm.java_base_patch = o.framework_dir + L"\\java-base-patch.jar";
            jvm.options = framework_options(start->plan->profile);
            for (const Module* module : start->plan->modules)
                jvm.options.insert(jvm.options.end(), module->jvm_options.begin(), module->jvm_options.end());
            jvm.temporary_directory = "/data/data/" + o.package + "/cache";
            if (!start_jvm(jvm)) {
                start->result = 126;
                return;
            }
            start->result = run_activity_thread();
            if (start->result == 0 && display_script_failed()) start->result = 9;
            libc::flush_all_streams();
            return;
        }
        std::string error;
        Library* library = load_library(thread, o.library, kRtldNow, error);
        if (!library) {
            LOGE("hle", "%s", error.c_str());
            start->result = 127;
            return;
        }
        if (!o.entry.empty()) {
            const uint64_t entry = find_symbol(library, o.entry);
            if (!entry) {
                LOGE("hle", "%s has no symbol %s", o.library.c_str(), o.entry.c_str());
                start->result = 127;
                return;
            }
            start->result = static_cast<int>(call_guest(thread, entry, {o.args.size(), argv, libc::environ_address()}));
            LOGI("hle", "%s returned %d", o.entry.c_str(), start->result);
        }
    } catch (const ThreadExit& exit) {
        start->result = exit.code;
    }
    libc::flush_all_streams();
    }

}  // namespace

namespace {

// AXRB_DIRECT_DUMP=<seconds>: periodically log every guest thread, what it
// blocks in and its frame-pointer chain -- for finding where a game is stuck
// (jstack on the process gives the Java side).
void start_dump_thread() {
    const char* every = std::getenv("AXRB_DIRECT_DUMP");
    if (!every || std::atoi(every) <= 0) return;
    const uint32_t ms = static_cast<uint32_t>(std::atoi(every)) * 1000;
    std::thread([ms] {
        for (;;) {
            os::sleep_ms(ms);
            std::string out = "thread dump:\n";
            std::lock_guard<std::mutex> held(process().threads_lock);
            for (auto& [tid, t] : process().threads) {
                const char* why = t->blocked_in.load();
                out += "  " + std::to_string(tid) + " \"" + t->name + "\"" + (why ? std::string(" blocked in ") + why : std::string()) + "\n";
                if (!t->cpu) continue;
                const uint64_t pc = get_pc(*t), trampolines = host_trampoline(0u);
                const bool in_host = pc >= trampolines && pc < trampolines + 16ull * (1u << 17);  // cpu.cpp kMaxHostFunctions
                out += "      pc " + (in_host ? "host " + host_function_name(static_cast<uint32_t>((pc - trampolines) / 16))
                                              : describe_guest_address(pc)) + "\n      lr " + describe_guest_address(get_reg(*t, 30)) + "\n";
                uint64_t fp = get_reg(*t, 29);
                for (int depth = 0; depth < 12 && fp; ++depth) {
                    uint64_t frame[2];
                    if (!guest_read(fp, frame, sizeof frame) || frame[0] <= fp) break;
                    out += "      fp " + describe_guest_address(frame[1]) + "\n";
                    fp = frame[0];
                }
            }
            log_raw(out.data(), out.size());
        }
    }).detach();
}

}  // namespace

int hle_main(const HleOptions& input) {
    HleOptions o = input;
    // AXRB_DIRECT_LINUX_SHUTDOWN=0: the ART-based mode's shutdown(2), which wakes nobody.
    const char* linux_shutdown_setting = std::getenv("AXRB_DIRECT_LINUX_SHUTDOWN");
    if (!linux_shutdown_setting || linux_shutdown_setting[0] != '0') use_linux_shutdown();
    // The HLE runtime's CPU defaults (strict exclusive stores, guest call
    // stack). Nothing here tags pointers (the heap is the runtime's own), so
    // translated code need not clear address tags. AXRB_DIRECT_TBI=1 keeps the
    // masking and changes nothing else.
    {
        const char* tbi = std::getenv("AXRB_DIRECT_TBI");
        configure_hle_cpu(tbi && tbi[0] == '1');
        // AXRB_DIRECT_JOIN_MAPPINGS=0: mappings stay split, as in the ART-based mode.
        const char* join = std::getenv("AXRB_DIRECT_JOIN_MAPPINGS");
        address_space().set_join_mappings(!(join && join[0] == '0'));
        address_space().set_linux_ranges(true);
    }
    configure_hle_textures();
    // AXRB_DIRECT_LINUX_EPOLL=0: the ART-based mode's epoll, without EPOLLET.
    const char* linux_epoll_setting = std::getenv("AXRB_DIRECT_LINUX_EPOLL");
    if (!linux_epoll_setting || linux_epoll_setting[0] != '0') use_linux_epoll();
    AppTraits traits;
    ContainerPlan plan;
    if (!o.apk.empty()) {
        std::string error;
        if (!read_app_traits(o.apk, traits, error)) {
            LOGE("hle", "%s: %s", narrow(o.apk).c_str(), error.c_str());
            return 7;
        }
        if (traits.wrong_abi()) {
            std::string abis;
            for (const std::string& abi : traits.other_abis) abis += (abis.empty() ? "" : ", ") + abi;
            LOGE("hle", "%s has native code for %s only; this runtime runs arm64-v8a", traits.package.c_str(), abis.c_str());
            return 8;
        }
        if (o.package.empty()) o.package = traits.package;
        if (o.activity.empty()) o.activity = traits.launcher_activity;
        if (o.label.empty()) o.label = traits.label;
        set_running_app(traits, o.data_root + L"\\data\\data\\" + widen(o.package));
        if (o.activity.empty()) {
            LOGE("hle", "%s has no launcher activity; name one with --launch", o.package.c_str());
            return 8;
        }
        if (traits.min_sdk > kAndroidSdk)
            LOGW("hle", "%s asks for Android API %d; the framework is API %d", o.package.c_str(), traits.min_sdk, kAndroidSdk);
        if (!plan_container(o.container, traits, plan, error)) {
            LOGE("hle", "%s", error.c_str());
            return 2;
        }
        std::string names;
        for (const Module* module : plan.modules) names += (names.empty() ? "" : ", ") + module->name;
        LOGI("hle", "%s: %s device, modules: %s (%s)", o.package.c_str(), plan.profile.name.c_str(), names.empty() ? "none" : names.c_str(),
             plan.reason.c_str());
        process().memory_cap = plan.profile.max_memory;
        DisplayOptions display;
        display.kind = plan.display;
        display.width = plan.profile.width;
        display.height = plan.profile.height;
        display.density = plan.profile.density;
        display.refresh_rate = plan.profile.refresh_rate;
        display.sized = plan.sized;
        // Headset apps draw for the headset, whatever becomes of a window here.
        display.slow_when_minimized = plan.modules.empty() && os::environment(L"AXRB_DIRECT_SLOW_WHEN_MINIMIZED") != L"0";
        display.script = o.input_script;
        display.screenshot_dir = o.screenshot_dir;
        display_init(display);
        plan.profile.density = display_info().density;  // the monitor's scale is in it now
    } else {
        // A library on its own: no app to go by, so only what was asked for.
        ContainerRequest request = o.container;
        if (request.module == "auto") request.module = "none";
        std::string error;
        if (!plan_container(request, traits, plan, error)) {
            LOGE("hle", "%s", error.c_str());
            return 2;
        }
    }
    process().measured_memory = true;
    if (!o.apk.empty()) {
        // The app's file system: /data/app/<pkg>/{base.apk,lib/arm64},
        // /data/data/<pkg>, and the OBB folder on shared storage.
        const std::string app_dir = "/data/app/" + o.package;
        // The APK's arm64 libraries, extracted once per version of them (Android
        // installs them the same way when extractNativeLibs is set): native_libs.h.
        std::wstring libs;
        std::vector<std::string> skipped;
        const NativeLibraryCache cache =
            prepare_native_libraries(o.apk, o.data_root + L"\\hle-cache\\" + widen(o.package), libs, &skipped);
        for (const std::string& name : skipped) LOGW("hle", "native library %s of the APK is not extracted", name.c_str());
        if (cache == NativeLibraryCache::kFailed) {
            LOGE("hle", "cannot extract the native libraries of %s", narrow(o.apk).c_str());
            return 7;
        }
        LOGI("hle", "native libraries %s %s", cache == NativeLibraryCache::kHit ? "cached in" : "extracted to", narrow(libs).c_str());
        vfs().add_mount(app_dir + "/base.apk", o.apk, true, true);
        vfs().add_mount(app_dir + "/lib/arm64", libs, true);
        if (!o.obb_dir.empty()) {
            const std::string obb = "/storage/emulated/0/Android/obb/" + o.package;
            vfs().add_mount(obb, o.obb_dir, false);
            // Expansion files saved without the version code (main.<pkg>.obb)
            // are also where Android's naming puts them: main.<versionCode>.<pkg>.obb.
            const int64_t version = traits.version_code;
            os::list_directory(o.obb_dir, [&](const std::wstring& file, bool) {
                const std::string name = narrow(file);
                const std::string suffix = "." + o.package + ".obb";
                if (version <= 0 || name.size() <= suffix.size() || name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0)
                    return;
                const std::string kind = name.substr(0, name.size() - suffix.size());
                if (kind.find('.') != std::string::npos) return;  // already versioned
                vfs().add_mount(obb + "/" + kind + "." + std::to_string(version) + suffix, o.obb_dir + L"\\" + file, false, true);
                LOGI("hle", "expansion file %s as %s.%lld%s", name.c_str(), kind.c_str(), static_cast<long long>(version), suffix.c_str());
            });
        }
        os::make_directories(o.data_root + L"\\data\\data\\" + widen(o.package) + L"\\cache");
        o.library_paths.insert(o.library_paths.begin(), app_dir + "/lib/arm64");
        AppEnvironment app;
        app.package = o.package;
        app.application_class = traits.application_class;
        app.activity = o.activity;
        app.label = o.label.empty() ? o.package : o.label;
        app.guest_apk = app_dir + "/base.apk";
        app.host_apk = o.apk;
        app.framework_res = o.framework_dir + L"\\framework-res.apk";
        app.data_dir = "/data/data/" + o.package;
        app.target_sdk = traits.target_sdk;
        app.min_sdk = traits.min_sdk;
        app.device = plan.profile;
        set_app_environment(app);
        process().package = o.package;
        o.thread_name = o.package.size() > 15 ? o.package.substr(o.package.size() - 15) : o.package;
    }
    return run(o, plan);
}

int run(const HleOptions& o, const ContainerPlan& plan) {
    Process& proc = process();
    proc.cap_resident = true;
    proc.pid = 4242;
    proc.next_tid = proc.pid + 1;
    proc.cwd = "/";
    const char* sockets = std::getenv("AXRB_DIRECT_LINUX_SOCKETS");
    linux_sockets = !sockets || sockets[0] != '0';

    for (int fd = 0; fd < 3; ++fd) {
        auto console = std::make_shared<ConsoleFile>(fd);
        console->status_flags = O_RDWR_;  // as an app's /dev/null there on Android
        fds().install_at(fd, std::move(console), false);
    }

    angle_etc2_textures(plan.textures);
    audio_init(plan.audio ? AudioOutput::kDevice : AudioOutput::kSilent);
    register_host_libraries(plan.modules);
    // AXRB_DIRECT_LINUX_SENDFILE=0: the ART-based mode's sendfile.
    const char* sendfile_setting = std::getenv("AXRB_DIRECT_LINUX_SENDFILE");
    if (!sendfile_setting || sendfile_setting[0] != '0') use_linux_sendfile();
    start_dump_thread();
    set_address_describer([](uint64_t address) { return describe_guest_address(address); });
    for (const auto& [name, value] : system_properties(plan.profile)) libc::set_property(name, value);
    for (const auto& [name, value] : o.props) libc::set_property(name, value);

    // AXRB_DIRECT_LINUX_APPEND=0: the ART-based mode's O_APPEND, for system calls.
    const char* append_setting = std::getenv("AXRB_DIRECT_LINUX_APPEND");
    if (!append_setting || append_setting[0] != '0') use_linux_append();

    auto* thread = new GuestThread();
    thread->tid = proc.pid;
    thread->name = o.thread_name;
    thread->sigmask = libc::first_sigmask();
    register_main_thread(thread);
    if (o.time_limit > 0)
        std::thread([seconds = o.time_limit] {
            os::sleep_ms(static_cast<uint32_t>(seconds) * 1000);
            request_session_end("time limit");
        }).detach();
    Start start{&o, &plan, thread};
    const os::Thread h = os::thread_start(main_thread, &start, 64ull << 20, true, &thread->host_tid);
    if (!h) return 6;
    thread->host_thread = h;
    os::thread_resume(h);
    display_wait_for_thread(h);
    return start.result;
}

}  // namespace axrb::hle
