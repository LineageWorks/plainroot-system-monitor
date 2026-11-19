#include "monitor_model.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace plainroot::system_monitor {

namespace {

uint64_t cumulative_traffic(const NetworkCounter &counter) noexcept {
  if (counter.receive_bytes >
      std::numeric_limits<uint64_t>::max() - counter.transmit_bytes)
    return std::numeric_limits<uint64_t>::max();
  return counter.receive_bytes + counter.transmit_bytes;
}

const NetworkCounter *select_automatic_interface(
    std::span<const NetworkCounter> interfaces,
    const std::optional<NetworkCounter> &previous) noexcept {
  if (interfaces.empty()) return nullptr;

  const auto best = std::max_element(
      interfaces.begin(), interfaces.end(), [](const auto &left,
                                               const auto &right) {
        return cumulative_traffic(left) < cumulative_traffic(right);
      });
  if (previous.has_value()) {
    const auto current = std::find_if(
        interfaces.begin(), interfaces.end(), [&](const auto &candidate) {
          return candidate.interface_index == previous->interface_index &&
                 candidate.interface_name == previous->interface_name;
        });
    if (current != interfaces.end() &&
        (cumulative_traffic(*current) != 0 ||
         cumulative_traffic(*best) == 0))
      return &*current;
  }
  return &*best;
}

}  // namespace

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

std::vector<CpuCoreUsage> CpuCoreRateTracker::observe(
    std::span<const CpuCoreCounter> counters) {
  std::vector<CpuCoreUsage> usages;
  usages.reserve(counters.size());
  for (const auto& current : counters) {
    CpuCoreUsage usage{};
    usage.core_index = current.core_index;
    const auto previous = std::lower_bound(
        previous_.begin(), previous_.end(), current.core_index,
        [](const auto& counter, uint32_t core_index) {
          return counter.core_index < core_index;
        });
    if (previous != previous_.end() &&
        previous->core_index == current.core_index &&
        current.total_ticks > previous->total_ticks &&
        current.idle_ticks >= previous->idle_ticks) {
      const auto total_delta = current.total_ticks - previous->total_ticks;
      const auto idle_delta = current.idle_ticks - previous->idle_ticks;
      if (idle_delta <= total_delta) {
        usage.usage_percent =
            100.0 * static_cast<double>(total_delta - idle_delta) /
            static_cast<double>(total_delta);
        usage.valid = std::isfinite(usage.usage_percent);
        if (!usage.valid) usage.usage_percent = 0.0;
        else usage.usage_percent = std::clamp(usage.usage_percent, 0.0, 100.0);
      }
    }
    usages.push_back(usage);
  }
  previous_.assign(counters.begin(), counters.end());
  return usages;
}

double network_rate_axis_max(std::span<const GraphSample> receive,
                             std::span<const GraphSample> transmit) noexcept {
  double observed_max = 0.0;
  const auto include = [&observed_max](std::span<const GraphSample> samples) {
    for (const auto &sample : samples) {
      if (sample.valid != 0 && std::isfinite(sample.x) &&
          sample.x >= -kNetworkGraphWindowSeconds &&
          sample.x <= 0.0 && std::isfinite(sample.y) &&
          sample.y > observed_max)
        observed_max = sample.y;
    }
  };
  include(receive);
  include(transmit);

  constexpr double headroom = 1.05;
  const double maximum = std::numeric_limits<double>::max();
  const double padded_max =
      observed_max > maximum / headroom ? maximum : observed_max * headroom;
  return std::max(padded_max, kNetworkRateAxisMinimum);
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

std::string interface_name_for_display(std::string_view name) {
  std::string result;
  result.reserve(name.size());

  const auto escape_byte = [&result](unsigned char byte) {
    constexpr char digits[] = "0123456789abcdef";
    result += "\\x";
    result += digits[byte >> 4];
    result += digits[byte & 0x0f];
  };

  for (std::size_t index = 0; index < name.size();) {
    const auto first = static_cast<unsigned char>(name[index]);
    if (first == '\\') {
      result += "\\\\";
      ++index;
      continue;
    }
    if (first < 0x20 || first == 0x7f) {
      escape_byte(first);
      ++index;
      continue;
    }
    if (first < 0x80) {
      result += static_cast<char>(first);
      ++index;
      continue;
    }

    std::size_t length = 0;
    if (first >= 0xc2 && first <= 0xdf)
      length = 2;
    else if (first >= 0xe0 && first <= 0xef)
      length = 3;
    else if (first >= 0xf0 && first <= 0xf4)
      length = 4;

    bool valid = length != 0 && length <= name.size() - index;
    for (std::size_t offset = 1; valid && offset < length; ++offset) {
      const auto continuation =
          static_cast<unsigned char>(name[index + offset]);
      valid = continuation >= 0x80 && continuation <= 0xbf;
    }
    if (valid && length == 3) {
      const auto second = static_cast<unsigned char>(name[index + 1]);
      valid = !((first == 0xe0 && second < 0xa0) ||
                (first == 0xed && second >= 0xa0));
    }
    if (valid && length == 4) {
      const auto second = static_cast<unsigned char>(name[index + 1]);
      valid = !((first == 0xf0 && second < 0x90) ||
                (first == 0xf4 && second > 0x8f));
    }

    if (valid) {
      result.append(name.substr(index, length));
      index += length;
    } else {
      escape_byte(first);
      ++index;
    }
  }

  return result;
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
  if (selected == nullptr)
    selected = select_automatic_interface(interfaces, previous_);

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
