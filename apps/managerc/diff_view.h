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
    const ProjectView *view;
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
    int first_row;
    int row_count;
    f32 cell;
} DiffDrawContext;

static DiffLineIndex g_diff_idx;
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

static void diff_init_colors(void) {
    if (g_diff_palettes_ready) return;
    g_diff_palettes_ready = 1;
    g_diff_bg_add   = oklch_to_srgb(0.24f, 0.044f, tm_deg_to_rad(152.0f), 255);
    g_diff_bg_del   = oklch_to_srgb(0.24f, 0.052f, tm_deg_to_rad(26.0f), 255);
    g_diff_bg_hunk  = oklch_to_srgb(0.24f, 0.038f, tm_deg_to_rad(242.0f), 255);
    g_diff_bg_hdr   = (DrawColor){28, 33, 42, 255};
    g_diff_bar_add  = oklch_to_srgb(0.56f, 0.135f, tm_deg_to_rad(152.0f), 255);
    g_diff_bar_del  = oklch_to_srgb(0.56f, 0.160f, tm_deg_to_rad(26.0f), 255);
    g_diff_bar_hunk = oklch_to_srgb(0.56f, 0.120f, tm_deg_to_rad(242.0f), 255);
    g_diff_fg_add   = (DrawColor){166, 232, 184, 255};
    g_diff_fg_del   = (DrawColor){246, 174, 170, 255};
    g_diff_fg_hunk  = (DrawColor){152, 198, 248, 255};
}

