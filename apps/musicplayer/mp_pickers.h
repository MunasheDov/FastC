/* Shared folder/SoundFont selection and scrolling; callers own Tab and activation. */
internal void mp_picker_list_scroll(App *app, AppState *st, UIWidget *pbox, i32 count, i32 max_rows) {
    b32 pbox_focused = ui_is_focused(app, pbox);
    if (count > 0) {
        b32 kb_moved = 0;
        if (key_down_or_repeat(&app->input, KEY_DOWN)) {
            st->modal_choice = (st->modal_choice + 1) % count;
            kb_moved = 1;
        }
        if (key_down_or_repeat(&app->input, KEY_UP)) {
            st->modal_choice = (st->modal_choice + count - 1) % count;
            kb_moved = 1;
        }
        if (key_down_or_repeat(&app->input, KEY_PAGEDOWN)) {
            st->modal_choice = Min(count - 1, st->modal_choice + Max(1, max_rows - 1));
            kb_moved = 1;
        }
        if (key_down_or_repeat(&app->input, KEY_PAGEUP)) {
            st->modal_choice = Max(0, st->modal_choice - Max(1, max_rows - 1));
            kb_moved = 1;
        }
        if (!pbox_focused && key_went_down(&app->input, KEY_HOME)) {
            st->modal_choice = 0;
            kb_moved = 1;
        }
        if (!pbox_focused && key_went_down(&app->input, KEY_END)) {
            st->modal_choice = count - 1;
            kb_moved = 1;
        }
        st->modal_choice = Clamp(0, st->modal_choice, count - 1);
        if (kb_moved) {
            if (st->modal_choice < st->modal_scroll) st->modal_scroll = st->modal_choice;
            if (st->modal_choice >= st->modal_scroll + max_rows) st->modal_scroll = st->modal_choice - max_rows + 1;
        }
        st->modal_scroll = Clamp(0, st->modal_scroll, Max(0, count - max_rows));
    } else {
        st->modal_choice = 0;
        st->modal_scroll = 0;
    }
    if (app->input.wheel_y != 0.0f && count > max_rows) {
        f32 lines = get_scroll_lines(&app->input, max_rows);
        st->modal_scroll = Clamp(0, st->modal_scroll - (i32)(app->input.wheel_y * lines), count - max_rows);
    }
}

