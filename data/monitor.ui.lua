return {
  api_version = 1,
  navigation = {
    application_title = {
      message = "System Monitor",
      context = "System monitor window title",
    },
    open_navigation = {
      message = "Open navigation",
      context = "System monitor navigation",
    },
    close_navigation = {
      message = "Close navigation",
      context = "System monitor navigation",
    },
    start_destination = "overview",
    destinations = {
      {
        id = 1,
        route_id = "overview",
        label = {
          message = "Overview",
          context = "System monitor navigation destination",
        },
        icon = "home",
        page = "overview",
      },
      {
        id = 2,
        route_id = "cpu",
        label = {
          message = "CPU",
          context = "System monitor navigation destination",
        },
        icon = "info",
        page = "cpu",
      },
      {
        id = 3,
        route_id = "memory",
        label = {
          message = "Memory",
          context = "System monitor navigation destination",
        },
        icon = "settings",
        page = "memory",
      },
      {
        id = 4,
        route_id = "network",
        label = {
          message = "Network",
          context = "System monitor navigation destination",
        },
        icon = "more",
        page = "network",
      },
      {
        id = 5,
        route_id = "processes",
        label = {
          message = "Processes",
          context = "System monitor navigation destination",
        },
        icon = "info",
        page = "processes",
      },
      {
        id = 6,
        route_id = "storage",
        label = {
          message = "Storage",
          context = "System monitor navigation destination",
        },
        icon = "info",
        page = "storage",
      },
    },
  },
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
                      message = "System Monitor",
                      context = "System monitor window heading",
                    },
                    typography = "headline_small",
                  },
                  {
                    type = "paragraph",
                    text = {
                      message = "Live CPU, memory, and network activity",
                      context = "System monitor subtitle",
                    },
                  },
                },
              },
              {
                type = "adaptive_grid",
                min_column_width = 340,
                max_columns = 3,
                spacing = 12,
                children = {
                  {
                    type = "column",
                    spacing = 4,
                    children = {
                      {
                        type = "label",
                        text = {
                          message = "CPU usage",
                          context = "System monitor CPU summary label",
                        },
                        typography = "label_large",
                      },
                      {
                        type = "label",
                        text = "—",
                        binding = "cpu_summary",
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
                          message = "Memory",
                          context = "System monitor memory summary label",
                        },
                        typography = "label_large",
                      },
                      {
                        type = "label",
                        text = "—",
                        binding = "memory_summary",
                        typography = "title_medium",
                      },
                      {
                        type = "label",
                        text = {
                          message = "Available",
                          context = "System monitor metric label",
                        },
                        typography = "label_medium",
                      },
                      {
                        type = "label",
                        text = "—",
                        binding = "memory_available_summary",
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
                          message = "Network",
                          context = "System monitor network summary label",
                        },
                        typography = "label_large",
                      },
                      {
                        type = "label",
                        text = "—",
                        binding = "network_interface_detail",
                        typography = "body_medium",
                      },
                      {
                        type = "label",
                        text = "—",
                        binding = "network_receive_detail",
                        typography = "body_medium",
                      },
                      {
                        type = "label",
                        text = "—",
                        binding = "network_send_detail",
                        typography = "body_medium",
                      },
                    },
                  },
                },
              },
              {
                type = "column",
                spacing = 8,
                children = {
                  {
                    type = "switch",
                    text = {
                      message = "Pause sampling",
                      context = "System monitor pause switch",
                    },
                    checked = false,
                    binding = "sampling_paused",
                    state_key = "monitor.sampling_paused",
                  },
                  {
                    type = "label",
                    text = {
                      message = "Collecting one sample per second",
                      context = "System monitor sampling status",
                    },
                    binding = "sampling_status",
                    typography = "body_small",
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
              { type = "slot", id = "overview_cpu_graph" },
              { type = "slot", id = "overview_memory_graph" },
            },
          },
        },
      },
    },
  },
}