static void diff_rebuild_index(const ProjectView *view) {
    if (!view || view->diff_length == 0) {
        g_diff_idx.view = view;
        g_diff_idx.revision = view ? view->diff_revision : 0;
        g_diff_idx.line_count = 0;
        g_diff_idx.added_lines = 0;
        g_diff_idx.removed_lines = 0;
        g_diff_idx.hunk_count = 0;
        return;
    }
    if (g_diff_idx.view == view && g_diff_idx.revision == view->diff_revision) return;

    prof_begin("diff_index");
    g_diff_idx.view = view;
    g_diff_idx.revision = view->diff_revision;
    g_diff_idx.line_count = fastc_index_lines(view->diff_text, (i32)view->diff_length,
                                              g_diff_idx.line_off, g_diff_idx.line_cols,
                                              g_diff_idx.line_ascii, DIFF_MAX_LINES,
                                              &g_diff_idx.capped);
    g_diff_idx.added_lines = 0;
    g_diff_idx.removed_lines = 0;
    g_diff_idx.hunk_count = 0;

    for (int index = 0; index < g_diff_idx.line_count; ++index) {
        int start = g_diff_idx.line_off[index];
        int end = g_diff_idx.line_off[index + 1];
        int len = end - start;
        const char *line = view->diff_text + start;
        u8 kind = 0;
        if (len >= 2 && line[0] == '@' && line[1] == '@') {
            kind = 3;
            if (g_diff_idx.hunk_count < DIFF_MAX_HUNKS) {
                g_diff_idx.hunk_lines[g_diff_idx.hunk_count++] = index;
            }
        } else if ((len >= 4 && line[0] == 'd' && line[1] == 'i' && line[2] == 'f' && line[3] == 'f') ||
                   (len >= 3 && ((line[0] == '+' && line[1] == '+' && line[2] == '+') ||
                                 (line[0] == '-' && line[1] == '-' && line[2] == '-'))) ||
                   (len >= 5 && line[0] == 'i' && line[1] == 'n' && line[2] == 'd' && line[3] == 'e' && line[4] == 'x') ||
                   (len >= 8 && line[0] == 'n' && line[1] == 'e' && line[2] == 'w' && line[3] == ' ')) {
            kind = 4;
        } else if (len >= 1 && line[0] == '+') {
            kind = 1;
            g_diff_idx.added_lines++;
        } else if (len >= 1 && line[0] == '-') {
            kind = 2;
            g_diff_idx.removed_lines++;
        }
        g_diff_idx.line_kind[index] = kind;
    }
    prof_end();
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
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, SUNKEN_BG);

    if (ctx->row_count <= 0) {
        const char *message = "No uncommitted changes";
        if (!view->git_available && !view->git_scanning) message = "Not a Git repository";
        else if (view->diff_scanning) message = "Loading diff\xe2\x80\xa6";
        else if (*view->diff_target) message = "No uncommitted changes in selected file (switch to All changes)";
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
        app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)gutter_w, (f32)bounds.h, (DrawColor){19, 23, 30, 255});
        app_rect(app, (f32)(bounds.x + gutter_w - 1), (f32)bounds.y, 1.0f, (f32)bounds.h, (DrawColor){38, 45, 56, 255});
    }

    /* Pass 1: tinted row backgrounds and left accent stripes. */
    for (int row = first; row < last; ++row) {
        u8 kind = g_diff_idx.line_kind[row];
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

        int start = g_diff_idx.line_off[row];
        int end = g_diff_idx.line_off[row + 1];
        while (end > start && (view->diff_text[end - 1] == '\n' || view->diff_text[end - 1] == '\r')) end--;
        int raw_len = end - start;
        if (raw_len <= 0) continue;

        char expanded[256];
        int out_len = 0;
        for (int index = 0; index < raw_len && out_len < max_chars && out_len < (int)sizeof(expanded) - 1; ++index) {
            unsigned char byte = (unsigned char)view->diff_text[start + index];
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

        u8 kind = g_diff_idx.line_kind[row];
        DrawColor fg = kind == 1 ? g_diff_fg_add
                    : kind == 2 ? g_diff_fg_del
                    : kind == 3 ? g_diff_fg_hunk
                    : kind == 4 ? LIGHT_FG
                    : (DrawColor){194, 204, 218, 255};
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

static void diff_jump_hunk(AppState *state, int pane_index, int direction) {
    if (g_diff_idx.hunk_count <= 0) return;
    int current_row = state->pane_scroll[pane_index];
    if (direction < 0) {
        int target = g_diff_idx.hunk_lines[0];
        for (int index = g_diff_idx.hunk_count - 1; index >= 0; --index) {
            if (g_diff_idx.hunk_lines[index] < current_row) {
                target = g_diff_idx.hunk_lines[index];
                break;
            }
        }
        state->pane_scroll[pane_index] = target;
    } else {
        int target = g_diff_idx.hunk_lines[g_diff_idx.hunk_count - 1];
        for (int index = 0; index < g_diff_idx.hunk_count; ++index) {
            if (g_diff_idx.hunk_lines[index] > current_row) {
                target = g_diff_idx.hunk_lines[index];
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
    diff_rebuild_index(view);

    /* Ensure the Host diff matches our chosen scope if empty/stale. */
    if (!locked && view->git_available && !view->diff_scanning) {
        if (state->diff_all_files && *view->diff_target) {
            if (api->request) api->request("diff");
        } else if (!state->diff_all_files && *view->selected &&
                   !cstr_match(view->diff_target, view->selected)) {
            send_path(api, "diff ", str8_cstring(view->selected));
        }
    }

    int can_back = nav_can_back(state);
    int can_fwd = nav_can_forward(state);
    int want_nav = can_back || can_fwd;
    int nav_w = want_nav ? 56 : 0;
    int inline_splits = pane_show_inline_splits(width);
    int budget_no_ov = pane_middle_budget(state, width, 0);
    int scope_w = 98;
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
        style(b_btn, 24, 24, 0, EDGE_BG);
        b_btn->flags |= UI_RAISED;
        b_btn->icon = UI_ICON_CHEVRON_LEFT;
        b_btn->color = can_back ? LIGHT_FG : DIM_FG;
        b_btn->tooltip = can_back ? "Back to previous location\nAlt+Left or Mouse Back"
                                  : "No previous location";
        if (locked || !can_back) b_btn->flags |= UI_DISABLED;
        if (ui_clicked(app, b_btn)) nav_step(app, state, api, -1);

        pane_make_key(key, pane_index, "nav_fwd");
        UIWidget *f_btn = ui_button(app, key, "");
        style(f_btn, 24, 24, 0, EDGE_BG);
        f_btn->flags |= UI_RAISED;
        f_btn->icon = UI_ICON_CHEVRON_RIGHT;
        f_btn->color = can_fwd ? LIGHT_FG : DIM_FG;
        f_btn->tooltip = can_fwd ? "Forward to next location\nAlt+Right or Mouse Forward"
                                 : "No forward location";
        if (locked || !can_fwd) f_btn->flags |= UI_DISABLED;
        if (ui_clicked(app, f_btn)) nav_step(app, state, api, +1);
    }
    if (show_scope) {
        pane_make_key(key, pane_index, "diff_scope");
        UIWidget *scope_btn = ui_button(app, key, state->diff_all_files ? "All changes" : "Selected file");
        style(scope_btn, scope_w, 24, 6, state->diff_all_files ? ACTIVE_BG : EDGE_BG);
        scope_btn->flags |= UI_RAISED;
        if (state->diff_all_files) scope_btn->border = (DrawColor){84, 142, 216, 255};
        scope_btn->tooltip = state->diff_all_files
            ? "Showing all uncommitted repository changes\nClick to show only the selected file"
            : "Showing diff for the selected file\nClick to show all repository changes";
        if (locked) scope_btn->flags |= UI_DISABLED;
        if (ui_clicked(app, scope_btn)) diff_toggle_scope(app, state, api, pane_index);
    }

    if (show_stats) {
        pane_make_key(key, pane_index, "diff_stats");
        UIWidget *stats = ui_label(app, key, " +%d  -%d  \xc2\xb7  %d hunks%s",
                                   g_diff_idx.added_lines, g_diff_idx.removed_lines,
                                   g_diff_idx.hunk_count,
                                   view->diff_truncated ? " [128K cap]" : "");
        style(stats, 0, 24, 4, CHROME_BG);
        stats->flags &= ~(u32)UI_DRAW_BACKGROUND;
        stats->flags |= UI_ELLIPSIS;
        stats->color = MUTED_FG;
        ui_tooltip(app, stats, "+%d added, -%d removed across %d hunks",
                   g_diff_idx.added_lines, g_diff_idx.removed_lines, g_diff_idx.hunk_count);
    } else {
        pane_make_key(key, pane_index, "diff_sp");
        UIWidget *sp = ui_label(app, key, "");
        sp->width = ui_fill();
    }

    int has_hunks = g_diff_idx.hunk_count > 0;
    if (show_hunks) {
        pane_make_key(key, pane_index, "hunk_prev");
        UIWidget *prev_btn = ui_button(app, key, "\xe2\x80\xb9 Hunk");
        style(prev_btn, 58, 24, 5, EDGE_BG);
        prev_btn->flags |= UI_RAISED;
        prev_btn->color = has_hunks ? LIGHT_FG : DIM_FG;
        prev_btn->tooltip = has_hunks ? "Jump to previous diff hunk" : "No diff hunks available";
        if (locked || !has_hunks) prev_btn->flags |= UI_DISABLED;
        if (ui_clicked(app, prev_btn)) diff_jump_hunk(state, pane_index, -1);

        pane_make_key(key, pane_index, "hunk_next");
        UIWidget *next_btn = ui_button(app, key, "Hunk \xe2\x80\xba");
        style(next_btn, 58, 24, 5, EDGE_BG);
        next_btn->flags |= UI_RAISED;
        next_btn->color = has_hunks ? LIGHT_FG : DIM_FG;
        next_btn->tooltip = has_hunks ? "Jump to next diff hunk" : "No diff hunks available";
        if (locked || !has_hunks) next_btn->flags |= UI_DISABLED;
        if (ui_clicked(app, next_btn)) diff_jump_hunk(state, pane_index, +1);
    }

    PaneHeaderAction header_action = pane_header_end(app, state, pane_index, width, locked, has_view_overflow);

    if (header_action.overflow_open) {
        int ov_items = (!show_scope ? 1 : 0) + (!show_hunks ? 2 : 0) + (!header_action.inline_splits ? 2 : 0);
        if (ov_items < 1) ov_items = 1;
        PaneOverflowMenu ov = pane_overflow_begin(app, pane_index, pane_x, pane_y, width, ov_items);
        if (!show_scope) {
            if (pane_overflow_item(app, &ov, "ov_scope",
                                   state->diff_all_files ? "Scope: Selected file" : "Scope: All changes",
                                   state->diff_all_files, 0)) {
                diff_toggle_scope(app, state, api, pane_index);
            }
        }
        if (!show_hunks) {
            if (pane_overflow_item(app, &ov, "ov_hunk_prev", "\xe2\x80\xb9  Previous hunk", 0, !has_hunks))
                diff_jump_hunk(state, pane_index, -1);
            if (pane_overflow_item(app, &ov, "ov_hunk_next", "\xe2\x80\xba  Next hunk", 0, !has_hunks))
                diff_jump_hunk(state, pane_index, +1);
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
            int active_chip = !state->diff_all_files && cstr_match(view->diff_target, relpath);

            char ckey[64];
            StrBuf cb = sb_from_buf(ckey, sizeof(ckey));
            sb_char(&cb, 'p');
            sb_u64(&cb, (u64)(u32)pane_index);
            sb_cstr(&cb, "_df_");
            sb_u64(&cb, (u64)(u32)node_index);

            UIWidget *chip = ui_button(app, ckey, "%s", name);
            chip->width = ui_text_size();
            chip->height = ui_px(22);
            chip->padding = 6;
            chip->flags |= UI_RAISED | UI_ELLIPSIS;
            chip->background = active_chip ? ACTIVE_BG : EDGE_BG;
            unsigned char st_code = view->tree[node_index].git_status;
            chip->color = active_chip ? (DrawColor){244, 248, 255, 255}
                        : st_code == PROJECT_GIT_ADDED ? (DrawColor){146, 224, 168, 255}
                        : st_code == PROJECT_GIT_UNTRACKED ? (DrawColor){142, 196, 248, 255}
                        : (DrawColor){242, 200, 132, 255};
            ui_tooltip(app, chip, "%s (%s)\nClick to inspect file diff", relpath, git_status_label(st_code));
            if (locked) chip->flags |= UI_DISABLED;
            if (ui_clicked(app, chip)) {
                state->diff_all_files = 0;
                state->pane_scroll[pane_index] = 0;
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
    int max_scroll = Max(0, g_diff_idx.line_count - visible_rows);
    if (!locked && hovered && app->input.wheel_y != 0.0f) {
        state->pane_scroll[pane_index] -= (int)(app->input.wheel_y * 4.0f);
    }
    state->pane_scroll[pane_index] = Clamp(0, state->pane_scroll[pane_index], max_scroll);

    int total_px = g_diff_idx.line_count * DIFF_ROW_PITCH;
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
        .first_row = state->pane_scroll[pane_index],
        .row_count = g_diff_idx.line_count,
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
