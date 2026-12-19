#include "fastc.h"
#include "project_view.h"
#include "oklab.h"
#include "app_state.h"

/* Auxiliary view plugin entrypoints (loaded dynamically via plugins.conf or `plugin load`). */

static f32 fast_log2_pos(f32 value) {
    if (value <= 1.0f) return 0.0f;
    f32 result = 0.0f;
    while (value >= 2.0f) {
        value *= 0.5f;
        result += 1.0f;
    }
    f32 frac = value - 1.0f;
    return result + frac * (1.442695f - 0.5f * frac);
}

static int node_relpath(const ProjectView *view, int node_index, char *out, int cap) {
    if (!view || node_index <= 0 || node_index >= view->tree_count || cap <= 1) return 0;
    int chain[PROJECT_TREE_DEPTH_MAX + 2];
    int depth = 0;
    int cursor = node_index;
    while (cursor > 0 && cursor < view->tree_count && depth < PROJECT_TREE_DEPTH_MAX + 2) {
        chain[depth++] = cursor;
        int parent = view->tree[cursor].parent;
        if (parent < 0 || parent >= cursor) break;
        cursor = parent;
    }
    StrBuf buf = sb_from_buf(out, (u64)cap);
    for (int index = depth - 1; index >= 0; --index) {
        const ProjectTreeNode *node = &view->tree[chain[index]];
        if (index != depth - 1) sb_char(&buf, '/');
        if (node->name_off < view->tree_names_used) {
            sb_cstr(&buf, view->tree_names + node->name_off);
        }
    }
    return (int)buf.len;
}

typedef struct {
    const ProjectView *view;
    int y_mode;
    int hovered_node;
    int selected_node;
} HotspotsDrawData;

