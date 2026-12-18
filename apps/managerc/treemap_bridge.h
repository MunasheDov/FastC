#ifndef MANAGERC_TREEMAP_BRIDGE_H
#define MANAGERC_TREEMAP_BRIDGE_H

/* Bridge between ManagerC and the auxiliary `treemap` ViewPlugin
 * (`apps/managerc/plugins/treemap/`). Uses typed binary `HostAPI.plugin_call`
 * RPCs; Undo/Redo across ManagerC (slot 0) and treemap (aux slot) is handled
 * natively by the Host multi-slot undo system. */

static TreemapLiveVisuals g_tm_opt;
static u64 g_tm_opt_hash;

typedef struct {
    i32 initial_synced;
    u64 last_opt_hash;
    i32 has_deferred;
    TreemapAction deferred;
    char active_readout[256];
    char active_git_badge[96];
    i32 active_hover_valid;
    i32 find_active;
} TreemapBridgeState;

static TreemapBridgeState g_tm_bridge;

static i32 tm_is_hidden(const AppState *st, i32 node_idx) {
    i32 cnt = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    for (i32 i = 0; i < cnt; ++i) {
        if (st->hidden_nodes[i] == node_idx) return 1;
    }
    return 0;
}

static void tm_hide_node(App *app, AppState *st, i32 node_idx) {
    if (node_idx <= 0 || node_idx == st->treemap_zoom) return;
    if (tm_is_hidden(st, node_idx)) return;
    i32 cnt = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    if (cnt >= TM_HIDDEN_MAX) return;
    undo_push(app, &st->hidden_count, sizeof(st->hidden_count));
    undo_push(app, st->hidden_nodes, sizeof(st->hidden_nodes));
    st->hidden_nodes[cnt] = node_idx;
    st->hidden_count = cnt + 1;
    tm_rpc_set_hidden(app, st->hidden_count, st->hidden_nodes, 2);
    undo_commit(app);
}

static void tm_unhide_at(App *app, AppState *st, i32 slot) {
    i32 cnt = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    if (slot < 0 || slot >= cnt) return;
    undo_push(app, &st->hidden_count, sizeof(st->hidden_count));
    undo_push(app, st->hidden_nodes, sizeof(st->hidden_nodes));
    for (i32 i = slot + 1; i < cnt; ++i) st->hidden_nodes[i - 1] = st->hidden_nodes[i];
    st->hidden_count = cnt - 1;
    tm_rpc_set_hidden(app, st->hidden_count, st->hidden_nodes, 2);
    undo_commit(app);
}

static void tm_unhide_all(App *app, AppState *st) {
    if (st->hidden_count <= 0) return;
    undo_push(app, &st->hidden_count, sizeof(st->hidden_count));
    undo_push(app, st->hidden_nodes, sizeof(st->hidden_nodes));
    st->hidden_count = 0;
    tm_rpc_set_hidden(app, 0, st->hidden_nodes, 2);
    undo_commit(app);
}

static u64 tm_hidden_signature(const AppState *st) {
    i32 cnt = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    u64 h = FNV1A_64_OFFSET ^ (u64)(u32)cnt;
    for (i32 i = 0; i < cnt; ++i) {
        h = (h ^ (u64)(u32)st->hidden_nodes[i]) * FNV1A_64_PRIME;
    }
    return h;
}

static u64 treemap_preferences_signature(const AppState *state, const ProjectView *view) {
    u64 hash = FNV1A_64_OFFSET;
    hash = (hash ^ (u64)(u32)state->metric) * FNV1A_64_PRIME;
    hash = (hash ^ (u64)(u32)state->color_mode) * FNV1A_64_PRIME;
    hash = (hash ^ (u64)(u32)(state->hide_wrappers != 0)) * FNV1A_64_PRIME;
    hash = (hash ^ (u64)(u32)(state->hide_binaries != 0)) * FNV1A_64_PRIME;
    i32 hidden_count = Clamp(0, state->hidden_count, TM_HIDDEN_MAX);
    hash = (hash ^ (u64)(u32)hidden_count) * FNV1A_64_PRIME;
    for (i32 index = 0; index < hidden_count; ++index) {
        char relative_path[PROJECT_HIDDEN_PATH_MAX];
        i32 length = tm_relpath(view, state->hidden_nodes[index], relative_path, (i32)sizeof(relative_path));
        hash = fnv1a_bytes(hash, relative_path, (usize)length);
        hash = (hash ^ 0xffULL) * FNV1A_64_PRIME;
    }
    return hash;
}

