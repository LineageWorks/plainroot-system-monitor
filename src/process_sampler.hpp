#ifndef PLAINROOT_SYSTEM_MONITOR_PROCESS_SAMPLER_HPP
#define PLAINROOT_SYSTEM_MONITOR_PROCESS_SAMPLER_HPP

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace plainroot::system_monitor {

struct ProcessUsage {
  uint32_t pid = 0;
  std::string name;
  char state = '?';
  double cpu_percent = 0.0;
  uint64_t resident_bytes = 0;
  bool cpu_valid = false;
};

/* Samples Linux process statistics from procfs. CPU percentages are relative
 * to one logical CPU and can exceed 100% for multi-threaded processes. */
class ProcessSampler final {
 public:
  bool sample(std::vector<ProcessUsage>* processes,
              std::string* error = nullptr);
  void reset() noexcept;

 private:
  struct PreviousProcess {
    uint64_t start_time_ticks = 0;
    uint64_t cpu_ticks = 0;
  };

  std::unordered_map<uint32_t, PreviousProcess> previous_;
  uint64_t previous_timestamp_ns_ = 0;
  long clock_ticks_per_second_ = 0;
  long page_size_ = 0;
};

}  // namespace plainroot::system_monitor

#endif
