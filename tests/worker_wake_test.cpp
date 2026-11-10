#include "worker_wake.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <semaphore>
#include <stop_token>
#include <thread>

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
                 paused_wait_returns_on_state_change()
             ? 0
             : 1;
}