static void treemap_preferences_hydrate(App *app, AppState *state, const ProjectView *view) {
    if (!view || view->prefs_revision == 0 || view->prefs_revision == state->applied_prefs_revision) return;
    if (view->prefs.loaded) {
        state->metric = Clamp(0, view->prefs.metric, METRIC_COUNT - 1);
        state->preview_metric = state->metric;
        state->color_mode = Clamp(0, view->prefs.color_mode, COLOR_MODE_COUNT - 1);
        state->preview_color = state->color_mode;
        state->hide_wrappers = view->prefs.hide_wrappers != 0;
        state->hide_binaries = view->prefs.hide_binaries != 0;
        state->hidden_count = 0;
        i32 saved_count = Clamp(0, view->prefs.hidden_count, PROJECT_HIDDEN_MAX);
        for (i32 index = 0; index < saved_count && state->hidden_count < TM_HIDDEN_MAX; ++index) {
            i32 node_index = tm_find_by_relpath(view, view->prefs.hidden_paths[index]);
            if (node_index > 0 && !tm_is_hidden(state, node_index)) {
                state->hidden_nodes[state->hidden_count++] = node_index;
            }
        }
        i32 primary = pane_primary_treemap(state);
        if (primary >= 0 && primary < PANE_MAX) {
            state->pane_metric[primary] = state->metric;
            state->pane_color[primary] = state->color_mode;
            state->pane_hide_wrappers[primary] = state->hide_wrappers;
            state->pane_hide_binaries[primary] = state->hide_binaries;
            tm_rpc_sync_pane(app, primary, state->metric, state->color_mode, -1,
                             state->hide_wrappers, state->hide_binaries, 0);
        }
        tm_rpc_set_hidden(app, state->hidden_count, state->hidden_nodes, 0);
    } else {
        state->hidden_count = 0;
        tm_rpc_set_hidden(app, 0, state->hidden_nodes, 0);
    }
    state->applied_prefs_revision = view->prefs_revision;
    state->synced_prefs_hash = treemap_preferences_signature(state, view);
}

static void treemap_preferences_flush(AppState *state, const ProjectAPI *api) {
    if (!api || !api->view || !api->request || state->pending || state->modal) return;
    const ProjectView *view = api->view;
    if (view->prefs_revision == 0 || view->prefs_revision != state->applied_prefs_revision) return;
    u64 current_hash = treemap_preferences_signature(state, view);
    if (current_hash == state->synced_prefs_hash) return;

    char command[8192];
    StrBuf buffer = sb_from_buf(command, sizeof(command));
    sb_cstr(&buffer, "prefs ");
    sb_u64(&buffer, (u64)(u32)Clamp(0, state->metric, METRIC_COUNT - 1));
    sb_char(&buffer, ' ');
    sb_u64(&buffer, (u64)(u32)Clamp(0, state->color_mode, COLOR_MODE_COUNT - 1));
    sb_char(&buffer, ' ');
    sb_u64(&buffer, (u64)(u32)(state->hide_wrappers != 0));
    sb_char(&buffer, ' ');
    sb_u64(&buffer, (u64)(u32)(state->hide_binaries != 0));

    i32 hidden_count = Clamp(0, state->hidden_count, TM_HIDDEN_MAX);
    for (i32 index = 0; index < hidden_count; ++index) {
        char relative_path[PROJECT_HIDDEN_PATH_MAX];
        i32 length = tm_relpath(view, state->hidden_nodes[index], relative_path, (i32)sizeof(relative_path));
        if (length > 0 && buffer.len + (u64)length + 2 < sizeof(command)) {
            sb_char(&buffer, '\t');
            sb_cstr(&buffer, relative_path);
        }
    }
    api->request(command);
    state->synced_prefs_hash = current_hash;
}

