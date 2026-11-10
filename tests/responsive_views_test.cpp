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
  float minimum_width;
  float minimum_height;
};

struct PageSpec {
  const char *id;
  const char *file;
  std::array<SlotSpec, 2> slots;
  size_t slot_count;
};

constexpr std::array<PageSpec, 4> kPages{{
    {"overview", "monitor.ui.lua",
     {{{"overview_cpu_graph", 280.0F, 220.0F},
       {"overview_memory_graph", 280.0F, 220.0F}}},
     2},
    {"cpu", "cpu.ui.lua", {{{"cpu_graph", 280.0F, 220.0F}, {nullptr, 0, 0}}},
     1},
    {"memory", "memory.ui.lua",
     {{{"memory_graph", 280.0F, 220.0F}, {nullptr, 0, 0}}}, 1},
    {"network", "network.ui.lua",
     {{{"network_interface_selector", 180.0F, 48.0F},
       {"network_graph", 280.0F, 220.0F}}},
     2},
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

void ignore_route(void *, const char *, uint32_t) {}

std::string path_for(const PageSpec &page,
                     const std::filesystem::path &data_directory,
                     const TemporaryOverview &temporary_overview) {
  if (std::string_view(page.id) == "overview")
    return temporary_overview.path().string();
  return (data_directory / page.file).string();
}

bool attach_slot_placeholders(plainroot_ui_context *context,
                              plainroot_toolkit_lua_view *view,
                              const PageSpec &page, std::string *error) {
  for (size_t index = 0; index < page.slot_count; ++index) {
    const auto &spec = page.slots[index];
    auto *slot = plainroot_toolkit_lua_view_get_slot_v1(
        view, spec.id, static_cast<uint32_t>(std::char_traits<char>::length(
                          spec.id)));
    if (slot == nullptr) {
      *error = std::string("missing native slot '") + spec.id + "'";
      return false;
    }
    auto *placeholder = plainroot_ui_box_create_v1(
        context, PLAINROOT_UI_AXIS_VERTICAL, 0.0F, 0.0F);
    if (placeholder == nullptr ||
        plainroot_ui_widget_set_minimum_size_v1(
            placeholder, spec.minimum_width, spec.minimum_height) !=
            PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_widget_add_child_v1(slot, placeholder) !=
            PLAINROOT_UI_RESULT_OK) {
      if (placeholder != nullptr)
        (void)plainroot_ui_widget_destroy_subtree_v1(placeholder);
      *error = std::string("unable to attach placeholder for '") + spec.id +
               "'";
      return false;
    }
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
      for (const auto font_size : font_sizes) {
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

        std::string error;
        if (!attach_slot_placeholders(context.get(), view.get(), page, &error))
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
          const plainroot_ui_widget *accessibility_root = nullptr;
          size_t visited = 0;
          if (plainroot_ui_context_get_accessibility_root_v1(
                  context.get(), &accessibility_root) !=
                  PLAINROOT_UI_RESULT_OK ||
              !inspect_horizontal_bounds(accessibility_root, viewport.width,
                                         profile, 0, &visited, &error) ||
              visited < 8) {
            return require(false,
                           error.empty()
                               ? std::string(page.id) +
                                     " exposes too few layout nodes"
                               : std::string(page.id) + ": " + error);
          }
        }
      }
    }
  }
  return true;
}

}  // namespace

int main() { return test_layout_profiles() ? EXIT_SUCCESS : EXIT_FAILURE; }
