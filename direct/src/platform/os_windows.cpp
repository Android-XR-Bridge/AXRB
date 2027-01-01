// os.h on Windows.

#include "os.h"

#include "../log.h"
#include "text.h"

#include <windows.h>
#include <bcrypt.h>
#include <psapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace axrb::os {

namespace {

int64_t filetime_ns(const FILETIME& ft) {
    return static_cast<int64_t>(((static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime) * 100);
}

// One high-resolution timer per thread that ever waits with a deadline.
struct ThreadTimer {
    HANDLE handle = nullptr;
    ~ThreadTimer() {
        if (handle) CloseHandle(handle);
    }
    // Armed for `ns` from now. Setting the timer also resets it, so one left
    // armed (or fired) by an earlier wait that ended early needs no cancelling.
    bool arm(int64_t ns) {
        if (!handle) handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        // Windows before 10 1803 has ordinary timers only.
        if (!handle) handle = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
        LARGE_INTEGER due;
        due.QuadPart = -std::max<int64_t>(1, ns / 100);
        return handle && SetWaitableTimer(handle, &due, 0, nullptr, nullptr, FALSE);
    }
};
thread_local ThreadTimer t_timer;

// Milliseconds for a wait without the timer. INFINITE is reserved by Win32; a
// finite long wait must not become that sentinel, a short one not zero.
DWORD milliseconds(int64_t ns) { return static_cast<DWORD>(std::clamp<int64_t>(ns / 1000000, 1, MAXDWORD - 1)); }

struct Start {
    ThreadEntry entry;
    void* param;
};

DWORD WINAPI thread_main(void* param) {
    const Start start = *static_cast<Start*>(param);
    delete static_cast<Start*>(param);
    start.entry(start.param);
    return 0;
}

}  // namespace

int64_t ticks_per_second() {
    static const int64_t frequency = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return static_cast<int64_t>(f.QuadPart);
    }();
    return frequency;
}

int64_t realtime_ns() {
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    const uint64_t t = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    return static_cast<int64_t>((t - 116444736000000000ull) * 100);
}

CpuTimes process_cpu_times() {
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return {};
    return {filetime_ns(user), filetime_ns(kernel)};
}

SystemTimes system_cpu_times() {
    FILETIME idle{}, kernel{}, user{};
    GetSystemTimes(&idle, &kernel, &user);  // the kernel's time includes the idle time
    const uint64_t idle_ns = filetime_ns(idle);
    return {idle_ns, filetime_ns(kernel) - idle_ns, static_cast<uint64_t>(filetime_ns(user))};
}

CpuTimes thread_times(Thread thread) {
    FILETIME created, exited, kernel, user;
    if (!thread || !GetThreadTimes(thread, &created, &exited, &kernel, &user)) return {};
    return {filetime_ns(user), filetime_ns(kernel)};
}

CpuTimes thread_cpu_times() { return thread_times(GetCurrentThread()); }

int64_t process_cpu_ns() {
    const CpuTimes t = process_cpu_times();
    return t.user_ns + t.kernel_ns;
}

int64_t thread_cpu_ns() {
    const CpuTimes t = thread_cpu_times();
    return t.user_ns + t.kernel_ns;
}

void sleep_ms(uint32_t ms) { Sleep(ms); }

void sleep_ns(int64_t ns) {
    if (ns <= 0) return;
    if (t_timer.arm(ns) && WaitForSingleObject(t_timer.handle, INFINITE) == WAIT_OBJECT_0) return;
    Sleep(milliseconds(ns));
}

int wait_any(const Event* events, int count, int64_t timeout_ns) {
    HANDLE handles[MAXIMUM_WAIT_OBJECTS];
    count = std::min(count, MAXIMUM_WAIT_OBJECTS - 1);
    std::copy_n(events, count, handles);
    DWORD total = static_cast<DWORD>(count), wait = INFINITE;
    if (timeout_ns == 0) {
        wait = 0;
    } else if (timeout_ns > 0) {
        if (t_timer.arm(timeout_ns)) handles[total++] = t_timer.handle;
        else wait = milliseconds(timeout_ns);
    }
    const DWORD got = WaitForMultipleObjects(total, handles, FALSE, wait);
    return got < WAIT_OBJECT_0 + static_cast<DWORD>(count) ? static_cast<int>(got - WAIT_OBJECT_0) : -1;
}

