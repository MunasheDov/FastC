#include "fastc.h"
#include "app_state.h"

/* Shared Host Control Panel plugin:
 * - Discovered & recent apps catalog with Preview in Panel / New OS Window / Switch Here
 * - Exact multi-line launch, compile, and runtime diagnostics (never generic errors)
 * - Structured, filterable Host Event Log
 */

static void hc_panel_box(UIWidget *w, i32 width, i32 height, f32 pad, DrawColor bg) {
    w->width = width ? ui_px((f32)width) : ui_fill();
    w->height = height ? ui_px((f32)height) : ui_fill();
    w->padding = pad;
    w->gap = 0;
    w->flags |= UI_DRAW_BACKGROUND;
    w->background = bg;
}

static i32 hc_match_filter(u8 level, i32 filter) {
    if (filter == 1) return level == HOST_LOG_ERROR;
    if (filter == 2) return level == HOST_LOG_WARN;
    if (filter == 3) return level == HOST_LOG_INFO;
    return 1;
}

static void hc_draw_wrapped_error(App *app, DrawRect bounds, void *data) {
    const char *text = (const char *)data;
    if (!text || !text[0] || bounds.w <= 16 || bounds.h <= 12) return;
    DrawColor fg = draw_color(255, 176, 166, 255);
    i32 approx_chars = Max(18, (i32)((f32)(bounds.w - 8) / 7.6f));
    i32 line_h = 16;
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
    state->log_filter = 0;
    state->log_scroll = 0;
    state->app_scroll = 0;
}

i32 plugin_viewer_caps(ViewerCap *out_cap) {
    if (!out_cap) return 0;
    MemoryZero(out_cap, sizeof(*out_cap));
    s8_copy_z(s8_lit("host_control"), out_cap->scheme, sizeof(out_cap->scheme));
    s8_copy_z(s8_lit("Host Control"), out_cap->label, sizeof(out_cap->label));
    out_cap->accepts = VIEWER_CAP_PROJECT_ROOT;
    out_cap->base_priority = 12;
    return 1;
}

i32 plugin_draw_header(AppState *state, App *app, PluginPaneHeaderParams *params) {
    (void)state;
    if (!app || !params) return 0;
    const HostControlAPI *ctrl = (app->host && app->host->control) ? app->host->control : NULL;
    const HostControlView *v = ctrl ? ctrl->view : NULL;
    i32 locked = params->locked;

    char key[64];
    StrBuf kb = sb_from_buf(key, sizeof(key));
    sb_fmt(&kb, "hc_hdr_%u", params->instance_id);
    UIWidget *row = ui_row(app, sb_cstr_out(&kb));
    row->width = ui_children_size();
    row->height = ui_px(24);
    row->gap = 6;
    ui_begin(app, row);

    if (v && params->middle_budget >= 280) {
        StrBuf sb = sb_from_buf(key, sizeof(key));
        sb_fmt(&sb, "hc_stat_%u", params->instance_id);
        UIWidget *st = ui_label(app, sb_cstr_out(&sb), "%s · gen %d",
                                v->active_app_name[0] ? v->active_app_name : "app",
                                v->active_gen);
        st->height = ui_px(24);
        st->color = ui_theme()->text_muted;
    }

    if (ctrl && params->middle_budget >= 110) {
        StrBuf rb = sb_from_buf(key, sizeof(key));
        sb_fmt(&rb, "hc_ref_%u", params->instance_id);
        UIWidget *ref_btn = ui_button(app, sb_cstr_out(&rb), "Refresh");
        ui_apply_role(ref_btn, UI_ROLE_QUIET);
        ref_btn->width = ui_px(64);
        ref_btn->height = ui_px(22);
        ref_btn->tooltip = "Rescan apps/* and recent apps";
        if (locked) ref_btn->flags |= UI_DISABLED;
        if (!locked && ui_clicked(app, ref_btn) && ctrl->refresh_apps) ctrl->refresh_apps();
    }

    if (ctrl && params->middle_budget >= 200) {
        StrBuf xkb = sb_from_buf(key, sizeof(key));
        sb_fmt(&xkb, "hc_rst_%u", params->instance_id);
        UIWidget *rst_btn = ui_button(app, sb_cstr_out(&xkb), "Restart App");
        ui_apply_role(rst_btn, UI_ROLE_QUIET);
        rst_btn->width = ui_px(86);
        rst_btn->height = ui_px(22);
        rst_btn->tooltip = "Restart active Host app from fresh state (resets AppState and reruns setup())";
        if (locked) rst_btn->flags |= UI_DISABLED;
        if (!locked && ui_clicked(app, rst_btn) && ctrl->restart_app) ctrl->restart_app();
    }

    if (ctrl && params->middle_budget >= 310) {
        StrBuf ob = sb_from_buf(key, sizeof(key));
        sb_fmt(&ob, "hc_ov_%u", params->instance_id);
        UIWidget *ov_btn = ui_button(app, sb_cstr_out(&ob), "Host Overlay");
        ui_apply_role(ov_btn, UI_ROLE_SECONDARY);
        ov_btn->width = ui_px(96);
        ov_btn->height = ui_px(22);
        ov_btn->tooltip = "Open Host Control Overlay (Ctrl+Alt+P)";
        if (locked) ov_btn->flags |= UI_DISABLED;
        if (!locked && ui_clicked(app, ov_btn) && ctrl->open_overlay) ctrl->open_overlay();
    }

    ui_end(app);
    return 1;
}

