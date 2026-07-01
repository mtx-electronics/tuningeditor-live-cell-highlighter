/* ============================================================================
 *  te_uiplugin.h — TuningEditor UI / extension plugin ABI
 * ----------------------------------------------------------------------------
 *  This header is the COMPLETE bridge between the TuningEditor
 *  host and a *UI/extension* plugin DLL/.so/.dylib.  It is a SEPARATE ABI from
 *  te_plugin.h (the checksum/detection ABI): a single library MAY export both,
 *  but they are versioned and resolved independently.
 *
 *  What this typology is for
 *    - Adding user commands to the host's top-level "Plugins" menu (with
 *      author-defined group/sub-menu paths and optional keyboard shortcuts).
 *    - Reading/writing the collection's preferences ([Description] fields),
 *      its per-(version,section) binaries, and its map definitions.
 *    - Driving a live "cells in use" overlay on the host's table / 2D / 3D map
 *      views — the use case is a plugin that streams live data from an ECU and
 *      highlights the cells the ECU is currently hitting.
 *
 *  Design rules (do not break — they are what make the ABI stable):
 *    - Pure C ABI.  Only fixed-width integers, C enums (32-bit), pointers,
 *      NUL-terminated UTF-8 `const char*`, and (ptr,len) byte ranges cross the
 *      boundary.  No C++ types, no STL, no Qt — a plugin may be built with any
 *      toolchain and survives host Qt/compiler upgrades.
 *    - Bidirectional: at init the host hands the plugin a HOST-API vtable
 *      (TEUiHostApi) plus an opaque host context handle.  The plugin calls back
 *      through the vtable for everything (prefs, binaries, map defs, overlay).
 *      The vtable's `struct_size` lets a plugin tell how many trailing function
 *      pointers a (possibly older) host actually provided.
 *    - Host-assigned opaque handles only.  A plugin never holds a host C++
 *      pointer; it addresses an open collection by a `collection_token`
 *      (stable while that collection is open) and a map by a `map_id` (stable
 *      while that map exists).  Names are fetched via copy-out getters, so no
 *      host-owned string ever needs to outlive a call.
 *    - Structs are append-only across MINOR versions; field meaning never
 *      changes.  Layout-breaking changes bump TE_UIPLUGIN_ABI_MAJOR.
 *
 *  Memory ownership
 *    - The HOST owns the TEUiHostApi vtable and the host context handle; both
 *      stay valid from te_uiplugin_init() until te_uiplugin_shutdown().
 *    - The plugin's TEUiPluginDescriptor (and every string/array it points to)
 *      is plugin-owned and must remain valid for the plugin's whole lifetime
 *      (return a pointer to static storage).
 *    - All other strings cross as caller-provided (ptr,len) buffers: copy-in
 *      for writes, copy-out for reads.  The host never returns a pointer the
 *      plugin must free or retain.
 *
 *  Threading
 *    - The host calls te_uiplugin_invoke()/te_uiplugin_event() on the UI
 *      thread and serializes them per plugin.
 *    - Every TEUiHostApi function is safe to call from ANY thread (e.g. a
 *      plugin's background ECU-I/O thread): the host marshals data calls
 *      synchronously onto its UI thread and overlay/log/status calls
 *      asynchronously.  Do not assume a host call is cheap.
 * ============================================================================
 */
#ifndef TE_UIPLUGIN_H
#define TE_UIPLUGIN_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Export / import decoration ------------------------------------------ */
#if defined(_WIN32)
#  define TE_UIPLUGIN_EXPORT __declspec(dllexport)
#  define TE_UIPLUGIN_CALL   __cdecl
#else
#  define TE_UIPLUGIN_EXPORT __attribute__((visibility("default")))
#  define TE_UIPLUGIN_CALL
#endif

/* ---- ABI version ---------------------------------------------------------
 *  The host refuses to load a plugin whose MAJOR differs from its own.
 *  MINOR may differ: structs (and the host vtable) only grow at the end.
 */
#define TE_UIPLUGIN_ABI_MAJOR  1u
#define TE_UIPLUGIN_ABI_MINOR  4u

