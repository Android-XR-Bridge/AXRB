// Turns for work on large images.
//
// Purpose: many threads that load pictures at the same time must leave
//   processors to the user interface, and must not need the memory of all
//   their pictures at once.
// Design: first come, first served, so that a very large image gets its turn
//   too. At most `most` images are in work at once, and together they have no
//   more pixels than the budget; an image above the budget goes when it is
//   alone. Small ones, such as icons, never wait and are not counted.
// Thread affinity: thread-safe.
#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace arun::fw {

class ImageTurns {
 public:
  static constexpr std::size_t kSmall = 1u << 20;           // pixels
  static constexpr std::size_t kAlone = ~std::size_t{0};  // waits until no other is in work

  // `budget` is asked again before each decision; it must not use this object.
  using Budget = std::size_t (*)();
  ImageTurns(std::size_t most, Budget budget) : most_(most), budget_(budget) {}

  class Turn {
   public:
    // Waits for its turn, and ends it when destroyed. No waiting without `turns`.
    Turn(ImageTurns* turns, std::size_t pixels) : turns_(pixels > kSmall ? turns : nullptr), pixels_(pixels) {
      if (turns_ != nullptr) turns_->Take(pixels_);
    }
    Turn(const Turn&) = delete;
    ~Turn() {
      if (turns_ != nullptr) turns_->Give(pixels_);
    }

   private:
    ImageTurns* const turns_;
    const std::size_t pixels_;
  };

 private:
  bool Fits(std::size_t pixels) const {
    if (count_ == 0) return true;
    if (count_ >= most_) return false;
    const std::size_t budget = budget_();
    return pixels_ <= budget && pixels <= budget - pixels_;
  }
  void Take(std::size_t pixels) {
    {
      std::unique_lock<std::mutex> hold(lock_);
      const std::uint64_t ticket = last_++;
      changed_.wait(hold, [&] { return ticket == first_ && Fits(pixels); });
      ++first_;
      ++count_;
      pixels_ += pixels;
    }
    changed_.notify_all();  // the next one may fit as well
  }
  void Give(std::size_t pixels) {
    {
      std::lock_guard<std::mutex> hold(lock_);
      --count_;
      pixels_ -= pixels;
    }
    changed_.notify_all();
  }

  std::mutex lock_;
  std::condition_variable changed_;
  const std::size_t most_;
  const Budget budget_;
  std::uint64_t first_ = 0, last_ = 0;  // the tickets of those who wait
  std::size_t count_ = 0, pixels_ = 0;  // in work
};

}  // namespace arun::fw
