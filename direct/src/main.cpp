// AXRB Direct: runs Android arm64 programs on Windows without an emulator.
//
// The guest's own bionic, linker and system libraries (from the Android SDK
// system image) run under Dynarmic; this process plays the Linux kernel
// underneath them and the Android services around them.

#include "app.h"
#include "audio.h"
#include "ndk.h"
#include "cpu.h"
#include "exec.h"
#include "files.h"
#include "jit_warm.h"
#include "kernel.h"
#include "log.h"
#include "memory.h"
#include "media.h"
#include "net.h"
#include "props.h"
#include "vk_host.h"
#include "profiler.h"
#include "sysroot.h"
#include "vfs.h"
#include "hle/entry.h"
#include "platform/host_fs.h"
#include "platform/os.h"
#include "crash.h"

#include "arun/zip_reader.h"

#include <windows.h>

#include <timeapi.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

using namespace axrb;

namespace {

// The options of the HLE runtime's programs (hle/entry.h) and those of the others.
struct Options : hle::LaunchOptions {
    std::wstring sysroot;
    std::string program;
    AppOptions app;
    bool app_mode = false;
    bool low_memory = false;
    bool host_graphics = false;
    // HLE runtime (docs/hle_runtime.md): the game's libraries only, with
    // host implementations of Android's.
    bool hle_mode = false;
};

void usage() {
    std::fprintf(stderr,
                 "usage: axrb-direct [--sysroot DIR] [--data DIR] [--env K=V]... [--prop K=V]... PROGRAM [ARGS...]\n"
                 "       axrb-direct [--sysroot DIR] [--data DIR] --apk APK [--obb DIR] [--assets LIST] [--activity NAME]\n"
                 "  PROGRAM is a guest path (/system/bin/...) or a host file, which is mounted read-only at\n"
                 "  /data/local/tmp/axrb-host.\n");
    std::fprintf(stderr, "  --low-memory reserves low guest address ranges for ART's compressed Java references.\n");
    std::fprintf(stderr, "  --mount-ro GUEST=HOST mounts a host file or directory read-only.\n");
    std::fprintf(stderr,
                 "       axrb-direct [--data DIR] --hle-apk APK --app-jar JAR --jdk DIR --framework DIR --hle-companion SO\n"
                 "  runs an app on the host's libraries (docs/hle_runtime.md). Of its options:\n"
                 "%s", hle::kOptionsUsage);
}

bool parse(int argc, wchar_t** argv, Options& o) {
    int i = 1;
    for (; i < argc; ++i) {
        std::wstring a = argv[i];
        auto next = [&]() -> std::wstring { return i + 1 < argc ? argv[++i] : L""; };
        if (a == L"--sysroot") o.sysroot = next();
        else if (a == L"--low-memory") o.low_memory = true;
        else if (a == L"--host-graphics") o.host_graphics = true;
        else if (a == L"--apk") {
            o.app.apk = next();
            o.app_mode = true;
        } else if (a == L"--obb") o.app.obb_dir = next();
        else if (a == L"--assets") o.app.asset_list = next();
        else if (a == L"--activity") o.app.activity = narrow(next());
        else if (const hle::Parsed taken = hle::parse_option(a, next, o); taken != hle::Parsed::Unknown) {
            if (taken == hle::Parsed::Invalid) return false;
            if (a == L"--hle" || a == L"--hle-apk") o.hle_mode = true;
        } else if (a == L"--help" || a == L"-h") {
            return false;
        } else {
            break;
        }
    }
    if (o.app_mode) return i >= argc;
    if (o.hle_mode) {
        for (; i < argc; ++i) o.args.push_back(narrow(argv[i]));
        return true;
    }
    if (i >= argc) return false;
    o.program = narrow(argv[i]);
    for (++i; i < argc; ++i) o.args.push_back(narrow(argv[i]));
    return true;
}

struct MainStart {
    GuestThread* thread;
    CpuContext context;
    int exit_code = 0;
};

DWORD WINAPI main_thread(void* param) {
    auto* start = static_cast<MainStart*>(param);
    GuestThread& thread = *start->thread;
    set_current_thread(&thread);
    attach_cpu(thread);
    load_context(thread, start->context);
    try {
        run_guest(thread, false);
    } catch (const ThreadExit& exit) {
        start->exit_code = exit.code;
    }
    finish_thread(thread);
    detach_cpu(thread);
    return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    Options options;
    if (!parse(argc, argv, options)) {
        usage();
        return 2;
    }
    log_init();
    install_crash_reporter();
    profiler_start();
    timeBeginPeriod(1);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);

    if (!address_space().init(options.low_memory, options.hle_mode && hle::share_files_wanted())) return 3;
    install_fault_handler();
    net_init();

    if (options.hle_mode) {
        const int code = hle::launch(options);
        os::exit_process(code & 0xff);
    }

    std::wstring sysroot = options.sysroot.empty() ? default_sysroot() : options.sysroot;
    if (!sysroot_init(sysroot)) return 4;
    proc_init();