internal void mp_draw_folder_modal(App *app, AppState *st, const MediaAPI *m, const MediaView *v) {
    const UITheme *th = ui_theme();
    ui_push_font_px(app, 14.0f);
    f32 fpx = 14.0f;
    i32 m_ctrl_h = 26;
    i32 m_row_h  = 24;
    i32 m_meta_h = 20;
    i32 cancel_w = Max(64, (i32)(ui_measure_text_px(app, FONT_REGULAR, fpx, mp_t(st, MP_STR_BTN_CANCEL), -1) + 20.0f));
    i32 open_w   = Max(64, (i32)(ui_measure_text_px(app, FONT_REGULAR, fpx, mp_t(st, MP_STR_BTN_OPEN), -1) + 20.0f));

    i32 sw = Max(480, app->input.screen_w);
    i32 sh = Max(360, app->input.screen_h);
    i32 fw = Clamp(360, sw - 40, 560);
    i32 chrome_h = 37 + 24 + m_ctrl_h + m_ctrl_h + m_meta_h + 24;
    i32 max_rows = Clamp(3, (sh - chrome_h - 60) / m_row_h, 12);
    i32 count = (i32)Min(v->browse_count, (u32)MEDIA_BROWSE_MAX);
    i32 vis_rows = Min(max_rows, Max(1, count));
    i32 fh = Clamp(240, chrome_h + vis_rows * m_row_h, sh - 32);

    b32 modal_alive = 1;
    if (!ui_modal_begin(app, "mp_m_folder", (f32)fw, (f32)fh, mp_t(st, MP_STR_MODAL_FOLDER_TITLE), &modal_alive)) {
        mp_dismiss_menus_and_previews(st);
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        ui_pop_font_px(app);
        return;
    }

    /* Path Input + Parent Button Row */
    UIWidget *prow = ui_row(app, "mp_mf_prow");
    prow->width = ui_fill();
    prow->height = ui_px((f32)(m_ctrl_h + 2));
    prow->gap = 6;
    ui_begin(app, prow);

    UIWidget *up_btn = ui_button(app, "mp_mf_up", "..");
    ui_apply_role(up_btn, UI_ROLE_SECONDARY);
    up_btn->width = ui_px((f32)Max(32, m_ctrl_h + 6));
    up_btn->height = ui_px((f32)m_ctrl_h);
    up_btn->tooltip = mp_t(st, MP_STR_TIP_PARENT_DIR);
    if (ui_clicked(app, up_btn)) {
        mp_parent_dir(st->picker_path, sizeof(st->picker_path));
        st->modal_choice = 0;
        st->modal_scroll = 0;
        if (m->browse_dir) m->browse_dir(st->picker_path);
        s8_copy_z(s8_from_cstr(st->picker_path), st->last_browse_sent, sizeof(st->last_browse_sent));
    }

    UIWidget *pbox = ui_textbox(app, "mp_picker_path", st->picker_path, (i32)sizeof(st->picker_path));
    pbox->width = ui_fill();
    pbox->height = ui_px((f32)m_ctrl_h);
    pbox->background = th->sunken_bg;
    pbox->border = th->border;
    pbox->flags |= UI_MONO;
    if (st->modal_focus_req) {
        ui_focus(app, pbox);
        st->modal_focus_req = 0;
    }
    if (!cstr_eq(st->picker_path, st->last_browse_sent)) {
        s8_copy_z(s8_from_cstr(st->picker_path), st->last_browse_sent, sizeof(st->last_browse_sent));
        st->modal_choice = 0;
        st->modal_scroll = 0;
        if (m->browse_dir) m->browse_dir(st->picker_path);
    }
    ui_end(app);

    /* Status / summary line */
    char info[128];
    if (v->browse_valid) {
        MpStrId fid = (v->browse_audio_count == 1u)
            ? ((v->browse_count == 1u) ? MP_STR_MODAL_FOLDER_META_1A1S : MP_STR_MODAL_FOLDER_META_1A)
            : ((v->browse_count == 1u) ? MP_STR_MODAL_FOLDER_META_1S : MP_STR_MODAL_FOLDER_META);
        cstr_fmt(info, sizeof(info), mp_t(st, fid),
                 v->browse_audio_count, v->browse_count);
    } else {
        MpStrId mid = (v->browse_count == 1u) ? MP_STR_MODAL_FOLDER_MATCH_ONE : MP_STR_MODAL_FOLDER_MATCH_MANY;
        cstr_fmt(info, sizeof(info), mp_t(st, mid), v->browse_count);
    }
    UIWidget *meta = ui_label(app, "mp_mf_meta", "%s", info);
    meta->width = ui_fill();
    meta->height = ui_px((f32)m_meta_h);
    meta->flags |= UI_ELLIPSIS;
    meta->color = th->text_muted;

    /* Keyboard navigation inside folder list (Home/End stay with filepath when focused) */
    mp_picker_list_scroll(app, st, pbox, count, max_rows);

    b32 descend_selected = key_went_down(&app->input, KEY_TAB) && count > 0;
    i32 descend_idx = st->modal_choice;

    UIWidget *list = ui_column(app, "mp_mf_list");
    list->width = ui_fill();
    list->height = ui_fill();
    list->gap = 0;
    ui_begin(app, list);
    if (count == 0) {
        UIWidget *none = ui_label(app, "mp_mf_none", "%s", mp_t(st, MP_STR_MODAL_FOLDER_NONE));
        none->width = ui_fill();
        none->height = ui_px((f32)m_row_h);
        none->color = th->text_dim;
    } else {
        i32 end_i = Min(count, st->modal_scroll + max_rows);
        for (i32 i = st->modal_scroll; i < end_i; ++i) {
            char bk[32];
            cstr_fmt(bk, sizeof(bk), "mp_bdir_%d", i - st->modal_scroll);
            UIWidget *b = ui_button(app, bk, "%s", v->browse_entries[i]);
            ui_apply_role(b, UI_ROLE_QUIET);
            b->width = ui_fill();
            b->height = ui_px((f32)m_row_h);
            b->icon = UI_ICON_FOLDER;
            b->pad_x = 6.0f;
            b->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            if (i == st->modal_choice) b->background = th->row_selected;
            if (ui_clicked(app, b)) {
                descend_selected = 1;
                descend_idx = i;
            }
        }
    }
    ui_end(app);

    /* Action Row */
    UIWidget *frow = ui_row(app, "mp_mf_acts");
    frow->width = ui_fill();
    frow->height = ui_px((f32)m_ctrl_h);
    frow->gap = 6;
    ui_begin(app, frow);

    UIWidget *fsp = ui_column(app, "mp_mf_sp");
    fsp->width = ui_fill();
    fsp->height = ui_px((f32)m_ctrl_h);

    UIWidget *cancel_btn = ui_button(app, "mp_mf_cancel", "%s", mp_t(st, MP_STR_BTN_CANCEL));
    ui_apply_role(cancel_btn, UI_ROLE_SECONDARY);
    cancel_btn->width = ui_px((f32)cancel_w);
    cancel_btn->height = ui_px((f32)m_ctrl_h);
    cancel_btn->tooltip = mp_t(st, MP_STR_TIP_CLOSE_DIALOG);

    UIWidget *open_btn = ui_button(app, "mp_mf_open", "%s", mp_t(st, MP_STR_BTN_OPEN));
    ui_apply_role(open_btn, UI_ROLE_PRIMARY);
    open_btn->width = ui_px((f32)open_w);
    open_btn->height = ui_px((f32)m_ctrl_h);
    open_btn->tooltip = mp_t(st, MP_STR_TIP_FOLDER_OPEN);
    if (!v->browse_valid) open_btn->flags |= UI_DISABLED;
    ui_end(app);

    ui_modal_end(app);
    ui_pop_font_px(app);

    if (!modal_alive || ui_clicked(app, cancel_btn)) {
        mp_dismiss_menus_and_previews(st);
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        return;
    }
    if (descend_selected && descend_idx >= 0 && descend_idx < count) {
        char next_path[512];
        usize bdir_len = (usize)cstr_len(v->browse_dir);
        if (bdir_len > 0 && v->browse_dir[bdir_len - 1] == '/') {
            cstr_fmt(next_path, sizeof(next_path), "%s%s", v->browse_dir, v->browse_entries[descend_idx]);
        } else {
            cstr_fmt(next_path, sizeof(next_path), "%s/%s", v->browse_dir, v->browse_entries[descend_idx]);
        }
        mp_copy_utf8_trunc(next_path, st->picker_path, sizeof(st->picker_path));
        mp_copy_utf8_trunc(next_path, st->last_browse_sent, sizeof(st->last_browse_sent));
        st->modal_choice = 0;
        st->modal_scroll = 0;
        if (m->browse_dir) m->browse_dir(st->picker_path);
        return;
    }
    if ((ui_clicked(app, open_btn) || key_went_down(&app->input, KEY_ENTER)) && v->browse_valid) {
        if (v->music_dir[0] && !cstr_eq(v->browse_dir, v->music_dir)) {
            mp_record_media_undo(app, st);
            undo_commit(app);
        }
        if (m->set_dir) m->set_dir(v->browse_dir);
        mp_dismiss_menus_and_previews(st);
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
    }
}
