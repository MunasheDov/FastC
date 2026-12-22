#pragma once

/* Widget-toolkit UI for the standalone treemap. Included from app.c after the
 * index/preview/file-ops helpers and the control bridge. */

enum {
    TM_PAL_ID_FILE_BASE = 1000,
    TM_PAL_SET_BASE = 2000,
    TM_PAL_SET_THEME = 2001,
    TM_PAL_SET_LENS = 2002,
    TM_PAL_SET_METRIC = 2003,
    TM_PAL_SET_PREVIEW = 2004,
    TM_PAL_SET_ANIM = 2005,
    TM_PAL_SET_HIDE_WRAPPERS = 2006,
    TM_PAL_SET_HIDE_BINARIES = 2007,
    TM_PAL_SET_GIT_STYLE = 2008,
    TM_PAL_SET_GIT_LOG = 2009,
    TM_PAL_SET_GIT_INTENSITY = 2010,
    TM_PAL_SET_GIT_HUE = 2011,
    TM_PAL_SET_GIT_CHROMA = 2012,
    TM_PAL_SET_CHROMA_BOOST = 2013,
    TM_PAL_ID_UNHIDE_BASE = 3000,
    TM_PAL_ID_FAV_BASE = 4000,
    TM_PAL_ID_RECENT_BASE = 5000,
};

static const char *const TM_METRIC_LABELS[TM_METRIC_COUNT] = {
    "Bytes",
    "File count",
    "Code lines",
};

static const char *const g_tm_diff_style_labels[TM_DIFF_STYLE_COUNT] = {
    "Intensity",
    "Magnitude",
    "Diverging",
};

typedef struct {
    AppState *st;
} TmUiDrawCtx;

/* ---- Small UI helpers ---- */
static i32 tm_ui_lens(const AppState *st) {
    return Clamp(0, st->lens_preview, TREEMAP_LENS_COUNT - 1);
}

static i32 tm_ui_metric(const AppState *st) {
    return Clamp(0, st->metric_preview, TM_METRIC_COUNT - 1);
}

static i32 tm_ui_blocked(const AppState *st) {
    return st->modal != TM_MODAL_NONE || st->palette_open || st->menu_kind != TM_MENU_NONE;
}

static void tm_ui_disable(UIWidget *w, i32 blocked) {
    if (w && blocked) w->flags |= UI_DISABLED;
}

static i32 tm_ui_clicked(App *app, const AppState *st, UIWidget *w) {
    if (!w || tm_ui_blocked(st)) return 0;
    return ui_clicked(app, w);
}

static void tm_ui_consume_key(FrameInput *in, i32 key) {
    if (!in || key <= 0 || key >= 128) return;
    in->keys_went_down[key >> 5] &= ~(1u << (key & 31));
}

static void tm_toast_tone(AppState *st, u64 now, UIRole role, const char *msg) {
    tm_set_toast(st, now, msg);
    st->toast_role = (i32)role;
}

static void tm_ui_reset_previews(AppState *st) {
    st->lens_preview = st->lens;
    st->metric_preview = st->metric;
    st->theme_preview = st->theme_idx;
    st->git_diff_style_preview = st->git_diff_style;
}

static void tm_ui_apply_theme(AppState *st) {
    ui_set_theme_preset((UIThemeId)Clamp(0, st->theme_preview, UI_THEME_COUNT - 1));
}

static void tm_ui_status_buf(const AppState *st, const FileIndexSnapshot *snap, char *out, u32 cap) {
    char sz[32];
    treemap_fmt_size(snap ? snap->total_bytes : 0, sz, sizeof(sz));
    u32 files = snap && snap->node_count > 0 ? snap->nodes[0].file_count : 0;
    const char *path = st->zoom_path[0] ? st->zoom_path : "/";
    if (st->scanning) cstr_fmt(out, cap, "%s   \xc2\xb7   %s   \xc2\xb7   %u files   \xc2\xb7   Scanning...",
                              path, sz, files);
    else if (st->truncated) cstr_fmt(out, cap, "%s   \xc2\xb7   %s   \xc2\xb7   %u files   \xc2\xb7   truncated",
                                     path, sz, files);
    else cstr_fmt(out, cap, "%s   \xc2\xb7   %s   \xc2\xb7   %u files", path, sz, files);
}

static const char *tm_ui_cmd_hint(i32 id) {
    if (id == TM_CFG_TOGGLE_PREVIEW) return "P";
    if (id == TM_CFG_OPEN_FOLDER) return "Ctrl+O";
    if (id == TM_CFG_RESCAN) return "R";
    if (id == TM_CFG_UNDO) return "Ctrl+Z";
    if (id == TM_CFG_REDO) return "Ctrl+Y";
    if (id == TM_CFG_OPTIONS) return "Ctrl+,";
    if (id == TM_CFG_HELP) return "F1";
    if (id == TM_CFG_ANIM) return NULL;
    if (id == TM_CFG_HIDE_SELECTED) return "H";
    if (id == TM_CFG_HIDE_FOLDER) return "Shift+H";
    if (id == TM_CFG_LENS_BASE + TREEMAP_LENS_GIT_DIFF) return "G";
    return NULL;
}

/* ---- Preview request + find/palette caches ---- */
static void tm_ui_request_preview(AppState *st, const TreemapServices *svc, const char *path, u64 gen) {
    if (!svc || !svc->preview || !svc->preview->request || !path || !path[0]) return;
    i32 want_diff = (tm_ui_lens(st) == TREEMAP_LENS_GIT_DIFF && st->git_repo) ? 1 : 0;
    if (st->preview_req_valid && cstr_eq(st->preview_req_path, path) &&
        st->preview_req_want_diff == want_diff && st->preview_req_generation == gen) return;
    cstr_fmt(st->preview_req_path, sizeof(st->preview_req_path), "%s", path);
    st->preview_req_want_diff = want_diff;
    st->preview_req_generation = gen;
    st->preview_req_valid = 1;
    svc->preview->request(path, want_diff, gen);
}

static char g_tm_find_last[TM_APP_QUERY_MAX];
static u64 g_tm_find_last_gen;
static i32 g_tm_find_count;
static i32 g_tm_find_dirs;
static u8 g_tm_find_hit[TM_INDEX_MAX_NODES];
static char g_tm_find_single[TM_APP_PATH_MAX];

static void tm_ui_find_refresh(AppState *st, const TreemapServices *svc, const FileIndexSnapshot *snap) {
    u64 gen = snap ? snap->generation : 0;
    if (cstr_eq(st->find_query, g_tm_find_last) && g_tm_find_last_gen == gen) return;
    cstr_fmt(g_tm_find_last, sizeof(g_tm_find_last), "%s", st->find_query);
    g_tm_find_last_gen = gen;
    g_tm_find_count = 0;
    g_tm_find_dirs = 0;
    g_tm_find_single[0] = '\0';
    if (!snap || !st->find_query[0]) return;
    i32 len = (i32)cstr_len(st->find_query);
    for (u32 n = 1; n < snap->node_count && n < TM_INDEX_MAX_NODES; ++n) {
        const FileIndexNode *node = &snap->nodes[n];
        g_tm_find_hit[n] = !(node->flags & TM_NODE_GROUP) &&
            fastc_fuzzy_score(st->find_query, len, snap->names + node->name_off, node->name_len) >= 0;
        if (!g_tm_find_hit[n]) continue;
        g_tm_find_count++;
        i32 dir = (node->flags & TM_NODE_DIR) != 0;
        if (dir) g_tm_find_dirs++;
        if (g_tm_find_count == 1 || (dir && g_tm_find_dirs == 1)) {
            tm_node_path(svc, snap, n, g_tm_find_single, sizeof(g_tm_find_single));
        }
    }
}

static char g_tm_pal_last_query[TM_APP_QUERY_MAX];
static u64 g_tm_pal_last_gen;
static u32 g_tm_pal_hit_nodes[TM_PAL_MAX];
static i32 g_tm_pal_hit_scores[TM_PAL_MAX];
static char g_tm_pal_size_hints[TM_PAL_MAX][24];

static void tm_ui_palette_files(AppState *st, const TreemapServices *svc, const FileIndexSnapshot *snap) {
    u64 gen = snap ? snap->generation : 0;
    if (cstr_eq(st->palette_query, g_tm_pal_last_query) && g_tm_pal_last_gen == gen) return;
    cstr_fmt(g_tm_pal_last_query, sizeof(g_tm_pal_last_query), "%s", st->palette_query);
    g_tm_pal_last_gen = gen;
    g_pal_count = 0;
    if (!snap || !st->palette_query[0]) return;
    i32 qlen = (i32)cstr_len(st->palette_query);
    i32 found = 0;
    for (u32 n = 1; n < snap->node_count; ++n) {
        const FileIndexNode *node = &snap->nodes[n];
        if (node->flags & TM_NODE_GROUP) continue;
        const char *name = snap->names + node->name_off;
        i32 nlen = node->name_len;
        if (nlen <= 0) continue;
        i32 score = fastc_fuzzy_score(st->palette_query, qlen, name, nlen);
        if (score < 0) continue;
        if (found == TM_PAL_MAX && score <= g_tm_pal_hit_scores[found - 1]) continue;
        i32 at = found < TM_PAL_MAX ? found : TM_PAL_MAX - 1;
        while (at > 0 && score > g_tm_pal_hit_scores[at - 1]) {
            g_tm_pal_hit_scores[at] = g_tm_pal_hit_scores[at - 1];
            g_tm_pal_hit_nodes[at] = g_tm_pal_hit_nodes[at - 1];
            at--;
        }
        g_tm_pal_hit_scores[at] = score;
        g_tm_pal_hit_nodes[at] = n;
        if (found < TM_PAL_MAX) found++;
    }
    for (i32 i = 0; i < found; ++i) {
        u32 node = g_tm_pal_hit_nodes[i];
        PalItem *it = &g_pal_items[i];
        it->path[0] = '\0';
        tm_node_path(svc, snap, node, it->path, sizeof(it->path));
        if (!it->path[0]) continue;
        tm_node_name(snap, node, it->name, sizeof(it->name));
        it->bytes = snap->nodes[node].bytes;
        it->is_dir = (snap->nodes[node].flags & TM_NODE_DIR) != 0;
        treemap_fmt_size(it->bytes, g_tm_pal_size_hints[i], sizeof(g_tm_pal_size_hints[i]));
        g_pal_count = i + 1;
    }
}

static void tm_ui_open_find(App *app, AppState *st) {
    st->find_query[0] = 0;
    st->find_open = 1;
    st->find_focus_req = 1;
    ui_focus(app, NULL);
}

static void tm_ui_open_palette(App *app, AppState *st, const char *query) {
    st->palette_open = 1;
    cstr_fmt(st->palette_query, sizeof(st->palette_query), "%s", query ? query : "");
    st->palette_last_query[0] = '\0';
    g_tm_pal_last_query[0] = '\0';
    st->palette_dirty = 1;
    st->palette_sel = 0;
    st->find_open = 0;
    ui_focus(app, NULL);
}

static void tm_ui_open_folder_fallback(AppState *st, const TreemapServices *svc) {
    st->modal = TM_MODAL_ROOT;
    const char *start = st->root[0] ? st->root
                        : (svc && svc->default_root ? svc->default_root() : "");
    cstr_fmt(st->modal_input, sizeof(st->modal_input), "%s", start ? start : "");
    st->modal_focus_req = 1;
    st->browse_choice = 0;
    st->browse_scroll = 0;
    st->browse_rev = svc && svc->browse_revision ? svc->browse_revision() : 0;
    st->browse_req[0] = '\0';
    st->browse_pending = 0;
    g_browse_have = 0;
    if (svc && svc->browse_dir && st->modal_input[0]) {
        cstr_fmt(st->browse_req, sizeof(st->browse_req), "%s", st->modal_input);
        svc->browse_dir(st->browse_req);
        st->browse_pending = 1;
    }
    st->modal_path[0] = '\0';
}

static void tm_ui_open_folder_modal(App *app, AppState *st) {
    const TreemapServices *svc = app->host ? app->host->treemap : NULL;
    if (svc && svc->pick_folder_start) {
        const char *start = st->root[0] ? st->root
                            : (svc->default_root ? svc->default_root() : "");
        if (svc->pick_folder_start("Open Folder", start ? start : "")) {
            st->pick_pending = 1;
            st->modal = TM_MODAL_NONE;
            st->palette_open = 0;
            st->menu_kind = TM_MENU_NONE;
            ui_focus(app, NULL);
            return;
        }
    }
    tm_ui_open_folder_fallback(st, svc);
    st->palette_open = 0;
    ui_focus(app, NULL);
}

static i32 tm_hidden_has(const AppState *st, const char *path) {
    i32 n = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    for (i32 i = 0; i < n; ++i) {
        if (cstr_eq(st->hidden_paths[i], path)) return i;
    }
    return -1;
}

static void tm_hidden_add(App *app, AppState *st, const char *path) {
    if (!path || !path[0] || cstr_eq(path, st->zoom_path)) return;
    if (cstr_len(path) >= TM_HIDDEN_PATH_MAX) return;
    if (tm_hidden_has(st, path) >= 0) return;
    if (st->hidden_count >= TM_HIDDEN_MAX) {
        tm_set_toast(st, tm_now_ms(&app->input), "Hidden path limit reached (32)");
        return;
    }
    undo_push(app, &st->hidden_count, sizeof(st->hidden_count));
    undo_push(app, st->hidden_paths, sizeof(st->hidden_paths));
    cstr_fmt(st->hidden_paths[st->hidden_count], sizeof(st->hidden_paths[0]), "%s", path);
    st->hidden_count++;
    undo_commit(app);
    st->hover_valid = 0;
    st->preview_req_valid = 0;
    if (st->selected_valid &&
        (cstr_eq(st->selected_path, path) || cstr_starts_with(st->selected_path, path))) {
        st->selected_valid = 0;
    }
    g_layout_valid = 0;
    tm_mark_persist(st);
    char msg[128];
    cstr_fmt(msg, sizeof(msg), "Hidden %s (Hidden button restores)", tm_basename(path));
    tm_set_toast(st, tm_now_ms(&app->input), msg);
}

static void tm_hidden_remove_at(App *app, AppState *st, i32 slot) {
    i32 n = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    if (slot < 0 || slot >= n) return;
    undo_push(app, &st->hidden_count, sizeof(st->hidden_count));
    undo_push(app, st->hidden_paths, sizeof(st->hidden_paths));
    for (i32 i = slot + 1; i < n; ++i) {
        cstr_fmt(st->hidden_paths[i - 1], sizeof(st->hidden_paths[0]), "%s", st->hidden_paths[i]);
    }
    st->hidden_count = n - 1;
    undo_commit(app);
    g_layout_valid = 0;
    st->preview_req_valid = 0;
    tm_mark_persist(st);
}

static void tm_hidden_clear(App *app, AppState *st) {
    if (st->hidden_count <= 0) return;
    undo_push(app, &st->hidden_count, sizeof(st->hidden_count));
    undo_push(app, st->hidden_paths, sizeof(st->hidden_paths));
    st->hidden_count = 0;
    undo_commit(app);
    g_layout_valid = 0;
    st->preview_req_valid = 0;
    tm_mark_persist(st);
}

static void tm_parent_path(const char *path, char *out, u32 cap) {
    out[0] = '\0';
    if (!path || !path[0]) return;
    const char *slash = cstr_find_last_char(path, '/');
    if (!slash || slash == path) return;
    usize n = (usize)(slash - path);
    if (n >= cap) n = cap - 1;
    MemoryCopy(out, path, n);
    out[n] = '\0';
}

/* ---- Pointer input (processed during draw before widgets build, using the
 * previous frame's custom-draw bounds; layout is rebuilt against them first) ---- */
static i32 tm_ui_anims_active(void) {
    if (g_ghost_count > 0) return 1;
    for (u32 i = 0; i < g_tile_count; ++i) {
        if (g_anim_kind[i] != 0) return 1;
    }
    return 0;
}

static i32 tm_ui_layout_pending(const AppState *st, const FileIndexSnapshot *snap) {
    if (st->viewer_open) return 0;
    if (!st->cv_valid) return 1;
    if (!g_layout_valid || g_layout_gen != (snap ? snap->generation : 0)) return 1;
    if (g_layout_w != st->cv_w || g_layout_h != st->cv_h ||
        g_layout_x != st->cv_x || g_layout_y != st->cv_y) return 1;
    if (g_layout_hide_binaries != st->hide_binaries || g_layout_metric != tm_ui_metric(st)) return 1;
    return !cstr_eq(g_layout_zoom, st->zoom_path);
}

static void tm_ui_handle_pointer(App *app, AppState *st, const TreemapServices *svc,
                                 const FileIndexSnapshot *snap, u64 now_ms) {
    FrameInput *in = &app->input;
    if (st->modal != TM_MODAL_NONE || st->palette_open || st->menu_kind != TM_MENU_NONE) return;
    if (ui_dropdown_is_open(app)) return;
    f32 mx = in->mouse_x;
    f32 my = in->mouse_y;
    if (st->viewer_open) {
        if (!st->vw_valid) return;
        DrawRect vb = draw_rect(st->vw_x, st->vw_y, st->vw_w, st->vw_h);
        if (tm_rect_contains(vb, mx, my) && in->wheel_y != 0.0f) {
            i32 step = Max(1, (i32)(f32_abs(in->wheel_y) * 3.0f));
            st->viewer_scroll += in->wheel_y < 0.0f ? step : -step;
            if (st->viewer_scroll < 0) st->viewer_scroll = 0;
            in->wheel_y = 0.0f;
        }
        i32 can_run = svc->can_launch && svc->can_launch(st->viewer_path);
        if (can_run && tm_rect_contains(vb, mx, my) && mouse_button_went_down(in, MOUSE_BUTTON_LEFT)) {
            if (st->viewer_click_ms > 0 && now_ms > st->viewer_click_ms &&
                now_ms - st->viewer_click_ms < 380) {
                tm_submit_simple(st, svc, TM_FILEOP_LAUNCH, st->viewer_path, "", now_ms);
                st->viewer_click_ms = 0;
            } else {
                st->viewer_click_ms = now_ms;
            }
        }
        return;
    }
    if (!st->root[0] || !snap) return;

    i32 over_popup = ui_pointer_in_popup(app) || ui_pointer_in_floating(app);
    if (st->cv_valid) {
        DrawRect cv = draw_rect(st->cv_x, st->cv_y, st->cv_w, st->cv_h);
        if (tm_ui_layout_pending(st, snap)) {
            tm_rebuild_layout(app, st, svc, snap, cv, now_ms, tm_ui_metric(st));
        }
        i32 hover_tile = -1;
        if (!over_popup && tm_rect_contains(cv, mx, my)) {
            for (i32 i = (i32)g_tile_count - 1; i >= 0; --i) {
                TreemapTile *t = &g_tiles[i];
                if (mx >= t->x && my >= t->y && mx < t->x + t->w && my < t->y + t->h) {
                    hover_tile = i;
                    break;
                }
            }
        }
        char hpath[TM_APP_PATH_MAX];
        hpath[0] = '\0';
        if (hover_tile >= 0) {
            tm_node_path(svc, snap, (u32)g_tiles[hover_tile].node_index, hpath, sizeof(hpath));
        }
        if (hpath[0]) {
            if (!st->hover_valid || !cstr_eq(st->hover_path, hpath)) {
                st->hover_valid = 1;
                cstr_fmt(st->hover_path, sizeof(st->hover_path), "%s", hpath);
                st->hover_since_ms = now_ms;
            }
            ui_set_cursor(app, UI_CURSOR_HAND);
        } else {
            st->hover_valid = 0;
            st->hover_path[0] = '\0';
        }
        if (hover_tile >= 0 && hpath[0] && !over_popup) {
            TreemapTile *ht = &g_tiles[hover_tile];
            i32 is_dir = (snap->nodes[(u32)ht->node_index].flags & TM_NODE_DIR) != 0;
            if (!ui_has_text_focus(app) && key_went_down(in, 'h') && hpath[0]) {
                char target[TM_HIDDEN_PATH_MAX];
                target[0] = '\0';
                if (key_is_held(in, KEY_SHIFT) && !is_dir) tm_parent_path(hpath, target, sizeof(target));
                else cstr_fmt(target, sizeof(target), "%s", hpath);
                if (target[0]) tm_hidden_add(app, st, target);
                tm_ui_consume_key(in, 'h');
            }
            if (mouse_button_went_down(in, MOUSE_BUTTON_LEFT) && hpath[0]) {
                i32 dbl = cstr_eq(st->last_click_path, hpath) && now_ms > st->last_click_ms &&
                          now_ms - st->last_click_ms < 450;
                cstr_fmt(st->last_click_path, sizeof(st->last_click_path), "%s", hpath);
                st->last_click_ms = now_ms;
                cstr_fmt(st->selected_path, sizeof(st->selected_path), "%s", hpath);
                st->selected_valid = 1;
                st->preview_req_valid = 0;
                if (is_dir) {
                    i32 header_hit = my < ht->y + ht->header_h;
                    if (ht->header_h == 0.0f || header_hit || dbl) tm_nav_enter(st, hpath);
                } else {
                    tm_text_click_open(st, svc, hpath);
                }
            }
            if (mouse_button_went_down(in, MOUSE_BUTTON_RIGHT) && hpath[0]) {
                cstr_fmt(st->selected_path, sizeof(st->selected_path), "%s", hpath);
                st->selected_valid = 1;
                st->preview_req_valid = 0;
                st->menu_kind = TM_MENU_CONTEXT;
                st->menu_just_opened = 1;
                st->menu_x = (i32)mx;
                st->menu_y = (i32)my;
                cstr_fmt(st->menu_path, sizeof(st->menu_path), "%s", hpath);
                st->menu_is_dir = is_dir;
                ui_focus(app, NULL);
            }
        } else if (!over_popup && tm_rect_contains(cv, mx, my) &&
                   mouse_button_went_down(in, MOUSE_BUTTON_LEFT)) {
            st->selected_valid = 0;
            st->preview_req_valid = 0;
        }
    }
    if (st->preview_enabled && st->pv_valid) {
        DrawRect pb = draw_rect(st->pv_x, st->pv_y, st->pv_w, st->pv_h);
        if (tm_rect_contains(pb, mx, my) && in->wheel_y != 0.0f) {
            i32 step = Max(1, (i32)(f32_abs(in->wheel_y) * 3.0f));
            st->preview_scroll += in->wheel_y < 0.0f ? step : -step;
            if (st->preview_scroll < 0) st->preview_scroll = 0;
            in->wheel_y = 0.0f;
        }
        if (!over_popup && tm_rect_contains(pb, mx, my) &&
            mouse_button_went_down(in, MOUSE_BUTTON_LEFT)) {
            const char *target = st->preview_req_valid ? st->preview_req_path :
                                 st->selected_valid ? st->selected_path : NULL;
            if (target && target[0]) {
                cstr_fmt(st->viewer_path, sizeof(st->viewer_path), "%s", target);
                st->viewer_open = 1;
                st->viewer_scroll = 0;
                st->viewer_click_ms = 0;
                st->preview_req_valid = 0;
                ui_focus(app, NULL);
            }
        }
    }
}