/* ============================================================================
 *  Enumerations  (all 32-bit)
 * ============================================================================
 */

/* Status codes returned by host-API functions and te_uiplugin_init. */
typedef enum {
    TE_UI_OK             =  0,
    TE_UI_ERR_BAD_INPUT  = -1,   /* null/short buffer, bad index, etc.        */
    TE_UI_ERR_ABI        = -2,   /* abi/struct_size mismatch                  */
    TE_UI_ERR_NOT_FOUND  = -3,   /* unknown token/map_id/key                  */
    TE_UI_ERR_DENIED     = -4,   /* operation not permitted in this state     */
    TE_UI_ERR_INTERNAL   = -5
} TEUiStatus;

/* Capabilities a plugin advertises (bitmask).  Informational: the host trusts
 * installed plugins and does not gate on these, but the Installed-Plugins
 * dialog displays them so users can see what a plugin touches. */
typedef enum {
    TE_UICAP_NONE         = 0,
    TE_UICAP_READ_PREFS   = 1u << 0,
    TE_UICAP_WRITE_PREFS  = 1u << 1,
    TE_UICAP_READ_BINARY  = 1u << 2,
    TE_UICAP_WRITE_BINARY = 1u << 3,
    TE_UICAP_READ_MAPDEF  = 1u << 4,
    TE_UICAP_WRITE_MAPDEF = 1u << 5,
    TE_UICAP_WRITE_CELLS  = 1u << 6,
    TE_UICAP_VIEW_OVERLAY = 1u << 7
} TEUiCapability;

/* Event kinds delivered to te_uiplugin_event. */
typedef enum {
    TE_UI_EVENT_CONTEXT_CHANGED   = 0,  /* active collection/version/section moved */
    TE_UI_EVENT_COLLECTION_OPENED = 1,
    TE_UI_EVENT_COLLECTION_CLOSED = 2,  /* token is now invalid                    */
    TE_UI_EVENT_EDITOR_OPENED     = 3,
    TE_UI_EVENT_EDITOR_CLOSED     = 4,
    /* A binary slot's bytes changed (any cell/axis/binary edit, undo/redo, or
     * import).  collection_token + version_index + section_index identify the
     * slot; map_id is set when the edit came through a specific map, else 0.
     * Purely a notification so a plugin can flag "ECU out of sync", enable its
     * own "Apply to ECU" command, or refresh a live compare — it is NOT a
     * flash trigger.  Flashing stays an explicit, plugin-defined menu command
     * (te_uiplugin_invoke), so the plugin controls when/whether to write the
     * ECU rather than reacting to every edit. */
    TE_UI_EVENT_DATA_CHANGED      = 5
} TEUiEventType;

/* Log levels for TEUiHostApi.log. */
typedef enum {
    TE_UI_LOG_DEBUG = 0,
    TE_UI_LOG_INFO  = 1,
    TE_UI_LOG_WARN  = 2,
    TE_UI_LOG_ERROR = 3
} TEUiLogLevel;

/* Which axis of a map a read/write addresses. */
typedef enum {
    TE_UI_AXIS_X = 0,
    TE_UI_AXIS_Y = 1
} TEUiAxis;

/* ============================================================================
 *  Plugin descriptor  (returned by te_uiplugin_describe; plugin-owned/static)
 * ============================================================================
 */

/* One command the plugin contributes to the host's Plugins menu. */
typedef struct {
    const char *group_path;       /* '/'-separated sub-menu path, or NULL/"" for
                                     a top-level item, e.g. "Live Data/Highlight" */
    const char *label;            /* menu item text (may contain '&' mnemonic)   */
    uint32_t    command_id;       /* plugin-stable id passed back to te_uiplugin_invoke */
    const char *default_shortcut; /* e.g. "Ctrl+Alt+1", or NULL for none         */
    uint32_t    capabilities;     /* TEUiCapability bitmask this command uses     */
} TEUiMenuItem;

