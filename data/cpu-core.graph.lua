return {
  version = 1,
  chart = "cartesian",
  axes = {
    x = { scale = "linear", min = -300, max = 0 },
    y = { scale = "linear", min = 0, max = 100 },
  },
  layers = {
    {
      id = "cpu-core-usage",
      type = "area",
      baseline = 0,
      data_source = "monitor.cpu.core.usage",
    },
  },
}
