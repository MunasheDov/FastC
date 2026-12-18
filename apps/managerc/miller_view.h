#ifndef MANAGERC_MILLER_VIEW_H
#define MANAGERC_MILLER_VIEW_H

/* Ranger-style 3-column Miller file browser (Phase 5C File Navigation Workshop):
 *   Col 1 (22%): Parent directory siblings (instant sibling switching)
 *   Col 2 (33%): Current directory entries (sorted dirs-first, with line counts)
 *   Col 3 (45%): Live preview — child listing for folders, or source peek for files
 * Supports Left-click (in-place source/diff), Middle-click (new tab), Ctrl+Click (split). */

typedef struct {
    const ProjectView *view;
    int col1_nodes[64];
    int col1_count;
    int col1_active;
    int col2_nodes[128];
    int col2_count;
    int col2_selected;
    int col2_hover;
    int col2_scroll;
    int col3_dir_node;
    int col3_nodes[64];
    int col3_count;
    const char *preview_text;
    u32 preview_len;
    char preview_path[256];
    int col1_w;
    int col2_w;
} MillerDrawCtx;

static int miller_collect_children(const ProjectView *v, int dir_node, int *out, int cap) {
    if (!v || dir_node < 0 || dir_node >= v->tree_count || cap <= 0) return 0;
    int count = 0;
    /* Directories first, then files. */
    for (int pass = 0; pass < 2; ++pass) {
        int want_dir = (pass == 0);
        for (int c = v->tree[dir_node].first_child; c > 0 && c < v->tree_count && count < cap;
             c = v->tree[c].next_sibling) {
            if ((v->tree[c].is_dir != 0) == want_dir) {
                out[count++] = c;
            }
        }
    }
    return count;
}

