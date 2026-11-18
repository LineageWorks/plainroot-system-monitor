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
                      message = "Network",
                      context = "System monitor view heading",
                    },
                    typography = "headline_small",
                  },
                  {
                    type = "paragraph",
                    text = {
                      message = "Download and upload rates for the selected network interface.",
                      context = "System monitor page description",
                    },
                  },
                },
              },
              {
                type = "label",
                text = {
                  message = "Network interface",
                  context = "System monitor network interface label",
                },
                typography = "title_medium",
              },
              { type = "slot", id = "network_interface_selector" },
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
                    type = "column",
                    spacing = 4,
                    children = {
                      {
                        type = "label",
                        text = "—",
                        binding = "network_interface_detail",
                        typography = "title_medium",
                      },
                      {
                        type = "label",
                        text = "—",
                        binding = "network_receive_detail",
                        typography = "title_medium",
                      },
                      {
                        type = "label",
                        text = "—",
                        binding = "network_send_detail",
                        typography = "title_medium",
                      },
                    },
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
              {
                type = "adaptive_grid",
                min_column_width = 340,
                max_columns = 2,
                spacing = 12,
                children = {
                  { type = "slot", id = "network_download_graph" },
                  { type = "slot", id = "network_upload_graph" },
                },
              },
            },
          },
        },
      },
    },
  },
}