static void hotspots_draw_canvas(App *app, DrawRect bounds, void *data) {
    const HotspotsDrawData *ctx = (const HotspotsDrawData *)data;
    if (!ctx || !ctx->view || bounds.w < 40 || bounds.h < 40) return;
    const ProjectView *view = ctx->view;

    const UITheme *t = ui_theme();
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, t->sunken_bg);

    int pad_left = 48;
    int pad_right = 20;
    int pad_top = 18;
    int pad_bottom = 34;
    int plot_x = bounds.x + pad_left;
    int plot_y = bounds.y + pad_top;
    int plot_w = Max(1, bounds.w - pad_left - pad_right);
    int plot_h = Max(1, bounds.h - pad_top - pad_bottom);

    /* Tufte range-frame axes (minimal hairlines, no heavy box). */
    DrawColor axis_col = t->border_hot;
    DrawColor grid_col = t->seam;
    for (int step = 1; step <= 3; ++step) {
        f32 gy = (f32)plot_y + (f32)plot_h * (f32)step / 4.0f;
        app_rect(app, (f32)plot_x, gy, (f32)plot_w, 1.0f, grid_col);
    }
    app_rect(app, (f32)plot_x, (f32)plot_y, 1.0f, (f32)plot_h, axis_col);
    app_rect(app, (f32)plot_x, (f32)(plot_y + plot_h), (f32)plot_w, 1.0f, axis_col);

    f32 max_log_lines = 4.0f;
    f32 max_y = 1.0f;
    for (int index = 1; index < view->tree_count; ++index) {
        const ProjectTreeNode *node = &view->tree[index];
        if (node->is_dir || node->is_binary || node->lines == 0) continue;
        f32 lx = fast_log2_pos((f32)node->lines);
        if (lx > max_log_lines) max_log_lines = lx;
        f32 yv = ctx->y_mode == 0 ? (f32)node->git_commits : (f32)(node->fan_in + node->fan_out);
        if (yv > max_y) max_y = yv;
    }

    /* Track top 6 outliers for direct Tufte labeling. */
    int top_nodes[6] = { -1, -1, -1, -1, -1, -1 };
    f32 top_scores[6] = { 0 };
    f32 top_px[6] = { 0 };
    f32 top_py[6] = { 0 };

    /* Pass 1: scatter points (batched solid rects). */
    for (int index = 1; index < view->tree_count; ++index) {
        const ProjectTreeNode *node = &view->tree[index];
        if (node->is_dir || node->is_binary || node->lines == 0) continue;
        f32 nx = fast_log2_pos((f32)node->lines) / max_log_lines;
        f32 yv = ctx->y_mode == 0 ? (f32)node->git_commits : (f32)(node->fan_in + node->fan_out);
        f32 ny = yv / max_y;
        f32 px = (f32)plot_x + 4.0f + nx * (f32)(plot_w - 8);
        f32 py = (f32)(plot_y + plot_h) - 4.0f - ny * (f32)(plot_h - 8);

        int is_hot = (index == ctx->hovered_node || index == ctx->selected_node);
        f32 size = is_hot ? 9.0f : (yv > 0.0f ? 6.0f : 4.0f);
        DrawColor dot_col;
        if (is_hot) {
            dot_col = t->warn;
        } else if (node->git_status != PROJECT_GIT_NONE) {
            dot_col = oklch_to_srgb(t->is_light ? 0.56f : 0.68f, 0.145f, 0.55f, 255);
        } else if (ny > 0.01f) {
            f32 base_l = t->is_light ? (0.58f - 0.18f * ny) : (0.46f + 0.24f * ny);
            dot_col = oklch_to_srgb(base_l, 0.06f + 0.10f * ny, 0.95f - 0.65f * ny, 255);
        } else {
            dot_col = draw_color(t->text_dim.r, t->text_dim.g, t->text_dim.b, 200);
        }
        app_rect(app, px - size * 0.5f, py - size * 0.5f, size, size, dot_col);

        f32 score = ny * 2.0f + nx * 0.7f;
        if (score > 0.35f) {
            for (int slot = 0; slot < 6; ++slot) {
                if (score > top_scores[slot]) {
                    for (int move = 5; move > slot; --move) {
                        top_scores[move] = top_scores[move - 1];
                        top_nodes[move] = top_nodes[move - 1];
                        top_px[move] = top_px[move - 1];
                        top_py[move] = top_py[move - 1];
                    }
                    top_scores[slot] = score;
                    top_nodes[slot] = index;
                    top_px[slot] = px;
                    top_py[slot] = py;
                    break;
                }
            }
        }
    }

    /* Pass 2: axis labels & direct outlier annotations. */
    DrawColor dim = t->text_dim;
    DrawColor bright = t->text;
    app_text(app, (f32)(bounds.x + 8), (f32)plot_y, bounds, dim, UI_MONO, "%d", (int)(max_y + 0.5f));
    app_text(app, (f32)(bounds.x + 8), (f32)(plot_y + plot_h - 12), bounds, dim, UI_MONO, "0");
    app_text(app, (f32)plot_x, (f32)(plot_y + plot_h + 8), bounds, dim, 0,
             "Lines (log2)  \xc2\xb7  Y: %s",
             ctx->y_mode == 0 ? "Git commits (churn)" : "Coupling (fan-in + fan-out)");

    for (int slot = 0; slot < 6; ++slot) {
        int node_index = top_nodes[slot];
        if (node_index <= 0 || node_index >= view->tree_count) continue;
        const ProjectTreeNode *node = &view->tree[node_index];
        if (node->name_off >= view->tree_names_used) continue;
        const char *name = view->tree_names + node->name_off;
        f32 lx = top_px[slot] + 7.0f;
        if (lx + 110.0f > (f32)(bounds.x + bounds.w)) lx = top_px[slot] - 110.0f;
        app_text(app, lx, top_py[slot] - 7.0f, bounds, bright, UI_MONO, "%s", name);
    }
}

void plugin_setup(AppState *state, const HostAPI *host) {
    (void)host;
    state->y_mode = 0;
    state->hovered_node = -1;
    state->selected_node = -1;
}