typedef struct {
    uint32_t            abi_major;     /* must equal TE_UIPLUGIN_ABI_MAJOR        */
    uint32_t            abi_minor;
    const char         *id;            /* stable short id, e.g. "live_dash"       */
    const char         *name;          /* display name                           */
    const char         *vendor;
    const char         *version;       /* plugin's own version string             */
    uint32_t            capabilities;  /* union of all items' TEUiCapability bits  */
    const TEUiMenuItem *items;         /* may be NULL when item_count == 0         */
    uint32_t            item_count;
} TEUiPluginDescriptor;

/* ============================================================================
 *  Host-side value types
 * ============================================================================
 */

/* The host's current working context (active collection/version/section). */
typedef struct {
    uint32_t collection_token;     /* 0 = no collection open                     */
    int32_t  version_index;        /* -1 when none                               */
    int32_t  section_index;        /* -1 when none                               */
    /* --- added in ABI 1.1 (append-only) --- */
    uint32_t active_map_id;        /* map shown in the focused editor; 0 = none   */
} TEUiContext;

/* Read-only map definition (append-only).  Strings (name, unit) are fetched
 * separately via map_name / map_set_field key "Unit"; this struct is scalar. */
typedef struct {
    int32_t  section_index;
    uint32_t address;              /* byte offset within the section binary       */
    int32_t  rows;
    int32_t  cols;
    int32_t  data_type;            /* host MapTypes cell-type value               */
    int32_t  data_size;            /* bytes per cell                              */
    int32_t  data_signed;          /* 0/1                                         */
    int32_t  column_major;         /* 0/1                                         */
    int32_t  precision;            /* display precision; -1 = auto                */
    int32_t  x_count;              /* X-axis breakpoint count (0 = none)          */
    int32_t  y_count;              /* Y-axis breakpoint count (0 = none / 1-D)    */
    /* append new fields here on MINOR bumps */
} TEUiMapDef;

/* Where a live-overlay update applies.  The host auto-opens the matching map
 * editor if it isn't already open. */
typedef struct {
    uint32_t collection_token;
    int32_t  version_index;
    int32_t  section_index;
    uint32_t map_id;
} TEUiCellTarget;

/* One highlighted cell.  intensity is 0..1 (clamped); argb==0 means "use the
 * host's default overlay colour", otherwise 0xAARRGGBB. */
typedef struct {
    int32_t  row;
    int32_t  col;
    float    intensity;
    uint32_t argb;
} TEUiCellMark;

/* Delivered to te_uiplugin_event.  Unused fields are -1 / 0 as appropriate. */
typedef struct {
    uint32_t type;                 /* TEUiEventType                              */
    uint32_t collection_token;
    int32_t  version_index;
    int32_t  section_index;
    uint32_t map_id;
} TEUiEvent;

/* ============================================================================
 *  Host API vtable  (passed to te_uiplugin_init; host-owned, lifetime = plugin)
 * ----------------------------------------------------------------------------
 *  Buffer convention for the copy-out getters (*_get / *_read / *_name / map_axes
 *  / enumerations): write up to `cap` units, NUL-terminate strings when they
 *  fit, and set the FULL length/count required into *out_len or *out_count.  A caller
 *  whose buffer was too small re-calls with a larger one.  Returns TE_UI_OK on
 *  success even when truncated; the caller checks *out_len <= cap.
 *  Every function takes the opaque host ctx (from te_uiplugin_init) first.
 * ============================================================================
 */
