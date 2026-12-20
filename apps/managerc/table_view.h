#ifndef MANAGERC_TABLE_VIEW_H
#define MANAGERC_TABLE_VIEW_H

#include "fastc_text.h"

enum {
    TABLE_COL_FILE = 0,
    TABLE_COL_LINES = 1,
    TABLE_COL_COMMITS = 2,
    TABLE_COL_FAN_IN = 3,
    TABLE_COL_FAN_OUT = 4,
    TABLE_COL_BYTES = 5,
    TABLE_COL_CODE = 6,
    TABLE_COL_STMTS = 7,
    TABLE_COL_STATUS = 8,
    TABLE_COL_REPEAT = 9,
    TABLE_COL_COUNT = 10,
    TABLE_ROW_PITCH = 22,
    TABLE_HEADER_H = 26,
};

static const char *const TABLE_COL_LABELS[TABLE_COL_COUNT] = {
    "File",
    "Lines",
    "Cmt",
    "In",
    "Out",
    "Bytes",
    "Code",
    "Stmts",
    "Git",
    "Repeat",
};

static const int TABLE_COL_WIDTHS[TABLE_COL_COUNT] = {
    0,  /* File fills remaining space */
    56,
    46,
    38,
    40,
    64,
    54,
    54,
    64,
    84,
};

typedef struct {
    u64 revision;
    int sort_col;
    int sort_desc;
    int row_count;
    unsigned max_sort_value;
    i32 rows[PROJECT_TREE_MAX];
    u32 sort_keys[PROJECT_TREE_MAX];
    i32 scratch_parents[PROJECT_TREE_MAX];
    u32 scratch_name_offsets[PROJECT_TREE_MAX];
    u16 scratch_name_lengths[PROJECT_TREE_MAX];
    u32 path_offset[PROJECT_TREE_MAX];
    u16 path_length[PROJECT_TREE_MAX];
    char path_pool[1024 * 1024];
    u64 path_revision;
    int path_count;
} MetricsTableCache;

typedef struct {
    const ProjectView *view;
    int first_row;
    int row_count;
    int sort_col;
    int hover_row;
    int selected_node;
    int file_col_w;
    int show_cols;
} TableDrawContext;

static MetricsTableCache g_table_cache;

static void table_ensure_paths(const ProjectView *view) {
    if (!view || view->tree_count <= 0) {
        g_table_cache.path_count = 0;
        return;
    }
    if (g_table_cache.path_revision == view->tree_revision &&
        g_table_cache.path_count == view->tree_count) {
        return;
    }
    int count = Min(view->tree_count, PROJECT_TREE_MAX);
    for (int index = 0; index < count; ++index) {
        g_table_cache.scratch_parents[index] = view->tree[index].parent;
        g_table_cache.scratch_name_offsets[index] = view->tree[index].name_off;
        g_table_cache.scratch_name_lengths[index] = view->tree[index].name_len;
    }
    g_table_cache.path_count = fastc_build_relpaths(
        g_table_cache.scratch_parents,
        g_table_cache.scratch_name_offsets,
        g_table_cache.scratch_name_lengths,
        view->tree_names,
        PROJECT_TREE_NAMES_MAX,
        count,
        g_table_cache.path_offset,
        g_table_cache.path_length,
        g_table_cache.path_pool,
        (u32)sizeof(g_table_cache.path_pool));
    g_table_cache.path_revision = view->tree_revision;
}

static unsigned table_node_sort_value(const ProjectTreeNode *node, int column) {
    switch (column) {
        case TABLE_COL_LINES:   return node->lines;
        case TABLE_COL_CODE:    return node->code_lines;
        case TABLE_COL_STMTS:   return node->statements;
        case TABLE_COL_BYTES:   return node->bytes;
        case TABLE_COL_COMMITS: return node->git_commits;
        case TABLE_COL_FAN_IN:  return node->fan_in;
        case TABLE_COL_FAN_OUT: return node->fan_out;
        case TABLE_COL_STATUS:  return node->git_status;
        case TABLE_COL_REPEAT:  return node->repeat_tokens;
        default:                return 0;
    }
}

