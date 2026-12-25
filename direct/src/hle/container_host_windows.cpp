// The container tool on Windows (container_host.h).

#include "container_host.h"

#include <windows.h>

#include <algorithm>
#include <cwchar>
#include <iterator>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;

namespace axrb::hle::host {

const char kRuntimeProgram[] = "axrb-direct.exe";
const wchar_t kPathSeparator = L';';
const char kDefaultRoot[] = "%LOCALAPPDATA%\\AXRB\\containers";
const char kAudioDevice[] = "wasapi";

std::string narrow(const std::wstring& text) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}
std::wstring widen(const std::string& text) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}

std::wstring environment(const wchar_t* name) {
    wchar_t text[2048];
    const DWORD n = GetEnvironmentVariableW(name, text, static_cast<DWORD>(std::size(text)));
    return n && n < std::size(text) ? std::wstring(text) : std::wstring();
}

fs::path program_file() {
    wchar_t path[2048];
    const DWORD n = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    return std::wstring(path, n);
}

fs::path default_root() { return fs::path(environment(L"LOCALAPPDATA")) / "AXRB" / "containers"; }

fs::path java_program(const fs::path& jdk) { return jdk / "bin" / "java.exe"; }

bool usable_jdk(const fs::path& directory) {
    std::error_code ec;
    return !directory.empty() && fs::exists(directory / "bin" / "server" / "jvm.dll", ec) && fs::exists(java_program(directory), ec);
}

std::vector<fs::path> installed_jdks() {
    std::error_code ec;
    const fs::path programs = environment(L"ProgramFiles");
    for (const wchar_t* vendor : {L"Java", L"Eclipse Adoptium", L"Microsoft"}) {
        std::vector<fs::path> found;
        for (const auto& entry : fs::directory_iterator(programs / vendor, ec))
            if (entry.path().filename().wstring().starts_with(L"jdk-21") && usable_jdk(entry.path())) found.push_back(entry.path());
        std::sort(found.begin(), found.end());
        if (!found.empty()) return found;
    }
    return {};
}

namespace {

std::string last_error(DWORD code = GetLastError()) { return std::system_category().message(static_cast<int>(code)); }

// As CommandLineToArgvW takes it apart again.
std::wstring quoted(const std::wstring& argument) {
    if (!argument.empty() && argument.find_first_of(L" \t\"") == std::wstring::npos) return argument;
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (const wchar_t c : argument) {
        if (c == L'\\') {
            ++slashes;
        } else {
            if (c == L'"') out.append(slashes + 1, L'\\');
            slashes = 0;
        }
        out += c;
    }
    out.append(slashes, L'\\');
    return out + L"\"";
}

struct Handle {
    HANDLE value = nullptr;
    explicit Handle(HANDLE h = nullptr) : value(h == INVALID_HANDLE_VALUE ? nullptr : h) {}
    Handle(Handle&& other) noexcept : value(std::exchange(other.value, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept {
        std::swap(value, other.value);
        return *this;
    }
    ~Handle() {
        if (value) CloseHandle(value);
    }
    explicit operator bool() const { return value != nullptr; }
};

// Starts a program that inherits `handles` and nothing else.
Handle start(const std::vector<std::wstring>& arguments, HANDLE output, std::vector<HANDLE> handles, DWORD flags) {
    std::wstring line;
    for (const std::wstring& a : arguments) line += (line.empty() ? L"" : L" ") + quoted(a);
    STARTUPINFOEXW info{};
    info.StartupInfo.cb = sizeof info;
    info.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    Handle null(CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr));
    auto usable = [&](HANDLE h) {
        return h && h != INVALID_HANDLE_VALUE && SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) ? h : null.value;
    };
    info.StartupInfo.hStdInput = null.value;
    info.StartupInfo.hStdOutput = usable(output ? output : GetStdHandle(STD_OUTPUT_HANDLE));
    info.StartupInfo.hStdError = usable(output ? output : GetStdHandle(STD_ERROR_HANDLE));
    for (HANDLE h : {info.StartupInfo.hStdInput, info.StartupInfo.hStdOutput, info.StartupInfo.hStdError})
        if (h && std::find(handles.begin(), handles.end(), h) == handles.end()) handles.push_back(h);
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<uint8_t> list(size);
    info.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list.data());
    if (!InitializeProcThreadAttributeList(info.lpAttributeList, 1, 0, &size)) return Handle();
    UpdateProcThreadAttribute(info.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(), handles.size() * sizeof(HANDLE), nullptr,
                              nullptr);
    PROCESS_INFORMATION process{};
    const BOOL ok = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, flags | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                                   &info.StartupInfo, &process);
    const DWORD error = GetLastError();
    DeleteProcThreadAttributeList(info.lpAttributeList);
    if (!ok) {
        SetLastError(error);
        return Handle();
    }
    CloseHandle(process.hThread);
    return Handle(process.hProcess);
}

