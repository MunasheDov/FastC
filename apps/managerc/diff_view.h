#ifndef MANAGERC_DIFF_VIEW_H
#define MANAGERC_DIFF_VIEW_H

#include "fastc_text.h"

enum {
    DIFF_MAX_LINES = 16384,
    DIFF_MAX_HUNKS = 512,
    DIFF_ROW_PITCH = 20,
};

typedef struct {
    u64 revision;
    const char *text;
    int length;
    int line_count;
    int capped;
    int added_lines;
    int removed_lines;
    int hunk_count;
    int hunk_lines[DIFF_MAX_HUNKS];
    int line_off[DIFF_MAX_LINES + 1];
    int line_cols[DIFF_MAX_LINES];
    u8 line_ascii[DIFF_MAX_LINES];
    u8 line_kind[DIFF_MAX_LINES]; /* 0=context, 1=add, 2=del, 3=hunk, 4=header */
} DiffLineIndex;

typedef struct {
    const ProjectView *view;
    const DiffLineIndex *idx;
    const char *diff_text;
    const char *diff_target;
    int first_row;
    int row_count;
    f32 cell;
} DiffDrawContext;

static DiffLineIndex g_diff_slots[DIFF_CACHE_SLOTS];
static u32 g_diff_slot_lru[DIFF_CACHE_SLOTS];
static u32 g_diff_slot_clock;
static int g_diff_palettes_ready;
static DrawColor g_diff_bg_add;
static DrawColor g_diff_bg_del;
static DrawColor g_diff_bg_hunk;
static DrawColor g_diff_bg_hdr;
static DrawColor g_diff_bar_add;
static DrawColor g_diff_bar_del;
static DrawColor g_diff_bar_hunk;
static DrawColor g_diff_fg_add;
static DrawColor g_diff_fg_del;
static DrawColor g_diff_fg_hunk;

static i32 g_diff_palette_theme = -1;

static void diff_init_colors(void) {
    i32 tid = (i32)ui_theme_active_id();
    if (g_diff_palettes_ready && g_diff_palette_theme == tid) return;
    g_diff_palettes_ready = 1;
    g_diff_palette_theme = tid;
    const UITheme *t = ui_theme();
    if (t->is_light) {
        g_diff_bg_add   = oklch_to_srgb(0.93f, 0.036f, tm_deg_to_rad(152.0f), 255);
        g_diff_bg_del   = oklch_to_srgb(0.93f, 0.040f, tm_deg_to_rad(26.0f), 255);
        g_diff_bg_hunk  = oklch_to_srgb(0.92f, 0.030f, tm_deg_to_rad(242.0f), 255);
        g_diff_bg_hdr   = t->chrome_bg;
        g_diff_bar_add  = t->ok;
        g_diff_bar_del  = t->err;
        g_diff_bar_hunk = t->focus_border;
        g_diff_fg_add   = t->ok;
        g_diff_fg_del   = t->err;
        g_diff_fg_hunk  = t->focus_border;
    } else {
        g_diff_bg_add   = oklch_to_srgb(0.24f, 0.044f, tm_deg_to_rad(152.0f), 255);
        g_diff_bg_del   = oklch_to_srgb(0.24f, 0.052f, tm_deg_to_rad(26.0f), 255);
        g_diff_bg_hunk  = oklch_to_srgb(0.24f, 0.038f, tm_deg_to_rad(242.0f), 255);
        g_diff_bg_hdr   = t->chrome_bg;
        g_diff_bar_add  = oklch_to_srgb(0.56f, 0.135f, tm_deg_to_rad(152.0f), 255);
        g_diff_bar_del  = oklch_to_srgb(0.56f, 0.160f, tm_deg_to_rad(26.0f), 255);
        g_diff_bar_hunk = oklch_to_srgb(0.56f, 0.120f, tm_deg_to_rad(242.0f), 255);
        g_diff_fg_add   = t->ok;
        g_diff_fg_del   = t->err;
        g_diff_fg_hunk  = t->focus_border;
    }
}

