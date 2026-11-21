return {
  version = 1,
  chart = "polar",
  layers = {
    {
      id = "memory-composition",
      type = "pie",
      data_source = "monitor.memory.composition",
      action_id = "monitor.memory.composition.selected",
    },
  },
}
