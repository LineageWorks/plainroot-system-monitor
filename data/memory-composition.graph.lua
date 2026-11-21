return {
  version = 1,
  chart = "polar",
  layers = {
    {
      id = "memory-composition",
      type = "pie",
      data_source = "monitor.memory.composition",
      action_id = "monitor.memory.composition.selected",
      samples = {
        { datum_id = 1, value = 0, valid = false },
        { datum_id = 2, value = 0, valid = false },
        { datum_id = 3, value = 0, valid = false },
        { datum_id = 4, value = 0, valid = false },
      },
    },
  },
}
