#include "monitor_model.hpp"

#include <plainroot/graph_lua/graph_lua.h>
#include <plainroot/render/render.h>
#include <plainroot/state/state.h>
#include <plainroot/toolkit/toolkit.h>
#include <plainroot/toolkit_graph/graph_view.h>
#include <plainroot/toolkit_lua/toolkit_lua.h>
#include <plainroot/ui/widgets.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#ifndef PLAINROOT_SYSTEM_MONITOR_TEST_DATA_DIR
#define PLAINROOT_SYSTEM_MONITOR_TEST_DATA_DIR "data"
#endif

namespace {

constexpr char kPausedKey[] = "monitor.sampling_paused";
constexpr char kInterfaceKey[] = "monitor.selected_interface";

bool require(bool condition, const char *message) {
  if (condition) return true;
  std::fprintf(stderr, "System Monitor view reload: %s\n", message);
  return false;
}

std::vector<char> load_font() {
  for (const char *path : {
           "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
           "/usr/share/fonts/TTF/DejaVuSans.ttf",
           "/usr/share/fonts/truetype/liberation2/LiberationSans-Regular.ttf",
       }) {
    std::ifstream input(path, std::ios::binary);
    if (!input) continue;
    std::vector<char> data{std::istreambuf_iterator<char>(input),
                           std::istreambuf_iterator<char>()};
    if (!data.empty()) return data;
  }
  return {};
}

class TemporaryView final {
 public:
  ~TemporaryView() {
    if (!directory_.empty()) {
      std::error_code error;
      std::filesystem::remove_all(directory_, error);
    }
  }

  bool create(const std::filesystem::path &source) {
    std::string pattern = "/tmp/plainroot-monitor-reload-XXXXXX";
    std::vector<char> writable(pattern.begin(), pattern.end());
    writable.push_back('\0');
    char *created = ::mkdtemp(writable.data());
    if (created == nullptr) return false;
    directory_ = created;
    path_ = directory_ / "monitor.ui.lua";
    std::error_code error;
    std::filesystem::copy_file(source, path_, error);
    return !error;
  }

  const std::filesystem::path &path() const { return path_; }

  bool replace_message(std::string_view old_message,
                       std::string_view new_message) const {
    std::ifstream input(path_, std::ios::binary);
    if (!input) return false;
    std::string document{std::istreambuf_iterator<char>(input),
                         std::istreambuf_iterator<char>()};
    const auto position = document.find(old_message);
    if (position == std::string::npos) return false;
    document.replace(position, old_message.size(), new_message);
    std::ofstream output(path_, std::ios::binary | std::ios::trunc);
    if (!output) return false;
    output.write(document.data(),
                 static_cast<std::streamsize>(document.size()));
    return output.good();
  }

 private:
  std::filesystem::path directory_;
  std::filesystem::path path_;
};

class StateStore final {
 public:
  ~StateStore() {
    if (store_ != nullptr) {
      (void)plainroot_state_store_close_v1(store_);
      plainroot_state_store_release_v1(store_);
    }
  }

  bool create() {
    const plainroot_state_key_definition_v1 definitions[]{
        {sizeof(plainroot_state_key_definition_v1), kPausedKey,
         sizeof(kPausedKey) - 1, PLAINROOT_STATE_VALUE_BOOL},
        {sizeof(plainroot_state_key_definition_v1), kInterfaceKey,
         sizeof(kInterfaceKey) - 1, PLAINROOT_STATE_VALUE_TEXT},
    };
    if (plainroot_state_store_create_v1(
            definitions, std::size(definitions), nullptr, &store_) !=
            PLAINROOT_STATE_OK ||
        plainroot_state_store_get_key_v1(
            store_, kPausedKey, sizeof(kPausedKey) - 1, &paused_key_) !=
            PLAINROOT_STATE_OK ||
        plainroot_state_store_get_key_v1(
            store_, kInterfaceKey, sizeof(kInterfaceKey) - 1,
            &interface_key_) != PLAINROOT_STATE_OK)
      return false;
    return set_values(false, "");
  }

