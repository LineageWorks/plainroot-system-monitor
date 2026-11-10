#ifndef PLAINROOT_SYSTEM_MONITOR_WORKER_WAKE_HPP
#define PLAINROOT_SYSTEM_MONITOR_WORKER_WAKE_HPP

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <stop_token>

namespace plainroot::system_monitor {

// A generation-based wake signal avoids losing a UI state change that arrives
// between the worker's state snapshot and the start of its condition wait.
class WorkerWake final {
 public:
  uint64_t generation() const noexcept {
    return generation_.load(std::memory_order_acquire);
  }

  void signal() noexcept {
    {
      std::lock_guard lock(mutex_);
      generation_.fetch_add(1, std::memory_order_release);
    }
    condition_.notify_all();
  }

  bool wait_for_change(std::stop_token stop_token,
                       uint64_t observed_generation) {
    std::unique_lock lock(mutex_);
    return condition_.wait(lock, stop_token, [&] {
      return generation() != observed_generation;
    });
  }

  template <typename Rep, typename Period>
  bool wait_for_change_for(std::stop_token stop_token,
                           uint64_t observed_generation,
                           std::chrono::duration<Rep, Period> timeout) {
    std::unique_lock lock(mutex_);
    return condition_.wait_for(lock, stop_token, timeout, [&] {
      return generation() != observed_generation;
    });
  }

 private:
  std::atomic<uint64_t> generation_{0};
  std::mutex mutex_;
  std::condition_variable_any condition_;
};

}  // namespace plainroot::system_monitor

#endif
