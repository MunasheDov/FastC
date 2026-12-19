#include "fastc.h"
#include "app_state.h"

/* Shared Live Applet Preview plugin:
 * Runs any standard FastC applet (apps/tetris, apps/demo, apps/features, etc.)
 * live inside a docked or floating ManagerC pane with isolated UIStorage + DrawStream,
 * auto-hot-reload on edit, and exact multi-line error diagnostics on compile failure.
 */

static i32 pv_collect_previewable(const HostControlView *v, const char *labels[HOST_APP_MAX],
                                  const char *paths[HOST_APP_MAX], i32 *active_choice) {
    i32 count = 0;
    if (active_choice) *active_choice = -1;
    if (!v) return 0;
    for (u32 i = 0; i < v->app_count && count < HOST_APP_MAX; ++i) {
        if (v->apps[i].is_active) continue;
        labels[count] = v->apps[i].name;
        paths[count] = v->apps[i].path;
        if (active_choice && v->preview_app_path[0] && cstr_eq(v->apps[i].path, v->preview_app_path)) {
            *active_choice = count;
        }
        count++;
    }
    return count;
}

static void pv_draw_wrapped_error(App *app, DrawRect bounds, void *data) {
    const char *text = (const char *)data;
    if (!text || !text[0] || bounds.w <= 16 || bounds.h <= 12) return;
    DrawColor fg = draw_color(255, 176, 166, 255);
    i32 approx_chars = Max(18, (i32)((f32)(bounds.w - 8) / 7.6f));
    i32 line_h = 17;
    i32 max_lines = Max(1, bounds.h / line_h);
    i32 drawn = 0;
    const char *p = text;
    while (*p && drawn < max_lines) {
        while (*p == '\r') p++;
        if (*p == '\n') {
            p++;
            continue;
        }
        const char *nl = cstr_find_char(p, '\n');
        i32 seg_len = nl ? (i32)(nl - p) : (i32)cstr_len(p);
        i32 take = seg_len;
        if (take > approx_chars) {
            take = approx_chars;
            for (i32 k = take; k > approx_chars / 2; --k) {
                if (p[k] == ' ' || p[k] == '\t' || p[k] == '/') {
                    take = k;
                    break;
                }
            }
        }
        char line_buf[256];
        i32 copy_n = Min(take, (i32)sizeof(line_buf) - 1);
        MemoryCopy(line_buf, p, (usize)copy_n);
        line_buf[copy_n] = '\0';
        app_text(app, (f32)(bounds.x + 2), (f32)(bounds.y + drawn * line_h),
                 bounds, fg, UI_MONO, "%s", line_buf);
        drawn++;
        p += take;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\n') p++;
    }
}

void plugin_setup(AppState *state, const HostAPI *host) {
    (void)host;
    if (!state) return;
    state->selected_idx = 0;
    state->preview_idx = 0;
    state->focused = 0;
}

i32 plugin_viewer_caps(ViewerCap *out_cap) {
    if (!out_cap) return 0;
    MemoryZero(out_cap, sizeof(*out_cap));
    s8_copy_z(s8_lit("applet_preview"), out_cap->scheme, sizeof(out_cap->scheme));
    s8_copy_z(s8_lit("Applet Preview"), out_cap->label, sizeof(out_cap->label));
    out_cap->accepts = VIEWER_CAP_PROJECT_ROOT;
    out_cap->base_priority = 11;
    return 1;
}

