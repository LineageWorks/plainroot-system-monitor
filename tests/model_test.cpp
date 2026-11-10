#include "monitor_model.hpp"

#include <array>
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

bool test_network_rate_axis_tracks_visible_traffic() {
  using plainroot::system_monitor::GraphSample;
  using plainroot::system_monitor::History;
  using plainroot::system_monitor::network_rate_axis_max;

  History receive;
  History transmit;
  constexpr uint64_t start = 1'000'000'000ULL;
  if (!check(receive.append(start, 2'300'000.0) &&
                 transmit.append(start, 410'000.0),
             "accepts initial high-rate traffic samples"))
    return false;
  for (std::size_t index = 1; index <= 15; ++index) {
    const auto timestamp = start + index * 1'000'000'000ULL;
    if (!receive.append(timestamp, 1200.0) ||
        !transmit.append(timestamp, 600.0))
      return check(false, "accepts low-rate traffic samples");
  }
  auto receive_samples = receive.graph_samples();
  auto transmit_samples = transmit.graph_samples();
  const double expanded =
      network_rate_axis_max(receive_samples, transmit_samples);
  if (!check(expanded == 5'000'000.0,
             "expands the range for a burst in recent traffic"))
    return false;

  if (!receive.append(start + 16 * 1'000'000'000ULL, 1000.0) ||
      !transmit.append(start + 16 * 1'000'000'000ULL, 500.0))
    return check(false, "accepts the next slow traffic sample");
  receive_samples = receive.graph_samples();
  transmit_samples = transmit.graph_samples();
  const double contracted =
      network_rate_axis_max(receive_samples, transmit_samples);
  if (!check(contracted == 2000.0,
             "contracts after the burst leaves the recent scale window") ||
      !check(receive_samples.front().x == -16.0,
             "retains older burst samples in the five-minute graph history"))
    return false;

  const std::array<GraphSample, 2> invalid{{
      {0.0, 1'000'000.0, 1, 0},
      {1.0, std::numeric_limits<double>::infinity(), 2, 1},
  }};
  return check(network_rate_axis_max(invalid, {}) == 1000.0,
               "uses a useful idle scale when no valid traffic is visible");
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

bool test_interface_name_display() {
  using plainroot::system_monitor::interface_name_for_display;
  const std::string native_name =
      std::string("net-") + "\xd9\x85" + "-\\x41-" + "\xff\n";
  const std::string expected =
      std::string("net-") + "\xd9\x85" + "-\\\\x41-\\xff\\x0a";
  const std::string malformed_utf8 = "\xc0\xaf\xe2\x82";
  const std::string escaped_malformed_utf8 = "\\xc0\\xaf\\xe2\\x82";
  return check(interface_name_for_display("enp0s31f6") == "enp0s31f6",
               "keeps ordinary ASCII interface names readable") &&
         check(interface_name_for_display(native_name) == expected,
               "preserves valid UTF-8 and escapes invalid or control bytes") &&
         check(interface_name_for_display(malformed_utf8) ==
                   escaped_malformed_utf8,
               "escapes overlong and truncated UTF-8 sequences") &&
         check(interface_name_for_display("\\xff") == "\\\\xff",
               "escapes backslashes so byte escapes stay unambiguous");
}

bool test_network_selection_and_recreation() {
  using plainroot::system_monitor::NetworkCounter;
  using plainroot::system_monitor::NetworkRateTracker;

  NetworkRateTracker tracker;
  const NetworkCounter initial[] = {
      {1, "sit0", 0, 0, 1'000'000'000ULL},
      {3, "eth0", 1000, 2000, 1'000'000'000ULL},
      {7, "wlan0", 5000, 6000, 1'000'000'000ULL},
  };
  auto observation = tracker.observe(initial, "");
  if (!check(observation.selected.has_value() &&
                 observation.selected->interface_name == "wlan0",
             "automatic selection prefers the interface with existing traffic") ||
      !check(!observation.rates.has_value(),
             "the first selected sample has no rate"))
    return false;

  const NetworkCounter next[] = {
      {1, "sit0", 0, 0, 2'000'000'000ULL},
      {3, "eth0", 15'000, 20'000, 2'000'000'000ULL},
      {7, "wlan0", 7000, 8000, 2'000'000'000ULL},
  };
  observation = tracker.observe(next, "");
  if (!check(observation.rates.has_value() &&
                 observation.selected->interface_name == "wlan0" &&
                 observation.rates->receive_bytes_per_second == 2000.0 &&
                 observation.rates->transmit_bytes_per_second == 2000.0,
             "automatic selection keeps its live interface while available"))
    return false;

  observation = tracker.observe(next, "eth0");
  if (!check(observation.selected.has_value() &&
                 observation.selected->interface_name == "eth0",
             "an explicit selection takes precedence over automatic choice") ||
      !check(!observation.rates.has_value(),
             "switching interface suppresses a cross-interface rate"))
    return false;

  observation = tracker.observe(next, "wlan0");
  if (!check(observation.selected.has_value() &&
                 observation.selected->interface_name == "wlan0",
             "an explicit selection can switch the tracked interface") ||
      !check(!observation.rates.has_value(),
             "an explicit switch starts a fresh rate baseline"))
    return false;

  const NetworkCounter after_removal[] = {
      {3, "eth0", 2000, 3000, 3'000'000'000ULL},
  };
  observation = tracker.observe(after_removal, "wlan0");
  if (!check(observation.selected.has_value() &&
                 observation.selected->interface_name == "eth0",
             "a removed selection falls back to an available interface") ||
      !check(!observation.rates.has_value(),
             "a hotplug fallback does not mix interface counters"))
    return false;

  observation = tracker.observe({}, "");
  if (!check(!observation.selected.has_value() && !observation.rates.has_value(),
             "an empty interface snapshot clears selection history"))
    return false;

  NetworkRateTracker waiting_for_traffic;
  const NetworkCounter inactive[] = {
      {1, "sit0", 0, 0, 1'000'000'000ULL},
      {7, "wlan0", 0, 0, 1'000'000'000ULL},
  };
  observation = waiting_for_traffic.observe(inactive, "");
  if (!check(observation.selected.has_value() &&
                 observation.selected->interface_name == "sit0",
             "automatic selection stays deterministic before counters move"))
    return false;
  const NetworkCounter traffic_started[] = {
      {1, "sit0", 0, 0, 2'000'000'000ULL},
      {7, "wlan0", 10, 20, 2'000'000'000ULL},
  };
  observation = waiting_for_traffic.observe(traffic_started, "");
  if (!check(observation.selected.has_value() &&
                 observation.selected->interface_name == "wlan0",
             "automatic selection follows traffic when its idle choice stays at zero") ||
      !check(!observation.rates.has_value(),
             "automatic selection does not carry rates between interfaces"))
    return false;

  NetworkRateTracker same_name_recreation;
  const NetworkCounter old_identity[] = {
      {7, "wlan0", 50'000, 60'000, 3'000'000'000ULL},
  };
  (void)same_name_recreation.observe(old_identity, "wlan0");
  const NetworkCounter recreated[] = {
      {12, "wlan0", 100, 200, 4'000'000'000ULL},
  };
  observation = same_name_recreation.observe(recreated, "wlan0");
  if (!check(observation.selected.has_value() &&
                 observation.selected->interface_index == 12,
             "same-name interface recreation adopts its new kernel index") ||
      !check(!observation.rates.has_value(),
             "same-name recreation cannot create a counter-reset spike"))
    return false;

  observation = tracker.observe(recreated, "wlan0");
  if (!check(observation.selected.has_value() &&
                 observation.selected->interface_index == 12,
             "a re-created interface can be selected by its name") ||
      !check(!observation.rates.has_value(),
             "re-created interfaces start with a fresh rate baseline"))
    return false;
  const NetworkCounter recreated_next[] = {
      {12, "wlan0", 300, 500, 5'000'000'000ULL},
  };
  observation = tracker.observe(recreated_next, "wlan0");
  return check(observation.rates.has_value() &&
                   observation.rates->receive_bytes_per_second == 200.0 &&
                   observation.rates->transmit_bytes_per_second == 300.0,
               "rates resume after the re-created interface warms up");
}

}  // namespace

int main() {
  return test_bounded_history() &&
                 test_network_rate_axis_tracks_visible_traffic() &&
                 test_network_rates() &&
                 test_interface_name_display() &&
                 test_network_selection_and_recreation()
             ? EXIT_SUCCESS
             : EXIT_FAILURE;
}
