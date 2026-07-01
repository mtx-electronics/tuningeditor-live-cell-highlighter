// SPDX-License-Identifier: 0BSD
//
// live_cell_highlighter.cpp — a reference TuningEditor UI/extension plugin.
//
// Demonstrates the things a UI plugin most commonly does through the host API
// (te_uiplugin.h), in one small, Qt-free plugin:
//
//   1. A LIVE OVERLAY ("cells in use").
//        * "Start Sweep (active map)" walks a single marker (with a fading
//          trail) across the focused map — a minimal use of get_active_context
//          + active_map_id (ABI 1.1) + highlight_cells.
//        * "Start Accel Sim (choose maps...)" lets you tick SEVERAL open maps in
//          a native picker and then animates an "acceleration plume" on all of
//          them at once: a hot operating point that climbs the rev/load range
//          while its footprint WIDENS, then collapses back — looping.  Driving
//          many maps simultaneously is a qualitative stress test of the host's
//          overlay + repaint path (each map = its own auto-opened editor
//          repainting table + 2D + 3D at ~30 Hz).
//        * "Stop" clears whichever simulation is running.
//
//   2. AN UNDOABLE DATA ROUND-TRIP.
//        * "Nudge Active Map +1%" reads every cell of the focused map and writes
//          it back x1.01, wrapped in one begin_undo/end_undo so the whole change
//          is a SINGLE undo step.
//
//   3. PREFERENCES + EVENTS (per-collection prefs; DATA_CHANGED / COLLECTION_CLOSED).
//
// Threading: invoke()/event() run on the host UI thread, where the marshalling
// host calls (get_active_context, map_*, cell_*, begin/end_undo, pref_*) run
// inline.  The animation runs on a worker thread that calls ONLY the
// non-blocking highlight_cells — never a marshalling call — so a UI-thread Stop
// that join()s the worker can't deadlock against it.

#include "te_uiplugin.h"
#include "lch_picker.h"

#include <atomic>
#include <thread>
#include <chrono>
#include <vector>
#include <string>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <ctime>
#include <algorithm>

