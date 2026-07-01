# Writing a TuningEditor UI/extension plugin

A UI/extension plugin is a native shared library that adds commands to the
host's **Plugins** menu and, through a host-provided API, reads and writes
calibration data and paints live overlays. The whole contract is the single
pure-C header `te_uiplugin.h` in the host tree (`TuningEditor/src/plugin/`).
Plugins are plain C/C++ — **no Qt** — and stay binary-compatible with the host
because the ABI is pure C.

This is the UI-plugin counterpart to the checksum-plugin contract; if you've
written one of those, the shape will be familiar. Start from
`skeleton/skeleton_uiplugin.cpp` and read `src/live_cell_highlighter.cpp` for a
worked example.

## The exports

Every plugin exports exactly these six C symbols (see the bottom of
`te_uiplugin.h`). Use the `TE_UIPLUGIN_EXPORT` / `TE_UIPLUGIN_CALL` macros and
wrap them in `extern "C"`:

- `uint32_t te_uiplugin_abi_version(void)` — return `TE_UIPLUGIN_ABI_MAJOR`.
- `const TEUiPluginDescriptor *te_uiplugin_describe(void)` — return a pointer to
  a **static** descriptor (id, name, vendor, version, capabilities, menu items).
  Must be safe to call **before** `init`: the host reads your menu at load time.
- `int te_uiplugin_init(const TEUiHostApi *host, void *host_ctx)` — called once,
  before any invoke/event. Stash both; they're valid until shutdown. Return a
  `TEUiStatus` (`TE_UI_OK` to accept).
- `void te_uiplugin_invoke(uint32_t command_id)` — a menu command fired.
- `void te_uiplugin_event(const TEUiEvent *event)` — a host event (see Events).
- `void te_uiplugin_shutdown(void)` — stop background work, drop the host
  handle, and never call the host again.

## The host API

`init` hands you a `const TEUiHostApi *` — a vtable of function pointers. Every
function takes the opaque `host_ctx` first. Groups: context & enumeration
(`get_active_context`, `collection_tokens`, `collection_name`, `version_count`,
`section_count`), preferences (`pref_get`/`pref_set`), whole-slot binaries
(`binary_size`/`binary_read`/`binary_write`), maps (`map_ids`, `map_name`,
`map_get_def`, `map_set_field`, `map_axes`), cells and axes (`cell_read`,
`cell_write`, `begin_undo`, `end_undo`, `axis_editable`, `axis_read`,
`axis_write`), the live overlay (`highlight_cells`, `clear_highlights`), and
misc (`log`, `set_status`).

The first field, `struct_size`, is the host's `sizeof(TEUiHostApi)`. Because the
vtable only ever **grows** (new functions appended on minor bumps), refuse to
run if `host->struct_size < sizeof(TEUiHostApi)` — that host predates a function
you were built to call.

## Buffer convention (copy-out getters)

The getters (`*_get` / `*_read` / `*_name` / `map_axes` / the enumerations) all
use the same rule: write up to `cap` units, NUL-terminate strings when they fit,
and set the **full** length/count required into `*out_len` / `*out_count`. The
call returns `TE_UI_OK` even when truncated, so you check `*out_len <= cap`; if
not, re-call with a bigger buffer. For small fixed things (a pref value, a map
name) a stack buffer of 64–256 bytes is plenty.

## Knowing what to act on

`get_active_context` fills a `TEUiContext`: the active `collection_token`,
`version_index`, `section_index`, and — since ABI 1.1 — `active_map_id`, the map
shown in the **focused** editor (`0` when no map editor has focus). This is the
usual way to answer "the thing the user is looking at": call it at the top of a
command, bail out with a friendly `set_status` if `active_map_id == 0`.

To work more broadly, enumerate: `collection_tokens` → for each, `version_count`
/ `section_count`, then `map_ids(token, section)` → `map_name` / `map_get_def`.
Tokens and map ids are opaque host-assigned handles; don't synthesize them.

## Editing data

Two distinct write paths:

- **Cells and axes are undoable.** `cell_write` / `axis_write` go through the
  same chokepoint the editor uses. Wrap a batch in `begin_undo(token, map_id,
  label)` … `end_undo()` and the whole batch becomes **one** undo step on that
  map editor's stack. (Nested begins flatten; writes to different maps in one
  batch group per map.) `axis_write` only works on a ROM-backed axis — check
  `axis_editable` first; a synthetic axis returns `TE_UI_ERR_DENIED`. Physical
  values in, physical values out.
- **Preferences, map definitions, and whole binaries are direct.** `pref_set`,
  `map_set_field`, and `binary_write` apply immediately and mark the collection
  modified, but are **not** undoable. Use them deliberately.

Any data change emits a `DATA_CHANGED` event (below).

## The live overlay

