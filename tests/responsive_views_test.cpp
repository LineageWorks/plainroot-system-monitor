#include <plainroot/graph_lua/graph_lua.h>
#include <plainroot/render/render.h>
#include <plainroot/render/text.h>
#include <plainroot/toolkit_graph/graph_view.h>
#include <plainroot/toolkit_lua/toolkit_lua.h>
#include <plainroot/ui/widgets.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#ifndef PLAINROOT_SYSTEM_MONITOR_TEST_DATA_DIR
#define PLAINROOT_SYSTEM_MONITOR_TEST_DATA_DIR "data"
#endif

namespace {

struct SlotSpec {
  const char *id;
  const char *graph_file;
  const char *title;
  const char *accessible_description;
  float minimum_width;
  float minimum_height;
};

struct PageSpec {
  const char *id;
  const char *file;
  std::array<SlotSpec, 3> slots;
  size_t slot_count;
};

constexpr std::array<PageSpec, 4> kPages{{
    {"overview", "monitor.ui.lua",
     {{{"overview_cpu_graph", "cpu.graph.lua", "CPU usage",
        "CPU utilization history", 280.0F, 236.0F},
       {"overview_memory_graph", "memory.graph.lua", "Memory usage",
        "Memory utilization history", 280.0F, 236.0F}}},
     2},
    {"cpu", "cpu.ui.lua",
     {{{"cpu_graph", "cpu.graph.lua", "CPU usage",
        "CPU utilization history", 280.0F, 236.0F},
       {nullptr, nullptr, nullptr, nullptr, 0, 0}}}, 1},
    {"memory", "memory.ui.lua",
     {{{"memory_graph", "memory.graph.lua", "Memory usage",
        "Memory utilization history", 280.0F, 236.0F},
       {nullptr, nullptr, nullptr, nullptr, 0, 0}}}, 1},
    {"network", "network.ui.lua",
     {{{"network_interface_selector", nullptr, nullptr, nullptr, 0.0F,
        0.0F},
       {"network_download_graph", "network-download.graph.lua",
        "Download rate", "Network download rate history", 280.0F,
        236.0F},
       {"network_upload_graph", "network-upload.graph.lua", "Upload rate",
        "Network upload rate history", 280.0F, 236.0F}}},
     3},
}};

constexpr std::array<const char *, 4> kRouteIds{
    "overview", "cpu", "memory", "network"};

bool require(bool condition, const std::string &message) {
  if (condition) return true;
  std::fprintf(stderr, "System Monitor responsive views: %s\n",
               message.c_str());
  return false;
}

std::vector<char> load_font() {
  std::vector<std::string> paths;
  if (const char *configured = std::getenv("PLAINROOT_UI_TEST_FONT"))
    paths.emplace_back(configured);
  paths.insert(paths.end(), {
      "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
      "/usr/share/fonts/TTF/DejaVuSans.ttf",
      "/usr/share/fonts/truetype/liberation2/LiberationSans-Regular.ttf",
  });
  for (const auto &path : paths) {
    std::ifstream input(path, std::ios::binary);
    if (input) {
      std::vector<char> bytes{std::istreambuf_iterator<char>(input),
                              std::istreambuf_iterator<char>()};
      if (!bytes.empty()) return bytes;
    }
  }
  return {};
}

class TemporaryOverview final {
 public:
  ~TemporaryOverview() {
    if (!directory_.empty()) {
      std::error_code error;
      std::filesystem::remove_all(directory_, error);
    }
  }

  bool create(const std::filesystem::path &source) {
    std::string pattern = "/tmp/plainroot-monitor-responsive-XXXXXX";
    std::vector<char> writable(pattern.begin(), pattern.end());
    writable.push_back('\0');
    char *created = ::mkdtemp(writable.data());
    if (created == nullptr) return false;
    directory_ = created;
    path_ = directory_ / "monitor.ui.lua";

    std::ifstream input(source, std::ios::binary);
    if (!input) return false;
    std::string document{std::istreambuf_iterator<char>(input),
                         std::istreambuf_iterator<char>()};
    constexpr std::string_view external_state =
        "state_key = \"monitor.sampling_paused\",";
    const auto position = document.find(external_state);
    if (position == std::string::npos) return false;
    document.erase(position, external_state.size());
    std::ofstream output(path_, std::ios::binary | std::ios::trunc);
    output.write(document.data(), static_cast<std::streamsize>(document.size()));
    return output.good();
  }

  const std::filesystem::path &path() const { return path_; }

