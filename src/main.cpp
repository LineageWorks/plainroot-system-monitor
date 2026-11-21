#include "monitor_model.hpp"
#include "application_manifest.hpp"
#include "process_sampler.hpp"
#include "worker_wake.hpp"

#include <plainroot/graph_lua/graph_lua.h>
#include <plainroot/i18n/i18n.h>
#include <plainroot/render/text.h>
#include <plainroot/state/state.h>
#include <plainroot/storage/storage.h>
#include <plainroot/system_info/system_info.hpp>
#include <plainroot/toolkit/toolkit.h>
#include <plainroot/toolkit_graph/graph_view.h>
#include <plainroot/toolkit_lua/toolkit_lua.h>
#include <plainroot/ui/theme.h>
#include <plainroot/ui/widgets.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <stop_token>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifndef PLAINROOT_SYSTEM_MONITOR_SOURCE_DATA_DIR
#define PLAINROOT_SYSTEM_MONITOR_SOURCE_DATA_DIR "data"
#endif
#ifndef PLAINROOT_SYSTEM_MONITOR_INSTALL_DATA_DIR
#define PLAINROOT_SYSTEM_MONITOR_INSTALL_DATA_DIR                              \
  "/usr/share/plainroot/system-monitor"
#endif

namespace {

using plainroot::system_info::NetworkInterface;
using plainroot::system_monitor::History;
using plainroot::system_monitor::CpuCoreUsage;
using plainroot::system_monitor::NetworkCounter;
using plainroot::system_monitor::NetworkRates;
using plainroot::system_monitor::ProcessUsage;

constexpr std::size_t kProcessDisplayLimit = 100;
constexpr std::size_t kProcessTableColumnCount = 5;
constexpr uint32_t kDefaultProcessSortColumn = 2;
constexpr uint32_t kDefaultProcessSortDirection =
    PLAINROOT_UI_TABLE_SORT_DESCENDING;

constexpr char kDomain[] = "plainroot-system-monitor";
constexpr char kPausedKeyName[] = "monitor.sampling_paused";
constexpr char kSelectedInterfaceKeyName[] = "monitor.selected_interface";
constexpr char kCpuSource[] = "monitor.cpu.percent";
constexpr char kCpuCoreSource[] = "monitor.cpu.core.usage";
constexpr char kMemorySource[] = "monitor.memory.percent";
constexpr char kMemoryCompositionSource[] = "monitor.memory.composition";
constexpr char kSwapSource[] = "monitor.swap.percent";
constexpr char kReceiveSource[] = "monitor.network.receive_rate";
constexpr char kTransmitSource[] = "monitor.network.transmit_rate";
constexpr std::array<uint32_t, 4> kMemoryCompositionColorRoles{
    PLAINROOT_UI_COLOR_PRIMARY_V3, PLAINROOT_UI_COLOR_SECONDARY_V3,
    PLAINROOT_UI_COLOR_TERTIARY_V3,
    PLAINROOT_UI_COLOR_PRIMARY_CONTAINER_V3};

std::vector<plainroot::system_monitor::GraphSample> network_graph_window(
    std::vector<plainroot::system_monitor::GraphSample> samples) {
  const auto first_visible = std::lower_bound(
      samples.begin(), samples.end(),
      -plainroot::system_monitor::kNetworkGraphWindowSeconds,
      [](const auto &sample, double minimum_x) { return sample.x < minimum_x; });
  auto retained_begin = first_visible;
  if (retained_begin != samples.begin()) --retained_begin;
  samples.erase(samples.begin(), retained_begin);
  return samples;
}

std::string localized(std::string_view context, std::string_view message) {
  const std::string context_copy(context);
  const std::string message_copy(message);
  const char *translated = plainroot_i18n_pgettext_v1(
      kDomain, context_copy.c_str(), message_copy.c_str());
  return translated == nullptr ? message_copy : translated;
}

const char *translate_lua_message(void *, const char *message, uint32_t size,
                                  const char *context, uint32_t context_size,
                                  uint32_t *translated_size) {
  if (message == nullptr || context == nullptr || translated_size == nullptr)
    return nullptr;
  try {
    thread_local std::string output;
    output = localized(std::string_view(context, context_size),
                       std::string_view(message, size));
    if (output.size() > UINT32_MAX)
      return nullptr;
    *translated_size = static_cast<uint32_t>(output.size());
    return output.c_str();
  } catch (...) {
    return nullptr;
  }
}

std::string format_number(double value, uint32_t min_fraction = 0,
                          uint32_t max_fraction = 1) {
  std::array<char, 128> output{};
  size_t length = 0;
  if (plainroot_i18n_format_number_for_tag_v1(
          nullptr, value, 1, min_fraction, max_fraction, 0, output.data(),
          output.size(), &length) == PLAINROOT_I18N_RESULT_OK)
    return std::string(output.data(), length);
  char fallback[64]{};
  std::snprintf(fallback, sizeof(fallback), "%.*f",
                static_cast<int>(max_fraction), value);
  return fallback;
}

std::string replace_first(std::string text, std::string_view needle,
                          std::string_view replacement) {
  const auto position = text.find(needle);
  if (position != std::string::npos)
    text.replace(position, needle.size(), replacement);
  return text;
}

std::string format_bytes(double bytes) {
  if (!std::isfinite(bytes) || bytes < 0.0)
    bytes = 0.0;
  constexpr double kib = 1024.0;
  constexpr double mib = kib * 1024.0;
  constexpr double gib = mib * 1024.0;
  if (bytes >= gib)
    return format_number(bytes / gib, 1, 1) + " GiB";
  if (bytes >= mib)
    return format_number(bytes / mib, 1, 1) + " MiB";
  if (bytes >= kib)
    return format_number(bytes / kib, 1, 1) + " KiB";
  return format_number(bytes, 0, 0) + " B";
}

std::string format_rate(double bytes_per_second) {
  if (!std::isfinite(bytes_per_second) || bytes_per_second < 0.0)
    bytes_per_second = 0.0;
  constexpr double kib = 1024.0;
  constexpr double mib = kib * 1024.0;
  if (bytes_per_second >= mib)
    return format_number(bytes_per_second / mib, 1, 1) + " MiB/s";
  if (bytes_per_second >= kib)
    return format_number(bytes_per_second / kib, 1, 1) + " KiB/s";
  return format_number(bytes_per_second, 0, 0) + " B/s";
}

bool add_child(plainroot_ui_widget *parent, plainroot_ui_widget *child) {
  return parent != nullptr && child != nullptr &&
         plainroot_ui_widget_add_child_v1(parent, child) ==
             PLAINROOT_UI_RESULT_OK;
}

plainroot_state_result_v1
create_state_store(plainroot_state_store **store,
                   plainroot_state_key_v1 *paused_key,
                   plainroot_state_key_v1 *interface_key) {
  const plainroot_state_key_definition_v1 definitions[]{
      {sizeof(plainroot_state_key_definition_v1), kPausedKeyName,
       sizeof(kPausedKeyName) - 1, PLAINROOT_STATE_VALUE_BOOL},
      {sizeof(plainroot_state_key_definition_v1), kSelectedInterfaceKeyName,
       sizeof(kSelectedInterfaceKeyName) - 1, PLAINROOT_STATE_VALUE_TEXT},
  };
  auto result = plainroot_state_store_create_v1(
      definitions, std::size(definitions), nullptr, store);
  if (result != PLAINROOT_STATE_OK)
    return result;
  result = plainroot_state_store_get_key_v1(
      *store, kPausedKeyName, sizeof(kPausedKeyName) - 1, paused_key);
  if (result == PLAINROOT_STATE_OK)
    result = plainroot_state_store_get_key_v1(
        *store, kSelectedInterfaceKeyName,
        sizeof(kSelectedInterfaceKeyName) - 1, interface_key);
  if (result != PLAINROOT_STATE_OK)
    return result;

  plainroot_state_snapshot *snapshot = nullptr;
  result = plainroot_state_store_acquire_snapshot_v1(*store, &snapshot);
  if (result != PLAINROOT_STATE_OK)
    return result;
  plainroot_state_transaction *transaction = nullptr;
  result = plainroot_state_transaction_begin_v1(snapshot, &transaction);
  plainroot_state_snapshot_release_v1(snapshot);
  if (result != PLAINROOT_STATE_OK)
    return result;
  plainroot_state_value_v1 paused{};
  paused.struct_size = sizeof(paused);
  paused.type = PLAINROOT_STATE_VALUE_BOOL;
  paused.as.boolean = 0;
  plainroot_state_value_v1 selected{};
  selected.struct_size = sizeof(selected);
  selected.type = PLAINROOT_STATE_VALUE_TEXT;
  selected.as.text.data = "";
  selected.as.text.size = 0;
  result =
      plainroot_state_transaction_set_v1(transaction, *paused_key, &paused);
  if (result == PLAINROOT_STATE_OK)
    result = plainroot_state_transaction_set_v1(transaction, *interface_key,
                                                &selected);
  if (result == PLAINROOT_STATE_OK) {
    uint64_t revision = 0;
    result = plainroot_state_transaction_commit_v1(transaction, &revision);
  } else {
    (void)plainroot_state_transaction_abort_v1(transaction);
  }
  plainroot_state_transaction_release_v1(transaction);
  return result;
}

bool read_state_values(plainroot_state_store *store,
                       plainroot_state_key_v1 paused_key,
                       plainroot_state_key_v1 interface_key, bool *paused,
                       std::string *selected_interface) {
  if (store == nullptr || paused == nullptr || selected_interface == nullptr)
    return false;
  plainroot_state_snapshot *snapshot = nullptr;
  if (plainroot_state_store_acquire_snapshot_v1(store, &snapshot) !=
      PLAINROOT_STATE_OK)
    return false;
  plainroot_state_value_v1 value{};
  value.struct_size = sizeof(value);
  bool valid = plainroot_state_snapshot_get_v1(snapshot, paused_key, &value) ==
                   PLAINROOT_STATE_OK &&
               value.type == PLAINROOT_STATE_VALUE_BOOL;
  if (valid)
    *paused = value.as.boolean != 0;
  value = {};
  value.struct_size = sizeof(value);
  const auto selected_result =
      plainroot_state_snapshot_get_v1(snapshot, interface_key, &value);
  if (selected_result == PLAINROOT_STATE_OK &&
      value.type == PLAINROOT_STATE_VALUE_TEXT) {
    selected_interface->assign(value.as.text.data, value.as.text.size);
  } else {
    valid = false;
  }
  plainroot_state_snapshot_release_v1(snapshot);
  return valid;
}

bool set_state_text(plainroot_state_store *store, plainroot_state_key_v1 key,
                    std::string_view text) {
  for (unsigned attempt = 0; attempt < 4; ++attempt) {
    plainroot_state_snapshot *snapshot = nullptr;
    if (plainroot_state_store_acquire_snapshot_v1(store, &snapshot) !=
        PLAINROOT_STATE_OK)
      return false;
    plainroot_state_transaction *transaction = nullptr;
    auto result = plainroot_state_transaction_begin_v1(snapshot, &transaction);
    plainroot_state_snapshot_release_v1(snapshot);
    if (result != PLAINROOT_STATE_OK)
      return false;
    plainroot_state_value_v1 value{};
    value.struct_size = sizeof(value);
    value.type = PLAINROOT_STATE_VALUE_TEXT;
    value.as.text.data = text.data();
    value.as.text.size = text.size();
    result = plainroot_state_transaction_set_v1(transaction, key, &value);
    if (result == PLAINROOT_STATE_OK) {
      uint64_t revision = 0;
      result = plainroot_state_transaction_commit_v1(transaction, &revision);
    } else {
      (void)plainroot_state_transaction_abort_v1(transaction);
    }
    plainroot_state_transaction_release_v1(transaction);
    if (result == PLAINROOT_STATE_OK || result == PLAINROOT_STATE_UNCHANGED)
      return true;
    if (result != PLAINROOT_STATE_CONFLICT)
      return false;
  }
  return false;
}

std::filesystem::path data_directory() {
  std::error_code error;
  const std::filesystem::path source(PLAINROOT_SYSTEM_MONITOR_SOURCE_DATA_DIR);
  if (std::filesystem::is_directory(source, error) && !error)
    return source;
  error.clear();
  const std::filesystem::path installed(
      PLAINROOT_SYSTEM_MONITOR_INSTALL_DATA_DIR);
  if (std::filesystem::is_directory(installed, error) && !error)
    return installed;
  return source;
}

enum class MetricKind {
  cpu,
  cpu_core,
  memory,
  memory_composition,
  swap_memory,
  network_download,
  network_upload
};

bool is_network_metric(MetricKind kind) noexcept {
  return kind == MetricKind::network_download ||
         kind == MetricKind::network_upload;
}

struct MonitorApp;

struct GraphPanel {
  MonitorApp *owner = nullptr;
  plainroot_graph_lua_document *document = nullptr;
  plainroot_toolkit_graph_view *view = nullptr;
  plainroot_ui_widget *card = nullptr;
  std::filesystem::path spec_path;
  MetricKind kind = MetricKind::cpu;
  uint32_t core_index = 0;
  std::string title;
  std::string accessible_name;
  std::string accessible_description;
  const char *source = nullptr;
};

struct UpdateTask {
  plainroot_system_info_snapshot_v3 system{};
  uint64_t cpu_cores_timestamp_ns = 0;
  bool cpu_cores_available = false;
  std::vector<CpuCoreUsage> cpu_cores;
  uint64_t network_timestamp_ns = 0;
  std::vector<NetworkInterface> interfaces;
  std::string interface_name;
  std::optional<NetworkRates> rates;
  bool processes_available = false;
  std::size_t process_count = 0;
  std::vector<ProcessUsage> processes;
};

struct StorageViewRow {
  std::string device;
  std::string drive;
  std::string filesystem;
  std::string size;
  std::string mount_point;
  std::string access;
};

struct StorageViewSnapshot {
  bool available = true;
  bool partial = false;
  uint32_t warning_count = 0;
  std::size_t drive_count = 0;
  std::size_t device_count = 0;
  std::size_t mount_count = 0;
  std::vector<StorageViewRow> rows;
};

struct CpuCoreGraph {
  History history;
  GraphPanel panel;
  bool online = false;
  bool ready = false;
};

struct MonitorApp {
  plainroot_ui_context *context = nullptr;
  plainroot_toolkit_application *application = nullptr;
  plainroot_toolkit_window *window = nullptr;
  plainroot_toolkit_navigation_host *navigation_host = nullptr;
  plainroot::system_monitor::ApplicationManifest manifest;
  std::array<plainroot_toolkit_lua_view *, 6> lua_views{};
  plainroot_storage_catalog *storage_catalog = nullptr;
  plainroot_state_store *state_store = nullptr;
  plainroot_state_key_v1 paused_key{};
  plainroot_state_key_v1 interface_key{};
  plainroot_render_text_context *graph_text = nullptr;
  plainroot_ui_widget *interface_dropdown = nullptr;
  plainroot_ui_widget *process_table = nullptr;
  plainroot_ui_widget *storage_table = nullptr;
  std::vector<ProcessUsage> process_rows;
  std::size_t process_count = 0;
  uint64_t process_memory_total_bytes = 0;
  uint32_t process_sort_column = kDefaultProcessSortColumn;
  uint32_t process_sort_direction = kDefaultProcessSortDirection;
  bool process_data_available = false;
  std::filesystem::path data_dir;
  std::string language = "en";
  uint32_t text_direction = PLAINROOT_UI_TEXT_LTR;
  std::array<GraphPanel, 8> panels{};
  plainroot_ui_widget *cpu_core_grid = nullptr;
  plainroot_ui_widget *memory_legend_card = nullptr;
  std::array<plainroot_ui_widget *, 4> memory_legend_values{};
  std::map<uint32_t, std::unique_ptr<CpuCoreGraph>> cpu_core_graphs;
  std::vector<NetworkInterface> interfaces;
  std::vector<plainroot_ui_widget *> interface_options;
  History cpu_history;
  History memory_history;
  History swap_history;
  History receive_history;
  History transmit_history;
  bool swap_graph_active = false;
  bool memory_composition_active = false;
  std::array<uint64_t, 4> memory_composition_bytes{};
  plainroot::system_monitor::WorkerWake worker_wake;
  std::jthread worker;

