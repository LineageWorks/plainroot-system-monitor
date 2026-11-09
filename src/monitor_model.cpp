#include "monitor_model.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace plainroot::system_monitor {

bool History::append(uint64_t timestamp_ns, double value) noexcept {
  if (timestamp_ns == 0 || !std::isfinite(value)) return false;
  if (size_ != 0) {
    const auto latest_index = (begin_ + size_ - 1) % values_.size();
    if (timestamp_ns <= values_[latest_index].timestamp_ns) return false;
  }
  auto id = next_datum_id_++;
  if (id == 0) id = next_datum_id_++;
  const TimedValue next{timestamp_ns, id, value};
  if (size_ < values_.size()) {
    values_[(begin_ + size_) % values_.size()] = next;
    ++size_;
  } else {
    values_[begin_] = next;
    begin_ = (begin_ + 1) % values_.size();
  }
  return true;
}

std::vector<GraphSample> History::graph_samples() const {
  std::vector<GraphSample> result;
  result.reserve(size_);
  if (size_ == 0) return result;
  const auto latest_index = (begin_ + size_ - 1) % values_.size();
  const uint64_t latest_ns = values_[latest_index].timestamp_ns;
  const uint64_t oldest_allowed =
      latest_ns > kHistoryWindowNs ? latest_ns - kHistoryWindowNs : 0;
  for (std::size_t offset = 0; offset < size_; ++offset) {
    const auto& value = values_[(begin_ + offset) % values_.size()];
    if (value.timestamp_ns < oldest_allowed) continue;
    const double relative_seconds =
        (static_cast<double>(value.timestamp_ns) -
         static_cast<double>(latest_ns)) /
        1'000'000'000.0;
    result.push_back({relative_seconds, value.value, value.datum_id, 1});
  }
  return result;
}

std::optional<NetworkRates> calculate_network_rates(
    const NetworkCounter& previous,
    const NetworkCounter& current) noexcept {
  if (previous.interface_index == 0 || current.interface_index == 0 ||
      previous.interface_index != current.interface_index ||
      previous.interface_name != current.interface_name ||
      current.timestamp_ns <= previous.timestamp_ns ||
      current.receive_bytes < previous.receive_bytes ||
      current.transmit_bytes < previous.transmit_bytes)
    return std::nullopt;
  const double seconds = static_cast<double>(
      current.timestamp_ns - previous.timestamp_ns) / 1'000'000'000.0;
  if (!std::isfinite(seconds) || seconds <= 0.0) return std::nullopt;
  const NetworkRates rates{
      static_cast<double>(current.receive_bytes - previous.receive_bytes) /
          seconds,
      static_cast<double>(current.transmit_bytes - previous.transmit_bytes) /
          seconds};
  if (!std::isfinite(rates.receive_bytes_per_second) ||
      !std::isfinite(rates.transmit_bytes_per_second))
    return std::nullopt;
  return rates;
}

NetworkObservation NetworkRateTracker::observe(
    std::span<const NetworkCounter> interfaces,
    std::string_view preferred_interface) {
  const NetworkCounter* selected = nullptr;
  if (!preferred_interface.empty()) {
    const auto preferred = std::find_if(
        interfaces.begin(), interfaces.end(), [&](const auto& candidate) {
          return candidate.interface_name == preferred_interface;
        });
    if (preferred != interfaces.end())
      selected = &*preferred;
  }
  if (selected == nullptr && !interfaces.empty())
    selected = &interfaces.front();

  if (selected == nullptr) {
    previous_.reset();
    return {};
  }

  NetworkObservation observation;
  observation.selected = *selected;
  if (previous_.has_value())
    observation.rates = calculate_network_rates(*previous_, *selected);
  previous_ = *selected;
  return observation;
}

}  // namespace plainroot::system_monitor
