#ifndef MANAGERC_TREEMAP_DIFF_TIP_H
#define MANAGERC_TREEMAP_DIFF_TIP_H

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
    int line_count;
    int total_diff_lines;
    int added;
    int removed;
    u32 stamp;
    u8 kinds[TM_DIFF_TIP_MAX_LINES];
    char lines[TM_DIFF_TIP_MAX_LINES][TM_DIFF_TIP_LINE_CAP];
} TmDiffTipCacheEntry;

typedef struct {
    int frame_seen;
    int visible;
    int active_slot;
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
} TmDiffTipState;

static TmDiffTipState g_tm_diff_tip;

static int tm_dt_starts_with(const char *line, int len, const char *prefix) {
    int i = 0;
    while (prefix[i]) {
        if (i >= len || line[i] != prefix[i]) return 0;
        ++i;
    }
    return 1;
}

static void tm_dt_copy_str(char *dst, int cap, const char *src) {
    if (!dst || cap <= 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    int i = 0;
    while (src[i] && i + 1 < cap) { dst[i] = src[i]; ++i; }
    dst[i] = '\0';
}

/* Parse unified diff bytes for one file into a compact tooltip cache entry. */
static int tm_dt_parse_single(const char *buf, int buf_len, TmDiffTipCacheEntry *out) {
    if (!buf || buf_len <= 0 || !out) return 0;
    out->line_count = 0;
    out->total_diff_lines = 0;
    out->added = 0;
    out->removed = 0;
    out->too_large = 0;
    out->ready = 0;

    int pos = 0;
    while (pos < buf_len) {
        int end = pos;
        while (end < buf_len && buf[end] != '\n') ++end;
        int len = end - pos;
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
            int slot = out->line_count++;
            out->kinds[slot] = kind;
            char *dst = out->lines[slot];
            int out_len = 0;
            for (int i = 0; i < len && out_len < TM_DIFF_TIP_LINE_CAP - 1; ++i) {
                unsigned char ch = (unsigned char)line[i];
                if (ch == '\t') {
                    int spaces = 4 - (out_len % 4);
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
static int tm_dt_extract_from_multi(const char *buf, int buf_len, const char *relpath,
                                    TmDiffTipCacheEntry *out) {
    if (!buf || buf_len <= 0 || !relpath || !*relpath) return 0;
    int rel_len = (int)cstring8_length(relpath);
    int pos = 0;
    int sec_start = -1;
    int sec_end = buf_len;

    while (pos < buf_len) {
        int end = pos;
        while (end < buf_len && buf[end] != '\n') ++end;
        int len = end - pos;
        if (len > 0 && buf[pos + len - 1] == '\r') --len;
        const char *line = buf + pos;

        if (tm_dt_starts_with(line, len, "diff --git ")) {
            if (sec_start >= 0) {
                sec_end = pos;
                break;
            }
            /* Check trailing ` b/<relpath>` exact match. */
            if (len >= rel_len + 3 &&
                line[len - rel_len - 3] == ' ' &&
                line[len - rel_len - 2] == 'b' &&
                line[len - rel_len - 1] == '/') {
                int match = 1;
                for (int k = 0; k < rel_len; ++k) {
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

static int tm_dt_find_cache(const char *relpath, u64 tree_rev, const ProjectTreeNode *node) {
    for (int i = 0; i < TM_DIFF_TIP_CACHE_CAP; ++i) {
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

static int tm_dt_alloc_cache_slot(const char *relpath) {
    for (int i = 0; i < TM_DIFF_TIP_CACHE_CAP; ++i) {
        if (g_tm_diff_tip.cache[i].relpath[0] && cstr_match(g_tm_diff_tip.cache[i].relpath, relpath))
            return i;
    }
    int best = 0;
    for (int i = 0; i < TM_DIFF_TIP_CACHE_CAP; ++i) {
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

static int tm_dt_synthesize_sim_diff(u8 eff_status, const char *relpath, TmDiffTipCacheEntry *out) {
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
    return tm_dt_parse_single(synth, (int)sb.len, out);
}

/* Called by treemap_pane when hovering a dirty file tile.
 * Returns 1 if a rich small-diff tooltip will render (caller should skip Host tooltip). */
static int tm_diff_tip_track(App *app, const AppState *st, const ProjectAPI *api,
                             int node_index, const ProjectTreeNode *node, const char *relpath,
                             int suppressed, int *out_too_large,
                             int *out_added, int *out_removed, int *out_total_lines) {
    if (out_too_large) *out_too_large = 0;
    if (out_added) *out_added = 0;
    if (out_removed) *out_removed = 0;
    if (out_total_lines) *out_total_lines = 0;
    if (!app || !api || !api->view || !node || !relpath || !*relpath || suppressed) return 0;

    const ProjectView *v = api->view;
    u8 eff_status = tm_effective_file_status(v, node_index);
    if (!tm_effective_git_available(v) || node->is_dir || eff_status == PROJECT_GIT_NONE) return 0;

    int mouse_busy = mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT) ||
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
        tm_dt_copy_str(g_tm_diff_tip.hover_path, sizeof g_tm_diff_tip.hover_path, relpath);
        g_tm_diff_tip.dwell_sec = (g_tm_diff_tip.warm_sec > 0.0f) ? 0.35f : 0.0f;
    } else {
        g_tm_diff_tip.dwell_sec += dt;
    }

    int is_sim_node = (g_tm_sim.active && tm_sim_find_slot(node_index) >= 0);
    u64 effective_rev = v->tree_revision ^ (is_sim_node ? (g_tm_sim.sim_rev << 32) : 0ULL);

    /* 1. Try existing cache or already-resident Host diff buffers (zero IPC). */
    int slot = tm_dt_find_cache(relpath, effective_rev, node);
    if (slot < 0) {
        int dst = tm_dt_alloc_cache_slot(relpath);
        TmDiffTipCacheEntry *entry = &g_tm_diff_tip.cache[dst];
        int parsed = 0;
        if (is_sim_node) {
            parsed = tm_dt_synthesize_sim_diff(eff_status, relpath, entry);
        } else if (v->diff_length > 0 && cstr_match(v->diff_target, relpath)) {
            parsed = tm_dt_parse_single(v->diff_text, (int)v->diff_length, entry);
        } else if (v->diff_length > 0 && v->diff_target[0] == '\0') {
            parsed = tm_dt_extract_from_multi(v->diff_text, (int)v->diff_length, relpath, entry);
        } else if (v->decision_scope == PROJECT_DECISION_SCOPE_WORKING && v->decision_raw_diff_len > 0) {
            parsed = tm_dt_extract_from_multi(v->decision_raw_diff, (int)v->decision_raw_diff_len, relpath, entry);
        }
        if (parsed) {
            tm_dt_copy_str(entry->relpath, sizeof entry->relpath, relpath);
            entry->tree_rev = effective_rev;
            entry->bytes = node->bytes;
            entry->lines_metric = node->lines;
            entry->git_status = node->git_status;
            entry->stamp = ++g_tm_diff_tip.cache_clock;
            slot = dst;
        }
    }

    /* 2. If not in any resident buffer yet, lazily request `diff <relpath>` once after brief dwell
     *    (only when no Git Diff pane is open so we never disturb an active Diff view). */
    if (slot < 0 && g_tm_diff_tip.dwell_sec >= 0.16f && !v->diff_scanning &&
        pane_find_view(st, VIEW_GIT_DIFF) < 0 && api->request) {
        if (!cstr_match(g_tm_diff_tip.requested_path, relpath) ||
            g_tm_diff_tip.requested_rev != v->tree_revision) {
            tm_dt_copy_str(g_tm_diff_tip.requested_path, sizeof g_tm_diff_tip.requested_path, relpath);
            g_tm_diff_tip.requested_rev = v->tree_revision;
            send_path(api, "diff ", str8_cstring(relpath));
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
    return 1; /* Suppress plain Host tooltip while dwelling toward the rich diff tooltip. */
}

static int tm_diff_tip_needs_redraw(void) {
    if (g_tm_diff_tip.frame_seen) {
        if (!g_tm_diff_tip.visible && g_tm_diff_tip.dwell_sec < 0.36f) return 1;
        return 0;
    }
    return g_tm_diff_tip.warm_sec > 0.0f;
}

static void tm_diff_tip_end_frame(App *app, const AppState *st) {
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
        g_tm_diff_tip.active_slot >= TM_DIFF_TIP_CACHE_CAP ||
        st->modal || st->drag || g_pane_overflow_open >= 0) {
        return;
    }

    const TmDiffTipCacheEntry *entry = &g_tm_diff_tip.cache[g_tm_diff_tip.active_slot];
    if (!entry->ready || entry->too_large || entry->line_count <= 0) return;

    diff_init_colors();
    int sw = Max(200, (int)app->input.screen_w);
    int sh = Max(200, (int)app->input.screen_h);
    f32 fpx = app->text.size;

    /* Measure header + diff lines to size the tooltip tightly to real data. */
    char delta_add[24], delta_del[24];
    StrBuf ab = sb_from_buf(delta_add, sizeof delta_add);
    sb_char(&ab, '+');
    sb_u64(&ab, (u64)Max(0, entry->added));
    StrBuf db = sb_from_buf(delta_del, sizeof delta_del);
    sb_char(&db, '-');
    sb_u64(&db, (u64)Max(0, entry->removed));

    f32 add_w = app->host && app->host->measure_text
              ? app->host->measure_text(FONT_MONO_ID, fpx, delta_add, (i32)ab.len)
              : (f32)ab.len * fpx * FONT_MONO_ADVANCE;
    f32 del_w = app->host && app->host->measure_text
              ? app->host->measure_text(FONT_MONO_ID, fpx, delta_del, (i32)db.len)
              : (f32)db.len * fpx * FONT_MONO_ADVANCE;
    const char *st_lbl = git_status_label(g_tm_diff_tip.status_code);
    f32 path_w = app->host && app->host->measure_text
               ? app->host->measure_text(1, fpx, entry->relpath, (i32)cstring8_length(entry->relpath))
               : (f32)cstring8_length(entry->relpath) * fpx * 0.56f;
    f32 max_line_w = path_w + add_w + del_w + 90.0f;

    for (int row = 0; row < entry->line_count; ++row) {
        int llen = (int)cstring8_length(entry->lines[row]);
        f32 lw = app->host && app->host->measure_text
               ? app->host->measure_text(FONT_MONO_ID, fpx, entry->lines[row], llen)
               : (f32)llen * fpx * FONT_MONO_ADVANCE;
        if (lw + 28.0f > max_line_w) max_line_w = lw + 28.0f;
    }

    int tip_w = Clamp(260, (int)(max_line_w + 0.5f), Min(660, sw - 20));
    int tip_h = TM_DIFF_TIP_HEADER_H + 4 + entry->line_count * TM_DIFF_TIP_ROW_PITCH + 6;
    if (tip_h > sh - 20) tip_h = sh - 20;

    int tx = (int)g_tm_diff_tip.anchor_x + 14;
    int ty = (int)g_tm_diff_tip.anchor_y + 18;
    if (tx + tip_w > sw - 10) tx = (int)g_tm_diff_tip.anchor_x - tip_w - 12;
    if (ty + tip_h > sh - 10) ty = (int)g_tm_diff_tip.anchor_y - tip_h - 12;
    tx = Clamp(8, tx, Max(8, sw - tip_w - 8));
    ty = Clamp(8, ty, Max(8, sh - tip_h - 8));

    /* Pass 1: shadow, border, dark graphite body, header bar, and Oklab row tints. */
    app_rect(app, (f32)(tx + 4), (f32)(ty + 5), (f32)tip_w, (f32)tip_h, (mu_Color){4, 6, 10, 155});
    app_rect(app, (f32)tx, (f32)ty, (f32)tip_w, (f32)tip_h, (mu_Color){82, 96, 118, 255});
    app_rect(app, (f32)(tx + 1), (f32)(ty + 1), (f32)(tip_w - 2), (f32)(tip_h - 2), (mu_Color){16, 20, 27, 250});
    app_rect(app, (f32)(tx + 1), (f32)(ty + 1), (f32)(tip_w - 2), (f32)(TM_DIFF_TIP_HEADER_H - 1), (mu_Color){26, 32, 42, 255});
    app_rect(app, (f32)(tx + 1), (f32)(ty + TM_DIFF_TIP_HEADER_H), (f32)(tip_w - 2), 1.0f, (mu_Color){48, 57, 72, 255});

    int body_y = ty + TM_DIFF_TIP_HEADER_H + 4;
    int max_rows = Min(entry->line_count, Max(0, (tip_h - TM_DIFF_TIP_HEADER_H - 10) / TM_DIFF_TIP_ROW_PITCH));
    for (int row = 0; row < max_rows; ++row) {
        u8 kind = entry->kinds[row];
        if (kind == 0) continue;
        f32 ry = (f32)(body_y + row * TM_DIFF_TIP_ROW_PITCH);
        mu_Color bg = kind == 1 ? g_diff_bg_add
                    : kind == 2 ? g_diff_bg_del
                    : g_diff_bg_hunk;
        mu_Color bar = kind == 1 ? g_diff_bar_add
                     : kind == 2 ? g_diff_bar_del
                     : g_diff_bar_hunk;
        app_rect(app, (f32)(tx + 1), ry, (f32)(tip_w - 2), (f32)TM_DIFF_TIP_ROW_PITCH, bg);
        app_rect(app, (f32)(tx + 1), ry, 3.0f, (f32)TM_DIFF_TIP_ROW_PITCH, bar);
    }

    /* Pass 2: header path, status badge, +A/-R counts, and monospace diff lines. */
    int right_cursor = tx + tip_w - 10;
    mu_Rect hdr_clip = mu_rect(tx + 8, ty + 2, tip_w - 16, TM_DIFF_TIP_HEADER_H - 2);
    if (entry->removed > 0) {
        right_cursor -= (int)(del_w + 0.5f);
        app_text(app, (f32)right_cursor, (f32)(ty + 6), hdr_clip, g_diff_fg_del, UI_MONO, "%s", delta_del);
        right_cursor -= 8;
    }
    if (entry->added > 0) {
        right_cursor -= (int)(add_w + 0.5f);
        app_text(app, (f32)right_cursor, (f32)(ty + 6), hdr_clip, g_diff_fg_add, UI_MONO, "%s", delta_add);
        right_cursor -= 10;
    }
    f32 st_w = app->host && app->host->measure_text
             ? app->host->measure_text(0, fpx, st_lbl, (i32)cstring8_length(st_lbl))
             : (f32)cstring8_length(st_lbl) * fpx * 0.55f;
    right_cursor -= (int)(st_w + 0.5f);
    mu_Color st_col = g_tm_diff_tip.status_code == PROJECT_GIT_ADDED ? (mu_Color){146, 224, 168, 255}
                    : g_tm_diff_tip.status_code == PROJECT_GIT_UNTRACKED ? (mu_Color){142, 196, 248, 255}
                    : g_tm_diff_tip.status_code == PROJECT_GIT_CONFLICT ? (mu_Color){246, 152, 148, 255}
                    : (mu_Color){242, 200, 132, 255};
    if (right_cursor > tx + 90) {
        app_text(app, (f32)right_cursor, (f32)(ty + 6), hdr_clip, st_col, 0, "%s", st_lbl);
        right_cursor -= 10;
    }

    int title_max_w = Max(40, right_cursor - (tx + 10));
    char fitted_path[128];
    tm_fit_ellipsis_fast(app, entry->relpath, UI_BOLD, path_w,
                         app->host && app->host->measure_text
                             ? app->host->measure_text(1, fpx, "\xe2\x80\xa6", 3)
                             : fpx * 0.65f,
                         (f32)title_max_w, fitted_path, (int)sizeof fitted_path);
    const char *title_str = fitted_path[0] ? fitted_path : entry->relpath;
    mu_Rect title_clip = mu_rect(tx + 10, ty + 2, title_max_w, TM_DIFF_TIP_HEADER_H - 2);
    app_text(app, (f32)(tx + 10), (f32)(ty + 6), title_clip, LIGHT_FG, UI_BOLD, "%s", title_str);

    int text_y_off = Max(0, (TM_DIFF_TIP_ROW_PITCH - (int)fpx) / 2);
    mu_Rect body_clip = mu_rect(tx + 8, body_y, tip_w - 14, max_rows * TM_DIFF_TIP_ROW_PITCH);
    for (int row = 0; row < max_rows; ++row) {
        u8 kind = entry->kinds[row];
        mu_Color fg = kind == 1 ? g_diff_fg_add
                    : kind == 2 ? g_diff_fg_del
                    : kind == 3 ? g_diff_fg_hunk
                    : (mu_Color){186, 196, 212, 255};
        f32 ry = (f32)(body_y + row * TM_DIFF_TIP_ROW_PITCH + text_y_off);
        app_text(app, (f32)(tx + 10), ry, body_clip, fg, UI_MONO, "%s", entry->lines[row]);
    }
}

#endif /* MANAGERC_TREEMAP_DIFF_TIP_H */