static DiffLineIndex *diff_rebuild_index_buf(const char *diff_text, int diff_len, u64 rev) {
    int match = -1;
    for (int i = 0; i < DIFF_CACHE_SLOTS; ++i) {
        if (g_diff_slots[i].text == diff_text && g_diff_slots[i].revision == rev &&
            g_diff_slots[i].length == diff_len) {
            match = i;
            break;
        }
    }
    if (match >= 0) {
        g_diff_slot_lru[match] = ++g_diff_slot_clock;
        return &g_diff_slots[match];
    }
    u32 best = 0xffffffffu;
    match = 0;
    for (int i = 0; i < DIFF_CACHE_SLOTS; ++i) {
        if (!g_diff_slots[i].text) {
            match = i;
            break;
        }
        if (g_diff_slot_lru[i] < best) {
            best = g_diff_slot_lru[i];
            match = i;
        }
    }
    g_diff_slot_lru[match] = ++g_diff_slot_clock;
    DiffLineIndex *idx = &g_diff_slots[match];

    if (!diff_text || diff_len <= 0) {
        idx->text = diff_text;
        idx->revision = rev;
        idx->length = 0;
        idx->line_count = 0;
        idx->added_lines = 0;
        idx->removed_lines = 0;
        idx->hunk_count = 0;
        return idx;
    }

    prof_begin("diff_index");
    idx->text = diff_text;
    idx->revision = rev;
    idx->length = diff_len;
    idx->line_count = fastc_index_lines(diff_text, (i32)diff_len,
                                        idx->line_off, idx->line_cols,
                                        idx->line_ascii, DIFF_MAX_LINES,
                                        &idx->capped);
    idx->added_lines = 0;
    idx->removed_lines = 0;
    idx->hunk_count = 0;

    for (int index = 0; index < idx->line_count; ++index) {
        int start = idx->line_off[index];
        int end = idx->line_off[index + 1];
        int len = end - start;
        const char *line = diff_text + start;
        u8 kind = 0;
        if (len >= 2 && line[0] == '@' && line[1] == '@') {
            kind = 3;
            if (idx->hunk_count < DIFF_MAX_HUNKS) {
                idx->hunk_lines[idx->hunk_count++] = index;
            }
        } else if ((len >= 4 && line[0] == 'd' && line[1] == 'i' && line[2] == 'f' && line[3] == 'f') ||
                   (len >= 3 && ((line[0] == '+' && line[1] == '+' && line[2] == '+') ||
                                 (line[0] == '-' && line[1] == '-' && line[2] == '-'))) ||
                   (len >= 5 && line[0] == 'i' && line[1] == 'n' && line[2] == 'd' && line[3] == 'e' && line[4] == 'x') ||
                   (len >= 8 && line[0] == 'n' && line[1] == 'e' && line[2] == 'w' && line[3] == ' ')) {
            kind = 4;
        } else if (len >= 1 && line[0] == '+') {
            kind = 1;
            idx->added_lines++;
        } else if (len >= 1 && line[0] == '-') {
            kind = 2;
            idx->removed_lines++;
        }
        idx->line_kind[index] = kind;
    }
    prof_end();
    return idx;
}