i32 plugin_draw_header(AppState *state, App *app, PluginPaneHeaderParams *params) {
    if (!state || !app || !params) return 0;
    const HostControlAPI *ctrl = (app->host && app->host->control) ? app->host->control : NULL;
    const HostControlView *v = ctrl ? ctrl->view : NULL;
    i32 locked = params->locked;

    const char *labels[HOST_APP_MAX];
    const char *paths[HOST_APP_MAX];
    i32 active_choice = -1;
    i32 n_apps = pv_collect_previewable(v, labels, paths, &active_choice);
    if (active_choice >= 0) {
        state->selected_idx = active_choice;
    } else if (n_apps > 0) {
        state->selected_idx = Clamp(0, state->selected_idx, n_apps - 1);
    }

    char key[64];
    StrBuf kb = sb_from_buf(key, sizeof(key));
    sb_fmt(&kb, "ap_hdr_%u", params->instance_id);
    UIWidget *row = ui_row(app, sb_cstr_out(&kb));
    row->width = ui_children_size();
    row->height = ui_px(24);
    row->gap = 5;
    ui_begin(app, row);

    if (n_apps > 0 && ctrl && params->middle_budget >= 110) {
        i32 prev_sel = state->selected_idx;
        StrBuf dkb = sb_from_buf(key, sizeof(key));
        sb_fmt(&dkb, "ap_app_%u", params->instance_id);
        UIWidget *dd = ui_dropdown(app, sb_cstr_out(&dkb), &state->selected_idx, &state->preview_idx,
                                   labels, n_apps);
        dd->width = ui_px(108);
        dd->height = ui_px(22);
        dd->tooltip = "Select an applet to run live inside this panel";
        if (locked) dd->flags |= UI_DISABLED;
        if (!locked && state->selected_idx != prev_sel && ctrl->preview_load) {
            ctrl->preview_load(paths[Clamp(0, state->selected_idx, n_apps - 1)]);
        }
    }

    if (v && v->preview_active && ctrl) {
        if (params->middle_budget >= 180) {
            StrBuf rkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&rkb, "ap_rel_%u", params->instance_id);
            UIWidget *rel = ui_button(app, sb_cstr_out(&rkb), "Reload");
            ui_apply_role(rel, UI_ROLE_QUIET);
            rel->width = ui_px(56);
            rel->height = ui_px(22);
            rel->tooltip = "Recompile & hot-reload previewed applet (preserves AppState)";
            if (locked) rel->flags |= UI_DISABLED;
            if (!locked && ui_clicked(app, rel) && ctrl->preview_reload) ctrl->preview_reload();
        }
        if (params->middle_budget >= 244) {
            StrBuf xkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&xkb, "ap_rst_%u", params->instance_id);
            UIWidget *rst = ui_button(app, sb_cstr_out(&xkb), "Restart");
            ui_apply_role(rst, UI_ROLE_QUIET);
            rst->width = ui_px(58);
            rst->height = ui_px(22);
            rst->tooltip = "Restart previewed applet from fresh state (resets AppState and reruns setup())";
            if (locked) rst->flags |= UI_DISABLED;
            if (!locked && ui_clicked(app, rst) && ctrl->preview_restart) ctrl->preview_restart();
        }
        if (params->middle_budget >= 316) {
            StrBuf nkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&nkb, "ap_win_%u", params->instance_id);
            UIWidget *nw = ui_button(app, sb_cstr_out(&nkb), "New Win");
            ui_apply_role(nw, UI_ROLE_QUIET);
            nw->width = ui_px(64);
            nw->height = ui_px(22);
            nw->tooltip = "Pop out this applet into its own OS window";
            if (locked) nw->flags |= UI_DISABLED;
            if (!locked && ui_clicked(app, nw) && ctrl->launch_window) {
                ctrl->launch_window(v->preview_app_path);
            }
        }
        if (params->middle_budget >= 368) {
            StrBuf skb = sb_from_buf(key, sizeof(key));
            sb_fmt(&skb, "ap_stop_%u", params->instance_id);
            UIWidget *stop = ui_button(app, sb_cstr_out(&skb), "Stop");
            ui_apply_role(stop, UI_ROLE_QUIET);
            stop->width = ui_px(44);
            stop->height = ui_px(22);
            stop->tooltip = "Stop embedded applet preview";
            if (locked) stop->flags |= UI_DISABLED;
            if (!locked && ui_clicked(app, stop) && ctrl->preview_unload) {
                state->focused = 0;
                ctrl->preview_unload();
            }
        }
        if (params->middle_budget >= 456) {
            StrBuf fkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&fkb, "ap_stat_%u", params->instance_id);
            if (v->preview_error[0]) {
                UIWidget *st = ui_button(app, sb_cstr_out(&fkb), "STALE \xc2\xb7 gen %d", v->preview_gen);
                ui_apply_role(st, UI_ROLE_QUIET);
                st->height = ui_px(22);
                st->pad_x = 6.0f;
                st->flags |= UI_BOLD;
                st->color = draw_color(232, 118, 114, 255);
                st->bg_hot = draw_color(72, 34, 36, 255);
                st->border_hot = draw_color(178, 76, 76, 220);
                ui_tooltip(app, st, "Compile failed (still running gen %d):\n%s\nClick to retry",
                           v->preview_gen, v->preview_error);
                if (locked) st->flags |= UI_DISABLED;
                if (!locked && ui_clicked(app, st) && ctrl->preview_reload) ctrl->preview_reload();
            } else {
                UIWidget *st = ui_label(app, sb_cstr_out(&fkb),
                                        state->focused ? "FOCUSED \xc2\xb7 gen %d" : "LIVE \xc2\xb7 gen %d",
                                        v->preview_gen);
                st->height = ui_px(22);
                st->color = state->focused ? draw_color(134, 224, 192, 255) : ui_theme()->text_muted;
            }
        }
    }

    ui_end(app);
    return 1;
}

