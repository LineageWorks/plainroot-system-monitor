return {
  manifest_version = 1,
  identity = {
    id = "org.plainroot.system-monitor",
    name = {
      message = "System Monitor",
      context = "System monitor window title",
    },
    version = "0.1.0",
  },
  resources = {
    views = {
      overview = "monitor.ui.lua",
      cpu = "cpu.ui.lua",
      memory = "memory.ui.lua",
      network = "network.ui.lua",
      processes = "processes.ui.lua",
      storage = "storage.ui.lua",
    },
  },
  windows = {
    {
      id = "main",
      title = {
        message = "System Monitor",
        context = "System monitor window title",
      },
      initial_route = "overview",
    },
  },
  routes = {
    { id = "overview", window = "main", view = "overview" },
    { id = "cpu", window = "main", view = "cpu" },
    { id = "memory", window = "main", view = "memory" },
    { id = "network", window = "main", view = "network" },
    { id = "processes", window = "main", view = "processes" },
    { id = "storage", window = "main", view = "storage" },
  },
  models = {},
  forms = {},
  required_capabilities = {},
}
