// The bytes in a pipe (src/pipe_bytes.h): the block they go around in against
// the deque, with the same random pieces going in and out.
#include "pipe_bytes.h"

#include <cstdio>
#include <random>

using axrb::PipeBytes;

int main() {
    constexpr size_t kCapacity = 65536;
    int failures = 0;
    size_t moved = 0;
    std::mt19937 random(1);
    for (int round = 0; round < 300; ++round) {
        PipeBytes block(true), deque(false);
        const size_t largest = size_t{1} << (random() % 18);  // of a piece; some fill the pipe
        const unsigned in = 1 + random() % 9;                 // of ten steps
        for (int step = 0; step < 400; ++step) {
            if (random() % 10 < in) {
                std::vector<uint8_t> data(std::min<size_t>(random() % (largest + 1), kCapacity - deque.size()));
                for (uint8_t& b : data) b = static_cast<uint8_t>(random());
                block.append(data.data(), data.size());
                deque.append(data.data(), data.size());
                moved += data.size();
            } else {
                const size_t n = std::min<size_t>(random() % (largest + 1), deque.size());
                failures += block.front(n) != deque.front(n);
                if (random() % 8) block.drop(n), deque.drop(n);  // not when the reader's memory is bad
            }
            failures += block.size() != deque.size() || block.empty() != deque.empty();
        }
        failures += block.front(block.size()) != deque.front(deque.size());
    }
    std::printf("pipe bytes: %zu MiB, %d failure(s)\n", moved >> 20, failures);
    return failures || moved < (size_t{64} << 20);
}
