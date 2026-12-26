// Threads that start and end while a library is loaded, as an arm64 library the
// runtime loads and runs. The loader's lock is held while constructors run, so a new or
// ending thread must not need it: on Android a constructor can start a thread and wait
// for it (bionic keeps the list of TLS modules under a lock of its own). The library
// loads numbered copies of itself, and the constructor of each
//
// - starts a thread, which finds the copy's thread-local variables initialised, and
//   waits for its end, pthread_key destructor included,
// - waits until other threads have started and ended threads of their own.
//
// Those other threads look at the thread-local variables of every copy loaded so far, in
// each thread they start and in themselves. Some of the threads they start stay until the
// next copy is there: a thread and a library that come at the same moment must not miss
// each other.
//
// With a main() that calls axrb_loader_threads_test it also runs as a program of
// Android's own linker, which passes it (Android 16's, under qemu).

#include <dlfcn.h>
#include <pthread.h>
#include <sched.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#define EXPORT extern "C" __attribute__((visibility("default")))

namespace {

constexpr int kCopies = 40, kMakers = 3;

// The digits are replaced in each copy, here and in its soname.
thread_local char t_name[] = "copy-00";
thread_local char t_zero[200];

// What a thread finds in the variables of one library, which it then changes.
bool fresh(char* name, char* zero, int copy) {
    char expected[sizeof t_name];
    snprintf(expected, sizeof expected, "copy-%02d", copy);
    bool good = !memcmp(name, expected, sizeof expected);
    for (size_t i = 0; i < sizeof t_zero; ++i) good &= !zero[i];
    memset(name, 'x', sizeof t_name);
    memset(zero, 'x', sizeof t_zero);
    return good;
}

int g_copy;  // which one this is
pthread_key_t g_key;
std::atomic<int> g_started{0}, g_ended{0};
bool g_waited = false;

__attribute__((constructor)) void start() {
    // The first library's count of threads that ended; not set while that one is loaded.
    const char* text = getenv("AXRB_LOADER_THREADS");
    auto* others = text ? reinterpret_cast<std::atomic<int>*>(strtoull(text, nullptr, 16)) : nullptr;
    g_copy = atoi(t_name + 5);
    pthread_key_create(&g_key, [](void*) { ++g_ended; });
    pthread_t thread;
    if (pthread_create(&thread, nullptr, [](void*) -> void* {
            g_started = fresh(t_name, t_zero, g_copy) ? 1 : -1;
            pthread_setspecific(g_key, &g_key);
            return nullptr;
        }, nullptr) != 0) return;
    pthread_join(thread, nullptr);
    if (others)
        for (const int before = *others; *others - before < 2 * kMakers;) sched_yield();
    g_waited = true;
}

}  // namespace

EXPORT int axrb_copy_constructed() { return g_waited && g_started == 1 && g_ended == 1; }
EXPORT int axrb_copy_fresh(int copy) { return fresh(t_name, t_zero, copy); }

namespace {

int (*g_fresh[kCopies + 1])(int);
std::atomic<int> g_loaded{0}, g_made{0}, g_wrong{0};
std::atomic<bool> g_stop{false};

void look(int& seen) {
    for (const int loaded = g_loaded; seen < loaded; ++seen)
        if (!g_fresh[seen + 1](seen + 1)) ++g_wrong;
}

void make_threads() {
    int seen = 0;
    while (!g_stop) {
        std::thread([] {
            int none = 0;
            look(none);
        }).join();
        ++g_made;
        look(seen);
    }
}

void make_lasting_threads() {
    while (!g_stop) {
        const int loaded = g_loaded;
        auto wait = [loaded] { return g_loaded == loaded && !g_stop && usleep(500) == 0; };
        std::vector<std::thread> threads;
        while (wait())
            if (threads.size() < 8)
                threads.emplace_back([wait] {
                    while (wait()) {}
                    int none = 0;
                    look(none);
                });
        for (std::thread& thread : threads) thread.join();
    }
}

void open_and_close() {
    while (!g_stop) {
        if (void* library = dlopen("libm.so", RTLD_NOW)) dlclose(library);
        else ++g_wrong;
        sched_yield();
    }
}

std::string read_file(const char* path) {
    std::string bytes;
    if (FILE* file = fopen(path, "rb")) {
        char part[4096];
        while (const size_t got = fread(part, 1, sizeof part, file)) bytes.append(part, got);
        fclose(file);
    }
    return bytes;
}

bool write_copy(const std::string& path, std::string bytes, int copy) {
    char name[sizeof t_name], soname[] = "loader_threads_test.so";
    snprintf(name, sizeof name, "copy-%02d", copy);
    snprintf(soname, sizeof soname, "loader_threads_t_%02d.so", copy);
    for (const auto& [from, to] : {std::pair{"copy-00", name}, std::pair{"loader_threads_test.so", soname}})
        for (size_t at = 0; (at = bytes.find(from, at)) != std::string::npos; ++at) bytes.replace(at, strlen(to), to);
    FILE* file = fopen(path.c_str(), "wb");
    if (!file) return false;
    const bool written = fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
    return fclose(file) == 0 && written;
}

}  // namespace

EXPORT int axrb_loader_threads_test() {
    int failures = !axrb_copy_constructed();
    Dl_info self{};
    dladdr(reinterpret_cast<void*>(axrb_loader_threads_test), &self);
    const std::string bytes = read_file(self.dli_fname), directory = "/data/local/tmp/loader-threads";
    mkdir("/data/local", 0777), mkdir("/data/local/tmp", 0777), mkdir(directory.c_str(), 0777);
    char address[32];
    snprintf(address, sizeof address, "%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(&g_made)));
    setenv("AXRB_LOADER_THREADS", address, 1);
    std::vector<std::thread> threads;
    for (int i = 0; i < kMakers; ++i) threads.emplace_back(make_threads);
    for (int i = 0; i < 2; ++i) threads.emplace_back(make_lasting_threads);
    threads.emplace_back(open_and_close);
    for (int copy = 1; copy <= kCopies; ++copy) {
        const std::string path = directory + "/copy" + std::to_string(copy) + ".so";
        void* library = write_copy(path, bytes, copy) ? dlopen(path.c_str(), RTLD_NOW) : nullptr;
        auto constructed = reinterpret_cast<int (*)()>(library ? dlsym(library, "axrb_copy_constructed") : nullptr);
        g_fresh[copy] = reinterpret_cast<int (*)(int)>(library ? dlsym(library, "axrb_copy_fresh") : nullptr);
        if (!constructed || !g_fresh[copy]) {
            printf("copy %d: %s\n", copy, library ? "a function is missing" : dlerror());
            ++failures;
            break;
        }
        if (!constructed()) printf("copy %d: its constructor's thread went wrong\n", copy), ++failures;
        g_loaded = copy;
        for (const int before = g_made; g_made - before < kMakers;) sched_yield();
    }
    g_stop = true;
    for (std::thread& thread : threads) thread.join();
    failures += g_wrong;
    printf("%d copies, %d threads, %d of them or their makers saw wrong values\n", g_loaded.load(), g_made.load(), g_wrong.load());
    printf("loader threads test: %d failure(s)\n", failures);
    fflush(stdout);
    return failures ? 1 : 0;
}
