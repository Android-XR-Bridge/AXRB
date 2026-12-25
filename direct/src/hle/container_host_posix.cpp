// The container tool on macOS and Linux (container_host.h).
//
// A container is in use while somebody has a lock on its file `in-use`
// (flock). The runtime inherits the file, so the lock lasts as long as it
// does. The file holds the runtime's process id: SIGTERM ends the app as
// closing its window does (session.cpp).

#include "container_host.h"

#include "../platform/host_fs.h"
#include "../platform/os.h"
#include "../platform/text.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <utility>

extern char** environ;

namespace fs = std::filesystem;

namespace axrb::hle::host {

const char kRuntimeProgram[] = "axrb-hle";
const wchar_t kPathSeparator = L':';
#ifdef __APPLE__
const char kDefaultRoot[] = "~/Library/Application Support/AXRB/containers";
#else
const char kDefaultRoot[] = "~/.local/share/AXRB/containers";
#endif
const char kAudioDevice[] = "device";

std::string narrow(const std::wstring& text) { return axrb::narrow(text); }
std::wstring widen(const std::string& text) { return axrb::widen(text); }
std::wstring environment(const wchar_t* name) { return os::environment(name); }

fs::path program_file() { return os::fs_path(os::program_directory()) / "axrb-container"; }

fs::path default_root() { return os::fs_path(os::application_data_directory()) / "AXRB" / "containers"; }

fs::path java_program(const fs::path& jdk) { return jdk / "bin" / "java"; }

bool usable_jdk(const fs::path& directory) {
    std::error_code ec;
    const fs::path library = directory / "lib" / "server" / os::fs_path(os::library_file_name(L"jvm"));
    return !directory.empty() && fs::exists(library, ec) && fs::exists(java_program(directory), ec);
}

std::vector<fs::path> installed_jdks() {
    std::vector<fs::path> found;
    std::error_code ec;
    // The home of a JDK in a macOS bundle is inside; Homebrew's openjdk@21 has one too.
    const auto look_in = [&](const fs::path& parent, const char* below) {
        std::vector<fs::path> here;
        for (const auto& entry : fs::directory_iterator(parent, ec)) {
            const fs::path home = entry.path() / below;
            if (entry.path().filename().string().find("21") != std::string::npos && usable_jdk(home)) here.push_back(home);
        }
        std::sort(here.begin(), here.end());
        found.insert(found.begin(), here.begin(), here.end());
    };
#ifdef __APPLE__
    look_in("/Library/Java/JavaVirtualMachines", "Contents/Home");
    if (const std::wstring home = environment(L"HOME"); !home.empty()) {
        look_in(os::fs_path(home) / "Library/Java/JavaVirtualMachines", "Contents/Home");
        const fs::path installed = os::fs_path(home) / "Library/Application Support/AXRB-Emulatorless Runtime/hle-deps/jdk";
        if (usable_jdk(installed)) found.push_back(installed);
        if (usable_jdk(installed / "Contents/Home")) found.push_back(installed / "Contents/Home");
    }
    {
        const fs::path beside = program_file().parent_path();
        for (const fs::path& candidate : {beside / "jdk", beside.parent_path() / "jdk", beside / "jdk/Contents/Home", beside.parent_path() / "jdk/Contents/Home"})
            if (usable_jdk(candidate)) found.push_back(candidate);
    }
    look_in("/opt/homebrew/opt", "libexec/openjdk.jdk/Contents/Home");
    look_in("/usr/local/opt", "libexec/openjdk.jdk/Contents/Home");
#else
    look_in("/usr/lib/jvm", ".");
    look_in("/opt", ".");
#endif
    return found;
}

namespace {

// Closed on exec, except where a program is to have it.
struct Descriptor {
    int value = -1;
    explicit Descriptor(int fd = -1) : value(fd) {}
    Descriptor(Descriptor&& other) noexcept : value(std::exchange(other.value, -1)) {}
    Descriptor& operator=(Descriptor&&) = delete;
    ~Descriptor() {
        if (value >= 0) close(value);
    }
    explicit operator bool() const { return value >= 0; }
};

Descriptor output_file(const fs::path& path) { return Descriptor(open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)); }

struct FileLock final : Lock {
    explicit FileLock(Descriptor d) : file(std::move(d)) {}
    ~FileLock() override = default;
    const Descriptor file;
};

// `inherited`: a descriptor the program gets under the same number. 0: failed, errno says why.
pid_t start(const std::vector<std::wstring>& command, int output, int inherited, short flags) {
    std::vector<std::string> text;
    for (const std::wstring& a : command) text.push_back(narrow(a));
    std::vector<char*> arguments;
    for (std::string& a : text) arguments.push_back(a.data());
    arguments.push_back(nullptr);
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    if (output >= 0) {
        posix_spawn_file_actions_adddup2(&files, output, 1);
        posix_spawn_file_actions_adddup2(&files, output, 2);
    }
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setflags(&attributes, flags);
    posix_spawnattr_setpgroup(&attributes, 0);
    if (inherited >= 0) fcntl(inherited, F_SETFD, 0);
    pid_t child = 0;
    const int error = posix_spawn(&child, arguments[0], &files, &attributes, arguments.data(), environ);
    if (inherited >= 0) fcntl(inherited, F_SETFD, FD_CLOEXEC);
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&files);
    if (!error) return child;
    errno = error;
    return 0;
}

