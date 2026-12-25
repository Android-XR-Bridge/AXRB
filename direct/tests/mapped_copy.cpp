// Host test of reading mapped Vulkan memory (runtime/vulkan/texture/mapped_copy.h):
// every alignment and size against memcpy and memcmp, up to the last byte before
// memory that must not be touched, and from write-combined memory where the
// system can give some; as the HLE runtime does it and as the others do.

#include "texture/mapped_copy.h"

#include <cstdio>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/mman.h>
#endif

namespace {

int g_failures = 0;
void check(bool ok, const char* what, int line) {
    if (ok) return;
    if (++g_failures < 20) std::printf("FAIL line %d: %s\n", line, what);
}
#define CHECK(x) check((x), #x, __LINE__)

using axrb::texture::copy_mapped;
using axrb::texture::mapped_equals;

constexpr size_t kBytes = 1 << 20, kGuard = 1 << 16;

// kBytes of memory with an inaccessible page right after them.
uint8_t* guarded(bool write_combined) {
#if defined(_WIN32)
    auto* at = static_cast<uint8_t*>(VirtualAlloc(nullptr, kBytes + kGuard, MEM_RESERVE, PAGE_NOACCESS));
    return at ? static_cast<uint8_t*>(VirtualAlloc(at, kBytes, MEM_COMMIT, PAGE_READWRITE | (write_combined ? PAGE_WRITECOMBINE : 0))) : nullptr;
#else
    if (write_combined) return nullptr;
    void* at = mmap(nullptr, kBytes + kGuard, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (at == MAP_FAILED || mprotect(static_cast<uint8_t*>(at) + kBytes, kGuard, PROT_NONE)) return nullptr;
    return static_cast<uint8_t*>(at);
#endif
}

uint8_t pattern(size_t i) { return static_cast<uint8_t>(i * 131 + (i >> 8) * 17 + 5); }

void test_copy(uint8_t* mapped) {
    for (size_t i = 0; i < kBytes; ++i) mapped[i] = pattern(i);
    std::vector<uint8_t> out(kBytes + 64);
    auto one = [&](size_t offset, size_t size, size_t shift) {
        std::fill(out.begin(), out.begin() + ptrdiff_t(std::min(out.size(), shift + size + 16)), uint8_t(0xee));
        copy_mapped(out.data() + shift, mapped + offset, size);
        bool same = true;
        for (size_t i = 0; i < size; ++i) same &= out[shift + i] == pattern(offset + i);
        for (size_t i = 0; i < shift; ++i) same &= out[i] == 0xee;
        for (size_t i = shift + size; i < std::min(out.size(), shift + size + 16); ++i) same &= out[i] == 0xee;
        CHECK(same);
        CHECK(mapped_equals(mapped + offset, out.data() + shift, size));
    };
    const size_t sizes[] = {0, 1, 15, 16, 17, 63, 64, 65, 127, 128, 129, 191, 192, 255, 4095, 4096, 4097, 8192 + 77};
    for (size_t offset = 0; offset < 66; ++offset)
        for (const size_t size : sizes) one(offset, size, offset % 5);
    for (const size_t size : sizes) one(kBytes - size, size, 3);  // the last byte before the guard
    one(0, kBytes, 0);
    one(8, kBytes - 8, 1);  // an ETC2 block's offset
}

void test_equals(uint8_t* mapped) {
    constexpr size_t kSize = 3 * 4096 + 100, kOffset = 24;
    std::vector<uint8_t> copy(kSize);
    copy_mapped(copy.data(), mapped + kOffset, kSize);
    CHECK(mapped_equals(mapped + kOffset, copy.data(), kSize));
    for (const size_t at : {size_t(0), size_t(39), size_t(40), size_t(4095), size_t(4096), size_t(9000), kSize - 1}) {
        mapped[kOffset + at] ^= 1;
        CHECK(!mapped_equals(mapped + kOffset, copy.data(), kSize));
        mapped[kOffset + at] ^= 1;
        CHECK(mapped_equals(mapped + kOffset, copy.data(), kSize));
    }
    mapped[kOffset + kSize] ^= 1;  // just outside
    CHECK(mapped_equals(mapped + kOffset, copy.data(), kSize));
}

// The bytes another thread wrote last are the ones read, however often the same lines were read before.
void test_fresh(uint8_t* mapped) {
    std::vector<uint8_t> out(64 << 10);
    for (int round = 0; round < 50; ++round) {
        std::thread([&] { std::memset(mapped, round, out.size()); }).join();
        copy_mapped(out.data(), mapped, out.size());
        CHECK(std::all_of(out.begin(), out.end(), [&](uint8_t v) { return v == uint8_t(round); }));
        std::memset(mapped, round + 100, out.size());  // and this thread's own
        copy_mapped(out.data(), mapped, out.size());
        CHECK(std::all_of(out.begin(), out.end(), [&](uint8_t v) { return v == uint8_t(round + 100); }));
    }
}

}  // namespace

int main() {
    CHECK(!axrb::texture::hle_textures());  // off unless a runtime asks for it
    int kinds = 0;
    for (const bool write_combined : {false, true}) {
        uint8_t* mapped = guarded(write_combined);
        if (!mapped) continue;
        ++kinds;
        for (const bool hle : {false, true}) {
            axrb::texture::configure_hle_textures(hle);
            test_copy(mapped);
            test_equals(mapped);
            test_fresh(mapped);
        }
    }
    CHECK(kinds > 0);
    std::printf(g_failures ? "%d failures\n" : "ok, %d kinds of memory\n", g_failures ? g_failures : kinds);
    return g_failures != 0;
}
