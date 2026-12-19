#ifndef MANAGERC_PALETTE_H
#define MANAGERC_PALETTE_H

#include "fastc_text.h"

/* Modal IDs are declared in app.c (MODAL_NONE..MODAL_CONFIRM). */

typedef enum {
    CMD_NONE = 0,
    CMD_SET_METRIC,
    CMD_SET_COLOR_MODE,
    CMD_SHOW_ALL_HIDDEN,
    CMD_HIDE_CURRENT_FILE,
    CMD_HIDE_CURRENT_FOLDER,
    CMD_UNHIDE_SLOT,
    CMD_ZOOM_ROOT,
    CMD_NAV_BACK,
    CMD_NAV_FORWARD,
    CMD_OPEN_PROJECT,
    CMD_QUICK_JUMP,
    CMD_FIND_IN_PANE,
    CMD_REFRESH_GIT,
    CMD_PANE_SPLIT_RIGHT,
    CMD_PANE_SPLIT_DOWN,
    CMD_PANE_CLOSE,
    CMD_PANE_COMPARE_TREEMAPS,
    CMD_PANE_SET_VIEW,
    CMD_PANE_FLOAT_TOGGLE,
    CMD_TAB_NEW,
    CMD_TAB_CLOSE,
    CMD_TAB_REOPEN,
    CMD_TAB_NEXT,
    CMD_TAB_PREV,
    CMD_TOGGLE_FILE_RAIL,
    CMD_OPEN_MILLER_VIEW,
    CMD_COPY_VIEW_URI,
    CMD_TOGGLE_DECISIONS,
    CMD_DECISION_CHECKPOINT,
    CMD_DECISION_COPY_REDIRECTS,
    CMD_DECISION_ACCEPT_ALL,
    CMD_SIM_FAKE_EDIT,
    CMD_SIM_FAKE_UNTRACKED,
    CMD_SIM_FAKE_COMMIT,
    CMD_SIM_FAKE_DISCARD,
    CMD_SIM_SHOWCASE,
    CMD_SIM_CLEAR,
    CMD_HOST_OPEN_OVERLAY,
    CMD_HOST_CONTROL_PANEL,
    CMD_UPDATE_SERVER_PANEL,
    CMD_UPDATER_CHECK,
    CMD_UPDATER_APPLY,
    CMD_HOST_RESTART_APP,
    CMD_HOST_RESTART_PREVIEW,
    CMD_HOST_SWITCH_APP,
    CMD_HOST_LAUNCH_WINDOW,
    CMD_HOST_PREVIEW_APP,
} ManagerCommandId;

typedef struct {
    ManagerCommandId id;
    i32 argument;
    const char *title;
    const char *shortcut;
} ManagerCommandSpec;

static const ManagerCommandSpec STATIC_COMMANDS[] = {
    { CMD_SET_METRIC,          METRIC_CODE_LINES,   "Metric: Code lines",              "" },
    { CMD_SET_METRIC,          METRIC_BYTES,        "Metric: Bytes",                   "" },
    { CMD_SET_COLOR_MODE,      COLOR_FILE_TYPE,     "Color: File type",                "" },
    { CMD_SET_COLOR_MODE,      COLOR_DIRECTORY,     "Color: Directory",                "" },
    { CMD_SET_COLOR_MODE,      COLOR_ACTIVITY_HEAT, "Color: Activity heat",            "" },
    { CMD_SET_COLOR_MODE,      COLOR_RECENCY,       "Color: Recency",                  "" },
    { CMD_SET_COLOR_MODE,      COLOR_GIT_DIFF,      "Color: Git diff",                 "" },
    { CMD_SET_COLOR_MODE,      COLOR_COUPLING,      "Color: Coupling",                 "" },
    { CMD_SET_COLOR_MODE,      COLOR_LINT_HEAT,     "Color: Linter",                   "" },
    { CMD_ZOOM_ROOT,           0,                   "Navigation: Zoom to Project Root", "" },
    { CMD_NAV_BACK,            0,                   "Navigation: Back",                "Alt+Left" },
    { CMD_NAV_FORWARD,         0,                   "Navigation: Forward",             "Alt+Right" },
    { CMD_SHOW_ALL_HIDDEN,     0,                   "Filter: Show All Hidden Items",   "" },
    { CMD_HIDE_CURRENT_FILE,   0,                   "Filter: Hide Current File",       "" },
    { CMD_HIDE_CURRENT_FOLDER, 0,                   "Filter: Hide Current Folder",     "" },
    { CMD_QUICK_JUMP,          0,                   "Jump: Go to File or Folder",      "Ctrl+P" },
    { CMD_FIND_IN_PANE,        0,                   "Pane: Find in Active Pane",       "Ctrl+F" },
    { CMD_OPEN_PROJECT,          0,                   "Project: Open Project",           "Ctrl+O" },
    { CMD_REFRESH_GIT,           0,                   "Project: Refresh Git Metadata",   "" },
    { CMD_PANE_SPLIT_RIGHT,      0,                   "Pane: Split Right",               "" },
    { CMD_PANE_SPLIT_DOWN,       0,                   "Pane: Split Down",                "" },
    { CMD_PANE_CLOSE,            0,                   "Pane: Close Active Pane",         "" },
    { CMD_PANE_FLOAT_TOGGLE,     0,                   "Pane: Float / Dock Active Pane",  "" },
    { CMD_PANE_COMPARE_TREEMAPS, 0,                   "Pane: Compare Two Treemaps",      "" },
    { CMD_TAB_NEW,               0,                   "Tab: New Tab",                    "Ctrl+T" },
    { CMD_TAB_CLOSE,             0,                   "Tab: Close Tab",                  "Ctrl+W" },
    { CMD_TAB_REOPEN,            0,                   "Tab: Reopen Closed Tab",          "Ctrl+Shift+T" },
    { CMD_TAB_NEXT,              0,                   "Tab: Next Tab",                   "Ctrl+Tab" },
    { CMD_TAB_PREV,              0,                   "Tab: Previous Tab",               "Ctrl+Shift+Tab" },
    { CMD_TOGGLE_FILE_RAIL,      0,                   "View: Toggle File Sidebar",       "Ctrl+B" },
    { CMD_OPEN_MILLER_VIEW,      0,                   "View: Open Miller Columns",       "miller://" },
    { CMD_COPY_VIEW_URI,         0,                   "View: Copy Current View URI",     "" },
    { CMD_PANE_SET_VIEW,         VIEW_SOURCE,         "Pane: View Source",               "" },
    { CMD_PANE_SET_VIEW,         VIEW_GIT_DIFF,       "Pane: View Git Diff",             "" },
    { CMD_PANE_SET_VIEW,         VIEW_METRICS_TABLE,  "Pane: View Metrics Table",        "" },
    { CMD_PANE_SET_VIEW,         VIEW_FILES,          "Pane: View Files",                "" },
    { CMD_PANE_SET_VIEW,         VIEW_DECISIONS,      "Pane: View Decision Inbox",       "" },
    { CMD_TOGGLE_DECISIONS,      0,                   "View: Toggle Decision Inbox",     "Ctrl+D" },
    { CMD_DECISION_CHECKPOINT,   0,                   "Decisions: Mark Checkpoint at HEAD", "" },
    { CMD_DECISION_COPY_REDIRECTS, 0,                 "Decisions: Copy Redirects & Questions", "" },
    { CMD_DECISION_ACCEPT_ALL,   0,                   "Decisions: Accept All Pending",   "" },
    { CMD_SIM_FAKE_EDIT,         0,                   "Sim: Fake Edit (Hovered / Next File)", "Ctrl+Shift+E" },
    { CMD_SIM_FAKE_UNTRACKED,    0,                   "Sim: Fake Untracked File",        "" },
    { CMD_SIM_FAKE_COMMIT,       0,                   "Sim: Fake Commit (Seal Dirty Tiles)", "Ctrl+Shift+G" },
    { CMD_SIM_FAKE_DISCARD,      0,                   "Sim: Fake Discard (Fade Dirty Tiles)", "" },
    { CMD_SIM_SHOWCASE,          0,                   "Sim: Play Agent Edit & Commit Showcase", "Ctrl+Shift+D" },
    { CMD_SIM_CLEAR,             0,                   "Sim: Clear Fake Git Events",      "" },
    { CMD_HOST_CONTROL_PANEL,    0,                   "Host: Control Panel & Event Log", "" },
    { CMD_UPDATE_SERVER_PANEL,   0,                   "Updates: Self-Hosted Update Server", "" },
    { CMD_UPDATER_CHECK,         0,                   "Updates: Check for Updates", "" },
    { CMD_UPDATER_APPLY,         0,                   "Updates: Download / Apply & Restart", "" },
    { CMD_HOST_OPEN_OVERLAY,     0,                   "Host: Open App Switcher Overlay", "Ctrl+Alt+P" },
    { CMD_HOST_RESTART_APP,      0,                   "Host: Restart Active App (Fresh State)", "" },
    { CMD_HOST_RESTART_PREVIEW,  0,                   "App: Restart Live Preview (Fresh State)", "" },
};

