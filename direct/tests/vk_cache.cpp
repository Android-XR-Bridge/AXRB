// Host test of the Vulkan dispatch caches (src/vk_cache.h).

#include "vk_cache.h"

#include <atomic>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;
void check(bool ok, const char* what, int line) {
    if (ok) return;
    ++g_failures;
    std::printf("FAIL line %d: %s\n", line, what);
}
#define CHECK(x) check((x), #x, __LINE__)

using axrb::vkcache::GenerationCache;
using axrb::vkcache::LiteralCache;

void* value(size_t i) { return reinterpret_cast<void*>(static_cast<uintptr_t>(0x1000 + i * 8)); }

void test_literal_cache() {
    static LiteralCache<64> cache;
    static char names[64][8] = {};  // 64 distinct addresses, as string literals are
    CHECK(cache.find(names[0]) == nullptr);
    CHECK(!cache.insert(nullptr, value(1)));
    CHECK(!cache.insert(names[0], nullptr));  // a command the host lacks is not remembered
    CHECK(cache.find(names[0]) == nullptr && cache.size() == 0);
    for (size_t i = 0; i < 64; ++i) CHECK(cache.insert(names[i], value(i)));
    CHECK(cache.size() == 64);
    for (size_t i = 0; i < 64; ++i) CHECK(cache.find(names[i]) == value(i));
    // Full: an unknown key is a miss (no endless probe), and is refused.
    static char other[8] = {};
    CHECK(cache.find(other) == nullptr);
    CHECK(!cache.insert(other, value(99)));
    // The same key again keeps its one entry.
    CHECK(cache.insert(names[5], value(500)) && cache.find(names[5]) == value(500) && cache.size() == 64);

    // Equal text at another address is another key.
    static LiteralCache<8> small;
    static char a[] = "vkQueueSubmit", b[] = "vkQueueSubmit";
    CHECK(small.insert(a, value(1)) && small.find(b) == nullptr);
    CHECK(small.insert(b, value(2)) && small.find(a) == value(1) && small.find(b) == value(2));
}

// Render threads resolving the same commands at once: every thread finds
// either nothing yet or the right value, and in the end all are present.
void test_literal_cache_threads() {
    static LiteralCache<512> cache;
    static char names[300][4] = {};
    std::atomic<bool> go{false};
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&, t] {
            while (!go.load()) std::this_thread::yield();
            for (int round = 0; round < 200; ++round) {
                for (size_t n = 0; n < 300; ++n) {
                    const size_t i = (n * 7 + static_cast<size_t>(t) * 37) % 300;
                    void* found = cache.find(names[i]);
                    if (found && found != value(i)) wrong.fetch_add(1);
                    if (!found && !cache.insert(names[i], value(i))) wrong.fetch_add(1);
                }
            }
        });
    }
    go.store(true);
    for (auto& t : threads) t.join();
    CHECK(wrong.load() == 0);
    CHECK(cache.size() == 300);
    for (size_t i = 0; i < 300; ++i) CHECK(cache.find(names[i]) == value(i));
}

void test_generation_cache() {
    GenerationCache<void*, std::shared_ptr<const int>> last;
    int device_a = 0, device_b = 0;
    CHECK(!last.hit(1, &device_a));  // empty: table generations start at 1
    CHECK(!last.hit(1, nullptr));
    auto calls = std::make_shared<const int>(7);
    last.set(1, &device_a, calls);
    CHECK(last.hit(1, &device_a) && last.value.get() == calls.get());
    CHECK(!last.hit(1, &device_b));  // another device
    CHECK(!last.hit(2, &device_a));  // the devices changed: asked again
    CHECK(calls.use_count() == 2);   // the thread's reference keeps the calls alive
    // A device without substitution is remembered too (no lock for it either).
    last.set(2, &device_b, nullptr);
    CHECK(last.hit(2, &device_b) && last.value == nullptr);
    CHECK(calls.use_count() == 1);
}

}  // namespace

int main() {
    test_literal_cache();
    test_literal_cache_threads();
    test_generation_cache();
    if (g_failures) {
        std::printf("VK_CACHE_FAIL (%d)\n", g_failures);
        return 1;
    }
    std::puts("VK_CACHE_PASS");
    return 0;
}
