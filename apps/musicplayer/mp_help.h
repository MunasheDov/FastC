internal void mp_help_section_title(App *app, const char *key, const char *title, b32 compact) {
    const UITheme *th = ui_theme();
    UIWidget *lbl = ui_label(app, key, "%s", title);
    lbl->width = ui_fill();
    lbl->height = ui_px(compact ? 18.0f : 20.0f);
    lbl->font_px = compact ? 11.5f : 12.0f;
    lbl->flags |= UI_BOLD | UI_ELLIPSIS;
    lbl->color = th->ok;
}

internal void mp_help_key_row(App *app, const char *rk, const char *kk, const char *dk,
                              const char *keycap, const char *desc, b32 compact) {
    const UITheme *th = ui_theme();
    f32 rh = compact ? 22.0f : 26.0f;
    f32 ih = compact ? 20.0f : 24.0f;
    UIWidget *row = ui_row(app, rk);
    row->width = ui_fill();
    row->height = ui_px(rh);
    row->gap = compact ? 8.0f : 10.0f;
    ui_begin(app, row);
    {
        UIWidget *kp = ui_label(app, kk, "%s", keycap);
        kp->width = ui_px(compact ? 100.0f : 112.0f);
        kp->height = ui_px(ih);
        kp->pad_x = 6.0f;
        kp->font_px = compact ? 11.5f : 12.0f;
        kp->flags |= UI_MONO | UI_ALIGN_CENTER | UI_DRAW_BACKGROUND | UI_ELLIPSIS;
        kp->background = th->chrome_bg;
        kp->border = th->seam;
        kp->color = th->text;

        UIWidget *dl = ui_label(app, dk, "%s", desc);
        dl->width = ui_fill();
        dl->height = ui_px(ih);
        dl->font_px = compact ? 12.0f : 13.0f;
        dl->flags |= UI_ELLIPSIS;
        dl->color = th->text_muted;
    }
    ui_end(app);
}

internal void mp_help_tip_line(App *app, const char *key, const char *text, b32 compact) {
    const UITheme *th = ui_theme();
    UIWidget *tl = ui_label(app, key, "\xe2\x80\xa2  %s", text);
    tl->width = ui_fill();
    tl->height = ui_px(compact ? 20.0f : 24.0f);
    tl->font_px = compact ? 12.0f : 13.0f;
    tl->flags |= UI_ELLIPSIS;
    tl->color = th->text_muted;
}

