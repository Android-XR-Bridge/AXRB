// Reports crashes of host code: the exception, the faulting function and the
// host call stack with symbols from axrb-direct.pdb, then the guest state of
// the thread if it is a guest thread.

#include "crash.h"

#include "cpu.h"
#include "kernel.h"
#include "log.h"

#include <windows.h>
#include <dbghelp.h>

#include <atomic>
#include <mutex>
#include <cstdio>
#include <exception>
#include <string>

namespace axrb {

namespace {

std::atomic<bool> g_reporting{false};

std::string describe_host(void* address) {
    char text[512];
    HMODULE module = nullptr;
    char path[MAX_PATH] = "?";
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       static_cast<LPCSTR>(address), &module);
    if (module) GetModuleFileNameA(module, path, MAX_PATH);
    const char* base = std::strrchr(path, '\\');
    base = base ? base + 1 : path;
    alignas(SYMBOL_INFO) char storage[sizeof(SYMBOL_INFO) + 256];
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(storage);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = 255;
    DWORD64 displacement = 0;
    if (SymFromAddr(GetCurrentProcess(), reinterpret_cast<DWORD64>(address), &displacement, symbol)) {
        IMAGEHLP_LINE64 line{sizeof line};
        DWORD column = 0;
        if (SymGetLineFromAddr64(GetCurrentProcess(), reinterpret_cast<DWORD64>(address), &column, &line))
            std::snprintf(text, sizeof text, "%s!%s+0x%llx (%s:%lu)", base, symbol->Name, (unsigned long long)displacement,
                          line.FileName, line.LineNumber);
        else
            std::snprintf(text, sizeof text, "%s!%s+0x%llx", base, symbol->Name, (unsigned long long)displacement);
    } else {
        std::snprintf(text, sizeof text, "%s+0x%llx", base,
                      (unsigned long long)(reinterpret_cast<uint64_t>(address) - reinterpret_cast<uint64_t>(module)));
    }
    return text;
}

LPTOP_LEVEL_EXCEPTION_FILTER g_next_filter = nullptr;  // one installed before ours (the JVM's)

LONG WINAPI unhandled(EXCEPTION_POINTERS* info) {
    crashing();
    if (g_reporting.exchange(true)) return g_next_filter ? g_next_filter(info) : EXCEPTION_CONTINUE_SEARCH;
    const EXCEPTION_RECORD* r = info->ExceptionRecord;
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS);
    SymInitialize(GetCurrentProcess(), nullptr, TRUE);
    LOGE("crash", "host exception 0x%08lx at %s", r->ExceptionCode, describe_host(r->ExceptionAddress).c_str());
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2)
        LOGE("crash", "  %s of address 0x%llx", r->ExceptionInformation[0] == 1 ? "write" : r->ExceptionInformation[0] == 8 ? "execute" : "read",
             (unsigned long long)r->ExceptionInformation[1]);
    // Walk the faulting context.
    CONTEXT context = *info->ContextRecord;
    STACKFRAME64 frame{};
    frame.AddrPC.Offset = context.Rip;
    frame.AddrPC.Mode = AddrModeFlat;
    frame.AddrStack.Offset = context.Rsp;
    frame.AddrStack.Mode = AddrModeFlat;
    frame.AddrFrame.Offset = context.Rbp;
    frame.AddrFrame.Mode = AddrModeFlat;
    for (int depth = 0; depth < 40; ++depth) {
        if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, GetCurrentProcess(), GetCurrentThread(), &frame, &context, nullptr,
                         SymFunctionTableAccess64, SymGetModuleBase64, nullptr) ||
            !frame.AddrPC.Offset)
            break;
        LOGE("crash", "  #%02d %s", depth, describe_host(reinterpret_cast<void*>(frame.AddrPC.Offset)).c_str());
    }
    if (GuestThread* t = current_thread(); t && t->cpu) dump_thread_state(*t, "guest state at the host crash");
    log_flush();
    return g_next_filter ? g_next_filter(info) : EXCEPTION_CONTINUE_SEARCH;
}