/* ---- State sync, preview loading, operations ---- */
static void tm_ui_sync(App *app, AppState *st, const TreemapServices *svc, u64 now_ms) {
    FrameInput *in = &app->input;
    if (st->pick_pending && svc->pick_folder_poll) {
        char picked[TM_APP_PATH_MAX];
        picked[0] = '\0';
        i32 pr = svc->pick_folder_poll(picked, sizeof(picked));
        if (pr == 2) {
            st->pick_pending = 0;
            if (!picked[0] || !tm_open_root(st, svc, picked, now_ms)) {
                tm_toast_tone(st, now_ms, UI_ROLE_DANGER, "Unable to open that folder");
            }
        } else if (pr == 3) {
            st->pick_pending = 0;
            tm_ui_open_folder_fallback(st, svc);
            ui_focus(app, NULL);
        } else if (pr == 4 || pr == 0) {
            st->pick_pending = 0;
        }
    }
    if (svc->browse_revision && svc->browse_get) {
        u32 rev = svc->browse_revision();
        if (rev != st->browse_rev || !g_browse_have) {
            if (svc->browse_get(&g_browse_view)) {
                st->browse_rev = g_browse_view.revision;
                g_browse_have = 1;
                st->browse_pending = 0;
            }
        }
    }
    const char *svc_root = svc->current_root ? svc->current_root() : "";
    if (svc_root && svc_root[0] && !cstr_eq(st->root, svc_root)) {
        tm_root_prefs_store(st);
        cstr_fmt(st->root, sizeof(st->root), "%s", svc_root);
        tm_root_prefs_apply(st, svc_root);
        cstr_fmt(st->last_root, sizeof(st->last_root), "%s", svc_root);
        st->zoom_path[0] = '\0';
        st->nav_len = 1;
        st->nav_pos = 0;
        st->nav[0][0] = '\0';
        st->viewer_open = 0;
        st->viewer_path[0] = '\0';
        st->selected_valid = 0;
        st->hover_valid = 0;
        st->preview_req_valid = 0;
        st->index_gen = 0;
        st->menu_kind = TM_MENU_NONE;
        st->modal = TM_MODAL_NONE;
        st->palette_open = 0;
        st->find_open = 0;
        g_layout_valid = 0;
        tm_recent_add(st, svc_root);
        tm_mark_persist(st);
    } else if ((!svc_root || !svc_root[0]) && st->root[0]) {
        st->root[0] = '\0';
        st->zoom_path[0] = '\0';
        st->nav_len = 1;
        st->nav_pos = 0;
        st->nav[0][0] = '\0';
        st->viewer_open = 0;
        st->viewer_path[0] = '\0';
        st->selected_valid = 0;
        st->hover_valid = 0;
        st->preview_req_valid = 0;
        st->index_gen = 0;
        g_layout_valid = 0;
    }

    for (i32 ci = 0; ci < 4 && svc->poll_control; ++ci) {
        char cmd[2048];
        u64 seq = 0;
        if (!svc->poll_control(cmd, sizeof(cmd), &seq)) break;
        char reply[1024];
        tm_exec_control(app, st, svc, cmd, reply, sizeof(reply));
        if (svc->answer_control) svc->answer_control(seq, reply);
    }

    const FileIndexSnapshot *snap = svc->files ? svc->files->acquire() : NULL;
    if (snap) {
        if (snap->generation != st->index_gen) {
            st->index_gen = snap->generation;
            st->palette_dirty = 1;
            st->preview_req_valid = 0;
            /* Missing paths are conclusive only in a full, untruncated scan. */
            if ((snap->flags & TM_INDEX_FLAG_COMPLETE) &&
                !(snap->flags & (TM_INDEX_FLAG_SCANNING | TM_INDEX_FLAG_TRUNCATED | TM_INDEX_FLAG_SUMMARIZED)) &&
                svc->files->lookup) {
                u32 node = 0;
                if (st->selected_valid && !tm_lookup_node(svc, snap, st->selected_path, &node)) {
                    st->selected_valid = 0;
                    st->selected_path[0] = '\0';
                }
                if (st->hover_valid && !tm_lookup_node(svc, snap, st->hover_path, &node)) {
                    st->hover_valid = 0;
                    st->hover_path[0] = '\0';
                }
                if (st->viewer_open && !tm_lookup_node(svc, snap, st->viewer_path, &node)) {
                    st->viewer_open = 0;
                    st->viewer_path[0] = '\0';
                    st->viewer_click_ms = 0;
                }
            }
            if (svc->preview && svc->preview->git_refresh) svc->preview->git_refresh();
        }
        st->scanning = (snap->flags & TM_INDEX_FLAG_SCANNING) ||
                       !(snap->flags & TM_INDEX_FLAG_COMPLETE) ||
                       (svc->files && svc->files->busy());
        st->truncated = (snap->flags & TM_INDEX_FLAG_TRUNCATED) != 0;
        st->total_bytes = snap->total_bytes;
        st->node_count = snap->node_count;
        st->scan_ms = snap->scan_ms;
    }
    if (svc->lines) {
        if (svc->lines->request) svc->lines->request();
        u64 lrev = svc->lines->revision ? svc->lines->revision() : 0;
        if (lrev != g_line_rev) {
            u64 lgen = 0;
            TmLensSummary lsum;
            MemoryZeroStruct(&lsum);
            if (svc->lines->copy_lens &&
                svc->lines->copy_lens(g_lens_nodes, TM_INDEX_MAX_NODES, &lsum, &lgen, NULL)) {
                g_line_rev = lrev;
                g_lens_sum = lsum;
                if (g_lens_gen != lgen) {
                    g_lens_gen = lgen;
                    g_layout_valid = 0;
                    g_git_data_rev = 0;
                    g_color_serial++;
                    if (g_color_serial == 0) g_color_serial = 1;
                    g_label_valid = 0;
                }
            }
        }
    }
    if (svc->files && svc->files->focus) svc->files->focus(st->zoom_path);
    if (svc->preview && svc->preview->set_git_scope) {
        svc->preview->set_git_scope(st->zoom_path);
    }
    if (svc->preview && svc->preview->repo_state) {
        char branch[64];
        branch[0] = '\0';
        i32 repo = svc->preview->repo_state(branch, sizeof(branch));
        if (repo != st->git_repo || !cstr_eq(branch, st->git_branch)) {
            st->git_repo = repo;
            cstr_fmt(st->git_branch, sizeof(st->git_branch), "%s", branch);
            st->preview_req_valid = 0;
        }
    }
    if (svc->preview && svc->preview->git_revision &&
        svc->preview->git_revision() != g_git_data_rev) {
        g_layout_valid = 0;
    }
    if (svc->ops) {
        if (svc->ops->revision) {
            u64 rev = svc->ops->revision();
            if (rev != st->op_rev_seen) {
                st->op_rev_seen = rev;
                st->last_undo_kind = 2;
            }
        }
        st->can_undo = svc->ops->can_undo() > 0;
        st->can_redo = svc->ops->can_redo() > 0;
        if (st->op_id) {
            FileOpStatus ost;
            MemoryZeroStruct(&ost);
            if (svc->ops->status(st->op_id, &ost)) {
                st->can_undo = ost.can_undo > 0;
                st->can_redo = ost.can_redo > 0;
                if ((ost.state == TM_FILEOP_STATE_DONE || ost.state == TM_FILEOP_STATE_FAILED) &&
                    !st->op_reported) {
                    st->op_reported = 1;
                    st->op_pid = ost.pid;
                    if (ost.state == TM_FILEOP_STATE_FAILED) {
                        tm_toast_tone(st, now_ms, UI_ROLE_DANGER,
                                      ost.message[0] ? ost.message : "File operation failed");
                    } else if (st->op_seen_kind == TM_FILEOP_LAUNCH) {
                        if (ost.pid > 1) {
                            char msg[64];
                            cstr_fmt(msg, sizeof(msg), "Launched (pid %lld)", (i64)ost.pid);
                            tm_set_toast(st, now_ms, msg);
                        } else {
                            tm_set_toast(st, now_ms, "Launched");
                        }
                    } else {
                        st->selected_valid = 0;
                        st->hover_valid = 0;
                        if (svc->files) svc->files->request_rescan();
                    }
                    st->op_id = 0;
                }
            }
        }
    }

    tm_ui_handle_pointer(app, st, svc, snap, now_ms);
    const char *want = NULL;
    if (st->viewer_open && st->viewer_path[0]) {
        want = st->viewer_path;
    } else if (st->preview_enabled) {
        if (st->hover_valid && now_ms >= st->hover_since_ms + 110ULL) want = st->hover_path;
        else if (st->selected_valid) want = st->selected_path;
    }
    if (snap && want && want[0]) {
        tm_ui_request_preview(st, svc, want, snap->generation);
    } else if (!snap || !st->preview_enabled || !st->preview_req_valid) {
        /* Keep a valid hover preview clickable while crossing into the panel. */
        if (st->preview_req_path[0] && svc->preview && svc->preview->cancel) svc->preview->cancel();
        st->preview_req_valid = 0;
        st->preview_req_path[0] = '\0';
    }
    if (snap) svc->files->release(snap);
    (void)in;
}

/* ---- Keyboard shortcuts ---- */
static void tm_ui_shortcuts(App *app, AppState *st, const TreemapServices *svc, u64 now_ms) {
    FrameInput *in = &app->input;
    i32 ctrl_early = (in->modifiers & MODIFIER_CTRL) != 0;
    if (ctrl_early && (key_went_down(in, 'z') || key_went_down(in, 'y'))) {
        i32 redo = key_went_down(in, 'y') || (in->modifiers & MODIFIER_SHIFT) ||
                   key_is_held(in, KEY_SHIFT);
        tm_undo_redo(app, st, svc, redo, now_ms);
        return;
    }
    if (st->modal != TM_MODAL_NONE || st->palette_open || st->menu_kind != TM_MENU_NONE) return;
    if (ui_dropdown_is_open(app)) return;

    if (mouse_button_went_down(in, MOUSE_BUTTON_BACK) || in->nav_back) {
        if (tm_nav_back(st)) st->preview_req_valid = 0;
        st->viewer_click_ms = 0;
    }
    if (mouse_button_went_down(in, MOUSE_BUTTON_FORWARD) || in->nav_forward) {
        tm_nav_forward(st);
    }

    if (st->find_open && key_went_down(in, KEY_ESCAPE)) {
        st->find_open = 0;
        ui_focus(app, NULL);
        tm_ui_consume_key(in, KEY_ESCAPE);
        return;
    }

    if (st->viewer_open) {
        if (key_went_down(in, KEY_ESCAPE)) {
            st->viewer_open = 0;
            st->viewer_path[0] = '\0';
            st->viewer_scroll = 0;
            st->viewer_click_ms = 0;
            tm_ui_consume_key(in, KEY_ESCAPE);
            return;
        }
        if (ui_has_text_focus(app)) return;
        if (key_down_or_repeat(in, KEY_PAGEDOWN) || key_went_down(in, KEY_SPACE)) st->viewer_scroll += 18;
        if (key_down_or_repeat(in, KEY_PAGEUP)) st->viewer_scroll -= 18;
        if (key_down_or_repeat(in, KEY_DOWN)) st->viewer_scroll += 1;
        if (key_down_or_repeat(in, KEY_UP)) st->viewer_scroll -= 1;
        if (st->viewer_scroll < 0) st->viewer_scroll = 0;
        return;
    }

    if (ui_has_text_focus(app)) return;
    i32 ctrl = (in->modifiers & MODIFIER_CTRL) != 0;
    i32 alt = (in->modifiers & MODIFIER_ALT) != 0;
    if (alt && key_went_down(in, KEY_UP)) {
        tm_go_up(app, st, svc, now_ms);
        st->preview_req_valid = 0;
        return;
    }
    if (key_went_down(in, KEY_ESCAPE)) {
        if (st->find_open) {
            st->find_open = 0;
            ui_focus(app, NULL);
        } else if (tm_nav_back(st)) {
            st->preview_req_valid = 0;
        }
        tm_ui_consume_key(in, KEY_ESCAPE);
        return;
    }
    if (ctrl && key_went_down(in, 'f')) {
        tm_ui_open_find(app, st);
        return;
    }
    if (!ctrl && !alt && (key_went_down(in, '/') || key_went_down(in, 'f'))) {
        tm_ui_open_find(app, st);
        return;
    }
    if (ctrl && (key_went_down(in, 'p') || key_went_down(in, 'k'))) {
        tm_ui_open_palette(app, st, "");
        return;
    }
    if (ctrl && key_went_down(in, 'o')) {
        tm_ui_open_folder_modal(app, st);
        return;
    }
    if (ctrl && key_went_down(in, ',')) {
        st->modal = TM_MODAL_OPTIONS;
        ui_focus(app, NULL);
        return;
    }
    if (key_went_down(in, KEY_F1) || (!ctrl && !alt && key_went_down(in, '?'))) {
        st->modal = TM_MODAL_HELP;
        ui_focus(app, NULL);
        return;
    }
    if (!ctrl && !alt) {
        if (key_went_down(in, 'h') && st->selected_valid && st->selected_path[0]) {
            char target[TM_HIDDEN_PATH_MAX];
            target[0] = '\0';
            if (key_is_held(in, KEY_SHIFT)) tm_parent_path(st->selected_path, target, sizeof(target));
            else cstr_fmt(target, sizeof(target), "%s", st->selected_path);
            if (target[0] && !cstr_eq(target, st->zoom_path)) tm_hidden_add(app, st, target);
            tm_ui_consume_key(in, 'h');
            return;
        }
        if (key_went_down(in, 'p')) {
            undo_push(app, &st->preview_enabled, sizeof(st->preview_enabled));
            st->preview_enabled = !st->preview_enabled;
            undo_commit(app);
            tm_mark_persist(st);
            return;
        }
        if (key_went_down(in, 'g')) {
            undo_push(app, &st->lens, sizeof(st->lens));
            st->lens = st->lens == TREEMAP_LENS_GIT_DIFF ? TREEMAP_LENS_FILE_TYPE : TREEMAP_LENS_GIT_DIFF;
            st->lens_preview = st->lens;
            undo_commit(app);
            st->preview_req_valid = 0;
            tm_mark_persist(st);
            return;
        }
        if (key_went_down(in, 'r')) {
            if (svc->files) svc->files->request_rescan();
            tm_set_toast(st, now_ms, "Rescan started");
            return;
        }
        if (key_went_down(in, KEY_DELETE) && st->selected_valid) {
            tm_submit_simple(st, svc, TM_FILEOP_TRASH, st->selected_path, "", now_ms);
            return;
        }
        if (key_went_down(in, KEY_LEFT) || key_went_down(in, KEY_UP) ||
            key_went_down(in, KEY_RIGHT) || key_went_down(in, KEY_DOWN)) {
            if (g_tile_count > 0 && svc->files) {
                const FileIndexSnapshot *snap = svc->files->acquire();
                if (snap) {
                    i32 cur = -1;
                    for (u32 i = 0; i < g_tile_count; ++i) {
                        char p[TM_APP_PATH_MAX];
                        p[0] = '\0';
                        tm_node_path(svc, snap, (u32)g_tiles[i].node_index, p, sizeof(p));
                        if (st->selected_valid && cstr_eq(p, st->selected_path)) {
                            cur = (i32)i;
                            break;
                        }
                    }
                    i32 delta = (key_went_down(in, KEY_LEFT) || key_went_down(in, KEY_UP)) ? -1 : 1;
                    if (cur < 0) cur = 0;
                    else cur = (cur + delta + (i32)g_tile_count) % (i32)g_tile_count;
                    char p[TM_APP_PATH_MAX];
                    p[0] = '\0';
                    tm_node_path(svc, snap, (u32)g_tiles[cur].node_index, p, sizeof(p));
                    if (p[0]) {
                        cstr_fmt(st->selected_path, sizeof(st->selected_path), "%s", p);
                        st->selected_valid = 1;
                        st->preview_req_valid = 0;
                    }
                    svc->files->release(snap);
                }
            }
        }
    }
}