enum {
    PALETTE_MAX_RESULTS = 64,
    PALETTE_PATH_POOL_MAX = 1024 * 1024,
    PALETTE_DYNAMIC_CMD_MAX = 64,
};

enum {
    PAL_RES_NODE = 0,
    PAL_RES_TAB = 1,
    PAL_RES_RECENT_PROJ = 2,
    PAL_RES_CMD = 3,
    PAL_RES_SETTING = 4,
};

typedef struct {
    i32 score;
    i32 node_index;
    ManagerCommandId command_id;
    i32 argument;
    u8 is_dir;
    u8 result_kind;
    char title[128];
    char subtitle[128];
    char shortcut[24];
} PaletteResult;

typedef struct {
    u64 path_tree_revision;
    int path_count;
    i32 scratch_parents[PROJECT_TREE_MAX];
    u32 scratch_name_offsets[PROJECT_TREE_MAX];
    u16 scratch_name_lengths[PROJECT_TREE_MAX];
    u32 path_offset[PROJECT_TREE_MAX];
    u16 path_length[PROJECT_TREE_MAX];
    char path_pool[PALETTE_PATH_POOL_MAX];

    int query_modal;
    u64 query_tree_revision;
    u64 query_hidden_sig;
    u32 query_host_rev;
    char cached_query[256];

    int match_count;
    PaletteResult matches[PALETTE_MAX_RESULTS];
    int mouse_choice;
    f32 last_mouse_x;
    f32 last_mouse_y;
} PaletteCache;

static PaletteCache g_palette;

static void palette_open(AppState *state, int modal_mode) {
    state->modal = modal_mode;
    state->palette_init = 1;
    state->palette_query[0] = '\0';
    state->palette_cursor = 0;
    state->palette_choice = 0;
    state->palette_first = 0;
    state->palette_select_all = 0;
    state->palette_matches = 0;
    g_palette.mouse_choice = -1;
    g_palette.query_modal = 0;
}

static void palette_open_with_query(AppState *state, int modal_mode, const char *initial_query) {
    palette_open(state, modal_mode);
    if (initial_query && initial_query[0]) {
        StrBuf qb = sb_from_buf((char *)state->palette_query, sizeof(state->palette_query));
        sb_cstr(&qb, initial_query);
        state->palette_cursor = (i32)qb.len;
    }
}

static void manager_jump_to_node(App *app, AppState *state, const ProjectAPI *api, int node_index) {
    const ProjectView *view = api->view;
    if (!view || node_index < 0 || node_index >= view->tree_count) return;
    if (view->tree[node_index].is_dir) {
        int tp = pane_primary_treemap(state);
        if (tp < 0) tp = Clamp(0, state->active_pane, PANE_MAX - 1);
        nav_zoom_treemap(app, state, api, tp, node_index);
        return;
    }
    TargetRef tref = target_from_node(view, node_index, 0);
    u32 ctx = action_build_context(state, view, state->active_pane, tref);
    ActionInvocation inv = {
        .verb = ACT_OPEN,
        .placement = PLACE_IN_PLACE,
        .target = tref,
        .source_pane = state->active_pane,
    };
    action_dispatch(app, state, api, ctx, inv);
}

