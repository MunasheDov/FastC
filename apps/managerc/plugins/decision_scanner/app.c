#include "fastc.h"
#include "project_view.h"
#include "decision_scan.h"
#include "app_state.h"

/* Hot-reloadable Decision Scanner auxiliary plugin.
 *
 * Reads revision-bound raw diff/log/notes from ProjectView (zero OS/filesystem
 * calls), runs the shared pure-C scanner core (`include/decision_scan.h`),
 * merges Host triage status/notes, and serves live ProjectDecision cards via
 * `plugin_query("decisions", ...)`.
 */

static DecisionCollector g_collector;
static ProjectDecision g_raw_items[DECISION_COLLECT_MAX];
static int g_raw_count = 0;
static int g_raw_total = 0;
static u64 g_cached_raw_hash = 0;
static DecisionVendorDepSummary g_vendor_deps[DECISION_VENDOR_DEPS_MAX];
static ProjectDecision g_scanned_items[PROJECT_DECISIONS_MAX];
static int g_scanned_count = 0;
static int g_scanned_total = 0;
static u64 g_cached_revision = 0;

static u64 compute_raw_inputs_hash(const ProjectView *view) {
    if (!view) return 0;
    u64 h = FNV1A_64_OFFSET;
    h = fnv1a_bytes(h, &view->decision_raw_diff_len, sizeof view->decision_raw_diff_len);
    h = fnv1a_bytes(h, &view->decision_raw_log_len, sizeof view->decision_raw_log_len);
    h = fnv1a_bytes(h, &view->decision_raw_notes_len, sizeof view->decision_raw_notes_len);
    if (view->decision_raw_diff_len > 0) {
        h = fnv1a_bytes(h, view->decision_raw_diff, (usize)view->decision_raw_diff_len);
    }
    if (view->decision_raw_log_len > 0) {
        h = fnv1a_bytes(h, view->decision_raw_log, (usize)view->decision_raw_log_len);
    }
    if (view->decision_raw_notes_len > 0) {
        h = fnv1a_bytes(h, view->decision_raw_notes, (usize)view->decision_raw_notes_len);
    }
    return h ? h : 1ULL;
}

static void run_plugin_scan(AppState *state, const ProjectView *view) {
    g_collector.count = 0;
    g_collector.total_found = 0;
    if (!view || (view->decision_raw_diff_len == 0 && view->decision_raw_log_len == 0 &&
                  view->decision_raw_notes_len == 0 && view->decision_count == 0)) {
        g_raw_count = 0;
        g_raw_total = 0;
        g_cached_raw_hash = 0;
        g_scanned_count = 0;
        g_scanned_total = 0;
        if (view) g_cached_revision = view->decision_revision;
        if (state && view) {
            state->scanned_rev = view->decision_revision;
            state->count = 0;
            state->total_found = 0;
        }
        return;
    }

    u64 raw_hash = compute_raw_inputs_hash(view);
    if (raw_hash != g_cached_raw_hash) {
        dscan_run(&g_collector, g_vendor_deps,
                  view->decision_raw_diff, (usize)view->decision_raw_diff_len,
                  view->decision_raw_log, (usize)view->decision_raw_log_len,
                  view->decision_raw_notes, (usize)view->decision_raw_notes_len,
                  NULL, NULL);
        g_raw_count = g_collector.count;
        g_raw_total = g_collector.total_found;
        for (int i = 0; i < g_raw_count; ++i) g_raw_items[i] = g_collector.items[i];
        g_cached_raw_hash = raw_hash;
    } else {
        g_collector.count = g_raw_count;
        g_collector.total_found = g_raw_total;
        for (int i = 0; i < g_raw_count; ++i) g_collector.items[i] = g_raw_items[i];
    }

    /* Carry over Host-enriched details (e.g., README descriptions read from disk for DEP)
     * and merge any truncated tail items when raw diff exceeded 128 KiB. */
    for (int i = 0; i < view->decision_count && i < PROJECT_DECISIONS_MAX; ++i) {
        const ProjectDecision *host_item = &view->decisions[i];
        int found = -1;
        for (int j = 0; j < g_collector.count; ++j) {
            if (g_collector.items[j].fingerprint == host_item->fingerprint) {
                found = j;
                break;
            }
        }
        if (found >= 0) {
            g_collector.items[found].status = host_item->status;
            s8_copy_z(s8_from_cstr(host_item->note),
                      g_collector.items[found].note, sizeof g_collector.items[found].note);
            if (host_item->category == PROJECT_DECISION_DEP &&
                cstr_len(host_item->detail) > cstr_len(g_collector.items[found].detail)) {
                s8_copy_z(s8_from_cstr(host_item->detail),
                          g_collector.items[found].detail, sizeof g_collector.items[found].detail);
            }
        } else if (view->decision_raw_truncated && g_collector.count < DECISION_COLLECT_MAX) {
            g_collector.items[g_collector.count++] = *host_item;
            g_collector.total_found++;
        }
    }

    dscan_sort_decisions(g_collector.items, g_collector.count);

    int out_count = Min(g_collector.count, PROJECT_DECISIONS_MAX);
    for (int i = 0; i < out_count; ++i) g_scanned_items[i] = g_collector.items[i];
    g_scanned_count = out_count;
    g_scanned_total = g_collector.total_found;
    g_cached_revision = view->decision_revision;

    if (state) {
        state->scanned_rev = view->decision_revision;
        state->count = g_scanned_count;
        state->total_found = g_scanned_total;
        state->scan_generation++;
    }
}

