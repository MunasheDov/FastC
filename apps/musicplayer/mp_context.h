#pragma once

internal void mp_ctx_snapshot(AppState *st, const MediaAPI *m, const MediaView *v, const MediaRow *row) {
    st->ctx_in_playlist = row->in_playlist ? 1 : 0;
    st->ctx_missing = row->missing ? 1 : 0;
    st->ctx_has_crop = row->has_crop ? 1 : 0;
    st->ctx_is_external = row->is_external ? 1 : 0;
    st->ctx_format = (i32)row->format;
    st->ctx_year = (u32)row->year;
    st->ctx_sample_rate = row->sample_rate;
    st->ctx_file_size = row->file_size;
    st->ctx_duration_sec = row->duration_sec;
    st->ctx_crop_start_sec = row->crop_start_sec;
    st->ctx_crop_end_sec = row->crop_end_sec;
    st->ctx_created_sec = row->created_sec;
    st->ctx_modified_sec = row->modified_sec;
    s8_copy_z(s8_from_cstr(row->name), st->ctx_name, sizeof(st->ctx_name));
    s8_copy_z(s8_from_cstr(row->relpath), st->ctx_relpath, sizeof(st->ctx_relpath));
    s8_copy_z(s8_from_cstr(row->title), st->ctx_title, sizeof(st->ctx_title));
    s8_copy_z(s8_from_cstr(row->artist), st->ctx_artist, sizeof(st->ctx_artist));
    s8_copy_z(s8_from_cstr(row->album), st->ctx_album, sizeof(st->ctx_album));
    s8_copy_z(s8_from_cstr(row->genre), st->ctx_genre, sizeof(st->ctx_genre));
    s8_copy_z(s8_from_cstr(row->extra_tags), st->ctx_extra_tags, sizeof(st->ctx_extra_tags));
    char path[MEDIA_PATH_MAX * 2 + 4];
    path[0] = '\0';
    if (m && m->format_expected_path) {
        m->format_expected_path(v, row, path, sizeof(path));
    }
    if (!path[0]) s8_copy_z(s8_from_cstr(row->relpath), path, sizeof(path));
    s8_copy_z(s8_from_cstr(path), st->ctx_path, sizeof(st->ctx_path));
}

internal void mp_open_song_menu(AppState *st, const MediaAPI *m, const MediaView *v,
                                const MediaRow *row, i32 mx, i32 my) {
    if (!st || !row) return;
    st->col_menu_open = 0;
    mp_ctx_snapshot(st, m, v, row);
    st->song_menu_open = 1;
    st->song_menu_just_opened = 1;
    st->song_menu_x = mx;
    st->song_menu_y = my;
}

internal UIWidget *mp_song_menu_button(App *app, const char *key, const char *label, i32 row_h) {
    UIWidget *btn = ui_button(app, key, "%s", label);
    ui_apply_role(btn, UI_ROLE_QUIET);
    btn->width = ui_fill();
    btn->height = ui_px((f32)row_h);
    btn->pad_x = 6.0f;
    btn->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
    return btn;
}

internal void mp_draw_song_menu(App *app, AppState *st, const MediaAPI *m, b32 just_opened) {
    if (!st->song_menu_open) return;
    const UITheme *th = ui_theme();
    const f32 menu_fpx = 13.0f;
    ui_push_font_px(app, menu_fpx);

    const char *show_lbl = mp_t(st, MP_STR_CTX_SHOW_IN_FOLDER);
    const char *det_lbl = mp_t(st, MP_STR_CTX_DETAILS);
    f32 max_tw = Max(ui_measure_text_px(app, FONT_REGULAR, menu_fpx, show_lbl, -1),
                     ui_measure_text_px(app, FONT_REGULAR, menu_fpx, det_lbl, -1));
    i32 row_h = 24;
    i32 gap_px = 1;
    i32 pad_px = 4;
    i32 sw = Max(320, app->input.screen_w);
    i32 sh = Max(240, app->input.screen_h);
    i32 menu_w = Clamp(160, (i32)(max_tw + 0.999f) + pad_px * 2 + 18, Min(320, sw - 12));
    i32 menu_h = pad_px * 2 + row_h * 2 + gap_px;
    i32 mx0 = Clamp(6, st->song_menu_x, Max(6, sw - menu_w - 6));
    i32 my0 = Clamp(6, st->song_menu_y, Max(6, sh - menu_h - 6));

    b32 click_outside = !just_opened && !ui_dropdown_is_open(app) &&
                        (mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT) ||
                         mouse_button_went_down(&app->input, MOUSE_BUTTON_RIGHT)) &&
                        (app->input.mouse_x < (f32)mx0 || app->input.mouse_x >= (f32)(mx0 + menu_w) ||
                         app->input.mouse_y < (f32)my0 || app->input.mouse_y >= (f32)(my0 + menu_h));
    if (key_went_down(&app->input, KEY_ESCAPE) || click_outside) {
        st->song_menu_open = 0;
        ui_pop_font_px(app);
        return;
    }

    UIWidget *pop = ui_column(app, "mp_ctx_menu");
    pop->flags |= UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_SHADOW;
    pop->x = mx0;
    pop->y = my0;
    pop->width = ui_px((f32)menu_w);
    pop->height = ui_px((f32)menu_h);
    pop->padding = (f32)pad_px;
    pop->gap = (f32)gap_px;
    pop->background = th->popup_bg;
    pop->border = th->popup_border;
    pop->radius = 4.0f;
    ui_begin(app, pop);

    UIWidget *show_btn = mp_song_menu_button(app, "mp_ctx_show", show_lbl, row_h);
    if (ui_clicked(app, show_btn)) {
        st->song_menu_open = 0;
        if (m && m->reveal_path && st->ctx_relpath[0]) {
            m->reveal_path(st->ctx_relpath);
        }
    }

    UIWidget *det_btn = mp_song_menu_button(app, "mp_ctx_details", det_lbl, row_h);
    if (ui_clicked(app, det_btn)) {
        st->song_menu_open = 0;
        st->modal = MODAL_DETAILS;
        ui_focus(app, NULL);
    }

    ui_end(app);
    ui_pop_font_px(app);
}

