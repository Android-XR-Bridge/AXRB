#pragma once
// The bytes waiting in a pipe: in a block they go around in, which grows as
// needed (most pipes only ever carry a byte that wakes a loop). Without
// `block`, in a deque, which moves them one at a time.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <vector>

namespace axrb {

class PipeBytes {
public:
    explicit PipeBytes(bool block) : in_block_(block) {}
    size_t size() const { return in_block_ ? count_ : deque_.size(); }
    bool empty() const { return size() == 0; }

    void append(const uint8_t* data, size_t n) {
        if (!in_block_) {
            deque_.insert(deque_.end(), data, data + n);
            return;
        }
        if (!n) return;
        if (count_ + n > block_.size()) {
            size_t room = std::max<size_t>(block_.size(), 64);
            while (room < count_ + n) room *= 2;
            std::vector<uint8_t> larger(room);
            copy_front(larger.data(), count_);
            block_.swap(larger);
            first_ = 0;
        }
        const size_t end = (first_ + count_) & (block_.size() - 1), before = std::min(n, block_.size() - end);
        std::memcpy(block_.data() + end, data, before);
        std::memcpy(block_.data(), data + before, n - before);
        count_ += n;
    }
    // The first `n` bytes, at most size(); they stay.
    std::vector<uint8_t> front(size_t n) const {
        if (!in_block_) return {deque_.begin(), deque_.begin() + static_cast<ptrdiff_t>(n)};
        std::vector<uint8_t> out(n);
        copy_front(out.data(), n);
        return out;
    }
    void drop(size_t n) {
        if (!in_block_) {
            deque_.erase(deque_.begin(), deque_.begin() + static_cast<ptrdiff_t>(n));
            return;
        }
        count_ -= n;
        first_ = count_ ? (first_ + n) & (block_.size() - 1) : 0;
    }

private:
    void copy_front(uint8_t* out, size_t n) const {
        if (!n) return;
        const size_t before = std::min(n, block_.size() - first_);
        std::memcpy(out, block_.data() + first_, before);
        std::memcpy(out + before, block_.data(), n - before);
    }

    const bool in_block_;
    std::deque<uint8_t> deque_;
    std::vector<uint8_t> block_;  // a power of two
    size_t first_ = 0, count_ = 0;
};

}  // namespace axrb