static void hotspots_draw_controls(AppState *state, App *app, i32 budget_w, i32 locked) {
    const UITheme *t = ui_theme();
    if (budget_w >= 80) {
        UIWidget *btn_churn = ui_button(app, "hs_churn", "Y: Churn");
        ui_apply_role(btn_churn, UI_ROLE_QUIET);
        btn_churn->width = ui_px(76);
        btn_churn->height = ui_px(24);
        btn_churn->pad_x = 6.0f;
        btn_churn->pad_y = 2.0f;
        if (state->y_mode == 0) {
            btn_churn->background = t->control_bg;
            btn_churn->border = t->border;
            btn_churn->color = t->text;
        }
        btn_churn->tooltip = "Plot Git commit churn on Y-axis";
        if (locked) btn_churn->flags |= UI_DISABLED;
        if (!locked && ui_clicked(app, btn_churn)) {
            undo_push(app, &state->y_mode, sizeof(state->y_mode));
            state->y_mode = 0;
            undo_commit(app);
        }
    }

    if (budget_w >= 174) {
        UIWidget *btn_coup = ui_button(app, "hs_coup", "Y: Coupling");
        ui_apply_role(btn_coup, UI_ROLE_QUIET);
        btn_coup->width = ui_px(88);
        btn_coup->height = ui_px(24);
        btn_coup->pad_x = 6.0f;
        btn_coup->pad_y = 2.0f;
        if (state->y_mode == 1) {
            btn_coup->background = t->control_bg;
            btn_coup->border = t->border;
            btn_coup->color = t->text;
        }
        btn_coup->tooltip = "Plot import coupling (fan-in + fan-out) on Y-axis";
        if (locked) btn_coup->flags |= UI_DISABLED;
        if (!locked && ui_clicked(app, btn_coup)) {
            undo_push(app, &state->y_mode, sizeof(state->y_mode));
            state->y_mode = 1;
            undo_commit(app);
        }
    }

    UIWidget *hint = ui_label(app, "hs_hint", budget_w >= 300 ? "Click any point to inspect file" : "");
    hint->width = ui_fill();
    hint->height = ui_px(24);
    hint->flags |= UI_ELLIPSIS;
    hint->color = t->text_muted;
}

i32 plugin_draw_header(AppState *state, App *app, PluginPaneHeaderParams *params) {
    if (!state || !app || !params) return 0;
    hotspots_draw_controls(state, app, params->middle_budget, params->locked);
    return 1;
}