Thread thread_start(ThreadEntry entry, void* param, size_t stack_bytes, bool suspended, ThreadId* id) {
    auto* start = new Start{entry, param};
    ThreadId ignored = 0;
    HANDLE thread = CreateThread(nullptr, stack_bytes, thread_main, start,
                                 (suspended ? CREATE_SUSPENDED : 0) | STACK_SIZE_PARAM_IS_A_RESERVATION, id ? id : &ignored);
    if (!thread) delete start;
    return thread;
}

void thread_resume(Thread thread) { ResumeThread(thread); }

Thread thread_self() {
    HANDLE copy = nullptr;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &copy, 0, FALSE, DUPLICATE_SAME_ACCESS);
    return copy;
}

void thread_close(Thread thread) {
    if (thread) CloseHandle(thread);
}

void thread_wait(Thread thread) { WaitForSingleObject(thread, INFINITE); }

void thread_set_nice(Thread thread, int nice) {
    int priority = THREAD_PRIORITY_LOWEST;
    if (nice <= -16) priority = THREAD_PRIORITY_HIGHEST;
    else if (nice <= -8) priority = THREAD_PRIORITY_ABOVE_NORMAL;
    else if (nice < 5) priority = THREAD_PRIORITY_NORMAL;
    else if (nice < 15) priority = THREAD_PRIORITY_BELOW_NORMAL;
    SetThreadPriority(thread ? thread : GetCurrentThread(), priority);
}

void set_this_thread_name(const char* utf8) { SetThreadDescription(GetCurrentThread(), widen(utf8).c_str()); }
void thread_set_name(Thread thread, const char* utf8) { SetThreadDescription(thread, widen(utf8).c_str()); }
void this_thread_is_interactive() {}  // Windows raises what a window or a deadline needs itself
void this_thread_is_background() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); }

int processor_count() {
    // Fewer than the machine's when the player (or a core-parking tool) restricts the process.
    DWORD_PTR allowed = 0, system = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &allowed, &system) && allowed) return static_cast<int>(__popcnt64(allowed));
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return static_cast<int>(info.dwNumberOfProcessors);
}

uint32_t current_processor() { return GetCurrentProcessorNumber(); }
void barrier_all_threads() { FlushProcessWriteBuffers(); }

bool keep_timer_resolution_when_hidden() {
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;  // not left to the system,
    state.StateMask = 0;                                                    // but off
    return SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof state) != 0;
}

void exit_process(int code) {
    before_exit();
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
    std::abort();  // not reached
}

void random_bytes(void* out, size_t size) {
    auto* at = static_cast<uint8_t*>(out);
    while (size) {
        const ULONG n = static_cast<ULONG>(std::min<size_t>(size, 1u << 30));
        BCryptGenRandom(nullptr, at, n, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        at += n;
        size -= n;
    }
}

MemoryStatus memory_status() {
    MEMORYSTATUSEX status{sizeof status};
    GlobalMemoryStatusEx(&status);
    PROCESS_MEMORY_COUNTERS_EX counters{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof counters);
    return {status.ullTotalPhys, status.ullAvailPhys, counters.PrivateUsage, counters.WorkingSetSize,
            counters.PeakWorkingSetSize};
}

int compare_text(const char16_t* a, size_t a_length, const char16_t* b, size_t b_length) {
    const int order = CompareStringEx(LOCALE_NAME_USER_DEFAULT, 0, reinterpret_cast<const wchar_t*>(a), static_cast<int>(a_length),
                                      reinterpret_cast<const wchar_t*>(b), static_cast<int>(b_length), nullptr, nullptr, 0);
    return order ? order - CSTR_EQUAL : 0;
}

uint32_t process_id() { return GetCurrentProcessId(); }

bool process_running(uint32_t id) {
    const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, id);
    if (!process) return GetLastError() != ERROR_INVALID_PARAMETER;
    const bool running = WaitForSingleObject(process, 0) != WAIT_OBJECT_0;
    CloseHandle(process);
    return running;
}

ZoneOffsets zone_offsets() {
    TIME_ZONE_INFORMATION info{};
    GetTimeZoneInformation(&info);
    return {-static_cast<int64_t>(info.Bias) * 60, -static_cast<int64_t>(info.Bias + info.DaylightBias) * 60};
}