static void manager_execute_command(App *app, AppState *state, const ProjectAPI *api,
                                    ManagerCommandId command_id, i32 argument) {
    const ProjectView *view = api->view;
    switch (command_id) {
        case CMD_SET_METRIC: {
            i32 clamped = Clamp(0, argument, METRIC_COUNT - 1);
            int primary = pane_primary_treemap(state);
            if (state->metric != clamped || (primary >= 0 && state->pane_metric[primary] != clamped)) {
                undo_push(app, &state->metric, sizeof(state->metric));
                if (primary >= 0 && primary < PANE_MAX) {
                    undo_push(app, &state->pane_metric[primary], sizeof(state->pane_metric[primary]));
                    state->pane_metric[primary] = clamped;
                    tm_rpc_sync_pane(app, primary, clamped, -1, -1, -1, -1, 2);
                }
                state->metric = clamped;
                state->preview_metric = clamped;
                undo_commit(app);
            }
        } break;
        case CMD_SET_COLOR_MODE: {
            i32 clamped = Clamp(0, argument, COLOR_MODE_COUNT - 1);
            int primary = pane_primary_treemap(state);
            if (state->color_mode != clamped || (primary >= 0 && state->pane_color[primary] != clamped)) {
                undo_push(app, &state->color_mode, sizeof(state->color_mode));
                if (primary >= 0 && primary < PANE_MAX) {
                    undo_push(app, &state->pane_color[primary], sizeof(state->pane_color[primary]));
                    state->pane_color[primary] = clamped;
                    tm_rpc_sync_pane(app, primary, -1, clamped, -1, -1, -1, 2);
                }
                state->color_mode = clamped;
                state->preview_color = clamped;
                undo_commit(app);
            }
        } break;
        case CMD_SHOW_ALL_HIDDEN: {
            tm_unhide_all(app, state);
        } break;
        case CMD_HIDE_CURRENT_FILE: {
            int node_index = tm_find_by_relpath(view, view->selected);
            if (node_index > 0) tm_hide_node(app, state, node_index);
        } break;
        case CMD_HIDE_CURRENT_FOLDER: {
            if (state->treemap_zoom > 0 && state->treemap_zoom < view->tree_count) {
                int target = state->treemap_zoom;
                int parent = view->tree[target].parent;
                nav_zoom_treemap(app, state, api, pane_primary_treemap(state), parent >= 0 ? parent : 0);
                tm_hide_node(app, state, target);
            }
        } break;
        case CMD_UNHIDE_SLOT: {
            tm_unhide_at(app, state, argument);
        } break;
        case CMD_ZOOM_ROOT: {
            nav_zoom_treemap(app, state, api, pane_primary_treemap(state), 0);
        } break;
        case CMD_NAV_BACK: {
            nav_step(app, state, api, -1);
        } break;
        case CMD_NAV_FORWARD: {
            nav_step(app, state, api, +1);
        } break;
        case CMD_OPEN_PROJECT: {
            state->picker_init = 1;
            state->modal = MODAL_OPEN_PROJECT;
            state->path[0] = state->choice = state->failed = 0;
        } break;
        case CMD_QUICK_JUMP: {
            palette_open(state, MODAL_QUICK_JUMP);
        } break;
        case CMD_FIND_IN_PANE: {
            pane_ensure_init(state);
            int ap = Clamp(0, state->active_pane, PANE_MAX - 1);
            int av = pane_is_leaf_kind(state->pane_kind[ap]) ? state->pane_view[ap] : -1;
            if (pane_is_treemap_view(av)) {
                tm_bridge_start_find(app, ap, 0);
            } else if (av == VIEW_SOURCE) {
                state->finding = 1;
                state->find_all = 1;
                state->source_focus = 1;
            } else {
                palette_open(state, MODAL_QUICK_JUMP);
            }
        } break;
        case CMD_REFRESH_GIT: {
            if (api->request) api->request("git-refresh");
        } break;
        case CMD_PANE_SPLIT_RIGHT: {
            pane_split_clone(app, state, state->active_pane, PANE_SPLIT_H, 0.5f);
        } break;
        case CMD_PANE_SPLIT_DOWN: {
            pane_split_clone(app, state, state->active_pane, PANE_SPLIT_V, 0.5f);
        } break;
        case CMD_PANE_CLOSE: {
            pane_ensure_init(state);
            pane_close_leaf(app, state, state->active_pane);
        } break;
        case CMD_PANE_COMPARE_TREEMAPS: {
            pane_ensure_init(state);
            int tm_kind = view_kind_treemap();
            if (tm_kind < 0) break;
            int target = state->active_pane;
            if (!pane_is_treemap_view(state->pane_view[target])) {
                pane_undo_push(app, state);
                state->pane_view[target] = tm_kind;
                state->pane_preview_view[target] = tm_kind;
                pane_sync_flags(state);
                undo_commit(app);
            }
            int created = pane_split_node(app, state, target, PANE_SPLIT_H, tm_kind, 0.5f);
            if (created >= 0) {
                state->pane_color[created] = (state->pane_color[target] == COLOR_FILE_TYPE)
                                             ? COLOR_ACTIVITY_HEAT : COLOR_FILE_TYPE;
                tm_rpc_sync_pane(app, created, state->pane_metric[created], state->pane_color[created],
                                 state->pane_zoom[created], state->pane_hide_wrappers[created],
                                 state->pane_hide_binaries[created], 0);
            }
        } break;
        case CMD_PANE_SET_VIEW: {
            pane_ensure_init(state);
            int target = state->active_pane;
            int max_views = Max(VIEW_KIND_COUNT, g_view_registry.total_views);
            i32 clamped = Clamp(0, argument, max_views - 1);
            if (target >= 0 && target < PANE_MAX && pane_is_leaf_kind(state->pane_kind[target]) &&
                state->pane_view[target] != clamped) {
                pane_undo_push(app, state);
                state->pane_view[target] = clamped;
                state->pane_preview_view[target] = clamped;
                int at = state->pane_active_tab[target];
                if (at >= 0 && at < TAB_MAX && state->tab_pane[at] == target) {
                    state->tab_view[at] = clamped;
                    state->tab_node[at] = 0;
                    state->tab_path_hash[at] = 0;
                }
                pane_sync_flags(state);
                undo_commit(app);
            }
        } break;
        case CMD_PANE_FLOAT_TOGGLE: {
            pane_ensure_init(state);
            int target = state->active_pane;
            if (target >= 0 && target < PANE_MAX) {
                if (state->pane_kind[target] == PANE_FLOATING) {
                    pane_dock_floating(app, state, target);
                } else {
                    pane_float_active(app, state, api, target);
                }
            }
        } break;
        case CMD_TAB_NEW: {
            tab_open_default_in_pane(app, state, api, state->active_pane);
        } break;
        case CMD_TAB_CLOSE: {
            tab_close(app, state, api, state->active_pane, state->pane_active_tab[state->active_pane]);
        } break;
        case CMD_TAB_REOPEN: {
            tab_reopen_closed(app, state, api);
        } break;
        case CMD_TAB_NEXT: {
            tab_cycle(app, state, api, state->active_pane, +1);
        } break;
        case CMD_TAB_PREV: {
            tab_cycle(app, state, api, state->active_pane, -1);
        } break;
        case CMD_TOGGLE_FILE_RAIL: {
            undo_push(app, &state->hide_file_rail, sizeof(state->hide_file_rail));
            state->hide_file_rail = !state->hide_file_rail;
            undo_commit(app);
        } break;
        case CMD_OPEN_MILLER_VIEW: {
            ViewURI mu;
            if (view_uri_parse("miller://", &mu)) {
                view_uri_navigate(app, state, api, state->active_pane, &mu, VIEW_NAV_IN_PLACE);
            }
        } break;
        case CMD_COPY_VIEW_URI: {
            if (app && app->host && app->host->set_clipboard) {
                char uri_buf[320];
                view_uri_format_pane(view, state, state->active_pane, uri_buf, (int)sizeof uri_buf);
                if (uri_buf[0]) app->host->set_clipboard(uri_buf);
            }
        } break;
        case CMD_TOGGLE_DECISIONS: {
            pane_toggle_decisions_view(app, state);
        } break;
        case CMD_DECISION_CHECKPOINT: {
            if (api->request && view->decision_head[0]) {
                api->request("decision-checkpoint");
                decision_tx_bump(app, state, api);
            }
        } break;
        case CMD_DECISION_COPY_REDIRECTS: {
            DecisionDataSource src;
            decision_resolve_source(app, view, &src);
            decision_copy_redirects(app, state, &src);
        } break;
        case CMD_DECISION_ACCEPT_ALL: {
            DecisionDataSource src;
            decision_resolve_source(app, view, &src);
            u64 pending_mask = 0;
            int total = Clamp(0, src.count, PROJECT_DECISIONS_MAX);
            for (int index = 0; index < total; ++index) {
                if (src.items && src.items[index].status == PROJECT_DECISION_PENDING) {
                    pending_mask |= (1ULL << (u32)index);
                }
            }
            if (pending_mask) {
                decision_send_batch(api, &src, pending_mask, "accept", "");
                decision_tx_bump(app, state, api);
                state->decision_sel_mask = 0;
            }
        } break;
        case CMD_SIM_FAKE_EDIT: {
            tm_bridge_sim(app, state, TM_SIM_EDIT);
        } break;
        case CMD_SIM_FAKE_UNTRACKED: {
            tm_bridge_sim(app, state, TM_SIM_UNTRACKED);
        } break;
        case CMD_SIM_FAKE_COMMIT: {
            tm_bridge_sim(app, state, TM_SIM_COMMIT);
        } break;
        case CMD_SIM_FAKE_DISCARD: {
            tm_bridge_sim(app, state, TM_SIM_DISCARD);
        } break;
        case CMD_SIM_SHOWCASE: {
            tm_bridge_sim(app, state, TM_SIM_SHOWCASE);
        } break;
        case CMD_SIM_CLEAR: {
            tm_bridge_sim(app, state, TM_SIM_CLEAR);
        } break;
        case CMD_HOST_CONTROL_PANEL: {
            pane_open_or_focus_plugin(app, state, api, "host_control");
        } break;
        case CMD_UPDATE_SERVER_PANEL: {
            pane_open_or_focus_plugin(app, state, api, "update_server");
        } break;
        case CMD_UPDATER_CHECK: {
            if (app && app->host && app->host->updater && app->host->updater->check_now) {
                app->host->updater->check_now();
            }
        } break;
        case CMD_UPDATER_APPLY: {
            const UpdaterAPI *u = (app && app->host) ? app->host->updater : NULL;
            const UpdaterView *uv = u ? u->view : NULL;
            if (u && uv) {
                if (uv->state == UPDATER_READY_RESTART && u->apply_and_restart) u->apply_and_restart();
                else if (uv->state == UPDATER_AVAILABLE && u->download) u->download();
                else if (u->check_now) u->check_now();
            }
        } break;
        case CMD_HOST_OPEN_OVERLAY: {
            if (app && app->host && app->host->control && app->host->control->open_overlay) {
                app->host->control->open_overlay();
            }
        } break;
        case CMD_HOST_RESTART_APP: {
            if (app && app->host && app->host->control && app->host->control->restart_app) {
                app->host->control->restart_app();
            }
        } break;
        case CMD_HOST_RESTART_PREVIEW: {
            if (app && app->host && app->host->control && app->host->control->preview_restart) {
                app->host->control->preview_restart();
            }
        } break;
        case CMD_HOST_SWITCH_APP: {
            const HostControlAPI *ctrl = (app && app->host) ? app->host->control : NULL;
            const HostControlView *hv = ctrl ? ctrl->view : NULL;
            if (ctrl && hv && ctrl->switch_app && argument >= 0 && argument < (i32)hv->app_count) {
                ctrl->switch_app(hv->apps[argument].path);
            }
        } break;
        case CMD_HOST_LAUNCH_WINDOW: {
            const HostControlAPI *ctrl = (app && app->host) ? app->host->control : NULL;
            const HostControlView *hv = ctrl ? ctrl->view : NULL;
            if (ctrl && hv && ctrl->launch_window && argument >= 0 && argument < (i32)hv->app_count) {
                ctrl->launch_window(hv->apps[argument].path);
            }
        } break;
        case CMD_HOST_PREVIEW_APP: {
            const HostControlAPI *ctrl = (app && app->host) ? app->host->control : NULL;
            const HostControlView *hv = ctrl ? ctrl->view : NULL;
            if (ctrl && hv && ctrl->preview_load && argument >= 0 && argument < (i32)hv->app_count) {
                ctrl->preview_load(hv->apps[argument].path);
                pane_open_or_focus_plugin(app, state, api, "applet_preview");
            }
        } break;
        default: break;
    }
}

