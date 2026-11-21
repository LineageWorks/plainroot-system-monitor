return {
  api_version = 1,
  root = {
    type = "padding",
    padding = 16,
    flex = 1,
    children = {
      {
        type = "scroll",
        flex = 1,
        children = {
          {
            type = "column",
            spacing = 16,
            children = {
              {
                type = "column",
                spacing = 4,
                children = {
                  {
                    type = "label",
                    text = {
                      message = "Memory",
                      context = "System monitor view heading",
                    },
                    typography = "headline_small",
                  },
                  {
                    type = "paragraph",
                    text = {
                      message = "Physical memory usage and composition. Shared memory is shown separately from cache; Used is the remaining total.",
                      context = "System monitor page description",
                    },
                  },
                },
              },
              {
                type = "adaptive_grid",
                min_column_width = 240,
                max_columns = 2,
                spacing = 16,
                children = {
                  {
                    type = "column",
                    spacing = 4,
                    children = {
                      {
                        type = "label",
                        text = {
                          message = "Used",
                          context = "System monitor metric label",
                        },
                        typography = "label_large",
                      },
                      {
                        type = "label",
                        text = "—",
                        binding = "memory_detail_value",
                        typography = "title_medium",
                      },
                    },
                  },
                  {
                    type = "column",
                    spacing = 4,
                    children = {
                      {
                        type = "label",
                        text = {
                          message = "Available",
                          context = "System monitor metric label",
                        },
                        typography = "label_large",
                      },
                      {
                        type = "label",
                        text = "—",
                        binding = "memory_available_value",
                        typography = "title_medium",
                      },
                    },
                  },
                },
              },
              {
                type = "adaptive_grid",
                min_column_width = 280,
                max_columns = 2,
                spacing = 16,
                children = {
                  { type = "slot", id = "memory_composition_graph" },
                  { type = "slot", id = "memory_composition_legend" },
                },
              },
              {
                type = "label",
                text = {
                  message = "Select a chart point to inspect it.",
                  context = "System monitor graph selection hint",
                },
                binding = "graph_selection",
                typography = "body_small",
              },
              { type = "slot", id = "memory_graph" },
              { type = "slot", id = "swap_graph" },
            },
          },
        },
      },
    },
  },
}