static void diff_custom_draw(App *app, DrawRect bounds, void *data) {
    prof_begin("diff_custom_draw");
    diff_init_colors();
    const DiffDrawContext *ctx = (const DiffDrawContext *)data;
    if (!ctx || !ctx->view || bounds.w <= 0 || bounds.h <= 0) {
        prof_end();
        return;
    }

    const ProjectView *view = ctx->view;
    const DiffLineIndex *didx = ctx->idx;
    const char *dtext = ctx->diff_text ? ctx->diff_text : "";
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, SUNKEN_BG);

    if (ctx->row_count <= 0 || !didx) {
        const char *message = "No uncommitted changes";
        if (!view->git_available && !view->git_scanning) message = "Not a Git repository";
        else if (view->diff_scanning) message = "Loading diff\xe2\x80\xa6";
        else if (ctx->diff_target && *ctx->diff_target) message = "No uncommitted changes in selected file (check All files)";
        app_text(app, (f32)(bounds.x + 14), (f32)(bounds.y + 14), bounds, MUTED_FG, 0, "%s", message);
        prof_end();
        return;
    }

    int visible = Min(96, (bounds.h + DIFF_ROW_PITCH - 1) / DIFF_ROW_PITCH);
    int first = Clamp(0, ctx->first_row, Max(0, ctx->row_count - 1));
    int last = Min(ctx->row_count, first + visible);
    int max_visible_line = Max(1, last);
    int digits = 1;
    for (int value = max_visible_line; value >= 10; value /= 10) ++digits;
    int cell_px = Max(6, (int)(ctx->cell + 0.99f));
    int gutter_pad_left = 6;
    int gutter_pad_right = 8;
    int gutter_w = gutter_pad_left + digits * cell_px + gutter_pad_right;
    int text_pad_left = 14;
    if (bounds.w < gutter_w + text_pad_left + 48) {
        gutter_w = 0;
        text_pad_left = 8;
    }
    int text_y_off = Max(0, (DIFF_ROW_PITCH - (int)app->text.size) / 2);
    DrawRect no_clip = draw_rect(0, 0, 0, 0);

    if (gutter_w > 0) {
        const UITheme *t = ui_theme();
        app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)gutter_w, (f32)bounds.h, t->panel_bg);
        app_rect(app, (f32)(bounds.x + gutter_w - 1), (f32)bounds.y, 1.0f, (f32)bounds.h, t->seam);
    }

    /* Pass 1: tinted row backgrounds and left accent stripes. */
    for (int row = first; row < last; ++row) {
        u8 kind = didx->line_kind[row];
        if (kind == 0) continue;
        f32 ry = (f32)(bounds.y + (row - first) * DIFF_ROW_PITCH);
        DrawColor bg = kind == 1 ? g_diff_bg_add
                    : kind == 2 ? g_diff_bg_del
                    : kind == 3 ? g_diff_bg_hunk
                    : g_diff_bg_hdr;
        app_rect(app, (f32)(bounds.x + gutter_w), ry, (f32)Max(0, bounds.w - gutter_w), (f32)DIFF_ROW_PITCH, bg);
        if (kind == 1 || kind == 2 || kind == 3) {
            DrawColor bar = kind == 1 ? g_diff_bar_add : (kind == 2 ? g_diff_bar_del : g_diff_bar_hunk);
            app_rect(app, (f32)(bounds.x + gutter_w), ry, 3.0f, (f32)DIFF_ROW_PITCH, bar);
        }
    }

    /* Pass 2: line indices and monospace diff lines under one shared clip. */
    f32 diff_text_w = (f32)(bounds.w - gutter_w - text_pad_left - 8);
    int max_chars = Clamp(8, (int)(diff_text_w / Max(4.0f, ctx->cell)) + 2, 240);
    for (int row = first; row < last; ++row) {
        f32 ry = (f32)(bounds.y + (row - first) * DIFF_ROW_PITCH + text_y_off);
        if (gutter_w > 0) {
            app_text(app, (f32)(bounds.x + gutter_pad_left), ry, no_clip, DIM_FG, UI_MONO, "%*d", digits, row + 1);
        }

        int start = didx->line_off[row];
        int end = didx->line_off[row + 1];
        while (end > start && (dtext[end - 1] == '\n' || dtext[end - 1] == '\r')) end--;
        int raw_len = end - start;
        if (raw_len <= 0) continue;

        char expanded[256];
        int out_len = 0;
        for (int index = 0; index < raw_len && out_len < max_chars && out_len < (int)sizeof(expanded) - 1; ++index) {
            unsigned char byte = (unsigned char)dtext[start + index];
            if (byte == '\t') {
                int spaces = 4 - (out_len % 4);
                while (spaces-- > 0 && out_len < max_chars && out_len < (int)sizeof(expanded) - 1)
                    expanded[out_len++] = ' ';
            } else if (byte < 32 || byte == 127) {
                expanded[out_len++] = ' ';
            } else {
                expanded[out_len++] = (char)byte;
            }
        }
        expanded[out_len] = '\0';

        u8 kind = didx->line_kind[row];
        DrawColor fg = kind == 1 ? g_diff_fg_add
                    : kind == 2 ? g_diff_fg_del
                    : kind == 3 ? g_diff_fg_hunk
                    : kind == 4 ? LIGHT_FG
                    : MUTED_FG;
        app_text(app, (f32)(bounds.x + gutter_w + text_pad_left), ry, no_clip, fg, UI_MONO, "%s", expanded);
    }
    prof_end();
}

static void diff_toggle_scope(App *app, AppState *state, const ProjectAPI *api, int pane_index) {
    const ProjectView *view = api->view;
    undo_push(app, &state->diff_all_files, sizeof(state->diff_all_files));
    state->diff_all_files = !state->diff_all_files;
    state->pane_scroll[pane_index] = 0;
    undo_commit(app);
    if (state->diff_all_files) {
        if (api->request) api->request("diff");
    } else if (*view->selected) {
        send_path(api, "diff ", str8_cstring(view->selected));
    }
}

