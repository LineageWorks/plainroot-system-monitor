project(
  'plainroot-system-monitor',
  'cpp',
  version: '0.1.0',
  license: 'LGPL-3.0-or-later',
  license_files: ['LICENSE', 'COPYING'],
  meson_version: '>= 1.3.0',
  default_options: [
    'warning_level=3',
    'cpp_std=c++23',
    'default_library=shared',
  ],
)

toolkit_dep = dependency('plainroot-toolkit', version: '>= 0.22.0')
toolkit_lua_dep = dependency('plainroot-toolkit-lua', version: '>= 0.9.0')
graph_view_dep = dependency('plainroot-toolkit-graph-view', version: '>= 0.1.0')
graph_lua_dep = dependency('plainroot-graph-lua', version: '>= 0.1.0')
system_info_dep = dependency('plainroot-system-info', version: '>= 0.1.0')
storage_dep = dependency('plainroot-storage', version: '>= 0.1.0')
state_dep = dependency('plainroot-state', version: '>= 0.1.0')
i18n_dep = dependency('plainroot-i18n', version: '>= 0.1.0')
ui_dep = dependency('plainroot-ui', version: '>= 0.1.0')
render_dep = dependency('plainroot-render', version: '>= 0.1.0')
threads_dep = dependency('threads')

source_data_dir = meson.current_source_dir() / 'data'
install_data_dir = get_option('prefix') / get_option('datadir') / 'plainroot' / 'system-monitor'
monitor_cpp_args = [
  '-DPLAINROOT_SYSTEM_MONITOR_SOURCE_DATA_DIR="' + source_data_dir + '"',
  '-DPLAINROOT_SYSTEM_MONITOR_INSTALL_DATA_DIR="' + install_data_dir + '"',
]

monitor_app = executable(
  'plainroot-system-monitor',
  'src/main.cpp',
  'src/application_manifest.cpp',
  'src/monitor_model.cpp',
  'src/process_sampler.cpp',
  'src/translation_strings.cpp',
  dependencies: [toolkit_dep, toolkit_lua_dep, graph_view_dep, graph_lua_dep,
                 system_info_dep, state_dep, i18n_dep, ui_dep, render_dep,
                 storage_dep, threads_dep],
  cpp_args: monitor_cpp_args,
  install: true,
)

install_data(
  'data/application.lua',
  'data/monitor.ui.lua',
  'data/cpu.ui.lua',
  'data/cpu-core.graph.lua',
  'data/memory.ui.lua',
  'data/network.ui.lua',
  'data/processes.ui.lua',
  'data/storage.ui.lua',
  'data/cpu.graph.lua',
  'data/memory.graph.lua',
  'data/memory-composition.graph.lua',
  'data/swap.graph.lua',
  'data/network-download.graph.lua',
  'data/network-upload.graph.lua',
  install_dir: install_data_dir,
)

subdir('po')

monitor_model_tests = executable(
  'plainroot-system-monitor-model-tests',
  'tests/model_test.cpp',
  'src/monitor_model.cpp',
  include_directories: include_directories('src'),
  build_by_default: get_option('build_tests'),
)
test('system monitor bounded histories and network rates', monitor_model_tests)

worker_wake_tests = executable(
  'plainroot-system-monitor-worker-wake-tests',
  'tests/worker_wake_test.cpp',
  include_directories: include_directories('src'),
  build_by_default: get_option('build_tests'),
)
test('system monitor worker wake behavior', worker_wake_tests)

manifest_tests = executable(
  'plainroot-system-monitor-manifest-tests',
  'tests/application_manifest_test.cpp',
  'src/application_manifest.cpp',
  include_directories: include_directories('src'),
  dependencies: [toolkit_lua_dep],
  cpp_args: [
    '-DPLAINROOT_SYSTEM_MONITOR_TEST_DATA_DIR="' + source_data_dir + '"',
  ],
  build_by_default: get_option('build_tests'),
)
test('system monitor manifest paths stay in the app bundle', manifest_tests)

responsive_view_tests = executable(
  'plainroot-system-monitor-responsive-view-tests',
  'tests/responsive_views_test.cpp',
  include_directories: include_directories('src'),
  dependencies: [toolkit_lua_dep, graph_lua_dep, graph_view_dep, render_dep,
                 ui_dep],
  cpp_args: [
    '-DPLAINROOT_SYSTEM_MONITOR_TEST_DATA_DIR="' + source_data_dir + '"',
  ],
  build_by_default: get_option('build_tests'),
)
test('system monitor responsive layout, text scale, and selector interaction',
     responsive_view_tests)

view_reload_tests = executable(
  'plainroot-system-monitor-view-reload-tests',
  'tests/view_reload_test.cpp',
  'src/monitor_model.cpp',
  include_directories: include_directories('src'),
  dependencies: [toolkit_dep, toolkit_lua_dep, graph_view_dep, graph_lua_dep,
                 state_dep, ui_dep, render_dep],
  cpp_args: [
    '-DPLAINROOT_SYSTEM_MONITOR_TEST_DATA_DIR="' + source_data_dir + '"',
  ],
  build_by_default: get_option('build_tests'),
)
if get_option('enable_live_tests')
  test('system monitor host state survives Lua view reload', view_reload_tests,
       is_parallel: false)
endif