/* ---- Custom draw: treemap canvas, preview body, viewer body ---- */
static void tm_canvas_draw(App *app, DrawRect bounds, void *data) {
    AppState *st = ((TmUiDrawCtx *)data)->st;
    const TreemapServices *svc = app->host ? app->host->treemap : NULL;
    if (!svc || !svc->files) return;
    FrameInput *in = &app->input;
    const UITheme *th = ui_theme();
    u64 now_ms = tm_now_ms(in);
    st->cv_x = bounds.x;
    st->cv_y = bounds.y;
    st->cv_w = bounds.w;
    st->cv_h = bounds.h;
    st->cv_valid = 1;
    const FileIndexSnapshot *snap = svc->files->acquire();
    if (!snap) return;
    /* Only sync consumes generation changes; a mid-frame publish needs another pass. */
    if (snap->generation != st->index_gen) app->window.event_driven = 0;
    st->scanning = (snap->flags & TM_INDEX_FLAG_SCANNING) || !(snap->flags & TM_INDEX_FLAG_COMPLETE) ||
                   svc->files->busy();
    st->truncated = (snap->flags & TM_INDEX_FLAG_TRUNCATED) != 0;

    i32 lens_eff = tm_ui_lens(st);
    i32 metric_eff = tm_ui_metric(st);
    i32 need = !g_layout_valid || g_layout_gen != snap->generation ||
               g_layout_w != bounds.w || g_layout_h != bounds.h ||
               g_layout_x != bounds.x || g_layout_y != bounds.y ||
               g_layout_hide_binaries != st->hide_binaries || g_layout_metric != metric_eff || !cstr_eq(g_layout_zoom, st->zoom_path);
    if (need) tm_rebuild_layout(app, st, svc, snap, bounds, now_ms, metric_eff);
    if (!g_label_valid || g_label_lens != lens_eff || g_label_metric != metric_eff ||
        g_label_git_rev != g_git_data_rev) {
        tm_relabel_tiles(app, st, svc, snap, lens_eff, metric_eff);
    }

    i32 find_hl = st->find_open && st->find_query[0];
    f32 pulse = 0.0f;
    if (find_hl) {
        g_find_pulse_t += Clamp(0.0f, in->dt, 0.1f);
        if (g_find_pulse_t > 1000.0f) g_find_pulse_t = 0.0f;
        i32 k = (i32)g_find_pulse_t;
        f32 frac = g_find_pulse_t - (f32)k;
        f32 tri = frac < 0.5f ? (frac * 2.0f) : ((1.0f - frac) * 2.0f);
        pulse = tri * tri * (3.0f - 2.0f * tri);
    } else {
        g_find_pulse_t = 0.0f;
    }

    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, th->sunken_bg);
    if (g_tile_count == 0) {
        i32 lines_waiting = tm_ui_metric(st) == TM_METRIC_LINES &&
                            (!snap || g_lens_gen != snap->generation);
        const char *msg = st->scanning ? "Scanning folder metrics..."
                         : (lines_waiting ? "Counting lines in files..."
                         : (st->hide_binaries && tm_ui_metric(st) == TM_METRIC_BYTES
                                ? "No visible files in this folder"
                                : "No visible files with a positive weight in this folder"));
        app_text(app, (f32)(bounds.x + 14), (f32)(bounds.y + 16), bounds, th->text_muted, 0, "%s", msg);
    }
    b32 is_light = th->is_light;
    for (u32 i = 0; i < g_tile_count; ++i) {
        TreemapTile *t = &g_tiles[i];
        f32 x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
        tm_animations_step(st, now_ms, &x, &y, &w, &h, i);
        f32 alpha_f = 1.0f;
        if (g_anim_kind[i] == 2 && g_anim_ms[i] > 0) {
            u64 elapsed = now_ms > g_anim_start[i] ? now_ms - g_anim_start[i] : 0;
            alpha_f = Clamp(0.0f, (f32)elapsed / (f32)g_anim_ms[i], 1.0f);
        }
        if (w < 1.0f || h < 1.0f) continue;
        u32 node = (u32)t->node_index;
        if (node >= snap->node_count) continue;
        char path[TM_APP_PATH_MAX];
        path[0] = '\0';
        tm_node_path(svc, snap, node, path, sizeof(path));
        i32 is_dir = (snap->nodes[node].flags & TM_NODE_DIR) != 0;
        tm_ensure_node_colors(st, lens_eff, snap, node, t->depth);
        DrawColor body = g_node_body[node];
        DrawColor hdr = g_node_hdr[node];
        DrawColor border = g_node_border[node];
        i32 is_hover = st->hover_valid && cstr_eq(path, st->hover_path);
        i32 is_sel = st->selected_valid && cstr_eq(path, st->selected_path);
        i32 is_find = find_hl && g_tm_find_last_gen == snap->generation && g_tm_find_hit[node];
        f32 ix = x;
        f32 iy = y;
        f32 iw = w > 2.0f ? w - 1.0f : w;
        f32 ih = h > 2.0f ? h - 1.0f : h;
        if (alpha_f < 1.0f) {
            body.a = (u8)((f32)body.a * alpha_f);
            hdr.a = (u8)((f32)hdr.a * alpha_f);
            border.a = (u8)((f32)border.a * alpha_f);
        }
        if (is_dir) {
            if (is_find) {
                hdr = oklab_adjust(hdr, is_light ? (-0.06f - 0.05f * pulse) : (+0.09f + 0.07f * pulse), 1.25f);
                border = oklab_lerp(border, th->focus_border, 0.55f + 0.35f * pulse);
            } else if (find_hl) {
                hdr = oklab_adjust(hdr, is_light ? +0.04f : -0.05f, 0.55f);
            }
            if (is_hover) {
                hdr = oklab_adjust(hdr, is_light ? -0.055f : +0.08f, 1.25f);
                border = oklab_adjust(border, is_light ? -0.14f : +0.16f, 1.30f);
            }
            if (is_sel) border = oklab_lerp(border, th->focus_border, 0.85f);
            if (alpha_f < 1.0f) {
                hdr.a = (u8)((f32)hdr.a * alpha_f);
                border.a = (u8)((f32)border.a * alpha_f);
            }
            app_rect(app, ix, iy, iw, ih, border);
            if (iw > 2.0f && ih > 2.0f) {
                app_rect(app, ix + 1.0f, iy + 1.0f, iw - 2.0f, ih - 2.0f, t->header_h > 0.0f ? body : hdr);
            }
            if (!t->header_h && iw >= 5.0f && ih >= 4.0f) {
                app_rect(app, ix, iy, Min(24.0f, iw * 0.45f), Min(3.0f, ih * 0.35f), th->text_muted);
            }
            if (t->header_h >= 12.0f && iw > 2.0f && ih > t->header_h + 1.0f) {
                app_rect(app, ix + 1.0f, iy + 1.0f, Max(0.0f, iw - 2.0f), t->header_h - 1.0f, hdr);
                app_rect(app, ix + 1.0f, iy + t->header_h, Max(0.0f, iw - 2.0f), 1.0f, border);
            }
            if (is_sel && alpha_f > 0.5f) {
                app_rect(app, ix, iy, iw, 2.0f, th->focus_border);
                app_rect(app, ix, iy + ih - 2.0f, iw, 2.0f, th->focus_border);
                app_rect(app, ix, iy, 2.0f, ih, th->focus_border);
                app_rect(app, ix + iw - 2.0f, iy, 2.0f, ih, th->focus_border);
            }
        } else {
            DrawColor fill = body;
            if (is_find) fill = oklab_adjust(fill, is_light ? (-0.06f - 0.06f * pulse) : (+0.08f + 0.09f * pulse), 1.18f);
            else if (find_hl) fill = oklab_adjust(fill, is_light ? +0.05f : -0.09f, 0.42f);
            if (is_hover) fill = oklab_adjust(fill, is_light ? -0.06f : +0.09f, 1.18f);
            if (alpha_f < 1.0f) fill.a = (u8)((f32)fill.a * alpha_f);
            app_rect(app, ix, iy, iw, ih, fill);
            if (is_find && alpha_f > 0.5f) {
                DrawColor edge = oklab_lerp(th->focus_border, th->text, pulse * 0.55f);
                f32 bw = (iw >= 8.0f && ih >= 8.0f) ? 2.0f : 1.0f;
                app_rect(app, ix, iy, iw, bw, edge);
                app_rect(app, ix, iy + ih - bw, iw, bw, edge);
                app_rect(app, ix, iy, bw, ih, edge);
                app_rect(app, ix + iw - bw, iy, bw, ih, edge);
            } else if (is_sel || is_hover) {
                DrawColor edge = is_sel ? th->focus_border
                                        : oklab_adjust(fill, is_light ? -0.24f : +0.24f, 1.10f);
                app_rect(app, ix, iy, iw, 1.0f, edge);
                app_rect(app, ix, iy + ih - 1.0f, iw, 1.0f, edge);
                app_rect(app, ix, iy, 1.0f, ih, edge);
                app_rect(app, ix + iw - 1.0f, iy, 1.0f, ih, edge);
            }
        }
        if (alpha_f <= 0.45f) continue;
        if (is_dir) {
            f32 label_h = t->header_h > 0.0f ? Min(t->header_h, ih) : ih;
            if (label_h >= 16.0f && iw >= 24.0f && g_labels[i][0]) {
                DrawRect hclip = draw_rect((i32)ix + 4, (i32)iy + 1, (i32)iw - 8, (i32)label_h - 2);
                DrawColor hcol = (is_hover || is_find) ? th->text
                               : find_hl ? th->text_dim : th->text;
                f32 ty = iy + Max(1.0f, (label_h - app->text.size) * 0.5f);
                app_text(app, ix + 5.0f, ty, hclip, hcol, UI_BOLD, "%s", g_labels[i]);
            }
        } else if (ih >= 22.0f && g_labels[i][0]) {
            DrawRect tclip = draw_rect((i32)ix + 4, (i32)iy + 1, Max(0, (i32)iw - 8), Max(0, (i32)ih - 2));
            f32 ty = ih >= 26.0f ? iy + 4.0f : iy + 2.0f;
            DrawColor fg = (is_hover || is_find) ? th->text
                         : find_hl ? th->text_dim : th->text;
            app_text(app, ix + 5.0f, ty, tclip, fg, is_find ? UI_BOLD : 0, "%s", g_labels[i]);
            if (ih >= 40.0f && g_subs[i][0]) {
                DrawColor sub = (is_hover || is_find) ? th->text
                              : find_hl ? th->text_dim : th->text_muted;
                app_text(app, ix + 5.0f, ty + 17.0f, tclip, sub, 0, "%s", g_subs[i]);
            }
        }
    }
    for (u32 i = 0; i < g_ghost_count; ++i) {
        GhostTile *gh = &g_ghosts[i];
        u64 elapsed = now_ms > gh->start_ms ? now_ms - gh->start_ms : 0;
        f32 k = gh->ms ? Clamp(0.0f, (f32)elapsed / (f32)gh->ms, 1.0f) : 1.0f;
        f32 shrink = 1.0f - 0.10f * k;
        f32 cx = gh->x + gh->w * 0.5f;
        f32 cy = gh->y + gh->h * 0.5f;
        f32 w = gh->w * shrink;
        f32 h = gh->h * shrink;
        DrawColor col = gh->color;
        col.a = (u8)((f32)col.a * (1.0f - k));
        app_rect(app, cx - w * 0.5f, cy - h * 0.5f, w, h, col);
        if (h >= 22.0f && w > 30.0f && gh->label[0]) {
            app_text(app, cx - w * 0.5f + 5.0f, cy - h * 0.5f + 3.0f,
                     draw_rect((i32)(cx - w * 0.5f), (i32)(cy - h * 0.5f), (i32)w, (i32)h),
                     tm_alpha(tm_theme_text_on(gh->color), (u8)((f32)255 * (1.0f - k))), 0, "%s", gh->label);
        }
    }

    svc->files->release(snap);
}

static void tm_preview_draw(App *app, DrawRect bounds, void *data) {
    AppState *st = ((TmUiDrawCtx *)data)->st;
    const TreemapServices *svc = app->host ? app->host->treemap : NULL;
    if (!svc) return;
    st->pv_x = bounds.x;
    st->pv_y = bounds.y;
    st->pv_w = bounds.w;
    st->pv_h = bounds.h;
    st->pv_valid = 1;
    const PreviewSnapshot *pv = st->preview_req_valid && svc->preview ? svc->preview->acquire() : NULL;
    tm_draw_preview_body(app, st, pv, bounds, &st->preview_scroll, 0);
    if (pv && svc->preview) svc->preview->release(pv);
}

static void tm_viewer_draw(App *app, DrawRect bounds, void *data) {
    AppState *st = ((TmUiDrawCtx *)data)->st;
    const TreemapServices *svc = app->host ? app->host->treemap : NULL;
    if (!svc) return;
    st->vw_x = bounds.x;
    st->vw_y = bounds.y;
    st->vw_w = bounds.w;
    st->vw_h = bounds.h;
    st->vw_valid = 1;
    const PreviewSnapshot *pv = st->preview_req_valid && svc->preview ? svc->preview->acquire() : NULL;
    tm_draw_preview_body(app, st, pv, bounds, &st->viewer_scroll, 1);
    if (pv && svc->preview) svc->preview->release(pv);
}

/* ---- Toolbar, find row ---- */
static void tm_ui_toolbar(App *app, AppState *st, const TreemapServices *svc,
                          const FileIndexSnapshot *snap, i32 blocked) {
    UIWidget *bar = ui_row(app, "tm_toolbar");
    bar->width = ui_fill();
    bar->height = ui_px(32.0f);
    bar->padding = 0.0f;
    bar->gap = 4.0f;
    ui_begin(app, bar);

    UIWidget *back = ui_icon_button(app, "tm_back", UI_ICON_CHEVRON_LEFT, UI_ROLE_QUIET,
                                    "Back (Alt+Left / mouse back)");
    back->width = ui_px(30.0f);
    back->height = ui_px(30.0f);
    tm_ui_disable(back, blocked || !(st->nav_pos > 0 || st->zoom_path[0]));
    if (tm_ui_clicked(app, st, back) && (st->nav_pos > 0 || st->zoom_path[0])) {
        tm_nav_back(st);
        st->preview_req_valid = 0;
    }
    UIWidget *fwd = ui_icon_button(app, "tm_fwd", UI_ICON_CHEVRON_RIGHT, UI_ROLE_QUIET,
                                   "Forward (Alt+Right / mouse forward)");
    fwd->width = ui_px(30.0f);
    fwd->height = ui_px(30.0f);
    tm_ui_disable(fwd, blocked || st->nav_pos + 1 >= st->nav_len);
    if (tm_ui_clicked(app, st, fwd) && st->nav_pos + 1 < st->nav_len) tm_nav_forward(st);

    i32 can_up = st->zoom_path[0] != 0;
    if (!can_up && st->root[0]) {
        char up_parent[TM_APP_PATH_MAX];
        tm_browse_parent(st->root, up_parent, sizeof(up_parent));
        can_up = up_parent[0] && !cstr_eq(up_parent, st->root);
    }
    UIWidget *up = ui_icon_button(app, "tm_up", UI_ICON_CHEVRON_UP, UI_ROLE_QUIET,
                                  "Up one level (Alt+Up)");
    up->width = ui_px(30.0f);
    up->height = ui_px(30.0f);
    tm_ui_disable(up, blocked || !can_up);
    if (tm_ui_clicked(app, st, up) && can_up) {
        tm_go_up(app, st, svc, tm_now_ms(&app->input));
        st->preview_req_valid = 0;
    }

    char crumb[640];
    tm_ui_status_buf(st, snap, crumb, sizeof(crumb));
    UIWidget *cpath = ui_button(app, "tm_crumb", "%s", crumb);
    ui_apply_role(cpath, UI_ROLE_QUIET);
    cpath->width = ui_fill();
    cpath->height = ui_px(30.0f);
    cpath->padding = 6.0f;
    cpath->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
    cpath->tooltip = st->root[0] ? st->root : "Open a folder";
    tm_ui_disable(cpath, blocked);
    if (tm_ui_clicked(app, st, cpath)) {
        if (st->zoom_path[0]) tm_nav_enter(st, "");
        else tm_ui_open_folder_modal(app, st);
    }

    {
        b32 show_folders = st->hide_wrappers ? 0 : 1;
        UIWidget *cb_f = ui_checkbox(app, "tm_show_folders", &show_folders, "Folders");
        cb_f->width = ui_px(72.0f);
        cb_f->height = ui_px(30.0f);
        cb_f->tooltip = "Show folder wrappers (uncheck for flat file tiles)";
        tm_ui_disable(cb_f, blocked);
        if (!blocked && show_folders != (st->hide_wrappers ? 0 : 1)) {
            undo_push(app, &st->hide_wrappers, sizeof(st->hide_wrappers));
            st->hide_wrappers = show_folders ? 0 : 1;
            undo_commit(app);
            g_layout_valid = 0;
            tm_mark_persist(st);
        }
        b32 show_bins = st->hide_binaries ? 0 : 1;
        UIWidget *cb_b = ui_checkbox(app, "tm_show_bins", &show_bins, "Bins");
        cb_b->width = ui_px(58.0f);
        cb_b->height = ui_px(30.0f);
        cb_b->tooltip = "Show binaries and executables in every metric";
        tm_ui_disable(cb_b, blocked);
        if (!blocked && show_bins != (st->hide_binaries ? 0 : 1)) {
            undo_push(app, &st->hide_binaries, sizeof(st->hide_binaries));
            st->hide_binaries = show_bins ? 0 : 1;
            undo_commit(app);
            g_layout_valid = 0;
            tm_mark_persist(st);
        }
    }

    if (st->hidden_count > 0) {
        char hidden_label[32];
        cstr_fmt(hidden_label, sizeof(hidden_label), "Hidden (%d)", Clamp(0, st->hidden_count, TM_HIDDEN_MAX));
        UIWidget *hidden_btn = ui_button(app, "tm_hidden_btn", "%s", hidden_label);
        ui_apply_role(hidden_btn, UI_ROLE_SECONDARY);
        hidden_btn->width = ui_px(82.0f);
        hidden_btn->height = ui_px(30.0f);
        hidden_btn->tooltip = "View or restore hidden files and folders";
        tm_ui_disable(hidden_btn, blocked);
        if (tm_ui_clicked(app, st, hidden_btn)) {
            if (st->menu_kind == TM_MENU_HIDDEN) {
                st->menu_kind = TM_MENU_NONE;
            } else {
                st->menu_kind = TM_MENU_HIDDEN;
                st->menu_just_opened = 1;
                st->hidden_scroll = 0;
                st->menu_x = Max(8, app->input.screen_w - 324);
                st->menu_y = 42;
                ui_focus(app, NULL);
            }
        }
    }

    i32 old_lens = st->lens;
    UIWidget *lens_dd = ui_dropdown(app, "tm_lens", &st->lens, &st->lens_preview,
                                    TREEMAP_LENS_LABELS, TREEMAP_LENS_COUNT);
    lens_dd->width = ui_px(126.0f);
    lens_dd->height = ui_px(30.0f);
    lens_dd->tooltip = "Color lens (hover options to preview)";
    tm_ui_disable(lens_dd, blocked);
    if (st->lens != old_lens) {
        st->lens_preview = st->lens;
        st->preview_req_valid = 0;
        tm_mark_persist(st);
    }

    i32 old_metric = st->metric;
    UIWidget *metric_dd = ui_dropdown(app, "tm_metric", &st->metric, &st->metric_preview,
                                      TM_METRIC_LABELS, TM_METRIC_COUNT);
    metric_dd->width = ui_px(106.0f);
    metric_dd->height = ui_px(30.0f);
    metric_dd->tooltip = "Code lines sizes by bytes when binaries or executables are visible";
    tm_ui_disable(metric_dd, blocked);
    if (st->metric != old_metric) {
        st->metric_preview = st->metric;
        tm_mark_persist(st);
    }

    UIWidget *pv = ui_icon_toggle_button(app, "tm_preview_btn", UI_ICON_SPLIT_V,
                                         st->preview_enabled, "Preview side panel (P)");
    pv->width = ui_px(30.0f);
    pv->height = ui_px(30.0f);
    tm_ui_disable(pv, blocked);
    if (tm_ui_clicked(app, st, pv)) {
        undo_push(app, &st->preview_enabled, sizeof(st->preview_enabled));
        st->preview_enabled = !st->preview_enabled;
        undo_commit(app);
        tm_mark_persist(st);
    }
    b32 pinned = tm_is_favorite(st, st->root) ? 1 : 0;
    UIWidget *pin = ui_icon_toggle_button(app, "tm_pin_btn", UI_ICON_PIN_UP, pinned,
                                          pinned ? "Unpin current folder (pinned folders open from start screen and palette)"
                                                 : "Pin current folder (pinned folders open from start screen and palette)");
    pin->width = ui_px(30.0f);
    pin->height = ui_px(30.0f);
    if (pinned) {
        pin->color = ui_theme()->accent_fill;
        pin->color_hot = ui_theme()->accent_fill;
    }
    tm_ui_disable(pin, blocked || !st->root[0]);
    if (tm_ui_clicked(app, st, pin) && st->root[0]) {
        tm_fav_toggle_feedback(st, st->root, tm_now_ms(&app->input));
    }
    UIWidget *ref = ui_icon_button(app, "tm_refresh_btn", UI_ICON_REFRESH, UI_ROLE_QUIET,
                                   "Rescan folder (R)");
    ref->width = ui_px(30.0f);
    ref->height = ui_px(30.0f);
    tm_ui_disable(ref, blocked);
    if (tm_ui_clicked(app, st, ref)) {
        if (svc->files) svc->files->request_rescan();
        tm_set_toast(st, tm_now_ms(&app->input), "Rescan started");
    }
    UIWidget *find = ui_icon_toggle_button(app, "tm_find_btn", UI_ICON_SEARCH, st->find_open,
                                           "Find files (Ctrl+F or /)");
    find->width = ui_px(30.0f);
    find->height = ui_px(30.0f);
    tm_ui_disable(find, blocked);
    if (tm_ui_clicked(app, st, find)) {
        if (st->find_open) {
            st->find_open = 0;
            ui_focus(app, NULL);
        } else {
            tm_ui_open_find(app, st);
        }
    }
    UIWidget *folder = ui_icon_button(app, "tm_folder_btn", UI_ICON_FOLDER, UI_ROLE_QUIET,
                                      "Open folder (Ctrl+O)");
    folder->width = ui_px(30.0f);
    folder->height = ui_px(30.0f);
    tm_ui_disable(folder, blocked);
    if (tm_ui_clicked(app, st, folder)) tm_ui_open_folder_modal(app, st);
    UIWidget *cmd = ui_icon_button(app, "tm_cmd_btn", UI_ICON_COMMAND, UI_ROLE_QUIET,
                                   "Command palette (Ctrl+P)");
    cmd->width = ui_px(30.0f);
    cmd->height = ui_px(30.0f);
    tm_ui_disable(cmd, blocked);
    if (tm_ui_clicked(app, st, cmd)) tm_ui_open_palette(app, st, "");
    UIWidget *gear = ui_icon_button(app, "tm_options_btn", UI_ICON_GEAR, UI_ROLE_QUIET,
                                    "Options (Ctrl+,)");
    gear->width = ui_px(30.0f);
    gear->height = ui_px(30.0f);
    tm_ui_disable(gear, blocked);
    if (tm_ui_clicked(app, st, gear)) {
        st->modal = TM_MODAL_OPTIONS;
        ui_focus(app, NULL);
    }

    ui_end(app);
}