  ~MonitorApp() {
    stop_worker();
    if (storage_catalog != nullptr) {
      (void)plainroot_storage_catalog_release_v1(storage_catalog);
      storage_catalog = nullptr;
    }
    if (context != nullptr)
      (void)plainroot_ui_context_dismiss_modal_v1(context);
    for (auto &panel : panels) {
      if (panel.view != nullptr) {
        plainroot_toolkit_graph_view_destroy_v1(panel.view);
        panel.view = nullptr;
      }
    }
    for (auto &[core_index, graph] : cpu_core_graphs) {
      (void)core_index;
      if (graph->panel.view != nullptr) {
        plainroot_toolkit_graph_view_destroy_v1(graph->panel.view);
        graph->panel.view = nullptr;
      }
    }
    for (auto &view : lua_views) {
      if (view == nullptr)
        continue;
      std::array<char, 256> error{};
      (void)plainroot_toolkit_lua_view_destroy_v1(view, error.data(),
                                                  error.size());
      view = nullptr;
    }
    if (graph_text != nullptr) {
      plainroot_render_text_context_destroy(graph_text);
      graph_text = nullptr;
    }
    for (auto &panel : panels) {
      if (panel.document != nullptr) {
        (void)plainroot_graph_lua_document_destroy_v1(panel.document);
        panel.document = nullptr;
      }
    }
    for (auto &[core_index, graph] : cpu_core_graphs) {
      (void)core_index;
      if (graph->panel.document != nullptr) {
        (void)plainroot_graph_lua_document_destroy_v1(graph->panel.document);
        graph->panel.document = nullptr;
      }
    }
    if (navigation_host != nullptr) {
      plainroot_toolkit_navigation_host_destroy(navigation_host);
      navigation_host = nullptr;
    }
    if (window != nullptr) {
      (void)plainroot_toolkit_window_destroy(window);
      window = nullptr;
    }
    if (application != nullptr) {
      plainroot_toolkit_application_destroy(application);
      application = nullptr;
    }
    if (state_store != nullptr) {
      (void)plainroot_state_store_close_v1(state_store);
      plainroot_state_store_release_v1(state_store);
      state_store = nullptr;
    }
    if (context != nullptr) {
      plainroot_ui_context_destroy(context);
      context = nullptr;
    }
  }