static void tm_sync_live_visuals(const AppState *st, i32 preview_style,
                                 i32 hue_preview_active, const char *hue_preview_ext, f32 hue_preview_deg) {
    TreemapLiveVisuals next = {0};
    next.git_diff_style = Clamp(0, preview_style >= 0 ? preview_style : st->opt_git_diff_style, GIT_DIFF_STYLE_COUNT - 1);
    next.git_diff_log_scale = st->opt_git_diff_log_scale ? 1 : 0;
    next.git_diff_intensity = Clamp(0.50f, st->opt_git_diff_intensity > 0.0f ? st->opt_git_diff_intensity : 1.0f, 1.50f);
    next.git_diff_center_hue = st->opt_git_diff_center_hue;
    while (next.git_diff_center_hue < 0.0f) next.git_diff_center_hue += 360.0f;
    while (next.git_diff_center_hue >= 360.0f) next.git_diff_center_hue -= 360.0f;
    next.git_diff_center_chroma = Clamp(0.05f, st->opt_git_diff_center_chroma > 0.0f ? st->opt_git_diff_center_chroma : 0.115f, 0.18f);
    next.chroma_boost = Clamp(0.60f, st->opt_chroma_boost > 0.0f ? st->opt_chroma_boost : 1.0f, 1.50f);
    next.anim_speed = Clamp(0.25f, st->opt_anim_speed > 0.0f ? st->opt_anim_speed : 1.0f, 3.00f);
    next.hue_preview_active = hue_preview_active ? 1 : 0;
    if (hue_preview_active && hue_preview_ext && hue_preview_ext[0]) {
        StrBuf eb = sb_from_buf(next.hue_preview_ext, sizeof(next.hue_preview_ext));
        sb_cstr(&eb, hue_preview_ext);
        next.hue_preview_deg = hue_preview_deg;
    }
    g_tm_opt = next;
    g_tm_opt_hash = tm_compute_opt_hash(&g_tm_opt);
}

static void tm_bridge_push_opt(App *app) {
    if (!app || !app->host || !app->host->plugin_call) return;
    if (g_tm_bridge.last_opt_hash == g_tm_opt_hash && g_tm_opt_hash != 0) return;
    if (app->host->plugin_call("treemap", TM_OP_SET_OPT, &g_tm_opt, sizeof g_tm_opt, NULL, 0, NULL)) {
        g_tm_bridge.last_opt_hash = g_tm_opt_hash;
    }
}

static void tm_bridge_sim(App *app, AppState *st, i32 sim_op) {
    if (!app || !app->host || !app->host->plugin_call) return;
    if (st && sim_op >= TM_SIM_EDIT && sim_op <= TM_SIM_SHOWCASE) {
        i32 primary = pane_primary_treemap(st);
        st->color_mode = COLOR_GIT_DIFF;
        st->preview_color = COLOR_GIT_DIFF;
        if (primary >= 0 && primary < PANE_MAX) {
            st->pane_color[primary] = COLOR_GIT_DIFF;
            tm_rpc_sync_pane(app, primary, -1, COLOR_GIT_DIFF, -1, -1, -1, 0);
        }
    }
    app->host->plugin_call("treemap", TM_OP_SIM, &sim_op, sizeof sim_op, NULL, 0, NULL);
}

static void tm_bridge_start_find(App *app, i32 pane_index, i32 clear) {
    if (!app || !app->host || !app->host->plugin_call) return;
    TreemapFindRequest fr = { .pane_index = pane_index, .clear = clear ? 1 : 0 };
    app->host->plugin_call("treemap", TM_OP_START_FIND, &fr, sizeof fr, NULL, 0, NULL);
}

