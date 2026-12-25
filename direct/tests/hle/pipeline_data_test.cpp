// What ANGLE keeps of the driver's pipeline data (src/hle/pipeline_data.h) over a
// fake driver: every answer is the driver's own, for generated sizes, failures
// and buffers, except that a size above the limit is 0.
#define VK_NO_PROTOTYPES 1
#include "hle/pipeline_data.h"

#include <algorithm>
#include <cstdio>
#include <random>
#include <vector>

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s\n", what);
    ++failures;
}

// The driver's pipeline cache.
struct Cache {
    size_t bytes;
    VkResult result;
};
VkResult VKAPI_CALL driver(VkDevice, VkPipelineCache handle, size_t* size, void* data) {
    const Cache& cache = *reinterpret_cast<const Cache*>(handle);
    if (cache.result != VK_SUCCESS) return cache.result;
    if (!data) {
        *size = cache.bytes;
        return VK_SUCCESS;
    }
    const VkResult r = *size < cache.bytes ? VK_INCOMPLETE : VK_SUCCESS;
    *size = std::min(*size, cache.bytes);
    for (size_t i = 0; i < *size; ++i) static_cast<uint8_t*>(data)[i] = static_cast<uint8_t>(i * 7 + cache.bytes);
    return r;
}

// Asks for the size (no buffer) or the data; whether the answer is right.
bool compare(size_t most, const Cache& cache, const size_t* room) {
    const auto handle = reinterpret_cast<VkPipelineCache>(const_cast<Cache*>(&cache));
    std::vector<uint8_t> got(room ? *room + 1 : 0, 0xcc), expected = got;
    size_t size = room ? *room : 12345, own = size, left_out = 777;
    const VkResult r = axrb::hle::pipeline_data(&driver, most, VK_NULL_HANDLE, handle, &size, room ? got.data() : nullptr, &left_out);
    const VkResult reference = driver(VK_NULL_HANDLE, handle, &own, room ? expected.data() : nullptr);
    const bool trimmed = !room && reference == VK_SUCCESS && own > most;
    return r == reference && size == (trimmed ? 0 : own) && left_out == (trimmed ? own : 0) && got == expected;
}

}  // namespace

int main() {
    using axrb::hle::kept_pipeline_data;
    const size_t usual = size_t{1} << 20;
    check(kept_pipeline_data(nullptr) == usual && kept_pipeline_data("") == usual && kept_pipeline_data("1") == usual, "1 MB unless told otherwise");
    check(kept_pipeline_data("0") == SIZE_MAX, "0 keeps everything");
    check(kept_pipeline_data("all") == 0, "all keeps nothing");

    std::mt19937_64 random(1);
    std::vector<size_t> sizes = {0, 1, 32, 11115, usual - 1, usual, usual + 1, (size_t{2} << 20) + 32, 2272385};
    for (int i = 0; i < 400; ++i) sizes.push_back(random() % (size_t{1} << (10 + random() % 13)));
    for (const size_t most : {usual, SIZE_MAX, size_t{0}}) {
        bool right = true;
        for (const size_t bytes : sizes) {
            for (const VkResult result : {VK_SUCCESS, VK_ERROR_OUT_OF_HOST_MEMORY}) right &= compare(most, {bytes, result}, nullptr);
            for (const size_t room : {bytes, bytes / 2, bytes + 9}) right &= compare(most, {bytes, VK_SUCCESS}, &room);
        }
        check(right, "the driver's answers, sizes above the limit as 0");
    }
    if (!failures) std::printf("ok\n");
    return failures ? 1 : 0;
}
