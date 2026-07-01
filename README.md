# Live Cell Highlighter (UI/extension plugin example)

A small, complete reference for the TuningEditor **UI/extension** plugin ABI
(`te_uiplugin.h`). It shows the things a UI plugin most often does, in one
plugin:

- **A live overlay** — *Start Sweep (active map)* walks a single marker with a
  fading trail across the focused map (`get_active_context` → `active_map_id` →
  `highlight_cells`); *Start Accel Sim (choose maps…)* lets you tick **several**
  open maps in a native picker and animates an "acceleration plume" on all of
  them at once (see below); *Stop* clears whichever is running.
- **An undoable data round-trip** — *Nudge Active Map +1%* reads every cell of
  the active map and writes it back ×1.01, wrapped in one `begin_undo` /
  `end_undo` pair so the whole change is a **single** undo step.
- **Preferences + events** — sweep/sim tunables come from per-collection
  preferences; each run stamps a "last run" timestamp; the plugin logs
  `DATA_CHANGED` and stops a running sim on `COLLECTION_CLOSED`.

It is plain **C++17** with no Qt dependency (the animation uses `std::thread`).

## The accel simulation (multi-map stress test)

*Start Accel Sim (choose maps…)* opens a native multi-select list of every
animatable map across all open collections (use **All** / **None** to tick fast).
Each ticked map is driven simultaneously: a hot operating point climbs the
rev/load range while its footprint **widens**, peaks, then **collapses** back —
looping. The colour shifts green → amber → red with the "accel" phase, and
intensity falls off from the centre of the plume.

Because every selected map becomes its own auto-opened editor repainting the
table + 2-D + 3-D views at ~30 Hz, ticking more (and larger) maps is a
**qualitative stress test** of the host's overlay/repaint path — you watch the
UI get heavier. (The ABI exposes no frame-rate counter, so this is an observed
smoothness test, not a numeric one.)

## Commands

All appear under a **Live Cell Highlighter** submenu in the host's **Plugins** menu:

| Command | What it does |
| --- | --- |
| Start Sweep (active map) | Single-marker sweep of the focused map (demonstrates `active_map_id`). |
| Start Accel Sim (choose maps…) | Pick several open maps; animate the acceleration plume on all at once. |
| Stop | Stops the running simulation and clears its overlays. |
| Nudge Active Map +1% | One undoable ×1.01 pass over every cell of the focused map. |
| Toggle Axis Follow | Turn the table's axis-header highlight on/off (host `set_axis_follow`, ABI 1.2). Default on. |

"Active map" means the map in the **focused** editor window, reported through
`TEUiContext.active_map_id` (ABI 1.1). The picker is native Win32 (like the
checksum plugin's config dialog); on non-Windows it falls back to the active map.

## Preferences

Read per-collection at sim start (namespaced keys; safe defaults if unset):

- `live-cell-highlighter/intervalMs` — frame tick, clamped 16…1000 (default 50).
- `live-cell-highlighter/color` — sweep overlay colour as `0xAARRGGBB`
  (default `0` = host amber). Accel uses its own green→amber→red gradient.
- `live-cell-highlighter/cycleMs` — accel: full small→large→small period in ms,
  clamped 500…60000 (default 3000).
- `live-cell-highlighter/maxSpread` — accel: peak footprint as a **percent** of
  the map's larger dimension, clamped 5…100 (default 40).
- `live-cell-highlighter/lastRunUtc` — written on each run (ISO-8601 UTC).

## Build

Plain C++17 plus the threads library.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

This produces `live_cell_highlighter.dll`.

## Install

Drop the built library into the host's `plugins/` directory (next to the
application), then use **Help → Installed Plugins → Rescan** (or restart). The
commands appear under **Plugins → Live Cell Highlighter**.

## Files

- `src/live_cell_highlighter.cpp` — the portable core (descriptor, exports, the
  sweep + accel-plume worker, enumeration, the undoable nudge). The only file
  that touches the ABI.
- `src/lch_picker.h` / `src/lch_picker_win32.cpp` — the multi-select map picker:
  a native Win32 ListView dialog (the host ABI has no prompt, so the picker is
  plugin-owned, like the checksum config dialog); a stub on non-Windows.
- `skeleton/skeleton_uiplugin.cpp` — the smallest UI plugin that loads; copy it to start your own.
- `PLUGIN_DEVELOPMENT.md` — the UI-plugin authoring contract.

## License

0BSD — see `LICENSE`. Use it as a starting point for your own plugins.