static void miller_custom_draw(App *app, DrawRect b, void *data) {
    const MillerDrawCtx *ctx = (const MillerDrawCtx *)data;
    if (!ctx || !ctx->view || b.w < 60 || b.h < 40) return;
    const ProjectView *v = ctx->view;
    const UITheme *t = ui_theme();

    int c1w = ctx->col1_w;
    int c2w = ctx->col2_w;
    int c3w = Max(1, b.w - c1w - c2w);
    int c1x = b.x;
    int c2x = b.x + c1w;
    int c3x = c2x + c2w;
    int row_h = 22;
    int ty_off = Max(0, (row_h - (int)app->text.size) / 2);

    /* Column backgrounds + single 1px hairline seams. */
    app_rect(app, (f32)c1x, (f32)b.y, (f32)c1w, (f32)b.h, t->sunken_bg);
    app_rect(app, (f32)c2x, (f32)b.y, (f32)c2w, (f32)b.h, t->panel_bg);
    app_rect(app, (f32)c3x, (f32)b.y, (f32)c3w, (f32)b.h, t->sunken_bg);
    app_rect(app, (f32)(c2x - 1), (f32)b.y, 1.0f, (f32)b.h, t->seam);
    app_rect(app, (f32)(c3x - 1), (f32)b.y, 1.0f, (f32)b.h, t->seam);

    int max_rows = Min(64, (b.h + row_h - 1) / row_h);
    DrawColor dir_col = (DrawColor){142, 196, 248, 255};
    DrawColor hi_bg = t->control_bg;
    DrawColor sel_bg = t->accent_fill;

    /* Column 1: Parent siblings. */
    DrawRect clip1 = draw_rect(c1x + 4, b.y, Max(1, c1w - 8), b.h);
    for (int i = 0; i < ctx->col1_count && i < max_rows; ++i) {
        int n = ctx->col1_nodes[i];
        int ry = b.y + i * row_h;
        int is_cur = (n == ctx->col1_active);
        if (is_cur) app_rect(app, (f32)c1x, (f32)ry, (f32)(c1w - 1), (f32)row_h, hi_bg);
        const char *name = tm_node_name(v, n);
        DrawColor fg = is_cur ? t->text : (v->tree[n].is_dir ? dir_col : t->text_muted);
        app_text(app, (f32)(c1x + 8), (f32)(ry + ty_off), clip1, fg, is_cur ? UI_BOLD : 0,
                 "%s%s", v->tree[n].is_dir ? "\xe2\x96\xb8 " : "  ", name);
    }

    /* Column 2: Current directory entries. */
    DrawRect clip2 = draw_rect(c2x + 4, b.y, Max(1, c2w - 8), b.h);
    int first2 = Clamp(0, ctx->col2_scroll, Max(0, ctx->col2_count - 1));
    for (int r = 0; r < max_rows && first2 + r < ctx->col2_count; ++r) {
        int idx = first2 + r;
        int n = ctx->col2_nodes[idx];
        int ry = b.y + r * row_h;
        int is_sel = (idx == ctx->col2_selected);
        int is_hov = (idx == ctx->col2_hover);
        if (is_sel) app_rect(app, (f32)c2x, (f32)ry, (f32)(c2w - 1), (f32)row_h, sel_bg);
        else if (is_hov) app_rect(app, (f32)c2x, (f32)ry, (f32)(c2w - 1), (f32)row_h, hi_bg);

        const ProjectTreeNode *tn = &v->tree[n];
        const char *name = tm_node_name(v, n);
        DrawColor fg = is_sel ? t->text : (tn->is_dir ? dir_col : t->text);
        app_text(app, (f32)(c2x + 8), (f32)(ry + ty_off), clip2, fg, is_sel ? UI_BOLD : 0,
                 "%s%s", tn->is_dir ? "\xe2\x96\xb8 " : "  ", name);
        if (c2w >= 160 && !tn->is_dir && tn->lines > 0) {
            char lbuf[24];
            cstr_fmt(lbuf, sizeof lbuf, "%u", tn->lines);
            f32 tw = ui_measure_text(app, FONT_MONO, lbuf, -1);
            app_text(app, (f32)(c2x + c2w - (int)tw - 10), (f32)(ry + ty_off), clip2,
                     is_sel ? t->text : t->text_dim, UI_MONO, "%s", lbuf);
        }
    }

    /* Column 3: Live preview (child folder contents or source snippet). */
    DrawRect clip3 = draw_rect(c3x + 8, b.y + 4, Max(1, c3w - 14), Max(1, b.h - 8));
    if (ctx->col3_dir_node > 0) {
        if (ctx->col3_count <= 0) {
            app_text(app, (f32)(c3x + 10), (f32)(b.y + 10), clip3, t->text_dim, 0, "(empty directory)");
        } else {
            for (int i = 0; i < ctx->col3_count && i < max_rows; ++i) {
                int n = ctx->col3_nodes[i];
                int ry = b.y + i * row_h;
                const ProjectTreeNode *tn = &v->tree[n];
                app_text(app, (f32)(c3x + 10), (f32)(ry + ty_off), clip3,
                         tn->is_dir ? dir_col : t->text_muted, 0,
                         "%s%s", tn->is_dir ? "\xe2\x96\xb8 " : "  ", tm_node_name(v, n));
            }
        }
    } else if (ctx->preview_text && ctx->preview_len > 0) {
        int line_pitch = 19;
        int max_lines = Min(48, (b.h - 12) / line_pitch);
        const char *p = ctx->preview_text;
        const char *end = p + ctx->preview_len;
        for (int ln = 0; ln < max_lines && p < end; ++ln) {
            const char *nl = p;
            while (nl < end && *nl != '\n' && *nl != '\r') nl++;
            char line_buf[160];
            int copy_n = Min((int)(nl - p), (int)sizeof(line_buf) - 1);
            int out_n = 0;
            for (int k = 0; k < copy_n && out_n < (int)sizeof(line_buf) - 1; ++k) {
                unsigned char ch = (unsigned char)p[k];
                if (ch == '\t') {
                    int sp = 4 - (out_n % 4);
                    while (sp-- > 0 && out_n < (int)sizeof(line_buf) - 1) line_buf[out_n++] = ' ';
                } else {
                    line_buf[out_n++] = (ch < 32 || ch == 127) ? ' ' : (char)ch;
                }
            }
            line_buf[out_n] = '\0';
            app_text(app, (f32)(c3x + 10), (f32)(b.y + 8 + ln * line_pitch), clip3,
                     t->text_muted, UI_MONO, "%3d  %s", ln + 1, line_buf);
            p = nl;
            if (p < end && *p == '\r') p++;
            if (p < end && *p == '\n') p++;
        }
    } else if (ctx->preview_path[0]) {
        app_text(app, (f32)(c3x + 10), (f32)(b.y + 10), clip3, t->text_muted, 0,
                 "%s  (click to open)", ctx->preview_path);
    } else {
        app_text(app, (f32)(c3x + 10), (f32)(b.y + 10), clip3, t->text_dim, 0,
                 "Select a file or folder to preview");
    }
}

