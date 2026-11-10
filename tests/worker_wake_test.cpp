#include "worker_wake.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <semaphore>
#include <stop_token>
#include <thread>
#include <time.h>

namespace {

bool check(bool condition, const char* message) {
  if (condition) return true;
  std::fprintf(stderr, "system monitor worker wake: %s\n", message);
  return false;
}

bool signal_before_wait_is_not_lost() {
  plainroot::system_monitor::WorkerWake wake;
  const auto observed = wake.generation();
  wake.signal();
  return check(wake.wait_for_change_for(std::stop_token{}, observed,
                                        std::chrono::milliseconds(1)),
               "state changes before sleeping are observed immediately");
}

bool timed_wait_remains_asleep_without_a_change() {
  plainroot::system_monitor::WorkerWake wake;
  const auto observed = wake.generation();
  return check(!wake.wait_for_change_for(std::stop_token{}, observed,
                                         std::chrono::milliseconds(5)),
               "active sampling wait expires without a state change");
}

bool thread_cpu_time_ns(uint64_t* value) {
  if (value == nullptr) return false;
  timespec time{};
  if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time) != 0) return false;
  *value = static_cast<uint64_t>(time.tv_sec) * 1'000'000'000ULL +
           static_cast<uint64_t>(time.tv_nsec);
  return true;
}

bool timed_wait_uses_blocking_sleep() {
  using namespace std::chrono_literals;
  plainroot::system_monitor::WorkerWake wake;
  const auto observed = wake.generation();
  std::binary_semaphore waiter_started{0};
  bool changed = true;
  bool cpu_clock_valid = false;
  uint64_t elapsed_ns = 0;
  uint64_t cpu_ns = 0;
  std::jthread waiter([&](std::stop_token token) {
    const auto wall_start = std::chrono::steady_clock::now();
    uint64_t cpu_start = 0;
    const bool has_cpu_start = thread_cpu_time_ns(&cpu_start);
    waiter_started.release();
    changed = wake.wait_for_change_for(token, observed, 200ms);
    uint64_t cpu_end = 0;
    cpu_clock_valid = has_cpu_start && thread_cpu_time_ns(&cpu_end);
    if (cpu_clock_valid) cpu_ns = cpu_end - cpu_start;
    elapsed_ns = static_cast<uint64_t>(std::chrono::duration_cast<
                                           std::chrono::nanoseconds>(
                                               std::chrono::steady_clock::now() -
                                               wall_start)
                                               .count());
  });
  waiter_started.acquire();
  waiter.join();

  return check(!changed, "wait expires when no state change arrives") &&
         check(elapsed_ns >= 150'000'000ULL,
               "wait stays asleep for most of its requested interval") &&
         check(cpu_clock_valid, "thread CPU time is measurable") &&
         check(cpu_ns < 20'000'000ULL,
               "wait consumes less than 20 ms of CPU over 200 ms wall time");
}

bool paused_wait_returns_on_state_change() {
  plainroot::system_monitor::WorkerWake wake;
  const auto observed = wake.generation();
  std::binary_semaphore waiter_started{0};
  std::atomic<bool> changed{false};
  std::jthread waiter([&](std::stop_token token) {
    waiter_started.release();
    changed.store(wake.wait_for_change(token, observed),
                  std::memory_order_release);
  });
  waiter_started.acquire();
  wake.signal();
  waiter.join();
  return check(changed.load(std::memory_order_acquire),
               "paused sampling wakes only after a state change");
}

}  // namespace

int main() {
  return signal_before_wait_is_not_lost() &&
                 timed_wait_remains_asleep_without_a_change() &&
                 timed_wait_uses_blocking_sleep() &&
                 paused_wait_returns_on_state_change()
             ? 0
             : 1;
}
