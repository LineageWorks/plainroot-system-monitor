#include "process_sampler.hpp"

#include <charconv>
#include <chrono>
#include <cmath>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <sstream>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace plainroot::system_monitor {
namespace {

uint64_t monotonic_now_ns() noexcept {
  const auto now = std::chrono::steady_clock::now().time_since_epoch();
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

template <typename Integer>
bool parse_integer(std::string_view text, Integer* value) noexcept {
  if (value == nullptr || text.empty()) return false;
  const auto [end, error] =
      std::from_chars(text.data(), text.data() + text.size(), *value);
  return error == std::errc{} && end == text.data() + text.size();
}

struct ParsedProcess {
  std::string name;
  char state = '?';
  uint64_t start_time_ticks = 0;
  uint64_t cpu_ticks = 0;
  uint64_t resident_bytes = 0;
};

struct DirectoryCloser {
  void operator()(DIR* directory) const noexcept {
    if (directory != nullptr) closedir(directory);
  }
};

bool read_process_stat(uint32_t pid, long page_size, ParsedProcess* process) {
  if (process == nullptr) return false;
  const std::string path = "/proc/" + std::to_string(pid) + "/stat";
  std::ifstream input(path, std::ios::binary);
  if (!input) return false;
  const std::string contents{std::istreambuf_iterator<char>(input),
                             std::istreambuf_iterator<char>()};
  const auto open = contents.find('(');
  const auto close = contents.rfind(')');
  if (open == std::string::npos || close == std::string::npos ||
      close <= open || close + 1 >= contents.size())
    return false;

  ParsedProcess parsed{};
  parsed.name.assign(contents.data() + open + 1, close - open - 1);
  std::istringstream fields(contents.substr(close + 1));
  if (!(fields >> parsed.state)) return false;

  uint64_t user_ticks = 0;
  uint64_t system_ticks = 0;
  int64_t resident_pages = 0;
  for (size_t index = 0; index <= 20; ++index) {
    std::string field;
    if (!(fields >> field)) return false;
    if (index == 10 && !parse_integer(field, &user_ticks)) return false;
    if (index == 11 && !parse_integer(field, &system_ticks)) return false;
    if (index == 18 && !parse_integer(field, &parsed.start_time_ticks))
      return false;
    if (index == 20 && !parse_integer(field, &resident_pages)) return false;
  }
  if (user_ticks > std::numeric_limits<uint64_t>::max() - system_ticks)
    return false;
  parsed.cpu_ticks = user_ticks + system_ticks;
  if (resident_pages > 0 && page_size > 0 &&
      static_cast<uint64_t>(resident_pages) <=
          std::numeric_limits<uint64_t>::max() /
              static_cast<uint64_t>(page_size)) {
    parsed.resident_bytes = static_cast<uint64_t>(resident_pages) *
                            static_cast<uint64_t>(page_size);
  }
  *process = std::move(parsed);
  return true;
}

}  // namespace

bool ProcessSampler::sample(std::vector<ProcessUsage>* processes,
                            std::string* error) {
  if (error != nullptr) error->clear();
  if (processes == nullptr) {
    if (error != nullptr) *error = "process output vector is null";
    return false;
  }
  processes->clear();

  try {
    if (clock_ticks_per_second_ == 0)
      clock_ticks_per_second_ = sysconf(_SC_CLK_TCK);
    if (page_size_ == 0) page_size_ = sysconf(_SC_PAGESIZE);

    std::unique_ptr<DIR, DirectoryCloser> directory(opendir("/proc"));
    if (directory == nullptr) {
      if (error != nullptr)
        *error = std::string("unable to open /proc: ") + std::strerror(errno);
      return false;
    }

    const uint64_t now_ns = monotonic_now_ns();
    const double elapsed_seconds =
        previous_timestamp_ns_ != 0 && now_ns > previous_timestamp_ns_
            ? static_cast<double>(now_ns - previous_timestamp_ns_) /
                  1'000'000'000.0
            : 0.0;
    std::unordered_map<uint32_t, PreviousProcess> current;
    std::vector<ProcessUsage> sampled;
    errno = 0;
    int read_error = 0;
    while (true) {
      errno = 0;
      dirent* entry = readdir(directory.get());
      if (entry == nullptr) {
        read_error = errno;
        break;
      }
      const std::string_view name(entry->d_name);
      uint32_t pid = 0;
      if (!parse_integer(name, &pid) || pid == 0) continue;

      ParsedProcess parsed{};
      if (!read_process_stat(pid, page_size_, &parsed) || parsed.name.empty())
        continue;

      ProcessUsage process{};
      process.pid = pid;
      process.name = std::move(parsed.name);
      process.state = parsed.state;
      process.resident_bytes = parsed.resident_bytes;
      const auto previous = previous_.find(pid);
      if (previous != previous_.end() &&
          previous->second.start_time_ticks == parsed.start_time_ticks &&
          parsed.cpu_ticks >= previous->second.cpu_ticks &&
          elapsed_seconds > 0.0 && clock_ticks_per_second_ > 0) {
        const auto tick_delta = parsed.cpu_ticks - previous->second.cpu_ticks;
        const double percent =
            100.0 * static_cast<double>(tick_delta) /
            static_cast<double>(clock_ticks_per_second_) / elapsed_seconds;
        if (std::isfinite(percent) && percent >= 0.0) {
          process.cpu_percent = percent;
          process.cpu_valid = true;
        }
      }
      current.emplace(pid,
                      PreviousProcess{parsed.start_time_ticks, parsed.cpu_ticks});
      sampled.push_back(std::move(process));
    }
    if (read_error != 0) {
      if (error != nullptr)
        *error = std::string("unable to enumerate /proc: ") +
                 std::strerror(read_error);
      return false;
    }

    previous_ = std::move(current);
    previous_timestamp_ns_ = now_ns;
    *processes = std::move(sampled);
    return true;
  } catch (const std::bad_alloc&) {
    if (error != nullptr) *error = "out of memory while sampling processes";
  } catch (...) {
    if (error != nullptr) *error = "unexpected process sampling error";
  }
  return false;
}

void ProcessSampler::reset() noexcept {
  previous_.clear();
  previous_timestamp_ns_ = 0;
}

}  // namespace plainroot::system_monitor
