#pragma once

#include <plainroot/toolkit_lua/toolkit_lua.h>

#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace plainroot::system_monitor {

bool resolve_bundle_file(const std::filesystem::path &root,
                         std::string_view relative_path,
                         std::filesystem::path *resolved_path);

class ApplicationManifest {
public:
  ApplicationManifest() = default;
  ~ApplicationManifest();

  ApplicationManifest(const ApplicationManifest &) = delete;
  ApplicationManifest &operator=(const ApplicationManifest &) = delete;

  bool load(const std::filesystem::path &bundle_root,
            plainroot_toolkit_lua_translate_fn translate,
            void *translate_user_data, std::string *error);

  bool validate_views(
      plainroot_ui_context *context,
      const plainroot_toolkit_lua_view_options_v1 &view_options,
      std::string *error) const;
  void configure_view_options(
      plainroot_toolkit_lua_view_options_v1 *view_options) const;

  const std::string &application_id() const { return application_id_; }
  const std::string &window_title() const { return window_title_; }
  const std::string &initial_route() const { return initial_route_; }
  const std::filesystem::path *view_path(std::string_view id) const;
  const std::string *route_view_id(std::string_view route_id) const;

private:
  void reset();

  plainroot_toolkit_lua_application_manifest *manifest_ = nullptr;
  std::string application_id_;
  std::string window_title_;
  std::string initial_route_;
  std::map<std::string, std::filesystem::path, std::less<>> view_paths_;
  std::map<std::string, std::string, std::less<>> route_views_;
  std::vector<plainroot_toolkit_lua_route_definition_v1> route_definitions_;
};

} // namespace plainroot::system_monitor
