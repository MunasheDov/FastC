internal void mp_draw_updater_modal(App *app, AppState *st) {
    const UITheme *th = ui_theme();
    const UpdaterAPI *u = (app->host && app->host->updater) ? app->host->updater : NULL;
    const UpdaterView *uv = u ? u->view : NULL;

    char title_buf[96];
    cstr_fmt(title_buf, sizeof(title_buf), mp_t(st, MP_STR_MODAL_UPD_TITLE),
             (uv && uv->current_version[0]) ? uv->current_version : "0.1.0");

    i32 sw = Max(200, app->input.screen_w);
    i32 sh = Max(200, app->input.screen_h);
    i32 mw = Clamp(Min(560, sw - 20), sw - 32, 560);
    i32 mh = Clamp(Min(380, sh - 20), sh - 24, 380);
    b32 compact = (mh < 310);
    f32 row_h = compact ? 22.0f : 28.0f;
    f32 ctrl_h = compact ? 20.0f : 26.0f;

    b32 upd_open = 1;
    ui_push_font_px(app, 14.0f);
    if (!ui_modal_begin(app, "mp_upd_modal", (f32)mw, (f32)mh, title_buf, &upd_open)) {
        mp_dismiss_menus_and_previews(st);
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        ui_pop_font_px(app);
        return;
    }

    if (!u || !uv) {
        UIWidget *na = ui_label(app, "mp_upd_na", "%s", mp_t(st, MP_STR_MODAL_UPD_NOT_LINKED));
        na->color = th->text_muted;
        ui_modal_end(app);
        ui_pop_font_px(app);
        if (!upd_open) {
            mp_dismiss_menus_and_previews(st);
            st->modal = MODAL_NONE;
            ui_focus(app, NULL);
        }
        return;
    }

    UIWidget *upd_body = ui_column(app, "mp_upd_body");
    upd_body->width = ui_fill();
    upd_body->height = ui_fill();
    upd_body->gap = compact ? 2.0f : 6.0f;
    ui_begin(app, upd_body);

    if (!st->upd_url_loaded) {
        s8_copy_z(s8_from_cstr(uv->feed_url), st->upd_url_buf, sizeof(st->upd_url_buf));
        s8_copy_z(s8_from_cstr(uv->access_token), st->upd_tok_buf, sizeof(st->upd_tok_buf));
        st->upd_url_loaded = 1;
    }

    /* Status summary */
    if (uv->rolled_back) {
        UIWidget *rb = ui_label(app, "mp_upd_rb",
                                mp_t(st, MP_STR_MODAL_UPD_ROLLED_BACK),
                                uv->rolled_back_from);
        rb->font_px = 12.5f;
        rb->color = th->warn;
    }

    const char *st_text = uv->configured
        ? mp_t(st, MP_STR_MODAL_UPD_IDLE_CFG)
        : mp_t(st, MP_STR_MODAL_UPD_IDLE_UNCFG);
    DrawColor st_col = th->text_muted;
    char st_dyn[192];
    if (uv->state == UPDATER_CHECKING) {
        st_text = mp_t(st, MP_STR_MODAL_UPD_CHECKING);
        st_col = th->text;
    } else if (uv->state == UPDATER_UP_TO_DATE) {
        st_text = mp_t(st, MP_STR_MODAL_UPD_UP_TO_DATE);
        st_col = th->ok;
    } else if (uv->state == UPDATER_AVAILABLE) {
        u64 sz = uv->using_delta ? uv->delta_size : uv->full_size;
        cstr_fmt(st_dyn, sizeof(st_dyn), mp_t(st, MP_STR_MODAL_UPD_AVAIL),
                 uv->available_version, (f64)sz / 1024.0,
                 uv->using_delta ? "zstd delta" : "zstd");
        st_text = st_dyn;
        st_col = th->ok;
    } else if (uv->state == UPDATER_DOWNLOADING) {
        i32 pct = uv->download_total > 0
            ? (i32)((uv->download_bytes * 100u) / uv->download_total)
            : 0;
        cstr_fmt(st_dyn, sizeof(st_dyn), mp_t(st, MP_STR_MODAL_UPD_DL_PROG),
                 uv->available_version, pct,
                 (f64)uv->download_bytes / 1024.0, (f64)uv->download_total / 1024.0);
        st_text = st_dyn;
        st_col = th->text;
    } else if (uv->state == UPDATER_APPLYING) {
        st_text = mp_t(st, MP_STR_MODAL_UPD_APPLYING);
        st_col = th->text;
    } else if (uv->state == UPDATER_READY_RESTART) {
        cstr_fmt(st_dyn, sizeof(st_dyn), mp_t(st, MP_STR_MODAL_UPD_READY_MSG),
                 uv->available_version);
        st_text = st_dyn;
        st_col = th->ok;
    } else if (uv->state == UPDATER_ERROR) {
        st_text = uv->error[0] ? uv->error : mp_t(st, MP_STR_MODAL_UPD_FAILED);
        st_col = th->err;
    }

    UIWidget *st_lbl = ui_label(app, "mp_upd_st", "%s", st_text);
    st_lbl->width = ui_fill();
    st_lbl->flags |= UI_ELLIPSIS;
    st_lbl->font_px = 13.0f;
    st_lbl->color = st_col;

    if (uv->notes[0] && (uv->state == UPDATER_AVAILABLE || uv->state == UPDATER_DOWNLOADING ||
                         uv->state == UPDATER_READY_RESTART)) {
        UIWidget *n_lbl = ui_label(app, "mp_upd_notes", mp_t(st, MP_STR_MODAL_UPD_NOTES), uv->notes);
        n_lbl->width = ui_fill();
        n_lbl->font_px = 12.5f;
        n_lbl->color = th->text_muted;
        n_lbl->flags |= UI_ELLIPSIS;
    }

    /* Editable Feed URL override (blank uses baked default GitHub Releases feed). */
    UIWidget *ulbl = ui_label(app, "mp_upd_url_lbl", "%s",
        uv->fallback_url[0]
            ? mp_t(st, MP_STR_MODAL_UPD_URL_OVR)
            : mp_t(st, MP_STR_MODAL_UPD_URL_DIRECT));
    ulbl->width = ui_fill();
    ulbl->flags |= UI_ELLIPSIS;
    ulbl->font_px = 12.0f;
    ulbl->color = th->text_dim;

    UIWidget *url_row = ui_row(app, "mp_upd_url_row");
    url_row->width = ui_fill();
    url_row->height = ui_px(row_h);
    url_row->gap = 6;
    ui_begin(app, url_row);
    {
        UIWidget *utb = ui_textbox(app, "mp_upd_url_tb", st->upd_url_buf, (i32)sizeof(st->upd_url_buf));
        utb->width = ui_fill();
        utb->height = ui_px(ctrl_h);
        utb->font_px = 12.5f;

        if (st->upd_url_buf[0] || uv->feed_url[0]) {
            UIWidget *clb = ui_button(app, "mp_upd_clear_url", "%s", mp_t(st, MP_STR_BTN_CLEAR));
            ui_apply_role(clb, UI_ROLE_SECONDARY);
            clb->height = ui_px(ctrl_h);
            if (ui_clicked(app, clb)) {
                undo_push(app, st->upd_url_buf, sizeof(st->upd_url_buf));
                st->upd_url_buf[0] = '\0';
                undo_commit(app);
                if (u->set_feed_url) u->set_feed_url("");
            }
        }

        UIWidget *svb = ui_button(app, "mp_upd_save_url", "%s", mp_t(st, MP_STR_BTN_SAVE));
        ui_apply_role(svb, UI_ROLE_SECONDARY);
        svb->height = ui_px(ctrl_h);
        if (ui_clicked(app, svb)) {
            if (u->set_feed_url) u->set_feed_url(st->upd_url_buf);
            if (u->set_access_token) u->set_access_token(st->upd_tok_buf);
        }
    }
    ui_end(app);

    /* Optional Per-User Access Key (sent only to self-hosted server, never GitHub) */
    UIWidget *klbl = ui_label(app, "mp_upd_tok_lbl", "%s", mp_t(st, MP_STR_MODAL_UPD_TOK_LBL));
    klbl->width = ui_fill();
    klbl->flags |= UI_ELLIPSIS;
    klbl->font_px = 12.0f;
    klbl->color = th->text_dim;

    UIWidget *tok_row = ui_row(app, "mp_upd_tok_row");
    tok_row->width = ui_fill();
    tok_row->height = ui_px(row_h);
    tok_row->gap = 6;
    ui_begin(app, tok_row);
    {
        UIWidget *ktb = ui_textbox(app, "mp_upd_tok_tb", st->upd_tok_buf, (i32)sizeof(st->upd_tok_buf));
        ktb->width = ui_fill();
        ktb->height = ui_px(ctrl_h);
        ktb->font_px = 12.5f;

        if (st->upd_tok_buf[0] || uv->access_token[0]) {
            UIWidget *ctb = ui_button(app, "mp_upd_clear_tok", "%s", mp_t(st, MP_STR_BTN_CLEAR));
            ui_apply_role(ctb, UI_ROLE_SECONDARY);
            ctb->height = ui_px(ctrl_h);
            if (ui_clicked(app, ctb)) {
                undo_push(app, st->upd_tok_buf, sizeof(st->upd_tok_buf));
                st->upd_tok_buf[0] = '\0';
                undo_commit(app);
                if (u->set_access_token) u->set_access_token("");
            }
        }
    }
    ui_end(app);

    if (uv->active_source_url[0]) {
        UIWidget *src_l = ui_label(app, "mp_upd_src", mp_t(st, MP_STR_MODAL_UPD_SRC), uv->active_source_url);
        src_l->width = ui_fill();
        src_l->flags |= UI_MONO | UI_ELLIPSIS;
        src_l->font_px = 11.5f;
        src_l->color = th->text_dim;
    } else if (uv->fallback_url[0]) {
        UIWidget *src_l = ui_label(app, "mp_upd_src", mp_t(st, MP_STR_MODAL_UPD_DEF), uv->fallback_url);
        src_l->width = ui_fill();
        src_l->flags |= UI_MONO | UI_ELLIPSIS;
        src_l->font_px = 11.5f;
        src_l->color = th->text_dim;
    }

    /* Auto-check toggle */
    b32 ac = uv->auto_check;
    UIWidget *ac_cb = ui_checkbox(app, "mp_upd_auto_cb", &ac, mp_t(st, MP_STR_MODAL_UPD_AUTO_CB));
    ac_cb->font_px = 12.5f;
    if (ac != uv->auto_check && u->set_auto_check) {
        u->set_auto_check(ac);
    }

    ui_end(app); /* mp_upd_body */

    /* Action buttons */
    UIWidget *act_row = ui_row(app, "mp_upd_acts");
    act_row->width = ui_fill();
    act_row->height = ui_px(row_h);
    act_row->gap = 8;
    ui_begin(app, act_row);
    {
        UIWidget *sp = ui_column(app, "mp_upd_sp");
        sp->width = ui_fill();
        sp->height = ui_px(row_h);

        if (uv->state == UPDATER_DOWNLOADING || uv->state == UPDATER_CHECKING) {
            UIWidget *cb = ui_button(app, "mp_upd_cancel", "%s", mp_t(st, MP_STR_BTN_CANCEL));
            ui_apply_role(cb, UI_ROLE_SECONDARY);
            cb->height = ui_px(ctrl_h);
            if (ui_clicked(app, cb) && u->cancel) u->cancel();
        } else if (uv->state == UPDATER_READY_RESTART) {
            UIWidget *rb = ui_button(app, "mp_upd_restart", "%s", mp_t(st, MP_STR_MODAL_UPD_RESTART));
            ui_apply_role(rb, UI_ROLE_PRIMARY);
            rb->height = ui_px(ctrl_h);
            if (ui_clicked(app, rb) && u->apply_and_restart) u->apply_and_restart();
        } else if (uv->state == UPDATER_AVAILABLE) {
            UIWidget *db = ui_button(app, "mp_upd_dl", "%s", mp_t(st, MP_STR_MODAL_UPD_DOWNLOAD));
            ui_apply_role(db, UI_ROLE_PRIMARY);
            db->height = ui_px(ctrl_h);
            if (ui_clicked(app, db) && u->download) u->download();
        } else {
            UIWidget *chk = ui_button(app, "mp_upd_chk", "%s", mp_t(st, MP_STR_MODAL_UPD_CHECK));
            ui_apply_role(chk, UI_ROLE_PRIMARY);
            chk->height = ui_px(ctrl_h);
            if (ui_clicked(app, chk)) {
                if (u->set_feed_url && !cstr_eq(st->upd_url_buf, uv->feed_url)) {
                    u->set_feed_url(st->upd_url_buf);
                }
                if (u->set_access_token && !cstr_eq(st->upd_tok_buf, uv->access_token)) {
                    u->set_access_token(st->upd_tok_buf);
                }
                if (u->check_now) u->check_now();
            }
        }
    }
    ui_end(app);

    ui_modal_end(app);
    ui_pop_font_px(app);
    if (!upd_open) {
        mp_dismiss_menus_and_previews(st);
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
    }
}
