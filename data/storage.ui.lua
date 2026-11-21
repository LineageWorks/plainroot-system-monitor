return {
  api_version = 1,
  root = {
    type = "padding",
    padding = 16,
    flex = 1,
    children = {
      {
        type = "column",
        spacing = 16,
        flex = 1,
        children = {
          {
            type = "column",
            spacing = 4,
            children = {
              {
                type = "label",
                text = {
                  message = "Storage",
                  context = "System monitor view heading",
                },
                typography = "headline_small",
              },
              {
                type = "paragraph",
                text = {
                  message = "Drives, filesystems, and mount points.",
                  context = "System monitor page description",
                },
              },
              {
                type = "label",
                text = {
                  message = "Scanning devices and mount points…",
                  context = "System monitor storage status",
                },
                binding = "storage_summary",
                typography = "body_small",
              },
              {
                type = "label",
                text = "",
                binding = "storage_notice",
                typography = "body_small",
              },
            },
          },
          { type = "slot", id = "storage_table", flex = 1 },
        },
      },
    },
  },
}
