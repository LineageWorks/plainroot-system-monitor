#include "application_manifest.hpp"

#include <array>
#include <system_error>

namespace plainroot::system_monitor {
namespace {

constexpr std::size_t kMaximumPathBytes = 4096;

bool within_root(const std::filesystem::path &root,
                 const std::filesystem::path &candidate) {
  const auto relative = candidate.lexically_relative(root);
  if (relative.empty() || relative.is_absolute())
    return false;
  const auto first = relative.begin();
  return first != relative.end() && *first != "..";
}

void set_error(std::string *error, std::string_view message) {
  if (error != nullptr)
    error->assign(message);
}

} // namespace

bool resolve_bundle_file(const std::filesystem::path &root,
                         std::string_view relative_path,
                         std::filesystem::path *resolved_path) {
  if (resolved_path == nullptr || relative_path.empty() ||
      relative_path.size() > kMaximumPathBytes ||
      relative_path.find('\0') != std::string_view::npos)
    return false;

  std::error_code filesystem_error;
  const auto canonical_root = std::filesystem::canonical(root, filesystem_error);
  if (filesystem_error || !std::filesystem::is_directory(canonical_root,
                                                           filesystem_error) ||
      filesystem_error)
    return false;

  const std::filesystem::path relative{std::string(relative_path)};
  if (relative.is_absolute() || relative.has_root_name() ||
      relative.has_root_directory())
    return false;

  filesystem_error.clear();
  const auto candidate =
      std::filesystem::canonical(canonical_root / relative, filesystem_error);
  if (filesystem_error || !within_root(canonical_root, candidate))
    return false;
  filesystem_error.clear();
  if (!std::filesystem::is_regular_file(candidate, filesystem_error) ||
      filesystem_error)
    return false;

  *resolved_path = candidate;
  return true;
}

ApplicationManifest::~ApplicationManifest() { reset(); }

void ApplicationManifest::reset() {
  if (manifest_ != nullptr) {
    plainroot_toolkit_lua_application_manifest_release_v1(manifest_);
    manifest_ = nullptr;
  }
  application_id_.clear();
  window_title_.clear();
  initial_route_.clear();
  view_paths_.clear();
  route_views_.clear();
  route_definitions_.clear();
}

bool ApplicationManifest::load(
    const std::filesystem::path &bundle_root,
    plainroot_toolkit_lua_translate_fn translate, void *translate_user_data,
    std::string *error) {
  reset();
  set_error(error, {});

  std::filesystem::path manifest_path;
  if (!resolve_bundle_file(bundle_root, "application.lua", &manifest_path)) {
    set_error(error, "unable to resolve application.lua inside the app bundle");
    return false;
  }

  plainroot_toolkit_lua_application_manifest_options_v1 options{};
  options.struct_size = sizeof(options);
  options.translate = translate;
  options.user_data = translate_user_data;
  std::array<char, 1024> diagnostic{};
  if (plainroot_toolkit_lua_application_manifest_load_v1(
          manifest_path.c_str(), &options, &manifest_, diagnostic.data(),
          diagnostic.size()) != PLAINROOT_TOOLKIT_LUA_RESULT_OK) {
    set_error(error, diagnostic[0] == '\0' ? "invalid application manifest"
                                           : diagnostic.data());
    reset();
    return false;
  }

  plainroot_toolkit_lua_manifest_identity_v1 identity{};
  identity.struct_size = sizeof(identity);
  plainroot_toolkit_lua_manifest_window_v1 window{};
  window.struct_size = sizeof(window);
  if (plainroot_toolkit_lua_application_manifest_get_identity_v1(
          manifest_, &identity) != PLAINROOT_TOOLKIT_LUA_RESULT_OK ||
      plainroot_toolkit_lua_application_manifest_window_count_v1(manifest_) !=
          1 ||
      plainroot_toolkit_lua_application_manifest_get_window_v1(
          manifest_, 0, &window) != PLAINROOT_TOOLKIT_LUA_RESULT_OK ||
      identity.id_utf8 == nullptr || identity.id_length == 0 ||
      window.title_utf8 == nullptr || window.title_length == 0 ||
      window.initial_route_utf8 == nullptr ||
      window.initial_route_length == 0) {
    set_error(error, "manifest must define an app identity and one window");
    reset();
    return false;
  }
  application_id_.assign(identity.id_utf8, identity.id_length);
  window_title_.assign(window.title_utf8, window.title_length);
  initial_route_.assign(window.initial_route_utf8,
                        window.initial_route_length);

  const auto resource_count =
      plainroot_toolkit_lua_application_manifest_resource_count_v1(manifest_);
  if (resource_count == 0) {
    set_error(error, "manifest must declare at least one Lua view");
    reset();
    return false;
  }
  for (uint32_t index = 0; index < resource_count; ++index) {
    plainroot_toolkit_lua_manifest_resource_v1 resource{};
    resource.struct_size = sizeof(resource);
    if (plainroot_toolkit_lua_application_manifest_get_resource_v1(
            manifest_, index, &resource) !=
            PLAINROOT_TOOLKIT_LUA_RESULT_OK ||
        resource.resource_type !=
            PLAINROOT_TOOLKIT_LUA_MANIFEST_RESOURCE_VIEW ||
        resource.id_utf8 == nullptr || resource.id_length == 0 ||
        resource.path_utf8 == nullptr || resource.path_length == 0) {
      set_error(error, "manifest contains an invalid view resource");
      reset();
      return false;
    }
    const std::string id(resource.id_utf8, resource.id_length);
    std::filesystem::path resolved;
    if (!resolve_bundle_file(
            bundle_root,
            std::string_view(resource.path_utf8, resource.path_length),
            &resolved) ||
        !view_paths_.emplace(id, std::move(resolved)).second) {
      set_error(error, "manifest view path is invalid or outside the app bundle");
      reset();
      return false;
    }
  }

  const auto route_count =
      plainroot_toolkit_lua_application_manifest_route_count_v1(manifest_);
  if (route_count == 0) {
    set_error(error, "manifest must declare at least one route");
    reset();
    return false;
  }
  route_definitions_.reserve(route_count);
  for (uint32_t index = 0; index < route_count; ++index) {
    plainroot_toolkit_lua_manifest_route_v1 route{};
    route.struct_size = sizeof(route);
    if (plainroot_toolkit_lua_application_manifest_get_route_v1(
            manifest_, index, &route) != PLAINROOT_TOOLKIT_LUA_RESULT_OK ||
        route.id_utf8 == nullptr || route.id_length == 0) {
      set_error(error, "manifest contains an invalid route");
      reset();
      return false;
    }
    plainroot_toolkit_lua_route_definition_v1 definition{};
    definition.struct_size = sizeof(definition);
    definition.route_id_utf8 = route.id_utf8;
    definition.route_id_length = route.id_length;
    route_definitions_.push_back(definition);
    if (route.view_resource_id_utf8 == nullptr ||
        route.view_resource_id_length == 0 ||
        !route_views_
             .emplace(std::string(route.id_utf8, route.id_length),
                      std::string(route.view_resource_id_utf8,
                                  route.view_resource_id_length))
             .second) {
      set_error(error, "manifest contains an invalid or duplicate route");
      reset();
      return false;
    }
  }
  return true;
}

bool ApplicationManifest::validate_views(
    plainroot_ui_context *context,
    const plainroot_toolkit_lua_view_options_v1 &view_options,
    std::string *error) const {
  set_error(error, {});
  if (manifest_ == nullptr || context == nullptr) {
    set_error(error, "application manifest and UI context are required");
    return false;
  }

  auto options = view_options;
  configure_view_options(&options);

  const auto count =
      plainroot_toolkit_lua_application_manifest_resource_count_v1(manifest_);
  std::vector<plainroot_toolkit_lua_manifest_view_source_v1> sources;
  sources.reserve(count);
  for (uint32_t index = 0; index < count; ++index) {
    plainroot_toolkit_lua_manifest_resource_v1 resource{};
    resource.struct_size = sizeof(resource);
    if (plainroot_toolkit_lua_application_manifest_get_resource_v1(
            manifest_, index, &resource) !=
            PLAINROOT_TOOLKIT_LUA_RESULT_OK ||
        resource.id_utf8 == nullptr) {
      set_error(error, "unable to read a manifest view resource");
      return false;
    }
    const std::string_view id(resource.id_utf8, resource.id_length);
    const auto path = view_paths_.find(id);
    if (path == view_paths_.end()) {
      set_error(error, "manifest view resource was not resolved");
      return false;
    }
    plainroot_toolkit_lua_manifest_view_source_v1 source{};
    source.struct_size = sizeof(source);
    source.resource_id_utf8 = resource.id_utf8;
    source.resource_id_length = resource.id_length;
    source.resolved_path_utf8 = path->second.c_str();
    source.view_options = &options;
    sources.push_back(source);
  }

  std::array<char, 1024> diagnostic{};
  if (plainroot_toolkit_lua_application_manifest_validate_views_v1(
          manifest_, context, sources.data(),
          static_cast<uint32_t>(sources.size()), diagnostic.data(),
          diagnostic.size()) != PLAINROOT_TOOLKIT_LUA_RESULT_OK) {
    set_error(error, diagnostic[0] == '\0' ? "Lua view validation failed"
                                           : diagnostic.data());
    return false;
  }
  return true;
}

void ApplicationManifest::configure_view_options(
    plainroot_toolkit_lua_view_options_v1 *view_options) const {
  if (view_options == nullptr)
    return;
  view_options->route_definitions = route_definitions_.data();
  view_options->route_definition_count =
      static_cast<uint32_t>(route_definitions_.size());
}

const std::filesystem::path *
ApplicationManifest::view_path(std::string_view id) const {
  const auto found = view_paths_.find(id);
  return found == view_paths_.end() ? nullptr : &found->second;
}

const std::string *
ApplicationManifest::route_view_id(std::string_view route_id) const {
  const auto found = route_views_.find(route_id);
  return found == route_views_.end() ? nullptr : &found->second;
}

} // namespace plainroot::system_monitor