  bool start_worker();
  void stop_worker() {
    if (!worker.joinable())
      return;
    worker.request_stop();
    worker_wake.signal();
    worker.join();
  }
  void sample_loop(std::stop_token token);
  void apply_update(UpdateTask &update);
  void update_summaries(const UpdateTask &update);
  void update_process_table(const UpdateTask &update);
  void apply_storage_update(const StorageViewSnapshot &update);
  void refresh_process_table();
  bool update_graphs();
  void rebuild_interface_options();
  void set_string(const char *binding, std::string_view value);
};

void process_table_sort_changed(void *user_data,
                                plainroot_ui_widget *table,
                                uint32_t column, uint32_t direction);

std::string memory_composition_category(uint64_t datum_id) {
  constexpr std::array<const char *, 4> categories{"Used", "Free", "Shared",
                                                  "Cached"};
  if (datum_id == 0 || datum_id > categories.size()) return {};
  return localized("System monitor memory composition category",
                   categories[static_cast<size_t>(datum_id - 1)]);
}

std::string selection_summary(const GraphPanel &panel, double x, double y,
                              uint64_t datum_id) {
  if (panel.kind == MetricKind::memory_composition) {
    std::string summary = localized("Graph slice summary", "%1: %2");
    summary = replace_first(std::move(summary), "%1",
                            memory_composition_category(datum_id));
    return replace_first(std::move(summary), "%2", format_bytes(y));
  }
  const std::string value = format_number(y, 1, 1);
  std::string metric;
  switch (panel.kind) {
  case MetricKind::cpu:
    metric = value + "%";
    break;
  case MetricKind::cpu_core: {
    metric = replace_first(
        localized("System monitor CPU core reading", "Core %1: %2"),
        "%1", format_number(panel.core_index, 0, 0));
    metric = replace_first(std::move(metric), "%2", value + "%");
    break;
  }
  case MetricKind::memory:
  case MetricKind::swap_memory:
    metric = value + "%";
    break;
  case MetricKind::memory_composition:
    break;
  case MetricKind::network_download:
  case MetricKind::network_upload:
    metric = format_rate(y);
    break;
  }
  if (std::abs(x) < 0.5)
    return replace_first(localized("Graph selection summary", "%1 now"), "%1",
                         metric);
  const auto elapsed = std::max(1, static_cast<int>(std::round(std::abs(x))));
  std::string summary =
      localized("Graph selection summary", "%1, %2 seconds ago");
  summary = replace_first(std::move(summary), "%1", metric);
  return replace_first(std::move(summary), "%2", format_number(elapsed, 0, 0));
}

void graph_selection_changed(void *user_data, const char *, size_t,
                             uint64_t datum_id, double x, double y) {
  auto *panel = static_cast<GraphPanel *>(user_data);
  if (panel == nullptr || panel->owner == nullptr)
    return;
  panel->owner->set_string("graph_selection",
                           selection_summary(*panel, x, y, datum_id));
}

int graph_format_tick(void *user_data, uint32_t axis, double value,
                      char *output, size_t capacity, size_t *length) {
  if (user_data == nullptr || output == nullptr || capacity == 0 ||
      length == nullptr)
    return 0;
  auto *panel = static_cast<GraphPanel *>(user_data);
  std::string label;
  if (axis == PLAINROOT_TOOLKIT_GRAPH_VIEW_AXIS_X) {
    if (std::abs(value) < 0.5) {
      label = localized("Graph time axis", "Now");
    } else {
      const auto seconds =
          std::max(1, static_cast<int>(std::round(std::abs(value))));
      if (seconds >= 60 && seconds % 60 == 0)
        label = "-" + format_number(seconds / 60.0, 0, 0) + "m";
      else
        label = "-" + format_number(seconds, 0, 0) + "s";
    }
  } else if (is_network_metric(panel->kind)) {
    label = format_rate(value);
  } else {
    label = format_number(value, 0, 0) + "%";
  }
  if (label.size() >= capacity)
    return 0;
  std::copy(label.begin(), label.end(), output);
  output[label.size()] = '\0';
  *length = label.size();
  return 1;
}

int graph_selection_summary(void *user_data, const char *, size_t,
                            uint64_t datum_id, double x, double y,
                            char *output, size_t capacity, size_t *length) {
  if (user_data == nullptr || output == nullptr || length == nullptr)
    return 0;
  const std::string summary =
      selection_summary(*static_cast<GraphPanel *>(user_data), x, y, datum_id);
  if (summary.size() >= capacity)
    return 0;
  std::copy(summary.begin(), summary.end(), output);
  output[summary.size()] = '\0';
  *length = summary.size();
  return 1;
}

bool load_graph_panel(MonitorApp &app, GraphPanel &panel,
                      plainroot_ui_widget *parent) {
  std::array<char, 512> error{};
  if (plainroot_graph_lua_document_create_v1(
          panel.spec_path.c_str(), nullptr, &panel.document, error.data(),
          error.size()) != PLAINROOT_GRAPH_LUA_RESULT_OK) {
    std::fprintf(stderr, "plainroot-system-monitor: %s: %s\n",
                 localized("System monitor error",
                           "Unable to load a graph specification.")
                     .c_str(),
                 error.data());
    return false;
  }
  panel.card =
      plainroot_ui_card_create_v1(app.context, PLAINROOT_UI_CARD_FILLED, 1.0F);
  if (panel.card == nullptr)
    return false;
  auto *title =
      plainroot_ui_label_create_v1(app.context, panel.title.data(),
                                   static_cast<uint32_t>(panel.title.size()),
                                   PLAINROOT_UI_COLOR_ON_SURFACE_V3, 0.0F);
  if (title != nullptr)
    (void)plainroot_ui_label_set_typography_v1(title,
                                               PLAINROOT_UI_LABEL_TITLE_MEDIUM);
  plainroot_toolkit_graph_view_options_v1 options{};
  options.struct_size = sizeof(options);
  options.document = panel.document;
  options.text_context = app.graph_text;
  options.accessible_name_utf8 = panel.accessible_name.data();
  options.accessible_name_length = panel.accessible_name.size();
  options.accessible_description_utf8 = panel.accessible_description.data();
  options.accessible_description_length = panel.accessible_description.size();
  options.language_utf8 = app.language.c_str();
  options.text_direction = app.text_direction;
  options.minimum_width = 280.0F;
  options.minimum_height = 236.0F;
  options.format_tick = graph_format_tick;
  options.selection_changed = graph_selection_changed;
  options.selection_summary = graph_selection_summary;
  options.user_data = &panel;
  if (plainroot_toolkit_graph_view_create_v1(app.context, &options, &panel.view,
                                             error.data(), error.size()) !=
      PLAINROOT_TOOLKIT_GRAPH_VIEW_RESULT_OK) {
    std::fprintf(stderr, "plainroot-system-monitor: %s: %s\n",
                 localized("System monitor error",
                           "Unable to create an interactive graph.")
                     .c_str(),
                 error.data());
    return false;
  }
  auto *card_content = plainroot_ui_box_create_v1(
      app.context, PLAINROOT_UI_AXIS_VERTICAL, 12.0F, 1.0F);
  return add_child(parent, panel.card) && add_child(panel.card, card_content) &&
         (title == nullptr || add_child(card_content, title)) &&
         add_child(card_content,
                   plainroot_toolkit_graph_view_get_widget_v1(panel.view));
}

plainroot_ui_widget *make_page(plainroot_ui_context *context) {
  return plainroot_ui_box_create_v1(context, PLAINROOT_UI_AXIS_VERTICAL, 16.0F,
                                    1.0F);
}

void interface_selection_changed(void *user_data, plainroot_ui_widget *widget) {
  auto *app = static_cast<MonitorApp *>(user_data);
  if (app == nullptr || widget == nullptr)
    return;
  int32_t value = 0;
  uint32_t has_value = 0;
  if (plainroot_ui_dropdown_get_value_v1(widget, &value, &has_value) !=
          PLAINROOT_UI_RESULT_OK ||
      has_value == 0)
    return;
  std::string selected;
  if (value > 0 && static_cast<std::size_t>(value) <= app->interfaces.size())
    selected = app->interfaces[static_cast<std::size_t>(value - 1)].name;
  if (!set_state_text(app->state_store, app->interface_key, selected)) {
    app->set_string("sampling_status",
                    localized("System monitor status",
                              "Unable to change the selected interface."));
  } else {
    app->worker_wake.signal();
  }
}

bool create_network_selector(MonitorApp &app, plainroot_ui_widget *parent) {
  const std::string label_text =
      localized("System monitor network interface label", "Network interface");
  const std::string placeholder =
      localized("System monitor network interface placeholder", "Automatic");
  app.interface_dropdown =
      plainroot_ui_dropdown_create_v1(app.context, placeholder.data(),
                                      static_cast<uint32_t>(placeholder.size()),
                                      1.0F, interface_selection_changed, &app);
  if (parent == nullptr || app.interface_dropdown == nullptr ||
      plainroot_ui_widget_set_accessible_name_v1(
          app.interface_dropdown, label_text.data(),
          static_cast<uint32_t>(label_text.size())) != PLAINROOT_UI_RESULT_OK ||
      !add_child(parent, app.interface_dropdown))
    return false;
  const std::string auto_label =
      localized("System monitor network interface option", "Automatic");
  auto *option = plainroot_ui_list_box_option_create_v1(
      app.context, auto_label.data(), static_cast<uint32_t>(auto_label.size()),
      0, 0.0F);
  if (option == nullptr || !add_child(app.interface_dropdown, option))
    return false;
  app.interface_options.push_back(option);
  return plainroot_ui_dropdown_set_value_v1(app.interface_dropdown, 0) ==
         PLAINROOT_UI_RESULT_OK;
}

bool create_process_table(MonitorApp &app, plainroot_ui_widget *parent) {
  constexpr std::array<const char *, kProcessTableColumnCount> column_messages{
      "PID", "Process", "CPU %", "Memory %", "State"};
  std::array<std::string, kProcessTableColumnCount> headers{};
  std::array<plainroot_ui_table_column_v1, kProcessTableColumnCount> columns{};
  constexpr std::array<float, kProcessTableColumnCount> weights{
      0.0F, 3.0F, 1.0F, 1.0F, 0.0F};
  for (size_t index = 0; index < column_messages.size(); ++index) {
    headers[index] = localized("System monitor process table column",
                               column_messages[index]);
    columns[index].struct_size = sizeof(columns[index]);
    columns[index].header_utf8 = headers[index].data();
    columns[index].header_length =
        static_cast<uint32_t>(headers[index].size());
    columns[index].width_weight = weights[index];
  }

  const auto accessible_name =
      localized("System monitor process table", "Running processes");
  app.process_table = plainroot_ui_table_create_v1(
      app.context, columns.data(), static_cast<uint32_t>(columns.size()),
      accessible_name.data(), static_cast<uint32_t>(accessible_name.size()),
      0.0F);
  auto *vertical_viewport = plainroot_ui_vertical_scroll_area_create_v1(
      app.context, 0.0F, 0.0F, 1.0F);
  auto *horizontal_viewport =
      plainroot_ui_horizontal_scroll_area_create_v1(app.context, 0.0F, 1.0F);
  return app.process_table != nullptr && vertical_viewport != nullptr &&
         horizontal_viewport != nullptr &&
         plainroot_ui_table_set_sort_callback_v1(
             app.process_table, process_table_sort_changed, &app) ==
             PLAINROOT_UI_RESULT_OK &&
         plainroot_ui_table_set_sort_state_v1(
             app.process_table, kDefaultProcessSortColumn,
             kDefaultProcessSortDirection) == PLAINROOT_UI_RESULT_OK &&
         add_child(horizontal_viewport, app.process_table) &&
         add_child(vertical_viewport, horizontal_viewport) &&
         add_child(parent, vertical_viewport);
}

std::string storage_bytes_for_display(plainroot_storage_bytes_v1 bytes) {
  if (bytes.data == nullptr || bytes.size == 0) return {};
  return plainroot::system_monitor::interface_name_for_display(
      std::string_view(bytes.data, bytes.size));
}

std::string storage_id(plainroot_storage_bytes_v1 bytes) {
  if (bytes.data == nullptr || bytes.size == 0) return {};
  return std::string(bytes.data, bytes.size);
}

std::string storage_access_label(bool read_only, bool removable,
                                bool mounted = true) {
  std::string result = localized(
      mounted ? "System monitor storage access" : "System monitor storage value",
      mounted ? (read_only ? "Read-only" : "Read-write") : "—");
  if (removable) {
    result = replace_first(
        localized("System monitor storage access", "%1 · removable"), "%1",
        result);
  }
  return result;
}

bool copy_storage_snapshot(const plainroot_storage_snapshot* snapshot,
                           StorageViewSnapshot* output) {
  if (snapshot == nullptr || output == nullptr) return false;
  try {
    StorageViewSnapshot copied;
    plainroot_storage_snapshot_info_v1 info{};
    info.struct_size = sizeof(info);
    if (plainroot_storage_snapshot_get_info_v1(snapshot, &info) !=
        PLAINROOT_STORAGE_OK)
      return false;
    copied.partial =
        (info.flags & PLAINROOT_STORAGE_SNAPSHOT_PARTIAL) != 0;
    copied.warning_count = info.warning_count;
    copied.drive_count =
        plainroot_storage_snapshot_drive_count_v1(snapshot);
    copied.device_count =
        plainroot_storage_snapshot_block_device_count_v1(snapshot);

    struct DriveEntry {
      std::string id;
      std::string name;
      uint32_t flags = 0;
    };
    struct BlockEntry {
      plainroot_storage_block_device_v1 value{};
      std::string id;
      std::string drive_id;
    };
    struct VolumeEntry {
      std::string block_device_id;
      std::string filesystem;
      std::string label;
    };
    struct MountEntry {
      plainroot_storage_mount_v1 value{};
    };

    std::vector<DriveEntry> drives;
    const auto drive_count = copied.drive_count;
    drives.reserve(drive_count);
    for (std::size_t index = 0; index < drive_count; ++index) {
      plainroot_storage_drive_v1 drive{};
      drive.struct_size = sizeof(drive);
      if (plainroot_storage_snapshot_get_drive_v1(snapshot, index, &drive) !=
          PLAINROOT_STORAGE_OK)
        return false;
      std::string name = storage_bytes_for_display(drive.vendor);
      const auto model = storage_bytes_for_display(drive.model);
      if (!model.empty()) {
        if (!name.empty()) name += ' ';
        name += model;
      }
      drives.push_back({storage_id(drive.id), std::move(name), drive.flags});
    }

    std::vector<BlockEntry> blocks;
    blocks.reserve(copied.device_count);
    for (std::size_t index = 0; index < copied.device_count; ++index) {
      BlockEntry block;
      block.value.struct_size = sizeof(block.value);
      if (plainroot_storage_snapshot_get_block_device_v1(
              snapshot, index, &block.value) != PLAINROOT_STORAGE_OK)
        return false;
      block.id = storage_id(block.value.id);
      block.drive_id = storage_id(block.value.drive_id);
      blocks.push_back(std::move(block));
    }

    std::vector<VolumeEntry> volumes;
    const auto volume_count =
        plainroot_storage_snapshot_volume_count_v1(snapshot);
    volumes.reserve(volume_count);
    for (std::size_t index = 0; index < volume_count; ++index) {
      plainroot_storage_volume_v1 volume{};
      volume.struct_size = sizeof(volume);
      if (plainroot_storage_snapshot_get_volume_v1(snapshot, index, &volume) !=
          PLAINROOT_STORAGE_OK)
        return false;
      volumes.push_back({storage_id(volume.block_device_id),
                         storage_bytes_for_display(volume.filesystem_type),
                         storage_bytes_for_display(volume.label)});
    }

    std::vector<MountEntry> mounts;
    const auto total_mounts =
        plainroot_storage_snapshot_mount_count_v1(snapshot);
    mounts.reserve(total_mounts);
    for (std::size_t index = 0; index < total_mounts; ++index) {
      MountEntry mount;
      mount.value.struct_size = sizeof(mount.value);
      if (plainroot_storage_snapshot_get_mount_v1(snapshot, index,
                                                  &mount.value) !=
          PLAINROOT_STORAGE_OK)
        return false;
      if ((mount.value.flags & (PLAINROOT_STORAGE_MOUNT_BLOCK_BACKED |
                                PLAINROOT_STORAGE_MOUNT_NETWORK)) == 0)
        continue;
      mounts.push_back(std::move(mount));
    }
    copied.mount_count = mounts.size();

    const auto drive_for_id = [&drives](std::string_view id)
        -> const DriveEntry* {
      const auto found = std::find_if(
          drives.begin(), drives.end(), [id](const auto& drive) {
            return !id.empty() && drive.id == id;
          });
      return found == drives.end() ? nullptr : &*found;
    };
    const auto volume_for_block = [&volumes](std::string_view id)
        -> const VolumeEntry* {
      const auto found = std::find_if(
          volumes.begin(), volumes.end(), [id](const auto& volume) {
            return !id.empty() && volume.block_device_id == id;
          });
      return found == volumes.end() ? nullptr : &*found;
    };
    const auto filesystem_for = [](std::string type, std::string label) {
      if (type.empty()) type = localized("System monitor storage value", "—");
      if (!label.empty()) type += " · " + label;
      return type;
    };

    copied.rows.reserve(blocks.size() + mounts.size());
    for (const auto& block : blocks) {
      const auto* drive = drive_for_id(block.drive_id);
      std::string drive_name = drive == nullptr ? std::string{} : drive->name;
      const bool removable =
          (block.value.flags & PLAINROOT_STORAGE_BLOCK_REMOVABLE) != 0 ||
          (drive != nullptr &&
           (drive->flags & PLAINROOT_STORAGE_DRIVE_REMOVABLE) != 0);
      if (drive_name.empty())
        drive_name = localized("System monitor storage value", "—");

      const auto* volume = volume_for_block(block.id);
      std::string filesystem = volume == nullptr ? std::string{}
                                                 : volume->filesystem;
      const std::string label = volume == nullptr ? std::string{}
                                                  : volume->label;
      if (filesystem.empty()) {
        filesystem = localized(
            "System monitor storage value",
            (block.value.flags &
             PLAINROOT_STORAGE_BLOCK_FILESYSTEM_METADATA_UNAVAILABLE) != 0
                ? "Unknown"
                : "No filesystem");
      }
      filesystem = filesystem_for(std::move(filesystem), label);

      std::vector<const plainroot_storage_mount_v1*> block_mounts;
      for (const auto& mount : mounts) {
        if ((mount.value.flags & PLAINROOT_STORAGE_MOUNT_BLOCK_BACKED) != 0 &&
            mount.value.device_major == block.value.device_major &&
            mount.value.device_minor == block.value.device_minor)
          block_mounts.push_back(&mount.value);
      }
      const auto device = storage_bytes_for_display(block.value.device_node);
      const auto display_device =
          device.empty()
              ? localized("System monitor storage value", "Unknown device")
              : device;
      const auto size = format_bytes(static_cast<double>(block.value.size_bytes));
      const bool block_read_only =
          (block.value.flags & PLAINROOT_STORAGE_BLOCK_READ_ONLY) != 0;
      if (block_mounts.empty()) {
        copied.rows.push_back(
            {display_device, drive_name, filesystem, size,
             localized("System monitor storage value", "Not mounted"),
             storage_access_label(block_read_only, removable, false)});
      } else {
        for (const auto* mount : block_mounts) {
          auto mount_filesystem = storage_bytes_for_display(
              mount->filesystem_type);
          if (mount_filesystem.empty()) mount_filesystem = filesystem;
          const bool read_only =
              (mount->flags & PLAINROOT_STORAGE_MOUNT_READ_ONLY) != 0 ||
              block_read_only;
          copied.rows.push_back(
              {display_device, drive_name,
               filesystem_for(std::move(mount_filesystem), label), size,
               storage_bytes_for_display(mount->target),
               storage_access_label(read_only, removable)});
        }
      }
    }

    const auto network_label =
        localized("System monitor storage value", "Network");
    const auto network_share_label =
        localized("System monitor storage value", "Network share");
    for (const auto& mount : mounts) {
      if ((mount.value.flags & PLAINROOT_STORAGE_MOUNT_NETWORK) == 0) continue;
      const bool read_only =
          (mount.value.flags & PLAINROOT_STORAGE_MOUNT_READ_ONLY) != 0;
      copied.rows.push_back(
          {network_label, network_share_label,
           storage_bytes_for_display(mount.value.filesystem_type),
           localized("System monitor storage value", "—"),
           storage_bytes_for_display(mount.value.target),
           storage_access_label(read_only, false)});
    }
    *output = std::move(copied);
    return true;
  } catch (...) {
    return false;
  }
}

bool create_storage_table(MonitorApp& app, plainroot_ui_widget* parent) {
  constexpr std::array<const char*, 6> column_messages{
      "Device", "Drive", "Filesystem", "Size", "Mount point", "Access"};
  constexpr std::array<float, 6> weights{1.0F, 1.5F, 1.2F, 0.8F, 2.0F,
                                          1.0F};
  std::array<std::string, column_messages.size()> headers{};
  std::array<plainroot_ui_table_column_v1, column_messages.size()> columns{};
  for (std::size_t index = 0; index < column_messages.size(); ++index) {
    headers[index] = localized("System monitor storage table column",
                               column_messages[index]);
    columns[index].struct_size = sizeof(columns[index]);
    columns[index].header_utf8 = headers[index].data();
    columns[index].header_length =
        static_cast<uint32_t>(headers[index].size());
    columns[index].width_weight = weights[index];
  }
  const auto accessible_name = localized(
      "System monitor storage table", "Storage devices and mount points");
  app.storage_table = plainroot_ui_table_create_v1(
      app.context, columns.data(), static_cast<uint32_t>(columns.size()),
      accessible_name.data(), static_cast<uint32_t>(accessible_name.size()),
      0.0F);
  auto* vertical_viewport = plainroot_ui_vertical_scroll_area_create_v1(
      app.context, 0.0F, 0.0F, 1.0F);
  auto* horizontal_viewport =
      plainroot_ui_horizontal_scroll_area_create_v1(app.context, 0.0F, 1.0F);
  return app.storage_table != nullptr && vertical_viewport != nullptr &&
         horizontal_viewport != nullptr &&
         add_child(horizontal_viewport, app.storage_table) &&
         add_child(vertical_viewport, horizontal_viewport) &&
         add_child(parent, vertical_viewport);
}

void lua_boolean_changed(void *user_data, const char *binding,
                         uint32_t binding_length, uint32_t checked);

bool create_memory_legend(MonitorApp &app, plainroot_ui_widget *parent) {
  constexpr std::array<const char *, 4> categories{"Used", "Free", "Shared",
                                                  "Cached"};
  app.memory_legend_card = plainroot_ui_card_create_v1(
      app.context, PLAINROOT_UI_CARD_FILLED, 1.0F);
  auto *content = plainroot_ui_box_create_v1(
      app.context, PLAINROOT_UI_AXIS_VERTICAL, 12.0F, 1.0F);
  if (app.memory_legend_card == nullptr || content == nullptr ||
      !add_child(parent, app.memory_legend_card) ||
      !add_child(app.memory_legend_card, content))
    return false;

  for (size_t index = 0; index < categories.size(); ++index) {
    const auto label_text = localized("System monitor memory composition category",
                                      categories[index]);
    auto *row = plainroot_ui_box_create_v1(
        app.context, PLAINROOT_UI_AXIS_HORIZONTAL, 12.0F, 0.0F);
    auto *swatch = plainroot_ui_box_create_v1(
        app.context, PLAINROOT_UI_AXIS_VERTICAL, 0.0F, 0.0F);
    auto *label = plainroot_ui_label_create_v1(
        app.context, label_text.data(), static_cast<uint32_t>(label_text.size()),
        PLAINROOT_UI_COLOR_ON_SURFACE_V3, 1.0F);
    constexpr char value_placeholder[] = "—";
    auto *value = plainroot_ui_label_create_v1(
        app.context, value_placeholder, sizeof(value_placeholder) - 1,
        PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3, 0.0F);
    if (row == nullptr || swatch == nullptr || label == nullptr ||
        value == nullptr ||
        plainroot_ui_widget_set_minimum_size_v1(swatch, 16.0F, 16.0F) !=
            PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_widget_set_surface_color_role_v1(
            swatch, kMemoryCompositionColorRoles[index]) !=
            PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_widget_set_corner_radius_v1(swatch, 3.0F) !=
            PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_label_set_typography_v1(
            label, PLAINROOT_UI_LABEL_LABEL_LARGE) != PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_label_set_typography_v1(
            value, PLAINROOT_UI_LABEL_BODY_MEDIUM) != PLAINROOT_UI_RESULT_OK ||
        !add_child(content, row) || !add_child(row, swatch) ||
        !add_child(row, label) || !add_child(row, value))
      return false;
    app.memory_legend_values[index] = value;
  }
  return true;
}

bool create_graph_pages(MonitorApp &app) {
  const auto tr = [](const char *context, const char *text) {
    return localized(context, text);
  };
  auto *overview_page = make_page(app.context);
  auto *cpu_page = make_page(app.context);
  auto *memory_page = make_page(app.context);
  auto *network_page = make_page(app.context);
  auto *processes_page = make_page(app.context);
  auto *storage_page = make_page(app.context);
  if (overview_page == nullptr || cpu_page == nullptr ||
      memory_page == nullptr || network_page == nullptr ||
      processes_page == nullptr || storage_page == nullptr)
    return false;

  plainroot_toolkit_lua_view_options_v1 view_options{};
  view_options.struct_size = sizeof(view_options);
  view_options.translate = translate_lua_message;
  view_options.application = app.application;
  view_options.state_store = app.state_store;
  app.manifest.configure_view_options(&view_options);
  std::array<char, 512> error{};
  std::string manifest_error;
  if (!app.manifest.validate_views(app.context, view_options,
                                   &manifest_error)) {
    std::fprintf(stderr, "plainroot-system-monitor: %s: %s\n",
                 localized("System monitor error",
                           "Unable to validate the monitor interface.")
                     .c_str(),
                 manifest_error.c_str());
    return false;
  }
  const auto create_lua_view = [&](size_t index, plainroot_ui_widget *page,
                                   std::string_view resource_id) {
    const auto *path = app.manifest.view_path(resource_id);
    if (path == nullptr)
      return false;
    if (plainroot_toolkit_lua_view_create_v1(
            app.context, page, path->c_str(), &view_options,
            &app.lua_views[index], error.data(), error.size()) !=
        PLAINROOT_TOOLKIT_LUA_RESULT_OK) {
      std::fprintf(stderr, "plainroot-system-monitor: %s: %s\n",
                   localized("System monitor error",
                             "Unable to load the monitor interface.")
                       .c_str(),
                   error.data());
      return false;
    }
    return true;
  };
  if (!create_lua_view(0, overview_page, "overview") ||
      !create_lua_view(1, cpu_page, "cpu") ||
      !create_lua_view(2, memory_page, "memory") ||
      !create_lua_view(3, network_page, "network") ||
      !create_lua_view(4, processes_page, "processes") ||
      !create_lua_view(5, storage_page, "storage") ||
      plainroot_toolkit_lua_view_set_boolean_changed_v1(
          app.lua_views[0], lua_boolean_changed, &app, error.data(),
          error.size()) != PLAINROOT_TOOLKIT_LUA_RESULT_OK)
    return false;

  const auto slot = [&](size_t view_index, const char *id) {
    return plainroot_toolkit_lua_view_get_slot_v1(
        app.lua_views[view_index], id,
        static_cast<uint32_t>(std::char_traits<char>::length(id)));
  };
  app.cpu_core_grid = plainroot_ui_adaptive_grid_create_v1(
      app.context, 320.0F, 4, 16.0F, 16.0F, 0.0F);
  if (app.cpu_core_grid == nullptr ||
      !add_child(slot(1, "cpu_core_graphs"), app.cpu_core_grid))
    return false;

  const std::string cpu_title = tr("System monitor graph title", "CPU usage");
  const std::string memory_title =
      tr("System monitor graph title", "Memory used");
  const std::string swap_title =
      tr("System monitor graph title", "Swap used");
  const std::string cpu_name =
      tr("Accessible graph name", "CPU utilization history");
  const std::string memory_name =
      tr("Accessible graph name", "Memory utilization history");
  const std::string memory_composition_title =
      tr("System monitor graph title", "Memory composition");
  const std::string memory_composition_name =
      tr("Accessible graph name", "Memory composition breakdown");
  const std::string swap_name =
      tr("Accessible graph name", "Swap utilization history");
  const std::string cpu_description =
      tr("Accessible graph description",
         "CPU usage percentage for the last five minutes. Use arrow keys to "
         "inspect samples.");
  const std::string memory_description =
      tr("Accessible graph description",
         "Memory usage percentage for the last five minutes. Use arrow keys to "
         "inspect samples.");
  const std::string memory_composition_description = tr(
      "Accessible graph description",
      "Memory composition by used, free, shared, and cached bytes. Shared is "
      "subtracted from cached to avoid counting it twice; used is the "
      "remaining total. Use arrow keys to inspect slices.");
  const std::string swap_description =
      tr("Accessible graph description",
         "Swap usage percentage for the last five minutes. Use arrow keys to "
         "inspect samples.");
  const std::string download_title =
      tr("System monitor graph title", "Download rate");
  const std::string upload_title =
      tr("System monitor graph title", "Upload rate");
  const std::string download_name =
      tr("Accessible graph name", "Network download rate history");
  const std::string upload_name =
      tr("Accessible graph name", "Network upload rate history");
  const std::string download_description = tr(
      "Accessible graph description",
      "Network download rate for the selected interface over the last 90 "
      "seconds. Use arrow keys to inspect samples.");
  const std::string upload_description = tr(
      "Accessible graph description",
      "Network upload rate for the selected interface over the last 90 "
      "seconds. Use arrow keys to inspect samples.");
  auto init_panel = [&](std::size_t index, MetricKind kind,
                        const std::filesystem::path &spec,
                        const std::string &title, const std::string &name,
                        const std::string &description, const char *source) {
    auto &panel = app.panels[index];
    panel.owner = &app;
    panel.kind = kind;
    panel.spec_path = spec;
    panel.title = title;
    panel.accessible_name = name;
    panel.accessible_description = description;
    panel.source = source;
  };
  init_panel(0, MetricKind::cpu, app.data_dir / "cpu.graph.lua", cpu_title,
             cpu_name, cpu_description, kCpuSource);
  init_panel(1, MetricKind::memory, app.data_dir / "memory.graph.lua",
             memory_title, memory_name, memory_description, kMemorySource);
  init_panel(2, MetricKind::cpu, app.data_dir / "cpu.graph.lua", cpu_title,
             cpu_name, cpu_description, kCpuSource);
  init_panel(3, MetricKind::memory, app.data_dir / "memory.graph.lua",
             memory_title, memory_name, memory_description, kMemorySource);
  init_panel(4, MetricKind::network_download,
             app.data_dir / "network-download.graph.lua", download_title,
             download_name, download_description, kReceiveSource);
  init_panel(5, MetricKind::network_upload,
             app.data_dir / "network-upload.graph.lua", upload_title,
             upload_name, upload_description, kTransmitSource);
  init_panel(6, MetricKind::swap_memory, app.data_dir / "swap.graph.lua",
             swap_title, swap_name, swap_description, kSwapSource);
  init_panel(7, MetricKind::memory_composition,
             app.data_dir / "memory-composition.graph.lua",
             memory_composition_title, memory_composition_name,
             memory_composition_description, kMemoryCompositionSource);
  if (!load_graph_panel(app, app.panels[0], slot(0, "overview_cpu_graph")) ||
      !load_graph_panel(app, app.panels[1],
                        slot(0, "overview_memory_graph")) ||
      !load_graph_panel(app, app.panels[2], slot(1, "cpu_graph")) ||
      !load_graph_panel(app, app.panels[3], slot(2, "memory_graph")) ||
      !create_network_selector(app, slot(3, "network_interface_selector")) ||
      !load_graph_panel(app, app.panels[4],
                        slot(3, "network_download_graph")) ||
      !load_graph_panel(app, app.panels[5],
                        slot(3, "network_upload_graph")) ||
      !load_graph_panel(app, app.panels[6], slot(2, "swap_graph")) ||
      !load_graph_panel(app, app.panels[7],
                        slot(2, "memory_composition_graph")) ||
      !create_memory_legend(app, slot(2, "memory_composition_legend")) ||
      !create_process_table(app, slot(4, "process_table")) ||
      !create_storage_table(app, slot(5, "storage_table")) ||
      plainroot_ui_widget_set_visible_v1(app.panels[6].card, 0) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_visible_v1(app.panels[7].card, 0) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_visible_v1(app.memory_legend_card, 0) !=
          PLAINROOT_UI_RESULT_OK)
    return false;

  plainroot_toolkit_lua_navigation_manifest_v1 navigation{};
  navigation.struct_size = sizeof(navigation);
  if (plainroot_toolkit_lua_view_get_navigation_v1(app.lua_views[0],
                                                    &navigation) !=
          PLAINROOT_TOOLKIT_LUA_RESULT_OK ||
      navigation.destination_count == 0 ||
      navigation.application_title_utf8 == nullptr ||
      navigation.open_navigation_utf8 == nullptr ||
      navigation.close_navigation_utf8 == nullptr ||
      navigation.start_destination_utf8 == nullptr ||
      std::string_view(navigation.application_title_utf8,
                       navigation.application_title_length) !=
          app.manifest.window_title() ||
      std::string_view(navigation.start_destination_utf8,
                       navigation.start_destination_length) !=
          app.manifest.initial_route())
    return false;

  plainroot_toolkit_navigation_adaptive_options_v1 adaptive{};
  adaptive.struct_size = sizeof(adaptive);
  adaptive.open_navigation_utf8 = navigation.open_navigation_utf8;
  adaptive.open_navigation_length = navigation.open_navigation_length;
  adaptive.close_navigation_utf8 = navigation.close_navigation_utf8;
  adaptive.close_navigation_length = navigation.close_navigation_length;
  if (plainroot_toolkit_navigation_host_set_adaptive_v1(
          app.navigation_host, &adaptive) != PLAINROOT_TOOLKIT_RESULT_OK)
    return false;

  const std::pair<std::string_view, plainroot_ui_widget *> pages[]{
      {"overview", overview_page}, {"cpu", cpu_page},
      {"memory", memory_page},   {"network", network_page},
      {"processes", processes_page},
      {"storage", storage_page},
  };
  uint32_t start_destination_id = 0;
  for (uint32_t index = 0; index < navigation.destination_count; ++index) {
    plainroot_toolkit_lua_navigation_destination_v1 destination{};
    destination.struct_size = sizeof(destination);
    if (plainroot_toolkit_lua_view_get_navigation_destination_v1(
            app.lua_views[0], index, &destination) !=
            PLAINROOT_TOOLKIT_LUA_RESULT_OK ||
        destination.route_id_utf8 == nullptr ||
        destination.label_utf8 == nullptr || destination.tab_count != 0 ||
        destination.page_id_utf8 == nullptr)
      return false;
    const std::string_view page_id(destination.page_id_utf8,
                                   destination.page_id_length);
    const std::string_view route_id(destination.route_id_utf8,
                                    destination.route_id_length);
    const auto *route_view = app.manifest.route_view_id(route_id);
    const auto page = std::find_if(
        std::begin(pages), std::end(pages),
        [page_id](const auto &entry) { return entry.first == page_id; });
    if (route_view == nullptr || *route_view != page_id ||
        page == std::end(pages) ||
        plainroot_toolkit_navigation_host_add_destination_v2(
            app.navigation_host, destination.destination_id,
            destination.label_utf8, destination.label_length,
            destination.icon, page->second) != PLAINROOT_TOOLKIT_RESULT_OK)
      return false;
    if (route_id == app.manifest.initial_route())
      start_destination_id = destination.destination_id;
  }
  return start_destination_id != 0 &&
         plainroot_toolkit_navigation_host_set_active_v1(
             app.navigation_host, start_destination_id) ==
             PLAINROOT_TOOLKIT_RESULT_OK;
}

bool ensure_cpu_core_graph(MonitorApp &app, uint32_t core_index) {
  try {
    auto found = app.cpu_core_graphs.find(core_index);
    if (found == app.cpu_core_graphs.end()) {
      auto graph = std::make_unique<CpuCoreGraph>();
      graph->panel.owner = &app;
      graph->panel.kind = MetricKind::cpu_core;
      graph->panel.core_index = core_index;
      graph->panel.spec_path = app.data_dir / "cpu-core.graph.lua";
      graph->panel.source = kCpuCoreSource;
      found = app.cpu_core_graphs.emplace(core_index, std::move(graph)).first;
    }

    auto &graph = *found->second;
    graph.online = true;
    auto &panel = graph.panel;
    if (!graph.ready) {
      if (panel.document != nullptr || panel.view != nullptr) {
        graph.online = false;
        return false;
      }
      const auto index = format_number(core_index, 0, 0);
      panel.title = replace_first(
          localized("System monitor CPU core title", "Core %1"), "%1",
          index);
      panel.accessible_name = replace_first(
          localized("Accessible graph name",
                    "CPU core %1 utilization history"),
          "%1", index);
      panel.accessible_description = replace_first(
          localized("Accessible graph description",
                    "CPU utilization for core %1 over the last five minutes. "
                    "Use arrow keys to inspect samples."),
          "%1", index);
      if (!load_graph_panel(app, panel, app.cpu_core_grid)) {
        graph.online = false;
        if (panel.card != nullptr)
          (void)plainroot_ui_widget_set_visible_v1(panel.card, 0);
        return false;
      }
      graph.ready = true;
    }
    return plainroot_ui_widget_set_visible_v1(panel.card, 1) ==
           PLAINROOT_UI_RESULT_OK;
  } catch (...) {
    return false;
  }
}

plainroot_render_text_context *
create_graph_text_context(plainroot_toolkit_font_set *font_set) {
  if (font_set == nullptr)
    return nullptr;
  std::vector<plainroot_render_text_font_source_v1> faces;
  const auto count = plainroot_toolkit_font_set_face_count(font_set);
  faces.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    plainroot_toolkit_font_face_info_v1 info{};
    info.struct_size = sizeof(info);
    if (!plainroot_toolkit_font_set_face_v1(font_set, index, &info))
      continue;
    plainroot_render_text_font_source_v1 face{};
    face.struct_size = sizeof(face);
    face.font_data = info.font_data;
    face.font_data_size = info.font_data_size;
    face.face_index = info.face_index;
    faces.push_back(face);
  }
  if (faces.empty())
    return nullptr;
  plainroot_render_text_context_options_v3 options{};
  options.struct_size = sizeof(options);
  options.fonts = faces.data();
  options.font_count = faces.size();
  return plainroot_render_text_context_create_v3(&options);
}