static void tm_ui_find_row(App *app, AppState *st, const TreemapServices *svc,
                           const FileIndexSnapshot *snap, i32 blocked) {
    if (!st->find_open) return;
    UIWidget *row = ui_row(app, "tm_find_row");
    row->width = ui_fill();
    row->height = ui_px(32.0f);
    row->padding = 0.0f;
    row->gap = 6.0f;
    ui_begin(app, row);
    UIWidget *icon = ui_label(app, "tm_find_ico", "%s", "");
    icon->icon = UI_ICON_SEARCH;
    icon->width = ui_px(20.0f);
    icon->height = ui_px(30.0f);
    icon->color = ui_theme()->text_dim;
    UIWidget *tb = ui_textbox(app, "tm_find", st->find_query, (i32)sizeof(st->find_query));
    tb->width = ui_fill();
    tb->height = ui_px(30.0f);
    tb->background = ui_theme()->sunken_bg;
    tb->border = ui_theme()->border;
    tb->flags |= UI_MONO;
    tb->tooltip = "Fuzzy find by name. Enter opens the only matching folder, even if files also match.";
    tm_ui_disable(tb, blocked);
    if (st->find_focus_req) {
        ui_focus(app, tb);
        st->find_focus_req = 0;
    }
    tm_ui_find_refresh(st, svc, snap);
    /* Ctrl-F highlights the map. Off-screen fuzzy matches must not make
     * a single highlighted folder ambiguous. Keep indexed search as fallback. */
    u32 folder = 0;
    i32 folders = 0;
    i32 exact = 0;
    if (snap && st->find_query[0] && g_layout_gen == snap->generation && g_tm_find_dirs > 1) {
        for (u32 i = 0; i < g_tile_count && i < TM_TILE_CAP; ++i) {
            u32 n = (u32)g_tiles[i].node_index;
            if (n >= snap->node_count || !g_tm_find_hit[n]) continue;
            const FileIndexNode *node = &snap->nodes[n];
            if (!(node->flags & TM_NODE_DIR)) continue;
            i32 match = cstr_eq_nocase(snap->names + node->name_off, st->find_query);
            if (match < exact) continue;
            if (match > exact) folders = 0;
            exact = match;
            folder = n;
            folders++;
        }
    }
    char count_buf[48];
    if (!st->find_query[0]) cstr_fmt(count_buf, sizeof(count_buf), "Type to find");
    else if (g_tm_find_count == 0) cstr_fmt(count_buf, sizeof(count_buf), "No matches");
    else if (folders == 1 || g_tm_find_dirs == 1) cstr_fmt(count_buf, sizeof(count_buf), "%d found · Enter folder", g_tm_find_count);
    else cstr_fmt(count_buf, sizeof(count_buf), "%d match%s", g_tm_find_count, g_tm_find_count == 1 ? "" : "es");
    UIWidget *cnt = ui_label(app, "tm_find_count", "%s", count_buf);
    cnt->height = ui_px(30.0f);
    cnt->flags |= UI_ELLIPSIS;
    cnt->color = g_tm_find_count == 0 && st->find_query[0] ? ui_theme()->warn : ui_theme()->text_muted;
    UIWidget *clr = ui_icon_button(app, "tm_find_close", UI_ICON_CLOSE, UI_ROLE_QUIET, "Close find (Esc)");
    clr->width = ui_px(30.0f);
    clr->height = ui_px(30.0f);
    tm_ui_disable(clr, blocked);
    if (tm_ui_clicked(app, st, clr)) {
        st->find_open = 0;
        ui_focus(app, NULL);
    }
    ui_end(app);
    if (!blocked && (ui_is_focused(app, tb) || ui_has_text_focus(app)) &&
        key_went_down(&app->input, KEY_ENTER) && st->find_query[0]) {
        if (folders == 1 || g_tm_find_dirs == 1 || g_tm_find_count == 1) {
            char path[TM_APP_PATH_MAX] = {0};
            if (folders == 1) tm_node_path(svc, snap, folder, path, sizeof(path));
            tm_text_click_open(st, svc, folders == 1 ? path : g_tm_find_single);
            st->find_open = 0;
            ui_focus(app, NULL);
        } else if (g_tm_find_count > 1) {
            tm_ui_open_palette(app, st, st->find_query);
        }
        tm_ui_consume_key(&app->input, KEY_ENTER);
    }
}

static void tm_ui_readout(App *app, AppState *st, const TreemapServices *svc,
                          const FileIndexSnapshot *snap, i32 lens, i32 metric) {
    const UITheme *th = ui_theme();
    UIWidget *bar = ui_row(app, "tm_readout");
    bar->width = ui_fill();
    bar->height = ui_px(26.0f);
    bar->padding = 0.0f;
    bar->gap = 6.0f;
    ui_begin(app, bar);
    char info[640];
    info[0] = '\0';
    const FileIndexNode *hn = NULL;
    u32 hnode = 0;
    if (st->hover_valid && snap && svc && svc->files &&
        tm_lookup_node(svc, snap, st->hover_path, &hnode) && hnode < snap->node_count &&
        hnode < TM_INDEX_MAX_NODES && g_layout_gen == snap->generation && g_agg[hnode] > 0.0) {
        hn = &snap->nodes[hnode];
    }
    if (hn) {
        const char *path = st->hover_path[0] ? st->hover_path : "/";
        i32 lens_ready = snap && g_lens_gen == snap->generation;
        const TmLensNode *ln = (lens_ready && hnode < TM_INDEX_MAX_NODES) ? &g_lens_nodes[hnode] : NULL;
        if (lens == TREEMAP_LENS_REPETITION) {
            StrBuf rb = sb_from_buf(info, sizeof(info));
            sb_cstr(&rb, "Repetition: ");
            tm_repeat_counts(&rb, ln);
            if (ln && ln->repeat_kind) {
                sb_fmt(&rb, " tokens (%d%%)", (i32)(100.0f * tm_repeat_fraction(ln) + 0.5f));
                if (ln->repeat_tokens && ln->repeat_peer < (u32)snap->node_count && svc && svc->files) {
                    char peer_path[256];
                    peer_path[0] = '\0';
                    tm_node_path(svc, snap, ln->repeat_peer, peer_path, sizeof(peer_path));
                    const char *kind = ln->repeat_kind == 2 ? "exact" :
                                       ln->repeat_kind == 3 ? "renamed" : "partial";
                    sb_fmt(&rb, "  %s L%u -> %s:%u", kind, (u32)ln->repeat_line,
                           peer_path[0] ? peer_path : "?", (u32)ln->repeat_peer_line);
                }
            }
            sb_fmt(&rb, "  %s", path);
        } else {
        char sz[32];
        treemap_fmt_size(hn->bytes, sz, sizeof(sz));
        f64 total = g_layout_root_total > 0.0 ? g_layout_root_total : 1.0;
        i32 pct10 = (i32)(g_agg[hnode] * 1000.0 / total + 0.5);
        StrBuf sb = sb_from_buf(info, sizeof(info));
        sb_cstr(&sb, path);
        if (ln && !g_binary[hnode] && !(hn->flags & TM_NODE_SUMMARY)) {
            sb_fmt(&sb, "   \xc2\xb7   %u lines   \xc2\xb7   ", ln->lines);
            sb_u64(&sb, g_visible_code[hnode]);
            sb_cstr(&sb, " code");
        } else if (!ln && metric == TM_METRIC_LINES) {
            sb_cstr(&sb, "   \xc2\xb7   counting lines...");
        }
        sb_fmt(&sb, "   \xc2\xb7   %s (%d.%d%%)", sz, pct10 / 10, pct10 % 10);
        if (ln && (ln->fan_in > 0 || ln->fan_out > 0 || lens == TREEMAP_LENS_COUPLING)) {
            sb_fmt(&sb, "   \xc2\xb7   %u in / %u out", (u32)ln->fan_in, (u32)ln->fan_out);
        }
        if ((lens == TREEMAP_LENS_LINTER || (ln && ln->lint_total > 0)) && ln) {
            char lint_sum[160];
            tm_lint_summary_text(ln, lint_sum, sizeof(lint_sum));
            sb_fmt(&sb, "   \xc2\xb7   Linter: %s", lint_sum);
        }
        if (st->git_repo) {
            if (g_git_commits_node[hnode] > 0) {
                sb_fmt(&sb, "   \xc2\xb7   %u %s", g_git_commits_node[hnode],
                       g_git_commits_node[hnode] == 1 ? "commit" : "commits");
            }
            if (g_git_last_node[hnode] > 0) {
                char age[32];
                tm_relative_age(g_git_sum_app.now, g_git_last_node[hnode], age, sizeof(age));
                sb_fmt(&sb, "   \xc2\xb7   %s", age);
            }
            if (g_git_status_node[hnode] != TM_GIT_NONE) {
                u32 add = g_git_add_node[hnode];
                u32 del = g_git_del_node[hnode];
                if (add + del > 0) sb_fmt(&sb, "   \xc2\xb7   %s +%u / -%u",
                                          tm_git_status_label(g_git_status_node[hnode]), add, del);
                else sb_fmt(&sb, "   \xc2\xb7   %s", tm_git_status_label(g_git_status_node[hnode]));
            }
        }
        }
    } else if (snap && snap->node_count > 0) {
        StrBuf sb = sb_from_buf(info, sizeof(info));
        if ((lens == TREEMAP_LENS_ACTIVITY || lens == TREEMAP_LENS_RECENCY ||
             lens == TREEMAP_LENS_GIT_DIFF) && !st->git_repo) {
            i32 busy = svc && svc->preview && svc->preview->repo_busy && svc->preview->repo_busy();
            sb_cstr(&sb, busy ? "Scanning Git history..." : "Not a Git repository");
        } else {
            char sz[32];
            treemap_fmt_size(snap->total_bytes, sz, sizeof(sz));
            u32 files = snap->nodes[0].file_count;
            sb_fmt(&sb, "%u %s   \xc2\xb7   %s", files, files == 1 ? "file" : "files", sz);
            if (metric == TM_METRIC_LINES) {
                if (snap && g_lens_gen == snap->generation) {
                    sb_cstr(&sb, "   \xc2\xb7   ");
                    sb_u64(&sb, g_root_code);
                    sb_cstr(&sb, " code");
                } else {
                    sb_fmt(&sb, "   \xc2\xb7   counting lines...");
                }
            }
            if (st->hidden_count > 0) sb_fmt(&sb, "   \xc2\xb7   %d hidden", st->hidden_count);
        }
    }
    if (snap && (snap->flags & (TM_INDEX_FLAG_SUMMARIZED | TM_INDEX_FLAG_TRUNCATED))) {
        i32 incomplete = snap->flags & TM_INDEX_FLAG_TRUNCATED;
        UIWidget *coverage = ui_label(app, "tm_coverage", "%s", incomplete ? " Incomplete scan" : " Summarized");
        coverage->height = ui_fill();
        coverage->color = th->warn;
        coverage->tooltip = incomplete ? "Some paths could not be read. Totals may be incomplete."
            : "Zoom into a folder for more detail. Search, filters and code counts cover indexed detail only.";
    }
    if (metric == TM_METRIC_LINES && g_area_metric == TM_METRIC_BYTES) {
        UIWidget *scale = ui_label(app, "tm_area_scale", " Area: bytes");
        scale->color = th->text_muted;
        scale->height = ui_fill();
    }
    UIWidget *lbl = ui_label(app, "tm_readout_info", " %s", info[0] ? info : " ");
    lbl->width = ui_fill();
    lbl->height = ui_fill();
    lbl->flags |= UI_ELLIPSIS | UI_ALIGN_LEFT;
    lbl->color = hn ? th->text : th->text_muted;
    if (info[0]) lbl->tooltip = info;
    if (hn && info[0]) ui_set_tooltip(app, "%s", info);
    if (svc && svc->preview && svc->preview->repo_state) {
        char branch[64];
        branch[0] = '\0';
        i32 repo = svc->preview->repo_state(branch, sizeof(branch));
        if (repo) {
            char git_buf[160];
            StrBuf gb = sb_from_buf(git_buf, sizeof(git_buf));
            sb_fmt(&gb, "git:%s", branch[0] ? branch : "HEAD");
            TmGitSummary gs;
            MemoryZeroStruct(&gs);
            if (svc->preview->git_summary) svc->preview->git_summary(&gs);
            u32 dirty = gs.modified + gs.added + gs.untracked + gs.conflict;
            if (dirty > 0) {
                if (gs.modified > 0) sb_fmt(&gb, " \xc2\xb7 %u mod", gs.modified);
                if (gs.added > 0) sb_fmt(&gb, " \xc2\xb7 %u add", gs.added);
                if (gs.untracked > 0) sb_fmt(&gb, " \xc2\xb7 %u new", gs.untracked);
                if (gs.conflict > 0) sb_fmt(&gb, " \xc2\xb7 %u conflict", gs.conflict);
            } else {
                sb_cstr(&gb, " \xc2\xb7 clean");
            }
            UIWidget *git_lbl = ui_label(app, "tm_git_badge", "%s", git_buf);
            git_lbl->width = ui_text_size();
            git_lbl->height = ui_fill();
            git_lbl->padding = 6.0f;
            git_lbl->flags |= UI_ELLIPSIS;
            git_lbl->color = th->text_muted;
            git_lbl->tooltip = "Git working tree status";
        }
    }
    ui_end(app);
}

/* ---- Start screen and main area ---- *//* ---- Start screen and main area ---- */
static void tm_ui_start(App *app, AppState *st, const TreemapServices *svc) {
    const UITheme *th = ui_theme();
    u64 now_ms = tm_now_ms(&app->input);
    UIWidget *col = ui_column(app, "tm_start");
    col->width = ui_fill();
    col->height = ui_fill();
    col->padding = 28.0f;
    col->gap = 10.0f;
    ui_begin(app, col);

    UIWidget *hdr = ui_row(app, "tm_start_hdr");
    hdr->width = ui_fill();
    hdr->height = ui_px(40.0f);
    hdr->padding = 0.0f;
    hdr->gap = 10.0f;
    ui_begin(app, hdr);
    UIWidget *hico = ui_label(app, "tm_start_ico", "%s", "");
    hico->icon = UI_ICON_FOLDER;
    hico->width = ui_px(30.0f);
    hico->height = ui_fill();
    hico->color = th->accent_fill;
    UIWidget *title = ui_label(app, "tm_start_title", "Treemap");
    title->width = ui_fill();
    title->height = ui_fill();
    title->font_px = 26.0f;
    title->flags |= UI_BOLD | UI_ALIGN_LEFT;
    title->color = th->text;
    ui_end(app);

    UIWidget *sub = ui_label(app, "tm_start_sub",
                             "Fast disk treemap with previews, file operations, and agent control.");
    sub->width = ui_fill();
    sub->height = ui_px(22.0f);
    sub->color = th->text_muted;
    sub->flags |= UI_ELLIPSIS;

    UIWidget *prow = ui_row(app, "tm_start_prow");
    prow->width = ui_fill();
    prow->height = ui_px(34.0f);
    prow->padding = 0.0f;
    prow->gap = 8.0f;
    ui_begin(app, prow);
    UIWidget *tb = ui_textbox(app, "tm_start_path", st->root_input, (i32)sizeof(st->root_input));
    tb->width = ui_fill();
    tb->height = ui_px(32.0f);
    tb->flags |= UI_MONO;
    tb->background = th->sunken_bg;
    tb->border = th->border;
    tb->tooltip = "Folder path (absolute, relative, or ~)";
    if (st->modal == TM_MODAL_NONE && !st->palette_open && !st->menu_kind) {
        ui_focus(app, tb);
    }
    UIWidget *openb = ui_button(app, "tm_start_open", "Open");
    ui_apply_role(openb, UI_ROLE_PRIMARY);
    openb->width = ui_px(86.0f);
    openb->height = ui_px(32.0f);
    openb->tooltip = "Open this folder";
    UIWidget *browseb = ui_button(app, "tm_start_browse", "Browse...");
    ui_apply_role(browseb, UI_ROLE_SECONDARY);
    browseb->width = ui_px(96.0f);
    browseb->height = ui_px(32.0f);
    browseb->tooltip = "Pick a folder with the system dialog";
    ui_end(app);
    if (ui_clicked(app, browseb)) tm_ui_open_folder_modal(app, st);
    if (key_went_down(&app->input, KEY_ENTER) && ui_is_focused(app, tb) && st->root_input[0]) {
        if (!tm_open_root(st, svc, st->root_input, now_ms)) {
            tm_toast_tone(st, now_ms, UI_ROLE_DANGER, "Unable to open that folder");
        }
    }
    if (ui_clicked(app, openb)) {
        if (!st->root_input[0]) tm_set_toast(st, now_ms, "Enter a folder path first");
        else if (!tm_open_root(st, svc, st->root_input, now_ms)) {
            tm_toast_tone(st, now_ms, UI_ROLE_DANGER, "Unable to open that folder");
        }
    }

    UIWidget *hint = ui_label(app, "tm_start_hint",
                              "Tip: relative paths resolve from the current folder; ~ opens your home folder.");
    hint->width = ui_fill();
    hint->height = ui_px(20.0f);
    hint->color = th->text_dim;
    hint->flags |= UI_ELLIPSIS;

    UIWidget *lists = ui_row(app, "tm_start_lists");
    lists->width = ui_fill();
    lists->height = ui_fill();
    lists->padding = 0.0f;
    lists->gap = 18.0f;
    ui_begin(app, lists);
    for (i32 which = 0; which < 2; ++which) {
        UIWidget *lc = ui_column(app, which == 0 ? "tm_start_pinned" : "tm_start_recent");
        lc->width = ui_fill();
        lc->height = ui_fill();
        lc->padding = 0.0f;
        lc->gap = 4.0f;
        ui_begin(app, lc);
        UIWidget *lh = ui_label(app, "tm_start_lh", which == 0 ? "Pinned" : "Recent");
        lh->width = ui_fill();
        lh->height = ui_px(24.0f);
        lh->flags |= UI_BOLD | UI_ALIGN_LEFT;
        lh->color = th->text_muted;
        i32 count = which == 0 ? st->fav_count : st->recent_count;
        i32 shown = 0;
        for (i32 i = 0; i < count && shown < 10; ++i) {
            const char *p = which == 0 ? st->favorites[i] : st->recents[i];
            char key[32];
            cstr_fmt(key, sizeof(key), which == 0 ? "tm_fav_%d" : "tm_rec_%d", i);
            UIWidget *b = ui_button(app, key, "%s", p);
            ui_apply_role(b, UI_ROLE_QUIET);
            b->width = ui_fill();
            b->height = ui_px(28.0f);
            b->padding = 6.0f;
            b->icon = UI_ICON_FOLDER;
            b->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            b->tooltip = p;
            if (ui_clicked(app, b)) {
                if (!tm_open_root(st, svc, p, now_ms)) {
                    tm_toast_tone(st, now_ms, UI_ROLE_DANGER, "That folder is unavailable");
                }
            }
            shown++;
        }
        if (shown == 0) {
            UIWidget *empty = ui_label(app, "tm_start_empty",
                                       which == 0 ? "No pinned folders yet." : "No recent folders yet.");
            empty->width = ui_fill();
            empty->height = ui_px(24.0f);
            empty->color = th->text_dim;
            empty->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
        }
        ui_end(app);
    }
    ui_end(app);
    ui_end(app);
}

