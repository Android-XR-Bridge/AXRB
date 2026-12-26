#pragma once
// What the container tool (container_tool.cpp) needs of the host's operating
// system: programs, and who uses a container. container_host_windows.cpp has
// it for Windows, container_host_posix.cpp for macOS and Linux.

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace axrb::hle::host {

extern const char kRuntimeProgram[];   // the file name of the runtime
extern const wchar_t kPathSeparator;   // between the entries of a class path
extern const char kDefaultRoot[];      // default_root() in words
extern const char kAudioDevice[];      // what sound that is heard is called

std::string narrow(const std::wstring& text);
std::wstring widen(const std::string& text);
std::wstring environment(const wchar_t* name);
std::filesystem::path program_file();   // this program
std::filesystem::path default_root();   // of the containers
// The file of a JDK that has the virtual machine, or that runs programs.
std::filesystem::path java_program(const std::filesystem::path& jdk);
bool usable_jdk(const std::filesystem::path& directory);
std::vector<std::filesystem::path> installed_jdks();  // the best last

// Runs a program and waits for it: its exit code, or -1 if it did not start.
int run_program(const std::vector<std::wstring>& command, const std::filesystem::path& output);

// Whether two directories are on one volume, so that renaming moves files.
bool same_volume(const std::filesystem::path& a, const std::filesystem::path& b);

// Held while a container is in use. A session's process holds it as well, so
// it is free again when that process is gone, however it ended.
class Lock {
public:
    virtual ~Lock() = default;
};
// Null: it is in use.
std::unique_ptr<Lock> lock_container(const std::filesystem::path& directory);
// Asked without keeping a session from starting.
bool container_in_use(const std::filesystem::path& directory);

// Runs the app of the container `held` is of. With `output` it is left running,
// else this waits, and an interrupt of this program ends the app. False, and
// `error`, if it did not start.
bool run_session(const std::vector<std::wstring>& command, const std::filesystem::path& directory, Lock& held, const std::filesystem::path& output,
                 int& code, std::string& error);
// Asks the app to end, as closing its window does.
bool ask_session_to_end(const std::filesystem::path& directory, std::string& error);

}  // namespace axrb::hle::host