/* Build flat relative paths for every tree node iteratively using parent < child order. */
static void palette_ensure_paths(const ProjectView *view) {
    if (!view || view->tree_count <= 0) {
        g_palette.path_count = 0;
        return;
    }
    if (g_palette.path_tree_revision == view->tree_revision && g_palette.path_count == view->tree_count)
        return;

    prof_begin("palette_build_paths");
    int count = view->tree_count;
    if (count > PROJECT_TREE_MAX) count = PROJECT_TREE_MAX;
    for (int index = 0; index < count; ++index) {
        g_palette.scratch_parents[index] = view->tree[index].parent;
        g_palette.scratch_name_offsets[index] = view->tree[index].name_off;
        g_palette.scratch_name_lengths[index] = view->tree[index].name_len;
    }
    g_palette.path_count = fastc_build_relpaths(
        g_palette.scratch_parents,
        g_palette.scratch_name_offsets,
        g_palette.scratch_name_lengths,
        view->tree_names,
        PROJECT_TREE_NAMES_MAX,
        count,
        g_palette.path_offset,
        g_palette.path_length,
        g_palette.path_pool,
        PALETTE_PATH_POOL_MAX);
    g_palette.path_tree_revision = view->tree_revision;
    prof_end();
}

static void palette_insert_result(const PaletteResult *candidate) {
    int count = g_palette.match_count;
    if (count == PALETTE_MAX_RESULTS && candidate->score <= g_palette.matches[count - 1].score)
        return;
    int insert_at = count < PALETTE_MAX_RESULTS ? count : count - 1;
    while (insert_at > 0 && candidate->score > g_palette.matches[insert_at - 1].score) {
        g_palette.matches[insert_at] = g_palette.matches[insert_at - 1];
        insert_at--;
    }
    g_palette.matches[insert_at] = *candidate;
    if (count < PALETTE_MAX_RESULTS) g_palette.match_count = count + 1;
}

static ActionId palette_action_for_cmd(ManagerCommandId id) {
    switch (id) {
        case CMD_NAV_BACK:         return ACT_NAV_BACK;
        case CMD_NAV_FORWARD:      return ACT_NAV_FORWARD;
        case CMD_QUICK_JUMP:       return ACT_QUICK_JUMP;
        case CMD_FIND_IN_PANE:     return ACT_FIND;
        case CMD_OPEN_PROJECT:     return ACT_OPEN_PROJECT;
        case CMD_TAB_NEW:          return ACT_TAB_NEW;
        case CMD_TAB_CLOSE:        return ACT_TAB_CLOSE;
        case CMD_TAB_REOPEN:       return ACT_TAB_REOPEN;
        case CMD_TAB_NEXT:         return ACT_TAB_NEXT;
        case CMD_TAB_PREV:         return ACT_TAB_PREV;
        case CMD_TOGGLE_FILE_RAIL: return ACT_TOGGLE_FILE_RAIL;
        case CMD_TOGGLE_DECISIONS: return ACT_TOGGLE_DECISIONS;
        case CMD_SIM_FAKE_EDIT:    return ACT_SIM_FAKE_EDIT;
        case CMD_SIM_FAKE_COMMIT:  return ACT_SIM_FAKE_COMMIT;
        case CMD_SIM_SHOWCASE:     return ACT_SIM_SHOWCASE;
        default:                   return ACT_NONE;
    }
}