plainroot_ui_context *create_ui_context(const char *language,
                                        uint32_t direction,
                                        plainroot_toolkit_font_set *font_set) {
  plainroot_ui_theme_v3 theme{};
  theme.struct_size = sizeof(theme);
  if (plainroot_ui_theme_default_v3(PLAINROOT_UI_THEME_DARK, &theme) !=
      PLAINROOT_UI_RESULT_OK)
    return nullptr;
  plainroot_ui_context_options_v1 options1{};
  options1.struct_size = sizeof(options1);
  options1.text_direction = direction;
  options1.language = language;
  plainroot_ui_context_options_v2 options2{};
  options2.struct_size = sizeof(options2);
  options2.base = options1;
  plainroot_ui_context_options_v3 options3{};
  options3.struct_size = sizeof(options3);
  options3.base = options2;
  options3.theme = &theme.base;
  plainroot_ui_context_options_v4 options4{};
  options4.struct_size = sizeof(options4);
  options4.base = options3;
  options4.theme = &theme;
  plainroot_ui_context_options_v5 options5{};
  options5.struct_size = sizeof(options5);
  options5.base = options4;
  return plainroot_toolkit_ui_context_create_with_fonts_v1(font_set, &options5);
}

struct AppUpdate : UpdateTask {
  MonitorApp *owner = nullptr;
};