`highlight_cells(target, marks, count)` paints a non-destructive overlay on a
map's cells across the table, 2-D, and 3-D views at once; `clear_highlights`
removes it. The `TEUiCellTarget` is explicit (`token` + `version` + `section` +
`map_id`) and the host **auto-opens** that map editor if needed. Each
`TEUiCellMark` is a `(row, col)` with `intensity` (0…1) and `argb` (`0` = the
host's default colour, else `0xAARRGGBB`).

These two are **asynchronous**: the host queues the latest request per target
and flushes at ~30 Hz, so you can call `highlight_cells` as fast as you like
without flooding the UI. They are the **only** host functions safe to call from
a background thread (see Threading).

Because the host keys pending overlays **per target** (`token` + `version` +
`map_id`) and flushes every pending target independently — auto-opening each
map's editor — you can drive **many maps at once**: just call `highlight_cells`
for each target every frame. The example's *accel sim* does exactly this across
a user-chosen set of maps, which doubles as a qualitative stress test of the
overlay/repaint path (more maps + larger mark sets = heavier per-flush work).
Note the ABI exposes no frame-rate/throughput counter, so that benchmark is
observed (UI smoothness), not numeric.

Letting the user **choose** which maps to drive needs a list — and the host API
has no prompt/picker (it's output-only: `log` + `set_status`). So a plugin that
wants to ask the user brings its own UI: enumerate via `collection_tokens` /
`version_count` / `section_count` / `map_ids` / `map_name` / `map_get_def`, then
show your own dialog. The example uses a native **Win32** ListView (Windows-only,
exactly like the checksum plugin's config dialog) and falls back to the active
map elsewhere. `invoke` isn't handed a parent window, so a native dialog parents
to the foreground/active window (fine — `invoke` runs on the UI thread).

## Threading — the one rule that matters

`invoke` and `event` are called on the host **UI thread**. Almost every host
function marshals to the UI thread and **blocks** until it completes — which is
exactly right when you're already on the UI thread (inside invoke/event), where
the call just runs inline.

If you spawn a worker thread, the rule is: **a worker may only call
`highlight_cells` / `clear_highlights`** (those just queue under a lock and
return). Never call a marshalling function (`get_active_context`, `cell_*`,
`map_*`, `pref_*`, `binary_*`, `begin_undo`/`end_undo`) from a worker — if the
UI thread is meanwhile joining your worker, the worker blocks waiting for the UI
thread while the UI thread blocks waiting for the worker. **Deadlock.**

The pattern (used by the example): resolve everything you need on the UI thread
in `invoke` (context, dimensions, prefs), capture it, start the worker; the
worker only paints via `highlight_cells`; on stop/shutdown the UI thread flips a
flag, `join()`s (fast, the worker never blocks on the host), then clears.

## Preferences

`pref_get` / `pref_set` are **per-collection** (keyed by `token`) string values.
Canonical `[Description]` keys map to collection fields; any other key is stored
in the collection's extras. Namespace your keys (`my-plugin/whatever`) so they
don't collide. Values are UTF-8 strings — encode numbers yourself.

## Events

`te_uiplugin_event` receives `TEUiEvent`s: `CONTEXT_CHANGED`,
`COLLECTION_OPENED`, `COLLECTION_CLOSED` (the token is now invalid),
`EDITOR_OPENED`, `EDITOR_CLOSED`, and `DATA_CHANGED`. `DATA_CHANGED` is a
**notification** — a cell/axis/binary edit, an undo/redo, or an import happened
on the identified slot. It is *not* a flash trigger: pushing changes to the ECU
stays an explicit command you expose via `invoke`, so the plugin decides
when/whether to write the ECU. React to events cheaply; they arrive on the UI
thread.

## Capabilities & the descriptor

The descriptor's `capabilities` bitmask (and each menu item's) is
**informational**. The host trusts installed plugins and does not gate on it; it
only shows in **Help → Installed Plugins** so users can see what a plugin
touches. Declare the union of what you actually use
(`TE_UICAP_READ_PREFS | … | TE_UICAP_VIEW_OVERLAY`).

Menu items carry a `group_path` (`"/"`-separated submenu, or NULL/"" for
top-level), a `label`, a stable `command_id` (echoed back to `invoke`), and an
optional `default_shortcut`.

## ABI versioning

The host refuses to load a plugin whose **major** differs from its own. **Minor**
may differ: structs and the vtable only grow at the end, so a plugin built
against 1.0 still runs on a 1.1 host, and a 1.1 plugin degrades gracefully on a
host as long as the major matches and `struct_size` covers what it calls. Build
against the host you target and the `struct_size` check does the rest.

## Building & testing

The source includes the ABI header by bare name — `#include "te_uiplugin.h"` —
and the build supplies the path (default `../../TuningEditor/src/plugin`,
overridable with `-DTUNINGEDITOR_DIR=`). Build the shared library, drop it into
the host's `plugins/` folder, and use **Help → Installed Plugins → Rescan**.
You can sanity-check exports without the host: on POSIX,
`nm -D --defined-only your_plugin.so | grep te_uiplugin_` should list all six.
For real behaviour, run it in the host — the overlay, undo grouping, and prefs
are only meaningful against a live collection.
