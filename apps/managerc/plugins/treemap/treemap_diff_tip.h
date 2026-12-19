#ifndef MANAGERC_PLUGIN_TREEMAP_DIFF_TIP_H
#define MANAGERC_PLUGIN_TREEMAP_DIFF_TIP_H

enum {
    TM_DIFF_TIP_MAX_LINES = 24,
    TM_DIFF_TIP_LINE_CAP = 128,
    TM_DIFF_TIP_CACHE_CAP = 8,
    TM_DIFF_TIP_ROW_PITCH = 18,
    TM_DIFF_TIP_HEADER_H = 26,
};

typedef struct {
    char relpath[256];
    u64 tree_rev;
    u32 bytes;
    u32 lines_metric;
    u8 git_status;
    u8 ready;
    u8 too_large;
    i32 line_count;
    i32 total_diff_lines;
    i32 added;
    i32 removed;
    u32 stamp;
    u8 kinds[TM_DIFF_TIP_MAX_LINES];
    char lines[TM_DIFF_TIP_MAX_LINES][TM_DIFF_TIP_LINE_CAP];
} TmDiffTipCacheEntry;

typedef struct {
    i32 frame_seen;
    i32 visible;
    i32 active_slot;
    f32 dwell_sec;
    f32 warm_sec;
    f32 anchor_x;
    f32 anchor_y;
    u8 status_code;
    char hover_path[256];
    char requested_path[256];
    u64 requested_rev;
    u32 cache_clock;
    TmDiffTipCacheEntry cache[TM_DIFF_TIP_CACHE_CAP];
    i32 colors_ready;
    DrawColor bg_add;
    DrawColor bg_del;
    DrawColor bg_hunk;
    DrawColor bar_add;
    DrawColor bar_del;
    DrawColor bar_hunk;
    DrawColor fg_add;
    DrawColor fg_del;
    DrawColor fg_hunk;
} TmDiffTipState;

static TmDiffTipState g_tm_diff_tip;

static i32 g_tm_dt_theme = -1;

static void tm_dt_init_colors(void) {
    i32 tid = (i32)ui_theme_active_id();
    if (g_tm_diff_tip.colors_ready && g_tm_dt_theme == tid) return;
    g_tm_diff_tip.colors_ready = 1;
    g_tm_dt_theme = tid;
    const UITheme *t = ui_theme();
    if (t->is_light) {
        g_tm_diff_tip.bg_add   = oklch_to_srgb(0.93f, 0.036f, tm_deg_to_rad(152.0f), 255);
        g_tm_diff_tip.bg_del   = oklch_to_srgb(0.93f, 0.040f, tm_deg_to_rad(26.0f), 255);
        g_tm_diff_tip.bg_hunk  = oklch_to_srgb(0.92f, 0.030f, tm_deg_to_rad(242.0f), 255);
        g_tm_diff_tip.bar_add  = t->ok;
        g_tm_diff_tip.bar_del  = t->err;
        g_tm_diff_tip.bar_hunk = t->focus_border;
    } else {
        g_tm_diff_tip.bg_add   = oklch_to_srgb(0.24f, 0.044f, tm_deg_to_rad(152.0f), 255);
        g_tm_diff_tip.bg_del   = oklch_to_srgb(0.24f, 0.052f, tm_deg_to_rad(26.0f), 255);
        g_tm_diff_tip.bg_hunk  = oklch_to_srgb(0.24f, 0.038f, tm_deg_to_rad(242.0f), 255);
        g_tm_diff_tip.bar_add  = oklch_to_srgb(0.56f, 0.135f, tm_deg_to_rad(152.0f), 255);
        g_tm_diff_tip.bar_del  = oklch_to_srgb(0.56f, 0.160f, tm_deg_to_rad(26.0f), 255);
        g_tm_diff_tip.bar_hunk = oklch_to_srgb(0.56f, 0.120f, tm_deg_to_rad(242.0f), 255);
    }
    g_tm_diff_tip.fg_add   = t->ok;
    g_tm_diff_tip.fg_del   = t->err;
    g_tm_diff_tip.fg_hunk  = t->focus_border;
}

