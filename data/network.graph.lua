return {
  version = 1,
  chart = "cartesian",
  axes = {
    x = { scale = "linear", min = -300, max = 0 },
    y = { scale = "linear", min = 0, max = 100000000 },
  },
  layers = {
    {
      id = "network-receive",
      type = "line",
      data_source = "monitor.network.receive_rate",
      action_id = "monitor.network.receive.selected",
    },
    {
      id = "network-transmit",
      type = "line",
      data_source = "monitor.network.transmit_rate",
      action_id = "monitor.network.transmit.selected",
    },
  },
}
