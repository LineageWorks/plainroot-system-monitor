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
                      message = "Processes",
                      context = "System monitor view heading",
                    },
                    typography = "headline_small",
                  },
                  {
                    type = "paragraph",
                    text = {
                      message = "Live process list sorted by CPU usage; CPU can exceed 100% across cores.",
                      context = "System monitor page description",
                    },
                  },
                  {
                    type = "label",
                    text = "—",
                    binding = "process_summary",
                    typography = "body_small",
                  },
                },
              },
              { type = "slot", id = "process_table" },
            },
          },
        },
      },
    },
  },
}