static void tm_ui_main(App *app, AppState *st, const TreemapServices *svc, i32 blocked) {
    (void)svc;
    UIWidget *main = ui_row(app, "tm_main");
    main->width = ui_fill();
    main->height = ui_fill();
    main->padding = 0.0f;
    main->gap = 0.0f;
    ui_begin(app, main);

    UIWidget *cvcol = ui_column(app, "tm_canvas_col");
    cvcol->width = ui_fill();
    cvcol->height = ui_fill();
    cvcol->padding = 0.0f;
    cvcol->gap = 0.0f;
    ui_begin(app, cvcol);
    UIWidget *canvas = ui_box(app, "tm_canvas", UI_INTERACTIVE);
    canvas->width = ui_fill();
    canvas->height = ui_fill();
    canvas->padding = 0.0f;
    canvas->gap = 0.0f;
    TmUiDrawCtx ctx;
    ctx.st = st;
    ui_custom_draw(app, canvas, tm_canvas_draw, &ctx, sizeof(ctx));
    ui_end(app);

    if (st->preview_enabled) {
        f32 total_w = (f32)Max(320, app->input.screen_w - 12);
        ui_splitter_v(app, "tm_split", &st->split_ratio, 0.22f, 0.72f, total_w, 0.38f,
                      &st->splitter_drag, 1);
        i32 pw = (i32)(total_w * clamp_f32(0.22f, st->split_ratio, 0.72f));
        pw = Clamp(200, pw, Max(220, app->input.screen_w - 260));
        UIWidget *pcol = ui_column(app, "tm_preview_col");
        pcol->width = ui_px((f32)pw);
        pcol->height = ui_fill();
        pcol->padding = 0.0f;
        pcol->gap = 4.0f;
        ui_begin(app, pcol);
        UIWidget *phead = ui_row(app, "tm_preview_head");
        phead->width = ui_fill();
        phead->height = ui_px(28.0f);
        phead->padding = 0.0f;
        phead->gap = 4.0f;
        ui_begin(app, phead);
        const char *pt = st->preview_req_valid && st->preview_req_path[0]
            ? st->preview_req_path : "Preview";
        UIWidget *plabel = ui_label(app, "tm_preview_path", "%s", pt);
        plabel->width = ui_fill();
        plabel->height = ui_fill();
        plabel->flags |= UI_ELLIPSIS | UI_ALIGN_LEFT;
        plabel->color = st->preview_req_valid ? ui_theme()->text : ui_theme()->text_muted;
        plabel->tooltip = pt;
        UIWidget *expand = ui_icon_button(app, "tm_preview_expand", UI_ICON_FLOAT, UI_ROLE_QUIET,
                                          "Open in full viewer");
        expand->width = ui_px(26.0f);
        expand->height = ui_px(26.0f);
        tm_ui_disable(expand, blocked);
        if (tm_ui_clicked(app, st, expand) && st->preview_req_valid && st->preview_req_path[0]) {
            cstr_fmt(st->viewer_path, sizeof(st->viewer_path), "%s", st->preview_req_path);
            st->viewer_open = 1;
            st->viewer_scroll = 0;
            st->viewer_click_ms = 0;
            st->preview_req_valid = 0;
        }
        UIWidget *hide = ui_icon_button(app, "tm_preview_hide", UI_ICON_CLOSE, UI_ROLE_QUIET,
                                        "Hide preview panel (P)");
        hide->width = ui_px(26.0f);
        hide->height = ui_px(26.0f);
        tm_ui_disable(hide, blocked);
        if (tm_ui_clicked(app, st, hide)) {
            st->preview_enabled = 0;
            tm_mark_persist(st);
        }
        ui_end(app);
        UIWidget *pbody = ui_box(app, "tm_preview_body", UI_INTERACTIVE);
        pbody->width = ui_fill();
        pbody->height = ui_fill();
        pbody->padding = 0.0f;
        pbody->gap = 0.0f;
        TmUiDrawCtx pctx;
        pctx.st = st;
        ui_custom_draw(app, pbody, tm_preview_draw, &pctx, sizeof(pctx));
        ui_end(app);
    }
    ui_end(app);
}

static void tm_ui_viewer(App *app, AppState *st, const TreemapServices *svc, i32 blocked) {
    const UITheme *th = ui_theme();
    (void)blocked;
    UIWidget *bar = ui_row(app, "tm_viewer_bar");
    bar->width = ui_fill();
    bar->height = ui_px(34.0f);
    bar->padding = 0.0f;
    bar->gap = 6.0f;
    ui_begin(app, bar);
    UIWidget *back = ui_icon_button(app, "tm_viewer_back", UI_ICON_CHEVRON_LEFT, UI_ROLE_QUIET,
                                    "Back to treemap (Esc / mouse back)");
    back->width = ui_px(32.0f);
    back->height = ui_px(30.0f);
    if (tm_ui_clicked(app, st, back)) {
        st->viewer_open = 0;
        st->viewer_path[0] = '\0';
        st->viewer_scroll = 0;
        st->viewer_click_ms = 0;
        ui_focus(app, NULL);
    }
    UIWidget *path = ui_label(app, "tm_viewer_path", "%s", st->viewer_path);
    path->width = ui_fill();
    path->height = ui_fill();
    path->flags |= UI_ELLIPSIS | UI_ALIGN_LEFT;
    path->color = th->text;
    path->tooltip = st->viewer_path;
    i32 can_run = svc->can_launch && svc->can_launch(st->viewer_path);
    if (can_run) {
        UIWidget *run = ui_button(app, "tm_viewer_run", "Run");
        ui_apply_role(run, UI_ROLE_SECONDARY);
        run->width = ui_px(64.0f);
        run->height = ui_px(28.0f);
        run->tooltip = "Launch executable detached (or double-click the preview)";
        if (tm_ui_clicked(app, st, run)) {
            tm_submit_simple(st, svc, TM_FILEOP_LAUNCH, st->viewer_path, "", tm_now_ms(&app->input));
            st->viewer_click_ms = 0;
        }
    }
    ui_end(app);
    UIWidget *body = ui_box(app, "tm_viewer_body", UI_INTERACTIVE);
    body->width = ui_fill();
    body->height = ui_fill();
    body->padding = 0.0f;
    body->gap = 0.0f;
    TmUiDrawCtx ctx;
    ctx.st = st;
    ui_custom_draw(app, body, tm_viewer_draw, &ctx, sizeof(ctx));
}

/* ---- Modals ---- */
static void tm_ui_text_modal(App *app, AppState *st, const TreemapServices *svc, u64 now_ms,
                             const char *title, const char *key, const char *hint) {
    b32 open = 1;
    if (!ui_modal_begin(app, key, 540.0f, 200.0f, title, &open)) {
        st->modal = TM_MODAL_NONE;
        ui_focus(app, NULL);
        return;
    }
    UIWidget *hlbl = ui_label(app, "tm_modal_hint", "%s", hint ? hint : "");
    hlbl->width = ui_fill();
    hlbl->height = ui_px(24.0f);
    hlbl->color = ui_theme()->text_muted;
    hlbl->flags |= UI_ELLIPSIS | UI_ALIGN_LEFT;
    UIWidget *tb = ui_textbox(app, "tm_modal_input", st->modal_input, (i32)sizeof(st->modal_input));
    tb->width = ui_fill();
    tb->height = ui_px(32.0f);
    tb->flags |= UI_MONO;
    tb->background = ui_theme()->sunken_bg;
    tb->border = ui_theme()->border;
    if (st->modal_focus_req) {
        ui_focus(app, tb);
        st->modal_focus_req = 0;
    }
    UIWidget *sp = ui_column(app, "tm_modal_sp");
    sp->width = ui_fill();
    sp->height = ui_fill();
    UIWidget *row = ui_row(app, "tm_modal_btnrow");
    row->width = ui_fill();
    row->height = ui_px(30.0f);
    row->padding = 0.0f;
    row->gap = 8.0f;
    ui_begin(app, row);
    UIWidget *sp2 = ui_column(app, "tm_modal_sp2");
    sp2->width = ui_fill();
    sp2->height = ui_px(30.0f);
    UIWidget *cancel = ui_button(app, "tm_modal_cancel", "Cancel");
    cancel->width = ui_px(84.0f);
    cancel->height = ui_px(28.0f);
    UIWidget *confirm = ui_button(app, "tm_modal_ok", "OK");
    ui_apply_role(confirm, UI_ROLE_PRIMARY);
    confirm->width = ui_px(88.0f);
    confirm->height = ui_px(28.0f);
    ui_end(app);
    i32 confirm_clicked = ui_clicked(app, confirm);
    i32 cancel_clicked = ui_clicked(app, cancel);
    i32 enter_pressed = key_went_down(&app->input, KEY_ENTER) &&
                        (ui_is_focused(app, tb) || ui_has_text_focus(app));
    if (enter_pressed) confirm_clicked = 1;
    if (confirm_clicked) {
        tm_modal_confirm(st, svc, now_ms);
        if (st->modal == TM_MODAL_NONE) open = 0;
    } else if (cancel_clicked) {
        st->modal = TM_MODAL_NONE;
        open = 0;
    }
    ui_modal_end(app);
    if (!open || st->modal == TM_MODAL_NONE) {
        st->modal = TM_MODAL_NONE;
        ui_focus(app, NULL);
    }
}

static void tm_browse_parent(const char *path, char *out, u32 cap) {
    out[0] = '\0';
    if (!path || !path[0] || cap < 2) return;
    char tmp[TM_APP_PATH_MAX];
    cstr_fmt(tmp, sizeof(tmp), "%s", path);
    usize len = (usize)cstr_len(tmp);
    while (len > 1 && tmp[len - 1] == '/') tmp[--len] = '\0';
    if (cstr_eq(tmp, "/")) return;
    if (len == 3 && tmp[1] == ':' && tmp[2] == '/') return;
    const char *slash = cstr_find_last_char(tmp, '/');
    if (!slash) return;
    if (slash == tmp) {
        cstr_fmt(out, cap, "/");
        return;
    }
    if (slash == tmp + 2 && tmp[1] == ':') {
        if (cap < 4) return;
        out[0] = tmp[0];
        out[1] = ':';
        out[2] = '/';
        out[3] = '\0';
        return;
    }
    usize n = (usize)(slash - tmp);
    if (n >= cap) n = cap - 1;
    MemoryCopy(out, tmp, n);
    out[n] = '\0';
}

static void tm_browse_join(const char *dir, const char *name, char *out, u32 cap) {
    usize n = dir ? (usize)cstr_len(dir) : 0;
    if (n > 0 && dir[n - 1] == '/') cstr_fmt(out, cap, "%s%s", dir, name ? name : "");
    else cstr_fmt(out, cap, "%s/%s", dir ? dir : "", name ? name : "");
}

static void tm_browse_request(AppState *st, const TreemapServices *svc, const char *path) {
    if (!svc || !svc->browse_dir || !path || !path[0]) return;
    cstr_fmt(st->browse_req, sizeof(st->browse_req), "%s", path);
    svc->browse_dir(path);
    st->browse_pending = 1;
}

static void tm_ui_browse_modal(App *app, AppState *st, const TreemapServices *svc, u64 now_ms) {
    const UITheme *th = ui_theme();
    FrameInput *in = &app->input;
    i32 ctrl_h = 28;
    i32 row_h = 24;
    i32 meta_h = 20;
    i32 sw = Max(480, app->input.screen_w);
    i32 sh = Max(360, app->input.screen_h);
    i32 fw = Clamp(360, sw - 40, 620);
    i32 chrome_h = 37 + 24 + ctrl_h + ctrl_h + meta_h + 24;
    i32 max_rows = Clamp(3, (sh - chrome_h - 60) / row_h, 12);
    i32 count = g_browse_have ? (i32)g_browse_view.count : 0;
    i32 vis_rows = Min(max_rows, Max(1, count));
    i32 fh = Clamp(240, chrome_h + vis_rows * row_h, sh - 32);
    b32 alive = 1;
    if (!ui_modal_begin(app, "tm_modal_open", (f32)fw, (f32)fh, "Open folder", &alive)) {
        st->modal = TM_MODAL_NONE;
        st->browse_pending = 0;
        ui_focus(app, NULL);
        return;
    }

    UIWidget *prow = ui_row(app, "tm_brow_pathrow");
    prow->width = ui_fill();
    prow->height = ui_px((f32)(ctrl_h + 2));
    prow->padding = 0.0f;
    prow->gap = 6.0f;
    ui_begin(app, prow);
    UIWidget *up = ui_button(app, "tm_brow_up", "..");
    ui_apply_role(up, UI_ROLE_SECONDARY);
    up->width = ui_px((f32)Max(34, ctrl_h + 8));
    up->height = ui_px((f32)ctrl_h);
    up->tooltip = "Parent folder";
    UIWidget *tb = ui_textbox(app, "tm_modal_input", st->modal_input, (i32)sizeof(st->modal_input));
    tb->width = ui_fill();
    tb->height = ui_px((f32)ctrl_h);
    tb->flags |= UI_MONO;
    tb->background = th->sunken_bg;
    tb->border = th->border;
    tb->tooltip = "Folder path (absolute, relative, or ~)";
    if (st->modal_focus_req) {
        ui_focus(app, tb);
        st->modal_focus_req = 0;
    }
    ui_end(app);
    i32 up_clicked = ui_clicked(app, up);
    i32 tb_focused = ui_is_focused(app, tb);
    i32 ctrl_mod = (in->modifiers & MODIFIER_CTRL) != 0;
    if (ctrl_mod && key_went_down(in, 'u') && (tb_focused || ui_has_text_focus(app))) {
        st->modal_input[0] = '\0';
        st->browse_choice = 0;
        st->browse_scroll = 0;
        const char *base = st->root[0] ? st->root
                            : (svc->default_root ? svc->default_root() : "");
        if (base && base[0]) {
            st->browse_req[0] = '\0';
            tm_browse_request(st, svc, base);
        }
    }

    if (up_clicked) {
        const char *base = st->modal_input[0] ? st->modal_input
                            : (g_browse_have ? g_browse_view.dir : st->root);
        char parent[TM_APP_PATH_MAX];
        tm_browse_parent(base, parent, sizeof(parent));
        if (parent[0]) {
            cstr_fmt(st->modal_input, sizeof(st->modal_input), "%s", parent);
            st->browse_choice = 0;
            st->browse_scroll = 0;
            tm_browse_request(st, svc, parent);
        }
    }
    char expanded[TM_APP_PATH_MAX];
    tm_path_expand(svc, st, st->modal_input, expanded, sizeof(expanded));
    if (expanded[0] && !cstr_eq(expanded, st->browse_req)) {
        st->browse_choice = 0;
        st->browse_scroll = 0;
        tm_browse_request(st, svc, expanded);
    }

    char info[192];
    if (st->browse_pending || !g_browse_have) {
        cstr_fmt(info, sizeof(info), "Loading folders...");
    } else if (g_browse_view.valid) {
        cstr_fmt(info, sizeof(info), "%u folders, %u files", g_browse_view.dir_count,
                 g_browse_view.file_count);
    } else if (g_browse_view.count > 0) {
        cstr_fmt(info, sizeof(info), "%u matching folders", g_browse_view.count);
    } else {
        cstr_fmt(info, sizeof(info), "No matching folders");
    }
    UIWidget *meta = ui_label(app, "tm_brow_meta", "%s", info);
    meta->width = ui_fill();
    meta->height = ui_px((f32)meta_h);
    meta->flags |= UI_ELLIPSIS;
    meta->color = th->text_muted;
    if (g_browse_have) meta->tooltip = g_browse_view.dir;

    if (count > 0) {
        if (key_down_or_repeat(in, KEY_DOWN)) st->browse_choice = (st->browse_choice + 1) % count;
        if (key_down_or_repeat(in, KEY_UP)) st->browse_choice = (st->browse_choice + count - 1) % count;
        if (key_down_or_repeat(in, KEY_PAGEDOWN)) {
            st->browse_choice = Min(count - 1, st->browse_choice + Max(1, max_rows - 1));
        }
        if (key_down_or_repeat(in, KEY_PAGEUP)) {
            st->browse_choice = Max(0, st->browse_choice - Max(1, max_rows - 1));
        }
        if (!tb_focused && key_went_down(in, KEY_HOME)) st->browse_choice = 0;
        if (!tb_focused && key_went_down(in, KEY_END)) st->browse_choice = count - 1;
        st->browse_choice = Clamp(0, st->browse_choice, count - 1);
        if (st->browse_choice < st->browse_scroll) st->browse_scroll = st->browse_choice;
        if (st->browse_choice >= st->browse_scroll + max_rows) {
            st->browse_scroll = st->browse_choice - max_rows + 1;
        }
        st->browse_scroll = Clamp(0, st->browse_scroll, Max(0, count - max_rows));
    } else {
        st->browse_choice = 0;
        st->browse_scroll = 0;
    }
    if (in->wheel_y != 0.0f && count > max_rows) {
        f32 lines = get_scroll_lines(in, max_rows);
        st->browse_scroll = Clamp(0, st->browse_scroll - (i32)(in->wheel_y * lines), count - max_rows);
    }

    i32 chosen = -1;
    UIWidget *list = ui_column(app, "tm_brow_list");
    list->width = ui_fill();
    list->height = ui_fill();
    list->padding = 0.0f;
    list->gap = 0.0f;
    ui_begin(app, list);
    if (count == 0) {
        UIWidget *none = ui_label(app, "tm_brow_none",
                                  st->browse_pending ? "Loading..." : "No subfolders here");
        none->width = ui_fill();
        none->height = ui_px((f32)row_h);
        none->color = th->text_dim;
        none->flags |= UI_ALIGN_LEFT;
        none->pad_x = 6.0f;
    } else {
        i32 end_i = Min(count, st->browse_scroll + max_rows);
        for (i32 i = st->browse_scroll; i < end_i; ++i) {
            char key[32];
            cstr_fmt(key, sizeof(key), "tm_brow_%d", i - st->browse_scroll);
            UIWidget *b = ui_button(app, key, "%s", g_browse_view.entries[i]);
            ui_apply_role(b, UI_ROLE_QUIET);
            b->width = ui_fill();
            b->height = ui_px((f32)row_h);
            b->icon = UI_ICON_FOLDER;
            b->pad_x = 6.0f;
            b->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            if (i == st->browse_choice) b->background = th->row_selected;
            if (ui_clicked(app, b)) chosen = i;
        }
    }
    ui_end(app);

    i32 cancel_w = Max(72, (i32)(ui_measure_text_px(app, FONT_REGULAR, 14.0f, "Cancel", -1) + 22.0f));
    i32 open_w = Max(96, (i32)(ui_measure_text_px(app, FONT_REGULAR, 14.0f, "Open folder", -1) + 22.0f));
    b32 can_open = g_browse_have && g_browse_view.valid && !st->browse_pending;
    UIWidget *acts = ui_row(app, "tm_brow_acts");
    acts->width = ui_fill();
    acts->height = ui_px((f32)ctrl_h);
    acts->padding = 0.0f;
    acts->gap = 6.0f;
    ui_begin(app, acts);
    UIWidget *sp = ui_column(app, "tm_brow_sp");
    sp->width = ui_fill();
    sp->height = ui_px((f32)ctrl_h);
    UIWidget *cancel = ui_button(app, "tm_modal_cancel", "Cancel");
    ui_apply_role(cancel, UI_ROLE_SECONDARY);
    cancel->width = ui_px((f32)cancel_w);
    cancel->height = ui_px((f32)ctrl_h);
    UIWidget *openf = ui_button(app, "tm_modal_ok", "Open folder");
    ui_apply_role(openf, UI_ROLE_PRIMARY);
    openf->width = ui_px((f32)open_w);
    openf->height = ui_px((f32)ctrl_h);
    openf->tooltip = "Open the current folder";
    if (!can_open) openf->flags |= UI_DISABLED;
    ui_end(app);
    i32 cancel_clicked = ui_clicked(app, cancel);
    i32 open_clicked = ui_clicked(app, openf);
    i32 enter = key_went_down(in, KEY_ENTER);
    i32 descend_key = key_went_down(in, KEY_TAB) && count > 0;
    ui_modal_end(app);

    if (!alive || cancel_clicked) {
        st->modal = TM_MODAL_NONE;
        st->browse_pending = 0;
        ui_focus(app, NULL);
        return;
    }
    if (up_clicked) return;
    if (chosen >= 0) {
        descend_key = 1;
        st->browse_choice = chosen;
    }
    if (descend_key && g_browse_have) {
        i32 idx = Clamp(0, st->browse_choice, (i32)g_browse_view.count - 1);
        if (idx >= 0 && idx < (i32)g_browse_view.count) {
            char next[TM_APP_PATH_MAX];
            tm_browse_join(g_browse_view.dir, g_browse_view.entries[idx], next, sizeof(next));
            cstr_fmt(st->modal_input, sizeof(st->modal_input), "%s", next);
            st->browse_choice = 0;
            st->browse_scroll = 0;
            tm_browse_request(st, svc, next);
        }
        return;
    }
    if (open_clicked || enter) {
        if (open_clicked) {
            if (!can_open) return;
            if (!tm_open_root(st, svc, g_browse_view.dir, now_ms)) {
                tm_toast_tone(st, now_ms, UI_ROLE_DANGER, "Unable to open that folder");
            }
        } else {
            if (!st->modal_input[0]) {
                tm_set_toast(st, now_ms, "Enter a folder path");
                return;
            }
            if (!tm_open_root(st, svc, st->modal_input, now_ms)) {
                tm_toast_tone(st, now_ms, UI_ROLE_DANGER, "Unable to open that folder");
            }
        }
        if (st->modal == TM_MODAL_NONE) {
            st->browse_pending = 0;
            ui_focus(app, NULL);
        }
    }
}