static void palette_rebuild_matches(const App *app, AppState *state, const ProjectView *view) {
    const char *query = (const char *)state->palette_query;
    u64 hidden_sig = tm_hidden_signature(state);
    const HostControlView *hv = (app && app->host && app->host->control) ? app->host->control->view : NULL;
    u32 host_rev = hv ? hv->revision : 0u;
    if (g_palette.query_modal == state->modal &&
        g_palette.query_tree_revision == view->tree_revision &&
        g_palette.query_hidden_sig == hidden_sig &&
        g_palette.query_host_rev == host_rev &&
        cstr_match(query, g_palette.cached_query)) {
        return;
    }

    prof_begin("palette_score");
    g_palette.query_modal = state->modal;
    g_palette.query_tree_revision = view->tree_revision;
    g_palette.query_hidden_sig = hidden_sig;
    g_palette.query_host_rev = host_rev;
    StrBuf qcopy = sb_from_buf(g_palette.cached_query, sizeof(g_palette.cached_query));
    sb_cstr(&qcopy, query);
    g_palette.match_count = 0;

    i32 query_len = (i32)cstring8_length(query);

    if (state->modal == MODAL_QUICK_JUMP && query[0] == '@') {
        /* @project: fuzzy-filter recent projects directly in the unified Omnibar. */
        const char *pq = query + 1;
        i32 pq_len = (i32)cstring8_length(pq);
        int rcnt = Clamp(0, view->recent_count, 8);
        for (int i = 0; i < rcnt; ++i) {
            const char *rp = view->recent[i];
            if (!rp[0]) continue;
            i32 rlen = (i32)cstring8_length(rp);
            i32 sc = pq_len > 0 ? fastc_fuzzy_score(pq, pq_len, rp, rlen) : (3000 - i * 10);
            if (sc < 0) continue;
            PaletteResult item = {0};
            item.score = sc;
            item.node_index = -1;
            item.argument = i;
            item.result_kind = PAL_RES_RECENT_PROJ;
            int base = basename_at(str8_cstring(rp));
            StrBuf tb = sb_from_buf(item.title, sizeof item.title);
            sb_cstr(&tb, rp + base);
            StrBuf sb = sb_from_buf(item.subtitle, sizeof item.subtitle);
            sb_cstr(&sb, rp);
            StrBuf sh = sb_from_buf(item.shortcut, sizeof item.shortcut);
            sb_cstr(&sh, "project");
            palette_insert_result(&item);
        }
    } else if (state->modal == MODAL_QUICK_JUMP) {
        /* Open tabs first (switch directly to any open tab across panes). */
        for (int t = 0; t < TAB_MAX; ++t) {
            int tp = state->tab_pane[t];
            if (tp < 0 || tp >= PANE_MAX || !pane_is_leaf_kind(state->pane_kind[tp])) continue;
            char tlabel[64];
            tab_format_label(view, state, t, tlabel, sizeof tlabel);
            if (!tlabel[0]) continue;
            i32 sc = query_len > 0
                ? fastc_fuzzy_score(query, query_len, tlabel, (i32)cstring8_length(tlabel))
                : (4000 - t * 4);
            if (sc < 0) continue;
            PaletteResult item = {0};
            item.score = sc + (query_len > 0 ? 12 : 0);
            item.node_index = tp;
            item.argument = t;
            item.result_kind = PAL_RES_TAB;
            StrBuf tb = sb_from_buf(item.title, sizeof item.title);
            sb_cstr(&tb, tlabel);
            StrBuf sb = sb_from_buf(item.subtitle, sizeof item.subtitle);
            sb_fmt(&sb, "Open tab  \xc2\xb7  pane %d", tp + 1);
            StrBuf sh = sb_from_buf(item.shortcut, sizeof item.shortcut);
            sb_cstr(&sh, "tab");
            palette_insert_result(&item);
        }

        palette_ensure_paths(view);
        i32 ranked_indices[PALETTE_MAX_RESULTS];
        i32 ranked_scores[PALETTE_MAX_RESULTS];
        i32 ranked_count = fastc_fuzzy_rank_pool(
            query, query_len,
            g_palette.path_pool, g_palette.path_offset, g_palette.path_length,
            g_palette.path_count,
            ranked_indices, ranked_scores, PALETTE_MAX_RESULTS);
        for (i32 rank = 0; rank < ranked_count; ++rank) {
            int index = ranked_indices[rank];
            unsigned path_len = g_palette.path_length[index];
            const char *path = g_palette.path_pool + g_palette.path_offset[index];
            const ProjectTreeNode *node = &view->tree[index];

            PaletteResult item = {0};
            item.score = ranked_scores[rank];
            item.node_index = index;
            item.is_dir = node->is_dir;
            item.result_kind = PAL_RES_NODE;

            const char *name = tm_node_name(view, index);
            StrBuf title = sb_from_buf(item.title, sizeof(item.title));
            sb_cstr(&title, name);

            int base = basename_at(str8((u8 *)path, path_len));
            if (base > 1) {
                StrBuf sub = sb_from_buf(item.subtitle, sizeof(item.subtitle));
                sb_str8(&sub, str8((u8 *)path, (u64)(base - 1)));
            }
            if (view->git_available && node->git_status != PROJECT_GIT_NONE) {
                StrBuf tag = sb_from_buf(item.shortcut, sizeof(item.shortcut));
                sb_cstr(&tag, git_status_label(node->git_status));
            } else {
                tm_format_metric(tm_node_metric(node, state->metric), state->metric,
                                 item.shortcut, sizeof(item.shortcut));
            }
            palette_insert_result(&item);
        }
    } else if (state->modal == MODAL_COMMAND_PALETTE) {
        int static_count = (int)(sizeof(STATIC_COMMANDS) / sizeof(STATIC_COMMANDS[0]));
        for (int index = 0; index < static_count; ++index) {
            const ManagerCommandSpec *spec = &STATIC_COMMANDS[index];
            if (spec->id == CMD_SHOW_ALL_HIDDEN && state->hidden_count <= 0) continue;
            if (spec->id == CMD_HIDE_CURRENT_FOLDER && state->treemap_zoom <= 0) continue;
            if (spec->id == CMD_HIDE_CURRENT_FILE && !view->selected[0]) continue;
            if (spec->id == CMD_ZOOM_ROOT && state->treemap_zoom <= 0) continue;
            if (spec->id == CMD_NAV_BACK && state->nav_pos <= 0) continue;
            if (spec->id == CMD_NAV_FORWARD && state->nav_pos + 1 >= state->nav_len) continue;
            if (spec->id == CMD_REFRESH_GIT && !view->git_available) continue;
            if (spec->id == CMD_DECISION_CHECKPOINT && !view->decision_head[0]) continue;
            if (spec->id == CMD_DECISION_COPY_REDIRECTS && (view->decision_rejected_count + view->decision_explain_count) <= 0) continue;
            if (spec->id == CMD_DECISION_ACCEPT_ALL && view->decision_pending_count <= 0) continue;
            if (spec->id == CMD_HOST_RESTART_PREVIEW && (!hv || !hv->preview_active)) continue;

            i32 title_len = (i32)cstring8_length(spec->title);
            i32 score = fastc_fuzzy_score(query, query_len, spec->title, title_len);
            if (score < 0) continue;
            if (query_len == 0) score = 2000 - index * 4;

            PaletteResult item = {0};
            item.score = score;
            item.node_index = -1;
            item.command_id = spec->id;
            item.argument = spec->argument;
            item.result_kind = PAL_RES_CMD;
            StrBuf title = sb_from_buf(item.title, sizeof(item.title));
            sb_cstr(&title, spec->title);
            ActionId mapped_act = palette_action_for_cmd(spec->id);
            if (mapped_act != ACT_NONE) {
                keymap_format_shortcut(mapped_act, 0, item.shortcut, (i32)sizeof(item.shortcut));
            } else {
                StrBuf shortcut = sb_from_buf(item.shortcut, sizeof(item.shortcut));
                sb_cstr(&shortcut, spec->shortcut);
            }
            palette_insert_result(&item);
        }

        /* Metadata-driven inline settings (raddbg + File Pilot style). */
        for (int sid = 0; sid < SETTING_COUNT; ++sid) {
            const SettingDef *def = &SETTINGS_SCHEMA[sid];
            i32 title_len = (i32)cstring8_length(def->palette_title);
            i32 score = fastc_fuzzy_score(query, query_len, def->palette_title, title_len);
            if (score < 0 && query_len > 0 && def->label) {
                score = fastc_fuzzy_score(query, query_len, def->label, (i32)cstring8_length(def->label));
            }
            if (score < 0) continue;
            if (query_len == 0) score = 1920 - sid * 4;
            PaletteResult item = {0};
            item.score = score;
            item.node_index = -1;
            item.argument = sid;
            item.result_kind = PAL_RES_SETTING;
            StrBuf title = sb_from_buf(item.title, sizeof(item.title));
            sb_cstr(&title, def->palette_title);
            palette_insert_result(&item);
        }

        /* Discovered FastC apps: switch here, launch in new OS window, or run live in panel. */
        if (hv) {
            for (u32 ai = 0; ai < hv->app_count; ++ai) {
                const HostAppEntry *ae = &hv->apps[ai];
                if (!ae->name[0]) continue;
                static const ManagerCommandId app_cmds[3] = {
                    CMD_HOST_PREVIEW_APP,
                    CMD_HOST_LAUNCH_WINDOW,
                    CMD_HOST_SWITCH_APP,
                };
                static const char *const app_prefixes[3] = {
                    "App: Preview ",
                    "App: Launch ",
                    "App: Switch to ",
                };
                static const char *const app_suffixes[3] = {
                    " in Live Panel",
                    " in New Window",
                    "",
                };
                static const char *const app_tags[3] = { "live", "window", "switch" };
                for (int k = 0; k < 3; ++k) {
                    if (ae->is_active && k != 1) continue;
                    char label[128];
                    StrBuf lb = sb_from_buf(label, sizeof(label));
                    sb_cstr(&lb, app_prefixes[k]);
                    sb_cstr(&lb, ae->name);
                    sb_cstr(&lb, app_suffixes[k]);
                    i32 score = fastc_fuzzy_score(query, query_len, label, (i32)lb.len);
                    if (score < 0) continue;
                    if (query_len == 0) score = 1880 - (i32)ai * 6 - k;
                    PaletteResult item = {0};
                    item.score = score;
                    item.node_index = -1;
                    item.command_id = app_cmds[k];
                    item.argument = (i32)ai;
                    item.result_kind = PAL_RES_CMD;
                    StrBuf title = sb_from_buf(item.title, sizeof(item.title));
                    sb_cstr(&title, label);
                    StrBuf sh = sb_from_buf(item.shortcut, sizeof(item.shortcut));
                    sb_cstr(&sh, app_tags[k]);
                    palette_insert_result(&item);
                }
            }
        }

        int hidden_count = Clamp(0, state->hidden_count, TM_HIDDEN_MAX);
        for (int pslot = 0; pslot < g_view_registry.count; ++pslot) {
            char label[128];
            StrBuf lb = sb_from_buf(label, sizeof(label));
            sb_cstr(&lb, "Pane: View ");
            sb_cstr(&lb, g_view_registry.labels[pslot]);
            i32 score = fastc_fuzzy_score(query, query_len, label, (i32)lb.len);
            if (score < 0) continue;
            if (query_len == 0) score = 1850 - pslot * 4;
            PaletteResult item = {0};
            item.score = score;
            item.node_index = -1;
            item.command_id = CMD_PANE_SET_VIEW;
            item.argument = VIEW_KIND_COUNT + pslot;
            item.result_kind = PAL_RES_CMD;
            StrBuf title = sb_from_buf(item.title, sizeof(item.title));
            sb_cstr(&title, label);
            palette_insert_result(&item);
        }
        for (int slot = 0; slot < hidden_count; ++slot) {
            int hidden_node = state->hidden_nodes[slot];
            if (hidden_node <= 0 || hidden_node >= view->tree_count) continue;
            char label[128];
            StrBuf lb = sb_from_buf(label, sizeof(label));
            sb_cstr(&lb, "Filter: Unhide ");
            sb_cstr(&lb, tm_node_name(view, hidden_node));
            i32 score = fastc_fuzzy_score(query, query_len, label, (i32)lb.len);
            if (score < 0) continue;
            if (query_len == 0) score = 1800 - slot * 4;

            PaletteResult item = {0};
            item.score = score;
            item.node_index = hidden_node;
            item.command_id = CMD_UNHIDE_SLOT;
            item.argument = slot;
            item.result_kind = PAL_RES_CMD;
            StrBuf title = sb_from_buf(item.title, sizeof(item.title));
            sb_cstr(&title, label);
            palette_insert_result(&item);
        }
    }
    prof_end();
}

