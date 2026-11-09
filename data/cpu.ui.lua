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
                      message = "CPU",
                      context = "System monitor view heading",
                    },
                    typography = "headline_small",
                  },
                  {
                    type = "paragraph",
                    text = {
                      message = "Aggregate processor utilization for the last five minutes.",
                      context = "System monitor page description",
                    },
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
                      message = "Current reading",
                      context = "System monitor metric label",
                    },
                    typography = "label_large",
                  },
                  {
                    type = "label",
                    text = "—",
                    binding = "cpu_detail_value",
                    typography = "title_large",
                  },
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
              { type = "slot", id = "cpu_graph" },
            },
          },
        },
      },
    },
  },
}
