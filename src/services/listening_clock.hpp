#pragma once
#include "models/types.hpp"
#include <functional>
#include <mutex>
namespace cta {
struct ListeningSample {
  uint64_t elapsed_ns = 0;
  int64_t heard_at_ms = 0;
};
// Accumulate actual playing intervals; source position is deliberately absent.
class ListeningClock {
  std::mutex mutex_;
  std::function<int64_t()> clock_, wall_;
  int64_t last_;
  bool playing_ = false, buffering_ = false, seeking_ = false;
  ListeningSample value_;
  void settle() {
    auto now = clock_();
    if (playing_ && !buffering_ && !seeking_ && now > last_) {
      value_.elapsed_ns += uint64_t(now - last_);
      value_.heard_at_ms = wall_();
    }
    last_ = now;
  }

public:
  ListeningClock(
      std::function<int64_t()> clock =
          [] {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(
                       std::chrono::steady_clock::now().time_since_epoch())
                .count();
          },
      std::function<int64_t()> wall = now_ms)
      : clock_(std::move(clock)), wall_(std::move(wall)), last_(clock_()) {}
  void playing(bool value) {
    std::lock_guard guard(mutex_);
    settle();
    playing_ = value;
  }
  void buffering(bool value) {
    std::lock_guard guard(mutex_);
    settle();
    buffering_ = value;
  }
  void seeking(bool value) {
    std::lock_guard guard(mutex_);
    settle();
    seeking_ = value;
  }
  void reset_state() {
    std::lock_guard guard(mutex_);
    settle();
    playing_ = buffering_ = seeking_ = false;
  }
  ListeningSample sample() {
    std::lock_guard guard(mutex_);
    settle();
    return value_;
  }
};
} // namespace cta
