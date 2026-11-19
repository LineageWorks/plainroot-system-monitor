#ifndef PLAINROOT_SYSTEM_MONITOR_MODEL_HPP
#define PLAINROOT_SYSTEM_MONITOR_MODEL_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace plainroot::system_monitor {

inline constexpr std::size_t kHistoryCapacity = 300;
inline constexpr uint64_t kHistoryWindowNs = 300'000'000'000ULL;
inline constexpr double kNetworkRateAxisMinimum = 1000.0;
inline constexpr double kNetworkGraphWindowSeconds = 90.0;

struct TimedValue {
  uint64_t timestamp_ns = 0;
  uint64_t datum_id = 0;
  double value = 0.0;
};

struct GraphSample {
  double x = 0.0;
  double y = 0.0;
  uint64_t datum_id = 0;
  uint32_t valid = 1;
};

class History final {
 public:
  bool append(uint64_t timestamp_ns, double value) noexcept;
  void clear() noexcept {
    begin_ = 0;
    size_ = 0;
  }
  std::size_t size() const noexcept { return size_; }
  std::vector<GraphSample> graph_samples() const;

 private:
  std::array<TimedValue, kHistoryCapacity> values_{};
  std::size_t begin_ = 0;
  std::size_t size_ = 0;
  uint64_t next_datum_id_ = 1;
};

struct CpuCoreCounter {
  uint32_t core_index = 0;
  uint64_t total_ticks = 0;
  uint64_t idle_ticks = 0;
};

struct CpuCoreUsage {
  uint32_t core_index = 0;
  double usage_percent = 0.0;
  bool valid = false;
};

class CpuCoreRateTracker final {
 public:
  std::vector<CpuCoreUsage> observe(
      std::span<const CpuCoreCounter> counters);
  void reset() noexcept { previous_.clear(); }

 private:
  std::vector<CpuCoreCounter> previous_;
};

double network_rate_axis_max(std::span<const GraphSample> receive,
                             std::span<const GraphSample> transmit) noexcept;

struct NetworkCounter {
  uint32_t interface_index = 0;
  std::string interface_name;
  uint64_t receive_bytes = 0;
  uint64_t transmit_bytes = 0;
  uint64_t timestamp_ns = 0;
};

struct NetworkRates {
  double receive_bytes_per_second = 0.0;
  double transmit_bytes_per_second = 0.0;
};

std::optional<NetworkRates> calculate_network_rates(
    const NetworkCounter& previous,
    const NetworkCounter& current) noexcept;

std::string interface_name_for_display(std::string_view name);

struct NetworkObservation {
  std::optional<NetworkCounter> selected;
  std::optional<NetworkRates> rates;
};

class NetworkRateTracker final {
 public:
  NetworkObservation observe(std::span<const NetworkCounter> interfaces,
                             std::string_view preferred_interface);
  void reset() noexcept { previous_.reset(); }

 private:
  std::optional<NetworkCounter> previous_;
};

}  // namespace plainroot::system_monitor

#endif