// An exception nothing caught: its type, and the host stack where terminate ran
// (the thrower's frames are still on it: no unwinding happened yet).
[[noreturn]] void terminated() {
    crashing();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS);
    SymInitialize(GetCurrentProcess(), nullptr, TRUE);
    std::string what = "unknown";
    if (auto e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const std::exception& x) {
            what = std::string("std::exception: ") + x.what();
        } catch (const ThreadExit& x) {
            what = "ThreadExit(" + std::to_string(x.code) + ") outside a guest thread's run loop";
        } catch (...) {
            what = "a non-standard exception";
        }
    }
    LOGE("crash", "terminate: %s", what.c_str());
    void* frames[48];
    const USHORT n = CaptureStackBackTrace(0, 48, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) LOGE("crash", "  #%02u %s", i, describe_host(frames[i]).c_str());
    if (GuestThread* t = current_thread(); t && t->cpu) dump_thread_state(*t, "guest state at terminate");
    log_flush();
    TerminateProcess(GetCurrentProcess(), 0xE06D7363);
    for (;;) {}
}

// The type name of a thrown MSVC C++ exception (x64 ThrowInfo uses image-relative offsets).
std::string thrown_type(const EXCEPTION_RECORD* r) {
    if (r->NumberParameters < 4) return "?";
    const auto base = static_cast<uint64_t>(r->ExceptionInformation[3]);
    const auto* info = reinterpret_cast<const int32_t*>(r->ExceptionInformation[2]);
    if (!info || !base) return "?";
    // ThrowInfo: attributes, pmfnUnwind, pForwardCompat, pCatchableTypeArray
    const auto* array = reinterpret_cast<const int32_t*>(base + static_cast<uint32_t>(info[3]));
    if (array[0] < 1) return "?";
    const auto* type = reinterpret_cast<const int32_t*>(base + static_cast<uint32_t>(array[1]));
    // CatchableType: properties, pType (TypeDescriptor: pVFTable, spare, name[])
    const char* name = reinterpret_cast<const char*>(base + static_cast<uint32_t>(type[1]) + 16);
    return name;
}

// First-chance C++ exceptions other than ThreadExit (which ends threads
// normally): an exception crossing translated code or HotSpot frames can end
// the process without reaching terminate, so they are logged when thrown.
LONG CALLBACK first_chance(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* r = info->ExceptionRecord;
    if (r->ExceptionCode == EXCEPTION_STACK_OVERFLOW) {
        // Little stack is left: no formatting library calls.
        static std::atomic<int> once{0};
        if (once.fetch_add(1) == 0) {
            char text[96] = "E/crash: host stack overflow on thread ";
            size_t n = std::strlen(text);
            DWORD tid = GetCurrentThreadId();
            char digits[12];
            int d = 0;
            do digits[d++] = static_cast<char>('0' + tid % 10); while ((tid /= 10) && d < 11);
            while (d) text[n++] = digits[--d];
            text[n++] = '\n';
            DWORD written = 0;
            WriteFile(GetStdHandle(STD_ERROR_HANDLE), text, static_cast<DWORD>(n), &written, nullptr);
            log_raw(text, n);
            log_flush();
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (r->ExceptionCode != 0xE06D7363) return EXCEPTION_CONTINUE_SEARCH;
    const std::string type = thrown_type(r);
    if (type.find("ThreadExit") != std::string::npos || type.find("RetryInRunLoop") != std::string::npos) return EXCEPTION_CONTINUE_SEARCH;
    static std::atomic<int> reported{0};
    if (reported.fetch_add(1) >= 20) return EXCEPTION_CONTINUE_SEARCH;
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS);
    static std::once_flag symbols;
    std::call_once(symbols, [] { SymInitialize(GetCurrentProcess(), nullptr, TRUE); });
    LOGW("crash", "C++ exception %s thrown", type.c_str());
    void* frames[32];
    const USHORT n = CaptureStackBackTrace(1, 32, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) LOGW("crash", "  #%02u %s", i, describe_host(frames[i]).c_str());
    return EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

void install_crash_reporter() {
    SetUnhandledExceptionFilter(unhandled);
    std::set_terminate(terminated);
    AddVectoredExceptionHandler(0, first_chance);
}

void reinstall_crash_filter() {
    LPTOP_LEVEL_EXCEPTION_FILTER previous = SetUnhandledExceptionFilter(unhandled);
    if (previous != unhandled) g_next_filter = previous;
}

}  // namespace axrb