void destroy_update(void *data) { delete static_cast<AppUpdate *>(data); }

void apply_app_update(void *data) {
  auto *update = static_cast<AppUpdate *>(data);
  if (update != nullptr && update->owner != nullptr)
    update->owner->apply_update(*update);
}

struct StorageAppUpdate {
  MonitorApp* owner = nullptr;
  StorageViewSnapshot snapshot;
};

void destroy_update(void* data) { delete static_cast<AppUpdate*>(data); }

void apply_app_update(void* data) {
  auto* update = static_cast<AppUpdate*>(data);
  if (update != nullptr && update->owner != nullptr)
    update->owner->apply_update(*update);
}

void destroy_storage_update(void* data) {
  delete static_cast<StorageAppUpdate*>(data);
}

void apply_storage_update(void* data) {
  auto* update = static_cast<StorageAppUpdate*>(data);
  if (update != nullptr && update->owner != nullptr)
    update->owner->apply_storage_update(update->snapshot);
}

void post_storage_snapshot(MonitorApp& app, uint64_t* last_revision,
                           bool* failure_reported,
                           std::stop_token token) {
  if (app.storage_catalog == nullptr || last_revision == nullptr ||
      failure_reported == nullptr)
    return;
  plainroot_storage_snapshot* snapshot = nullptr;
  const auto result = plainroot_storage_catalog_get_snapshot_v1(
      app.storage_catalog, &snapshot);
  if (result == PLAINROOT_STORAGE_NOT_READY) return;

  StorageViewSnapshot copied;
  uint64_t revision = *last_revision;
  if (result == PLAINROOT_STORAGE_OK && snapshot != nullptr) {
    plainroot_storage_snapshot_info_v1 info{};
    info.struct_size = sizeof(info);
    if (plainroot_storage_snapshot_get_info_v1(snapshot, &info) !=
        PLAINROOT_STORAGE_OK) {
      plainroot_storage_snapshot_release_v1(snapshot);
      if (*failure_reported) return;
      copied.available = false;
      *failure_reported = true;
    } else {
      revision = info.revision;
      if (revision == *last_revision && !*failure_reported) {
        plainroot_storage_snapshot_release_v1(snapshot);
        *failure_reported = false;
        return;
      }
      const bool copied_ok = copy_storage_snapshot(snapshot, &copied);
      if (!copied_ok) copied.available = false;
      plainroot_storage_snapshot_release_v1(snapshot);
      *failure_reported = !copied_ok;
    }
  } else {
    if (*failure_reported) return;
    copied.available = false;
    *failure_reported = true;
  }

  auto* update = new (std::nothrow) StorageAppUpdate{};
  if (update == nullptr) return;
  update->owner = &app;
  update->snapshot = std::move(copied);
  const auto post_result = plainroot_toolkit_application_post_v1(
      app.application, apply_storage_update, update, destroy_storage_update);
  if (post_result != PLAINROOT_TOOLKIT_RESULT_OK) {
    delete update;
    if (!token.stop_requested())
      std::fprintf(stderr, "plainroot-system-monitor: %s (%u)\n",
                   localized("System monitor error",
                             "Unable to deliver storage information to the UI.")
                       .c_str(),
                   static_cast<unsigned>(post_result));
    return;
  }
  *last_revision = revision;
}