internal b32 mp_ctx_extra_tag_next(const char **cursor, char *key_out, usize key_cap,
                                   char *val_out, usize val_cap) {
    if (!cursor || !*cursor || !**cursor || !key_out || key_cap == 0u || !val_out || val_cap == 0u) return 0;
    const char *p = *cursor;
    const char *sep = cstr_find_char(p, '\x1f');
    const char *end = sep ? sep : (p + cstr_len(p));
    const char *eq = cstr_find_char(p, '=');
    b32 ok = 0;
    if (eq && eq > p && eq < end) {
        usize kl = (usize)(eq - p);
        if (kl >= key_cap) kl = key_cap - 1u;
        MemoryCopy(key_out, p, kl);
        key_out[kl] = '\0';
        const char *vs = eq + 1;
        usize vl = (usize)(end - vs);
        if (vl >= val_cap) vl = val_cap - 1u;
        MemoryCopy(val_out, vs, vl);
        val_out[vl] = '\0';
        ok = 1;
    }
    *cursor = sep ? (sep + 1) : NULL;
    return ok;
}

internal const char *mp_ctx_format_name(i32 fmt) {
    switch (fmt) {
        case MEDIA_FMT_WAV:  return "WAV";
        case MEDIA_FMT_MP3:  return "MP3";
        case MEDIA_FMT_FLAC: return "FLAC";
        case MEDIA_FMT_OGG:  return "OGG";
        case MEDIA_FMT_PCM:  return "PCM";
        case MEDIA_FMT_OPUS: return "Opus";
        case MEDIA_FMT_MP4:  return "MP4/M4A";
        case MEDIA_FMT_WEBM: return "WebM";
        case MEDIA_FMT_MIDI: return "MIDI";
        default:             return "\xe2\x80\x94";
    }
}

internal void mp_ctx_format_size(u64 bytes, char *out, usize cap) {
    if (!out || cap == 0u) return;
    if (bytes < 1024ULL) {
        cstr_fmt(out, cap, "%llu B", bytes);
    } else if (bytes < 1024ULL * 1024ULL) {
        cstr_fmt(out, cap, "%.1f KB", (f64)bytes / 1024.0);
    } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
        cstr_fmt(out, cap, "%.1f MB", (f64)bytes / (1024.0 * 1024.0));
    } else {
        cstr_fmt(out, cap, "%.2f GB", (f64)bytes / (1024.0 * 1024.0 * 1024.0));
    }
}

internal void mp_ctx_format_rate(u32 hz, char *out, usize cap) {
    if (!out || cap == 0u) return;
    if (hz == 0u) {
        s8_copy_z(s8_lit("\xe2\x80\x94"), out, cap);
    } else if (hz % 1000u == 0u) {
        cstr_fmt(out, cap, "%u kHz", hz / 1000u);
    } else {
        cstr_fmt(out, cap, "%.1f kHz", (f64)hz / 1000.0);
    }
}