  plainroot_state_store *handle() const { return store_; }

  bool set_values(bool paused, std::string_view interface_name) {
    plainroot_state_snapshot *snapshot = nullptr;
    if (plainroot_state_store_acquire_snapshot_v1(store_, &snapshot) !=
        PLAINROOT_STATE_OK)
      return false;
    plainroot_state_transaction *transaction = nullptr;
    const auto begin_result =
        plainroot_state_transaction_begin_v1(snapshot, &transaction);
    plainroot_state_snapshot_release_v1(snapshot);
    if (begin_result != PLAINROOT_STATE_OK) return false;

    plainroot_state_value_v1 paused_value{};
    paused_value.struct_size = sizeof(paused_value);
    paused_value.type = PLAINROOT_STATE_VALUE_BOOL;
    paused_value.as.boolean = paused ? 1U : 0U;
    plainroot_state_value_v1 interface_value{};
    interface_value.struct_size = sizeof(interface_value);
    interface_value.type = PLAINROOT_STATE_VALUE_TEXT;
    interface_value.as.text.data = interface_name.data();
    interface_value.as.text.size = interface_name.size();

    auto result = plainroot_state_transaction_set_v1(
        transaction, paused_key_, &paused_value);
    if (result == PLAINROOT_STATE_OK)
      result = plainroot_state_transaction_set_v1(
          transaction, interface_key_, &interface_value);
    if (result == PLAINROOT_STATE_OK) {
      uint64_t revision = 0;
      result = plainroot_state_transaction_commit_v1(transaction, &revision);
    } else {
      (void)plainroot_state_transaction_abort_v1(transaction);
    }
    plainroot_state_transaction_release_v1(transaction);
    return result == PLAINROOT_STATE_OK ||
           result == PLAINROOT_STATE_UNCHANGED;
  }

  bool read_values(bool *paused, std::string *interface_name) const {
    if (paused == nullptr || interface_name == nullptr) return false;
    plainroot_state_snapshot *snapshot = nullptr;
    if (plainroot_state_store_acquire_snapshot_v1(store_, &snapshot) !=
        PLAINROOT_STATE_OK)
      return false;
    plainroot_state_value_v1 paused_value{};
    paused_value.struct_size = sizeof(paused_value);
    plainroot_state_value_v1 interface_value{};
    interface_value.struct_size = sizeof(interface_value);
    const bool valid =
        plainroot_state_snapshot_get_v1(snapshot, paused_key_, &paused_value) ==
            PLAINROOT_STATE_OK &&
        paused_value.type == PLAINROOT_STATE_VALUE_BOOL &&
        plainroot_state_snapshot_get_v1(snapshot, interface_key_,
                                        &interface_value) ==
            PLAINROOT_STATE_OK &&
        interface_value.type == PLAINROOT_STATE_VALUE_TEXT;
    if (valid) {
      *paused = paused_value.as.boolean != 0;
      interface_name->assign(interface_value.as.text.data,
                             interface_value.as.text.size);
    }
    plainroot_state_snapshot_release_v1(snapshot);
    return valid;
  }