void plugin_setup(AppState *state, const HostAPI *host) {
    g_cached_revision = 0;
    g_cached_raw_hash = 0;
    g_raw_count = 0;
    g_raw_total = 0;
    g_scanned_count = 0;
    g_scanned_total = 0;
    if (host && host->project && host->project->view) {
        run_plugin_scan(state, host->project->view);
    }
}

void plugin_on_reload(AppState *state, const HostAPI *host) {
    if (state) state->scanned_rev = 0;
    g_cached_revision = 0;
    g_cached_raw_hash = 0;
    if (host && host->project && host->project->view) {
        run_plugin_scan(state, host->project->view);
    }
}

void plugin_tick(AppState *state, const HostAPI *host) {
    if (!host || !host->project || !host->project->view) return;
    const ProjectView *view = host->project->view;
    if (g_cached_revision != view->decision_revision ||
        (state && state->scanned_rev != view->decision_revision)) {
        run_plugin_scan(state, view);
    }
}

i32 plugin_query(AppState *state, const HostAPI *host, const char *topic,
                 void *dst, u64 cap, u64 *out_size) {
    if (out_size) *out_size = 0;
    if (!topic) return 0;
    const ProjectView *view = (host && host->project) ? host->project->view : NULL;
    if (view && (g_cached_revision != view->decision_revision ||
                 (state && state->scanned_rev != view->decision_revision))) {
        run_plugin_scan(state, view);
    }

    if (cstr_eq(topic, "decisions")) {
        if (!dst || cap < sizeof(ProjectDecision)) {
            if (out_size) *out_size = (u64)g_scanned_count * sizeof(ProjectDecision);
            return g_scanned_count > 0 ? 1 : 0;
        }
        int max_items = (int)(cap / sizeof(ProjectDecision));
        int copy_count = Min(g_scanned_count, max_items);
        ProjectDecision *out = (ProjectDecision *)dst;
        for (int i = 0; i < copy_count; ++i) out[i] = g_scanned_items[i];
        if (out_size) *out_size = (u64)copy_count * sizeof(ProjectDecision);
        return 1;
    }

    if (cstr_eq(topic, "meta")) {
        if (dst && cap >= 3u * sizeof(i32)) {
            i32 *out = (i32 *)dst;
            out[0] = g_scanned_count;
            out[1] = g_scanned_total;
            out[2] = state ? state->scan_generation : 0;
            if (out_size) *out_size = 3u * sizeof(i32);
            return 1;
        }
        return 0;
    }

    return 0;
}