 private:
  std::filesystem::path directory_;
  std::filesystem::path path_;
};

struct ContextDeleter {
  void operator()(plainroot_ui_context *context) const {
    plainroot_ui_context_destroy(context);
  }
};

struct ViewDeleter {
  void operator()(plainroot_toolkit_lua_view *view) const {
    if (view != nullptr)
      (void)plainroot_toolkit_lua_view_destroy_v1(view, nullptr, 0);
  }
};

struct WidgetDeleter {
  void operator()(plainroot_ui_widget *widget) const {
    if (widget != nullptr)
      (void)plainroot_ui_widget_destroy_subtree_v1(widget);
  }
};

struct TextContextDeleter {
  void operator()(plainroot_render_text_context *context) const {
    plainroot_render_text_context_destroy(context);
  }
};

struct CommandListDeleter {
  void operator()(plainroot_render_command_list_v2 *commands) const {
    plainroot_render_command_list_v2_destroy(commands);
  }
};

struct NativeGraphResources {
  ~NativeGraphResources() {
    for (auto *view : views)
      plainroot_toolkit_graph_view_destroy_v1(view);
    for (auto *document : documents)
      (void)plainroot_graph_lua_document_destroy_v1(document);
  }

  std::vector<plainroot_toolkit_graph_view *> views;
  std::vector<plainroot_graph_lua_document *> documents;
};

struct NetworkSelectorState {
  plainroot_ui_widget *dropdown = nullptr;
  plainroot_ui_widget *wireless_option = nullptr;
  plainroot_ui_widget *ethernet_option = nullptr;
  int32_t selected_value = -1;
  uint32_t change_count = 0;
};

void network_selector_changed(void *user_data,
                              plainroot_ui_widget *dropdown) {
  auto *state = static_cast<NetworkSelectorState *>(user_data);
  int32_t value = 0;
  uint32_t has_value = 0;
  if (state != nullptr && dropdown != nullptr &&
      plainroot_ui_dropdown_get_value_v1(dropdown, &value, &has_value) ==
          PLAINROOT_UI_RESULT_OK &&
      has_value != 0) {
    state->selected_value = value;
    ++state->change_count;
  }
}

bool populate_graph_document(plainroot_graph_lua_document *document,
                            std::string *error) {
  plainroot_graph_lua_axis_v1 x_axis{};
  x_axis.struct_size = sizeof(x_axis);
  plainroot_graph_lua_axis_v1 y_axis{};
  y_axis.struct_size = sizeof(y_axis);
  if (plainroot_graph_lua_document_axis_v1(
          document, PLAINROOT_TOOLKIT_GRAPH_VIEW_AXIS_X, &x_axis) !=
          PLAINROOT_GRAPH_LUA_RESULT_OK ||
      plainroot_graph_lua_document_axis_v1(
          document, PLAINROOT_TOOLKIT_GRAPH_VIEW_AXIS_Y, &y_axis) !=
          PLAINROOT_GRAPH_LUA_RESULT_OK) {
    *error = "unable to read graph axes";
    return false;
  }

  constexpr std::array<double, 3> fractions{0.2, 0.5, 0.8};
  for (size_t layer_index = 0;
       layer_index < plainroot_graph_lua_document_layer_count_v1(document);
       ++layer_index) {
    plainroot_graph_lua_layer_v1 layer{};
    layer.struct_size = sizeof(layer);
    if (plainroot_graph_lua_document_layer_v1(
            document, layer_index, &layer) != PLAINROOT_GRAPH_LUA_RESULT_OK ||
        layer.data_source_utf8 == nullptr || layer.data_source_length == 0) {
      *error = "unable to read graph layer";
      return false;
    }
    std::array<plainroot_graph_lua_sample_v1, fractions.size()> samples{};
    for (size_t sample_index = 0; sample_index < samples.size();
         ++sample_index) {
      samples[sample_index] = {
          x_axis.domain_min +
              (x_axis.domain_max - x_axis.domain_min) *
                  (static_cast<double>(sample_index) /
                   static_cast<double>(samples.size() - 1)),
          y_axis.domain_min +
              (y_axis.domain_max - y_axis.domain_min) *
                  (fractions[sample_index] + 0.02 * layer_index),
          static_cast<uint64_t>(layer_index * samples.size() + sample_index +
                                1),
          1};
    }
    std::array<char, 512> error_buffer{};
    if (plainroot_graph_lua_document_set_source_samples_v1(
            document, layer.data_source_utf8, samples.data(), samples.size(),
            error_buffer.data(), error_buffer.size()) !=
        PLAINROOT_GRAPH_LUA_RESULT_OK) {
      *error = std::string("unable to seed graph layer: ") +
               error_buffer.data();
      return false;
    }
  }
  return true;
}

void ignore_route(void *, const char *, uint32_t) {}

std::string path_for(const PageSpec &page,
                     const std::filesystem::path &data_directory,
                     const TemporaryOverview &temporary_overview) {
  if (std::string_view(page.id) == "overview")
    return temporary_overview.path().string();
  return (data_directory / page.file).string();
}

bool attach_graph_slot(plainroot_ui_context *context,
                       plainroot_ui_widget *slot, const SlotSpec &spec,
                       const std::filesystem::path &data_directory,
                       uint32_t direction, const char *language,
                       plainroot_render_text_context *text_context,
                       NativeGraphResources *resources, std::string *error) {
  std::array<char, 512> error_buffer{};
  plainroot_graph_lua_document *document = nullptr;
  const auto graph_path = (data_directory / spec.graph_file).string();
  if (plainroot_graph_lua_document_create_v1(
          graph_path.c_str(), nullptr, &document, error_buffer.data(),
          error_buffer.size()) != PLAINROOT_GRAPH_LUA_RESULT_OK ||
      document == nullptr) {
    *error = std::string("unable to load graph '") + spec.graph_file + "': " +
             error_buffer.data();
    return false;
  }
  resources->documents.push_back(document);
  if (!populate_graph_document(document, error))
    return false;

  plainroot_toolkit_graph_view_options_v1 graph_options{};
  graph_options.struct_size = sizeof(graph_options);
  graph_options.document = document;
  graph_options.text_context = text_context;
  graph_options.accessible_name_utf8 = spec.title;
  graph_options.accessible_name_length =
      std::char_traits<char>::length(spec.title);
  graph_options.accessible_description_utf8 = spec.accessible_description;
  graph_options.accessible_description_length =
      std::char_traits<char>::length(spec.accessible_description);
  graph_options.language_utf8 = language;
  graph_options.text_direction = direction;
  graph_options.minimum_width = spec.minimum_width;
  graph_options.minimum_height = spec.minimum_height;
  plainroot_toolkit_graph_view *graph = nullptr;
  if (plainroot_toolkit_graph_view_create_v1(
          context, &graph_options, &graph, error_buffer.data(),
          error_buffer.size()) != PLAINROOT_TOOLKIT_GRAPH_VIEW_RESULT_OK ||
      graph == nullptr) {
    *error = std::string("unable to create graph '") + spec.id + "': " +
             error_buffer.data();
    return false;
  }
  resources->views.push_back(graph);

  auto *card = plainroot_ui_card_create_v1(
      context, PLAINROOT_UI_CARD_FILLED, 1.0F);
  auto *card_content = plainroot_ui_box_create_v1(
      context, PLAINROOT_UI_AXIS_VERTICAL, 12.0F, 1.0F);
  auto *title = plainroot_ui_label_create_v1(
      context, spec.title,
      static_cast<uint32_t>(std::char_traits<char>::length(spec.title)),
      PLAINROOT_UI_COLOR_ON_SURFACE_V3, 0.0F);
  if (title != nullptr)
    (void)plainroot_ui_label_set_typography_v1(
        title, PLAINROOT_UI_LABEL_TITLE_MEDIUM);
  auto *graph_widget = plainroot_toolkit_graph_view_get_widget_v1(graph);
  if (card == nullptr || card_content == nullptr || title == nullptr ||
      graph_widget == nullptr ||
      plainroot_ui_widget_add_child_v1(slot, card) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_add_child_v1(card, card_content) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_add_child_v1(card_content, title) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_add_child_v1(card_content, graph_widget) !=
          PLAINROOT_UI_RESULT_OK) {
    *error = std::string("unable to compose graph card for '") + spec.id +
             "'";
    return false;
  }
  return true;
}

bool attach_network_selector(plainroot_ui_context *context,
                             plainroot_ui_widget *slot,
                             NetworkSelectorState *state) {
  constexpr char placeholder[] = "Automatic";
  constexpr char wireless_name[] = "wlan0";
  constexpr char ethernet_name[] = "enp1s0";
  constexpr char accessible_name[] = "Network interface";
  auto *dropdown = plainroot_ui_dropdown_create_v1(
      context, placeholder, sizeof(placeholder) - 1, 1.0F,
      network_selector_changed, state);
  auto *automatic = plainroot_ui_list_box_option_create_v1(
      context, placeholder, sizeof(placeholder) - 1, 0, 0.0F);
  auto *wireless = plainroot_ui_list_box_option_create_v1(
      context, wireless_name, sizeof(wireless_name) - 1, 1, 0.0F);
  auto *ethernet = plainroot_ui_list_box_option_create_v1(
      context, ethernet_name, sizeof(ethernet_name) - 1, 2, 0.0F);
  if (state == nullptr || dropdown == nullptr || automatic == nullptr ||
      wireless == nullptr || ethernet == nullptr ||
      plainroot_ui_widget_set_accessible_name_v1(
          dropdown, accessible_name, sizeof(accessible_name) - 1) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_add_child_v1(slot, dropdown) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_add_child_v1(dropdown, automatic) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_add_child_v1(dropdown, wireless) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_add_child_v1(dropdown, ethernet) !=
          PLAINROOT_UI_RESULT_OK)
    return false;
  state->dropdown = dropdown;
  state->wireless_option = wireless;
  state->ethernet_option = ethernet;
  if (plainroot_ui_dropdown_set_value_v1(dropdown, 0) !=
      PLAINROOT_UI_RESULT_OK)
    return false;
  return true;
}

bool attach_page_slots(plainroot_ui_context *context,
                       plainroot_toolkit_lua_view *view,
                       const PageSpec &page,
                       const std::filesystem::path &data_directory,
                       uint32_t direction, const char *language,
                       plainroot_render_text_context *text_context,
                       NativeGraphResources *resources,
                       NetworkSelectorState *selector_state,
                       std::string *error) {
  for (size_t index = 0; index < page.slot_count; ++index) {
    const auto &spec = page.slots[index];
    auto *slot = plainroot_toolkit_lua_view_get_slot_v1(
        view, spec.id, static_cast<uint32_t>(std::char_traits<char>::length(
                          spec.id)));
    if (slot == nullptr) {
      *error = std::string("missing native slot '") + spec.id + "'";
      return false;
    }
    const bool attached = spec.graph_file == nullptr
        ? attach_network_selector(context, slot, selector_state)
        : attach_graph_slot(context, slot, spec, data_directory, direction,
                            language, text_context, resources, error);
    if (!attached) {
      if (error->empty())
        *error = std::string("unable to attach native widget for '") +
                 spec.id + "'";
      return false;
    }
  }
  return true;
}

plainroot_ui_event_v1 make_event(uint32_t type, uint32_t key = 0,
                                 float x = 0.0F, float y = 0.0F) {
  plainroot_ui_event_v1 event{};
  event.struct_size = sizeof(event);
  event.type = type;
  event.key = key;
  event.x = x;
  event.y = y;
  return event;
}

bool dispatch_click(plainroot_ui_context *context,
                    const plainroot_ui_rect_v1 &bounds) {
  if (bounds.width <= 0.0F || bounds.height <= 0.0F) return false;
  const float x = bounds.x + bounds.width * 0.5F;
  const float y = bounds.y + bounds.height * 0.5F;
  auto down = make_event(PLAINROOT_UI_EVENT_POINTER_DOWN, 0, x, y);
  auto up = make_event(PLAINROOT_UI_EVENT_POINTER_UP, 0, x, y);
  return plainroot_ui_context_handle_event_v1(context, &down) ==
             PLAINROOT_UI_RESULT_OK &&
         plainroot_ui_context_handle_event_v1(context, &up) ==
             PLAINROOT_UI_RESULT_OK;
}

void collect_focused_widgets(const plainroot_ui_widget *widget,
                             std::string *focused, size_t depth = 0) {
  if (widget == nullptr || focused == nullptr || depth > 64) return;
  plainroot_ui_accessibility_info_v1 info{};
  info.struct_size = sizeof(info);
  if (plainroot_ui_widget_accessibility_v1(widget, &info) ==
          PLAINROOT_UI_RESULT_OK &&
      (info.state & PLAINROOT_UI_WIDGET_STATE_FOCUSED) != 0) {
    if (!focused->empty()) focused->append(", ");
    if (info.name_utf8 != nullptr && info.name_length != 0)
      focused->append(info.name_utf8, info.name_length);
    else
      focused->append("role=").append(std::to_string(info.role));
  }
  size_t count = 0;
  if (plainroot_ui_widget_accessibility_child_count_v1(widget, &count) !=
      PLAINROOT_UI_RESULT_OK)
    return;
  for (size_t index = 0; index < count; ++index) {
    const plainroot_ui_widget *child = nullptr;
    if (plainroot_ui_widget_accessibility_child_at_v1(widget, index, &child) ==
        PLAINROOT_UI_RESULT_OK)
      collect_focused_widgets(child, focused, depth + 1);
  }
}

bool test_network_selector_interaction(plainroot_ui_context *context,
                                       NetworkSelectorState *state,
                                       float width, float height,
                                       std::string_view direction,
                                       std::string *error) {
  if (context == nullptr || state == nullptr || state->dropdown == nullptr ||
      state->wireless_option == nullptr || state->ethernet_option == nullptr ||
      error == nullptr)
    return false;
  plainroot_ui_rect_v1 bounds{};
  bounds.struct_size = sizeof(bounds);
  bounds.width = width;
  bounds.height = height;
  if (plainroot_ui_context_layout_v1(context, &bounds) !=
      PLAINROOT_UI_RESULT_OK)
    return require(false, "lays out Network before interaction");

  state->change_count = 0;
  plainroot_ui_accessibility_info_v1 accessibility{};
  accessibility.struct_size = sizeof(accessibility);
  bool selector_focused = false;
  for (size_t attempt = 0; attempt < 8 && !selector_focused; ++attempt) {
    auto tab = make_event(PLAINROOT_UI_EVENT_KEY_DOWN, PLAINROOT_UI_KEY_TAB);
    auto tab_up = make_event(PLAINROOT_UI_EVENT_KEY_UP, PLAINROOT_UI_KEY_TAB);
    if (plainroot_ui_context_handle_event_v1(context, &tab) !=
            PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_context_handle_event_v1(context, &tab_up) !=
            PLAINROOT_UI_RESULT_OK)
      return require(false, "dispatches Tab through Network focus order");
    accessibility = {};
    accessibility.struct_size = sizeof(accessibility);
    selector_focused =
        plainroot_ui_widget_accessibility_v1(state->dropdown, &accessibility) ==
            PLAINROOT_UI_RESULT_OK &&
        (accessibility.state & PLAINROOT_UI_WIDGET_STATE_FOCUSED) != 0;
  }
  if (!selector_focused) {
    const plainroot_ui_widget *accessibility_root = nullptr;
    std::string focused;
    if (plainroot_ui_context_get_accessibility_root_v1(context,
                                                       &accessibility_root) ==
        PLAINROOT_UI_RESULT_OK)
      collect_focused_widgets(accessibility_root, &focused);
    *error = std::string(direction) +
             " Network selector is not keyboard focused; focused widget(s): " +
             (focused.empty() ? "none" : focused);
    return false;
  }

  auto enter = make_event(PLAINROOT_UI_EVENT_KEY_DOWN,
                          PLAINROOT_UI_KEY_ENTER);
  auto down = make_event(PLAINROOT_UI_EVENT_KEY_DOWN, PLAINROOT_UI_KEY_DOWN);
  if (plainroot_ui_context_handle_event_v1(context, &enter) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_context_handle_event_v1(context, &down) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_context_handle_event_v1(context, &enter) !=
          PLAINROOT_UI_RESULT_OK ||
      state->selected_value != 1 || state->change_count != 1) {
    *error = std::string(direction) +
             " keyboard selection did not update wlan0";
    return false;
  }

  if (plainroot_ui_dropdown_set_value_v1(state->dropdown, 0) !=
      PLAINROOT_UI_RESULT_OK)
    return require(false, "resets the selector before pointer interaction");
  state->change_count = 0;
  plainroot_ui_rect_v1 dropdown_bounds{};
  dropdown_bounds.struct_size = sizeof(dropdown_bounds);
  plainroot_ui_rect_v1 option_bounds{};
  option_bounds.struct_size = sizeof(option_bounds);
  if (plainroot_ui_widget_bounds_v1(state->dropdown, &dropdown_bounds) !=
          PLAINROOT_UI_RESULT_OK ||
      !dispatch_click(context, dropdown_bounds) ||
      plainroot_ui_context_layout_v1(context, &bounds) !=
          PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_bounds_v1(state->ethernet_option, &option_bounds) !=
          PLAINROOT_UI_RESULT_OK ||
      !dispatch_click(context, option_bounds) || state->selected_value != 2 ||
      state->change_count != 1) {
    *error = std::string(direction) +
             " pointer selection did not update enp1s0";
    return false;
  }
  uint32_t is_open = 1;
  if (plainroot_ui_dropdown_get_open_v1(state->dropdown, &is_open) !=
          PLAINROOT_UI_RESULT_OK ||
      is_open != 0) {
    *error = std::string(direction) +
             " pointer selection left the Network menu open";
    return false;
  }
  return true;
}

bool inspect_horizontal_bounds(const plainroot_ui_widget *widget,
                               float viewport_width, std::string_view profile,
                               size_t depth, size_t *visited,
                               std::string *error) {
  if (widget == nullptr || visited == nullptr || error == nullptr || depth > 64)
    return false;
  plainroot_ui_rect_v1 bounds{};
  bounds.struct_size = sizeof(bounds);
  if (plainroot_ui_widget_bounds_v1(widget, &bounds) !=
          PLAINROOT_UI_RESULT_OK ||
      !std::isfinite(bounds.x) || !std::isfinite(bounds.width) ||
      bounds.width < 0.0F || bounds.x < -1.0F ||
      bounds.x + bounds.width > viewport_width + 1.0F) {
    char message[192]{};
    std::snprintf(message, sizeof(message),
                  "%.*s has horizontal bounds %.1f..%.1f outside %.1f",
                  static_cast<int>(profile.size()), profile.data(), bounds.x,
                  bounds.x + bounds.width, viewport_width);
    *error = message;
    return false;
  }
  ++*visited;
  size_t child_count = 0;
  if (plainroot_ui_widget_accessibility_child_count_v1(widget, &child_count) !=
      PLAINROOT_UI_RESULT_OK) {
    *error = "could not enumerate accessible layout children";
    return false;
  }
  for (size_t index = 0; index < child_count; ++index) {
    const plainroot_ui_widget *child = nullptr;
    if (plainroot_ui_widget_accessibility_child_at_v1(widget, index, &child) !=
            PLAINROOT_UI_RESULT_OK ||
        !inspect_horizontal_bounds(child, viewport_width, profile, depth + 1,
                                   visited, error))
      return false;
  }
  return true;
}

bool inspect_horizontal_text_clipping(plainroot_ui_context *context,
                                      float viewport_width,
                                      std::string_view profile,
                                      float *first_font_size,
                                      std::string *error) {
  if (context == nullptr || error == nullptr) return false;
  std::unique_ptr<plainroot_render_command_list_v2, CommandListDeleter>
      commands(plainroot_render_command_list_v2_create());
  if (commands == nullptr ||
      plainroot_ui_context_emit_v1(context, commands.get()) !=
          PLAINROOT_UI_RESULT_OK) {
    *error = "emits UI commands for text bounds";
    return false;
  }

  size_t text_layout_count = 0;
  for (size_t index = 0;
       index < plainroot_render_command_list_v2_count(commands.get());
       ++index) {
    plainroot_render_command_v2 command{};
    command.struct_size = sizeof(command);
    if (plainroot_render_command_list_v2_get(commands.get(), index, &command) !=
        1 || command.base.type != PLAINROOT_RENDER_COMMAND_TEXT_LAYOUT)
      continue;
    if (command.layout == nullptr) {
      *error = std::string(profile) + " emits a text command without a layout";
      return false;
    }
    plainroot_render_text_metrics_v1 metrics{};
    metrics.struct_size = sizeof(metrics);
    if (plainroot_render_text_layout_metrics_v1(command.layout, &metrics) == 0 ||
        !std::isfinite(metrics.font_size) || metrics.font_size <= 0.0F ||
        !std::isfinite(metrics.ink_x) || !std::isfinite(metrics.ink_width) ||
        metrics.ink_width < 0.0F) {
      *error = std::string(profile) + " emits invalid text ink metrics";
      return false;
    }
    if (text_layout_count == 0 && first_font_size != nullptr)
      *first_font_size = metrics.font_size;
    ++text_layout_count;
    if (metrics.ink_width == 0.0F) continue;

    float clip_left = 0.0F;
    float clip_right = viewport_width;
    if (command.base.has_clip != 0) {
      if (!std::isfinite(command.base.clip_x) ||
          !std::isfinite(command.base.clip_width) ||
          command.base.clip_width < 0.0F) {
        *error = std::string(profile) + " emits invalid text clipping bounds";
        return false;
      }
      clip_left = std::max(clip_left, command.base.clip_x);
      clip_right = std::min(clip_right,
                            command.base.clip_x + command.base.clip_width);
    }
    const float ink_left = command.base.x + metrics.ink_x;
    const float ink_right = ink_left + metrics.ink_width;
    if (!std::isfinite(ink_left) || !std::isfinite(ink_right) ||
        clip_left > clip_right || ink_left < clip_left - 1.0F ||
        ink_right > clip_right + 1.0F) {
      char message[224]{};
      std::snprintf(message, sizeof(message),
                    "%.*s text ink %.1f..%.1f exceeds horizontal clip %.1f..%.1f",
                    static_cast<int>(profile.size()), profile.data(), ink_left,
                    ink_right, clip_left, clip_right);
      *error = message;
      return false;
    }
  }
  if (text_layout_count == 0) {
    *error = std::string(profile) + " emits no text layouts";
    return false;
  }
  return true;
}

bool inspect_rendered_text(plainroot_ui_context *context,
                           std::string_view expected,
                           std::string_view profile, std::string *error) {
  if (context == nullptr || error == nullptr) return false;
  std::unique_ptr<plainroot_render_command_list_v2, CommandListDeleter>
      commands(plainroot_render_command_list_v2_create());
  if (commands == nullptr ||
      plainroot_ui_context_emit_v1(context, commands.get()) !=
          PLAINROOT_UI_RESULT_OK) {
    *error = std::string(profile) + " could not emit UI text for verification";
    return false;
  }

  for (size_t index = 0;
       index < plainroot_render_command_list_v2_count(commands.get());
       ++index) {
    plainroot_render_command_v2 command{};
    command.struct_size = sizeof(command);
    if (plainroot_render_command_list_v2_get(commands.get(), index, &command) !=
            1 ||
        command.base.type != PLAINROOT_RENDER_COMMAND_TEXT_LAYOUT ||
        command.layout == nullptr)
      continue;
    uint32_t length = 0;
    const char *text = plainroot_render_text_layout_utf8(command.layout,
                                                         &length);
    if (text != nullptr && std::string_view(text, length) == expected)
      return true;
  }

  *error = std::string(profile) + " truncates network detail '" +
           std::string(expected) + "'";
  return false;
}

bool test_layout_profiles() {
  const std::filesystem::path data_directory =
      PLAINROOT_SYSTEM_MONITOR_TEST_DATA_DIR;
  TemporaryOverview temporary_overview;
  if (!require(temporary_overview.create(data_directory / "monitor.ui.lua"),
               "creates a local-state copy of the Overview view"))
    return false;
  const auto font = load_font();
  if (!require(!font.empty(), "loads a font for the view layouts"))
    return false;
  plainroot_render_text_context_options_v1 text_options{};
  text_options.struct_size = sizeof(text_options);
  text_options.font_data = font.data();
  text_options.font_data_size = font.size();
  std::unique_ptr<plainroot_render_text_context, TextContextDeleter>
      text_context(plainroot_render_text_context_create_v1(&text_options));
  if (!require(text_context != nullptr,
               "creates a graph text context for axis labels"))
    return false;

  constexpr std::array<float, 3> font_sizes{16.0F, 20.0F, 24.0F};
  constexpr std::array<uint32_t, 2> directions{
      PLAINROOT_UI_TEXT_LTR, PLAINROOT_UI_TEXT_RTL};
  struct Viewport {
    float width;
    float height;
    const char *name;
  };
  constexpr std::array<Viewport, 3> viewports{{
      {390.0F, 844.0F, "phone"},
      {768.0F, 1024.0F, "tablet"},
      {1366.0F, 768.0F, "laptop"},
  }};

  std::array<plainroot_toolkit_lua_route_definition_v1, kRouteIds.size()>
      routes{};
  for (size_t index = 0; index < kRouteIds.size(); ++index) {
    routes[index] = {
        sizeof(plainroot_toolkit_lua_route_definition_v1), kRouteIds[index],
        static_cast<uint32_t>(
            std::char_traits<char>::length(kRouteIds[index]))};
  }

  for (const auto &page : kPages) {
    for (const auto direction : directions) {
      std::array<float, font_sizes.size()> network_heading_font_sizes{};
      for (size_t font_index = 0; font_index < font_sizes.size(); ++font_index) {
        const auto font_size = font_sizes[font_index];
        plainroot_ui_theme_v1 theme{};
        theme.struct_size = sizeof(theme);
        if (plainroot_ui_theme_default_v1(PLAINROOT_UI_THEME_LIGHT, &theme) !=
            PLAINROOT_UI_RESULT_OK)
          return require(false, "creates a default theme");
        theme.font_size = font_size;

        plainroot_ui_context_options_v1 context_options{};
        context_options.struct_size = sizeof(context_options);
        context_options.theme = &theme;
        context_options.font_data = font.data();
        context_options.font_data_size = font.size();
        context_options.text_direction = direction;
        context_options.language = direction == PLAINROOT_UI_TEXT_RTL ? "ar"
                                                                      : "en";
        std::unique_ptr<plainroot_ui_context, ContextDeleter> context(
            plainroot_ui_context_create_v1(&context_options));
        if (!require(context != nullptr,
                     std::string("creates UI context for ") + page.id))
          return false;

        auto *root = plainroot_ui_box_create_v1(
            context.get(), PLAINROOT_UI_AXIS_VERTICAL, 0.0F, 1.0F);
        if (!require(root != nullptr,
                     std::string("creates root for ") + page.id))
          return false;
        std::unique_ptr<plainroot_ui_widget, WidgetDeleter> root_owner(root);
        if (!require(plainroot_ui_context_set_root_v1(context.get(), root) ==
                         PLAINROOT_UI_RESULT_OK,
                     std::string("sets root for ") + page.id))
          return false;

        plainroot_toolkit_lua_view_options_v1 view_options{};
        view_options.struct_size = sizeof(view_options);
        view_options.route = ignore_route;
        view_options.route_definitions = routes.data();
        view_options.route_definition_count =
            static_cast<uint32_t>(routes.size());
        plainroot_toolkit_lua_view *raw_view = nullptr;
        std::array<char, 512> error_buffer{};
        const auto source_path = path_for(page, data_directory,
                                          temporary_overview);
        const auto create_result = plainroot_toolkit_lua_view_create_v1(
            context.get(), root, source_path.c_str(), &view_options, &raw_view,
            error_buffer.data(), error_buffer.size());
        if (create_result != PLAINROOT_TOOLKIT_LUA_RESULT_OK ||
            raw_view == nullptr) {
          return require(false, std::string("loads ") + page.id + ": " +
                                     error_buffer.data());
        }
        std::unique_ptr<plainroot_toolkit_lua_view, ViewDeleter> view(raw_view);
        constexpr std::array<const char *, 3> network_detail_bindings{
            "network_interface_detail", "network_receive_detail",
            "network_send_detail"};
        constexpr std::array<const char *, 3> network_detail_values{
            "Interface: wlan0", "Receive: 123.4 MiB/s", "Send: 56.7 KiB/s"};
        if (std::string_view(page.id) == "network") {
          for (size_t index = 0; index < network_detail_bindings.size();
               ++index) {
            const auto result = plainroot_toolkit_lua_view_set_string_v1(
                view.get(), network_detail_bindings[index],
                static_cast<uint32_t>(std::char_traits<char>::length(
                    network_detail_bindings[index])),
                network_detail_values[index],
                static_cast<uint32_t>(std::char_traits<char>::length(
                    network_detail_values[index])),
                error_buffer.data(), error_buffer.size());
            if (result != PLAINROOT_TOOLKIT_LUA_RESULT_OK)
              return require(false,
                             std::string("sets network detail binding ") +
                                 network_detail_bindings[index] + ": " +
                                 error_buffer.data());
          }
        }

        NativeGraphResources graph_resources;
        NetworkSelectorState selector_state;
        std::string error;
        const char *language = direction == PLAINROOT_UI_TEXT_RTL ? "ar" : "en";
        if (!attach_page_slots(context.get(), view.get(), page,
                               data_directory, direction, language,
                               text_context.get(), &graph_resources,
                               &selector_state, &error))
          return require(false, std::string(page.id) + ": " + error);

        for (const auto &viewport : viewports) {
          plainroot_ui_rect_v1 bounds{};
          bounds.struct_size = sizeof(bounds);
          bounds.width = viewport.width;
          bounds.height = viewport.height;
          if (plainroot_ui_context_layout_v1(context.get(), &bounds) !=
              PLAINROOT_UI_RESULT_OK)
            return require(false, std::string("lays out ") + page.id +
                                      " at " + viewport.name);

          const auto direction_name = direction == PLAINROOT_UI_TEXT_RTL
                                          ? "rtl"
                                          : "ltr";
          char profile[192]{};
          std::snprintf(profile, sizeof(profile), "%s %s font-size=%g",
                        viewport.name, direction_name, font_size);
          if (std::string_view(page.id) == "network") {
            for (const char *expected : network_detail_values) {
              if (!inspect_rendered_text(context.get(), expected, profile,
                                         &error))
                return require(false, error);
            }
          }
          const plainroot_ui_widget *accessibility_root = nullptr;
          size_t visited = 0;
          if (plainroot_ui_context_get_accessibility_root_v1(
                  context.get(), &accessibility_root) !=
                  PLAINROOT_UI_RESULT_OK ||
              !inspect_horizontal_bounds(accessibility_root, viewport.width,
                                         profile, 0, &visited, &error) ||
              visited < 8 ||
              !inspect_horizontal_text_clipping(
                  context.get(), viewport.width, profile,
                  std::string_view(page.id) == "network" &&
                          std::string_view(viewport.name) == "phone"
                      ? &network_heading_font_sizes[font_index]
                      : nullptr,
                  &error)) {
            return require(false,
                           error.empty()
                               ? std::string(page.id) +
                                     " exposes too few layout nodes"
                               : std::string(page.id) + ": " + error);
          }
          if (std::string_view(page.id) == "network" &&
              std::string_view(viewport.name) == "phone" &&
              (font_size == font_sizes.front() ||
               font_size == font_sizes.back()) &&
              !test_network_selector_interaction(
                  context.get(), &selector_state, viewport.width,
                  viewport.height,
                  direction == PLAINROOT_UI_TEXT_RTL ? "RTL" : "LTR",
                  &error))
            return require(false, error);
        }
      }
      if (std::string_view(page.id) == "network" &&
          !require(network_heading_font_sizes[0] <
                       network_heading_font_sizes[1] &&
                       network_heading_font_sizes[1] <
                           network_heading_font_sizes[2],
                   direction == PLAINROOT_UI_TEXT_RTL
                       ? "RTL Network text scales with the selected text size"
                       : "LTR Network text scales with the selected text size"))
        return false;
    }
  }
  return true;
}

}  // namespace

int main() { return test_layout_profiles() ? EXIT_SUCCESS : EXIT_FAILURE; }