void plugin_draw_pane_ex(AppState *state, App *app, PluginPaneParams *params) {
    if (!state || !app || !params || params->w <= 16 || params->h <= 16) return;
    const UITheme *th = ui_theme();
    const HostControlAPI *ctrl = (app->host && app->host->control) ? app->host->control : NULL;
    const HostControlView *v = ctrl ? ctrl->view : NULL;
    u32 inst = params->instance_id;

    char key[64];
    StrBuf kb = sb_from_buf(key, sizeof(key));
    sb_fmt(&kb, "ap_root_%u", inst);
    UIWidget *root = ui_column(app, sb_cstr_out(&kb));
    root->width = ui_px((f32)params->w);
    root->height = ui_px((f32)params->h);
    root->gap = 0;
    root->padding = 0.0f;
    root->flags |= UI_DRAW_BACKGROUND;
    root->background = th->canvas_bg;
    if (v && v->preview_active) {
        if (v->preview_error[0]) {
            root->border = draw_color(178, 76, 76, 220);
        } else if (state->focused) {
            root->border = th->focus_border;
        }
    }
    ui_begin(app, root);

    if (!ctrl || !v) {
        UIWidget *u = ui_label(app, "ap_unavail", "Host Control API unavailable.");
        u->color = th->text_muted;
        ui_end(app);
        return;
    }

    /* Only replace the canvas with an error card if no working generation is active. */
    if (!v->preview_active && v->preview_error[0]) {
        state->focused = 0;
        UIWidget *card = ui_column(app, "ap_err_card");
        card->width = ui_fill();
        card->height = ui_fill();
        card->padding = 16.0f;
        card->gap = 10;
        card->flags |= UI_DRAW_BACKGROUND;
        card->background = draw_color(44, 24, 26, 255);
        ui_begin(app, card);

        UIWidget *title = ui_label(app, "ap_err_title", "Applet Preview Failed: %s",
                                   v->preview_app_name[0] ? v->preview_app_name : v->preview_app_path);
        title->flags |= UI_BOLD;
        title->color = draw_color(255, 134, 126, 255);

        UIWidget *body = ui_column(app, "ap_err_body");
        body->width = ui_fill();
        body->height = ui_px((f32)Max(60, params->h - 108));
        ui_custom_draw(app, body, pv_draw_wrapped_error, v->preview_error, cstr_len(v->preview_error) + 1);

        UIWidget *retry = ui_button(app, "ap_err_retry", "Retry Compile");
        ui_apply_role(retry, UI_ROLE_SECONDARY);
        retry->width = ui_px(116);
        retry->height = ui_px(26);
        if (!params->locked && ui_clicked(app, retry) && ctrl->preview_reload) {
            ctrl->preview_reload();
        }
        ui_end(app);
        ui_end(app);
        return;
    }

    if (!v->preview_active) {
        state->focused = 0;
        UIWidget *empty = ui_column(app, "ap_empty");
        empty->width = ui_fill();
        empty->height = ui_fill();
        empty->padding = 20.0f;
        empty->gap = 10;
        ui_begin(app, empty);

        UIWidget *t = ui_label(app, "ap_et", "Live Applet Runner");
        t->flags |= UI_BOLD;
        t->color = th->text;

        UIWidget *sub = ui_label(app, "ap_es",
            "Run any FastC applet live inside this panel with auto-hot-reload, or pop it out into a new OS window.");
        sub->width = ui_fill();
        sub->flags |= UI_ELLIPSIS;
        sub->color = th->text_muted;

        const char *labels[HOST_APP_MAX];
        const char *paths[HOST_APP_MAX];
        i32 n_apps = pv_collect_previewable(v, labels, paths, NULL);
        for (i32 i = 0; i < n_apps && i < 8; ++i) {
            StrBuf rkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&rkb, "ap_qrow_%u_%d", inst, i);
            UIWidget *qrow = ui_row(app, sb_cstr_out(&rkb));
            qrow->width = ui_children_size();
            qrow->height = ui_px(28);
            qrow->gap = 8;
            ui_begin(app, qrow);

            StrBuf lkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&lkb, "ap_ql_%u_%d", inst, i);
            UIWidget *run_btn = ui_button(app, sb_cstr_out(&lkb), "Run %s Here", labels[i]);
            ui_apply_role(run_btn, UI_ROLE_SECONDARY);
            run_btn->width = ui_px(148);
            run_btn->height = ui_px(26);
            if (!params->locked && ui_clicked(app, run_btn) && ctrl->preview_load) {
                ctrl->preview_load(paths[i]);
            }

            StrBuf wkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&wkb, "ap_qw_%u_%d", inst, i);
            UIWidget *win_btn = ui_button(app, sb_cstr_out(&wkb), "New Window");
            ui_apply_role(win_btn, UI_ROLE_QUIET);
            win_btn->width = ui_px(96);
            win_btn->height = ui_px(26);
            if (!params->locked && ui_clicked(app, win_btn) && ctrl->launch_window) {
                ctrl->launch_window(paths[i]);
            }
            ui_end(app);
        }

        ui_end(app);
        ui_end(app);
        return;
    }

    /* Live embedded applet active: manage pointer/keyboard focus cleanly. */
    i32 can_interact = params->can_interact && !params->locked && !ui_pointer_in_popup(app);
    i32 in_pane = (app->input.mouse_x >= (f32)params->x &&
                   app->input.mouse_x < (f32)(params->x + params->w) &&
                   app->input.mouse_y >= (f32)params->y &&
                   app->input.mouse_y < (f32)(params->y + params->h));
    if (mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) {
        if (can_interact && in_pane) state->focused = 1;
        else if (!in_pane) state->focused = 0;
    }
    if (!params->can_interact || params->locked) state->focused = 0;

    if (ctrl->preview_draw) {
        i32 want = ctrl->preview_draw(app, params->x, params->y, params->w, params->h,
                                      state->focused, can_interact && in_pane);
        if (want) params->want_redraw = 1;
    }

    ui_end(app);
}