typedef struct TEUiHostApi {
    uint32_t struct_size;          /* sizeof(TEUiHostApi) as the host built it    */

    /* ---- context & enumeration ------------------------------------------- */
    int  (TE_UIPLUGIN_CALL *get_active_context)(void *ctx, TEUiContext *out);
    int  (TE_UIPLUGIN_CALL *collection_tokens)(void *ctx, uint32_t *buf, uint32_t cap, uint32_t *out_count);
    int  (TE_UIPLUGIN_CALL *collection_name)(void *ctx, uint32_t token, char *buf, uint32_t cap, uint32_t *out_len);
    int  (TE_UIPLUGIN_CALL *version_count)(void *ctx, uint32_t token, uint32_t *out_count);
    int  (TE_UIPLUGIN_CALL *section_count)(void *ctx, uint32_t token, uint32_t *out_count);

    /* ---- preferences ([Description], string-keyed) ----------------------- */
    int  (TE_UIPLUGIN_CALL *pref_get)(void *ctx, uint32_t token, const char *key,
                                      char *buf, uint32_t cap, uint32_t *out_len);
    int  (TE_UIPLUGIN_CALL *pref_set)(void *ctx, uint32_t token, const char *key,
                                      const char *value_utf8);

    /* ---- binaries (whole (version,section) slot; not undoable) ----------- */
    int  (TE_UIPLUGIN_CALL *binary_size)(void *ctx, uint32_t token, int32_t version, int32_t section,
                                         size_t *out_len);
    int  (TE_UIPLUGIN_CALL *binary_read)(void *ctx, uint32_t token, int32_t version, int32_t section,
                                         uint8_t *buf, size_t cap, size_t *out_len);
    int  (TE_UIPLUGIN_CALL *binary_write)(void *ctx, uint32_t token, int32_t version, int32_t section,
                                          const uint8_t *data, size_t len);

    /* ---- maps ------------------------------------------------------------ */
    int  (TE_UIPLUGIN_CALL *map_ids)(void *ctx, uint32_t token, int32_t section,
                                     uint32_t *buf, uint32_t cap, uint32_t *out_count);
    int  (TE_UIPLUGIN_CALL *map_name)(void *ctx, uint32_t token, uint32_t map_id,
                                      char *buf, uint32_t cap, uint32_t *out_len);
    int  (TE_UIPLUGIN_CALL *map_get_def)(void *ctx, uint32_t token, uint32_t map_id, TEUiMapDef *out);
    int  (TE_UIPLUGIN_CALL *map_set_field)(void *ctx, uint32_t token, uint32_t map_id,
                                           const char *key, const char *value_utf8);
    int  (TE_UIPLUGIN_CALL *map_axes)(void *ctx, uint32_t token, int32_t version, uint32_t map_id,
                                      double *x_buf, uint32_t x_cap, uint32_t *x_count,
                                      double *y_buf, uint32_t y_cap, uint32_t *y_count);

    /* ---- cells (undoable; group a batch with begin_undo/end_undo) -------- */
    int  (TE_UIPLUGIN_CALL *cell_read)(void *ctx, uint32_t token, int32_t version, uint32_t map_id,
                                       int32_t row, int32_t col, double *out);
    int  (TE_UIPLUGIN_CALL *cell_write)(void *ctx, uint32_t token, int32_t version, uint32_t map_id,
                                        int32_t row, int32_t col, double phys);
    int  (TE_UIPLUGIN_CALL *begin_undo)(void *ctx, uint32_t token, uint32_t map_id, const char *label);
    int  (TE_UIPLUGIN_CALL *end_undo)(void *ctx);

    /* ---- axes (per-element; writes are undoable like cells) -------------- */
    /* axis_editable: *out_editable receives 0/1.  A non-editable axis (e.g. a
     * synthetic/index axis) rejects axis_write with TE_UI_ERR_DENIED.
     * axis_read/axis_write address one breakpoint by `index` (0-based) of the
     * X or Y axis; map_axes() remains the bulk whole-axis reader. */
    int  (TE_UIPLUGIN_CALL *axis_editable)(void *ctx, uint32_t token, uint32_t map_id,
                                           int32_t which, int32_t *out_editable);
    int  (TE_UIPLUGIN_CALL *axis_read)(void *ctx, uint32_t token, int32_t version, uint32_t map_id,
                                       int32_t which, int32_t index, double *out);
    int  (TE_UIPLUGIN_CALL *axis_write)(void *ctx, uint32_t token, int32_t version, uint32_t map_id,
                                        int32_t which, int32_t index, double phys);

    /* ---- live overlay (async on the UI thread; auto-opens the editor) ---- */
    int  (TE_UIPLUGIN_CALL *highlight_cells)(void *ctx, const TEUiCellTarget *target,
                                             const TEUiCellMark *marks, uint32_t count);
    int  (TE_UIPLUGIN_CALL *clear_highlights)(void *ctx, const TEUiCellTarget *target);

    /* ---- misc ------------------------------------------------------------ */
    void (TE_UIPLUGIN_CALL *log)(void *ctx, int32_t level, const char *msg_utf8);
    void (TE_UIPLUGIN_CALL *set_status)(void *ctx, const char *msg_utf8);

    /* Enable/disable deriving axis-header highlights from the live overlay in
       the table view (the active rows/columns light up under the marked cells).
       0 = off, non-zero = on.  Host default is on.  Added in ABI 1.2. */
    int  (TE_UIPLUGIN_CALL *set_axis_follow)(void *ctx, int enabled);

    /* Live-overlay rendering style in the table view: 0 = shaded translucent
       fill (default), 1 = outline (a crisp full-alpha border with no tint, for
       a clean "highlight only" look).  Added in ABI 1.3. */
    int  (TE_UIPLUGIN_CALL *set_overlay_style)(void *ctx, int style);

    /* Read a read-only string field of a map.  Added in ABI 1.4.  Keys:
       "Name", "Description", "Notes", "Folder", "IdName", "XAxisInput",
       "YAxisInput" (the A2L MEASUREMENT name driving each axis, empty if none).
       Copy-out convention matches map_name (TE_UI_ERR_BAD_INPUT on short buffer;
       *out_len set to the full length). */
    int  (TE_UIPLUGIN_CALL *map_get_field)(void *ctx, uint32_t token, uint32_t map_id,
                                           const char *key, char *buf, uint32_t cap, uint32_t *out_len);
} TEUiHostApi;