static void tm_bridge_begin_frame(App *app, AppState *st, i32 primary_tm,
                                  i32 palette_preview_active, i32 pal_metric, i32 pal_color,
                                  i32 outer_ov_open) {
    g_tm_bridge.has_deferred = 0;
    g_tm_bridge.active_readout[0] = '\0';
    g_tm_bridge.active_git_badge[0] = '\0';
    g_tm_bridge.active_hover_valid = 0;
    g_tm_bridge.find_active = 0;
    if (!app || !app->host || !app->host->plugin_call) return;
    if (view_kind_treemap() < 0) return;

    u32 active_mask = 0;
    for (i32 p = 0; p < PANE_MAX; ++p) {
        if (pane_is_leaf_kind(st->pane_kind[p]) &&
            (pane_is_treemap_view(st->pane_view[p]) || pane_is_treemap_view(st->pane_preview_view[p]))) {
            active_mask |= (1u << (u32)p);
        }
    }

    TreemapFrameBegin fb = {
        .dt = Clamp(0.001f, app->input.dt, 0.1f),
        .active_pane_mask = active_mask,
        .primary_pane = primary_tm,
        .palette_preview_pane = (palette_preview_active && primary_tm >= 0) ? primary_tm : -1,
        .palette_preview_metric = palette_preview_active ? pal_metric : -1,
        .palette_preview_color = palette_preview_active ? pal_color : -1,
        .diff_pane_open = pane_find_view(st, VIEW_GIT_DIFF) >= 0,
        .tm_options_open_pane = g_tm_options_pane,
        .outer_ov_open = outer_ov_open != 0,
        .can_back = nav_can_back(st),
        .can_fwd = nav_can_forward(st),
    };
    app->host->plugin_call("treemap", TM_OP_BEGIN_FRAME, &fb, sizeof fb, NULL, 0, NULL);
    tm_bridge_push_opt(app);

    if (!g_tm_bridge.initial_synced) {
        for (i32 p = 0; p < PANE_MAX; ++p) {
            if (active_mask & (1u << (u32)p)) {
                tm_rpc_sync_pane(app, p, st->pane_metric[p], st->pane_color[p], st->pane_zoom[p],
                                 st->pane_hide_wrappers[p] != 0, st->pane_hide_binaries[p] != 0, 0);
            }
        }
        tm_rpc_set_hidden(app, st->hidden_count, st->hidden_nodes, 0);
        g_tm_bridge.initial_synced = 1;
    }
}