void lua_boolean_changed(void *user_data, const char *binding,
                         uint32_t binding_length, uint32_t checked) {
  auto *app = static_cast<MonitorApp *>(user_data);
  if (app == nullptr || binding == nullptr ||
      std::string_view(binding, binding_length) != "sampling_paused")
    return;
  const auto status =
      checked != 0
          ? localized("System monitor sampling status", "Sampling paused")
          : localized("System monitor sampling status",
                      "Collecting one sample per second");
  app->set_string("sampling_status", status);
  app->worker_wake.signal();
}

void dropdown_option_destroy(plainroot_ui_widget *option) {
  if (option != nullptr)
    (void)plainroot_ui_widget_destroy_subtree_v1(option);
}

bool MonitorApp::start_worker() {
  if (application == nullptr || state_store == nullptr || worker.joinable())
    return false;
  try {
    worker = std::jthread([this](std::stop_token token) {
      try {
        sample_loop(token);
      } catch (...) {
        std::fputs(
            "plainroot-system-monitor: sampling worker stopped after an "
            "unexpected exception\n",
            stderr);
      }
    });
    return true;
  } catch (const std::system_error &) {
    return false;
  }
}

void MonitorApp::sample_loop(std::stop_token token) {
  plainroot::system_info::Sampler sampler;
  if (!sampler.valid()) {
    std::fprintf(stderr, "plainroot-system-monitor: %s\n",
                 localized("System monitor error",
                           "Unable to create the system information sampler.")
                     .c_str());
    return;
  }
  plainroot::system_monitor::NetworkRateTracker network_tracker;
  plainroot::system_monitor::CpuCoreRateTracker cpu_core_tracker;
  plainroot::system_monitor::ProcessSampler process_sampler;
  bool was_paused = false;
  bool storage_failure_reported = false;
  uint64_t storage_revision = 0;
  while (!token.stop_requested()) {
    const auto observed_wake = worker_wake.generation();
    bool paused = false;
    std::string requested_interface;
    if (!read_state_values(state_store, paused_key, interface_key, &paused,
                           &requested_interface)) {
      std::fprintf(
          stderr, "plainroot-system-monitor: %s\n",
          localized("System monitor error", "Unable to read monitor state.")
              .c_str());
      return;
    }
    if (paused) {
      if (!was_paused) {
        network_tracker.reset();
        cpu_core_tracker.reset();
        process_sampler.reset();
        sampler = plainroot::system_info::Sampler{};
        was_paused = true;
      }
    } else {
      if (was_paused) {
        sampler = plainroot::system_info::Sampler{};
        network_tracker.reset();
        cpu_core_tracker.reset();
        process_sampler.reset();
        was_paused = false;
      }
      std::string sample_error;
      const auto system = sampler.sample_v3(&sample_error);
      auto network = plainroot::system_info::sample_network(&sample_error);
      auto cpu_cores = plainroot::system_info::sample_cpu_cores(&sample_error);
      std::vector<ProcessUsage> processes;
      std::string process_error;
      const bool processes_available =
          process_sampler.sample(&processes, &process_error);
      const auto process_count = processes.size();
      if (!system && !network && !cpu_cores && !processes_available) {
        if (sample_error.empty()) sample_error = std::move(process_error);
        if (!sample_error.empty())
          std::fprintf(stderr, "plainroot-system-monitor: %s\n",
                       sample_error.c_str());
      } else {
        auto *update = new (std::nothrow) AppUpdate{};
        if (update == nullptr)
          return;
        update->owner = this;
        update->processes_available = processes_available;
        update->process_count = process_count;
        update->processes = std::move(processes);
        if (system)
          update->system = *system;
        if (cpu_cores) {
          update->cpu_cores_available = true;
          update->cpu_cores_timestamp_ns =
              cpu_cores->timestamp_monotonic_ns;
          std::vector<plainroot::system_monitor::CpuCoreCounter> counters;
          counters.reserve(cpu_cores->cores.size());
          for (const auto &core : cpu_cores->cores)
            counters.push_back(
                {core.core_index, core.total_ticks, core.idle_ticks});
          update->cpu_cores = cpu_core_tracker.observe(counters);
        }
        if (network) {
          update->network_timestamp_ns = network->timestamp_monotonic_ns;
          for (const auto &item : network->interfaces) {
            if (item.name != "lo")
              update->interfaces.push_back(item);
          }
          std::vector<NetworkCounter> candidates;
          candidates.reserve(update->interfaces.size());
          for (const auto &item : update->interfaces) {
            candidates.push_back({item.interface_index, item.name,
                                  item.receive_bytes, item.transmit_bytes,
                                  network->timestamp_monotonic_ns});
          }
          const auto observation =
              network_tracker.observe(candidates, requested_interface);
          if (observation.selected.has_value()) {
            update->interface_name = observation.selected->interface_name;
            update->rates = observation.rates;
          }
        }
        const auto result = plainroot_toolkit_application_post_v1(
            application, apply_app_update, update, destroy_update);
        if (result != PLAINROOT_TOOLKIT_RESULT_OK) {
          delete update;
          if (!token.stop_requested())
            std::fprintf(stderr, "plainroot-system-monitor: %s (%u)\n",
                         localized("System monitor error",
                                   "Unable to deliver a sample to the UI.")
                             .c_str(),
                         static_cast<unsigned>(result));
          return;
        }
      }
    }
    post_storage_snapshot(*this, &storage_revision,
                          &storage_failure_reported, token);
    (void)worker_wake.wait_for_change_for(token, observed_wake,
                                          std::chrono::seconds(1));
  }
}

void MonitorApp::set_string(const char *binding, std::string_view value) {
  if (binding == nullptr)
    return;
  for (auto *view : lua_views) {
    if (view == nullptr)
      continue;
    std::array<char, 256> error{};
    const auto result = plainroot_toolkit_lua_view_set_string_v1(
        view, binding,
        static_cast<uint32_t>(std::char_traits<char>::length(binding)),
        value.data(), static_cast<uint32_t>(value.size()), error.data(),
        error.size());
    if (result != PLAINROOT_TOOLKIT_LUA_RESULT_OK &&
        result != PLAINROOT_TOOLKIT_LUA_RESULT_BINDING_NOT_FOUND &&
        error[0] != '\0')
      std::fprintf(stderr, "plainroot-system-monitor: %s\n", error.data());
  }
}

void MonitorApp::update_summaries(const UpdateTask &update) {
  if ((update.system.valid_fields & PLAINROOT_SYSTEM_INFO_CPU_VALID) != 0) {
    const auto value =
        format_number(update.system.cpu_usage_percent, 1, 1) + "%";
    set_string("cpu_summary", value);
    set_string("cpu_detail_value", value);
  }
  if ((update.system.valid_fields & PLAINROOT_SYSTEM_INFO_MEMORY_VALID) != 0) {
    const double percent =
        update.system.memory_total_bytes == 0
            ? 0.0
            : 100.0 * static_cast<double>(update.system.memory_used_bytes) /
                  static_cast<double>(update.system.memory_total_bytes);
    std::string summary =
        localized("System monitor memory summary", "%1 of %2 (%3%)");
    summary = replace_first(std::move(summary), "%1",
                            format_bytes(update.system.memory_used_bytes));
    summary = replace_first(std::move(summary), "%2",
                            format_bytes(update.system.memory_total_bytes));
    summary =
        replace_first(std::move(summary), "%3", format_number(percent, 1, 1));
    set_string("memory_summary", summary);
    set_string("memory_detail_value", summary);
    const auto available = format_bytes(update.system.memory_available_bytes);
    set_string("memory_available_summary", available);
    set_string("memory_available_value", available);
  }
  const bool memory_sampled =
      (update.system.valid_fields & PLAINROOT_SYSTEM_INFO_MEMORY_VALID) != 0;
  if (memory_sampled) {
    const bool has_memory_breakdown =
        (update.system.valid_fields &
         PLAINROOT_SYSTEM_INFO_MEMORY_BREAKDOWN_VALID) != 0 &&
        update.system.memory_total_bytes != 0;
    if (has_memory_breakdown) {
      const uint64_t total = update.system.memory_total_bytes;
      const uint64_t free = std::min(update.system.memory_free_bytes, total);
      const uint64_t shared =
          std::min(update.system.memory_shared_bytes, total - free);
      const uint64_t cached_inclusive =
          std::min(update.system.memory_cached_bytes, total);
      const uint64_t cached_exclusive =
          cached_inclusive > shared ? cached_inclusive - shared : 0;
      const uint64_t cached =
          std::min(cached_exclusive, total - free - shared);
      memory_composition_bytes = {total - free - shared - cached, free,
                                  shared, cached};
    } else {
      memory_composition_bytes = {};
    }
    if (memory_composition_active != has_memory_breakdown) {
      const uint32_t visible = has_memory_breakdown ? 1U : 0U;
      if (plainroot_ui_widget_set_visible_v1(panels[7].card, visible) ==
              PLAINROOT_UI_RESULT_OK &&
          plainroot_ui_widget_set_visible_v1(memory_legend_card, visible) ==
              PLAINROOT_UI_RESULT_OK)
        memory_composition_active = has_memory_breakdown;
    }
    for (size_t index = 0; index < memory_legend_values.size(); ++index) {
      const std::string value =
          has_memory_breakdown ? format_bytes(memory_composition_bytes[index])
                               : "—";
      (void)plainroot_ui_widget_set_text_v1(
          memory_legend_values[index], value.data(),
          static_cast<uint32_t>(value.size()));
    }
  }
  std::string interface_detail;
  if (update.interface_name.empty()) {
    interface_detail = localized("System monitor network detail",
                                 "No network interface available");
  } else {
    interface_detail = localized("System monitor network detail",
                                 "Interface: %1");
    interface_detail = replace_first(
        std::move(interface_detail), "%1",
        plainroot::system_monitor::interface_name_for_display(
            update.interface_name));
  }
  std::string receive_detail = localized("System monitor network detail",
                                         "Receive: %1");
  std::string send_detail = localized("System monitor network detail",
                                      "Send: %1");
  const std::string receive_value =
      update.rates.has_value()
          ? format_rate(update.rates->receive_bytes_per_second)
          : "—";
  const std::string send_value =
      update.rates.has_value()
          ? format_rate(update.rates->transmit_bytes_per_second)
          : "—";
  receive_detail = replace_first(
      std::move(receive_detail), "%1", receive_value);
  send_detail = replace_first(
      std::move(send_detail), "%1", send_value);
  set_string("network_interface_detail", interface_detail);
  set_string("network_receive_detail", receive_detail);
  set_string("network_send_detail", send_detail);
}

void MonitorApp::update_process_table(const UpdateTask &update) {
  if (process_table == nullptr) return;
  process_data_available = update.processes_available;
  process_count = update.process_count;
  process_memory_total_bytes =
      (update.system.valid_fields & PLAINROOT_SYSTEM_INFO_MEMORY_VALID) != 0
          ? update.system.memory_total_bytes
          : 0;
  try {
    process_rows = update.processes;
  } catch (...) {
    process_rows.clear();
    process_data_available = false;
  }
  refresh_process_table();
}

