// axrb-hle: runs an Android arm64 app on macOS or Linux with the HLE runtime
// (docs/hle_runtime.md). On Windows that is axrb-direct --hle-apk.

#include "crash.h"
#include "cpu.h"
#include "hle/entry.h"
#include "log.h"
#include "memory.h"
#include "net.h"
#include "platform/os.h"
#include "platform/text.h"
#include "session.h"

#include <cstdio>
#include <string>

using namespace axrb;

namespace {

int usage() {
    std::fprintf(stderr,
                 "usage: axrb-hle [--data DIR] --hle-apk APK --app-jar JAR --jdk DIR --framework DIR --hle-companion SO [OPTIONS]\n"
                 "       axrb-hle [--data DIR] --hle LIBRARY --hle-entry FUNCTION --hle-companion SO [ARGS...]\n"
                 "  Runs an app (axrb-container makes this command line), or a function of an arm64 library.\n"
                 "  --env K=V, --prop K=V, --mount-ro GUEST=HOST\n"
                 "%s", hle::kOptionsUsage);
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    hle::LaunchOptions options;
    int i = 1;
    for (; i < argc; ++i) {
        const std::wstring a = widen(argv[i]);
        const auto next = [&] { return i + 1 < argc ? widen(argv[++i]) : std::wstring(); };
        const hle::Parsed taken = hle::parse_option(a, next, options);
        if (taken == hle::Parsed::Invalid) return usage();
        if (taken == hle::Parsed::Unknown) break;
    }
    if (options.hle.library.empty() && options.hle.apk.empty()) return usage();
    for (; i < argc; ++i) options.args.push_back(argv[i]);

    log_init();
    session_watch_signals();
    install_crash_reporter();
    if (!address_space().init(false, hle::share_files_wanted())) return 3;
    install_translator_fault_handler();
    install_fault_handler();
    net_init();
    os::exit_process(hle::launch(options) & 0xff);
}
