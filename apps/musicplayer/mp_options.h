internal b32 mp_draw_options_modal(App *app, AppState *st, const MediaAPI *m) {
    const UITheme *th = ui_theme();
    ui_push_font_px(app, 14.0f);
    i32 sw = Max(200, app->input.screen_w);
    i32 sh = Max(200, app->input.screen_h);
    i32 mw = Clamp(Min(380, sw - 20), sw - 48, 430);
    i32 mh = Clamp(Min(320, sh - 20), sh - 32, 356);
    b32 compact = (mh < 300);

    b32 opt_open = 1;
    if (!ui_modal_begin(app, "mp_m_options", (f32)mw, (f32)mh, mp_t(st, MP_STR_MODAL_OPT_TITLE), &opt_open)) {
        mp_dismiss_menus_and_previews(st);
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        ui_pop_font_px(app);
        return 0;
    }

    b32 live_changed = 0;
    const f32 lbl_w = compact ? 88.0f : 110.0f;
    const f32 row_h = compact ? 22.0f : 28.0f;
    const f32 cb_h  = compact ? 18.0f : 24.0f;
    const f32 foot_h = compact ? 22.0f : 26.0f;

    UIWidget *opt_body = ui_column(app, "mp_opt_body");
    opt_body->width = ui_fill();
    opt_body->height = ui_fill();
    opt_body->gap = compact ? 2.0f : 6.0f;
    ui_begin(app, opt_body);

    /* Theme (live-preview, localized) */
    i32 prev_theme_pre = st->theme_preview;
    const char *theme_labels[UI_THEME_COUNT] = {
        mp_t(st, MP_STR_THEME_SLATE_DARK),
        mp_t(st, MP_STR_THEME_PAPER_LIGHT),
        mp_t(st, MP_STR_THEME_MIDNIGHT),
        mp_t(st, MP_STR_THEME_HIGH_CONTRAST),
    };
    UIWidget *r_th = ui_row(app, "mp_opt_r_th");
    r_th->width = ui_fill();
    r_th->height = ui_px(row_h);
    r_th->gap = 8;
    ui_begin(app, r_th);
    {
        UIWidget *l = ui_label(app, "mp_opt_l_th", "%s", mp_t(st, MP_STR_OPT_THEME_LBL));
        l->width = ui_px(lbl_w);
        l->height = ui_px(row_h);
        l->color = th->text_muted;

        ui_push_size(app, ui_fill(), ui_px(row_h));
        b32 th_comm = 0;
        ui_theme_dropdown_ex(app, "mp_theme_dd", &st->theme_idx, &st->theme_preview,
                             theme_labels, mp_t(st, MP_STR_TIP_THEME), &th_comm);
        ui_pop_size(app);
        if (th_comm) {
            st->theme_last = st->theme_idx;
            if (m && m->set_theme_id) m->set_theme_id(st->theme_idx);
        }
    }
    ui_end(app);
    if (st->theme_preview != prev_theme_pre || st->theme_idx != st->theme_last) live_changed = 1;

    /* Font Size (live-preview, pinned to 14px) */
    i32 prev_font_pre = st->font_preview_idx;
    UIWidget *r_fn = ui_row(app, "mp_opt_r_fn");
    r_fn->width = ui_fill();
    r_fn->height = ui_px(row_h);
    r_fn->gap = 8;
    ui_begin(app, r_fn);
    {
        UIWidget *l = ui_label(app, "mp_opt_l_fn", "%s", mp_t(st, MP_STR_OPT_FONT_LBL));
        l->width = ui_px(lbl_w);
        l->height = ui_px(row_h);
        l->color = th->text_muted;

        UIWidget *font_dd = ui_dropdown(app, "mp_font_dd", &st->font_idx, &st->font_preview_idx,
                                        MP_FONT_LABELS, MP_FONT_COUNT);
        font_dd->width = ui_fill();
        font_dd->height = ui_px(row_h);
        font_dd->tooltip = mp_t(st, MP_STR_TIP_FONT);
    }
    ui_end(app);
    if (st->font_preview_idx != prev_font_pre || st->font_idx != st->last_font_idx) live_changed = 1;

    /* Language (live-preview, native endonyms) */
    i32 prev_lang_pre = st->lang_preview_idx;
    i32 prev_lang_idx = st->lang_idx;
    UIWidget *r_lg = ui_row(app, "mp_opt_r_lg");
    r_lg->width = ui_fill();
    r_lg->height = ui_px(row_h);
    r_lg->gap = 8;
    ui_begin(app, r_lg);
    {
        UIWidget *l = ui_label(app, "mp_opt_l_lg", "%s", mp_t(st, MP_STR_OPT_LANG_LBL));
        l->width = ui_px(lbl_w);
        l->height = ui_px(row_h);
        l->color = th->text_muted;

        UIWidget *lang_dd = ui_dropdown(app, "mp_lang_dd", &st->lang_idx, &st->lang_preview_idx,
                                        mp_i18n_names(), mp_i18n_count());
        lang_dd->width = ui_fill();
        lang_dd->height = ui_px(row_h);
        lang_dd->tooltip = mp_t(st, MP_STR_TIP_LANG);
    }
    ui_end(app);
    if (st->lang_idx != prev_lang_idx) {
        i32 next_lang = Clamp(0, st->lang_idx, mp_i18n_count() - 1);
        st->lang_idx = next_lang;
        st->last_lang_idx = next_lang;
        st->lang_preview_idx = next_lang;
        if (m && m->set_lang) m->set_lang(mp_i18n_code(next_lang));
    }
    if (st->lang_preview_idx != prev_lang_pre || st->lang_idx != prev_lang_idx) live_changed = 1;

    ui_separator_h(app, "mp_opt_sep1");

    /* Playback & UI Toggles (all persisted + undoable) */
    b32 norm_val = st->normalize ? 1 : 0;
    UIWidget *cb_norm = ui_checkbox(app, "mp_norm", &norm_val, mp_t(st, MP_STR_OPT_NORM_CB));
    cb_norm->width = ui_fill();
    cb_norm->height = ui_px(cb_h);
    cb_norm->tooltip = st->normalize ? mp_t(st, MP_STR_TIP_NORM_ON) : mp_t(st, MP_STR_TIP_NORM_OFF);
    if (norm_val != (st->normalize ? 1 : 0)) {
        undo_push(app, &st->normalize, sizeof(st->normalize));
        st->normalize = norm_val ? 1 : 0;
        st->last_normalize = st->normalize;
        undo_commit(app);
        if (m && m->set_normalize) m->set_normalize(st->normalize);
    }

    b32 ap_val = st->autoplay_on_launch ? 1 : 0;
    UIWidget *cb_ap = ui_checkbox(app, "mp_opt_autoplay", &ap_val, mp_t(st, MP_STR_OPT_AUTOPLAY_CB));
    cb_ap->width = ui_fill();
    cb_ap->height = ui_px(cb_h);
    if (ap_val != (st->autoplay_on_launch ? 1 : 0)) {
        undo_push(app, &st->autoplay_on_launch, sizeof(st->autoplay_on_launch));
        st->autoplay_on_launch = ap_val ? 1 : 0;
        st->last_autoplay_on_launch = st->autoplay_on_launch;
        undo_commit(app);
        if (m && m->set_autoplay) m->set_autoplay(st->autoplay_on_launch);
    }

    b32 sb_val = st->show_seek_btns ? 1 : 0;
    UIWidget *cb_sb = ui_checkbox(app, "mp_opt_seek_btns", &sb_val, mp_t(st, MP_STR_OPT_SEEK_BTNS_CB));
    cb_sb->width = ui_fill();
    cb_sb->height = ui_px(cb_h);
    if (sb_val != (st->show_seek_btns ? 1 : 0)) {
        undo_push(app, &st->show_seek_btns, sizeof(st->show_seek_btns));
        st->show_seek_btns = sb_val ? 1 : 0;
        st->last_show_seek_btns = st->show_seek_btns;
        undo_commit(app);
        if (m && m->set_show_seek_btns) m->set_show_seek_btns(st->show_seek_btns);
    }

    ui_end(app); /* mp_opt_body */
    ui_separator_h(app, "mp_opt_sep2");

    /* Bottom action row: MIDI SoundFonts settings + Done */
    UIWidget *frow = ui_row(app, "mp_opt_foot");
    frow->width = ui_fill();
    frow->height = ui_px(foot_h + 2.0f);
    frow->gap = 8;
    ui_begin(app, frow);
    {
        UIWidget *midi_btn = ui_button(app, "mp_opt_midi", "%s", mp_t(st, MP_STR_OPT_MIDI_BTN));
        ui_apply_role(midi_btn, UI_ROLE_SECONDARY);
        midi_btn->height = ui_px(foot_h);
        if (ui_clicked(app, midi_btn)) {
            mp_open_soundfonts_modal(st, m);
        }

        UIWidget *sp = ui_column(app, "mp_opt_sp");
        sp->width = ui_fill();
        sp->height = ui_px(foot_h);

        UIWidget *done_btn = ui_button(app, "mp_opt_done", "%s", mp_t(st, MP_STR_BTN_DONE));
        ui_apply_role(done_btn, UI_ROLE_PRIMARY);
        done_btn->height = ui_px(foot_h);
        if (ui_clicked(app, done_btn)) opt_open = 0;
    }
    ui_end(app);

    ui_modal_end(app);
    ui_pop_font_px(app);
    if (!opt_open && st->modal == MODAL_OPTIONS) {
        mp_dismiss_menus_and_previews(st);
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
    }
    return live_changed;
}