// An argument as CommandLineToArgvW and the C runtime take it apart again.
static std::wstring quoted(const std::wstring& argument) {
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

int run_program(const std::wstring& program, const std::vector<std::wstring>& arguments, std::string* error) {
    std::wstring line = quoted(program);
    for (const std::wstring& a : arguments) line += L" " + quoted(a);
    STARTUPINFOW info{};
    info.cb = sizeof info;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &info, &process)) {
        if (error) *error = "error " + std::to_string(GetLastError());
        return -1;
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return static_cast<int>(code);
}

std::string time_zone() {
    DYNAMIC_TIME_ZONE_INFORMATION info{};
    if (GetDynamicTimeZoneInformation(&info) == TIME_ZONE_ID_INVALID) return "UTC";
    using Fn = int32_t(__cdecl*)(const wchar_t*, int32_t, const char*, wchar_t*, int32_t, int32_t*);
    static HMODULE icu = LoadLibraryW(L"icu.dll");
    if (!icu) return "UTC";
    auto fn = reinterpret_cast<Fn>(GetProcAddress(icu, "ucal_getTimeZoneIDForWindowsID"));
    if (!fn) return "UTC";
    wchar_t id[128]{};
    int32_t error = 0;
    const int32_t n = fn(info.TimeZoneKeyName, -1, nullptr, id, 128, &error);
    return error > 0 || n <= 0 ? "UTC" : narrow(std::wstring(id, static_cast<size_t>(n)));
}

std::string locales() {
    ULONG count = 0, size = 0;
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr, &size) || size == 0) return "";
    std::wstring names(size, L'\0');
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, names.data(), &size)) return "";
    std::string list;
    for (const wchar_t* name = names.c_str(); *name; name += wcslen(name) + 1) {
        if (!list.empty()) list += ',';
        list += narrow(name);
    }
    return list;
}

std::string user_languages() {
    // "Preferred languages" of the Windows settings.
    std::wstring names(4096, L'\0');
    DWORD size = static_cast<DWORD>((names.size() - 2) * sizeof(wchar_t));
    if (RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\International\\User Profile", L"Languages", RRF_RT_REG_MULTI_SZ, nullptr,
                     names.data(), &size) != ERROR_SUCCESS || !names[0])
        return locales();
    std::string list;
    for (const wchar_t* name = names.c_str(); *name; name += wcslen(name) + 1) list += (list.empty() ? "" : ",") + narrow(name);
    return list;
}

std::wstring environment(const wchar_t* name) {
    std::wstring value(MAX_PATH * 4, L'\0');
    value.resize(GetEnvironmentVariableW(name, value.data(), static_cast<DWORD>(value.size())));
    return value;
}

void set_environment(const char* name, const char* value) { _putenv_s(name, value ? value : ""); }

void* library_open(const std::wstring& path, std::string* error) {
    HMODULE module = LoadLibraryW(path.c_str());
    if (!module && error) *error = "error " + std::to_string(GetLastError());
    return module;
}
void* library_symbol(void* library, const char* name) {
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name));
}
void library_close(void* library) { FreeLibrary(static_cast<HMODULE>(library)); }
std::wstring library_file_name(const wchar_t* name) { return std::wstring(name) + L".dll"; }

std::wstring application_data_directory() {
    PWSTR local = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) dir = local;
    CoTaskMemFree(local);
    return dir;
}

std::wstring program_directory() {
    wchar_t path[MAX_PATH * 4]{};
    GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    std::wstring dir = path;
    return dir.substr(0, dir.find_last_of(L"\\/") + 1);
}

std::string describe_host_address(const void* address) {
    HMODULE module = nullptr;
    char path[MAX_PATH] = "?";
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       static_cast<LPCSTR>(address), &module);
    if (module) GetModuleFileNameA(module, path, MAX_PATH);
    char text[MAX_PATH + 32];
    std::snprintf(text, sizeof text, "%s+0x%llx", path,
                  static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module)));
    return text;
}

void* code_allocate(size_t bytes) { return VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE); }

void write_code(void* to, const void* from, size_t bytes) {
    std::memcpy(to, from, bytes);
    FlushInstructionCache(GetCurrentProcess(), to, bytes);
}

}  // namespace axrb::os
