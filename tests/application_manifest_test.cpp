#include "application_manifest.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#ifndef PLAINROOT_SYSTEM_MONITOR_TEST_DATA_DIR
#define PLAINROOT_SYSTEM_MONITOR_TEST_DATA_DIR "data"
#endif

int main() {
  using plainroot::system_monitor::ApplicationManifest;
  using plainroot::system_monitor::resolve_bundle_file;

  ApplicationManifest manifest;
  std::string error;
  if (!manifest.load(PLAINROOT_SYSTEM_MONITOR_TEST_DATA_DIR, nullptr, nullptr,
                     &error)) {
    std::cerr << "application manifest should load: " << error << '\n';
    return 1;
  }
  if (manifest.application_id() != "org.plainroot.system-monitor" ||
      manifest.window_title() != "System Monitor" ||
      manifest.initial_route() != "overview") {
    std::cerr << "manifest identity or initial route is incorrect\n";
    return 1;
  }
  for (const auto id : {"overview", "cpu", "memory", "network"}) {
    const auto *path = manifest.view_path(id);
    if (path == nullptr || !std::filesystem::is_regular_file(*path)) {
      std::cerr << "manifest view is missing: " << id << '\n';
      return 1;
    }
    const auto *route_view = manifest.route_view_id(id);
    if (route_view == nullptr || *route_view != id) {
      std::cerr << "manifest route does not resolve to its view: " << id
                << '\n';
      return 1;
    }
  }

  const auto nonce = std::chrono::steady_clock::now()
                         .time_since_epoch()
                         .count();
  const auto temporary_root = std::filesystem::temp_directory_path() /
                              ("plainroot-monitor-manifest-" +
                               std::to_string(nonce));
  const auto bundle = temporary_root / "bundle";
  std::error_code filesystem_error;
  std::filesystem::create_directories(bundle, filesystem_error);
  if (filesystem_error) {
    std::cerr << "unable to create temporary test bundle\n";
    return 1;
  }
  {
    std::ofstream inside(bundle / "inside.lua");
    inside << "return {}\n";
    std::ofstream outside(temporary_root / "outside.lua");
    outside << "return {}\n";
    if (!inside || !outside) {
      std::filesystem::remove_all(temporary_root, filesystem_error);
      std::cerr << "unable to create temporary test files\n";
      return 1;
    }
  }

  std::filesystem::path resolved;
  const bool accepts_internal =
      resolve_bundle_file(bundle, "inside.lua", &resolved) &&
      resolved == std::filesystem::canonical(bundle / "inside.lua");
  const bool rejects_parent =
      !resolve_bundle_file(bundle, "../outside.lua", &resolved);
  const bool rejects_absolute =
      !resolve_bundle_file(bundle, (temporary_root / "outside.lua").string(),
                           &resolved);
  filesystem_error.clear();
  std::filesystem::create_symlink(temporary_root / "outside.lua",
                                  bundle / "symlink.lua", filesystem_error);
  const bool rejects_symlink =
      !filesystem_error &&
      !resolve_bundle_file(bundle, "symlink.lua", &resolved);
  std::filesystem::remove_all(temporary_root, filesystem_error);
  if (!accepts_internal || !rejects_parent || !rejects_absolute ||
      !rejects_symlink) {
    std::cerr << "bundle path resolver accepted an invalid resource path\n";
    return 1;
  }
  return 0;
}