internal void mp_details_row(App *app, const AppState *st, const char *key,
                             const char *label, const char *value, b32 mono) {
    (void)st;
    const UITheme *th = ui_theme();
    char rk[48];
    cstr_fmt(rk, sizeof(rk), "%s_r", key);
    UIWidget *row = ui_row(app, rk);
    row->width = ui_fill();
    row->height = ui_px(22.0f);
    row->gap = 10.0f;
    ui_begin(app, row);

    char lk[48];
    cstr_fmt(lk, sizeof(lk), "%s_l", key);
    UIWidget *lbl = ui_label(app, lk, "%s", label ? label : "");
    lbl->width = ui_px(112.0f);
    lbl->height = ui_px(22.0f);
    lbl->font_px = 12.5f;
    lbl->flags |= UI_ELLIPSIS;
    lbl->color = th->text_muted;

    char vk[48];
    cstr_fmt(vk, sizeof(vk), "%s_v", key);
    UIWidget *val = ui_label(app, vk, "%s", value ? value : "");
    val->width = ui_fill();
    val->height = ui_px(22.0f);
    val->font_px = 13.0f;
    if (mono) val->flags |= UI_MONO;
    val->flags |= UI_ELLIPSIS;
    val->color = th->text;
    if (value && cstr_len(value) > 20u) ui_tooltip(app, val, "%s", value);

    ui_end(app);
}

internal void mp_details_note(App *app, const char *key, const char *text, DrawColor color) {
    UIWidget *note = ui_label(app, key, "%s", text);
    note->width = ui_fill();
    note->height = ui_px(22.0f);
    note->font_px = 12.5f;
    note->flags |= UI_ELLIPSIS;
    note->color = color;
}