static void miller_view_body(App *app, AppState *st, const ProjectAPI *api,
                             int pane_index, int pane_x, int pane_y,
                             int width, int height, int hovered, int locked) {
    const ProjectView *v = api->view;
    int cur_dir = v->directory[0] ? tm_find_by_relpath(v, v->directory) : 0;
    if (cur_dir < 0 || cur_dir >= v->tree_count || !v->tree[cur_dir].is_dir) cur_dir = 0;
    int parent_dir = (cur_dir > 0) ? v->tree[cur_dir].parent : -1;

    MillerDrawCtx ctx;
    MemoryZero(&ctx, sizeof ctx);
    ctx.view = v;
    ctx.col1_w = Clamp(96, width * 22 / 100, 220);
    ctx.col2_w = Clamp(140, width * 33 / 100, 320);
    ctx.col1_active = cur_dir;
    if (parent_dir >= 0) {
        ctx.col1_count = miller_collect_children(v, parent_dir, ctx.col1_nodes, 64);
    } else {
        ctx.col1_nodes[0] = 0;
        ctx.col1_count = 1;
    }
    ctx.col2_count = miller_collect_children(v, cur_dir, ctx.col2_nodes, 128);

    int body_y = pane_y + PANE_HEADER_HEIGHT;
    int body_h = Max(1, height - PANE_HEADER_HEIGHT);
    int row_h = 22;
    int vis_rows = Max(1, body_h / row_h);
    int max_scroll = Max(0, ctx.col2_count - vis_rows);

    if (!locked && hovered && app->input.wheel_y != 0.0f) {
        st->pane_scroll[pane_index] -= (int)(app->input.wheel_y * 3.0f);
    }
    st->pane_scroll[pane_index] = Clamp(0, st->pane_scroll[pane_index], max_scroll);
    ctx.col2_scroll = st->pane_scroll[pane_index];

    if (ctx.col2_count > 0) {
        st->miller_col_cursor = Clamp(0, st->miller_col_cursor, ctx.col2_count - 1);
    } else {
        st->miller_col_cursor = -1;
    }
    ctx.col2_selected = st->miller_col_cursor;
    ctx.col2_hover = -1;

    int mx = (int)app->input.mouse_x;
    int my = (int)app->input.mouse_y;
    int in_body = !locked && hovered && g_pane_overflow_open < 0 &&
                  mx >= pane_x && mx < pane_x + width &&
                  my >= body_y && my < body_y + body_h;
    int c2x = pane_x + ctx.col1_w;
    int c3x = c2x + ctx.col2_w;

    int left_click = in_body && mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT);
    int mid_click  = in_body && mouse_button_went_down(&app->input, MOUSE_BUTTON_MIDDLE);
    int right_click = in_body && mouse_button_went_down(&app->input, MOUSE_BUTTON_RIGHT);
    int shift = key_is_held(&app->input, KEY_SHIFT);
    int ctrl  = key_is_held(&app->input, KEY_CTRL);

    if (in_body && mx >= c2x && mx < c3x) {
        int r = ctx.col2_scroll + (my - body_y) / row_h;
        if (r >= 0 && r < ctx.col2_count) ctx.col2_hover = r;
    }

    /* Column 1 click: jump to sibling folder. */
    if (left_click && mx < c2x && parent_dir >= 0) {
        int r = (my - body_y) / row_h;
        if (r >= 0 && r < ctx.col1_count) {
            int n = ctx.col1_nodes[r];
            if (v->tree[n].is_dir) {
                char rel[256];
                if (tm_relpath(v, n, rel, (i32)sizeof rel) > 0) send_path(api, "cd ", str8_cstring(rel));
                else send_path(api, "cd ", str8_lit("."));
                st->miller_col_cursor = 0;
                st->pane_scroll[pane_index] = 0;
            }
        }
    }

    /* Column 2 right-click: auto-generated ViewerCap context menu. */
    if (right_click && ctx.col2_hover >= 0) {
        int n = ctx.col2_nodes[ctx.col2_hover];
        TargetRef tref = target_from_node(v, n, 0);
        u32 actx = action_build_context(st, v, pane_index, tref);
        target_ctx_menu_open(pane_index, tref, actx, mx, my);
    }

    /* Column 2 click / middle-click: enter directory or open file via ViewerCap action_dispatch. */
    if ((left_click || mid_click) && ctx.col2_hover >= 0) {
        int n = ctx.col2_nodes[ctx.col2_hover];
        st->miller_col_cursor = ctx.col2_hover;
        char rel[256];
        tm_relpath(v, n, rel, (i32)sizeof rel);
        if (v->tree[n].is_dir) {
            if (mid_click) {
                TargetRef tref = target_from_node(v, n, 0);
                u32 actx = action_build_context(st, v, pane_index, tref);
                ActionInvocation inv = {
                    .verb = ACT_OPEN_WITH_VIEW,
                    .placement = PLACE_NEW_TAB,
                    .target = tref,
                    .source_pane = pane_index,
                    .arg = VIEWER_SENTINEL_MILLER,
                };
                action_dispatch(app, st, api, actx, inv);
            } else {
                send_path(api, "cd ", str8_cstring(rel[0] ? rel : "."));
                st->miller_col_cursor = 0;
                st->pane_scroll[pane_index] = 0;
            }
        } else if (rel[0]) {
            TargetRef tref = target_from_node(v, n, 0);
            u32 actx = action_build_context(st, v, pane_index, tref);
            ActionInvocation inv = {
                .verb = shift ? ACT_OPEN_ALT : ACT_OPEN,
                .placement = mid_click ? PLACE_NEW_TAB : (ctrl ? PLACE_NEW_SPLIT : PLACE_IN_PLACE),
                .target = tref,
                .source_pane = pane_index,
            };
            action_dispatch(app, st, api, actx, inv);
        }
    }

    /* Populate Column 3 live preview for hovered or selected Column 2 entry. */
    int preview_idx = (ctx.col2_hover >= 0) ? ctx.col2_hover : ctx.col2_selected;
    if (preview_idx >= 0 && preview_idx < ctx.col2_count) {
        int pn = ctx.col2_nodes[preview_idx];
        if (v->tree[pn].is_dir) {
            ctx.col3_dir_node = pn;
            ctx.col3_count = miller_collect_children(v, pn, ctx.col3_nodes, 64);
        } else {
            tm_relpath(v, pn, ctx.preview_path, (i32)sizeof ctx.preview_path);
            const DocCacheSlot *cached = doc_cache_find(ctx.preview_path);
            if (cached) {
                ctx.preview_text = cached->text;
                ctx.preview_len = cached->length;
            } else if (cstr_match(v->selected, ctx.preview_path)) {
                ctx.preview_text = v->source;
                ctx.preview_len = v->length;
            }
        }
    }

    char key[64];
    pane_make_key(key, pane_index, "miller_canvas");
    UIWidget *canvas = ui_column(app, key);
    canvas->width = canvas->height = ui_fill();
    canvas->flags |= UI_INTERACTIVE;
    ui_custom_draw(app, canvas, miller_custom_draw, &ctx, sizeof ctx);
}

#endif /* MANAGERC_MILLER_VIEW_H */