 private:
  plainroot_state_store *store_ = nullptr;
  plainroot_state_key_v1 paused_key_{};
  plainroot_state_key_v1 interface_key_{};
};

struct ContextDeleter {
  void operator()(plainroot_ui_context *context) const {
    plainroot_ui_context_destroy(context);
  }
};

struct WidgetDeleter {
  void operator()(plainroot_ui_widget *widget) const {
    if (widget != nullptr)
      (void)plainroot_ui_widget_destroy_subtree_v1(widget);
  }
};

struct ApplicationDeleter {
  void operator()(plainroot_toolkit_application *application) const {
    plainroot_toolkit_application_destroy(application);
  }
};

struct LuaViewDeleter {
  void operator()(plainroot_toolkit_lua_view *view) const {
    if (view != nullptr)
      (void)plainroot_toolkit_lua_view_destroy_v1(view, nullptr, 0);
  }
};

struct GraphDocumentDeleter {
  void operator()(plainroot_graph_lua_document *document) const {
    if (document != nullptr)
      (void)plainroot_graph_lua_document_destroy_v1(document);
  }
};

struct GraphViewDeleter {
  void operator()(plainroot_toolkit_graph_view *view) const {
    plainroot_toolkit_graph_view_destroy_v1(view);
  }
};

bool test_host_state_and_graph_history_survive_view_reload() {
  TemporaryView source_view;
  const std::filesystem::path data_dir =
      PLAINROOT_SYSTEM_MONITOR_TEST_DATA_DIR;
  if (!require(source_view.create(data_dir / "monitor.ui.lua"),
               "copies the app's Overview view to a temporary bundle"))
    return false;

  auto font = load_font();
  if (!require(!font.empty(), "finds a font for the headless UI context"))
    return false;
  plainroot_ui_context_options_v1 context_options{};
  context_options.struct_size = sizeof(context_options);
  context_options.font_data = font.data();
  context_options.font_data_size = font.size();
  context_options.text_direction = PLAINROOT_UI_TEXT_LTR;
  context_options.language = "en";
  std::unique_ptr<plainroot_ui_context, ContextDeleter> context(
      plainroot_ui_context_create_v1(&context_options));
  if (!require(context != nullptr, "creates a headless UI context"))
    return false;

  const char *display_name = std::getenv("WAYLAND_DISPLAY");
  const char *runtime_dir = std::getenv("XDG_RUNTIME_DIR");
  if (display_name == nullptr || runtime_dir == nullptr) return false;
  const auto socket_path = std::filesystem::path(display_name).is_absolute()
      ? std::filesystem::path(display_name)
      : std::filesystem::path(runtime_dir) / display_name;
  if (!require(std::filesystem::exists(socket_path),
               "finds the active Wayland display socket"))
    return false;
  plainroot_toolkit_application_options_v1 application_options{};
  application_options.struct_size = sizeof(application_options);
  application_options.display_name = display_name;
  application_options.flags = PLAINROOT_TOOLKIT_APPLICATION_MANUAL_THEME;
  std::array<char, 512> application_error{};
  std::unique_ptr<plainroot_toolkit_application, ApplicationDeleter>
      application(plainroot_toolkit_application_create_v1(
          &application_options, application_error.data(),
          application_error.size()));
  if (!require(application != nullptr,
               application_error[0] == '\0'
                   ? "creates the toolkit application for external bindings"
                   : application_error.data()))
    return false;

  StateStore state;
  if (!require(state.create(), "creates the app-owned scalar state store"))
    return false;
  auto *root = plainroot_ui_box_create_v1(
      context.get(), PLAINROOT_UI_AXIS_VERTICAL, 0.0F, 1.0F);
  if (!require(root != nullptr, "creates the Overview parent widget"))
    return false;
  std::unique_ptr<plainroot_ui_widget, WidgetDeleter> root_owner(root);

  plainroot_toolkit_lua_view_options_v1 view_options{};
  view_options.struct_size = sizeof(view_options);
  view_options.application = application.get();
  view_options.state_store = state.handle();
  const auto route = [](const char *id) {
    return plainroot_toolkit_lua_route_definition_v1{
        sizeof(plainroot_toolkit_lua_route_definition_v1), id,
        static_cast<uint32_t>(std::char_traits<char>::length(id))};
  };
  const plainroot_toolkit_lua_route_definition_v1 routes[]{
      route("overview"), route("cpu"), route("memory"), route("network")};
  view_options.route_definitions = routes;
  view_options.route_definition_count = std::size(routes);
  plainroot_toolkit_lua_view *raw_view = nullptr;
  std::array<char, 512> error{};
  const auto view_path = source_view.path().string();
  const auto create_result = plainroot_toolkit_lua_view_create_v1(
      context.get(), root, view_path.c_str(), &view_options, &raw_view,
      error.data(), error.size());
  if (create_result != PLAINROOT_TOOLKIT_LUA_RESULT_OK || raw_view == nullptr) {
    std::fprintf(stderr, "System Monitor view reload: create result %u: %s\n",
                 static_cast<unsigned>(create_result), error.data());
    return false;
  }
  std::unique_ptr<plainroot_toolkit_lua_view, LuaViewDeleter> view(raw_view);

  uint32_t paused = 1;
  const bool initial_binding =
      plainroot_toolkit_lua_view_get_boolean_v1(
          view.get(), "sampling_paused", sizeof("sampling_paused") - 1,
          &paused, error.data(), error.size()) ==
          PLAINROOT_TOOLKIT_LUA_RESULT_OK &&
      paused == 0;
  const bool app_state_changed =
      initial_binding &&
      plainroot_toolkit_lua_view_set_boolean_v1(
          view.get(), "sampling_paused", sizeof("sampling_paused") - 1, 1,
          error.data(), error.size()) == PLAINROOT_TOOLKIT_LUA_RESULT_OK &&
      state.set_values(true, "wlan0");

  plainroot::system_monitor::History cpu_history;
  const bool history_ready = cpu_history.append(1'000'000'000ULL, 21.0) &&
      cpu_history.append(2'000'000'000ULL, 34.0) &&
      cpu_history.append(3'000'000'000ULL, 28.0);
  std::unique_ptr<plainroot_graph_lua_document, GraphDocumentDeleter>
      graph_document;
  plainroot_graph_lua_document *raw_document = nullptr;
  const auto graph_path = (data_dir / "cpu.graph.lua").string();
  const bool document_created =
      plainroot_graph_lua_document_create_v1(
          graph_path.c_str(), nullptr, &raw_document, error.data(),
          error.size()) == PLAINROOT_GRAPH_LUA_RESULT_OK &&
      raw_document != nullptr;
  graph_document.reset(raw_document);

  const auto history_samples = cpu_history.graph_samples();
  std::vector<plainroot_graph_lua_sample_v1> graph_samples;
  graph_samples.reserve(history_samples.size());
  for (const auto &sample : history_samples)
    graph_samples.push_back(
        {sample.x, sample.y, sample.datum_id, 1});
  const bool graph_source_ready = document_created &&
      plainroot_graph_lua_document_set_source_samples_v1(
          graph_document.get(), "monitor.cpu.percent", graph_samples.data(),
          graph_samples.size(), error.data(), error.size()) ==
          PLAINROOT_GRAPH_LUA_RESULT_OK;

  const auto create_graph_view = [&]() {
    plainroot_toolkit_graph_view_options_v1 options{};
    options.struct_size = sizeof(options);
    options.document = graph_document.get();
    static constexpr char name[] = "CPU usage history";
    static constexpr char description[] = "Live host-owned CPU history.";
    options.accessible_name_utf8 = name;
    options.accessible_name_length = sizeof(name) - 1;
    options.accessible_description_utf8 = description;
    options.accessible_description_length = sizeof(description) - 1;
    options.text_direction = PLAINROOT_UI_TEXT_LTR;
    options.minimum_width = 280.0F;
    options.minimum_height = 220.0F;
    plainroot_toolkit_graph_view *raw_graph = nullptr;
    const auto result = plainroot_toolkit_graph_view_create_v1(
        context.get(), &options, &raw_graph, error.data(), error.size());
    return result == PLAINROOT_TOOLKIT_GRAPH_VIEW_RESULT_OK ? raw_graph
                                                            : nullptr;
  };

  std::unique_ptr<plainroot_toolkit_graph_view, GraphViewDeleter> graph_view;
  auto *slot = plainroot_toolkit_lua_view_get_slot_v1(
      view.get(), "overview_cpu_graph", sizeof("overview_cpu_graph") - 1);
  graph_view.reset(create_graph_view());
  const bool graph_attached = slot != nullptr && graph_view != nullptr &&
      plainroot_ui_widget_add_child_v1(
          slot, plainroot_toolkit_graph_view_get_widget_v1(graph_view.get())) ==
          PLAINROOT_UI_RESULT_OK;

  const bool changed_document = graph_attached &&
      source_view.replace_message(
          "Select a chart point to inspect it.",
          "Reloaded graph summaries remain here.");
  graph_view.reset();
  const bool reloaded = changed_document &&
      plainroot_toolkit_lua_view_reload_v1(
          view.get(), error.data(), error.size()) ==
          PLAINROOT_TOOLKIT_LUA_RESULT_OK;

  const char *summary = nullptr;
  uint32_t summary_length = 0;
  const bool document_updated = reloaded &&
      plainroot_toolkit_lua_view_get_string_v1(
          view.get(), "graph_selection", sizeof("graph_selection") - 1,
          &summary, &summary_length, error.data(), error.size()) ==
          PLAINROOT_TOOLKIT_LUA_RESULT_OK &&
      summary != nullptr &&
      std::string_view(summary, summary_length) ==
          "Reloaded graph summaries remain here.";

  paused = 0;
  const bool state_preserved = document_updated &&
      plainroot_toolkit_lua_view_get_boolean_v1(
          view.get(), "sampling_paused", sizeof("sampling_paused") - 1,
          &paused, error.data(), error.size()) ==
          PLAINROOT_TOOLKIT_LUA_RESULT_OK &&
      paused == 1;
  bool stored_paused = false;
  std::string selected_interface;
  const bool selection_preserved = state_preserved &&
      state.read_values(&stored_paused, &selected_interface) && stored_paused &&
      selected_interface == "wlan0";

  plainroot_graph_lua_layer_v1 layer{};
  layer.struct_size = sizeof(layer);
  const bool history_preserved = selection_preserved && history_ready &&
      cpu_history.size() == 3 &&
      plainroot_graph_lua_document_layer_count_v1(graph_document.get()) == 1 &&
      plainroot_graph_lua_document_layer_v1(graph_document.get(), 0, &layer) ==
          PLAINROOT_GRAPH_LUA_RESULT_OK &&
      layer.sample_count == graph_samples.size() && layer.samples != nullptr &&
      layer.samples[2].datum_id == graph_samples[2].datum_id &&
      layer.samples[2].y == 28.0;

  slot = plainroot_toolkit_lua_view_get_slot_v1(
      view.get(), "overview_cpu_graph", sizeof("overview_cpu_graph") - 1);
  graph_view.reset(create_graph_view());
  const bool integration_restored = history_preserved && slot != nullptr &&
      graph_view != nullptr &&
      plainroot_ui_widget_add_child_v1(
          slot, plainroot_toolkit_graph_view_get_widget_v1(graph_view.get())) ==
          PLAINROOT_UI_RESULT_OK;

  return require(initial_binding, "reads the initial external pause value") &&
         require(app_state_changed,
                 "updates pause and selected-interface state in the host store") &&
         require(history_ready && graph_source_ready,
                 "publishes bounded CPU history to a host-owned graph document") &&
         require(changed_document && reloaded,
                 "loads the changed Overview Lua document") &&
         require(document_updated,
                 "uses the replacement document's clean default text") &&
         require(state_preserved && selection_preserved,
                 "preserves pause and selected interface across view reload") &&
         require(history_preserved,
                 "preserves CPU history and graph source across view reload") &&
         require(integration_restored,
                 "reattaches the graph widget to the replacement view slot");
}

}  // namespace

int main() {
  if (std::getenv("WAYLAND_DISPLAY") == nullptr ||
      std::getenv("XDG_RUNTIME_DIR") == nullptr) {
    std::puts("SKIP: view reload integration requires Wayland");
    return 77;
  }
  return test_host_state_and_graph_history_survive_view_reload()
             ? EXIT_SUCCESS
             : EXIT_FAILURE;
}