static void tm_ui_confirm_modal(App *app, AppState *st, const TreemapServices *svc, u64 now_ms,
                                const char *title, const char *key, const char *warning,
                                const char *detail, const char *confirm_label) {
    b32 open = 1;
    if (!ui_modal_begin(app, key, 520.0f, 200.0f, title, &open)) {
        st->modal = TM_MODAL_NONE;
        ui_focus(app, NULL);
        return;
    }
    UIWidget *w = ui_label(app, "tm_confirm_warn", "%s", warning ? warning : "");
    w->width = ui_fill();
    w->height = ui_px(50.0f);
    w->color = ui_theme()->text_muted;
    w->flags |= UI_ALIGN_LEFT;
    if (detail && detail[0]) {
        UIWidget *d = ui_label(app, "tm_confirm_detail", "%s", detail);
        d->width = ui_fill();
        d->height = ui_px(40.0f);
        d->color = ui_theme()->text_dim;
        d->flags |= UI_ELLIPSIS | UI_ALIGN_LEFT;
        d->tooltip = detail;
    }
    UIWidget *sp = ui_column(app, "tm_confirm_sp");
    sp->width = ui_fill();
    sp->height = ui_fill();
    UIWidget *row = ui_row(app, "tm_confirm_btnrow");
    row->width = ui_fill();
    row->height = ui_px(30.0f);
    row->padding = 0.0f;
    row->gap = 8.0f;
    ui_begin(app, row);
    UIWidget *sp2 = ui_column(app, "tm_confirm_sp2");
    sp2->width = ui_fill();
    sp2->height = ui_px(30.0f);
    UIWidget *cancel = ui_button(app, "tm_confirm_cancel", "Cancel");
    cancel->width = ui_px(84.0f);
    cancel->height = ui_px(28.0f);
    UIWidget *confirm = ui_button(app, "tm_confirm_ok", "%s", confirm_label ? confirm_label : "Delete");
    ui_apply_role(confirm, UI_ROLE_DANGER);
    confirm->width = ui_px(96.0f);
    confirm->height = ui_px(28.0f);
    ui_end(app);
    if (ui_clicked(app, confirm)) {
        tm_modal_confirm(st, svc, now_ms);
        open = 0;
    } else if (ui_clicked(app, cancel)) {
        st->modal = TM_MODAL_NONE;
        open = 0;
    }
    ui_modal_end(app);
    if (!open || st->modal == TM_MODAL_NONE) {
        st->modal = TM_MODAL_NONE;
        ui_focus(app, NULL);
    }
}

static void tm_ui_options_modal(App *app, AppState *st, u64 now_ms) {
    const UITheme *th = ui_theme();
    b32 open = 1;
    if (!ui_modal_begin(app, "tm_options_modal", 470.0f, 640.0f, "Options", &open)) {
        st->modal = TM_MODAL_NONE;
        ui_focus(app, NULL);
        return;
    }
    const char *theme_labels[UI_THEME_COUNT];
    for (i32 i = 0; i < UI_THEME_COUNT; ++i) theme_labels[i] = ui_theme_preset_name((UIThemeId)i);
    i32 changed = 0;
    const f32 row_h = 30.0f;
    const f32 lbl_w = 130.0f;

    UIWidget *r1 = ui_row(app, "tm_opt_r_theme");
    r1->width = ui_fill();
    r1->height = ui_px(row_h);
    r1->padding = 0.0f;
    r1->gap = 8.0f;
    ui_begin(app, r1);
    UIWidget *l1 = ui_label(app, "tm_opt_l_theme", "Theme");
    l1->width = ui_px(lbl_w);
    l1->height = ui_fill();
    l1->color = th->text_muted;
    b32 th_changed = 0;
    UIWidget *tdd = ui_theme_dropdown_ex(app, "tm_opt_theme", &st->theme_idx, &st->theme_preview,
                                         theme_labels, "UI theme (live preview)", &th_changed);
    tdd->width = ui_fill();
    tdd->height = ui_px(row_h);
    if (th_changed) {
        st->theme_last = st->theme_idx;
        st->theme_preview = st->theme_idx;
        changed = 1;
    }
    ui_end(app);

    UIWidget *r2 = ui_row(app, "tm_opt_r_lens");
    r2->width = ui_fill();
    r2->height = ui_px(row_h);
    r2->padding = 0.0f;
    r2->gap = 8.0f;
    ui_begin(app, r2);
    UIWidget *l2 = ui_label(app, "tm_opt_l_lens", "Lens");
    l2->width = ui_px(lbl_w);
    l2->height = ui_fill();
    l2->color = th->text_muted;
    i32 old_lens = st->lens;
    UIWidget *ldd = ui_dropdown(app, "tm_opt_lens", &st->lens, &st->lens_preview,
                                TREEMAP_LENS_LABELS, TREEMAP_LENS_COUNT);
    ldd->width = ui_fill();
    ldd->height = ui_px(row_h);
    ldd->tooltip = "Treemap color lens (live preview)";
    if (st->lens != old_lens) {
        st->lens_preview = st->lens;
        st->preview_req_valid = 0;
        changed = 1;
    }
    ui_end(app);

    UIWidget *r3 = ui_row(app, "tm_opt_r_metric");
    r3->width = ui_fill();
    r3->height = ui_px(row_h);
    r3->padding = 0.0f;
    r3->gap = 8.0f;
    ui_begin(app, r3);
    UIWidget *l3 = ui_label(app, "tm_opt_l_metric", "Tile area");
    l3->width = ui_px(lbl_w);
    l3->height = ui_fill();
    l3->color = th->text_muted;
    i32 old_metric = st->metric;
    UIWidget *mdd = ui_dropdown(app, "tm_opt_metric", &st->metric, &st->metric_preview,
                                TM_METRIC_LABELS, TM_METRIC_COUNT);
    mdd->width = ui_fill();
    mdd->height = ui_px(row_h);
    mdd->tooltip = "Code lines sizes by bytes when binaries or executables are visible";
    if (st->metric != old_metric) {
        st->metric_preview = st->metric;
        changed = 1;
    }
    ui_end(app);

    UIWidget *rcol = ui_row(app, "tm_opt_r_dircolors");
    rcol->width = ui_fill();
    rcol->height = ui_px(row_h);
    rcol->padding = 0.0f;
    rcol->gap = 8.0f;
    ui_begin(app, rcol);
    UIWidget *lcol = ui_label(app, "tm_opt_l_dircolors", "Folder colors");
    lcol->width = ui_px(lbl_w);
    lcol->height = ui_fill();
    lcol->color = th->text_muted;
    UIWidget *randb = ui_button(app, "tm_opt_dirrand", "Randomize");
    ui_apply_role(randb, UI_ROLE_SECONDARY);
    randb->width = ui_px(120.0f);
    randb->height = ui_px(26.0f);
    randb->tooltip = "Assign new stable random hues to folders in the Directory lens";
    if (ui_clicked(app, randb)) {
        undo_push(app, &st->dir_color_seed, sizeof(st->dir_color_seed));
        st->dir_color_seed = tm_next_dir_color_seed(st->dir_color_seed, now_ms);
        undo_commit(app);
        changed = 1;
    }
    ui_end(app);

    b32 pv_val = st->preview_enabled ? 1 : 0;
    UIWidget *cb = ui_checkbox(app, "tm_opt_preview", &pv_val, "Show preview side panel");
    cb->width = ui_fill();
    cb->height = ui_px(26.0f);
    if (pv_val != (st->preview_enabled ? 1 : 0)) {
        undo_push(app, &st->preview_enabled, sizeof(st->preview_enabled));
        st->preview_enabled = pv_val ? 1 : 0;
        undo_commit(app);
        changed = 1;
    }

    b32 fw_val = st->hide_wrappers ? 1 : 0;
    UIWidget *cb_fw = ui_checkbox(app, "tm_opt_hide_wrappers", &fw_val,
                                  "Hide folder wrappers (flat file tiles)");
    cb_fw->width = ui_fill();
    cb_fw->height = ui_px(26.0f);
    if (fw_val != (st->hide_wrappers ? 1 : 0)) {
        undo_push(app, &st->hide_wrappers, sizeof(st->hide_wrappers));
        st->hide_wrappers = fw_val ? 1 : 0;
        undo_commit(app);
        g_layout_valid = 0;
        changed = 1;
    }
    b32 fb_val = st->hide_binaries ? 1 : 0;
    UIWidget *cb_fb = ui_checkbox(app, "tm_opt_hide_binaries", &fb_val,
                                  "Hide binary files and executables in every metric");
    cb_fb->width = ui_fill();
    cb_fb->height = ui_px(26.0f);
    if (fb_val != (st->hide_binaries ? 1 : 0)) {
        undo_push(app, &st->hide_binaries, sizeof(st->hide_binaries));
        st->hide_binaries = fb_val ? 1 : 0;
        undo_commit(app);
        g_layout_valid = 0;
        changed = 1;
    }

    static const char *const diff_styles[TM_DIFF_STYLE_COUNT] = { "Intensity", "Magnitude", "Diverging" };
    UIWidget *rg = ui_row(app, "tm_opt_r_gitstyle");
    rg->width = ui_fill();
    rg->height = ui_px(row_h);
    rg->padding = 0.0f;
    rg->gap = 8.0f;
    ui_begin(app, rg);
    UIWidget *lg = ui_label(app, "tm_opt_l_gitstyle", "Git diff style");
    lg->width = ui_px(lbl_w);
    lg->height = ui_fill();
    lg->color = th->text_muted;
    i32 old_style = st->git_diff_style;
    UIWidget *gdd = ui_dropdown(app, "tm_opt_gitstyle", &st->git_diff_style, &st->git_diff_style_preview,
                                diff_styles, TM_DIFF_STYLE_COUNT);
    gdd->width = ui_fill();
    gdd->height = ui_px(row_h);
    gdd->tooltip = "Modified files: intensity ramp, magnitude ramp, or add/delete diverging";
    if (st->git_diff_style != old_style) changed = 1;
    ui_end(app);

    b32 log_val = st->git_diff_log_scale ? 1 : 0;
    UIWidget *cb_log = ui_checkbox(app, "tm_opt_gitlog", &log_val, "Log-scale diff magnitude");
    cb_log->width = ui_fill();
    cb_log->height = ui_px(26.0f);
    if (log_val != (st->git_diff_log_scale ? 1 : 0)) {
        st->git_diff_log_scale = log_val ? 1 : 0;
        changed = 1;
    }

    UIWidget *ri = ui_row(app, "tm_opt_r_gitint");
    ri->width = ui_fill();
    ri->height = ui_px(row_h);
    ri->padding = 0.0f;
    ri->gap = 8.0f;
    ui_begin(app, ri);
    UIWidget *li = ui_label(app, "tm_opt_l_gitint", "Diff intensity");
    li->width = ui_px(lbl_w);
    li->height = ui_fill();
    li->color = th->text_muted;
    f32 old_int = st->git_diff_intensity;
    UIWidget *sli = ui_slider(app, "tm_opt_gitint", &st->git_diff_intensity, 0.50f, 1.50f);
    sli->width = ui_fill();
    sli->height = ui_px(row_h);
    if (f32_abs(st->git_diff_intensity - old_int) > 0.0005f) changed = 1;
    char ibuf[24];
    cstr_fmt(ibuf, sizeof(ibuf), "%.2f", st->git_diff_intensity);
    UIWidget *il = ui_label(app, "tm_opt_gitint_val", "%s", ibuf);
    il->width = ui_px(48.0f);
    il->height = ui_fill();
    il->color = th->text_muted;
    ui_end(app);

    UIWidget *rh = ui_row(app, "tm_opt_r_githue");
    rh->width = ui_fill();
    rh->height = ui_px(row_h);
    rh->padding = 0.0f;
    rh->gap = 8.0f;
    ui_begin(app, rh);
    UIWidget *lh = ui_label(app, "tm_opt_l_githue", "Diff mid hue");
    lh->width = ui_px(lbl_w);
    lh->height = ui_fill();
    lh->color = th->text_muted;
    f32 old_hue = st->git_diff_center_hue;
    UIWidget *slh = ui_slider(app, "tm_opt_githue", &st->git_diff_center_hue, 0.0f, 360.0f);
    slh->width = ui_fill();
    slh->height = ui_px(row_h);
    if (f32_abs(st->git_diff_center_hue - old_hue) > 0.05f) changed = 1;
    char hbuf[24];
    cstr_fmt(hbuf, sizeof(hbuf), "%.0f", st->git_diff_center_hue);
    UIWidget *hl = ui_label(app, "tm_opt_githue_val", "%s", hbuf);
    hl->width = ui_px(48.0f);
    hl->height = ui_fill();
    hl->color = th->text_muted;
    ui_end(app);

    UIWidget *rc = ui_row(app, "tm_opt_r_gitchroma");
    rc->width = ui_fill();
    rc->height = ui_px(row_h);
    rc->padding = 0.0f;
    rc->gap = 8.0f;
    ui_begin(app, rc);
    UIWidget *lc = ui_label(app, "tm_opt_l_gitchroma", "Diff mid chroma");
    lc->width = ui_px(lbl_w);
    lc->height = ui_fill();
    lc->color = th->text_muted;
    f32 old_chr = st->git_diff_center_chroma;
    UIWidget *slc = ui_slider(app, "tm_opt_gitchroma", &st->git_diff_center_chroma, 0.05f, 0.18f);
    slc->width = ui_fill();
    slc->height = ui_px(row_h);
    if (f32_abs(st->git_diff_center_chroma - old_chr) > 0.0005f) changed = 1;
    char cbuf[24];
    cstr_fmt(cbuf, sizeof(cbuf), "%.3f", st->git_diff_center_chroma);
    UIWidget *cl = ui_label(app, "tm_opt_gitchroma_val", "%s", cbuf);
    cl->width = ui_px(48.0f);
    cl->height = ui_fill();
    cl->color = th->text_muted;
    ui_end(app);

    UIWidget *rb = ui_row(app, "tm_opt_r_chroma");
    rb->width = ui_fill();
    rb->height = ui_px(row_h);
    rb->padding = 0.0f;
    rb->gap = 8.0f;
    ui_begin(app, rb);
    UIWidget *lb = ui_label(app, "tm_opt_l_chroma", "Chroma boost");
    lb->width = ui_px(lbl_w);
    lb->height = ui_fill();
    lb->color = th->text_muted;
    f32 old_boost = st->chroma_boost;
    UIWidget *slb = ui_slider(app, "tm_opt_chroma", &st->chroma_boost, 0.60f, 1.50f);
    slb->width = ui_fill();
    slb->height = ui_px(row_h);
    if (f32_abs(st->chroma_boost - old_boost) > 0.0005f) changed = 1;
    char bbuf[24];
    cstr_fmt(bbuf, sizeof(bbuf), "%.2f", st->chroma_boost);
    UIWidget *bl = ui_label(app, "tm_opt_chroma_val", "%s", bbuf);
    bl->width = ui_px(48.0f);
    bl->height = ui_fill();
    bl->color = th->text_muted;
    ui_end(app);

    UIWidget *r4 = ui_row(app, "tm_opt_r_anim");
    r4->width = ui_fill();
    r4->height = ui_px(row_h);
    r4->padding = 0.0f;
    r4->gap = 8.0f;
    ui_begin(app, r4);
    UIWidget *l4 = ui_label(app, "tm_opt_l_anim", "Animation speed");
    l4->width = ui_px(lbl_w);
    l4->height = ui_fill();
    l4->color = th->text_muted;
    UIWidget *sl = ui_slider(app, "tm_opt_anim", &st->anim_speed, 0.0f, 3.0f);
    sl->width = ui_fill();
    sl->height = ui_px(row_h);
    char abuf[32];
    cstr_fmt(abuf, sizeof(abuf), "%.2fx", st->anim_speed);
    UIWidget *aval = ui_label(app, "tm_opt_anim_val", "%s", abuf);
    aval->width = ui_px(46.0f);
    aval->height = ui_fill();
    aval->color = th->text_muted;
    ui_end(app);
    if (ui_signal(app, sl).changed) changed = 1;

    UIWidget *sp = ui_column(app, "tm_opt_sp");
    sp->width = ui_fill();
    sp->height = ui_fill();

    UIWidget *row = ui_row(app, "tm_opt_foot");
    row->width = ui_fill();
    row->height = ui_px(30.0f);
    row->padding = 0.0f;
    row->gap = 8.0f;
    ui_begin(app, row);
    UIWidget *trash = ui_button(app, "tm_opt_trash", "Empty Trash...");
    ui_apply_role(trash, UI_ROLE_SECONDARY);
    trash->width = ui_px(124.0f);
    trash->height = ui_px(28.0f);
    trash->tooltip = "Permanently delete everything in the app trash";
    UIWidget *sp2 = ui_column(app, "tm_opt_sp2");
    sp2->width = ui_fill();
    sp2->height = ui_px(28.0f);
    UIWidget *done = ui_button(app, "tm_opt_done", "Done");
    ui_apply_role(done, UI_ROLE_PRIMARY);
    done->width = ui_px(84.0f);
    done->height = ui_px(28.0f);
    ui_end(app);
    if (ui_clicked(app, trash)) {
        st->modal = TM_MODAL_EMPTY_TRASH;
        open = 0;
    } else if (ui_clicked(app, done)) {
        open = 0;
    }
    ui_modal_end(app);
    if (changed) {
        tm_mark_persist(st);
        g_color_serial++;
        if (g_color_serial == 0) g_color_serial = 1;
    }
    if (st->git_diff_style_preview != st->git_diff_style && !open) {
        st->git_diff_style_preview = st->git_diff_style;
    }
    if (!open) {
        if (st->modal == TM_MODAL_OPTIONS) st->modal = TM_MODAL_NONE;
        st->lens_preview = st->lens;
        st->metric_preview = st->metric;
        st->theme_preview = st->theme_idx;
        st->git_diff_style_preview = st->git_diff_style;
        tm_ui_apply_theme(st);
        ui_focus(app, NULL);
    }
    (void)now_ms;
}