int wait(pid_t child) {
    int status = 0;
    while (waitpid(child, &status, 0) < 0)
        if (errno != EINTR) return 1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

volatile sig_atomic_t g_child = 0;  // the session in the foreground
void on_signal(int) {
    if (g_child > 0) kill(g_child, SIGTERM);  // the app ends, and this program after it
}

}  // namespace

int run_program(const std::vector<std::wstring>& command, const fs::path& output) {
    const Descriptor file = output_file(output);
    const pid_t child = start(command, file.value, -1, 0);
    return child ? wait(child) : -1;
}

bool same_volume(const fs::path& a, const fs::path& b) {
    struct stat one, other;
    return stat(a.c_str(), &one) == 0 && stat(b.c_str(), &other) == 0 && one.st_dev == other.st_dev;
}

std::unique_ptr<Lock> lock_container(const fs::path& directory) {
    Descriptor file(open((directory / "in-use").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644));
    if (!file) return nullptr;
    // container_in_use may have it for a moment.
    for (int i = 0; flock(file.value, LOCK_EX | LOCK_NB) != 0; ++i) {
        if (i == 20) return nullptr;
        usleep(10000);
    }
    if (ftruncate(file.value, 0) != 0) return nullptr;
    return std::make_unique<FileLock>(std::move(file));
}

bool container_in_use(const fs::path& directory) {
    const Descriptor file(open((directory / "in-use").c_str(), O_RDONLY | O_CLOEXEC));
    return file && flock(file.value, LOCK_SH | LOCK_NB) != 0 && errno == EWOULDBLOCK;
}

bool run_session(const std::vector<std::wstring>& command, const fs::path&, Lock& held, const fs::path& output, int& code, std::string& error) {
    const int lock = static_cast<FileLock&>(held).file.value;
    const Descriptor file = output.empty() ? Descriptor() : output_file(output);
    if (!output.empty() && !file) return error = "cannot write " + output.string() + ": " + strerror(errno), false;
    // A group or a session of its own: an interrupt from the terminal reaches
    // this program only, which asks the app to end.
    if (output.empty())
        for (const int signal : {SIGINT, SIGTERM, SIGHUP}) ::signal(signal, on_signal);
    const pid_t child = start(command, file.value, lock, output.empty() ? POSIX_SPAWN_SETPGROUP : POSIX_SPAWN_SETSID);
    if (!child) return error = std::string("cannot start the runtime: ") + strerror(errno), false;
    const std::string id = std::to_string(child) + "\n";
    if (pwrite(lock, id.data(), id.size(), 0) < 0) std::fprintf(stderr, "axrb-container: `stop` will not find this session: %s\n", strerror(errno));
    code = 0;
    if (!output.empty()) return true;
    g_child = child;
    code = wait(child);
    g_child = 0;
    return true;
}

bool ask_session_to_end(const fs::path& directory, std::string& error) {
    // The session may be just starting.
    for (int i = 0; i < 100; ++i) {
        std::string text;
        if (os::read_file((directory / "in-use").wstring(), 64, text) && text.size() > 1 && text.back() == '\n') {
            const pid_t id = static_cast<pid_t>(std::strtol(text.c_str(), nullptr, 10));
            if (id > 1 && kill(id, SIGTERM) == 0) return true;
            error = strerror(errno);
            return false;
        }
        if (!container_in_use(directory)) return true;
        usleep(20000);
    }
    error = "it has not said which process it is";
    return false;
}

}  // namespace axrb::hle::host
