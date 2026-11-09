#include "monitor_model.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace {

bool check(bool condition, const char* message) {
  if (condition) return true;
  std::fprintf(stderr, "system monitor model: %s\n", message);
  return false;
}

bool test_bounded_history() {
  plainroot::system_monitor::History history;
  constexpr uint64_t start = 1'000'000'000ULL;
  for (std::size_t i = 0; i < plainroot::system_monitor::kHistoryCapacity + 4;
       ++i) {
    if (!history.append(start + i * 1'000'000'000ULL,
                        static_cast<double>(i)))
      return check(false, "accepts a finite, increasing sample");
  }
  auto samples = history.graph_samples();
  if (!check(history.size() == plainroot::system_monitor::kHistoryCapacity,
             "history remains at its fixed capacity") ||
      !check(samples.size() == plainroot::system_monitor::kHistoryCapacity,
             "graph replacement is bounded") ||
      !check(samples.front().y == 4.0 && samples.back().y == 303.0,
             "ring replacement retains the newest samples") ||
      !check(samples.front().datum_id < samples.back().datum_id,
             "sample IDs remain ordered"))
    return false;
  const auto newest_timestamp = start + 303 * 1'000'000'000ULL;
  if (!check(std::abs(samples.back().x) < 1e-12,
             "newest sample is at the graph's relative-time origin") ||
      !check(std::abs(samples.front().x + 299.0) < 1e-9,
             "oldest retained sample uses relative seconds"))
    return false;
  (void)newest_timestamp;
  if (!check(!history.append(start, 1.0),
             "rejects an out-of-order timestamp") ||
      !check(!history.append(start + 304 * 1'000'000'000ULL,
                             std::numeric_limits<double>::infinity()),
             "rejects non-finite metric values"))
    return false;
  return true;
}

bool test_network_rates() {
  using plainroot::system_monitor::NetworkCounter;
  using plainroot::system_monitor::calculate_network_rates;
  const NetworkCounter previous{3, "eth0", 1000, 2000, 1'000'000'000ULL};
  const NetworkCounter current{3, "eth0", 4000, 5000, 2'000'000'000ULL};
  auto rates = calculate_network_rates(previous, current);
  if (!check(rates.has_value(), "calculates rates from monotonic counters") ||
      !check(rates->receive_bytes_per_second == 3000.0 &&
                 rates->transmit_bytes_per_second == 3000.0,
             "converts counter deltas to bytes per second"))
    return false;
  if (!check(!calculate_network_rates(previous, {4, "eth0", 4000, 5000, 2'000'000'000ULL}),
             "drops a sample after interface identity changes") ||
      !check(!calculate_network_rates(previous, {3, "eth0", 900, 5000, 2'000'000'000ULL}),
             "drops reset counters") ||
      !check(!calculate_network_rates(previous, {3, "eth0", 4000, 5000, 1'000'000'000ULL}),
             "drops non-increasing timestamps"))
    return false;
  return true;
}

}  // namespace

int main() {
  return test_bounded_history() && test_network_rates() ? EXIT_SUCCESS
                                                        : EXIT_FAILURE;
}