/* Sort file rows via native -O2 hardened heapsort (zero recursion). */
static void table_rebuild(const ProjectView *view, int sort_col, int sort_desc) {
    if (!view || view->tree_count <= 1) {
        g_table_cache.row_count = 0;
        g_table_cache.max_sort_value = 0;
        return;
    }
    table_ensure_paths(view);
    if (g_table_cache.revision == view->tree_revision &&
        g_table_cache.sort_col == sort_col &&
        g_table_cache.sort_desc == sort_desc) {
        return;
    }

    prof_begin("table_sort");
    int count = 0;
    unsigned max_val = 0;
    int limit = Min(view->tree_count, g_table_cache.path_count);
    for (int index = 1; index < limit; ++index) {
        if (view->tree[index].is_dir) continue;
        g_table_cache.rows[count++] = index;
        if (sort_col != TABLE_COL_FILE) {
            unsigned value = table_node_sort_value(&view->tree[index], sort_col);
            g_table_cache.sort_keys[index] = value;
            if (value > max_val) max_val = value;
        }
    }

    if (sort_col == TABLE_COL_FILE) {
        fastc_sort_pool_strings(g_table_cache.rows, count, g_table_cache.path_pool,
                                g_table_cache.path_offset, g_table_cache.path_count, sort_desc);
    } else {
        fastc_sort_u32_pairs(g_table_cache.rows, g_table_cache.sort_keys, count, sort_desc);
    }

    g_table_cache.revision = view->tree_revision;
    g_table_cache.sort_col = sort_col;
    g_table_cache.sort_desc = sort_desc;
    g_table_cache.row_count = count;
    g_table_cache.max_sort_value = max_val;
    prof_end();
}

static void table_compute_columns(int content_width, int *out_file_w, int *out_show_cols) {
    int fixed = 0;
    int show = TABLE_COL_COUNT;
    for (int col = 1; col < TABLE_COL_COUNT; ++col) fixed += TABLE_COL_WIDTHS[col];
    while (show > 3 && content_width - fixed < 120) {
        show--;
        fixed -= TABLE_COL_WIDTHS[show];
    }
    *out_show_cols = show;
    *out_file_w = Max(80, content_width - fixed);
}