internal void mp_draw_help_modal(App *app, AppState *st) {
    const UITheme *th = ui_theme();
    ui_push_font_px(app, 14.0f);
    i32 sw = Max(500, app->input.screen_w);
    i32 sh = Max(380, app->input.screen_h);
    i32 mw = Clamp(560, sw - 48, 860);
    i32 mh = Clamp(440, sh - 36, 550);
    b32 compact = (mh < 530);

    b32 help_open = 1;
    if (!ui_modal_begin(app, "mp_m_help", (f32)mw, (f32)mh, mp_t(st, MP_STR_HELP_TITLE), &help_open)) {
        mp_dismiss_menus_and_previews(st);
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        ui_pop_font_px(app);
        return;
    }

    UIWidget *grid = ui_row(app, "mp_h_grid");
    grid->width = ui_fill();
    grid->height = ui_fill();
    grid->gap = compact ? 10.0f : 14.0f;
    ui_begin(app, grid);
    {
        /* Left Card: Core Controls & Organization */
        UIWidget *left = ui_column(app, "mp_h_left");
        left->width = ui_fill();
        left->height = ui_fill();
        left->padding = compact ? 10.0f : 16.0f;
        left->gap = compact ? 4.0f : 7.0f;
        left->flags |= UI_DRAW_BACKGROUND;
        left->background = th->sunken_bg;
        left->border = th->seam;
        ui_begin(app, left);
        {
            mp_help_section_title(app, "mp_h_s1", mp_t(st, MP_STR_HELP_SEC_PLAYBACK), compact);
            mp_help_key_row(app, "mp_hr_1", "mp_hk_1", "mp_hd_1", "Space / K", mp_t(st, MP_STR_HELP_PLAY_PAUSE), compact);
            mp_help_key_row(app, "mp_hr_2", "mp_hk_2", "mp_hd_2", "Left / Right", mp_t(st, MP_STR_HELP_SEEK5), compact);
            mp_help_key_row(app, "mp_hr_3", "mp_hk_3", "mp_hd_3", "Shift+N / P", mp_t(st, MP_STR_HELP_PREV_NEXT), compact);
            mp_help_key_row(app, "mp_hr_4", "mp_hk_4", "mp_hd_4", "Up / Down", mp_t(st, MP_STR_HELP_VOLUME), compact);
            mp_help_key_row(app, "mp_hr_5", "mp_hk_5", "mp_hd_5", "R  /  S", mp_t(st, MP_STR_HELP_REPEAT_SHUFFLE), compact);

            UIWidget *gap1 = ui_column(app, "mp_h_g1");
            gap1->width = ui_fill();
            gap1->height = ui_px(compact ? 6.0f : 12.0f);

            mp_help_section_title(app, "mp_h_s2", mp_t(st, MP_STR_HELP_SEC_LIBRARY), compact);
            mp_help_key_row(app, "mp_hr_6", "mp_hk_6", "mp_hd_6", "Ctrl+F / /", mp_t(st, MP_STR_HELP_FILTER), compact);
            mp_help_key_row(app, "mp_hr_7", "mp_hk_7", "mp_hd_7", "Gutter ->", mp_t(st, MP_STR_HELP_GUTTER_ADD), compact);
            mp_help_key_row(app, "mp_hr_8", "mp_hk_8", "mp_hd_8", "Drag Row", mp_t(st, MP_STR_HELP_REORDER), compact);
            mp_help_key_row(app, "mp_hr_9", "mp_hk_9", "mp_hd_9", "x  /  Del", mp_t(st, MP_STR_HELP_REMOVE), compact);
            mp_help_key_row(app, "mp_hr_10", "mp_hk_10", "mp_hd_10", "Ctrl+Z / Y", mp_t(st, MP_STR_HELP_UNDO), compact);
        }
        ui_end(app);

        /* Right Card: Drag & Drop, Audio Tools & Quick Access */
        UIWidget *right = ui_column(app, "mp_h_right");
        right->width = ui_fill();
        right->height = ui_fill();
        right->padding = compact ? 10.0f : 16.0f;
        right->gap = compact ? 3.0f : 5.0f;
        right->flags |= UI_DRAW_BACKGROUND;
        right->background = th->sunken_bg;
        right->border = th->seam;
        ui_begin(app, right);
        {
            mp_help_section_title(app, "mp_h_s3", mp_t(st, MP_STR_HELP_SEC_DROP), compact);
            mp_help_tip_line(app, "mp_ht_1", mp_t(st, MP_STR_HELP_DROP_LIB), compact);
            mp_help_tip_line(app, "mp_ht_2", mp_t(st, MP_STR_HELP_DROP_PL), compact);
            mp_help_tip_line(app, "mp_ht_3", mp_t(st, MP_STR_HELP_DROP_SF), compact);

            UIWidget *gap2 = ui_column(app, "mp_h_g2");
            gap2->width = ui_fill();
            gap2->height = ui_px(compact ? 6.0f : 10.0f);

            mp_help_section_title(app, "mp_h_s4", mp_t(st, MP_STR_HELP_SEC_CROP), compact);
            mp_help_tip_line(app, "mp_ht_4", mp_t(st, MP_STR_HELP_TIP_HOVER), compact);
            mp_help_tip_line(app, "mp_ht_5", mp_t(st, MP_STR_HELP_TIP_IO), compact);
            mp_help_tip_line(app, "mp_ht_6", mp_t(st, MP_STR_HELP_TIP_HDR), compact);
            mp_help_tip_line(app, "mp_ht_7", mp_t(st, MP_STR_HELP_TIP_MIDI), compact);

            UIWidget *gap3 = ui_column(app, "mp_h_g3");
            gap3->width = ui_fill();
            gap3->height = ui_px(compact ? 6.0f : 10.0f);

            mp_help_section_title(app, "mp_h_s5", mp_t(st, MP_STR_HELP_SEC_GENERAL), compact);
            mp_help_key_row(app, "mp_hr_11", "mp_hk_11", "mp_hd_11", "Ctrl+O", mp_t(st, MP_STR_HELP_OPEN_FOLDER), compact);
            mp_help_key_row(app, "mp_hr_12", "mp_hk_12", "mp_hd_12", "Ctrl+P", mp_t(st, MP_STR_HELP_PALETTE), compact);
            mp_help_key_row(app, "mp_hr_13", "mp_hk_13", "mp_hd_13", "F1  /  ?", mp_t(st, MP_STR_HELP_HELP), compact);
        }
        ui_end(app);
    }
    ui_end(app);

    UIWidget *frow = ui_row(app, "mp_h_foot");
    frow->width = ui_fill();
    frow->height = ui_px(26.0f);
    frow->gap = 8.0f;
    ui_begin(app, frow);
    {
        UIWidget *hint = ui_label(app, "mp_h_hint", "%s", mp_t(st, MP_STR_HELP_FOOT_HINT));
        hint->width = ui_fill();
        hint->height = ui_px(24.0f);
        hint->font_px = 12.0f;
        hint->color = th->text_dim;

        UIWidget *done = ui_button(app, "mp_h_done", "%s", mp_t(st, MP_STR_HELP_GOT_IT));
        ui_apply_role(done, UI_ROLE_PRIMARY);
        done->height = ui_px(26.0f);
        if (ui_clicked(app, done)) help_open = 0;
    }
    ui_end(app);

    ui_modal_end(app);
    ui_pop_font_px(app);
    if (!help_open && st->modal == MODAL_HELP) {
        mp_dismiss_menus_and_previews(st);
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
    }
}