static void hc_draw_apps_card(AppState *state, App *app, const HostControlAPI *ctrl,
                              const HostControlView *v, u32 inst, i32 card_w, i32 card_h, i32 locked) {
    const UITheme *th = ui_theme();
    char key[64];
    StrBuf kb = sb_from_buf(key, sizeof(key));
    sb_fmt(&kb, "hc_apps_%u", inst);
    UIWidget *card = ui_column(app, sb_cstr_out(&kb));
    hc_panel_box(card, card_w, card_h, 10.0f, th->panel_bg);
    card->border = th->border;
    card->radius = 4.0f;
    card->gap = 6;
    ui_begin(app, card);

    StrBuf hkb = sb_from_buf(key, sizeof(key));
    sb_fmt(&hkb, "hc_apps_hdr_%u", inst);
    UIWidget *hdr = ui_label(app, sb_cstr_out(&hkb), "Applications (%u)", v->app_count);
    hdr->height = ui_px(20);
    hdr->flags |= UI_BOLD;
    hdr->color = th->text;

    i32 list_h = Max(60, card_h - 46);
    i32 row_h = 48;
    i32 vis_rows = Max(1, list_h / (row_h + 4));
    i32 max_scroll = Max(0, (i32)v->app_count - vis_rows);
    state->app_scroll = Clamp(0, state->app_scroll, max_scroll);

    StrBuf lkb = sb_from_buf(key, sizeof(key));
    sb_fmt(&lkb, "hc_app_list_%u", inst);
    UIWidget *list = ui_column(app, sb_cstr_out(&lkb));
    list->width = ui_fill();
    list->height = ui_px((f32)list_h);
    list->gap = 4;
    ui_begin(app, list);

    if (v->app_count == 0) {
        StrBuf ekb = sb_from_buf(key, sizeof(key));
        sb_fmt(&ekb, "hc_no_apps_%u", inst);
        UIWidget *empty = ui_label(app, sb_cstr_out(&ekb), "No apps discovered in apps/*");
        empty->color = th->text_muted;
    } else {
        i32 end_i = Min((i32)v->app_count, state->app_scroll + vis_rows);
        for (i32 i = state->app_scroll; i < end_i; ++i) {
            const HostAppEntry *e = &v->apps[i];
            StrBuf rkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&rkb, "hc_app_r_%u_%d", inst, i);
            UIWidget *row = ui_row(app, sb_cstr_out(&rkb));
            row->width = ui_fill();
            row->height = ui_px((f32)row_h);
            row->padding = 6.0f;
            row->gap = 6;
            row->radius = 3.0f;
            row->flags |= UI_DRAW_BACKGROUND;
            row->background = e->is_active ? draw_color(34, 48, 66, 255) : th->control_bg;
            row->border = e->is_active ? th->focus_border : th->border;
            ui_begin(app, row);

            StrBuf nkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&nkb, "hc_app_n_%u_%d", inst, i);
            UIWidget *info = ui_column(app, sb_cstr_out(&nkb));
            info->width = ui_fill();
            info->height = ui_px(36);
            info->gap = 0;
            ui_begin(app, info);

            StrBuf tkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&tkb, "hc_app_t_%u_%d", inst, i);
            const char *badge = e->is_active ? "  [active]" : (e->is_recent ? "  [recent]" : "");
            UIWidget *title = ui_label(app, sb_cstr_out(&tkb), "%s%s", e->name, badge);
            title->width = ui_fill();
            title->height = ui_px(18);
            title->flags |= UI_BOLD | UI_ELLIPSIS;
            title->color = e->is_active ? draw_color(142, 224, 196, 255) : th->text;

            StrBuf pkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&pkb, "hc_app_p_%u_%d", inst, i);
            UIWidget *path_lbl = ui_label(app, sb_cstr_out(&pkb), "%s", e->path);
            path_lbl->width = ui_fill();
            path_lbl->height = ui_px(18);
            path_lbl->flags |= UI_ELLIPSIS;
            path_lbl->color = th->text_dim;
            ui_end(app);

            /* Action buttons: Preview | New Win | Switch */
            StrBuf pvkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&pvkb, "hc_pv_%u_%d", inst, i);
            UIWidget *pv_btn = ui_button(app, sb_cstr_out(&pvkb), "Preview");
            ui_apply_role(pv_btn, UI_ROLE_SECONDARY);
            pv_btn->width = ui_px(64);
            pv_btn->height = ui_px(24);
            pv_btn->tooltip = e->is_active
                ? "Cannot embed active host app inside itself — use New Win"
                : "Run this applet live inside an Applet Preview panel";
            if (locked || e->is_active) pv_btn->flags |= UI_DISABLED;
            if (!locked && !e->is_active && ui_clicked(app, pv_btn)) {
                if (ctrl->preview_load) ctrl->preview_load(e->path);
                if (app->host && app->host->plugin_publish) {
                    app->host->plugin_publish("host_control", "open_preview");
                }
            }

            StrBuf nwkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&nwkb, "hc_nw_%u_%d", inst, i);
            UIWidget *nw_btn = ui_button(app, sb_cstr_out(&nwkb), "New Win");
            ui_apply_role(nw_btn, UI_ROLE_QUIET);
            nw_btn->width = ui_px(66);
            nw_btn->height = ui_px(24);
            nw_btn->tooltip = "Launch applet in a separate OS window";
            if (locked) nw_btn->flags |= UI_DISABLED;
            if (!locked && ui_clicked(app, nw_btn) && ctrl->launch_window) {
                ctrl->launch_window(e->path);
            }

            if (card_w >= 380) {
                StrBuf swkb = sb_from_buf(key, sizeof(key));
                sb_fmt(&swkb, "hc_sw_%u_%d", inst, i);
                UIWidget *sw_btn = ui_button(app, sb_cstr_out(&swkb), e->is_active ? "Restart" : "Switch");
                ui_apply_role(sw_btn, UI_ROLE_QUIET);
                sw_btn->width = ui_px(58);
                sw_btn->height = ui_px(24);
                sw_btn->tooltip = e->is_active
                    ? "Restart this active app from fresh state (resets AppState and reruns setup())"
                    : "Switch this Host window to this app";
                if (locked) sw_btn->flags |= UI_DISABLED;
                if (!locked && ui_clicked(app, sw_btn)) {
                    if (e->is_active) {
                        if (ctrl->restart_app) ctrl->restart_app();
                    } else if (ctrl->switch_app) {
                        ctrl->switch_app(e->path);
                    }
                }
            }

            ui_end(app);
        }
    }
    ui_end(app);
    ui_end(app);
}