internal void mp_draw_details_modal(App *app, AppState *st, const MediaAPI *m, const MediaView *v) {
    (void)m;
    (void)v;
    const UITheme *th = ui_theme();
    ui_push_font_px(app, 14.0f);

    i32 extra_n = 0;
    {
        const char *p = st->ctx_extra_tags;
        char kbuf[MEDIA_CUSTOM_KEY_MAX];
        char vbuf[MEDIA_TAG_EXTRA_MAX];
        for (i32 i = 0; i < 32 && p; ++i) {
            if (mp_ctx_extra_tag_next(&p, kbuf, sizeof(kbuf), vbuf, sizeof(vbuf))) extra_n++;
        }
        if (extra_n > 10) extra_n = 10;
    }

    i32 rows = 13;
    if (st->ctx_has_crop) rows++;
    if (st->ctx_missing) rows++;
    if (st->ctx_is_external) rows++;
    if (extra_n > 0) rows += extra_n + 1;

    i32 content_h = rows * 22 + Max(0, rows - 1) * 3;
    i32 sw = Max(460, app->input.screen_w);
    i32 sh = Max(360, app->input.screen_h);
    i32 mw = Clamp(420, sw - 48, 560);
    i32 mh = 37 + 24 + content_h + 8 + 26;
    if (mh > sh - 32) mh = sh - 32;
    if (mh < 220) mh = 220;

    b32 details_open = 1;
    if (!ui_modal_begin(app, "mp_m_details", (f32)mw, (f32)mh, mp_t(st, MP_STR_CTX_DETAILS), &details_open)) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        ui_pop_font_px(app);
        return;
    }

    UIWidget *content = ui_column(app, "mp_dt_content");
    content->width = ui_fill();
    content->height = ui_fill();
    content->gap = 3.0f;
    ui_begin(app, content);

    if (st->ctx_missing) {
        mp_details_note(app, "mp_dt_missing", mp_t(st, MP_STR_TIP_ROW_MISSING_DISK), th->err);
    }
    if (st->ctx_is_external) {
        mp_details_note(app, "mp_dt_external", mp_t(st, MP_STR_DETAILS_EXTERNAL), th->text_muted);
    }

    mp_details_row(app, st, "mp_dt_fn", mp_t(st, MP_STR_COL_FILENAME), st->ctx_name, 0);
    mp_details_row(app, st, "mp_dt_loc", mp_t(st, MP_STR_DETAILS_LOCATION), st->ctx_path, 0);
    mp_details_row(app, st, "mp_dt_fmt", mp_t(st, MP_STR_DETAILS_FORMAT),
                   mp_ctx_format_name(st->ctx_format), 0);

    char size_buf[48];
    mp_ctx_format_size(st->ctx_file_size, size_buf, sizeof(size_buf));
    mp_details_row(app, st, "mp_dt_size", mp_t(st, MP_STR_DETAILS_SIZE), size_buf, 0);

    char dur_buf[32];
    mp_format_time((f64)st->ctx_duration_sec, dur_buf, sizeof(dur_buf));
    mp_details_row(app, st, "mp_dt_len", mp_t(st, MP_STR_COL_LENGTH), dur_buf, 1);

    char rate_buf[32];
    mp_ctx_format_rate(st->ctx_sample_rate, rate_buf, sizeof(rate_buf));
    mp_details_row(app, st, "mp_dt_rate", mp_t(st, MP_STR_DETAILS_SAMPLE_RATE), rate_buf, 0);

    mp_details_row(app, st, "mp_dt_title", mp_t(st, MP_STR_COL_TITLE),
                   st->ctx_title[0] ? st->ctx_title : "\xe2\x80\x94", 0);
    mp_details_row(app, st, "mp_dt_artist", mp_t(st, MP_STR_COL_ARTIST),
                   st->ctx_artist[0] ? st->ctx_artist : "\xe2\x80\x94", 0);
    mp_details_row(app, st, "mp_dt_album", mp_t(st, MP_STR_COL_ALBUM),
                   st->ctx_album[0] ? st->ctx_album : "\xe2\x80\x94", 0);
    mp_details_row(app, st, "mp_dt_genre", mp_t(st, MP_STR_COL_GENRE),
                   st->ctx_genre[0] ? st->ctx_genre : "\xe2\x80\x94", 0);

    char year_buf[16];
    if (st->ctx_year > 0u) cstr_fmt(year_buf, sizeof(year_buf), "%u", (u32)st->ctx_year);
    else s8_copy_z(s8_lit("\xe2\x80\x94"), year_buf, sizeof(year_buf));
    mp_details_row(app, st, "mp_dt_year", mp_t(st, MP_STR_COL_YEAR), year_buf, 0);

    char date_buf[32];
    mp_format_date(st->ctx_created_sec, date_buf, sizeof(date_buf));
    mp_details_row(app, st, "mp_dt_added", mp_t(st, MP_STR_COL_ADDED), date_buf, 1);
    mp_format_date(st->ctx_modified_sec, date_buf, sizeof(date_buf));
    mp_details_row(app, st, "mp_dt_mod", mp_t(st, MP_STR_COL_MODIFIED), date_buf, 1);

    if (st->ctx_has_crop) {
        char cs_s[20];
        char ce_s[20];
        char crop_buf[80];
        f32 end_sec = (st->ctx_crop_end_sec > st->ctx_crop_start_sec + 0.05f)
                    ? st->ctx_crop_end_sec : st->ctx_duration_sec;
        mp_format_time((f64)st->ctx_crop_start_sec, cs_s, sizeof(cs_s));
        mp_format_time((f64)end_sec, ce_s, sizeof(ce_s));
        cstr_fmt(crop_buf, sizeof(crop_buf), mp_t(st, MP_STR_DETAILS_CROP_RANGE), cs_s, ce_s);
        mp_details_row(app, st, "mp_dt_crop", mp_t(st, MP_STR_DETAILS_CROP), crop_buf, 0);
    }

    if (extra_n > 0) {
        UIWidget *xhdr = ui_label(app, "mp_dt_xhdr", "%s", mp_t(st, MP_STR_COL_MENU_CUSTOM_TAGS));
        xhdr->width = ui_fill();
        xhdr->height = ui_px(22.0f);
        xhdr->font_px = 12.5f;
        xhdr->flags |= UI_BOLD | UI_ELLIPSIS;
        xhdr->color = th->text_muted;

        const char *p = st->ctx_extra_tags;
        char kbuf[MEDIA_CUSTOM_KEY_MAX];
        char vbuf[MEDIA_TAG_EXTRA_MAX];
        i32 shown = 0;
        for (i32 i = 0; i < 32 && p && shown < extra_n; ++i) {
            if (!mp_ctx_extra_tag_next(&p, kbuf, sizeof(kbuf), vbuf, sizeof(vbuf))) continue;
            char klbl[MEDIA_CUSTOM_KEY_MAX];
            char row_key[24];
            mp_format_tag_key_label(kbuf, klbl, sizeof(klbl));
            cstr_fmt(row_key, sizeof(row_key), "mp_dt_xt_%d", shown);
            mp_details_row(app, st, row_key, klbl, vbuf, 0);
            shown++;
        }
    }

    ui_end(app);

    UIWidget *frow = ui_row(app, "mp_dt_foot");
    frow->width = ui_fill();
    frow->height = ui_px(26.0f);
    frow->gap = 8.0f;
    ui_begin(app, frow);
    UIWidget *sp = ui_column(app, "mp_dt_sp");
    sp->width = ui_fill();
    sp->height = ui_px(24.0f);
    UIWidget *close_btn = ui_button(app, "mp_dt_close", "%s", mp_t(st, MP_STR_BTN_CLOSE));
    ui_apply_role(close_btn, UI_ROLE_PRIMARY);
    close_btn->height = ui_px(26.0f);
    if (ui_clicked(app, close_btn)) details_open = 0;
    ui_end(app);

    ui_modal_end(app);
    ui_pop_font_px(app);
    if (!details_open && st->modal == MODAL_DETAILS) {
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
    }
}