namespace {

// ---- host handle (valid between te_uiplugin_init and te_uiplugin_shutdown) --
const TEUiHostApi *g_host = nullptr;
void              *g_ctx  = nullptr;
bool               g_axisFollow = true;   // table axis-follow highlight (default on)

// ---- simulation state -------------------------------------------------------
enum class Mode { Sweep, Accel };

struct SimTarget {
    TEUiCellTarget tgt{};
    int rows = 0;
    int cols = 0;
};

Mode                   g_mode = Mode::Sweep;
std::vector<SimTarget> g_targets;          // maps to drive (set before thread start)
std::thread            g_thread;
std::atomic<bool>      g_running{false};

// tunables resolved on the UI thread at start, read by the worker
int      g_frameMs   = 50;      // frame tick (both modes)
uint32_t g_sweepArgb = 0;       // sweep colour (0 = host amber)
double   g_cycleMs   = 3000.0;  // accel: small->large->small period
double   g_maxSpread = 0.40;    // accel: peak footprint as a fraction of max(rows,cols)

// ---- tiny host helpers (UI thread) ------------------------------------------
void logmsg(int level, const char *m) { if (g_host && g_host->log)        g_host->log(g_ctx, level, m); }
void status(const char *m)            { if (g_host && g_host->set_status) g_host->set_status(g_ctx, m); }

uint32_t readPrefU32(uint32_t token, const char *key, uint32_t dflt)
{
    if (!g_host || !g_host->pref_get || token == 0) return dflt;
    char buf[64];
    uint32_t len = 0;
    if (g_host->pref_get(g_ctx, token, key, buf, (uint32_t)sizeof buf, &len) != TE_UI_OK) return dflt;
    if (len == 0 || len >= sizeof buf) return dflt;
    buf[len] = '\0';
    char *end = nullptr;
    const unsigned long v = std::strtoul(buf, &end, 0);
    return (end == buf) ? dflt : (uint32_t)v;
}

void writeLastRun(uint32_t token, const char *key)
{
    if (!g_host || !g_host->pref_set || token == 0) return;
    const std::time_t t = std::time(nullptr);
    std::tm tmv{};
#if defined(_WIN32)
    gmtime_s(&tmv, &t);
#else
    gmtime_r(&t, &tmv);
#endif
    char ts[32];
    if (std::strftime(ts, sizeof ts, "%Y-%m-%dT%H:%M:%SZ", &tmv) > 0)
        g_host->pref_set(g_ctx, token, key, ts);
}

void sleepSlices(int total_ms)
{
    int slept = 0;
    const int step = 15;
    while (g_running.load() && slept < total_ms) {
        std::this_thread::sleep_for(std::chrono::milliseconds(step));
        slept += step;
    }
}

// ---- accel-plume helpers ----------------------------------------------------
// Green -> amber -> red as the "accel" phase climbs (full alpha; per-cell alpha
// comes from the mark intensity).
uint32_t gradientArgb(double p)
{
    if (p < 0.0) p = 0.0; else if (p > 1.0) p = 1.0;
    int r, g, b;
    if (p < 0.5) {                         // green (0,200,0) -> amber (255,180,0)
        const double t = p / 0.5;
        r = (int)(0   + t * 255.0);
        g = (int)(200 - t * 20.0);
        b = 0;
    } else {                               // amber (255,180,0) -> red (220,30,0)
        const double t = (p - 0.5) / 0.5;
        r = (int)(255 - t * 35.0);
        g = (int)(180 - t * 150.0);
        b = 0;
    }
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

// Build the plume for one map at the given phase: a hot operating point that
// moves toward high rev/load as phase rises, with a radius that grows with
// phase (small spot at idle, broad plume at peak).  Intensity falls off with
// distance from the centre.
void buildPlume(int rows, int cols, double phase, double maxSpreadFrac,
                uint32_t argb, std::vector<TEUiCellMark> &out)
{
    out.clear();
    if (rows <= 0 || cols <= 0) return;

    const double cx = phase * (cols - 1);   // RPM (X) climbs with accel
    const double cy = phase * (rows - 1);   // load (Y) climbs with accel
    double radius = maxSpreadFrac * (double)std::max(rows, cols) * (0.15 + 0.85 * phase);
    if (radius < 0.6) radius = 0.6;

    const int r0 = std::max(0, (int)std::floor(cy - radius));
    const int r1 = std::min(rows - 1, (int)std::ceil(cy + radius));
    const int c0 = std::max(0, (int)std::floor(cx - radius));
    const int c1 = std::min(cols - 1, (int)std::ceil(cx + radius));

    for (int r = r0; r <= r1; ++r)
        for (int c = c0; c <= c1; ++c) {
            const double dr = (double)r - cy, dc = (double)c - cx;
            const double dist = std::sqrt(dr * dr + dc * dc);
            const double inten = 1.0 - dist / (radius + 0.5);
            if (inten <= 0.05) continue;
            TEUiCellMark m;
            m.row = r; m.col = c;
            m.intensity = (float)inten;
            m.argb = argb;
            out.push_back(m);
        }
    if (out.empty()) {
        TEUiCellMark m;
        m.row = (int)std::lround(cy); m.col = (int)std::lround(cx);
        m.intensity = 1.0f; m.argb = argb;
        out.push_back(m);
    }
}

// ---- worker frame loops -----------------------------------------------------
void sweepFrames()   // single target: a head cell + 3-cell fading trail
{
    if (g_targets.empty()) return;
    const SimTarget t = g_targets.front();
    const int total = (t.rows > 0 && t.cols > 0) ? t.rows * t.cols : 0;
    const float trail[4] = { 1.0f, 0.6f, 0.35f, 0.18f };
    long counter = 0;

    while (g_running.load()) {
        if (total > 0 && g_host && g_host->highlight_cells) {
            const int head = (int)(counter % total);
            TEUiCellMark marks[4];
            uint32_t n = 0;
            for (int k = 0; k < 4; ++k) {
                const int idx = head - k;
                if (idx < 0) break;
                marks[n].row = idx / t.cols;
                marks[n].col = idx % t.cols;
                marks[n].intensity = trail[k];
                marks[n].argb = g_sweepArgb;
                ++n;
            }
            g_host->highlight_cells(g_ctx, &t.tgt, marks, n);
        }
        ++counter;
        sleepSlices(g_frameMs);
    }
}

void accelFrames()   // all targets: synchronised acceleration plume
{
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    std::vector<TEUiCellMark> marks;

    while (g_running.load()) {
        const double elapsed =
            std::chrono::duration<double, std::milli>(clock::now() - t0).count();
        const double u = std::fmod(elapsed, g_cycleMs) / g_cycleMs;     // 0..1
        const double phase = (u < 0.5) ? (2.0 * u) : (2.0 * (1.0 - u)); // 0->1->0
        const uint32_t color = gradientArgb(phase);

        if (g_host && g_host->highlight_cells)
            for (const SimTarget &t : g_targets) {
                buildPlume(t.rows, t.cols, phase, g_maxSpread, color, marks);
                g_host->highlight_cells(g_ctx, &t.tgt, marks.data(), (uint32_t)marks.size());
            }

        sleepSlices(g_frameMs);
    }
}

void workerMain() { if (g_mode == Mode::Sweep) sweepFrames(); else accelFrames(); }

// ---- start / stop -----------------------------------------------------------
void stopSimulation()
{
    const bool was = g_running.exchange(false);
    if (was && g_thread.joinable()) g_thread.join();
    if (g_host && g_host->clear_highlights)
        for (const SimTarget &t : g_targets)
            g_host->clear_highlights(g_ctx, &t.tgt);
    g_targets.clear();
    if (was) status("Simulation stopped.");
}

// Read the frame-tick pref shared by both modes.
void loadFrameMs(uint32_t token)
{
    int f = (int)readPrefU32(token, "live-cell-highlighter/intervalMs", 50);
    if (f < 16) f = 16; else if (f > 1000) f = 1000;
    g_frameMs = f;
}

void startSweep()
{
    if (!g_host) return;
    stopSimulation();

    TEUiContext c{};
    if (g_host->get_active_context(g_ctx, &c) != TE_UI_OK || c.active_map_id == 0) {
        status("Open a map editor first, then Start Sweep.");
        return;
    }
    TEUiMapDef def{};
    if (g_host->map_get_def(g_ctx, c.collection_token, c.active_map_id, &def) != TE_UI_OK
        || def.rows <= 0 || def.cols <= 0) {
        status("Could not read the active map definition.");
        return;
    }

    loadFrameMs(c.collection_token);
    g_sweepArgb = readPrefU32(c.collection_token, "live-cell-highlighter/color", 0);
    writeLastRun(c.collection_token, "live-cell-highlighter/lastRunUtc");

    SimTarget t;
    t.tgt = TEUiCellTarget{ c.collection_token, c.version_index, c.section_index, c.active_map_id };
    t.rows = def.rows; t.cols = def.cols;
    g_targets.clear();
    g_targets.push_back(t);

    g_mode = Mode::Sweep;
    g_running.store(true);
    g_thread = std::thread(workerMain);
    status("Live cell sweep started.");
}

// Enumerate every animatable map across all open collections (version 0).
struct Candidate { SimTarget t; std::string label; };

std::vector<Candidate> enumerateMaps()
{
    std::vector<Candidate> out;
    if (!g_host) return out;

    uint32_t tokens[64]; uint32_t ntok = 0;
    if (g_host->collection_tokens(g_ctx, tokens, 64, &ntok) != TE_UI_OK) return out;
    if (ntok > 64) ntok = 64;

    for (uint32_t ti = 0; ti < ntok; ++ti) {
        const uint32_t tok = tokens[ti];

        std::string collName = "Collection";
        char cn[128]; uint32_t cl = 0;
        if (g_host->collection_name(g_ctx, tok, cn, (uint32_t)sizeof cn, &cl) == TE_UI_OK
            && cl > 0 && cl < sizeof cn) { cn[cl] = '\0'; collName = cn; }

        uint32_t vcount = 0;
        if (g_host->version_count(g_ctx, tok, &vcount) != TE_UI_OK || vcount == 0) continue;
        const int version = 0;   // drive version 0 (any collection has one)

        uint32_t scount = 0;
        if (g_host->section_count(g_ctx, tok, &scount) != TE_UI_OK) continue;

        for (uint32_t s = 0; s < scount; ++s) {
            uint32_t mids[256]; uint32_t nm = 0;
            if (g_host->map_ids(g_ctx, tok, (int)s, mids, 256, &nm) != TE_UI_OK) continue;
            if (nm > 256) nm = 256;
            for (uint32_t mi = 0; mi < nm; ++mi) {
                const uint32_t mid = mids[mi];
                TEUiMapDef def{};
                if (g_host->map_get_def(g_ctx, tok, mid, &def) != TE_UI_OK) continue;
                if (def.rows <= 0 || def.cols <= 0) continue;

                std::string mapName = "map";
                char mn[160]; uint32_t ml = 0;
                if (g_host->map_name(g_ctx, tok, mid, mn, (uint32_t)sizeof mn, &ml) == TE_UI_OK
                    && ml > 0 && ml < sizeof mn) { mn[ml] = '\0'; mapName = mn; }

                Candidate cnd;
                cnd.t.tgt  = TEUiCellTarget{ tok, version, def.section_index, mid };
                cnd.t.rows = def.rows; cnd.t.cols = def.cols;
                char dims[24];
                std::snprintf(dims, sizeof dims, " (%dx%d)", def.rows, def.cols);
                cnd.label = collName + " - " + mapName + dims;
                out.push_back(std::move(cnd));
            }
        }
    }
    return out;
}

void loadAccelPrefs(uint32_t token)
{
    loadFrameMs(token);
    uint32_t cyc = readPrefU32(token, "live-cell-highlighter/cycleMs", 3000);
    if (cyc < 500) cyc = 500; else if (cyc > 60000) cyc = 60000;
    g_cycleMs = (double)cyc;
    uint32_t pct = readPrefU32(token, "live-cell-highlighter/maxSpread", 40);   // percent
    if (pct < 5) pct = 5; else if (pct > 100) pct = 100;
    g_maxSpread = (double)pct / 100.0;
    writeLastRun(token, "live-cell-highlighter/lastRunUtc");
}

void startAccelFallbackActiveMap()   // non-Windows: no picker -> active map
{
    TEUiContext c{};
    if (g_host->get_active_context(g_ctx, &c) != TE_UI_OK || c.active_map_id == 0) {
        status("Map picker is Windows-only; open a map editor to run the sim on it.");
        return;
    }
    TEUiMapDef def{};
    if (g_host->map_get_def(g_ctx, c.collection_token, c.active_map_id, &def) != TE_UI_OK
        || def.rows <= 0 || def.cols <= 0) {
        status("Could not read the active map definition.");
        return;
    }
    loadAccelPrefs(c.collection_token);
    SimTarget t;
    t.tgt = TEUiCellTarget{ c.collection_token, c.version_index, c.section_index, c.active_map_id };
    t.rows = def.rows; t.cols = def.cols;
    g_targets.clear();
    g_targets.push_back(t);
    g_mode = Mode::Accel;
    g_running.store(true);
    g_thread = std::thread(workerMain);
    status("Accel sim started on the active map (picker is Windows-only).");
}

void startAccel()
{
    if (!g_host) return;
    stopSimulation();

    std::vector<Candidate> cands = enumerateMaps();
    if (cands.empty()) {
        status("No open maps to simulate. Open a collection with maps first.");
        return;
    }

    std::vector<std::string> labels;
    labels.reserve(cands.size());
    for (const Candidate &c : cands) labels.push_back(c.label);

    std::vector<char> checked;
    const int rc = lchPickMaps(labels, checked);
    if (rc < 0) { startAccelFallbackActiveMap(); return; }   // no picker on this platform
    if (rc == 0) { status("Accel sim cancelled."); return; } // user cancelled

    g_targets.clear();
    for (size_t i = 0; i < cands.size() && i < checked.size(); ++i)
        if (checked[i]) g_targets.push_back(cands[i].t);

    if (g_targets.empty()) { status("No maps were selected."); return; }

    loadAccelPrefs(g_targets.front().tgt.collection_token);
    g_mode = Mode::Accel;
    g_running.store(true);
    g_thread = std::thread(workerMain);

    char msg[96];
    std::snprintf(msg, sizeof msg, "Accel sim started on %d map(s).", (int)g_targets.size());
    status(msg);
}

void nudgeActiveMap()
{
    if (!g_host) return;

    TEUiContext c{};
    if (g_host->get_active_context(g_ctx, &c) != TE_UI_OK || c.active_map_id == 0) {
        status("Open a map editor first, then Nudge.");
        return;
    }
    TEUiMapDef def{};
    if (g_host->map_get_def(g_ctx, c.collection_token, c.active_map_id, &def) != TE_UI_OK
        || def.rows <= 0 || def.cols <= 0) {
        status("Could not read the active map definition.");
        return;
    }
    if (g_host->begin_undo(g_ctx, c.collection_token, c.active_map_id,
                           "Nudge +1% (Live Cell Highlighter)") != TE_UI_OK) {
        status("Could not begin an undo step.");
        return;
    }
    int written = 0;
    for (int r = 0; r < def.rows; ++r)
        for (int col = 0; col < def.cols; ++col) {
            double v = 0.0;
            if (g_host->cell_read(g_ctx, c.collection_token, c.version_index,
                                  c.active_map_id, r, col, &v) != TE_UI_OK)
                continue;
            if (g_host->cell_write(g_ctx, c.collection_token, c.version_index,
                                   c.active_map_id, r, col, v * 1.01) == TE_UI_OK)
                ++written;
        }
    g_host->end_undo(g_ctx);

    char msg[96];
    std::snprintf(msg, sizeof msg, "Nudged %d cell(s) by +1%% (one undo step).", written);
    status(msg);
}

void toggleAxisFollow()
{
    if (!g_host) return;
    g_axisFollow = !g_axisFollow;
    if (g_host->set_axis_follow)
        g_host->set_axis_follow(g_ctx, g_axisFollow ? 1 : 0);
    status(g_axisFollow ? "Axis-follow highlight ON (table headers track the overlay)."
                        : "Axis-follow highlight OFF.");
}

// ---- descriptor -------------------------------------------------------------
const TEUiMenuItem kItems[] = {
    { "Live Cell Highlighter", "Start Sweep (active map)",     1, nullptr,
      TE_UICAP_READ_PREFS | TE_UICAP_WRITE_PREFS | TE_UICAP_READ_MAPDEF | TE_UICAP_VIEW_OVERLAY },
    { "Live Cell Highlighter", "Start Accel Sim (choose maps...)", 2, nullptr,
      TE_UICAP_READ_PREFS | TE_UICAP_WRITE_PREFS | TE_UICAP_READ_MAPDEF | TE_UICAP_VIEW_OVERLAY },
    { "Live Cell Highlighter", "Stop",                         3, nullptr,
      TE_UICAP_VIEW_OVERLAY },
    { "Live Cell Highlighter", "Nudge Active Map +1%",         4, nullptr,
      TE_UICAP_READ_MAPDEF | TE_UICAP_WRITE_CELLS },
    { "Live Cell Highlighter", "Toggle Axis Follow",           5, nullptr,
      TE_UICAP_VIEW_OVERLAY },
};

const TEUiPluginDescriptor kDesc = {
    TE_UIPLUGIN_ABI_MAJOR,
    TE_UIPLUGIN_ABI_MINOR,
    "live-cell-highlighter",
    "Live Cell Highlighter",
    "TuningEditor Examples",
    "1.2.0",
    TE_UICAP_READ_PREFS | TE_UICAP_WRITE_PREFS | TE_UICAP_READ_MAPDEF |
        TE_UICAP_WRITE_CELLS | TE_UICAP_VIEW_OVERLAY,
    kItems,
    (uint32_t)(sizeof kItems / sizeof kItems[0]),
};

} // namespace

// ---- exported entry points --------------------------------------------------
extern "C" {

TE_UIPLUGIN_EXPORT uint32_t TE_UIPLUGIN_CALL te_uiplugin_abi_version(void)
{
    return TE_UIPLUGIN_ABI_MAJOR;
}

TE_UIPLUGIN_EXPORT const TEUiPluginDescriptor* TE_UIPLUGIN_CALL te_uiplugin_describe(void)
{
    return &kDesc;
}

TE_UIPLUGIN_EXPORT int TE_UIPLUGIN_CALL te_uiplugin_init(const TEUiHostApi *host, void *host_ctx)
{
    if (!host) return TE_UI_ERR_BAD_INPUT;
    if (host->struct_size < sizeof(TEUiHostApi)) return TE_UI_ERR_ABI;
    g_host = host;
    g_ctx  = host_ctx;
    logmsg(TE_UI_LOG_INFO, "Live Cell Highlighter initialised.");
    return TE_UI_OK;
}

TE_UIPLUGIN_EXPORT void TE_UIPLUGIN_CALL te_uiplugin_invoke(uint32_t command_id)
{
    switch (command_id) {
        case 1: startSweep();     break;
        case 2: startAccel();     break;
        case 3: stopSimulation(); break;
        case 4: nudgeActiveMap(); break;
        case 5: toggleAxisFollow(); break;
        default:                  break;
    }
}

TE_UIPLUGIN_EXPORT void TE_UIPLUGIN_CALL te_uiplugin_event(const TEUiEvent *event)
{
    if (!event) return;
    switch (event->type) {
        case TE_UI_EVENT_DATA_CHANGED:
            logmsg(TE_UI_LOG_DEBUG, "DATA_CHANGED received.");
            break;
        case TE_UI_EVENT_COLLECTION_CLOSED:
            // If any running target belongs to the closed collection, stop.
            if (g_running.load())
                for (const SimTarget &t : g_targets)
                    if (t.tgt.collection_token == event->collection_token) {
                        stopSimulation();
                        break;
                    }
            break;
        default:
            break;
    }
}

TE_UIPLUGIN_EXPORT void TE_UIPLUGIN_CALL te_uiplugin_shutdown(void)
{
    stopSimulation();
    g_host = nullptr;
    g_ctx  = nullptr;
}

} // extern "C"