static void tm_ui_modal(App *app, AppState *st, const TreemapServices *svc, u64 now_ms) {
    if (st->modal == TM_MODAL_NONE) return;
    if (st->modal == TM_MODAL_ROOT) {
        tm_ui_browse_modal(app, st, svc, now_ms);
    } else if (st->modal == TM_MODAL_RENAME) {
        tm_ui_text_modal(app, st, svc, now_ms, "Rename", "tm_modal_rename",
                         "New name (no slashes; existing names are never overwritten).");
    } else if (st->modal == TM_MODAL_MOVE) {
        tm_ui_text_modal(app, st, svc, now_ms, "Move to folder", "tm_modal_move",
                         "Destination folder relative to root; . means root.");
    } else if (st->modal == TM_MODAL_PERM_DELETE) {
        tm_ui_confirm_modal(app, st, svc, now_ms, "Delete permanently", "tm_modal_perm",
                            "This cannot be undone. Delete this item permanently?",
                            st->modal_path, "Delete");
    } else if (st->modal == TM_MODAL_EMPTY_TRASH) {
        tm_ui_confirm_modal(app, st, svc, now_ms, "Empty trash", "tm_modal_trash",
                            "This permanently deletes everything in the app trash.", NULL, "Empty Trash");
    } else if (st->modal == TM_MODAL_OPTIONS) {
        tm_ui_options_modal(app, st, now_ms);
    } else if (st->modal == TM_MODAL_HELP) {
        static const UIKeybindEntry entries[] = {
            { "Click", "Open file; zoom compact folder or folder header; mouse Back returns" },
            { "Alt+Up / Up button", "Go up one folder level (leaves zoom, or opens the parent of the root)" },
            { "Double-click", "Run executable in viewer" },
            { "Ctrl+F / /", "Find files and tiles" },
            { "Ctrl+P / Ctrl+K", "Command palette and quick open" },
            { "P", "Toggle preview side panel" },
            { "G", "Toggle Git diff lens" },
            { "R", "Rescan current folder" },
            { "Ctrl+O", "Open folder (native dialog, or built-in browser)" },
            { "Ctrl+,", "Options" },
            { "F1 / ?", "Keyboard shortcuts" },
            { "Delete", "Move selected item to Trash" },
            { "H / Shift+H", "Hide hovered or selected tile / parent folder" },
            { "Folders / Bins", "Toolbar toggles for folder wrappers and binary files" },
            { "Ctrl+Z / Ctrl+Y", "Undo / redo last settings edit or file operation" },
            { "Arrows", "Move selection between tiles" },
            { "Esc", "Back / close overlay" },
        };
        b32 open = 1;
        ui_keybind_sheet(app, "tm_help", &open, "Keyboard shortcuts", entries,
                         (i32)ArrayCount(entries));
        if (!open) {
            st->modal = TM_MODAL_NONE;
            ui_focus(app, NULL);
        }
    }
}

/* ---- Command palette ---- */
static void tm_ui_palette(App *app, AppState *st, const TreemapServices *svc, u64 now_ms,
                          const FileIndexSnapshot *snap) {
    if (!st->palette_open) return;
    tm_ui_palette_files(st, svc, snap);
    const UITheme *th = ui_theme();
    const char *theme_labels[UI_THEME_COUNT];
    for (i32 i = 0; i < UI_THEME_COUNT; ++i) theme_labels[i] = ui_theme_preset_name((UIThemeId)i);
    UIPaletteItem items[128];
    i32 n = 0;
    for (usize i = 0; i < ArrayCount(g_cmd_defs) && n < 110; ++i) {
        i32 cid = g_cmd_defs[i].id;
        if (cid == TM_CFG_UNHIDE_ALL && st->hidden_count <= 0) continue;
        if (cid == TM_CFG_HIDE_FOLDER && !st->zoom_path[0]) continue;
        if (cid == TM_CFG_HIDE_SELECTED && (!st->selected_valid || !st->selected_path[0])) continue;
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = g_cmd_defs[i].label;
        items[n].hint = tm_ui_cmd_hint(cid);
        items[n].category = "Commands";
        items[n].id = cid;
        items[n].kind = UI_PAL_ACTION;
        n++;
    }
    static char g_pal_unhide_labels[TM_HIDDEN_MAX][TM_HIDDEN_PATH_MAX + 32];
    i32 hidden_n = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    for (i32 hi = 0; hi < hidden_n && n < 127; ++hi) {
        const char *hpath = st->hidden_paths[hi];
        if (!hpath[0]) continue;
        cstr_fmt(g_pal_unhide_labels[hi], sizeof(g_pal_unhide_labels[hi]),
                 "Filter: Unhide %s", tm_basename(hpath));
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = g_pal_unhide_labels[hi];
        items[n].hint = hpath;
        items[n].category = "Hidden";
        items[n].id = TM_PAL_ID_UNHIDE_BASE + hi;
        items[n].kind = UI_PAL_ACTION;
        u32 hnode = 0;
        if (snap && svc->files->lookup && svc->files->lookup(snap, hpath, &hnode)) {
            items[n].is_dir = (snap->nodes[hnode].flags & TM_NODE_DIR) ? 1 : 0;
        }
        n++;
    }
    MemoryZero(&items[n], sizeof(items[n]));
    items[n].label = "Lens";
    items[n].category = "View";
    items[n].id = TM_PAL_SET_LENS;
    items[n].kind = UI_PAL_DROPDOWN;
    items[n].enum_val = &st->lens;
    items[n].enum_preview = &st->lens_preview;
    items[n].enum_options = TREEMAP_LENS_LABELS;
    items[n].enum_count = TREEMAP_LENS_COUNT;
    n++;
    MemoryZero(&items[n], sizeof(items[n]));
    items[n].label = "Tile area metric";
    items[n].category = "View";
    items[n].id = TM_PAL_SET_METRIC;
    items[n].kind = UI_PAL_DROPDOWN;
    items[n].enum_val = &st->metric;
    items[n].enum_preview = &st->metric_preview;
    items[n].enum_options = TM_METRIC_LABELS;
    items[n].enum_count = TM_METRIC_COUNT;
    n++;
    MemoryZero(&items[n], sizeof(items[n]));
    items[n].label = "Theme";
    items[n].category = "View";
    items[n].id = TM_PAL_SET_THEME;
    items[n].kind = UI_PAL_DROPDOWN;
    items[n].enum_val = &st->theme_idx;
    items[n].enum_preview = &st->theme_preview;
    items[n].enum_options = theme_labels;
    items[n].enum_count = UI_THEME_COUNT;
    n++;
    MemoryZero(&items[n], sizeof(items[n]));
    items[n].label = "Preview side panel";
    items[n].category = "View";
    items[n].id = TM_PAL_SET_PREVIEW;
    items[n].kind = UI_PAL_TOGGLE;
    items[n].bool_val = &st->preview_enabled;
    n++;
    MemoryZero(&items[n], sizeof(items[n]));
    items[n].label = "Hide folder wrappers";
    items[n].category = "View";
    items[n].id = TM_PAL_SET_HIDE_WRAPPERS;
    items[n].kind = UI_PAL_TOGGLE;
    items[n].bool_val = &st->hide_wrappers;
    n++;
    MemoryZero(&items[n], sizeof(items[n]));
    items[n].label = "Hide binary files and executables";
    items[n].category = "View";
    items[n].id = TM_PAL_SET_HIDE_BINARIES;
    items[n].kind = UI_PAL_TOGGLE;
    items[n].bool_val = &st->hide_binaries;
    n++;
    MemoryZero(&items[n], sizeof(items[n]));
    items[n].label = "Git diff style";
    items[n].category = "View";
    items[n].id = TM_PAL_SET_GIT_STYLE;
    items[n].kind = UI_PAL_DROPDOWN;
    items[n].enum_val = &st->git_diff_style;
    items[n].enum_preview = &st->git_diff_style_preview;
    items[n].enum_options = g_tm_diff_style_labels;
    items[n].enum_count = TM_DIFF_STYLE_COUNT;
    n++;
    MemoryZero(&items[n], sizeof(items[n]));
    items[n].label = "Log-scale diff magnitude";
    items[n].category = "View";
    items[n].id = TM_PAL_SET_GIT_LOG;
    items[n].kind = UI_PAL_TOGGLE;
    items[n].bool_val = &st->git_diff_log_scale;
    n++;
    MemoryZero(&items[n], sizeof(items[n]));
    items[n].label = "Diff intensity";
    items[n].category = "View";
    items[n].id = TM_PAL_SET_GIT_INTENSITY;
    items[n].kind = UI_PAL_SLIDER;
    items[n].float_val = &st->git_diff_intensity;
    items[n].float_min = 0.50f;
    items[n].float_max = 1.50f;
    items[n].float_step = 0.05f;
    items[n].float_fmt = "%.2f";
    n++;
    MemoryZero(&items[n], sizeof(items[n]));
    items[n].label = "Diff mid hue";
    items[n].category = "View";
    items[n].id = TM_PAL_SET_GIT_HUE;
    items[n].kind = UI_PAL_SLIDER;
    items[n].float_val = &st->git_diff_center_hue;
    items[n].float_min = 0.0f;
    items[n].float_max = 360.0f;
    items[n].float_step = 5.0f;
    items[n].float_fmt = "%.0f deg";
    n++;
    MemoryZero(&items[n], sizeof(items[n]));
    items[n].label = "Diff mid chroma";
    items[n].category = "View";
    items[n].id = TM_PAL_SET_GIT_CHROMA;
    items[n].kind = UI_PAL_SLIDER;
    items[n].float_val = &st->git_diff_center_chroma;
    items[n].float_min = 0.05f;
    items[n].float_max = 0.18f;
    items[n].float_step = 0.005f;
    items[n].float_fmt = "%.3f";
    n++;
    MemoryZero(&items[n], sizeof(items[n]));
    items[n].label = "Chroma boost";
    items[n].category = "View";
    items[n].id = TM_PAL_SET_CHROMA_BOOST;
    items[n].kind = UI_PAL_SLIDER;
    items[n].float_val = &st->chroma_boost;
    items[n].float_min = 0.60f;
    items[n].float_max = 1.50f;
    items[n].float_step = 0.05f;
    items[n].float_fmt = "%.2f";
    n++;
    MemoryZero(&items[n], sizeof(items[n]));
    items[n].label = "Animation speed";
    items[n].category = "View";
    items[n].id = TM_PAL_SET_ANIM;
    items[n].kind = UI_PAL_SLIDER;
    items[n].float_val = &st->anim_speed;
    items[n].float_min = 0.0f;
    items[n].float_max = 3.0f;
    items[n].float_step = 0.05f;
    items[n].float_fmt = "%.2fx";
    n++;
    static char g_pal_fav_labels[TM_APP_FAV_MAX][TM_APP_PATH_MAX + 32];
    i32 fav_n = Clamp(0, st->fav_count, TM_APP_FAV_MAX);
    for (i32 fi = 0; fi < fav_n && n < 127; ++fi) {
        if (!st->favorites[fi][0]) continue;
        cstr_fmt(g_pal_fav_labels[fi], sizeof(g_pal_fav_labels[fi]),
                 "Pinned folder: %s", st->favorites[fi]);
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = g_pal_fav_labels[fi];
        items[n].hint = "Open pinned folder";
        items[n].category = "Pinned";
        items[n].id = TM_PAL_ID_FAV_BASE + fi;
        items[n].kind = UI_PAL_ACTION;
        items[n].is_dir = 1;
        n++;
    }
    static char g_pal_recent_labels[TM_APP_RECENT_MAX][TM_APP_PATH_MAX + 32];
    i32 recent_n = Clamp(0, st->recent_count, TM_APP_RECENT_MAX);
    for (i32 ri = 0; ri < recent_n && n < 127; ++ri) {
        if (!st->recents[ri][0]) continue;
        cstr_fmt(g_pal_recent_labels[ri], sizeof(g_pal_recent_labels[ri]),
                 "Recent folder: %s", st->recents[ri]);
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = g_pal_recent_labels[ri];
        items[n].hint = "Open recent folder";
        items[n].category = "Recent";
        items[n].id = TM_PAL_ID_RECENT_BASE + ri;
        items[n].kind = UI_PAL_ACTION;
        items[n].is_dir = 1;
        n++;
    }
    for (i32 i = 0; i < g_pal_count && n < 127; ++i) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = g_pal_items[i].path;
        items[n].hint = g_tm_pal_size_hints[i];
        items[n].category = g_pal_items[i].is_dir ? "Folders" : "Files";
        items[n].id = TM_PAL_ID_FILE_BASE + i;
        items[n].kind = UI_PAL_ACTION;
        items[n].is_dir = g_pal_items[i].is_dir ? 1 : 0;
        n++;
    }
    char subtitle[256];
    tm_ui_status_buf(st, snap, subtitle, sizeof(subtitle));
    UIPaletteConfig cfg;
    MemoryZero(&cfg, sizeof(cfg));
    cfg.title = "Treemap";
    cfg.subtitle = subtitle;
    cfg.width_px = 640.0f;
    cfg.max_height_px = 460.0f;
    cfg.light_scrim = 1;
    cfg.empty_label = "Type to search files or commands";
    cfg.no_match_label = "No matching files or commands";
    b32 pal_open = 1;
    UIPaletteResult pres = ui_command_palette_ex(app, "tm_palette", &pal_open,
                                                 st->palette_query, (i32)sizeof(st->palette_query),
                                                 &st->palette_sel, items, n, &cfg);
    if (pres.changed_id >= 0) {
        tm_mark_persist(st);
        if (pres.changed_id == TM_PAL_SET_THEME) {
            st->theme_last = st->theme_idx;
            st->theme_preview = st->theme_idx;
            tm_ui_apply_theme(st);
        } else if (pres.changed_id == TM_PAL_SET_LENS) {
            st->preview_req_valid = 0;
        } else if (pres.changed_id == TM_PAL_SET_HIDE_WRAPPERS ||
                   pres.changed_id == TM_PAL_SET_HIDE_BINARIES) {
            g_layout_valid = 0;
        } else if (pres.changed_id >= TM_PAL_SET_GIT_STYLE) {
            g_color_serial++;
            if (g_color_serial == 0) g_color_serial = 1;
        }
    }
    if (pres.triggered_id >= 0) {
        i32 id = pres.triggered_id;
        st->palette_open = 0;
        tm_ui_reset_previews(st);
        tm_ui_apply_theme(st);
        ui_focus(app, NULL);
        if (id >= TM_PAL_ID_UNHIDE_BASE && id < TM_PAL_ID_UNHIDE_BASE + TM_HIDDEN_MAX) {
            tm_hidden_remove_at(app, st, id - TM_PAL_ID_UNHIDE_BASE);
        } else if (id >= TM_PAL_ID_FAV_BASE && id < TM_PAL_ID_FAV_BASE + TM_APP_FAV_MAX) {
            i32 idx = id - TM_PAL_ID_FAV_BASE;
            if (idx >= 0 && idx < Clamp(0, st->fav_count, TM_APP_FAV_MAX) && st->favorites[idx][0]) {
                if (!tm_open_root(st, svc, st->favorites[idx], now_ms)) {
                    tm_toast_tone(st, now_ms, UI_ROLE_DANGER, "That pinned folder is unavailable");
                }
            }
        } else if (id >= TM_PAL_ID_RECENT_BASE && id < TM_PAL_ID_RECENT_BASE + TM_APP_RECENT_MAX) {
            i32 idx = id - TM_PAL_ID_RECENT_BASE;
            if (idx >= 0 && idx < Clamp(0, st->recent_count, TM_APP_RECENT_MAX) && st->recents[idx][0]) {
                if (!tm_open_root(st, svc, st->recents[idx], now_ms)) {
                    tm_toast_tone(st, now_ms, UI_ROLE_DANGER, "That recent folder is unavailable");
                }
            }
        } else if (id >= TM_PAL_ID_FILE_BASE && id < TM_PAL_ID_FILE_BASE + TM_PAL_MAX) {
            i32 idx = id - TM_PAL_ID_FILE_BASE;
            if (idx >= 0 && idx < g_pal_count) {
                char path[TM_APP_PATH_MAX];
                cstr_fmt(path, sizeof(path), "%s", g_pal_items[idx].path);
                tm_text_click_open(st, svc, path);
            }
        } else {
            tm_execute_cmd(app, st, svc, id, now_ms);
        }
    } else if (!pal_open) {
        st->palette_open = 0;
        tm_ui_reset_previews(st);
        tm_ui_apply_theme(st);
        ui_focus(app, NULL);
    }
    if (pres.animating) app->window.event_driven = 0;
    (void)th;
}

/* ---- Context menu, toast ---- */
static void tm_ui_hidden_popover(App *app, AppState *st, const TreemapServices *svc, u64 now_ms) {
    FrameInput *in = &app->input;
    const UITheme *th = ui_theme();
    i32 cnt = Clamp(0, st->hidden_count, TM_HIDDEN_MAX);
    if (cnt <= 0) {
        st->menu_kind = TM_MENU_NONE;
        return;
    }
    i32 row_h = 24;
    i32 max_rows = 10;
    i32 shown = Min(cnt, max_rows);
    i32 pad = 8;
    i32 mw = 320;
    i32 mh = pad * 2 + 24 + 4 + shown * (row_h + 2) - 2;
    i32 mx = Clamp(4, st->menu_x, Max(4, app->input.screen_w - mw - 4));
    i32 my = Clamp(4, st->menu_y, Max(4, app->input.screen_h - mh - 4));
    DrawRect mr = draw_rect(mx, my, mw, mh);
    st->hidden_scroll = Clamp(0, st->hidden_scroll, Max(0, cnt - max_rows));
    if (cnt > max_rows && in->wheel_y != 0.0f &&
        tm_rect_contains(mr, in->mouse_x, in->mouse_y)) {
        f32 lines = get_scroll_lines(in, max_rows);
        st->hidden_scroll = Clamp(0, st->hidden_scroll - (i32)(in->wheel_y * lines), cnt - max_rows);
    }
    if (key_went_down(in, KEY_ESCAPE)) {
        st->menu_kind = TM_MENU_NONE;
        tm_ui_consume_key(in, KEY_ESCAPE);
        return;
    }
    if (st->menu_just_opened) {
        st->menu_just_opened = 0;
    } else if (mouse_button_went_down(in, MOUSE_BUTTON_LEFT) &&
               !tm_rect_contains(mr, in->mouse_x, in->mouse_y)) {
        st->menu_kind = TM_MENU_NONE;
        return;
    }
    static char tipbuf[10][TM_HIDDEN_PATH_MAX + 48];
    const FileIndexSnapshot *snap = svc && svc->files ? svc->files->acquire() : NULL;
    UIWidget *menu = ui_column(app, "tm_hidden_menu");
    menu->flags |= UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_SHADOW;
    menu->x = mx;
    menu->y = my;
    menu->width = ui_px((f32)mw);
    menu->height = ui_px((f32)mh);
    menu->padding = (f32)pad;
    menu->gap = 4.0f;
    menu->radius = 4.0f;
    menu->background = th->popup_bg;
    menu->border = th->popup_border;
    ui_begin(app, menu);
    UIWidget *hdr = ui_row(app, "tm_hidden_hdr");
    hdr->width = ui_fill();
    hdr->height = ui_px(24.0f);
    hdr->padding = 0.0f;
    hdr->gap = 4.0f;
    ui_begin(app, hdr);
    UIWidget *title = ui_label(app, "tm_hidden_title", "Hidden (%d)", cnt);
    title->width = ui_fill();
    title->height = ui_px(24.0f);
    title->padding = 0.0f;
    title->flags |= UI_BOLD | UI_ALIGN_LEFT;
    title->color = th->text_muted;
    title->tooltip = cnt > max_rows ? "Scroll to see more hidden items" : "Hidden files and folders";
    UIWidget *all = ui_button(app, "tm_hidden_all", "Show all");
    ui_apply_role(all, UI_ROLE_SECONDARY);
    all->width = ui_px(80.0f);
    all->height = ui_px(22.0f);
    all->tooltip = "Restore all hidden files and folders";
    i32 clear_all = ui_clicked(app, all);
    ui_end(app);
    i32 picked = -1;
    for (i32 i = 0; i < shown; ++i) {
        i32 slot = st->hidden_scroll + i;
        if (slot >= cnt) break;
        const char *hpath = st->hidden_paths[slot];
        i32 is_dir = 0;
        u32 node = 0;
        if (snap && svc->files->lookup && svc->files->lookup(snap, hpath, &node)) {
            is_dir = (snap->nodes[node].flags & TM_NODE_DIR) != 0;
        }
        char key[32];
        cstr_fmt(key, sizeof(key), "tm_hidden_item_%d", slot);
        char label[TM_HIDDEN_PATH_MAX + 16];
        cstr_fmt(label, sizeof(label), "%s  \xc3\x97", tm_basename(hpath));
        UIWidget *b = ui_button(app, key, "%s", label);
        ui_apply_role(b, UI_ROLE_QUIET);
        b->width = ui_fill();
        b->height = ui_px((f32)row_h);
        b->padding = 6.0f;
        b->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
        b->background = th->control_bg;
        b->border = th->border;
        b->color = is_dir ? th->focus_border : th->text;
        cstr_fmt(tipbuf[i], sizeof(tipbuf[i]), "Restore hidden %s %s",
                 is_dir ? "folder" : "file", hpath);
        b->tooltip = tipbuf[i];
        if (ui_clicked(app, b)) picked = slot;
    }
    ui_end(app);
    if (snap) svc->files->release(snap);
    if (clear_all) {
        tm_hidden_clear(app, st);
        st->menu_kind = TM_MENU_NONE;
    } else if (picked >= 0) {
        tm_hidden_remove_at(app, st, picked);
        if (st->hidden_count <= 0) st->menu_kind = TM_MENU_NONE;
        st->hidden_scroll = Clamp(0, st->hidden_scroll, Max(0, st->hidden_count - max_rows));
    }
    (void)now_ms;
}

