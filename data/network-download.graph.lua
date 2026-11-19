return {
  version = 1,
  chart = "cartesian",
  axes = {
    x = { scale = "linear", min = -300, max = 0 },
    y = { scale = "linear", min = 0, max = 1000 },
  },
  layers = {
    {
      id = "network-download",
      type = "area",
      baseline = 0,
      data_source = "monitor.network.receive_rate",
      action_id = "monitor.network.receive.selected",
    },
  },
}
