#include "arun/log.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>
#endif

#include <array>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <mutex>

namespace arun::log {
namespace {

constexpr std::size_t kCategoryCount = static_cast<std::size_t>(Category::kCount);

// Hot-path categories start silenced (spec 22).
constexpr Level kDefaultLevel(Category c) {
  switch (c) {
    case Category::kVfs:
    case Category::kMemory:
    case Category::kAbi:
    case Category::kJni:
    case Category::kGraphics:
    case Category::kAudio:
    case Category::kInput:
      return Level::kWarn;
    default:
      return Level::kInfo;
  }
}

#ifdef _WIN32
using File = HANDLE;
const File kNoFile = INVALID_HANDLE_VALUE;
File StandardError() { return GetStdHandle(STD_ERROR_HANDLE); }
void Write(File file, const char* text, std::size_t length) {
  DWORD written = 0;
  WriteFile(file, text, static_cast<DWORD>(length), &written, nullptr);
}
File OpenAppend(const std::wstring& path) {
  return CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                     OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}
void Close(File file) { CloseHandle(file); }
unsigned long ThreadId() { return GetCurrentThreadId(); }
void LocalTime(std::tm* tm, const std::time_t* t) { localtime_s(tm, t); }
#else
using File = int;
constexpr File kNoFile = -1;
File StandardError() { return STDERR_FILENO; }
void Write(File file, const char* text, std::size_t length) {
  if (write(file, text, length) < 0) {
    // There is nowhere to say so.
  }
}
File OpenAppend(const std::wstring& path) {
  return open(std::filesystem::path(path).c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
}
void Close(File file) { close(file); }
unsigned long ThreadId() {
#ifdef __APPLE__
  std::uint64_t id = 0;
  pthread_threadid_np(nullptr, &id);
  return static_cast<unsigned long>(id);
#else
  return static_cast<unsigned long>(gettid());
#endif
}
void LocalTime(std::tm* tm, const std::time_t* t) { localtime_r(t, tm); }
#endif

struct State {
  std::mutex mutex;
  std::array<Level, kCategoryCount> levels{};
  File file = kNoFile;

  State() {
    for (std::size_t i = 0; i < kCategoryCount; ++i) {
      levels[i] = kDefaultLevel(static_cast<Category>(i));
    }
  }
};

State& state() {
  static State s;
  return s;
}

const char* LevelName(Level l) {
  switch (l) {
    case Level::kTrace: return "TRACE";
    case Level::kDebug: return "DEBUG";
    case Level::kInfo:  return "INFO ";
    case Level::kWarn:  return "WARN ";
    case Level::kError: return "ERROR";
    case Level::kOff:   return "OFF  ";
  }
  return "?????";
}

}  // namespace

const char* CategoryName(Category c) {
  switch (c) {
    case Category::kGeneral:   return "general";
    case Category::kInstall:   return "install";
    case Category::kManifest:  return "manifest";
    case Category::kVfs:       return "vfs";
    case Category::kMemory:    return "memory";
    case Category::kElf:       return "elf";
    case Category::kAbi:       return "abi";
    case Category::kThreads:   return "threads";
    case Category::kRuntime:   return "runtime";
    case Category::kJni:       return "jni";
    case Category::kLifecycle: return "lifecycle";
    case Category::kGraphics:  return "graphics";
    case Category::kAudio:     return "audio";
    case Category::kInput:     return "input";
    case Category::kSecurity:  return "security";
    case Category::kCount:     break;
  }
  return "unknown";
}

void SetLevel(Category category, Level level) {
  State& s = state();
  std::lock_guard lock(s.mutex);
  s.levels[static_cast<std::size_t>(category)] = level;
}

void SetGlobalLevel(Level level) {
  State& s = state();
  std::lock_guard lock(s.mutex);
  s.levels.fill(level);
}

bool Enabled(Category category, Level level) {
  State& s = state();
  std::lock_guard lock(s.mutex);
  return static_cast<int>(level) >= static_cast<int>(s.levels[static_cast<std::size_t>(category)]);
}

void Emit(Category category, Level level, std::string_view message) {
  using namespace std::chrono;
  const auto now = system_clock::now();
  const auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
  const std::time_t t = system_clock::to_time_t(now);
  std::tm tm{};
  LocalTime(&tm, &t);

  char line[4096];
  const int n = std::snprintf(
      line, sizeof(line), "%02d:%02d:%02d.%03lld [%s] %-9s tid=%lu %.*s\n",
      tm.tm_hour, tm.tm_min, tm.tm_sec, static_cast<long long>(ms.count()),
      LevelName(level), CategoryName(category), ThreadId(),
      static_cast<int>(message.size()), message.data());
  if (n <= 0) return;
  const std::size_t len = (static_cast<std::size_t>(n) < sizeof(line))
                              ? static_cast<std::size_t>(n)
                              : sizeof(line) - 1;

  State& s = state();
  std::lock_guard lock(s.mutex);
  Write(StandardError(), line, len);
  if (s.file != kNoFile) Write(s.file, line, len);
}

bool OpenFileSink(const std::wstring& path) {
  const File h = OpenAppend(path);
  if (h == kNoFile) return false;
  State& s = state();
  std::lock_guard lock(s.mutex);
  if (s.file != kNoFile) Close(s.file);
  s.file = h;
  return true;
}

void CloseFileSink() {
  State& s = state();
  std::lock_guard lock(s.mutex);
  if (s.file != kNoFile) {
    Close(s.file);
    s.file = kNoFile;
  }
}

}  // namespace arun::log