    // Persistent guest storage: /data and the shared /storage/emulated/0.
    std::wstring data = options.data.empty() ? data_root() : options.data;
    os::make_directories(data + L"\\data\\local\\tmp");
    os::make_directories(data + L"\\sdcard");
    vfs().add_mount("/data", data + L"\\data", false);
    vfs().add_mount("/storage/emulated/0", data + L"\\sdcard", false);
    for (const auto& [guest, host] : options.read_only_mounts) {
        DWORD attributes = GetFileAttributesW(host.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            LOGE("main", "read-only mount does not exist: %s", narrow(host).c_str());
            return 4;
        }
        vfs().add_mount(guest, host, true, !(attributes & FILE_ATTRIBUTE_DIRECTORY));
    }
    LOGI("main", "guest data in %s", narrow(data).c_str());

    // AXRB's runtime hands eye images to the host bridge through the GPU-share
    // layer when it is active in our Vulkan instance.
    if (vulkan_prepare_gpu_share()) options.props.emplace("debug.axrb.gpu_share", "1");
    props_init(sysroot, options.props);
    if (options.host_graphics) {
        register_named_function("art.stop_requested", [](HostCall& call) {
            call.ret(session_stop_requested());
        });
        art_windows_init();
        art_media_init();
        art_media_codec_init();
        audio_init();
        vulkan_init();
    }

    Process& proc = process();
    proc.pid = 4242;
    proc.next_tid = proc.pid + 1;
    proc.cwd = "/";

    std::vector<std::string> env = hle::default_environment();
    std::string guest_program = options.program;
    if (options.app_mode) {
        options.app.data_root = data;
        if (!app_prepare(options.app, guest_program, env)) return 7;
    }
    {
        // A translation profile per game (see jit_warm.h).
        std::string name = options.app_mode ? options.app.activity.substr(0, options.app.activity.find('/')) : options.program;
        const size_t slash = name.find_last_of("/\\");
        if (slash != std::string::npos) name = name.substr(slash + 1);
        // app_process64 ... /data/app/<package>-axrb/base.apk <activity>
        for (const std::string& arg : options.args)
            if (arg.rfind("/data/app/", 0) == 0) {
                name = arg.substr(10, arg.find('/', 10) - 10);
                if (name.size() > 5 && name.compare(name.size() - 5, 5, "-axrb") == 0) name.resize(name.size() - 5);
                break;
            }
        for (char& c : name)
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '_' && c != '-') c = '_';
        if (name.empty()) name = "program";
        os::make_directories(data + L"\\jit-profiles");
        warm_start(data + L"\\jit-profiles\\" + widen(name) + L".axrbjit");
    }

    // A host file is mounted next to the guest's scratch space.
    std::wstring host_program = widen(options.program);
    DWORD attributes = GetFileAttributesW(host_program.c_str());
    if (!options.app_mode && attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY) &&
        options.program[0] != '/') {
        wchar_t full[MAX_PATH * 4];
        GetFullPathNameW(host_program.c_str(), static_cast<DWORD>(std::size(full)), full, nullptr);
        std::wstring path = full;
        size_t slash = path.find_last_of(L"\\/");
        vfs().add_mount("/data/local/tmp/axrb-host", path.substr(0, slash), true);
        guest_program = "/data/local/tmp/axrb-host/" + narrow(path.substr(slash + 1));
        proc.cwd = "/data/local/tmp";
    }

    auto* thread = new GuestThread();
    thread->tid = proc.pid;
    std::string main_name = options.app_mode ? process().package : guest_program.substr(guest_program.rfind('/') + 1);
    thread->name = main_name.size() > 15 ? main_name.substr(main_name.size() - 15) : main_name;
    register_main_thread(thread);

    fds().install_at(0, std::make_shared<ConsoleFile>(0), false);
    fds().install_at(1, std::make_shared<ConsoleFile>(1), false);
    fds().install_at(2, std::make_shared<ConsoleFile>(2), false);

    for (auto& e : options.env) env.push_back(e);
    std::vector<std::string> args = {options.app_mode ? process().package : guest_program};
    args.insert(args.end(), options.args.begin(), options.args.end());

    MainStart start{thread, {}, 0};
    // exec maps the program; it needs a cpu-less thread context only for
    // file access, so it runs here before the guest thread starts.
    set_current_thread(thread);
    if (int64_t e = exec_program(*thread, guest_program, args, env, start.context)) {
        LOGE("main", "exec %s failed: %lld", guest_program.c_str(), (long long)e);
        return 5;
    }
    set_current_thread(nullptr);

    // The guest's main thread gets the same large host stack as every other
    // guest thread.
    HANDLE h = CreateThread(nullptr, 64ull << 20, main_thread, &start, STACK_SIZE_PARAM_IS_A_RESERVATION, &thread->host_tid);
    if (!h) return 6;
    DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &thread->host_thread, 0, FALSE, DUPLICATE_SAME_ACCESS);
    WaitForSingleObject(h, INFINITE);
    CloseHandle(h);
    // The main thread called exit() without exit_group: Linux keeps the
    // process while other threads live; Android programs never rely on it.
    LOGI("main", "main thread exited (%d)", start.exit_code);
    log_flush();
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(start.exit_code & 0xff));
    return start.exit_code;
}