static void table_custom_draw(App *app, DrawRect bounds, void *data) {
    prof_begin("table_custom_draw");
    const TableDrawContext *ctx = (const TableDrawContext *)data;
    if (!ctx || !ctx->view || bounds.w <= 0 || bounds.h <= 0) {
        prof_end();
        return;
    }

    const ProjectView *view = ctx->view;
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, SUNKEN_BG);
    if (ctx->row_count <= 0) {
        app_text(app, (f32)(bounds.x + 14), (f32)(bounds.y + 14), bounds, MUTED_FG, 0, "No files in project");
        prof_end();
        return;
    }

    int visible = Min(96, (bounds.h + TABLE_ROW_PITCH - 1) / TABLE_ROW_PITCH);
    int first = Clamp(0, ctx->first_row, Max(0, ctx->row_count - 1));
    int last = Min(ctx->row_count, first + visible);
    int text_y_off = Max(0, (TABLE_ROW_PITCH - (int)app->text.size) / 2);
    const UITheme *t = ui_theme();
    DrawColor zebra_bg = t->panel_bg;
    DrawColor hover_bg = t->row_hover;
    DrawColor bar_col  = t->accent_subtle;

    int col_x[TABLE_COL_COUNT];
    int col_w[TABLE_COL_COUNT];
    col_x[0] = bounds.x;
    col_w[0] = ctx->file_col_w;
    for (int col = 1; col < ctx->show_cols; ++col) {
        col_x[col] = col_x[col - 1] + col_w[col - 1];
        col_w[col] = TABLE_COL_WIDTHS[col];
    }

    /* Pass 1: zebra striping, active sort column inline data bars, hover & selection fills. */
    for (int row = first; row < last; ++row) {
        int node_index = g_table_cache.rows[row];
        f32 ry = (f32)(bounds.y + (row - first) * TABLE_ROW_PITCH);
        if (node_index == ctx->selected_node) {
            app_rect(app, (f32)bounds.x, ry, (f32)bounds.w, (f32)TABLE_ROW_PITCH, ACTIVE_BG);
        } else if (row == ctx->hover_row) {
            app_rect(app, (f32)bounds.x, ry, (f32)bounds.w, (f32)TABLE_ROW_PITCH, hover_bg);
        } else if (row & 1) {
            app_rect(app, (f32)bounds.x, ry, (f32)bounds.w, (f32)TABLE_ROW_PITCH, zebra_bg);
        }

        /* Tufte proportional data bar inside the sorted numeric column. */
        if (ctx->sort_col >= TABLE_COL_LINES && ctx->sort_col < ctx->show_cols &&
            ctx->sort_col != TABLE_COL_STATUS && g_table_cache.max_sort_value > 0 &&
            node_index != ctx->selected_node) {
            unsigned val = table_node_sort_value(&view->tree[node_index], ctx->sort_col);
            if (val > 0) {
                f32 frac = (f32)val / (f32)g_table_cache.max_sort_value;
                f32 bw = Clamp(2.0f, frac * (f32)(col_w[ctx->sort_col] - 6), (f32)(col_w[ctx->sort_col] - 6));
                app_rect(app, (f32)(col_x[ctx->sort_col] + 3), ry + 3.0f, bw, (f32)(TABLE_ROW_PITCH - 6), bar_col);
            }
        }
    }

    /* Pass 2: file paths and tabular quantitative readouts. */
    for (int row = first; row < last; ++row) {
        int node_index = g_table_cache.rows[row];
        const ProjectTreeNode *node = &view->tree[node_index];
        f32 ry = (f32)(bounds.y + (row - first) * TABLE_ROW_PITCH + text_y_off);
        int selected = (node_index == ctx->selected_node);
        DrawColor fg = selected ? t->text_on_accent : t->text;
        DrawColor num_fg = selected ? t->text_on_accent : t->text_muted;

        const char *relpath = g_table_cache.path_pool + g_table_cache.path_offset[node_index];
        DrawRect fclip = draw_rect(col_x[0] + 6, (int)ry - 2, Max(0, col_w[0] - 12), TABLE_ROW_PITCH);
        app_text(app, (f32)(col_x[0] + 8), ry, fclip, fg, 0, "%s", relpath);

        for (int col = 1; col < ctx->show_cols; ++col) {
            DrawRect cclip = draw_rect(col_x[col] + 2, (int)ry - 2, Max(0, col_w[col] - 4), TABLE_ROW_PITCH);
            DrawColor ccol = (col == ctx->sort_col) ? fg : num_fg;
            char cell_text[32];
            if (col == TABLE_COL_BYTES) {
                tm_format_metric(node->bytes, METRIC_BYTES, cell_text, sizeof(cell_text));
            } else if (col == TABLE_COL_REPEAT && !node->repeat_kind) {
                cstr_fmt(cell_text, sizeof(cell_text), "?");
                if (!selected) ccol = DIM_FG;
            } else if (col == TABLE_COL_STATUS) {
                if (node->git_status == PROJECT_GIT_NONE) {
                    cell_text[0] = '-';
                    cell_text[1] = '\0';
                    ccol = DIM_FG;
                } else {
                    const char *label = git_status_label(node->git_status);
                    StrBuf sb = sb_from_buf(cell_text, sizeof(cell_text));
                    sb_cstr(&sb, label);
                    if (!selected) {
                        ccol = node->git_status == PROJECT_GIT_ADDED ? t->ok
                             : node->git_status == PROJECT_GIT_UNTRACKED ? t->focus_border
                             : t->warn;
                    }
                }
            } else {
                unsigned value = table_node_sort_value(node, col);
                StrBuf sb = sb_from_buf(cell_text, sizeof(cell_text));
                sb_u64(&sb, (u64)value);
                if (value == 0 && !selected) ccol = DIM_FG;
            }
            app_text(app, (f32)(col_x[col] + 6), ry, cclip, ccol, UI_MONO, "%s", cell_text);
        }
    }
    prof_end();
}

