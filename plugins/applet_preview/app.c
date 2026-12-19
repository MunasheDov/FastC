#include "fastc.h"
#include "fastc_widgets.h"
#include "app_state.h"

/* Shared Live Applet Preview plugin:
 * Runs any standard FastC applet (apps/musicplayer, apps/tetris, apps/demo, etc.)
 * live inside a docked or floating ManagerC pane with isolated UIStorage + DrawStream,
 * auto-hot-reload on edit, theme isolation, and multi-line compile/runtime diagnostics.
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
    DrawColor fg = ui_theme()->err;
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
    state->scroll_idx = 0;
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
    const UITheme *th = ui_theme();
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
    row->gap = 4;
    ui_begin(app, row);

    if (n_apps > 0 && ctrl && params->middle_budget >= 112) {
        i32 prev_sel = state->selected_idx;
        StrBuf dkb = sb_from_buf(key, sizeof(key));
        sb_fmt(&dkb, "ap_app_%u", params->instance_id);
        UIWidget *dd = ui_dropdown(app, sb_cstr_out(&dkb), &state->selected_idx, &state->preview_idx,
                                   labels, n_apps);
        dd->width = ui_px(116);
        dd->height = ui_px(22);
        dd->tooltip = "Select an applet to run live inside this panel";
        if (locked) dd->flags |= UI_DISABLED;
        if (!locked && state->selected_idx != prev_sel && ctrl->preview_load) {
            ctrl->preview_load(paths[Clamp(0, state->selected_idx, n_apps - 1)]);
        }
    }

    if (v && v->preview_active && ctrl) {
        if (params->middle_budget >= 150) {
            StrBuf spk = sb_from_buf(key, sizeof(key));
            sb_fmt(&spk, "ap_sep_%u", params->instance_id);
            ui_separator_v(app, sb_cstr_out(&spk), 16.0f);

            StrBuf rkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&rkb, "ap_rel_%u", params->instance_id);
            UIWidget *rel = ui_icon_button(app, sb_cstr_out(&rkb), UI_ICON_REFRESH, UI_ROLE_QUIET,
                                           "Hot-reload applet (preserves AppState)");
            rel->width = ui_px(24);
            rel->height = ui_px(22);
            if (locked) rel->flags |= UI_DISABLED;
            if (!locked && ui_clicked(app, rel) && ctrl->preview_reload) ctrl->preview_reload();
        }
        if (params->middle_budget >= 212) {
            StrBuf xkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&xkb, "ap_rst_%u", params->instance_id);
            UIWidget *rst = ui_button(app, sb_cstr_out(&xkb), "Restart");
            ui_apply_role(rst, UI_ROLE_QUIET);
            rst->width = ui_px(56);
            rst->height = ui_px(22);
            rst->tooltip = "Fresh restart (resets AppState and reruns setup())";
            if (locked) rst->flags |= UI_DISABLED;
            if (!locked && ui_clicked(app, rst) && ctrl->preview_restart) ctrl->preview_restart();
        }
        if (params->middle_budget >= 242) {
            StrBuf nkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&nkb, "ap_win_%u", params->instance_id);
            UIWidget *nw = ui_icon_button(app, sb_cstr_out(&nkb), UI_ICON_FLOAT, UI_ROLE_QUIET,
                                          "Pop out applet into its own OS window");
            nw->width = ui_px(24);
            nw->height = ui_px(22);
            if (locked) nw->flags |= UI_DISABLED;
            if (!locked && ui_clicked(app, nw) && ctrl->launch_window) {
                ctrl->launch_window(v->preview_app_path);
            }
        }
        if (params->middle_budget >= 272) {
            StrBuf skb = sb_from_buf(key, sizeof(key));
            sb_fmt(&skb, "ap_stop_%u", params->instance_id);
            UIWidget *stop = ui_icon_button(app, sb_cstr_out(&skb), UI_ICON_CLOSE, UI_ROLE_QUIET,
                                            "Stop embedded applet preview");
            stop->width = ui_px(24);
            stop->height = ui_px(22);
            if (locked) stop->flags |= UI_DISABLED;
            if (!locked && ui_clicked(app, stop) && ctrl->preview_unload) {
                state->focused = 0;
                ctrl->preview_unload();
            }
        }
        if (params->middle_budget >= 352) {
            StrBuf fkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&fkb, "ap_stat_%u", params->instance_id);
            if (v->preview_error[0]) {
                UIWidget *st = ui_button(app, sb_cstr_out(&fkb), "Stale \xc2\xb7 g%d", v->preview_gen);
                ui_apply_role(st, UI_ROLE_DANGER);
                st->width = ui_text_size();
                st->height = ui_px(22);
                st->pad_x = 6.0f;
                st->flags |= UI_BOLD;
                ui_tooltip(app, st, "Compile failed (running previous gen %d):\n%s\nClick to retry",
                           v->preview_gen, v->preview_error);
                if (locked) st->flags |= UI_DISABLED;
                if (!locked && ui_clicked(app, st) && ctrl->preview_reload) ctrl->preview_reload();
            } else {
                UIWidget *st = ui_label(app, sb_cstr_out(&fkb),
                                        state->focused ? "\xe2\x97\x8f Focused \xc2\xb7 g%d" : "Live \xc2\xb7 g%d",
                                        v->preview_gen);
                st->width = ui_text_size();
                st->height = ui_px(22);
                st->pad_x = 4.0f;
                st->color = state->focused ? th->ok : th->text_muted;
            }
        }
    }

    ui_end(app);
    return 1;
}

static void pv_draw_error_card(AppState *state, App *app, const HostControlAPI *ctrl,
                               const HostControlView *v, u32 inst, i32 pane_h, i32 locked) {
    const UITheme *th = ui_theme();
    char key[64];
    state->focused = 0;

    StrBuf ckb = sb_from_buf(key, sizeof(key));
    sb_fmt(&ckb, "ap_err_card_%u", inst);
    UIWidget *card = ui_column(app, sb_cstr_out(&ckb));
    card->width = ui_fill();
    card->height = ui_fill();
    card->padding = 16.0f;
    card->gap = 10;
    card->flags |= UI_DRAW_BACKGROUND;
    card->background = th->panel_bg;
    ui_begin(app, card);

    StrBuf hkb = sb_from_buf(key, sizeof(key));
    sb_fmt(&hkb, "ap_err_hdr_%u", inst);
    UIWidget *hdr = ui_row(app, sb_cstr_out(&hkb));
    hdr->width = ui_fill();
    hdr->height = ui_px(24);
    hdr->gap = 8;
    ui_begin(app, hdr);

    StrBuf tkb = sb_from_buf(key, sizeof(key));
    sb_fmt(&tkb, "ap_err_t_%u", inst);
    UIWidget *title = ui_label(app, sb_cstr_out(&tkb), "Compile failed \xc2\xb7 %s",
                               v->preview_app_name[0] ? v->preview_app_name : v->preview_app_path);
    title->width = ui_fill();
    title->height = ui_px(24);
    title->flags |= UI_BOLD | UI_ELLIPSIS;
    title->color = th->err;

    StrBuf rkb = sb_from_buf(key, sizeof(key));
    sb_fmt(&rkb, "ap_err_retry_%u", inst);
    UIWidget *retry = ui_button(app, sb_cstr_out(&rkb), "Retry");
    ui_apply_role(retry, UI_ROLE_PRIMARY);
    retry->width = ui_px(64);
    retry->height = ui_px(24);
    if (locked) retry->flags |= UI_DISABLED;
    if (!locked && ui_clicked(app, retry) && ctrl->preview_reload) {
        ctrl->preview_reload();
    }

    StrBuf bkb = sb_from_buf(key, sizeof(key));
    sb_fmt(&bkb, "ap_err_back_%u", inst);
    UIWidget *back = ui_button(app, sb_cstr_out(&bkb), "Apps");
    ui_apply_role(back, UI_ROLE_QUIET);
    back->width = ui_px(54);
    back->height = ui_px(24);
    back->tooltip = "Clear error and return to applet list";
    if (locked) back->flags |= UI_DISABLED;
    if (!locked && ui_clicked(app, back) && ctrl->preview_unload) {
        ctrl->preview_unload();
    }
    ui_end(app);

    StrBuf wkb = sb_from_buf(key, sizeof(key));
    sb_fmt(&wkb, "ap_err_well_%u", inst);
    UIWidget *well = ui_column(app, sb_cstr_out(&wkb));
    well->width = ui_fill();
    well->height = ui_px((f32)Max(64, pane_h - 84));
    well->padding = 10.0f;
    well->radius = 4.0f;
    well->flags |= UI_DRAW_BACKGROUND;
    well->background = th->danger_bg;
    well->border = th->danger_border;
    ui_custom_draw(app, well, pv_draw_wrapped_error, v->preview_error, cstr_len(v->preview_error) + 1);

    ui_end(app);
}

static void pv_draw_catalog(AppState *state, App *app, const HostControlAPI *ctrl,
                            const HostControlView *v, u32 inst,
                            i32 pane_w, i32 pane_h, i32 can_scroll, i32 locked) {
    const UITheme *th = ui_theme();
    char key[64];
    state->focused = 0;

    const char *labels[HOST_APP_MAX];
    const char *paths[HOST_APP_MAX];
    i32 n_apps = pv_collect_previewable(v, labels, paths, NULL);

    StrBuf ekb = sb_from_buf(key, sizeof(key));
    sb_fmt(&ekb, "ap_empty_%u", inst);
    UIWidget *empty = ui_column(app, sb_cstr_out(&ekb));
    empty->width = ui_fill();
    empty->height = ui_fill();
    empty->padding = 16.0f;
    empty->gap = 8;
    ui_begin(app, empty);

    StrBuf hkb = sb_from_buf(key, sizeof(key));
    sb_fmt(&hkb, "ap_cat_hdr_%u", inst);
    UIWidget *hdr = ui_row(app, sb_cstr_out(&hkb));
    hdr->width = ui_fill();
    hdr->height = ui_px(22);
    hdr->gap = 8;
    ui_begin(app, hdr);

    StrBuf tkb = sb_from_buf(key, sizeof(key));
    sb_fmt(&tkb, "ap_et_%u", inst);
    UIWidget *t = ui_label(app, sb_cstr_out(&tkb), "Live Applet Preview");
    t->width = ui_text_size();
    t->height = ui_px(22);
    t->flags |= UI_BOLD;
    t->color = th->text;

    StrBuf ckb = sb_from_buf(key, sizeof(key));
    sb_fmt(&ckb, "ap_ec_%u", inst);
    UIWidget *cnt = ui_label(app, sb_cstr_out(&ckb), "%d %s", n_apps, n_apps == 1 ? "applet" : "applets");
    cnt->width = ui_fill();
    cnt->height = ui_px(22);
    cnt->color = th->text_dim;
    ui_end(app);

    StrBuf skb = sb_from_buf(key, sizeof(key));
    sb_fmt(&skb, "ap_es_%u", inst);
    UIWidget *sub = ui_label(app, sb_cstr_out(&skb),
        "Run any FastC applet embedded with live hot-reload, or pop it out into a native window.");
    sub->width = ui_fill();
    sub->height = ui_px(18);
    sub->flags |= UI_ELLIPSIS;
    sub->color = th->text_muted;

    StrBuf sepk = sb_from_buf(key, sizeof(key));
    sb_fmt(&sepk, "ap_cat_sep_%u", inst);
    ui_separator_h(app, sb_cstr_out(&sepk));

    i32 row_h = 34;
    i32 list_h = Max(row_h, pane_h - 96);
    i32 vis_rows = Max(1, list_h / (row_h + 2));
    i32 max_scroll = Max(0, n_apps - vis_rows);
    if (can_scroll && !locked && app->input.wheel_y != 0.0f) {
        state->scroll_idx -= (i32)(app->input.wheel_y > 0.0f ? 1 : -1);
    }
    state->scroll_idx = Clamp(0, state->scroll_idx, max_scroll);

    if (n_apps == 0) {
        StrBuf nkb = sb_from_buf(key, sizeof(key));
        sb_fmt(&nkb, "ap_none_%u", inst);
        UIWidget *none = ui_label(app, sb_cstr_out(&nkb), "No other applets discovered under apps/*.");
        none->width = ui_fill();
        none->color = th->text_muted;
    } else {
        i32 end_i = Min(n_apps, state->scroll_idx + vis_rows);
        b32 show_path = (pane_w >= 340);
        for (i32 i = state->scroll_idx; i < end_i; ++i) {
            StrBuf rkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&rkb, "ap_qrow_%u_%d", inst, i);
            UIWidget *qrow = ui_row(app, sb_cstr_out(&rkb));
            qrow->width = ui_fill();
            qrow->height = ui_px((f32)row_h);
            qrow->pad_x = 8.0f;
            qrow->pad_y = 4.0f;
            qrow->gap = 8;
            qrow->radius = 3.0f;
            qrow->flags |= UI_DRAW_BACKGROUND;
            qrow->background = (i & 1) ? th->sunken_bg : th->panel_bg;
            qrow->border = th->seam;
            ui_begin(app, qrow);

            StrBuf nkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&nkb, "ap_qname_%u_%d", inst, i);
            UIWidget *nlbl = ui_label(app, sb_cstr_out(&nkb), "%s", labels[i]);
            nlbl->width = show_path ? ui_px(118) : ui_fill();
            nlbl->height = ui_px(24);
            nlbl->flags |= UI_BOLD | UI_ELLIPSIS;
            nlbl->color = th->text;

            if (show_path) {
                StrBuf pkb = sb_from_buf(key, sizeof(key));
                sb_fmt(&pkb, "ap_qpath_%u_%d", inst, i);
                UIWidget *plbl = ui_label(app, sb_cstr_out(&pkb), "%s", paths[i]);
                plbl->width = ui_fill();
                plbl->height = ui_px(24);
                plbl->flags |= UI_MONO | UI_ELLIPSIS;
                plbl->color = th->text_dim;
            }

            StrBuf lkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&lkb, "ap_ql_%u_%d", inst, i);
            UIWidget *run_btn = ui_button(app, sb_cstr_out(&lkb), "Run");
            ui_apply_role(run_btn, UI_ROLE_SECONDARY);
            run_btn->icon = UI_ICON_PLAY;
            run_btn->width = ui_px(64);
            run_btn->height = ui_px(24);
            run_btn->tooltip = "Run applet live inside this pane";
            if (locked) run_btn->flags |= UI_DISABLED;
            if (!locked && ui_clicked(app, run_btn) && ctrl->preview_load) {
                ctrl->preview_load(paths[i]);
            }

            StrBuf wkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&wkb, "ap_qw_%u_%d", inst, i);
            UIWidget *win_btn = ui_icon_button(app, sb_cstr_out(&wkb), UI_ICON_FLOAT, UI_ROLE_QUIET,
                                               "Launch applet in a separate OS window");
            win_btn->width = ui_px(24);
            win_btn->height = ui_px(24);
            if (locked) win_btn->flags |= UI_DISABLED;
            if (!locked && ui_clicked(app, win_btn) && ctrl->launch_window) {
                ctrl->launch_window(paths[i]);
            }
            ui_end(app);
        }
    }

    ui_end(app);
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
    ui_begin(app, root);

    if (!ctrl || !v) {
        UIWidget *u = ui_label(app, "ap_unavail", "Host Control API unavailable.");
        u->padding = 14.0f;
        u->color = th->text_muted;
        ui_end(app);
        return;
    }

    if (!v->preview_active && v->preview_error[0]) {
        pv_draw_error_card(state, app, ctrl, v, inst, params->h, params->locked);
        ui_end(app);
        return;
    }

    i32 can_interact = params->can_interact && !params->locked && !ui_pointer_in_popup(app);
    i32 in_pane = (app->input.mouse_x >= (f32)params->x &&
                   app->input.mouse_x < (f32)(params->x + params->w) &&
                   app->input.mouse_y >= (f32)params->y &&
                   app->input.mouse_y < (f32)(params->y + params->h));

    if (!v->preview_active) {
        pv_draw_catalog(state, app, ctrl, v, inst, params->w, params->h, can_interact && in_pane, params->locked);
        ui_end(app);
        return;
    }

    /* Inline non-blocking compile-error strip when a previous gen stays live underneath. */
    i32 top_chrome_h = 0;
    if (v->preview_error[0]) {
        b32 retry_clicked = 0;
        StrBuf tkb = sb_from_buf(key, sizeof(key));
        sb_fmt(&tkb, "ap_err_bar_%u", inst);
        ui_toast_bar(app, sb_cstr_out(&tkb), v->preview_error, UI_ROLE_DANGER,
                     "Retry", &retry_clicked, NULL);
        if (!params->locked && retry_clicked && ctrl->preview_reload) {
            ctrl->preview_reload();
        }
        top_chrome_h = 28;
    }

    i32 status_h = (params->h >= 120) ? 22 : 0;
    i32 canvas_y = params->y + top_chrome_h;
    i32 canvas_h = Max(8, params->h - top_chrome_h - status_h);
    i32 in_canvas = (app->input.mouse_x >= (f32)params->x &&
                     app->input.mouse_x < (f32)(params->x + params->w) &&
                     app->input.mouse_y >= (f32)canvas_y &&
                     app->input.mouse_y < (f32)(canvas_y + canvas_h));

    if (mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT)) {
        if (can_interact && in_canvas) state->focused = 1;
        else if (!in_pane) state->focused = 0;
    }
    if (!params->can_interact || params->locked) state->focused = 0;

    /* Embedded live applet surface (exact canvas bounds). */
    StrBuf skb = sb_from_buf(key, sizeof(key));
    sb_fmt(&skb, "ap_canvas_%u", inst);
    UIWidget *canvas = ui_column(app, sb_cstr_out(&skb));
    canvas->width = ui_fill();
    canvas->height = ui_px((f32)canvas_h);
    ui_begin(app, canvas);
    if (ctrl->preview_draw) {
        i32 want = ctrl->preview_draw(app, params->x, canvas_y, params->w, canvas_h,
                                      state->focused, can_interact && in_canvas);
        if (want) params->want_redraw = 1;
    }
    ui_end(app);

    /* Subtle Tufte bottom status strip: focus cue, generation, and live viewport size. */
    if (status_h > 0) {
        StrBuf fkb = sb_from_buf(key, sizeof(key));
        sb_fmt(&fkb, "ap_foot_%u", inst);
        UIWidget *foot = ui_row(app, sb_cstr_out(&fkb));
        foot->width = ui_fill();
        foot->height = ui_px((f32)status_h);
        foot->pad_x = 8.0f;
        foot->pad_y = 2.0f;
        foot->gap = 8;
        foot->flags |= UI_DRAW_BACKGROUND;
        foot->background = th->chrome_bg;
        foot->border = th->seam;
        ui_begin(app, foot);

        StrBuf lkb = sb_from_buf(key, sizeof(key));
        sb_fmt(&lkb, "ap_fmsg_%u", inst);
        const char *app_lbl = v->preview_app_name[0] ? v->preview_app_name : "applet";
        UIWidget *flbl = ui_label(app, sb_cstr_out(&lkb),
                                  state->focused
                                      ? "\xe2\x97\x8f %s \xc2\xb7 keyboard focused (click outside to release)"
                                      : "%s \xc2\xb7 click canvas for keyboard focus",
                                  app_lbl);
        flbl->width = ui_fill();
        flbl->height = ui_px(18);
        flbl->flags |= UI_ELLIPSIS;
        flbl->color = state->focused ? th->ok : th->text_muted;

        StrBuf dkb = sb_from_buf(key, sizeof(key));
        sb_fmt(&dkb, "ap_fdim_%u", inst);
        UIWidget *dim = ui_label(app, sb_cstr_out(&dkb), "%dx%d \xc2\xb7 g%d",
                                 params->w, canvas_h, v->preview_gen);
        dim->width = ui_text_size();
        dim->height = ui_px(18);
        dim->flags |= UI_MONO;
        dim->color = th->text_dim;
        ui_end(app);
    }

    ui_end(app);
}