static void hotspots_draw_body(AppState *state, App *app, int pane_x, int pane_y,
                               int width, int height, int hovered, int locked, int with_subbar) {
    const ProjectAPI *api = (app && app->host) ? app->host->project : 0;
    const ProjectView *view = api ? api->view : 0;
    if (!view) {
        ui_label(app, "hs_empty", "No project loaded");
        return;
    }

    int bar_h = 0;
    if (with_subbar) {
        bar_h = 28;
        UIWidget *bar = ui_row(app, "hs_bar");
        bar->width = ui_fill();
        bar->height = ui_px((f32)bar_h);
        bar->padding = 4;
        bar->gap = 6;
        bar->flags |= UI_DRAW_BACKGROUND;
        bar->background = ui_theme()->panel_bg;
        ui_begin(app, bar);
        hotspots_draw_controls(state, app, Max(0, width - 8), locked);
        ui_end(app);
    }

    /* Hit-test nearest scatter point under cursor. */
    int plot_x = pane_x + 48;
    int plot_y = pane_y + bar_h + 18;
    int plot_w = Max(1, width - 68);
    int plot_h = Max(1, height - bar_h - 52);
    int best_node = -1;
    if (!locked && hovered &&
        app->input.mouse_x >= (f32)(plot_x - 8) && app->input.mouse_x <= (f32)(plot_x + plot_w + 8) &&
        app->input.mouse_y >= (f32)(plot_y - 8) && app->input.mouse_y <= (f32)(plot_y + plot_h + 8)) {
        f32 max_log_lines = 4.0f;
        f32 max_y = 1.0f;
        for (int index = 1; index < view->tree_count; ++index) {
            const ProjectTreeNode *node = &view->tree[index];
            if (node->is_dir || node->is_binary || node->lines == 0) continue;
            f32 lx = fast_log2_pos((f32)node->lines);
            if (lx > max_log_lines) max_log_lines = lx;
            f32 yv = state->y_mode == 0 ? (f32)node->git_commits : (f32)(node->fan_in + node->fan_out);
            if (yv > max_y) max_y = yv;
        }
        f32 best_d2 = 144.0f;
        for (int index = 1; index < view->tree_count; ++index) {
            const ProjectTreeNode *node = &view->tree[index];
            if (node->is_dir || node->is_binary || node->lines == 0) continue;
            f32 nx = fast_log2_pos((f32)node->lines) / max_log_lines;
            f32 yv = state->y_mode == 0 ? (f32)node->git_commits : (f32)(node->fan_in + node->fan_out);
            f32 ny = yv / max_y;
            f32 px = (f32)plot_x + 4.0f + nx * (f32)(plot_w - 8);
            f32 py = (f32)(plot_y + plot_h) - 4.0f - ny * (f32)(plot_h - 8);
            f32 dx = app->input.mouse_x - px;
            f32 dy = app->input.mouse_y - py;
            f32 d2 = dx * dx + dy * dy;
            if (d2 < best_d2) {
                best_d2 = d2;
                best_node = index;
            }
        }
    }
    state->hovered_node = best_node;

    HotspotsDrawData draw_data = {
        .view = view,
        .y_mode = state->y_mode,
        .hovered_node = state->hovered_node,
        .selected_node = state->selected_node,
    };

    UIWidget *canvas = ui_column(app, "hs_canvas");
    canvas->width = canvas->height = ui_fill();
    canvas->flags |= UI_INTERACTIVE;
    ui_custom_draw(app, canvas, hotspots_draw_canvas, &draw_data, sizeof(draw_data));

    if (best_node > 0 && best_node < view->tree_count) {
        const ProjectTreeNode *node = &view->tree[best_node];
        char rel[256];
        if (node_relpath(view, best_node, rel, sizeof(rel)) > 0) {
            ui_tooltip(app, canvas, "%s\n%u lines  \xc2\xb7  %u commits  \xc2\xb7  %u in / %u out",
                       rel, node->lines, (unsigned)node->git_commits,
                       (unsigned)node->fan_in, (unsigned)node->fan_out);
            if (!locked && ui_signal(app, canvas).hovered &&
                mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT) && api->request) {
                state->selected_node = best_node;
                char cmd[300];
                StrBuf cb = sb_from_buf(cmd, sizeof(cmd));
                sb_cstr(&cb, "select ");
                sb_cstr(&cb, rel);
                api->request(cmd);
            }
        }
    }
}

void plugin_draw_pane_ex(AppState *state, App *app, PluginPaneParams *params) {
    if (!params) return;
    hotspots_draw_body(state, app, params->x, params->y, params->w, params->h,
                       params->can_interact, params->locked, 0);
}

void plugin_draw_pane(AppState *state, App *app, int pane_x, int pane_y,
                      int width, int height, int hovered, int locked) {
    hotspots_draw_body(state, app, pane_x, pane_y, width, height, hovered, locked, 1);
}

void draw(App *app, AppState *state) {
    (void)app;
    (void)state;
}

void plugin_viewer_caps(ViewerCap *out) {
    if (!out) return;
    MemoryZero(out, sizeof(*out));
    cstr_fmt(out->scheme, sizeof(out->scheme), "hotspots");
    cstr_fmt(out->label, sizeof(out->label), "Hotspots");
    out->accepts = VIEWER_CAP_PROJECT_ROOT | VIEWER_CAP_DIR;
    out->base_priority = 32;
}