void MonitorApp::apply_storage_update(const StorageViewSnapshot& update) {
  if (storage_table == nullptr) return;
  if (!update.available) {
    (void)plainroot_ui_table_set_rows_v1(storage_table, nullptr, 0, 6);
    set_string("storage_summary",
               localized("System monitor storage status",
                         "Storage data is unavailable."));
    set_string("storage_notice", "");
    if (window != nullptr) (void)plainroot_toolkit_window_request_redraw(window);
    return;
  }

  if (update.rows.size() > UINT32_MAX / 6U) {
    set_string("storage_summary",
               localized("System monitor storage status",
                         "Unable to refresh the storage list."));
    return;
  }
  std::vector<std::string> values;
  std::vector<plainroot_ui_table_cell_v1> cells;
  values.reserve(update.rows.size() * 6U);
  cells.reserve(update.rows.size() * 6U);
  for (const auto& row : update.rows) {
    values.push_back(row.device);
    values.push_back(row.drive);
    values.push_back(row.filesystem);
    values.push_back(row.size);
    values.push_back(row.mount_point);
    values.push_back(row.access);
  }
  for (const auto& value : values) {
    plainroot_ui_table_cell_v1 cell{};
    cell.struct_size = sizeof(cell);
    cell.utf8 = value.data();
    cell.utf8_length = static_cast<uint32_t>(value.size());
    cells.push_back(cell);
  }
  if (plainroot_ui_table_set_rows_v1(
          storage_table, cells.data(), static_cast<uint32_t>(update.rows.size()),
          6) != PLAINROOT_UI_RESULT_OK) {
    set_string("storage_summary",
               localized("System monitor storage status",
                         "Unable to refresh the storage list."));
    return;
  }

  std::string summary = localized(
      "System monitor storage summary",
      "Drives: %1 · devices: %2 · mount points: %3");
  summary = replace_first(std::move(summary), "%1",
                          format_number(update.drive_count, 0, 0));
  summary = replace_first(std::move(summary), "%2",
                          format_number(update.device_count, 0, 0));
  summary = replace_first(std::move(summary), "%3",
                          format_number(update.mount_count, 0, 0));
  set_string("storage_summary", summary);

  std::string notice;
  if (update.partial) {
    notice = localized("System monitor storage status",
                       "The catalog is incomplete; %1 warnings were reported.");
    notice = replace_first(std::move(notice), "%1",
                           format_number(update.warning_count, 0, 0));
  } else if (update.rows.empty()) {
    notice = localized("System monitor storage status",
                       "No drives or mounted devices found.");
  }
  set_string("storage_notice", notice);
  if (window != nullptr) (void)plainroot_toolkit_window_request_redraw(window);
}

void MonitorApp::refresh_process_table() {
  if (process_table == nullptr) return;
  const auto set_summary = [this](std::string_view context,
                                  std::string_view fallback) {
    set_string("process_summary", localized(context, fallback));
  };
  if (!process_data_available) {
    (void)plainroot_ui_table_set_rows_v1(
        process_table, nullptr, 0,
        static_cast<uint32_t>(kProcessTableColumnCount));
    set_summary("System monitor process status",
                "Process data is unavailable.");
    return;
  }
  if (process_rows.empty()) {
    (void)plainroot_ui_table_set_rows_v1(
        process_table, nullptr, 0,
        static_cast<uint32_t>(kProcessTableColumnCount));
    set_summary("System monitor process status", "No processes found.");
    return;
  }

  const auto compare_name = [](std::string_view left,
                               std::string_view right) {
    const size_t shared = std::min(left.size(), right.size());
    for (size_t index = 0; index < shared; ++index) {
      const auto left_char = static_cast<unsigned char>(left[index]);
      const auto right_char = static_cast<unsigned char>(right[index]);
      const int left_folded = std::tolower(left_char);
      const int right_folded = std::tolower(right_char);
      if (left_folded < right_folded) return -1;
      if (left_folded > right_folded) return 1;
    }
    if (left.size() < right.size()) return -1;
    if (left.size() > right.size()) return 1;
    return 0;
  };
  std::sort(process_rows.begin(), process_rows.end(),
            [this, &compare_name](const ProcessUsage &left,
                                  const ProcessUsage &right) {
              int comparison = 0;
              switch (process_sort_column) {
                case 0:
                  comparison = left.pid < right.pid ? -1
                      : left.pid > right.pid ? 1 : 0;
                  break;
                case 1:
                  comparison = compare_name(left.name, right.name);
                  break;
                case 2:
                  if (left.cpu_valid != right.cpu_valid)
                    return left.cpu_valid;
                  if (left.cpu_valid)
                    comparison = left.cpu_percent < right.cpu_percent ? -1
                        : left.cpu_percent > right.cpu_percent ? 1 : 0;
                  break;
                case 3:
                  comparison = left.resident_bytes < right.resident_bytes ? -1
                      : left.resident_bytes > right.resident_bytes ? 1 : 0;
                  break;
                case 4:
                  comparison = left.state < right.state ? -1
                      : left.state > right.state ? 1 : 0;
                  break;
                default:
                  comparison = 0;
                  break;
              }
              if (comparison == 0) return left.pid < right.pid;
              return process_sort_direction ==
                             PLAINROOT_UI_TABLE_SORT_ASCENDING
                  ? comparison < 0
                  : comparison > 0;
            });

  std::vector<std::string> values;
  std::vector<plainroot_ui_table_cell_v1> cells;
  const std::size_t visible_count =
      std::min(process_rows.size(), kProcessDisplayLimit);
  values.reserve(visible_count * kProcessTableColumnCount);
  cells.reserve(visible_count * kProcessTableColumnCount);
  const bool memory_available = process_memory_total_bytes != 0;
  for (std::size_t index = 0; index < visible_count; ++index) {
    const auto &process = process_rows[index];
    values.push_back(format_number(process.pid, 0, 0));
    values.push_back(
        plainroot::system_monitor::interface_name_for_display(process.name));
    values.push_back(process.cpu_valid
                         ? format_number(process.cpu_percent, 1, 1) + "%"
                         : "—");
    if (memory_available) {
      const double memory_percent =
          100.0 * static_cast<double>(process.resident_bytes) /
          static_cast<double>(process_memory_total_bytes);
      values.push_back(format_number(memory_percent, 1, 1) + "%");
    } else {
      values.emplace_back("—");
    }
    values.emplace_back(1, process.state);
  }
  for (const auto &value : values) {
    plainroot_ui_table_cell_v1 cell{};
    cell.struct_size = sizeof(cell);
    cell.utf8 = value.data();
    cell.utf8_length = static_cast<uint32_t>(value.size());
    cells.push_back(cell);
  }
  const auto result = plainroot_ui_table_set_rows_v1(
      process_table, cells.data(), static_cast<uint32_t>(visible_count),
      static_cast<uint32_t>(kProcessTableColumnCount));
  if (result != PLAINROOT_UI_RESULT_OK) {
    set_summary("System monitor process status",
                "Unable to refresh the process list.");
    return;
  }

  std::string summary = localized(
      "System monitor process summary",
      "Showing %1 of %2 processes");
  summary = replace_first(std::move(summary), "%1",
                          format_number(visible_count, 0, 0));
  summary = replace_first(std::move(summary), "%2",
                          format_number(process_count, 0, 0));
  set_string("process_summary", summary);
}

void process_table_sort_changed(void *user_data,
                                plainroot_ui_widget *table,
                                uint32_t column, uint32_t direction) {
  auto* app = static_cast<MonitorApp*>(user_data);
  if (app == nullptr || table != app->process_table ||
      column >= kProcessTableColumnCount ||
      (direction != PLAINROOT_UI_TABLE_SORT_ASCENDING &&
       direction != PLAINROOT_UI_TABLE_SORT_DESCENDING))
    return;
  app->process_sort_column = column;
  app->process_sort_direction = direction;
  app->refresh_process_table();
}

void MonitorApp::rebuild_interface_options() {
  if (interface_dropdown == nullptr)
    return;
  (void)plainroot_ui_dropdown_set_open_v1(interface_dropdown, 0);
  for (auto *option : interface_options)
    dropdown_option_destroy(option);
  interface_options.clear();
  const std::string auto_label =
      localized("System monitor network interface option", "Automatic");
  auto *automatic = plainroot_ui_list_box_option_create_v1(
      context, auto_label.data(), static_cast<uint32_t>(auto_label.size()), 0,
      0.0F);
  if (automatic != nullptr && add_child(interface_dropdown, automatic))
    interface_options.push_back(automatic);
  else if (automatic != nullptr)
    dropdown_option_destroy(automatic);
  for (std::size_t index = 0; index < interfaces.size(); ++index) {
    const auto &item = interfaces[index];
    if (index + 1 > static_cast<std::size_t>(INT32_MAX))
      break;
    const auto display_name =
        plainroot::system_monitor::interface_name_for_display(item.name);
    auto *option = plainroot_ui_list_box_option_create_v1(
        context, display_name.data(),
        static_cast<uint32_t>(display_name.size()),
        static_cast<int32_t>(index + 1), 0.0F);
    if (option != nullptr && add_child(interface_dropdown, option))
      interface_options.push_back(option);
    else if (option != nullptr)
      dropdown_option_destroy(option);
  }
  int32_t selected_value = 0;
  bool found_selection = false;
  bool paused = false;
  std::string selected_name;
  (void)read_state_values(state_store, paused_key, interface_key, &paused,
                          &selected_name);
  for (std::size_t index = 0; index < interfaces.size(); ++index) {
    if (interfaces[index].name == selected_name) {
      selected_value = static_cast<int32_t>(index + 1);
      found_selection = true;
      break;
    }
  }
  if (!found_selection && !selected_name.empty()) {
    (void)set_state_text(state_store, interface_key, "");
    selected_value = 0;
  }
  (void)plainroot_ui_dropdown_set_value_v1(interface_dropdown, selected_value);
}

bool MonitorApp::update_graphs() {
  const auto to_graph_samples = [](const auto &values) {
    std::vector<plainroot_graph_lua_sample_v1> result;
    result.reserve(values.size());
    for (const auto &value : values)
      result.push_back({value.x, value.y, value.datum_id, value.valid});
    return result;
  };
  const auto cpu_values = cpu_history.graph_samples();
  const auto memory_values = memory_history.graph_samples();
  const auto swap_values = swap_history.graph_samples();
  const auto receive_values =
      network_graph_window(receive_history.graph_samples());
  const auto transmit_values =
      network_graph_window(transmit_history.graph_samples());
  const auto cpu = to_graph_samples(cpu_values);
  const auto memory = to_graph_samples(memory_values);
  const auto swap = to_graph_samples(swap_values);
  std::vector<plainroot_graph_lua_sample_v1> composition;
  composition.reserve(memory_composition_bytes.size());
  for (size_t index = 0; index < memory_composition_bytes.size(); ++index) {
    const auto bytes = memory_composition_bytes[index];
    composition.push_back(
        {static_cast<double>(index), static_cast<double>(bytes), index + 1,
         memory_composition_active && bytes != 0 ? 1U : 0U});
  }
  const auto receive = to_graph_samples(receive_values);
  const auto transmit = to_graph_samples(transmit_values);
  const auto receive_axis_max =
      plainroot::system_monitor::network_rate_axis_max(receive_values, {});
  const auto transmit_axis_max =
      plainroot::system_monitor::network_rate_axis_max({}, transmit_values);
  bool success = true;
  auto replace_source =
      [&](GraphPanel &panel, const char *source,
          const std::vector<plainroot_graph_lua_sample_v1> &samples) {
        if (source == nullptr || panel.document == nullptr)
          return;
        std::array<char, 256> error{};
        const auto result = plainroot_graph_lua_document_set_source_samples_v1(
            panel.document, source, samples.data(), samples.size(),
            error.data(), error.size());
        if (result != PLAINROOT_GRAPH_LUA_RESULT_OK) {
          success = false;
          if (error[0] != '\0')
            std::fprintf(stderr, "plainroot-system-monitor: %s\n",
                         error.data());
        }
      };
  for (auto &panel : panels) {
    if (panel.document == nullptr || panel.view == nullptr)
      continue;
    if (panel.kind == MetricKind::cpu)
      replace_source(panel, panel.source, cpu);
    else if (panel.kind == MetricKind::memory)
      replace_source(panel, panel.source, memory);
    else if (panel.kind == MetricKind::memory_composition) {
      if (!memory_composition_active) continue;
      replace_source(panel, panel.source, composition);
    }
    else if (panel.kind == MetricKind::swap_memory)
      replace_source(panel, panel.source, swap);
    else if (is_network_metric(panel.kind)) {
      const auto &samples = panel.kind == MetricKind::network_download
                                ? receive
                                : transmit;
      replace_source(panel, panel.source, samples);
      const auto axis_max = panel.kind == MetricKind::network_download
                                ? receive_axis_max
                                : transmit_axis_max;
      std::array<char, 256> axis_error{};
      if (plainroot_graph_lua_document_set_axis_domain_v1(
              panel.document, 1, 0.0, axis_max, axis_error.data(),
              axis_error.size()) != PLAINROOT_GRAPH_LUA_RESULT_OK) {
        success = false;
        if (axis_error[0] != '\0')
          std::fprintf(stderr, "plainroot-system-monitor: %s\n",
                       axis_error.data());
      }
    }
    std::array<char, 256> error{};
    if (plainroot_toolkit_graph_view_refresh_v1(panel.view, error.data(),
                                                error.size()) !=
        PLAINROOT_TOOLKIT_GRAPH_VIEW_RESULT_OK) {
      success = false;
      if (error[0] != '\0')
        std::fprintf(stderr, "plainroot-system-monitor: %s\n", error.data());
    }
  }
  for (auto &[core_index, graph] : cpu_core_graphs) {
    (void)core_index;
    if (!graph->online || !graph->ready)
      continue;
    const auto values = graph->history.graph_samples();
    const auto samples = to_graph_samples(values);
    replace_source(graph->panel, graph->panel.source, samples);
    std::array<char, 256> error{};
    if (plainroot_toolkit_graph_view_refresh_v1(
            graph->panel.view, error.data(), error.size()) !=
        PLAINROOT_TOOLKIT_GRAPH_VIEW_RESULT_OK) {
      success = false;
      if (error[0] != '\0')
        std::fprintf(stderr, "plainroot-system-monitor: %s\n", error.data());
    }
  }
  return success;
}