static int palette_edit_query(App *app, AppState *state, int skip_text_input) {
    ModalLineEdit edit = {
        .buffer = (char *)state->palette_query,
        .capacity = (int)sizeof(state->palette_query),
        .cursor = &state->palette_cursor,
        .select_all = &state->palette_select_all,
        .record_undo = 0,
        .skip_text_input = skip_text_input,
        .allow_copy = 0,
        .word_break_on_space = 1,
    };
    int changed = modal_edit_line(app, &edit);
    if (changed) {
        state->palette_choice = 0;
        state->palette_first = 0;
        g_palette.mouse_choice = -1;
    }
    return changed;
}

static void palette_activate_match(App *app, AppState *state, const ProjectAPI *api, int index) {
    if (index < 0 || index >= g_palette.match_count) return;
    PaletteResult chosen = g_palette.matches[index];
    int modal_mode = state->modal;
    if (modal_mode == MODAL_COMMAND_PALETTE && chosen.result_kind == PAL_RES_SETTING) {
        int sid = Clamp(0, chosen.argument, SETTING_COUNT - 1);
        const SettingDef *def = &SETTINGS_SCHEMA[sid];
        if (def->kind == SETTING_BOOL) {
            setting_apply_bool(app, state, api, def->id, !setting_get_bool(state, def->id));
        } else if (def->kind == SETTING_ENUM && def->enum_count > 0) {
            i32 *ptr = setting_enum_ptr(state, def->id);
            i32 cur = ptr ? Clamp(0, *ptr, def->enum_count - 1) : 0;
            setting_apply_enum(app, state, api, def, (cur + 1) % def->enum_count);
        } else if (def->kind == SETTING_FLOAT) {
            setting_nudge_float(app, state, api, def, key_is_held(&app->input, KEY_SHIFT) ? -1 : +1);
        } else if (def->kind == SETTING_HUE_EXT) {
            state->modal = MODAL_NONE;
            g_palette.mouse_choice = -1;
            int ptm = pane_primary_treemap(state);
            if (ptm >= 0) {
                g_tm_options_pane = ptm;
                g_tm_options_just_opened = 1;
            }
        } else {
            state->modal = MODAL_NONE;
            g_palette.mouse_choice = -1;
            setting_run_action(state, api, def->id);
        }
        return;
    }
    state->modal = MODAL_NONE;
    g_palette.mouse_choice = -1;
    if (modal_mode == MODAL_QUICK_JUMP) {
        if (chosen.result_kind == PAL_RES_TAB) {
            tab_activate(app, state, api, chosen.node_index, chosen.argument, 1);
            state->active_pane = chosen.node_index;
            if (state->pane_kind[chosen.node_index] == PANE_FLOATING) {
                pane_raise_floating(state, chosen.node_index);
            }
        } else if (chosen.result_kind == PAL_RES_RECENT_PROJ && api && api->view &&
                   chosen.argument >= 0 && chosen.argument < api->view->recent_count) {
            state->open_revision = api->view->revision;
            state->pending = 1;
            send_path(api, "open ", str8_cstring(api->view->recent[chosen.argument]));
        } else {
            manager_jump_to_node(app, state, api, chosen.node_index);
        }
    } else if (modal_mode == MODAL_COMMAND_PALETTE) {
        manager_execute_command(app, state, api, chosen.command_id, chosen.argument);
    }
}