static void hc_draw_log_card(AppState *state, App *app, const HostControlView *v,
                             u32 inst, i32 card_w, i32 card_h, i32 hovered, i32 locked) {
    const UITheme *th = ui_theme();
    char key[64];
    StrBuf kb = sb_from_buf(key, sizeof(key));
    sb_fmt(&kb, "hc_log_%u", inst);
    UIWidget *card = ui_column(app, sb_cstr_out(&kb));
    hc_panel_box(card, card_w, card_h, 10.0f, th->panel_bg);
    card->border = th->border;
    card->radius = 4.0f;
    card->gap = 6;
    ui_begin(app, card);

    StrBuf hkb = sb_from_buf(key, sizeof(key));
    sb_fmt(&hkb, "hc_log_hdr_%u", inst);
    UIWidget *hdr = ui_row(app, sb_cstr_out(&hkb));
    hdr->width = ui_fill();
    hdr->height = ui_px(24);
    hdr->gap = 4;
    ui_begin(app, hdr);

    StrBuf tkb = sb_from_buf(key, sizeof(key));
    sb_fmt(&tkb, "hc_log_t_%u", inst);
    UIWidget *title = ui_label(app, sb_cstr_out(&tkb), "Host Event Log (%u)", v->event_total);
    title->width = ui_fill();
    title->height = ui_px(24);
    title->flags |= UI_BOLD | UI_ELLIPSIS;
    title->color = th->text;

    static const char *const FLT_LABELS[4] = { "All", "Err", "Warn", "Info" };
    for (i32 f = 0; f < 4; ++f) {
        StrBuf fkb = sb_from_buf(key, sizeof(key));
        sb_fmt(&fkb, "hc_flt_%u_%d", inst, f);
        UIWidget *fb = ui_button(app, sb_cstr_out(&fkb), "%s", FLT_LABELS[f]);
        ui_apply_role(fb, state->log_filter == f ? UI_ROLE_SECONDARY : UI_ROLE_QUIET);
        fb->width = ui_px(42);
        fb->height = ui_px(22);
        if (locked) fb->flags |= UI_DISABLED;
        if (!locked && ui_clicked(app, fb)) {
            state->log_filter = f;
            state->log_scroll = 0;
        }
    }
    ui_end(app);

    i32 filtered_idx[HOST_EVENT_MAX];
    i32 filtered_n = 0;
    for (i32 k = (i32)v->event_count - 1; k >= 0; --k) {
        if (hc_match_filter(v->events[k].level, state->log_filter)) {
            filtered_idx[filtered_n++] = k;
        }
    }

    i32 list_h = Max(48, card_h - 52);
    i32 row_h = 20;
    i32 vis_rows = Max(1, list_h / row_h);
    i32 max_scroll = Max(0, filtered_n - vis_rows);
    if (hovered && !locked && app->input.wheel_y != 0.0f) {
        state->log_scroll -= (i32)(app->input.wheel_y * 2.0f);
    }
    state->log_scroll = Clamp(0, state->log_scroll, max_scroll);

    StrBuf lkb = sb_from_buf(key, sizeof(key));
    sb_fmt(&lkb, "hc_log_rows_%u", inst);
    UIWidget *rows = ui_column(app, sb_cstr_out(&lkb));
    rows->width = ui_fill();
    rows->height = ui_px((f32)list_h);
    rows->gap = 0;
    ui_begin(app, rows);

    if (filtered_n == 0) {
        StrBuf ekb = sb_from_buf(key, sizeof(key));
        sb_fmt(&ekb, "hc_log_empty_%u", inst);
        UIWidget *empty = ui_label(app, sb_cstr_out(&ekb), "No matching host events.");
        empty->color = th->text_muted;
    } else {
        i32 end_i = Min(filtered_n, state->log_scroll + vis_rows);
        for (i32 r = state->log_scroll; r < end_i; ++r) {
            const HostEventEntry *e = &v->events[filtered_idx[r]];
            StrBuf rkb = sb_from_buf(key, sizeof(key));
            sb_fmt(&rkb, "hc_ev_%u_%d", inst, r);
            const char *lv = e->level == HOST_LOG_ERROR ? "ERR "
                           : e->level == HOST_LOG_WARN  ? "WARN" : "INFO";
            UIWidget *lbl = ui_label(app, sb_cstr_out(&rkb), "%6.1fs %s [%-7s] %s",
                                     e->time_sec, lv, e->category, e->message);
            lbl->width = ui_fill();
            lbl->height = ui_px((f32)row_h);
            lbl->flags |= UI_MONO | UI_ELLIPSIS;
            lbl->color = e->level == HOST_LOG_ERROR ? draw_color(255, 152, 142, 255)
                       : e->level == HOST_LOG_WARN  ? draw_color(246, 204, 120, 255)
                       : th->text_muted;
            lbl->tooltip = e->message;
        }
    }
    ui_end(app);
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
    sb_fmt(&kb, "hc_root_%u", inst);
    UIWidget *root = ui_column(app, sb_cstr_out(&kb));
    hc_panel_box(root, params->w, params->h, 10.0f, th->canvas_bg);
    root->gap = 10;
    ui_begin(app, root);

    if (!ctrl || !v) {
        UIWidget *unavail = ui_label(app, "hc_unavail", "Host Control API unavailable in this runtime.");
        unavail->color = th->text_muted;
        ui_end(app);
        return;
    }

    i32 avail_w = Max(120, params->w - 20);
    i32 avail_h = Max(120, params->h - 20);

    const char *err_text = v->last_error_detail[0] ? v->last_error_detail : v->preview_error;
    const char *err_title = v->last_error_detail[0]
        ? (v->last_error_title[0] ? v->last_error_title : "Host Launch / Runtime Error")
        : "Applet Preview Error";

    if (err_text && err_text[0]) {
        i32 err_h = Min(132, Max(84, avail_h / 4));
        StrBuf ekb = sb_from_buf(key, sizeof(key));
        sb_fmt(&ekb, "hc_err_%u", inst);
        UIWidget *err_box = ui_column(app, sb_cstr_out(&ekb));
        hc_panel_box(err_box, avail_w, err_h, 8.0f, draw_color(52, 26, 28, 255));
        err_box->border = draw_color(224, 96, 92, 255);
        err_box->radius = 4.0f;
        err_box->gap = 4;
        ui_begin(app, err_box);

        StrBuf ehkb = sb_from_buf(key, sizeof(key));
        sb_fmt(&ehkb, "hc_err_hdr_%u", inst);
        UIWidget *ehdr = ui_row(app, sb_cstr_out(&ehkb));
        ehdr->width = ui_fill();
        ehdr->height = ui_px(22);
        ui_begin(app, ehdr);

        StrBuf etkb = sb_from_buf(key, sizeof(key));
        sb_fmt(&etkb, "hc_err_t_%u", inst);
        UIWidget *et = ui_label(app, sb_cstr_out(&etkb), "%s", err_title);
        et->width = ui_fill();
        et->height = ui_px(22);
        et->flags |= UI_BOLD | UI_ELLIPSIS;
        et->color = draw_color(255, 134, 126, 255);

        if (v->last_error_detail[0]) {
            StrBuf ckb = sb_from_buf(key, sizeof(key));
            sb_fmt(&ckb, "hc_err_clr_%u", inst);
            UIWidget *clr = ui_button(app, sb_cstr_out(&ckb), "Dismiss");
            ui_apply_role(clr, UI_ROLE_QUIET);
            clr->width = ui_px(60);
            clr->height = ui_px(20);
            if (!params->locked && ui_clicked(app, clr) && ctrl->clear_error) ctrl->clear_error();
        }
        ui_end(app);

        StrBuf ebkb = sb_from_buf(key, sizeof(key));
        sb_fmt(&ebkb, "hc_err_b_%u", inst);
        UIWidget *ebody = ui_column(app, sb_cstr_out(&ebkb));
        ebody->width = ui_fill();
        ebody->height = ui_px((f32)Max(24, err_h - 42));
        ui_custom_draw(app, ebody, hc_draw_wrapped_error, err_text, cstr_len(err_text) + 1);
        ui_end(app);

        avail_h = Max(80, avail_h - err_h - 10);
    }

    if (avail_w >= 680) {
        StrBuf bkb = sb_from_buf(key, sizeof(key));
        sb_fmt(&bkb, "hc_cols_%u", inst);
        UIWidget *cols = ui_row(app, sb_cstr_out(&bkb));
        cols->width = ui_px((f32)avail_w);
        cols->height = ui_px((f32)avail_h);
        cols->gap = 10;
        ui_begin(app, cols);

        i32 left_w = (avail_w - 10) * 44 / 100;
        i32 right_w = avail_w - 10 - left_w;
        hc_draw_apps_card(state, app, ctrl, v, inst, left_w, avail_h, params->locked);
        hc_draw_log_card(state, app, v, inst, right_w, avail_h, params->hovered, params->locked);
        ui_end(app);
    } else {
        i32 top_h = (avail_h - 10) * 52 / 100;
        i32 bot_h = Max(60, avail_h - 10 - top_h);
        hc_draw_apps_card(state, app, ctrl, v, inst, avail_w, top_h, params->locked);
        hc_draw_log_card(state, app, v, inst, avail_w, bot_h, params->hovered, params->locked);
    }

    ui_end(app);
}