void MonitorApp::apply_update(UpdateTask &update) {
  const auto timestamp = update.system.timestamp_monotonic_ns;
  if ((update.system.valid_fields & PLAINROOT_SYSTEM_INFO_CPU_VALID) != 0)
    (void)cpu_history.append(
        timestamp, std::clamp(update.system.cpu_usage_percent, 0.0, 100.0));
  if ((update.system.valid_fields & PLAINROOT_SYSTEM_INFO_MEMORY_VALID) != 0 &&
      update.system.memory_total_bytes != 0) {
    const double percent =
        100.0 * static_cast<double>(update.system.memory_used_bytes) /
        static_cast<double>(update.system.memory_total_bytes);
    (void)memory_history.append(timestamp, std::clamp(percent, 0.0, 100.0));
  }

  const bool swap_available =
      (update.system.valid_fields & PLAINROOT_SYSTEM_INFO_SWAP_VALID) != 0 &&
      update.system.swap_total_bytes != 0;
  if (swap_available) {
    const double percent =
        100.0 * static_cast<double>(update.system.swap_used_bytes) /
        static_cast<double>(update.system.swap_total_bytes);
    (void)swap_history.append(timestamp, std::clamp(percent, 0.0, 100.0));
  } else {
    swap_history.clear();
  }
  if (panels[6].card != nullptr && swap_graph_active != swap_available) {
    const auto result = plainroot_ui_widget_set_visible_v1(
        panels[6].card, swap_available ? 1U : 0U);
    if (result == PLAINROOT_UI_RESULT_OK)
      swap_graph_active = swap_available;
  }

  if (update.cpu_cores_available) {
    for (auto &[core_index, graph] : cpu_core_graphs) {
      (void)core_index;
      graph->online = false;
    }
    for (const auto &core : update.cpu_cores) {
      if (!ensure_cpu_core_graph(*this, core.core_index)) {
        set_string("sampling_status",
                   localized("System monitor status",
                             "A CPU core chart could not be created."));
        continue;
      }
      auto &graph = *cpu_core_graphs.at(core.core_index);
      if (core.valid) {
        (void)graph.history.append(update.cpu_cores_timestamp_ns,
                                   std::clamp(core.usage_percent, 0.0, 100.0));
      } else {
        graph.history.clear();
      }
    }
    for (auto &[core_index, graph] : cpu_core_graphs) {
      (void)core_index;
      if (!graph->online && graph->panel.card != nullptr)
        (void)plainroot_ui_widget_set_visible_v1(graph->panel.card, 0);
    }
  }

  const bool interfaces_changed =
      update.interfaces.size() != interfaces.size() ||
      !std::equal(update.interfaces.begin(), update.interfaces.end(),
                  interfaces.begin(), interfaces.end(),
                  [](const auto &left, const auto &right) {
                    return left.interface_index == right.interface_index &&
                           left.name == right.name;
                  });
  if (interfaces_changed) {
    interfaces = update.interfaces;
    rebuild_interface_options();
  }
  if (update.rates.has_value()) {
    uint64_t timestamp_ns = update.network_timestamp_ns;
    if (timestamp_ns == 0)
      timestamp_ns = static_cast<uint64_t>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(
              std::chrono::steady_clock::now().time_since_epoch())
              .count());
    (void)receive_history.append(timestamp_ns,
                                 update.rates->receive_bytes_per_second);
    (void)transmit_history.append(timestamp_ns,
                                  update.rates->transmit_bytes_per_second);
  }
  update_summaries(update);
  update_process_table(update);
  if (!update_graphs())
    set_string("sampling_status", localized("System monitor status",
                                            "A chart could not be refreshed."));
  if (window != nullptr)
    (void)plainroot_toolkit_window_request_redraw(window);
}

bool create_monitor(MonitorApp &monitor) {
  std::array<char, 512> error{};
  monitor.data_dir = data_directory();
  if (monitor.state_store == nullptr) {
    if (create_state_store(&monitor.state_store, &monitor.paused_key,
                           &monitor.interface_key) != PLAINROOT_STATE_OK)
      return false;
  }

  plainroot_toolkit_font_resolver_options_v1 font_options{};
  font_options.struct_size = sizeof(font_options);
  font_options.language = monitor.language.c_str();
  auto *font_set = plainroot_toolkit_font_set_create_v1(&font_options);
  if (font_set == nullptr ||
      plainroot_toolkit_font_set_face_count(font_set) == 0) {
    plainroot_toolkit_font_set_destroy(font_set);
    return false;
  }
  monitor.context = create_ui_context(monitor.language.c_str(),
                                      monitor.text_direction, font_set);
  monitor.graph_text = create_graph_text_context(font_set);
  plainroot_toolkit_font_set_destroy(font_set);
  if (monitor.context == nullptr || monitor.graph_text == nullptr)
    return false;

  plainroot_toolkit_application_options_v1 application_options{};
  application_options.struct_size = sizeof(application_options);
  monitor.application = plainroot_toolkit_application_create_v1(
      &application_options, error.data(), error.size());
  if (monitor.application == nullptr) {
    std::fprintf(stderr, "plainroot-system-monitor: %s\n", error.data());
    return false;
  }
  std::string manifest_error;
  if (!monitor.manifest.load(monitor.data_dir, translate_lua_message, nullptr,
                             &manifest_error)) {
    std::fprintf(stderr, "plainroot-system-monitor: %s: %s\n",
                 localized("System monitor error",
                           "Unable to load the monitor application manifest.")
                     .c_str(),
                 manifest_error.c_str());
    return false;
  }
  if (plainroot_toolkit_application_follow_active_theme_v1(
          monitor.application, monitor.context, error.data(), error.size()) !=
      PLAINROOT_TOOLKIT_RESULT_OK)
    std::fprintf(stderr, "plainroot-system-monitor: %s\n",
                 localized("System monitor status",
                           "Unable to follow the active desktop theme.")
                     .c_str());

  plainroot_toolkit_navigation_host_options_v1 navigation_options{};
  navigation_options.struct_size = sizeof(navigation_options);
  navigation_options.application_title_utf8 =
      monitor.manifest.window_title().data();
  navigation_options.application_title_length =
      static_cast<uint32_t>(monitor.manifest.window_title().size());
  if (plainroot_toolkit_navigation_host_create_v1(
          monitor.context, &navigation_options, &monitor.navigation_host) !=
      PLAINROOT_TOOLKIT_RESULT_OK)
    return false;
  auto *root =
      plainroot_toolkit_navigation_host_get_widget_v1(monitor.navigation_host);
  if (root == nullptr ||
      plainroot_ui_context_set_root_v1(monitor.context, root) !=
          PLAINROOT_UI_RESULT_OK ||
      !create_graph_pages(monitor))
    return false;

  plainroot_storage_error_v1 storage_error{};
  storage_error.struct_size = sizeof(storage_error);
  const auto storage_result =
      plainroot_storage_catalog_create_v1(&monitor.storage_catalog,
                                          &storage_error);
  if (storage_result == PLAINROOT_STORAGE_OK) {
    monitor.set_string(
        "storage_summary",
        localized("System monitor storage status",
                  "Scanning devices and mount points…"));
  } else {
    monitor.storage_catalog = nullptr;
    monitor.set_string(
        "storage_summary",
        localized("System monitor storage status",
                  "Storage data is unavailable."));
  }

  plainroot_toolkit_window_options_v1 window_options{};
  window_options.struct_size = sizeof(window_options);
  window_options.title = monitor.manifest.window_title().c_str();
  window_options.app_id = monitor.manifest.application_id().c_str();
  window_options.initial_width = 1200;
  window_options.initial_height = 800;
  window_options.minimum_width = 360;
  window_options.minimum_height = 520;
  window_options.maximum_width = 2400;
  window_options.maximum_height = 1800;
  window_options.content_max_width = 1600.0F;
  window_options.ui_context = monitor.context;
  window_options.clear_color[0] = 0.055F;
  window_options.clear_color[1] = 0.065F;
  window_options.clear_color[2] = 0.085F;
  window_options.clear_color[3] = 1.0F;
  if (plainroot_toolkit_window_create_v1(monitor.application, &window_options,
                                         nullptr, nullptr, &monitor.window,
                                         error.data(), error.size()) !=
      PLAINROOT_TOOLKIT_RESULT_OK) {
    std::fprintf(stderr, "plainroot-system-monitor: %s\n", error.data());
    return false;
  }
  if (plainroot_toolkit_navigation_host_attach_window_v1(
          monitor.navigation_host, monitor.window) !=
      PLAINROOT_TOOLKIT_RESULT_OK) {
    std::fprintf(stderr, "plainroot-system-monitor: %s\n",
                 localized("System monitor error",
                           "Unable to initialize the monitor application.")
                     .c_str());
    return false;
  }
  return true;
}

} // namespace

int main(int argc, char **argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--help") {
    std::puts("Usage: plainroot-system-monitor");
    return 0;
  }
  if (argc != 1) {
    std::fprintf(stderr, "Usage: plainroot-system-monitor [--help]\n");
    return 2;
  }
  std::array<char, 512> error{};
  plainroot_i18n_options_v1 i18n_options{};
  i18n_options.struct_size = sizeof(i18n_options);
  if (plainroot_i18n_initialize_v1(&i18n_options, error.data(), error.size()) !=
      PLAINROOT_I18N_RESULT_OK) {
    std::fprintf(stderr, "plainroot-system-monitor: %s\n", error.data());
    return 1;
  }
  if (plainroot_i18n_bind_domain_v1(kDomain, nullptr, error.data(),
                                    error.size()) != PLAINROOT_I18N_RESULT_OK) {
    std::fprintf(stderr, "plainroot-system-monitor: %s\n", error.data());
    return 1;
  }
  MonitorApp monitor;
  const char *language = plainroot_i18n_language_tag_v1();
  if (language != nullptr)
    monitor.language = language;
  monitor.text_direction =
      plainroot_i18n_get_layout_direction_for_tag_v1(
          monitor.language.c_str()) == PLAINROOT_I18N_LAYOUT_DIRECTION_RTL
          ? PLAINROOT_UI_TEXT_RTL
          : PLAINROOT_UI_TEXT_LTR;
  if (!create_monitor(monitor)) {
    std::fprintf(stderr, "plainroot-system-monitor: %s\n",
                 localized("System monitor error",
                           "Unable to initialize the monitor application.")
                     .c_str());
    return 1;
  }
  if (!monitor.start_worker()) {
    std::fprintf(stderr, "plainroot-system-monitor: %s\n",
                 localized("System monitor error",
                           "Unable to start the sampling worker.")
                     .c_str());
    return 1;
  }
  const auto result = plainroot_toolkit_application_run_v1(
      monitor.application, error.data(), error.size());
  monitor.stop_worker();
  if (result != PLAINROOT_TOOLKIT_RESULT_OK) {
    std::fprintf(stderr, "plainroot-system-monitor: %s\n",
                 error[0] == '\0'
                     ? localized("System monitor error",
                                 "The monitor stopped unexpectedly.")
                           .c_str()
                     : error.data());
    return 1;
  }
  return 0;
}