/* Process palette keyboard input and apply live preview before treemap_pane draws. */
static void palette_update_input(App *app, AppState *state, const ProjectAPI *api,
                                 i32 *live_metric, i32 *live_color) {
    if (state->modal != MODAL_QUICK_JUMP && state->modal != MODAL_COMMAND_PALETTE) return;
    const ProjectView *view = api->view;

    if (key_went_down(&app->input, KEY_ESCAPE)) {
        state->modal = MODAL_NONE;
        g_palette.mouse_choice = -1;
        return;
    }

    int first_frame = state->palette_init;
    if (first_frame) {
        state->palette_init = 0;
        g_palette.last_mouse_x = app->input.mouse_x;
        g_palette.last_mouse_y = app->input.mouse_y;
    }

    palette_edit_query(app, state, first_frame);

    /* Typing '>' at the start of Quick-Jump switches directly into Command Palette. */
    if (state->modal == MODAL_QUICK_JUMP && state->palette_query[0] == '>') {
        char *query = (char *)state->palette_query;
        int length = (int)cstring8_length(query);
        MemoryMove(query, query + 1, (u64)length);
        state->palette_cursor = Max(0, state->palette_cursor - 1);
        state->modal = MODAL_COMMAND_PALETTE;
        state->palette_choice = 0;
        state->palette_first = 0;
        g_palette.mouse_choice = -1;
    }

    palette_rebuild_matches(app, state, view);
    state->palette_matches = g_palette.match_count;

    int count = g_palette.match_count;
    int tab_delta = pressed(app, KEY_TAB) ? (key_is_held(&app->input, KEY_SHIFT) ? -1 : 1) : 0;
    int delta = pressed(app, KEY_DOWN) - pressed(app, KEY_UP) + tab_delta;
    if (count > 0) {
        state->palette_choice = Clamp(0, state->palette_choice, count - 1);
        if (delta != 0) {
            state->palette_choice = (state->palette_choice + delta + count) % count;
            g_palette.mouse_choice = -1;
        }
        int sel = (g_palette.mouse_choice >= 0 && g_palette.mouse_choice < count)
                  ? g_palette.mouse_choice : state->palette_choice;
        if (state->modal == MODAL_COMMAND_PALETTE && g_palette.matches[sel].result_kind == PAL_RES_SETTING) {
            int allow_lr = (state->palette_query[0] == '\0') || key_is_held(&app->input, KEY_ALT);
            int nudge = allow_lr ? (pressed(app, KEY_RIGHT) - pressed(app, KEY_LEFT)) : 0;
            if (nudge != 0) {
                int sid = Clamp(0, g_palette.matches[sel].argument, SETTING_COUNT - 1);
                const SettingDef *def = &SETTINGS_SCHEMA[sid];
                if (def->kind == SETTING_FLOAT) {
                    setting_nudge_float(app, state, api, def, nudge);
                } else if (def->kind == SETTING_ENUM && def->enum_count > 0) {
                    i32 *ptr = setting_enum_ptr(state, def->id);
                    i32 cur = ptr ? Clamp(0, *ptr, def->enum_count - 1) : 0;
                    setting_apply_enum(app, state, api, def, (cur + nudge + def->enum_count) % def->enum_count);
                } else if (def->kind == SETTING_BOOL) {
                    setting_apply_bool(app, state, api, def->id, nudge > 0 ? 1 : 0);
                }
            }
        }
    } else {
        state->palette_choice = 0;
    }

    if (key_went_down(&app->input, KEY_ENTER)) {
        ViewURI direct_uri;
        if (view_uri_parse((const char *)state->palette_query, &direct_uri)) {
            ViewNavVerb vrb = key_is_held(&app->input, KEY_CTRL)  ? VIEW_NAV_NEW_SPLIT
                            : key_is_held(&app->input, KEY_SHIFT) ? VIEW_NAV_NEW_TAB
                                                                  : VIEW_NAV_IN_PLACE;
            view_uri_navigate(app, state, api, state->active_pane, &direct_uri, vrb);
            state->modal = MODAL_NONE;
            g_palette.mouse_choice = -1;
            return;
        }
        if (count > 0) {
            int active = (g_palette.mouse_choice >= 0 && g_palette.mouse_choice < count)
                         ? g_palette.mouse_choice : state->palette_choice;
            palette_activate_match(app, state, api, active);
            *live_metric = state->metric;
            *live_color = state->color_mode;
            state->preview_metric = *live_metric;
            state->preview_color = *live_color;
            return;
        }
    }

    /* Live preview for Metric and Color commands while browsing Command Palette. */
    if (state->modal == MODAL_COMMAND_PALETTE && count > 0) {
        int active = (g_palette.mouse_choice >= 0 && g_palette.mouse_choice < count)
                     ? g_palette.mouse_choice : state->palette_choice;
        const PaletteResult *highlighted = &g_palette.matches[active];
        if (highlighted->command_id == CMD_SET_METRIC) {
            *live_metric = Clamp(0, highlighted->argument, METRIC_COUNT - 1);
            state->preview_metric = *live_metric;
        } else if (highlighted->command_id == CMD_SET_COLOR_MODE) {
            *live_color = Clamp(0, highlighted->argument, COLOR_MODE_COUNT - 1);
            state->preview_color = *live_color;
        }
    }
}

static int palette_command_is_active(const AppState *state, const PaletteResult *item) {
    if (item->command_id == CMD_SET_METRIC) return state->metric == item->argument;
    if (item->command_id == CMD_SET_COLOR_MODE) return state->color_mode == item->argument;
    return 0;
}