static const char *const TABLE_COL_TOOLTIPS[TABLE_COL_COUNT] = {
    "Sort by relative file path",
    "Sort by total line count",
    "Sort by Git commit count (recent 500 commits)",
    "Sort by fan-in (files importing or including this file)",
    "Sort by fan-out (in-project files imported by this file)",
    "Sort by file size in bytes",
    "Sort by non-blank, non-comment code lines",
    "Sort by C/H statement count",
    "Sort by working-tree Git status",
    "Sort by repeated token count (? = unknown)",
};

static PaneHeaderAction table_view_pane(App *app, AppState *state, const ProjectAPI *api,
                                        int pane_index, int pane_x, int pane_y,
                                        int width, int height, int hovered, int locked) {
    const ProjectView *view = api->view;
    int sort_col = Clamp(0, state->pane_sort_col[pane_index], TABLE_COL_COUNT - 1);
    int sort_desc = state->pane_sort_desc[pane_index] != 0;
    table_rebuild(view, sort_col, sort_desc);

    /* 1. Unified 32px pane header. */
    pane_header_begin(app, state, pane_index, width, locked);
    char key[64];
    pane_make_key(key, pane_index, "tbl_info");
    int selected_node = tm_find_by_relpath(view, view->selected);
    char summary[1152] = {0};
    if (selected_node > 0 && sort_col == TABLE_COL_REPEAT) {
        tm_repeat_summary(view, &view->tree[selected_node], summary, sizeof(summary));
    }
    UIWidget *info = summary[0] ? ui_label(app, key, " %s", summary)
                               : ui_label(app, key, " %d files  \xc2\xb7  sorted by %s %s",
                              g_table_cache.row_count,
                              TABLE_COL_LABELS[sort_col],
                              sort_desc ? "\xe2\x96\xbe" : "\xe2\x96\xb4");
    style(info, 0, 24, 4, CHROME_BG);
    info->flags &= ~(u32)UI_DRAW_BACKGROUND;
    info->flags |= UI_ELLIPSIS;
    info->color = MUTED_FG;
    if (summary[0]) ui_tooltip(app, info, "%s\n%s", view->selected, summary);
    else ui_tooltip(app, info, "%d files  \xc2\xb7  sorted by %s (%s)",
               g_table_cache.row_count, TABLE_COL_LABELS[sort_col],
               sort_desc ? "descending" : "ascending");
    PaneHeaderAction header_action = pane_header_end(app, state, pane_index, width, locked, 0);

    if (header_action.overflow_open) {
        PaneOverflowMenu ov = pane_overflow_begin(app, state, pane_index, pane_x, pane_y, width, 0);
        pane_overflow_end(app, state, &ov, &header_action);
    }

    /* 2. Sortable column header row (26px). */
    int content_w = Max(1, width - Bar);
    int file_w = 0, show_cols = TABLE_COL_COUNT;
    table_compute_columns(content_w, &file_w, &show_cols);

    pane_make_key(key, pane_index, "tbl_cols");
    UIWidget *col_row = ui_row(app, key);
    style(col_row, 0, TABLE_HEADER_H, 0, CHROME_BG);
    col_row->gap = 0;
    ui_begin(app, col_row);
    for (int col = 0; col < show_cols; ++col) {
        char ckey[64];
        StrBuf kb = sb_from_buf(ckey, sizeof(ckey));
        sb_char(&kb, 'p');
        sb_u64(&kb, (u64)(u32)pane_index);
        sb_cstr(&kb, "_col_");
        sb_u64(&kb, (u64)(u32)col);
        int active = (col == sort_col);
        UIWidget *btn = active
            ? ui_button(app, ckey, " %s %s", TABLE_COL_LABELS[col], sort_desc ? "\xe2\x96\xbe" : "\xe2\x96\xb4")
            : ui_button(app, ckey, " %s", TABLE_COL_LABELS[col]);
        style(btn, col == 0 ? file_w : TABLE_COL_WIDTHS[col], TABLE_HEADER_H, 4,
              active ? ui_theme()->chrome_active_bg : CHROME_BG);
        btn->flags |= UI_ALIGN_LEFT;
        if (active) btn->flags |= UI_BOLD;
        btn->color = active ? LIGHT_FG : MUTED_FG;
        btn->tooltip = TABLE_COL_TOOLTIPS[col];
        if (locked) btn->flags |= UI_DISABLED;
        if (ui_clicked(app, btn)) {
            undo_push(app, &state->pane_sort_col[pane_index], sizeof(state->pane_sort_col[pane_index]));
            undo_push(app, &state->pane_sort_desc[pane_index], sizeof(state->pane_sort_desc[pane_index]));
            if (state->pane_sort_col[pane_index] == col) {
                state->pane_sort_desc[pane_index] = !state->pane_sort_desc[pane_index];
            } else {
                state->pane_sort_col[pane_index] = col;
                state->pane_sort_desc[pane_index] = (col == TABLE_COL_FILE) ? 0 : 1;
            }
            state->pane_scroll[pane_index] = 0;
            undo_commit(app);
        }
    }
    pane_make_key(key, pane_index, "tbl_cpad");
    UIWidget *cpad = ui_label(app, key, "");
    style(cpad, Bar, TABLE_HEADER_H, 0, CHROME_BG);
    ui_end(app);

    /* 3. Virtualized table rows + click-to-select + scrollbar. */
    int body_top = pane_y + PANE_HEADER_HEIGHT + TABLE_HEADER_H;
    int viewport_h = Max(1, height - PANE_HEADER_HEIGHT - TABLE_HEADER_H);
    int visible_rows = Max(1, viewport_h / TABLE_ROW_PITCH);
    int max_scroll = Max(0, g_table_cache.row_count - visible_rows);
    if (!locked && hovered && app->input.wheel_y != 0.0f) {
        state->pane_scroll[pane_index] -= (int)(app->input.wheel_y * 4.0f);
    }
    state->pane_scroll[pane_index] = Clamp(0, state->pane_scroll[pane_index], max_scroll);

    int total_px = g_table_cache.row_count * TABLE_ROW_PITCH;
    int limit = Max(0, total_px - viewport_h);
    int raw_thumb = limit ? (int)((f32)viewport_h * (f32)viewport_h / (f32)Max(1, total_px)) : viewport_h;
    int thumb_size = limit ? Min(viewport_h, Max(28, raw_thumb)) : viewport_h;
    int travel = viewport_h - thumb_size;
    int thumb_top = (limit && max_scroll > 0)
        ? (int)((f32)travel * (f32)state->pane_scroll[pane_index] / (f32)max_scroll + 0.5f)
        : 0;
    Thumb thumb = { thumb_top, thumb_size, 0 };

    pane_make_key(key, pane_index, "tbl_body");
    UIWidget *body = ui_row(app, key);
    style(body, 0, 0, 0, SUNKEN_BG);
    ui_begin(app, body);
    pane_make_key(key, pane_index, "tbl_canvas");
    UIWidget *canvas = ui_column(app, key);
    canvas->width = canvas->height = ui_fill();
    canvas->flags |= UI_INTERACTIVE;
    scrollbar(app, thumb);
    ui_end(app);

    int canvas_hov = !locked && hovered && g_pane_overflow_open < 0 && ui_signal(app, canvas).hovered;
    int hover_row = -1;
    int mx = (int)app->input.mouse_x;
    int my = (int)app->input.mouse_y;
    if (canvas_hov && mx >= pane_x && mx < pane_x + content_w &&
        my >= body_top && my < body_top + viewport_h) {
        int candidate = state->pane_scroll[pane_index] + (my - body_top) / TABLE_ROW_PITCH;
        if (candidate >= 0 && candidate < g_table_cache.row_count) hover_row = candidate;
    }

    if (hover_row >= 0) {
        int node_index = g_table_cache.rows[hover_row];
        const ProjectTreeNode *node = &view->tree[node_index];
        const char *relpath = g_table_cache.path_pool + g_table_cache.path_offset[node_index];
        char byte_buf[32];
        tm_format_metric(node->bytes, METRIC_BYTES, byte_buf, sizeof(byte_buf));
        tm_repeat_summary(view, node, summary, sizeof(summary));
        ui_set_tooltip(app, "%s\n%u lines  \xc2\xb7  %u code  \xc2\xb7  %u stmts  \xc2\xb7  %s\n%u commits  \xc2\xb7  %u in / %u out\n%s",
                       relpath, node->lines, node->code_lines, node->statements, byte_buf,
                       node->git_commits, node->fan_in, node->fan_out, summary);
    }

    if (hover_row >= 0 && mouse_button_went_down(&app->input, MOUSE_BUTTON_RIGHT)) {
        int node_index = g_table_cache.rows[hover_row];
        TargetRef tref = target_from_node(view, node_index, 0);
        u32 actx = action_build_context(state, view, pane_index, tref);
        target_ctx_menu_open(pane_index, tref, actx, (int)app->input.mouse_x, (int)app->input.mouse_y);
    } else if (hover_row >= 0 && mouse_button_went_down(&app->input, MOUSE_BUTTON_MIDDLE)) {
        int node_index = g_table_cache.rows[hover_row];
        TargetRef tref = target_from_node(view, node_index, 0);
        u32 actx = action_build_context(state, view, pane_index, tref);
        ActionInvocation inv = {
            .verb = key_is_held(&app->input, KEY_SHIFT) ? ACT_OPEN_ALT : ACT_OPEN,
            .placement = PLACE_NEW_TAB,
            .target = tref,
            .source_pane = pane_index,
        };
        action_dispatch(app, state, api, actx, inv);
    } else if (hover_row >= 0 && mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) {
        int node_index = g_table_cache.rows[hover_row];
        const char *relpath = g_table_cache.path_pool + g_table_cache.path_offset[node_index];
        if (*relpath) {
            send_path(api, "select ", str8_cstring(relpath));
            state->anchor = state->caret = state->finding = 0;
            state->source_offset = 0;
            state->source_px = state->source_velocity = 0;
        }
        int dbl = (node_index == state->treemap_last_click && state->treemap_click_age < 0.45f);
        state->treemap_last_click = node_index;
        state->treemap_click_age = 0.0f;
        if (dbl && !state->show_source) {
            pane_ensure_source_open(app, state, Max(1, (int)app->input.screen_w - 20 - state->split - Divider));
        }
    }

    TableDrawContext draw_ctx = {
        .view = view,
        .first_row = state->pane_scroll[pane_index],
        .row_count = g_table_cache.row_count,
        .sort_col = sort_col,
        .hover_row = hover_row,
        .selected_node = selected_node,
        .file_col_w = file_w,
        .show_cols = show_cols,
    };
    ui_custom_draw(app, canvas, table_custom_draw, &draw_ctx, sizeof(draw_ctx));

    return header_action;
}

#endif /* MANAGERC_TABLE_VIEW_H */