int wait(const Handle& process) {
    WaitForSingleObject(process.value, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(process.value, &code);
    return static_cast<int>(code);
}

Handle output_file(const fs::path& path) {
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    return Handle(CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
}

// A file nobody else can open.
struct FileLock final : Lock {
    explicit FileLock(Handle h) : file(std::move(h)) {}
    const Handle file;
};

// The event that ends a container's session (AXRB_DIRECT_STOP_EVENT).
std::wstring stop_event_name(const fs::path& directory) {
    std::error_code ec;
    std::wstring path = fs::weakly_canonical(directory, ec).wstring();
    uint64_t hash = 14695981039346656037ull;  // FNV-1a
    CharLowerBuffW(path.data(), static_cast<DWORD>(path.size()));
    for (const wchar_t c : path) hash = (hash ^ c) * 1099511628211ull;
    wchar_t text[64];
    swprintf_s(text, L"Local\\AXRB-container-%016llx", hash);
    return text;
}

HANDLE g_stop = nullptr;  // of the session in the foreground
BOOL WINAPI on_console_event(DWORD) {
    SetEvent(g_stop);
    return TRUE;  // the app ends, and this program after it
}

}  // namespace

int run_program(const std::vector<std::wstring>& command, const fs::path& output) {
    const Handle file = output_file(output);
    const Handle process = start(command, file.value, {}, 0);
    return process ? wait(process) : -1;
}

bool same_volume(const fs::path& a, const fs::path& b) {
    const auto volume = [](const fs::path& path) {
        std::wstring root(path.native().size() + 2, L'\0');
        return GetVolumePathNameW(path.c_str(), root.data(), static_cast<DWORD>(root.size())) ? root : std::wstring();
    };
    const std::wstring one = volume(a);
    return !one.empty() && _wcsicmp(one.c_str(), volume(b).c_str()) == 0;
}

std::unique_ptr<Lock> lock_container(const fs::path& directory) {
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    Handle file(CreateFileW((directory / "in-use").c_str(), GENERIC_WRITE, 0, &inherit, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
    return file ? std::make_unique<FileLock>(std::move(file)) : nullptr;
}

bool container_in_use(const fs::path& directory) {
    const Handle file(CreateFileW((directory / "in-use").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                  OPEN_EXISTING, 0, nullptr));
    return !file && GetLastError() == ERROR_SHARING_VIOLATION;
}

bool run_session(const std::vector<std::wstring>& command, const fs::path& directory, Lock& held, const fs::path& output, int& code, std::string& error) {
    // Inherited, so the event is there for `stop` from the first moment.
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    const std::wstring event_name = stop_event_name(directory);
    const Handle stop(CreateEventW(&inherit, TRUE, FALSE, event_name.c_str()));
    if (!stop) return error = "cannot make the stop event: " + last_error(), false;
    ResetEvent(stop.value);
    SetEnvironmentVariableW(L"AXRB_DIRECT_STOP_EVENT", event_name.c_str());
    const HANDLE lock = static_cast<FileLock&>(held).file.value;
    if (!output.empty()) {
        const Handle file = output_file(output);
        if (!file) return error = "cannot write " + narrow(output.wstring()) + ": " + last_error(), false;
        const Handle process = start(command, file.value, {lock, stop.value}, CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP);
        if (!process) return error = "cannot start the runtime: " + last_error(), false;
        code = 0;
        return true;
    }
    // Ctrl+C reaches this program only, which asks the app to end.
    g_stop = stop.value;
    SetConsoleCtrlHandler(on_console_event, TRUE);
    const Handle process = start(command, nullptr, {lock, stop.value}, CREATE_NEW_PROCESS_GROUP);
    if (!process) return error = "cannot start the runtime: " + last_error(), false;
    code = wait(process);
    return true;
}

bool ask_session_to_end(const fs::path& directory, std::string& error) {
    const Handle event(OpenEventW(EVENT_MODIFY_STATE, FALSE, stop_event_name(directory).c_str()));
    if (!event) return error = last_error(), false;
    SetEvent(event.value);
    return true;
}

}  // namespace axrb::hle::host