static void diff_jump_hunk(AppState *state, const DiffLineIndex *didx, int pane_index, int direction) {
    if (!didx || didx->hunk_count <= 0) return;
    int current_row = state->pane_scroll[pane_index];
    if (direction < 0) {
        int target = didx->hunk_lines[0];
        for (int index = didx->hunk_count - 1; index >= 0; --index) {
            if (didx->hunk_lines[index] < current_row) {
                target = didx->hunk_lines[index];
                break;
            }
        }
        state->pane_scroll[pane_index] = target;
    } else {
        int target = didx->hunk_lines[didx->hunk_count - 1];
        for (int index = 0; index < didx->hunk_count; ++index) {
            if (didx->hunk_lines[index] > current_row) {
                target = didx->hunk_lines[index];
                break;
            }
        }
        state->pane_scroll[pane_index] = target;
    }
}

static PaneHeaderAction diff_view_pane(App *app, AppState *state, const ProjectAPI *api,
                                       int pane_index, int pane_x, int pane_y,
                                       int width, int height, int hovered, int locked) {
    const ProjectView *view = api->view;

    /* Resolve this pane's desired diff target (tab-local file if set, else selected, or "" for All files). */
    char pane_rel[256];
    pane_rel[0] = '\0';
    int at = (pane_index >= 0 && pane_index < PANE_MAX) ? state->pane_active_tab[pane_index] : -1;
    if (!state->diff_all_files && at >= 0 && at < TAB_MAX && state->tab_pane[at] == pane_index) {
        int tnode = tab_resolve_node(view, state, at);
        if (tnode > 0 && tnode < view->tree_count && !view->tree[tnode].is_dir) {
            tm_relpath(view, tnode, pane_rel, (i32)sizeof pane_rel);
        }
    }
    const char *want_target = state->diff_all_files ? "" : (pane_rel[0] ? pane_rel : view->selected);
    const char *dtext = view->diff_text;
    int dlen = (int)view->diff_length;
    u64 drev = view->diff_revision;
    int dtrunc = view->diff_truncated;

    if (!cstr_match(view->diff_target, want_target)) {
        const DiffCacheSlot *cached = diff_cache_find(want_target);
        if (cached) {
            dtext = cached->text;
            dlen = (int)cached->length;
            drev = cached->diff_revision;
            dtrunc = cached->truncated;
        } else if (!locked && view->git_available && !view->diff_scanning) {
            diff_cache_request_if_missing(api, want_target);
        }
    }
    DiffLineIndex *didx = diff_rebuild_index_buf(dtext, dlen, drev);

    int can_back = nav_can_back(state);
    int can_fwd = nav_can_forward(state);
    int want_nav = can_back || can_fwd;
    int nav_w = want_nav ? 56 : 0;
    int inline_splits = pane_show_inline_splits(state, pane_index, width);
    int budget_no_ov = pane_middle_budget(state, width, 0);
    int scope_w = 82;
    int hunks_w = 58 + 4 + 58;
    int all_req_w = nav_w + scope_w + 4 + hunks_w + 8;
    int has_view_overflow = 0;
    int show_nav = 0;
    int show_scope = 0;
    int show_hunks = 0;
    int show_stats = 0;

    if (inline_splits && budget_no_ov >= all_req_w) {
        show_nav = want_nav;
        show_scope = 1;
        show_hunks = 1;
        show_stats = (budget_no_ov - all_req_w) >= 90;
    } else {
        has_view_overflow = 1;
        int avail = pane_middle_budget(state, width, 1);
        int used = 0;
        if (want_nav && used + nav_w <= avail) {
            show_nav = 1;
            used += nav_w;
        }
        if (used + scope_w <= avail) {
            show_scope = 1;
            used += scope_w + 4;
        }
        if (used + hunks_w <= avail) {
            show_hunks = 1;
            used += hunks_w + 4;
        }
        show_stats = (avail - used) >= 90;
    }

    /* 1. Unified 32px pane header: View switcher + Nav + Scope toggle + Stats + Hunk nav + Overflow/Split/Close. */
    pane_header_begin(app, state, pane_index, width, locked);

    char key[64];
    if (show_nav) {
        pane_make_key(key, pane_index, "nav_back");
        UIWidget *b_btn = ui_button(app, key, "");
        b_btn->icon = UI_ICON_CHEVRON_LEFT;
        b_btn->tooltip = can_back ? "Back to previous location\nAlt+Left or Mouse Back"
                                  : "No previous location";
        if (btn_quiet(app, b_btn, 24, 0, locked || !can_back)) nav_step(app, state, api, -1);

        pane_make_key(key, pane_index, "nav_fwd");
        UIWidget *f_btn = ui_button(app, key, "");
        f_btn->icon = UI_ICON_CHEVRON_RIGHT;
        f_btn->tooltip = can_fwd ? "Forward to next location\nAlt+Right or Mouse Forward"
                                 : "No forward location";
        if (btn_quiet(app, f_btn, 24, 0, locked || !can_fwd)) nav_step(app, state, api, +1);
    }
    if (show_scope) {
        pane_make_key(key, pane_index, "diff_scope");
        UIWidget *scope_btn = ui_button(app, key, "All files");
        scope_btn->tooltip = state->diff_all_files
            ? "Showing all uncommitted repository changes\nUncheck to show only the selected file"
            : "Showing diff for the selected file\nCheck to show all repository changes";
        if (checkbox_btn(app, scope_btn, scope_w, state->diff_all_files, locked)) {
            diff_toggle_scope(app, state, api, pane_index);
        }
    }

    if (show_stats) {
        pane_make_key(key, pane_index, "diff_stats");
        UIWidget *stats = ui_label(app, key, " +%d  -%d  \xc2\xb7  %d hunks%s",
                                   didx->added_lines, didx->removed_lines,
                                   didx->hunk_count,
                                   dtrunc ? " [128K cap]" : "");
        style(stats, 0, 24, 4, CHROME_BG);
        stats->flags &= ~(u32)UI_DRAW_BACKGROUND;
        stats->flags |= UI_ELLIPSIS;
        stats->color = MUTED_FG;
        ui_tooltip(app, stats, "+%d added, -%d removed across %d hunks",
                   didx->added_lines, didx->removed_lines, didx->hunk_count);
    } else {
        pane_make_key(key, pane_index, "diff_sp");
        UIWidget *sp = ui_label(app, key, "");
        sp->width = ui_fill();
    }

    int has_hunks = didx->hunk_count > 0;
    if (show_hunks) {
        pane_make_key(key, pane_index, "hunk_prev");
        UIWidget *prev_btn = ui_button(app, key, "\xe2\x80\xb9 Hunk");
        prev_btn->tooltip = has_hunks ? "Jump to previous diff hunk" : "No diff hunks available";
        if (btn_quiet(app, prev_btn, 58, 0, locked || !has_hunks)) diff_jump_hunk(state, didx, pane_index, -1);

        pane_make_key(key, pane_index, "hunk_next");
        UIWidget *next_btn = ui_button(app, key, "Hunk \xe2\x80\xba");
        next_btn->tooltip = has_hunks ? "Jump to next diff hunk" : "No diff hunks available";
        if (btn_quiet(app, next_btn, 58, 0, locked || !has_hunks)) diff_jump_hunk(state, didx, pane_index, +1);
    }

    PaneHeaderAction header_action = pane_header_end(app, state, pane_index, width, locked, has_view_overflow);

    if (header_action.overflow_open) {
        int ov_items = (!show_scope ? 1 : 0) + (!show_hunks ? 2 : 0);
        PaneOverflowMenu ov = pane_overflow_begin(app, state, pane_index, pane_x, pane_y, width, ov_items);
        if (!show_scope) {
            if (pane_overflow_item(app, &ov, "ov_scope",
                                   state->diff_all_files ? "Scope: Selected file" : "Scope: All changes",
                                   state->diff_all_files, 0)) {
                diff_toggle_scope(app, state, api, pane_index);
            }
        }
        if (!show_hunks) {
            if (pane_overflow_item(app, &ov, "ov_hunk_prev", "\xe2\x80\xb9  Previous hunk", 0, !has_hunks))
                diff_jump_hunk(state, didx, pane_index, -1);
            if (pane_overflow_item(app, &ov, "ov_hunk_next", "\xe2\x80\xba  Next hunk", 0, !has_hunks))
                diff_jump_hunk(state, didx, pane_index, +1);
        }
        pane_overflow_end(app, state, &ov, &header_action);
    }

    /* 2. Dirty file quick-switcher strip (only shown when dirty files exist). */
    int dirty_nodes[8];
    int dirty_count = 0;
    if (view->git_available) {
        for (int index = 1; index < view->tree_count && dirty_count < 8; ++index) {
            if (!view->tree[index].is_dir && view->tree[index].git_status != PROJECT_GIT_NONE) {
                dirty_nodes[dirty_count++] = index;
            }
        }
    }
    int strip_h = dirty_count > 0 ? 28 : 0;
    if (dirty_count > 0) {
        pane_make_key(key, pane_index, "diff_files");
        band(app, key, strip_h, 3);
        for (int index = 0; index < dirty_count; ++index) {
            int node_index = dirty_nodes[index];
            const char *name = tm_node_name(view, node_index);
            char relpath[1024];
            tm_relpath(view, node_index, relpath, sizeof(relpath));
            int active_chip = !state->diff_all_files && cstr_match(want_target, relpath);

            char ckey[64];
            StrBuf cb = sb_from_buf(ckey, sizeof(ckey));
            sb_char(&cb, 'p');
            sb_u64(&cb, (u64)(u32)pane_index);
            sb_cstr(&cb, "_df_");
            sb_u64(&cb, (u64)(u32)node_index);

            UIWidget *chip = ui_button(app, ckey, "%s", name);
            ui_apply_role(chip, active_chip ? UI_ROLE_SECONDARY : UI_ROLE_QUIET);
            chip->width = ui_text_size();
            chip->height = ui_px(22);
            chip->pad_x = 6.0f;
            chip->pad_y = 2.0f;
            chip->flags |= UI_ELLIPSIS;
            unsigned char st_code = view->tree[node_index].git_status;
            const UITheme *t = ui_theme();
            chip->color = active_chip ? t->text
                        : st_code == PROJECT_GIT_ADDED ? t->ok
                        : st_code == PROJECT_GIT_UNTRACKED ? t->focus_border
                        : t->warn;
            ui_tooltip(app, chip, "%s (%s)\nClick to inspect file diff", relpath, git_status_label(st_code));
            if (locked) chip->flags |= UI_DISABLED;
            if (ui_clicked(app, chip)) {
                state->diff_all_files = 0;
                state->pane_scroll[pane_index] = 0;
                if (at >= 0 && at < TAB_MAX && state->tab_pane[at] == pane_index) {
                    state->tab_node[at] = node_index;
                    state->tab_path_hash[at] = tm_hash_cstr(FNV1A_64_OFFSET, relpath);
                }
                send_path(api, "select ", str8_cstring(relpath));
                send_path(api, "diff ", str8_cstring(relpath));
            }
        }
        pane_make_key(key, pane_index, "diff_fsp");
        UIWidget *fsp = ui_label(app, key, "");
        fsp->width = ui_fill();
        ui_end(app);
    }

    /* 3. Virtualized unified diff canvas + scrollbar. */
    int viewport_h = Max(1, height - PANE_HEADER_HEIGHT - strip_h);
    int visible_rows = Max(1, viewport_h / DIFF_ROW_PITCH);
    int max_scroll = Max(0, didx->line_count - visible_rows);
    if (!locked && hovered && app->input.wheel_y != 0.0f) {
        state->pane_scroll[pane_index] -= (int)(app->input.wheel_y * 4.0f);
    }
    state->pane_scroll[pane_index] = Clamp(0, state->pane_scroll[pane_index], max_scroll);

    int total_px = didx->line_count * DIFF_ROW_PITCH;
    int limit = Max(0, total_px - viewport_h);
    int raw_thumb = limit ? (int)((f32)viewport_h * (f32)viewport_h / (f32)Max(1, total_px)) : viewport_h;
    int thumb_size = limit ? Min(viewport_h, Max(28, raw_thumb)) : viewport_h;
    int travel = viewport_h - thumb_size;
    int thumb_top = (limit && max_scroll > 0)
        ? (int)((f32)travel * (f32)state->pane_scroll[pane_index] / (f32)max_scroll + 0.5f)
        : 0;
    Thumb thumb = { thumb_top, thumb_size, 0 };

    DiffDrawContext draw_ctx = {
        .view = view,
        .idx = didx,
        .diff_text = dtext,
        .diff_target = want_target,
        .first_row = state->pane_scroll[pane_index],
        .row_count = didx->line_count,
        .cell = app->text.size * FONT_MONO_ADVANCE,
    };

    pane_make_key(key, pane_index, "diff_body");
    UIWidget *body = ui_row(app, key);
    style(body, 0, 0, 0, SUNKEN_BG);
    ui_begin(app, body);
    pane_make_key(key, pane_index, "diff_canvas");
    UIWidget *canvas = ui_column(app, key);
    canvas->width = canvas->height = ui_fill();
    ui_custom_draw(app, canvas, diff_custom_draw, &draw_ctx, sizeof(draw_ctx));
    scrollbar(app, thumb);
    ui_end(app);

    (void)pane_x;
    (void)pane_y;
    (void)width;
    return header_action;
}

#endif /* MANAGERC_DIFF_VIEW_H */