static void tm_bridge_consume_pane(App *app, AppState *st, const ProjectAPI *api,
                                   i32 pane_index, i32 is_primary) {
    if (!app || !app->host || !app->host->plugin_call) return;

    TreemapAction act;
    u64 act_sz = 0;
    while (app->host->plugin_call("treemap", TM_OP_CONSUME_ACTION, NULL, 0, &act, sizeof act, &act_sz) &&
           act_sz == sizeof act) {
        if (act.kind == TM_ACTION_ZOOM_DIR) {
            nav_zoom_treemap(app, st, api, act.pane_index, act.node_index);
        } else if (act.kind == TM_ACTION_TOGGLE_TM_OPTIONS) {
            if (g_tm_options_pane == act.pane_index) {
                g_tm_options_pane = -1;
            } else {
                g_tm_options_pane = act.pane_index;
                g_tm_options_just_opened = 1;
                st->options_open = 0;
            }
        } else if (!g_tm_bridge.has_deferred) {
            /* Defer view switches, pane splits, and Back/Forward until pane tree emit finishes. */
            g_tm_bridge.has_deferred = 1;
            g_tm_bridge.deferred = act;
        }
    }

    TreemapPaneStatus ps;
    u64 ps_sz = 0;
    if (app->host->plugin_call("treemap", TM_OP_GET_STATUS, &pane_index, sizeof pane_index,
                               &ps, sizeof ps, &ps_sz) &&
        ps_sz == sizeof ps) {
        i32 p = Clamp(0, pane_index, PANE_MAX - 1);
        g_tm_pane_overflow_mask[p] = ps.overflow_mask;
        if (ps.find_active) g_tm_bridge.find_active = 1;
        st->pane_metric[p] = ps.metric;
        st->pane_color[p] = ps.color_mode;
        st->pane_zoom[p] = ps.zoom;
        st->pane_hide_wrappers[p] = ps.hide_wrappers;
        st->pane_hide_binaries[p] = ps.hide_binaries;
        st->hidden_count = Clamp(0, ps.hidden_count, TM_HIDDEN_MAX);
        for (i32 i = 0; i < st->hidden_count; ++i) st->hidden_nodes[i] = ps.hidden_nodes[i];
        if (ps.hover_node >= 0 || (!g_tm_bridge.active_hover_valid && (p == st->active_pane || is_primary || !g_tm_bridge.active_readout[0]))) {
            if (ps.readout[0]) cstr_fmt(g_tm_bridge.active_readout, sizeof(g_tm_bridge.active_readout), "%s", ps.readout);
            if (ps.hover_node >= 0) g_tm_bridge.active_hover_valid = 1;
        }
        if (ps.git_badge[0] && (is_primary || !g_tm_bridge.active_git_badge[0])) {
            cstr_fmt(g_tm_bridge.active_git_badge, sizeof(g_tm_bridge.active_git_badge), "%s", ps.git_badge);
        }
        if (is_primary) {
            st->metric = ps.metric;
            st->preview_metric = ps.preview_metric;
            st->color_mode = ps.color_mode;
            st->preview_color = ps.preview_color;
            st->treemap_zoom = ps.zoom;
            st->hide_wrappers = ps.hide_wrappers;
            st->hide_binaries = ps.hide_binaries;
            st->treemap_tiles = ps.tile_count;
            st->treemap_hover = ps.hover_node;
        }
    }
}

static void tm_bridge_apply_deferred(App *app, AppState *st, const ProjectAPI *api) {
    if (!g_tm_bridge.has_deferred) return;
    TreemapAction act = g_tm_bridge.deferred;
    g_tm_bridge.has_deferred = 0;
    g_tm_bridge.active_readout[0] = '\0';
    g_tm_bridge.active_git_badge[0] = '\0';
    g_tm_bridge.active_hover_valid = 0;

    if (act.kind == TM_ACTION_ENTER_FILE) {
        nav_enter_file_from_treemap(app, st, api, act.pane_index, act.node_index,
                                    act.prior_zoom, act.relpath, 0);
    } else if (act.kind == TM_ACTION_ENTER_DIFF) {
        nav_enter_file_from_treemap(app, st, api, act.pane_index, act.node_index,
                                    act.prior_zoom, act.relpath, 1);
    } else if (act.kind == TM_ACTION_OPEN_FILE_NEW_PANE) {
        pane_open_file_in_new_pane(app, st, api, act.pane_index, act.relpath);
    } else if (act.kind == TM_ACTION_OPEN_DIFF_NEW_PANE) {
        pane_open_diff_in_new_pane(app, st, api, act.pane_index, act.relpath);
    } else if (act.kind == TM_ACTION_OPEN_FILE_SPLIT) {
        pane_open_file_in_split(app, st, api, act.pane_index, act.relpath, 0);
    } else if (act.kind == TM_ACTION_OPEN_DIFF_SPLIT) {
        pane_open_file_in_split(app, st, api, act.pane_index, act.relpath, 1);
    } else if (act.kind == TM_ACTION_OPEN_DIR_NEW_PANE) {
        pane_open_treemap_in_new_pane(app, st, api, act.pane_index, act.node_index);
    } else if (act.kind == TM_ACTION_NAV_BACK) {
        nav_step(app, st, api, -1);
    } else if (act.kind == TM_ACTION_NAV_FORWARD) {
        nav_step(app, st, api, +1);
    } else if (act.kind == TM_ACTION_OPEN_PALETTE_QUERY) {
        palette_open_with_query(st, MODAL_QUICK_JUMP, act.relpath);
    }
}

#endif /* MANAGERC_TREEMAP_BRIDGE_H */