static void tm_ui_context_menu(App *app, AppState *st, const TreemapServices *svc, u64 now_ms) {
    if (st->menu_kind == TM_MENU_HIDDEN) {
        tm_ui_hidden_popover(app, st, svc, now_ms);
        return;
    }
    if (st->menu_kind != TM_MENU_CONTEXT) return;
    FrameInput *in = &app->input;
    i32 can_run = !st->menu_is_dir && svc->can_launch && svc->can_launch(st->menu_path);
    char hide_self_lbl[160];
    char hide_dir_lbl[160];
    char hide_parent[TM_APP_PATH_MAX];
    hide_parent[0] = '\0';
    char hide_self[TM_APP_PATH_MAX];
    cstr_fmt(hide_self, sizeof(hide_self), "%s", st->menu_path);
    i32 can_hide_self = hide_self[0] && !cstr_eq(hide_self, st->zoom_path);
    if (!st->menu_is_dir && hide_self[0]) {
        tm_parent_path(hide_self, hide_parent, sizeof(hide_parent));
        if (!hide_parent[0] || cstr_eq(hide_parent, st->zoom_path)) hide_parent[0] = '\0';
    }
    const char *labels[10];
    i32 ids[10];
    i32 n = 0;
    labels[n] = st->menu_is_dir ? "Open folder" : "Open";
    ids[n++] = 1;
    labels[n] = "Preview in side panel";
    ids[n++] = 2;
    labels[n] = "Rename...";
    ids[n++] = 10;
    labels[n] = "Move to folder...";
    ids[n++] = 11;
    labels[n] = "Move to Trash";
    ids[n++] = 12;
    labels[n] = "Delete permanently...";
    ids[n++] = 13;
    if (can_run) {
        labels[n] = "Run executable";
        ids[n++] = 14;
    }
    if (st->menu_is_dir) {
        labels[n] = tm_is_favorite(st, st->menu_path) ? "Unpin folder" : "Pin folder";
        ids[n++] = 15;
    }
    if (can_hide_self) {
        cstr_fmt(hide_self_lbl, sizeof(hide_self_lbl), "Hide %s  (H)", tm_basename(st->menu_path));
        labels[n] = hide_self_lbl;
        ids[n++] = 16;
    }
    if (hide_parent[0]) {
        cstr_fmt(hide_dir_lbl, sizeof(hide_dir_lbl), "Hide folder %s", tm_basename(hide_parent));
        labels[n] = hide_dir_lbl;
        ids[n++] = 17;
    }
    i32 mw = 212;
    i32 mh = n * 25 + 10;
    i32 mx = Clamp(4, st->menu_x, Max(4, app->input.screen_w - mw - 4));
    i32 my = Clamp(4, st->menu_y, Max(4, app->input.screen_h - mh - 4));
    DrawRect mr = draw_rect(mx, my, mw, mh);
    if (key_went_down(in, KEY_ESCAPE)) {
        st->menu_kind = TM_MENU_NONE;
        tm_ui_consume_key(in, KEY_ESCAPE);
        return;
    }
    if (st->menu_just_opened) {
        st->menu_just_opened = 0;
    } else if (mouse_button_went_down(in, MOUSE_BUTTON_LEFT) &&
               !tm_rect_contains(mr, in->mouse_x, in->mouse_y)) {
        st->menu_kind = TM_MENU_NONE;
        return;
    }
    UIWidget *menu = ui_column(app, "tm_ctx_menu");
    menu->flags |= UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_SHADOW;
    menu->x = mx;
    menu->y = my;
    menu->width = ui_px((f32)mw);
    menu->height = ui_px((f32)mh);
    menu->padding = 4.0f;
    menu->gap = 1.0f;
    menu->radius = 4.0f;
    menu->background = ui_theme()->popup_bg;
    menu->border = ui_theme()->popup_border;
    ui_begin(app, menu);
    i32 picked = 0;
    for (i32 i = 0; i < n; ++i) {
        char key[32];
        cstr_fmt(key, sizeof(key), "tm_ctx_%d", i);
        UIWidget *b = ui_button(app, key, "%s", labels[i]);
        ui_apply_role(b, UI_ROLE_QUIET);
        b->width = ui_fill();
        b->height = ui_px(24.0f);
        b->padding = 6.0f;
        b->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
        if (ui_clicked(app, b)) picked = ids[i];
    }
    ui_end(app);
    if (picked == 0) return;
    st->menu_kind = TM_MENU_NONE;
    if (picked == 1) {
        tm_text_click_open(st, svc, st->menu_path);
    } else if (picked == 2) {
        cstr_fmt(st->selected_path, sizeof(st->selected_path), "%s", st->menu_path);
        st->selected_valid = 1;
        st->preview_enabled = 1;
        st->preview_req_valid = 0;
        tm_mark_persist(st);
    } else if (picked == 10) {
        st->modal = TM_MODAL_RENAME;
        cstr_fmt(st->modal_path, sizeof(st->modal_path), "%s", st->menu_path);
        cstr_fmt(st->modal_input, sizeof(st->modal_input), "%s", tm_basename(st->menu_path));
        st->modal_focus_req = 1;
        ui_focus(app, NULL);
    } else if (picked == 11) {
        st->modal = TM_MODAL_MOVE;
        cstr_fmt(st->modal_path, sizeof(st->modal_path), "%s", st->menu_path);
        cstr_fmt(st->modal_input, sizeof(st->modal_input), "%s", st->zoom_path[0] ? st->zoom_path : ".");
        st->modal_focus_req = 1;
        ui_focus(app, NULL);
    } else if (picked == 12) {
        tm_submit_simple(st, svc, TM_FILEOP_TRASH, st->menu_path, "", now_ms);
    } else if (picked == 13) {
        st->modal = TM_MODAL_PERM_DELETE;
        cstr_fmt(st->modal_path, sizeof(st->modal_path), "%s", st->menu_path);
        ui_focus(app, NULL);
    } else if (picked == 14) {
        tm_submit_simple(st, svc, TM_FILEOP_LAUNCH, st->menu_path, "", now_ms);
    } else if (picked == 15) {
        tm_fav_toggle_feedback(st, st->menu_path, now_ms);
    } else if (picked == 16) {
        tm_hidden_add(app, st, st->menu_path);
    } else if (picked == 17) {
        tm_hidden_add(app, st, hide_parent);
    }
}

static void tm_ui_toast(App *app, AppState *st, u64 now_ms) {
    if (now_ms >= st->toast_until_ms || !st->toast[0]) {
        st->toast[0] = '\0';
        return;
    }
    i32 sw = Max(320, app->input.screen_w);
    i32 sh = Max(240, app->input.screen_h);
    f32 tw = ui_measure_text_px(app, FONT_REGULAR, app->text.size > 0 ? app->text.size : 14.0f,
                                st->toast, -1);
    i32 bw = Clamp(180, (i32)(tw + 72.0f), Max(200, sw - 24));
    b32 act = 0, dis = 0;
    UIWidget *wrap = ui_box(app, "tm_toast", UI_FLOATING | UI_POPUP);
    wrap->x = sw - bw - 12;
    wrap->y = sh - 44;
    wrap->width = ui_px((f32)bw);
    wrap->height = ui_px(32.0f);
    wrap->padding = 0.0f;
    wrap->gap = 0.0f;
    ui_begin(app, wrap);
    ui_toast_bar(app, "tm_toast_bar", st->toast, (UIRole)Clamp(0, st->toast_role, UI_ROLE_DANGER),
                 NULL, &act, &dis);
    ui_end(app);
    if (dis || act) {
        st->toast[0] = '\0';
        st->toast_until_ms = 0;
    } else {
        app->window.event_driven = 0;
    }
}

/* ---- Main frame ---- */
typedef struct {
    i32 lens;
    i32 metric;
    i32 theme_idx;
    i32 preview_enabled;
    i32 hide_wrappers;
    i32 hide_binaries;
    i32 hidden_count;
    char hidden_paths[TM_HIDDEN_MAX][TM_HIDDEN_PATH_MAX];
    i32 git_diff_style;
    i32 git_diff_log_scale;
    f32 git_diff_intensity;
    f32 git_diff_center_hue;
    f32 git_diff_center_chroma;
    f32 chroma_boost;
    f32 split_ratio;
    f32 anim_speed;
    u32 dir_color_seed;
} TmStateSnap;

static TmStateSnap g_state_snap;

static void tm_state_snap_take(const AppState *st) {
    g_state_snap.lens = st->lens;
    g_state_snap.metric = st->metric;
    g_state_snap.theme_idx = st->theme_idx;
    g_state_snap.preview_enabled = st->preview_enabled;
    g_state_snap.hide_wrappers = st->hide_wrappers;
    g_state_snap.hide_binaries = st->hide_binaries;
    g_state_snap.hidden_count = st->hidden_count;
    MemoryCopy(g_state_snap.hidden_paths, st->hidden_paths, sizeof(st->hidden_paths));
    g_state_snap.git_diff_style = st->git_diff_style;
    g_state_snap.git_diff_log_scale = st->git_diff_log_scale;
    g_state_snap.git_diff_intensity = st->git_diff_intensity;
    g_state_snap.git_diff_center_hue = st->git_diff_center_hue;
    g_state_snap.git_diff_center_chroma = st->git_diff_center_chroma;
    g_state_snap.chroma_boost = st->chroma_boost;
    g_state_snap.split_ratio = st->split_ratio;
    g_state_snap.anim_speed = st->anim_speed;
    g_state_snap.dir_color_seed = st->dir_color_seed;
}

static i32 tm_state_snap_changed(const AppState *st) {
    if (st->lens != g_state_snap.lens ||
        st->metric != g_state_snap.metric ||
        st->theme_idx != g_state_snap.theme_idx ||
        st->preview_enabled != g_state_snap.preview_enabled ||
        st->hide_wrappers != g_state_snap.hide_wrappers ||
        st->hide_binaries != g_state_snap.hide_binaries ||
        st->hidden_count != g_state_snap.hidden_count ||
        st->git_diff_style != g_state_snap.git_diff_style ||
        st->git_diff_log_scale != g_state_snap.git_diff_log_scale ||
        st->dir_color_seed != g_state_snap.dir_color_seed) return 1;
    if (!MemoryMatch(st->hidden_paths, g_state_snap.hidden_paths, sizeof(st->hidden_paths))) return 1;
    if (f32_abs(st->git_diff_intensity - g_state_snap.git_diff_intensity) > 0.0001f ||
        f32_abs(st->git_diff_center_hue - g_state_snap.git_diff_center_hue) > 0.01f ||
        f32_abs(st->git_diff_center_chroma - g_state_snap.git_diff_center_chroma) > 0.0001f ||
        f32_abs(st->chroma_boost - g_state_snap.chroma_boost) > 0.0001f ||
        f32_abs(st->split_ratio - g_state_snap.split_ratio) > 0.0001f ||
        f32_abs(st->anim_speed - g_state_snap.anim_speed) > 0.0001f) return 1;
    return 0;
}

static void tm_ui_frame(App *app, AppState *st) {
    const TreemapServices *svc = app->host ? app->host->treemap : NULL;
    FrameInput *in = &app->input;
    u64 now_ms = tm_now_ms(in);
    app->text.size = 14.0f;
    app->window.event_driven = 1;
    ui_widgets_set_close_tooltip("Close (Esc)");
    if (!svc) {
        ui_set_root_padding(app, 10.0f);
        UIWidget *root = ui_column(app, "tm_offline");
        root->width = ui_fill();
        root->height = ui_fill();
        ui_begin(app, root);
        UIWidget *lbl = ui_label(app, "tm_offline_lbl", "Treemap services are unavailable.");
        lbl->width = ui_fill();
        lbl->color = ui_theme()->err;
        ui_end(app);
        return;
    }
    if (st->modal == TM_MODAL_NONE && !st->palette_open && !ui_dropdown_is_open(app)) {
        st->lens_preview = st->lens;
        st->metric_preview = st->metric;
        if (st->theme_preview != st->theme_idx) st->theme_preview = st->theme_idx;
        st->git_diff_style_preview = st->git_diff_style;
    }
    if (st->theme_idx != st->theme_last) {
        st->theme_last = st->theme_idx;
        st->theme_preview = st->theme_idx;
        st->lens_preview = st->lens;
        tm_mark_persist(st);
    }
    tm_ui_apply_theme(st);

    tm_ui_sync(app, st, svc, now_ms);
    tm_state_snap_take(st);
    if (g_ghost_count > 0) tm_purge_ghosts(now_ms);
    tm_ui_shortcuts(app, st, svc, now_ms);
    const FileIndexSnapshot *snap = svc->files ? svc->files->acquire() : NULL;
    i32 blocked = tm_ui_blocked(st);

    ui_set_root_padding(app, 6.0f);
    UIWidget *root = ui_column(app, "tm_root");
    root->width = ui_fill();
    root->height = ui_fill();
    root->padding = 0.0f;
    root->gap = 4.0f;
    ui_begin(app, root);
    if (st->viewer_open) {
        tm_ui_viewer(app, st, svc, blocked);
    } else {
        tm_ui_toolbar(app, st, svc, snap, blocked);
        if (tm_ui_lens(st) == TREEMAP_LENS_GIT_DIFF && !st->git_repo) {
            const char *notice_text = "Not inside a Git repository; Git diff lens has no changes to show.";
            if (svc->preview && svc->preview->repo_busy && svc->preview->repo_busy()) {
                notice_text = "Checking Git repository...";
            }
            UIWidget *notice = ui_label(app, "tm_git_notice", "%s", notice_text);
            notice->width = ui_fill();
            notice->height = ui_px(24.0f);
            notice->pad_x = 8.0f;
            notice->flags |= UI_DRAW_BACKGROUND | UI_ELLIPSIS | UI_ALIGN_LEFT;
            notice->background = ui_theme()->accent_subtle;
            notice->border = ui_theme()->seam;
            notice->color = ui_theme()->warn;
        }
        if (!st->root[0]) {
            tm_ui_start(app, st, svc);
        } else {
            tm_ui_find_row(app, st, svc, snap, blocked);
            tm_ui_main(app, st, svc, blocked);
            tm_ui_readout(app, st, svc, snap, tm_ui_lens(st), tm_ui_metric(st));
        }
    }
    ui_end(app);
    i32 layout_pending = tm_ui_layout_pending(st, snap);
    if (snap) svc->files->release(snap);

    tm_ui_toast(app, st, now_ms);
    tm_ui_context_menu(app, st, svc, now_ms);
    if (st->palette_open) {
        const FileIndexSnapshot *psnap = svc->files ? svc->files->acquire() : NULL;
        tm_ui_palette(app, st, svc, now_ms, psnap);
        if (psnap) svc->files->release(psnap);
    }
    tm_ui_modal(app, st, svc, now_ms);
    if (tm_state_snap_changed(st)) st->last_undo_kind = 1;

    st->anim_active = st->viewer_open ? 0 : tm_ui_anims_active();
    if (st->splitter_drag || (!st->viewer_open && (st->anim_active || layout_pending))) {
        app->window.event_driven = 0;
    }
    if (st->preview_enabled && !st->viewer_open && st->hover_valid &&
        now_ms < st->hover_since_ms + 110ULL) {
        app->window.event_driven = 0;
    }
    if (st->find_open && st->find_query[0]) app->window.event_driven = 0;
    if (svc->publish_ui) {
        TreemapUiState ui;
        MemoryZeroStruct(&ui);
        ui.lens = st->lens;
        ui.lens_preview = st->lens_preview;
        ui.metric = st->metric;
        ui.metric_preview = st->metric_preview;
        ui.area_metric = g_area_metric;
        ui.visible_code = g_root_code;
        ui.line_ready = (st->index_gen && g_lens_gen == st->index_gen) ? 1 : 0;
        ui.line_running = (svc->lines && svc->lines->running) ? svc->lines->running() : 0;
        ui.tile_count = (i32)g_tile_count;
        ui.pinned = tm_is_favorite(st, st->root) ? 1 : 0;
        ui.fav_count = st->fav_count;
        ui.recent_count = st->recent_count;
        ui.ui_git_repo = st->git_repo ? 1 : 0;
        ui.theme = st->theme_idx;
        ui.theme_preview = st->theme_preview;
        ui.dir_color_seed = st->dir_color_seed;
        ui.hidden_count = st->hidden_count;
        ui.hide_wrappers = st->hide_wrappers;
        ui.hide_binaries = st->hide_binaries;
        ui.git_modified = (i32)g_git_sum_app.modified;
        ui.git_added = (i32)g_git_sum_app.added;
        ui.git_untracked = (i32)g_git_sum_app.untracked;
        ui.git_conflict = (i32)g_git_sum_app.conflict;
        ui.git_max_diff = (i32)g_git_sum_app.max_diff;
        ui.preview_enabled = st->preview_enabled;
        ui.viewer_open = st->viewer_open;
        ui.modal = st->modal;
        ui.find_open = st->find_open;
        ui.find_count = g_tm_find_count;
        ui.palette_open = st->palette_open;
        ui.menu_kind = st->menu_kind;
        cstr_fmt(ui.zoom, sizeof(ui.zoom), "%s", st->zoom_path);
        cstr_fmt(ui.selected, sizeof(ui.selected), "%s", st->selected_valid ? st->selected_path : "");
        cstr_fmt(ui.hover, sizeof(ui.hover), "%s", st->hover_valid ? st->hover_path : "");
        cstr_fmt(ui.viewer, sizeof(ui.viewer), "%s", st->viewer_open ? st->viewer_path : "");
        svc->publish_ui(&ui);
    }
    tm_persist_save(st, svc);
}