static void palette_draw(App *app, AppState *state, const ProjectAPI *api) {
    if (state->modal != MODAL_QUICK_JUMP && state->modal != MODAL_COMMAND_PALETTE) return;
    int is_commands = (state->modal == MODAL_COMMAND_PALETTE);
    int screen_w = app->input.screen_w;
    int screen_h = app->input.screen_h;
    int width = Clamp(300, screen_w - 40, 620);
    int count = g_palette.match_count;
    int row_pitch = is_commands ? 31 : 29;
    int visible_rows = Clamp(0, (screen_h - 160) / row_pitch, Min(count, 10));
    int height = Clamp(110, screen_h - 60, 118 + visible_rows * row_pitch);
    int frame_x = (screen_w - width) / 2;
    int frame_y = Clamp(46, screen_h / 9, Max(46, screen_h - height - 20));

    int active = (g_palette.mouse_choice >= 0 && g_palette.mouse_choice < count)
                 ? g_palette.mouse_choice : state->palette_choice;
    if (visible_rows > 0) {
        state->palette_first = Clamp(0, Clamp(state->palette_choice - visible_rows + 1,
                                              state->palette_first, state->palette_choice),
                                     count - visible_rows);
    } else {
        state->palette_first = 0;
    }

    int mouse_moved = (app->input.mouse_x != g_palette.last_mouse_x ||
                       app->input.mouse_y != g_palette.last_mouse_y);
    g_palette.last_mouse_x = app->input.mouse_x;
    g_palette.last_mouse_y = app->input.mouse_y;

    const UITheme *t = ui_theme();
    /* Lighter scrim in Command Palette so live-previewed treemap changes stay legible. */
    UIWidget *shade = ui_column(app, "palette_shade");
    DrawColor shade_bg = draw_color(t->scrim.r, t->scrim.g, t->scrim.b,
                                    is_commands ? (u8)(t->scrim.a / 2) : t->scrim.a);
    style(shade, screen_w, screen_h, 0, shade_bg);
    shade->flags |= UI_FLOATING | UI_POPUP | UI_INTERACTIVE;
    shade->x = 0;
    shade->y = 0;

    UIWidget *frame = ui_column(app, "palette_frame");
    style(frame, width, height, 1, SEAM_BG);
    frame->flags |= UI_FLOATING | UI_POPUP | UI_SHADOW;
    frame->x = frame_x;
    frame->y = frame_y;
    frame->radius = 5.0f;
    frame->border = t->popup_border;
    ui_begin(app, frame);

    UIWidget *box = ui_column(app, "palette_box");
    style(box, 0, 0, 10, PANEL_BG);
    box->radius = 4.0f;
    box->gap = 5;
    ui_begin(app, box);

    UIWidget *header = ui_row(app, "palette_hdr");
    style(header, 0, 24, 0, PANEL_BG);
    header->gap = 6;
    ui_begin(app, header);
    UIWidget *title = ui_label(app, "palette_title", "%s",
                               is_commands ? "Command Palette" : "Go to File or Folder");
    style(title, 0, 24, 2, PANEL_BG);
    title->flags |= UI_BOLD;
    int switch_mode = btn_quiet(app, ui_button(app, "palette_switch",
                                               is_commands ? "Files  Ctrl+P" : "Commands  >"),
                                112, 0, 0);
    int close_btn = btn_quiet(app, ui_button(app, "palette_close", "Esc"), 44, 0, 0);
    ui_end(app);

    const char *query = (const char *)state->palette_query;
    int position = Clamp(0, state->palette_cursor, (int)cstring8_length(query));
    int start = position;
    float cell = app->text.size * FONT_MONO_ADVANCE;
    int room = Max(1, (int)((float)(width - 38) / cell));
    while (start && room-- > 0) start = modal_utf8_step(query, start, -1);

    UIWidget *field = ui_row(app, "palette_input");
    style(field, 0, 30, 6, state->palette_select_all ? ACTIVE_BG : SUNKEN_BG);
    field->flags |= UI_SUNKEN;
    ui_begin(app, field);
    if (is_commands) {
        UIWidget *prompt = ui_label(app, "palette_prompt", "> ");
        prompt->flags |= UI_MONO | UI_BOLD;
        prompt->width = ui_text_size();
        prompt->color = t->focus_border;
    }
    if (position > start) {
        UIWidget *left = ui_label(app, "palette_prefix", "%.*s", position - start, query + start);
        left->flags |= UI_MONO;
        left->width = ui_text_size();
        left->color = LIGHT_FG;
    }
    style(ui_column(app, "palette_caret"), 2, 18, 0, LIGHT_FG);
    UIWidget *right = ui_label(app, "palette_suffix", "%s",
                               *query ? (query + position)
                                      : (is_commands ? "Type a command or view://uri (Up/Down previews)"
                                                     : "File, tab, >command, @project, or view://uri"));
    right->flags |= UI_MONO | UI_ELLIPSIS;
    right->color = *query ? LIGHT_FG : MUTED_FG;
    ui_end(app);

    ViewURI typed_uri;
    int has_typed_uri = view_uri_parse(query, &typed_uri);
    char cur_uri[160];
    view_uri_format_pane(api ? api->view : NULL, state, state->active_pane, cur_uri, (int)sizeof cur_uri);
    UIWidget *meta = has_typed_uri
        ? ui_label(app, "palette_meta", "Open View URI  \xc2\xb7  Enter: here  \xc2\xb7  Shift+Enter: tab  \xc2\xb7  Ctrl+Enter: split")
        : ui_label(app, "palette_meta", "%d %s  \xc2\xb7  %s",
                   count, count == 1 ? "match" : "matches", cur_uri[0] ? cur_uri : "Enter run  \xc2\xb7  Esc close");
    style(meta, 0, 18, 2, PANEL_BG);
    meta->flags &= ~(u32)UI_DRAW_BACKGROUND;
    meta->flags |= UI_ELLIPSIS;
    meta->color = has_typed_uri ? t->focus_border : MUTED_FG;

    int clicked_index = -1;
    int hovered_index = -1;
    for (int row = 0; row < visible_rows; ++row) {
        int index = state->palette_first + row;
        const PaletteResult *item = &g_palette.matches[index];
        int is_selected = (index == active);

        if (is_commands && item->result_kind == PAL_RES_SETTING) {
            int sid = Clamp(0, item->argument, SETTING_COUNT - 1);
            int row_hov = 0;
            int row_interacted = 0;
            settings_draw_palette_row(app, state, api, &SETTINGS_SCHEMA[sid], row, is_selected,
                                      &row_hov, &row_interacted);
            if (row_hov) hovered_index = index;
            if (row_interacted && SETTINGS_SCHEMA[sid].kind == SETTING_HUE_EXT) {
                state->modal = MODAL_NONE;
                g_palette.mouse_choice = -1;
                int ptm = pane_primary_treemap(state);
                if (ptm >= 0) {
                    g_tm_options_pane = ptm;
                    g_tm_options_just_opened = 1;
                }
            }
            continue;
        }

        char row_key[32];
        StrBuf kb = sb_from_buf(row_key, sizeof(row_key));
        sb_cstr(&kb, "palette_row_");
        sb_u64(&kb, (u64)(u32)row);

        char row_text[256];
        StrBuf tb = sb_from_buf(row_text, sizeof(row_text));
        if (is_commands) {
            sb_cstr(&tb, palette_command_is_active(state, item) ? "\xe2\x9c\x93 " : "  ");
            sb_cstr(&tb, item->title);
            if (item->shortcut[0]) {
                sb_cstr(&tb, "   [");
                sb_cstr(&tb, item->shortcut);
                sb_char(&tb, ']');
            }
        } else {
            sb_cstr(&tb, item->is_dir ? "\xe2\x96\xb8 " : "  ");
            sb_cstr(&tb, item->title);
            if (item->subtitle[0]) {
                sb_cstr(&tb, "   \xc2\xb7   ");
                sb_cstr(&tb, item->subtitle);
            }
            if (item->shortcut[0]) {
                sb_cstr(&tb, "   (");
                sb_cstr(&tb, item->shortcut);
                sb_char(&tb, ')');
            }
        }

        UIWidget *button = ui_button(app, row_key, "%s", row_text);
        style(button, 0, 24, 6, is_selected ? ACTIVE_BG : EDGE_BG);
        button->flags |= UI_ELLIPSIS | UI_ALIGN_LEFT;
        if (!is_commands && item->is_dir && !is_selected) {
            button->color = t->focus_border;
        } else if (is_selected) {
            button->color = t->text_on_accent;
        }
        UISignal signal = ui_signal(app, button);
        if (signal.hovered) hovered_index = index;
        if (ui_clicked(app, button)) clicked_index = index;
    }

    ui_end(app);
    ui_end(app);

    if (mouse_moved && hovered_index >= 0) {
        g_palette.mouse_choice = hovered_index;
    }
    if (close_btn) {
        state->modal = MODAL_NONE;
        g_palette.mouse_choice = -1;
        return;
    }
    if (switch_mode) {
        palette_open(state, is_commands ? MODAL_QUICK_JUMP : MODAL_COMMAND_PALETTE);
        return;
    }
    if (clicked_index >= 0) {
        palette_activate_match(app, state, api, clicked_index);
        return;
    }
    if (mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) {
        f32 mx = app->input.mouse_x;
        f32 my = app->input.mouse_y;
        if (mx < (f32)frame_x || mx >= (f32)(frame_x + width) ||
            my < (f32)frame_y || my >= (f32)(frame_y + height)) {
            state->modal = MODAL_NONE;
            g_palette.mouse_choice = -1;
        }
    }
}

#endif /* MANAGERC_PALETTE_H */