/* ============================================================================
 *  Exported entry points  (every plugin MUST export all of these)
 * ============================================================================
 */

/* Returns TE_UIPLUGIN_ABI_MAJOR the plugin was built against. */
TE_UIPLUGIN_EXPORT uint32_t TE_UIPLUGIN_CALL te_uiplugin_abi_version(void);

/* Returns a pointer to a static (plugin-lifetime) descriptor.  Never freed.
 * Safe to call before te_uiplugin_init (the host reads menus at load time). */
TE_UIPLUGIN_EXPORT const TEUiPluginDescriptor* TE_UIPLUGIN_CALL te_uiplugin_describe(void);

/* Called once, before any invoke/event, with the host vtable + context handle
 * (both valid until te_uiplugin_shutdown).  Returns a TEUiStatus. */
TE_UIPLUGIN_EXPORT int TE_UIPLUGIN_CALL te_uiplugin_init(const TEUiHostApi *host, void *host_ctx);

/* A menu command the user triggered (command_id from the descriptor). */
TE_UIPLUGIN_EXPORT void TE_UIPLUGIN_CALL te_uiplugin_invoke(uint32_t command_id);

/* A host-side event (active context changed, collection closed, …). */
TE_UIPLUGIN_EXPORT void TE_UIPLUGIN_CALL te_uiplugin_event(const TEUiEvent *event);

/* Called once at unload; the plugin must stop any background work, release the
 * host handle, and not call the host API afterwards. */
TE_UIPLUGIN_EXPORT void TE_UIPLUGIN_CALL te_uiplugin_shutdown(void);

/* Function-pointer typedefs, for the host to resolve symbols dynamically. */
typedef uint32_t                    (TE_UIPLUGIN_CALL *te_uiplugin_abi_version_fn)(void);
typedef const TEUiPluginDescriptor* (TE_UIPLUGIN_CALL *te_uiplugin_describe_fn)(void);
typedef int                         (TE_UIPLUGIN_CALL *te_uiplugin_init_fn)(const TEUiHostApi*, void*);
typedef void                        (TE_UIPLUGIN_CALL *te_uiplugin_invoke_fn)(uint32_t);
typedef void                        (TE_UIPLUGIN_CALL *te_uiplugin_event_fn)(const TEUiEvent*);
typedef void                        (TE_UIPLUGIN_CALL *te_uiplugin_shutdown_fn)(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* TE_UIPLUGIN_H */
