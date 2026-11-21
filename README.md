# Plainroot System Monitor

Plainroot System Monitor is a read-only, Lua-authored desktop consumer for
PlainrootDE. It combines host-owned sampling and bounded history with
`plainroot-system-info`, `plainroot-state`, `plainroot-toolkit-lua`, and the
reusable Toolkit graph view.

The application displays aggregate CPU usage, used/total/available memory,
receive/transmit rates for a selectable network interface, and a live process
table. Overview, CPU, Memory, Network, and Processes destinations use the
Toolkit's adaptive navigation host. Interactive time-series graphs support
pointer and keyboard inspection with localized summaries.

The Processes destination lists the 100 highest CPU consumers with PID, process
name, CPU percentage, resident-memory percentage, and state. CPU usage is
reported relative to one logical CPU, so a multi-core process can exceed 100%.
Process sampling reads procfs on the background worker once per second.

Linux interface names remain unchanged for selection and sampling. Invalid
UTF-8 and control bytes are escaped when names are shown in UI text.
Automatic selection prefers the interface with the most existing RX/TX traffic
and keeps it selected while that interface remains available. Choosing an
interface manually overrides that automatic choice.

Sampling runs once per second on a worker; immutable results are delivered to
the Toolkit owner thread. Native histories retain at most five minutes and 300
samples per metric. Network charts display the trailing 90 seconds. The first
release is read-only and needs no elevated permissions.

Run from the desktop workspace with:

```sh
just run-system-monitor
```

The application uses the active PlainrootDE theme when the settings service is
available. Each destination has a Lua UI document in `data/*.ui.lua`; named
slots place native graph widgets and the interface selector into those
documents. The process table is also a native widget attached to a Lua slot.
Graph declarations are separate `*.graph.lua` files. Lua contains
presentation only and does not access procfs or retain native handles.

## Tests

Run the headless model and manifest tests with:

```sh
meson test -C build/plainroot-system-monitor --print-errorlogs
```

The Lua view-reload integration test connects to the current Wayland display
and checks that host-owned pause/interface state and CPU graph history survive
view replacement. Register it only for a live desktop session:

```sh
meson configure build/plainroot-system-monitor -Denable_live_tests=true
meson test -C build/plainroot-system-monitor --print-errorlogs
```

Set `enable_live_tests` back to `false` for headless test runs.