static i32 tm_dt_starts_with(const char *line, i32 len, const char *prefix) {
    i32 i = 0;
    while (prefix[i]) {
        if (i >= len || line[i] != prefix[i]) return 0;
        ++i;
    }
    return 1;
}

static void tm_dt_copy_str(char *dst, i32 cap, const char *src) {
    if (!dst || cap <= 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    i32 i = 0;
    while (src[i] && i + 1 < cap) {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

/* Parse unified diff bytes for one file into a compact tooltip cache entry. */
static i32 tm_dt_parse_single(const char *buf, i32 buf_len, TmDiffTipCacheEntry *out) {
    if (!buf || buf_len <= 0 || !out) return 0;
    out->line_count = 0;
    out->total_diff_lines = 0;
    out->added = 0;
    out->removed = 0;
    out->too_large = 0;
    out->ready = 0;

    i32 pos = 0;
    while (pos < buf_len) {
        i32 end = pos;
        while (end < buf_len && buf[end] != '\n') ++end;
        i32 len = end - pos;
        if (len > 0 && buf[pos + len - 1] == '\r') --len;
        const char *line = buf + pos;
        pos = (end < buf_len) ? end + 1 : buf_len;

        if (tm_dt_starts_with(line, len, "diff --git ") ||
            tm_dt_starts_with(line, len, "index ") ||
            tm_dt_starts_with(line, len, "--- ") ||
            tm_dt_starts_with(line, len, "+++ ") ||
            tm_dt_starts_with(line, len, "new file mode") ||
            tm_dt_starts_with(line, len, "deleted file mode") ||
            tm_dt_starts_with(line, len, "old mode") ||
            tm_dt_starts_with(line, len, "new mode") ||
            tm_dt_starts_with(line, len, "similarity index") ||
            tm_dt_starts_with(line, len, "rename from ") ||
            tm_dt_starts_with(line, len, "rename to ") ||
            tm_dt_starts_with(line, len, "Binary files ")) {
            continue;
        }
        if (len == 0) continue;

        u8 kind = 0;
        if (len >= 2 && line[0] == '@' && line[1] == '@') {
            kind = 3;
        } else if (line[0] == '+') {
            kind = 1;
            out->added++;
        } else if (line[0] == '-') {
            kind = 2;
            out->removed++;
        } else if (line[0] == ' ' || line[0] == '\\') {
            kind = 0;
        } else {
            continue;
        }

        out->total_diff_lines++;
        if (out->line_count < TM_DIFF_TIP_MAX_LINES) {
            i32 slot = out->line_count++;
            out->kinds[slot] = kind;
            char *dst = out->lines[slot];
            i32 out_len = 0;
            for (i32 i = 0; i < len && out_len < TM_DIFF_TIP_LINE_CAP - 1; ++i) {
                u8 ch = (u8)line[i];
                if (ch == '\t') {
                    i32 spaces = 4 - (out_len % 4);
                    while (spaces-- > 0 && out_len < TM_DIFF_TIP_LINE_CAP - 1) dst[out_len++] = ' ';
                } else if (ch < 32 || ch == 127) {
                    dst[out_len++] = ' ';
                } else {
                    dst[out_len++] = (char)ch;
                }
            }
            dst[out_len] = '\0';
        }
    }

    if (out->total_diff_lines <= 0) return 0;
    out->too_large = (out->total_diff_lines > TM_DIFF_TIP_MAX_LINES) ? 1 : 0;
    out->ready = 1;
    return 1;
}

/* Locate `diff --git ... b/<relpath>` inside a multi-file diff buffer and parse that section. */
static i32 tm_dt_extract_from_multi(const char *buf, i32 buf_len, const char *relpath,
                                    TmDiffTipCacheEntry *out) {
    if (!buf || buf_len <= 0 || !relpath || !*relpath) return 0;
    i32 rel_len = (i32)cstring8_length(relpath);
    i32 pos = 0;
    i32 sec_start = -1;
    i32 sec_end = buf_len;

    while (pos < buf_len) {
        i32 end = pos;
        while (end < buf_len && buf[end] != '\n') ++end;
        i32 len = end - pos;
        if (len > 0 && buf[pos + len - 1] == '\r') --len;
        const char *line = buf + pos;

        if (tm_dt_starts_with(line, len, "diff --git ")) {
            if (sec_start >= 0) {
                sec_end = pos;
                break;
            }
            if (len >= rel_len + 3 &&
                line[len - rel_len - 3] == ' ' &&
                line[len - rel_len - 2] == 'b' &&
                line[len - rel_len - 1] == '/') {
                i32 match = 1;
                for (i32 k = 0; k < rel_len; ++k) {
                    if (line[len - rel_len + k] != relpath[k]) {
                        match = 0;
                        break;
                    }
                }
                if (match) sec_start = pos;
            }
        }
        pos = (end < buf_len) ? end + 1 : buf_len;
    }

    if (sec_start < 0 || sec_end <= sec_start) return 0;
    return tm_dt_parse_single(buf + sec_start, sec_end - sec_start, out);
}

static i32 tm_dt_find_cache(const char *relpath, u64 tree_rev, const ProjectTreeNode *node) {
    for (i32 i = 0; i < TM_DIFF_TIP_CACHE_CAP; ++i) {
        TmDiffTipCacheEntry *e = &g_tm_diff_tip.cache[i];
        if (!e->ready) continue;
        if (e->tree_rev == tree_rev && e->bytes == node->bytes &&
            e->lines_metric == node->lines && e->git_status == node->git_status &&
            cstr_match(e->relpath, relpath)) {
            e->stamp = ++g_tm_diff_tip.cache_clock;
            return i;
        }
    }
    return -1;
}

static i32 tm_dt_alloc_cache_slot(const char *relpath) {
    for (i32 i = 0; i < TM_DIFF_TIP_CACHE_CAP; ++i) {
        if (g_tm_diff_tip.cache[i].relpath[0] && cstr_match(g_tm_diff_tip.cache[i].relpath, relpath))
            return i;
    }
    i32 best = 0;
    for (i32 i = 0; i < TM_DIFF_TIP_CACHE_CAP; ++i) {
        if (!g_tm_diff_tip.cache[i].ready) return i;
        if (g_tm_diff_tip.cache[i].stamp < g_tm_diff_tip.cache[best].stamp) best = i;
    }
    return best;
}

static void tm_diff_tip_begin_frame(void) {
    g_tm_diff_tip.frame_seen = 0;
    g_tm_diff_tip.visible = 0;
    g_tm_diff_tip.active_slot = -1;
}

static i32 tm_dt_synthesize_sim_diff(u8 eff_status, const char *relpath, TmDiffTipCacheEntry *out) {
    char synth[768];
    StrBuf sb = sb_from_buf(synth, sizeof synth);
    if (eff_status == PROJECT_GIT_ADDED || eff_status == PROJECT_GIT_UNTRACKED) {
        sb_cstr(&sb, "@@ -0,0 +1,6 @@\n");
        sb_cstr(&sb, "+/* Simulated new module: ");
        sb_cstr(&sb, relpath);
        sb_cstr(&sb, " */\n");
        sb_cstr(&sb, "+static int compute_budget(int items, int limit) {\n");
        sb_cstr(&sb, "+    if (items <= 0) return 0;\n");
        sb_cstr(&sb, "+    return items < limit ? items : limit;\n");
        sb_cstr(&sb, "+}\n");
    } else {
        sb_cstr(&sb, "@@ -42,7 +42,9 @@ static void update_frame(State *state, float dt)\n");
        sb_cstr(&sb, "     if (!state || dt <= 0.0f) return;\n");
        sb_cstr(&sb, "-    float alpha = dt * 4.0f;\n");
        sb_cstr(&sb, "-    state->blend = state->blend + (target - state->blend) * alpha;\n");
        sb_cstr(&sb, "+    float k = dt * 3.5f;\n");
        sb_cstr(&sb, "+    float alpha = k / (1.0f + k * 0.5f);\n");
        sb_cstr(&sb, "+    state->blend = oklab_lerp(state->blend, target, alpha);\n");
        sb_cstr(&sb, "+    state->dirty = (alpha < 0.995f);\n");
        sb_cstr(&sb, " }\n");
    }
    return tm_dt_parse_single(synth, (i32)sb.len, out);
}

/* Called by treemap when hovering a dirty file tile.
 * Returns 1 if a rich small-diff tooltip will render (caller should skip Host tooltip). */
static i32 tm_diff_tip_track(App *app, const ProjectAPI *api,
                             i32 node_index, const ProjectTreeNode *node, const char *relpath,
                             i32 suppressed, i32 diff_pane_open, i32 *out_too_large,
                             i32 *out_added, i32 *out_removed, i32 *out_total_lines) {
    if (out_too_large) *out_too_large = 0;
    if (out_added) *out_added = 0;
    if (out_removed) *out_removed = 0;
    if (out_total_lines) *out_total_lines = 0;
    if (!app || !api || !api->view || !node || !relpath || !*relpath || suppressed) return 0;

    const ProjectView *v = api->view;
    u8 eff_status = tm_effective_file_status(v, node_index);
    if (!tm_effective_git_available(v) || node->is_dir || eff_status == PROJECT_GIT_NONE) return 0;

    i32 mouse_busy = mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT) ||
                     mouse_button_is_held(&app->input, MOUSE_BUTTON_RIGHT) ||
                     mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT) ||
                     mouse_button_went_down(&app->input, MOUSE_BUTTON_RIGHT);
    if (mouse_busy) return 0;

    g_tm_diff_tip.frame_seen = 1;
    g_tm_diff_tip.anchor_x = app->input.mouse_x;
    g_tm_diff_tip.anchor_y = app->input.mouse_y;
    g_tm_diff_tip.status_code = eff_status;

    f32 dt = Clamp(0.0f, app->input.dt, 0.1f);
    if (!cstr_match(g_tm_diff_tip.hover_path, relpath)) {
        tm_dt_copy_str(g_tm_diff_tip.hover_path, (i32)sizeof g_tm_diff_tip.hover_path, relpath);
        g_tm_diff_tip.dwell_sec = (g_tm_diff_tip.warm_sec > 0.0f) ? 0.35f : 0.0f;
    } else {
        g_tm_diff_tip.dwell_sec += dt;
    }

    i32 is_sim_node = (g_tm_sim.active && tm_sim_find_slot(node_index) >= 0);
    u64 effective_rev = v->tree_revision ^ (is_sim_node ? (g_tm_sim.sim_rev << 32) : 0ULL);

    i32 slot = tm_dt_find_cache(relpath, effective_rev, node);
    if (slot < 0) {
        i32 dst = tm_dt_alloc_cache_slot(relpath);
        TmDiffTipCacheEntry *entry = &g_tm_diff_tip.cache[dst];
        i32 parsed = 0;
        if (is_sim_node) {
            parsed = tm_dt_synthesize_sim_diff(eff_status, relpath, entry);
        } else if (v->diff_length > 0 && cstr_match(v->diff_target, relpath)) {
            parsed = tm_dt_parse_single(v->diff_text, (i32)v->diff_length, entry);
        } else if (v->diff_length > 0 && v->diff_target[0] == '\0') {
            parsed = tm_dt_extract_from_multi(v->diff_text, (i32)v->diff_length, relpath, entry);
        } else if (v->decision_scope == PROJECT_DECISION_SCOPE_WORKING && v->decision_raw_diff_len > 0) {
            parsed = tm_dt_extract_from_multi(v->decision_raw_diff, (i32)v->decision_raw_diff_len, relpath, entry);
        }
        if (parsed) {
            tm_dt_copy_str(entry->relpath, (i32)sizeof entry->relpath, relpath);
            entry->tree_rev = effective_rev;
            entry->bytes = node->bytes;
            entry->lines_metric = node->lines;
            entry->git_status = node->git_status;
            entry->stamp = ++g_tm_diff_tip.cache_clock;
            slot = dst;
        }
    }

    if (slot < 0 && g_tm_diff_tip.dwell_sec >= 0.16f && !v->diff_scanning &&
        !diff_pane_open && api->request) {
        if (!cstr_match(g_tm_diff_tip.requested_path, relpath) ||
            g_tm_diff_tip.requested_rev != v->tree_revision) {
            tm_dt_copy_str(g_tm_diff_tip.requested_path, (i32)sizeof g_tm_diff_tip.requested_path, relpath);
            g_tm_diff_tip.requested_rev = v->tree_revision;
            char cmd[320];
            StrBuf cb = sb_from_buf(cmd, sizeof cmd);
            sb_cstr(&cb, "diff ");
            sb_cstr(&cb, relpath);
            api->request(cmd);
        }
    }

    if (slot < 0) {
        if (v->diff_scanning &&
            g_tm_diff_tip.requested_rev == v->tree_revision &&
            cstr_match(g_tm_diff_tip.requested_path, relpath)) {
            return 1;
        }
        return 0;
    }
    const TmDiffTipCacheEntry *entry = &g_tm_diff_tip.cache[slot];
    if (entry->too_large) {
        if (out_too_large) *out_too_large = 1;
        if (out_added) *out_added = entry->added;
        if (out_removed) *out_removed = entry->removed;
        if (out_total_lines) *out_total_lines = entry->total_diff_lines;
        return 0;
    }

    if (g_tm_diff_tip.dwell_sec >= 0.35f) {
        g_tm_diff_tip.visible = 1;
        g_tm_diff_tip.active_slot = slot;
        g_tm_diff_tip.warm_sec = 0.35f;
        return 1;
    }
    return 1;
}

static i32 tm_diff_tip_needs_redraw(void) {
    if (g_tm_diff_tip.frame_seen) {
        if (!g_tm_diff_tip.visible && g_tm_diff_tip.dwell_sec < 0.36f) return 1;
        return 0;
    }
    return g_tm_diff_tip.warm_sec > 0.0f;
}

typedef struct {
    i32 slot;
    u8 status_code;
} TmDiffTipDrawCtx;

static void tm_diff_tip_draw_cb(App *app, DrawRect bounds, void *data) {
    const TmDiffTipDrawCtx *ctx = (const TmDiffTipDrawCtx *)data;
    if (!ctx || ctx->slot < 0 || ctx->slot >= TM_DIFF_TIP_CACHE_CAP) return;
    const TmDiffTipCacheEntry *entry = &g_tm_diff_tip.cache[ctx->slot];
    if (!entry->ready || entry->too_large || entry->line_count <= 0) return;

    tm_dt_init_colors();
    f32 fpx = app->text.size;
    i32 tx = bounds.x;
    i32 ty = bounds.y;
    i32 tip_w = bounds.w;
    i32 tip_h = bounds.h;

    const UITheme *t = ui_theme();
    app_rect(app, (f32)(tx + 1), (f32)(ty + 1), (f32)(tip_w - 2), (f32)(TM_DIFF_TIP_HEADER_H - 1),
             t->chrome_bg);
    app_rect(app, (f32)(tx + 1), (f32)(ty + TM_DIFF_TIP_HEADER_H), (f32)(tip_w - 2), 1.0f,
             t->seam);

    i32 body_y = ty + TM_DIFF_TIP_HEADER_H + 4;
    i32 max_rows = Min(entry->line_count, Max(0, (tip_h - TM_DIFF_TIP_HEADER_H - 28) / TM_DIFF_TIP_ROW_PITCH));
    for (i32 row = 0; row < max_rows; ++row) {
        u8 kind = entry->kinds[row];
        if (kind == 0) continue;
        f32 ry = (f32)(body_y + row * TM_DIFF_TIP_ROW_PITCH);
        DrawColor bg = kind == 1 ? g_tm_diff_tip.bg_add
                     : kind == 2 ? g_tm_diff_tip.bg_del
                     : g_tm_diff_tip.bg_hunk;
        DrawColor bar = kind == 1 ? g_tm_diff_tip.bar_add
                      : kind == 2 ? g_tm_diff_tip.bar_del
                      : g_tm_diff_tip.bar_hunk;
        app_rect(app, (f32)(tx + 1), ry, (f32)(tip_w - 2), (f32)TM_DIFF_TIP_ROW_PITCH, bg);
        app_rect(app, (f32)(tx + 1), ry, 3.0f, (f32)TM_DIFF_TIP_ROW_PITCH, bar);
    }

    char delta_add[24];
    char delta_del[24];
    StrBuf ab = sb_from_buf(delta_add, sizeof delta_add);
    sb_char(&ab, '+');
    sb_u64(&ab, (u64)Max(0, entry->added));
    StrBuf db = sb_from_buf(delta_del, sizeof delta_del);
    sb_char(&db, '-');
    sb_u64(&db, (u64)Max(0, entry->removed));

    f32 add_w = ui_measure_text(app, FONT_MONO, delta_add, (i32)ab.len);
    f32 del_w = ui_measure_text(app, FONT_MONO, delta_del, (i32)db.len);
    const char *st_lbl = git_status_label(ctx->status_code);
    f32 path_w = ui_measure_text(app, FONT_BOLD, entry->relpath, -1);

    i32 right_cursor = tx + tip_w - 10;
    DrawRect hdr_clip = draw_rect(tx + 8, ty + 2, tip_w - 16, TM_DIFF_TIP_HEADER_H - 2);
    if (entry->removed > 0) {
        right_cursor -= (i32)(del_w + 0.5f);
        app_text(app, (f32)right_cursor, (f32)(ty + 6), hdr_clip, g_tm_diff_tip.fg_del, UI_MONO, "%s", delta_del);
        right_cursor -= 8;
    }
    if (entry->added > 0) {
        right_cursor -= (i32)(add_w + 0.5f);
        app_text(app, (f32)right_cursor, (f32)(ty + 6), hdr_clip, g_tm_diff_tip.fg_add, UI_MONO, "%s", delta_add);
        right_cursor -= 10;
    }
    f32 st_w = ui_measure_text(app, FONT_REGULAR, st_lbl, -1);
    right_cursor -= (i32)(st_w + 0.5f);
    DrawColor st_col = ctx->status_code == PROJECT_GIT_ADDED ? t->ok
                     : ctx->status_code == PROJECT_GIT_UNTRACKED ? t->focus_border
                     : ctx->status_code == PROJECT_GIT_CONFLICT ? t->err
                     : t->warn;
    if (right_cursor > tx + 90) {
        app_text(app, (f32)right_cursor, (f32)(ty + 6), hdr_clip, st_col, 0, "%s", st_lbl);
        right_cursor -= 10;
    }

    i32 title_max_w = Max(40, right_cursor - (tx + 10));
    char fitted_path[128];
    ui_fit_ellipsis(app, FONT_BOLD, entry->relpath,
                    (f32)title_max_w, path_w, 0.0f, 4, fitted_path, (i32)sizeof fitted_path);
    const char *title_str = fitted_path[0] ? fitted_path : entry->relpath;
    DrawRect title_clip = draw_rect(tx + 10, ty + 2, title_max_w, TM_DIFF_TIP_HEADER_H - 2);
    app_text(app, (f32)(tx + 10), (f32)(ty + 6), title_clip, t->text, UI_BOLD, "%s", title_str);

    i32 text_y_off = Max(0, (TM_DIFF_TIP_ROW_PITCH - (i32)fpx) / 2);
    DrawRect body_clip = draw_rect(tx + 8, body_y, tip_w - 14, max_rows * TM_DIFF_TIP_ROW_PITCH);
    for (i32 row = 0; row < max_rows; ++row) {
        u8 kind = entry->kinds[row];
        DrawColor fg = kind == 1 ? g_tm_diff_tip.fg_add
                     : kind == 2 ? g_tm_diff_tip.fg_del
                     : kind == 3 ? g_tm_diff_tip.fg_hunk
                     : t->text_muted;
        f32 ry = (f32)(body_y + row * TM_DIFF_TIP_ROW_PITCH + text_y_off);
        app_text(app, (f32)(tx + 10), ry, body_clip, fg, UI_MONO, "%s", entry->lines[row]);
    }
    i32 foot_y = ty + tip_h - 19;
    app_rect(app, (f32)(tx + 1), (f32)(foot_y - 3), (f32)(tip_w - 2), 1.0f, t->seam);
    DrawRect foot_clip = draw_rect(tx + 10, foot_y, tip_w - 20, 16);
    app_text(app, (f32)(tx + 10), (f32)foot_y, foot_clip, t->text_dim, 0,
             "Click: open  \xc2\xb7  Mid: new tab  \xc2\xb7  Right-click: menu");
}

static void tm_diff_tip_emit_floating(App *app, i32 pane_index, i32 locked, i32 suppressed) {
    if (!g_tm_diff_tip.frame_seen) {
        f32 dt = Clamp(0.0f, app->input.dt, 0.1f);
        g_tm_diff_tip.hover_path[0] = '\0';
        g_tm_diff_tip.dwell_sec = 0.0f;
        if (g_tm_diff_tip.warm_sec > 0.0f) {
            g_tm_diff_tip.warm_sec = Max(0.0f, g_tm_diff_tip.warm_sec - dt);
        }
        return;
    }

    if (!g_tm_diff_tip.visible || g_tm_diff_tip.active_slot < 0 ||
        g_tm_diff_tip.active_slot >= TM_DIFF_TIP_CACHE_CAP || locked || suppressed) {
        return;
    }

    const TmDiffTipCacheEntry *entry = &g_tm_diff_tip.cache[g_tm_diff_tip.active_slot];
    if (!entry->ready || entry->too_large || entry->line_count <= 0) return;

    i32 sw = Max(200, (i32)app->input.screen_w);
    i32 sh = Max(200, (i32)app->input.screen_h);

    char delta_add[24];
    char delta_del[24];
    StrBuf ab = sb_from_buf(delta_add, sizeof delta_add);
    sb_char(&ab, '+');
    sb_u64(&ab, (u64)Max(0, entry->added));
    StrBuf db = sb_from_buf(delta_del, sizeof delta_del);
    sb_char(&db, '-');
    sb_u64(&db, (u64)Max(0, entry->removed));

    f32 add_w = ui_measure_text(app, FONT_MONO, delta_add, (i32)ab.len);
    f32 del_w = ui_measure_text(app, FONT_MONO, delta_del, (i32)db.len);
    f32 path_w = ui_measure_text(app, FONT_BOLD, entry->relpath, -1);
    f32 max_line_w = path_w + add_w + del_w + 90.0f;

    for (i32 row = 0; row < entry->line_count; ++row) {
        f32 lw = ui_measure_text(app, FONT_MONO, entry->lines[row], -1);
        if (lw + 28.0f > max_line_w) max_line_w = lw + 28.0f;
    }

    i32 tip_w = Clamp(296, (i32)(max_line_w + 0.5f), Min(660, sw - 20));
    i32 tip_h = TM_DIFF_TIP_HEADER_H + 4 + entry->line_count * TM_DIFF_TIP_ROW_PITCH + 26;
    if (tip_h > sh - 20) tip_h = sh - 20;

    i32 tx = (i32)g_tm_diff_tip.anchor_x + 14;
    i32 ty = (i32)g_tm_diff_tip.anchor_y + 18;
    if (tx + tip_w > sw - 10) tx = (i32)g_tm_diff_tip.anchor_x - tip_w - 12;
    if (ty + tip_h > sh - 10) ty = (i32)g_tm_diff_tip.anchor_y - tip_h - 12;
    tx = Clamp(8, tx, Max(8, sw - tip_w - 8));
    ty = Clamp(8, ty, Max(8, sh - tip_h - 8));

    char tkey[48];
    cstr_fmt(tkey, sizeof tkey, "tm_difftip_%d", pane_index);
    UIWidget *tip = ui_column(app, tkey);
    tip->flags |= UI_FLOATING | UI_POPUP | UI_PASS_THROUGH | UI_DRAW_BACKGROUND | UI_SHADOW;
    tip->x = tx;
    tip->y = ty;
    tip->width = ui_px((f32)tip_w);
    tip->height = ui_px((f32)tip_h);
    const UITheme *t = ui_theme();
    tip->background = draw_color(t->popup_bg.r, t->popup_bg.g, t->popup_bg.b, 250);
    tip->border = t->popup_border;
    TmDiffTipDrawCtx draw_ctx = {
        .slot = g_tm_diff_tip.active_slot,
        .status_code = g_tm_diff_tip.status_code,
    };
    ui_custom_draw(app, tip, tm_diff_tip_draw_cb, &draw_ctx, sizeof(draw_ctx));
}

#endif /* MANAGERC_PLUGIN_TREEMAP_DIFF_TIP_H */
