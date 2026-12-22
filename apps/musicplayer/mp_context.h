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

internal b32 mp_back_pressed(App *app) {
    if (!app) return 0;
    if (mouse_button_went_down(&app->input, MOUSE_BUTTON_BACK) || app->input.nav_back) return 1;
    b32 alt_held = ((app->input.modifiers & MODIFIER_ALT) != 0 || key_is_held(&app->input, KEY_ALT)) ? 1 : 0;
    return (alt_held && key_went_down(&app->input, KEY_LEFT)) ? 1 : 0;
}

typedef struct {
    UIScrollThumb thumb;
    b32 animating;
} MpScrollResult;

internal MpScrollResult mp_scroll_panel(App *app, AppState *st,
                                        f32 *cur_px, f32 *target_px, i32 *grab, i32 drag_id,
                                        i32 bar_x, i32 bar_y, i32 bar_w, i32 bar_h,
                                        f32 content_px, f32 view_px, i32 step_px,
                                        DrawRect wheel_rect, b32 can_scroll, b32 allow_keys) {
    MpScrollResult res;
    MemoryZero(&res, sizeof(res));
    f32 max_px = Max(0.0f, content_px - view_px);
    *cur_px = Clamp(0.0f, *cur_px, max_px);
    *target_px = Clamp(0.0f, *target_px, max_px);
    i32 step = Max(1, step_px);
    if (can_scroll && max_px > 0.5f) {
        if (app->input.wheel_y != 0.0f &&
            app->input.mouse_x >= (f32)wheel_rect.x &&
            app->input.mouse_x < (f32)(wheel_rect.x + wheel_rect.w) &&
            app->input.mouse_y >= (f32)wheel_rect.y &&
            app->input.mouse_y < (f32)(wheel_rect.y + wheel_rect.h)) {
            i32 vis_rows = Max(1, (i32)(view_px / (f32)step));
            f32 lines = get_scroll_lines(&app->input, vis_rows);
            *target_px = Clamp(0.0f, *target_px - app->input.wheel_y * lines * (f32)step, max_px);
            app->input.wheel_y = 0.0f;
            ui_scroll_claim_wheel(app);
        }
        if (allow_keys && !ui_has_text_focus(app)) {
            i32 page_rows = Max(1, (i32)(view_px / (f32)step) - 1);
            f32 page = (f32)page_rows * (f32)step;
            f32 dest = *target_px;
            if (key_down_or_repeat(&app->input, KEY_PAGEDOWN)) dest += page;
            else if (key_down_or_repeat(&app->input, KEY_PAGEUP)) dest -= page;
            else if (key_went_down(&app->input, KEY_HOME)) dest = 0.0f;
            else if (key_went_down(&app->input, KEY_END)) dest = max_px;
            if (dest != *target_px) {
                ui_scroll_jump_smooth(cur_px, target_px, Clamp(0.0f, dest, max_px), max_px, view_px * 2.0f);
            }
        }
    }
    if (bar_w > 0 && bar_h > 0) {
        res.thumb = ui_scrollbar_update_px(app, bar_x, bar_y, bar_w, bar_h,
                                           content_px, view_px, cur_px, target_px,
                                           can_scroll, &st->drag_mode, drag_id, grab);
    }
    if (!res.thumb.dragging) {
        res.animating = ui_scroll_smooth_step(cur_px, target_px, max_px, app->input.dt);
    }
    if (res.thumb.hot || res.thumb.dragging) {
        ui_set_cursor(app, res.thumb.dragging ? UI_CURSOR_GRABBING : UI_CURSOR_HAND);
    }
    return res;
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
    st->song_menu_scroll_px = 0.0f;
    st->song_menu_scroll_target = 0.0f;
    st->song_menu_scroll_grab = 0;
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

internal b32 mp_draw_song_menu(App *app, AppState *st, const MediaAPI *m, b32 just_opened) {
    if (!st->song_menu_open) return 0;
    const UITheme *th = ui_theme();
    const f32 menu_fpx = mp_live_font_px(st);
    ui_push_font_px(app, menu_fpx);

    const char *show_lbl = mp_t(st, MP_STR_CTX_SHOW_IN_FOLDER);
    const char *det_lbl = mp_t(st, MP_STR_CTX_DETAILS);
    f32 max_tw = Max(ui_measure_text_px(app, FONT_REGULAR, menu_fpx, show_lbl, -1),
                     ui_measure_text_px(app, FONT_REGULAR, menu_fpx, det_lbl, -1));
    i32 row_h = Max(24, (i32)(menu_fpx + 11.0f));
    i32 gap_px = 1;
    i32 pad_px = 4;
    i32 sw = Max(320, app->input.screen_w);
    i32 sh = Max(240, app->input.screen_h);
    i32 content_h = row_h * 2 + gap_px;
    i32 max_menu_h = Max(80, sh - 12);
    b32 has_scroll = (content_h + pad_px * 2 > max_menu_h) ? 1 : 0;
    i32 menu_h = has_scroll ? max_menu_h : (content_h + pad_px * 2);
    i32 view_h = Max(1, menu_h - pad_px * 2);
    i32 max_menu_w = Min(Max(320, (i32)(menu_fpx * 24.0f + 0.5f)), sw - 12);
    i32 min_menu_w = Max(160, (i32)(menu_fpx * 11.0f + 0.5f));
    i32 menu_w = Clamp(min_menu_w, (i32)(max_tw + 0.999f) + pad_px * 2 + 18, max_menu_w);
    i32 sb_gap = has_scroll ? 4 : 0;
    if (has_scroll) menu_w += SCROLLBAR_W + sb_gap;
    if (menu_w > sw - 12) menu_w = sw - 12;
    i32 mx0 = Clamp(6, st->song_menu_x, Max(6, sw - menu_w - 6));
    i32 my0 = Clamp(6, st->song_menu_y, Max(6, sh - menu_h - 6));

    b32 click_outside = !just_opened && !ui_dropdown_is_open(app) &&
                        (mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT) ||
                         mouse_button_went_down(&app->input, MOUSE_BUTTON_RIGHT)) &&
                        (app->input.mouse_x < (f32)mx0 || app->input.mouse_x >= (f32)(mx0 + menu_w) ||
                         app->input.mouse_y < (f32)my0 || app->input.mouse_y >= (f32)(my0 + menu_h));
    if (key_went_down(&app->input, KEY_ESCAPE) || click_outside || mp_back_pressed(app)) {
        st->song_menu_open = 0;
        if (st->drag_mode == DRAG_SONG_MENU_SB) st->drag_mode = DRAG_NONE;
        ui_pop_font_px(app);
        return 0;
    }

    i32 bar_x = mx0 + menu_w - pad_px - SCROLLBAR_W;
    i32 bar_y = my0 + pad_px;
    MpScrollResult sr = mp_scroll_panel(app, st,
                                        &st->song_menu_scroll_px, &st->song_menu_scroll_target,
                                        &st->song_menu_scroll_grab, DRAG_SONG_MENU_SB,
                                        bar_x, bar_y, has_scroll ? SCROLLBAR_W : 0, view_h,
                                        (f32)content_h, (f32)view_h, row_h,
                                        draw_rect(mx0, my0, menu_w, menu_h), 1, 1);

    UIWidget *pop = ui_column(app, "mp_ctx_menu");
    pop->flags |= UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_SHADOW;
    pop->x = mx0;
    pop->y = my0;
    pop->width = ui_px((f32)menu_w);
    pop->height = ui_px((f32)menu_h);
    pop->padding = (f32)pad_px;
    pop->gap = 0.0f;
    pop->background = th->popup_bg;
    pop->border = th->popup_border;
    pop->radius = 4.0f;
    ui_begin(app, pop);

    UIWidget *brow = ui_row(app, "mp_ctx_brow");
    brow->width = ui_fill();
    brow->height = ui_fill();
    brow->gap = has_scroll ? (f32)sb_gap : 0.0f;
    ui_begin(app, brow);

    UIWidget *content = ui_column(app, "mp_ctx_content");
    content->width = ui_fill();
    content->height = ui_fill();
    content->gap = (f32)gap_px;
    content->scroll_y = (i32)(st->song_menu_scroll_px + 0.5f);
    ui_begin(app, content);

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
        st->details_scroll_px = 0.0f;
        st->details_scroll_target = 0.0f;
        st->details_scroll_grab = 0;
        ui_focus(app, NULL);
    }

    ui_end(app); /* content */
    if (has_scroll) {
        ui_scrollbar_draw(app, "mp_ctx_sb", SCROLLBAR_W, view_h, sr.thumb);
    }
    ui_end(app); /* brow */
    ui_end(app); /* pop */
    ui_pop_font_px(app);
    return sr.animating;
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

internal i32 mp_details_row_h(const AppState *st) {
    f32 fpx = mp_live_font_px(st);
    return Max(20, (i32)(fpx * 1.6f + 0.5f));
}

internal i32 mp_details_row_gap(const AppState *st) {
    f32 fpx = mp_live_font_px(st);
    return Max(2, (i32)(fpx * 0.22f + 0.5f));
}

internal i32 mp_details_label_w(const AppState *st) {
    f32 fpx = mp_live_font_px(st);
    return Max(112, (i32)(fpx * 8.0f + 0.5f));
}

internal void mp_details_row(App *app, const AppState *st, const char *key,
                             const char *label, const char *value, b32 mono) {
    const UITheme *th = ui_theme();
    f32 fpx = mp_live_font_px(st);
    i32 row_h = mp_details_row_h(st);
    i32 label_w = mp_details_label_w(st);
    f32 lbl_fpx = Max(10.0f, fpx - 1.5f);
    f32 val_fpx = Max(11.0f, fpx - 1.0f);
    char rk[48];
    cstr_fmt(rk, sizeof(rk), "%s_r", key);
    UIWidget *row = ui_row(app, rk);
    row->width = ui_fill();
    row->height = ui_px((f32)row_h);
    row->gap = (f32)Max(8, (i32)(fpx * 0.7f + 0.5f));
    ui_begin(app, row);

    char lk[48];
    cstr_fmt(lk, sizeof(lk), "%s_l", key);
    UIWidget *lbl = ui_label(app, lk, "%s", label ? label : "");
    lbl->width = ui_px((f32)label_w);
    lbl->height = ui_px((f32)row_h);
    lbl->font_px = lbl_fpx;
    lbl->flags |= UI_ELLIPSIS;
    lbl->color = th->text_muted;

    char vk[48];
    cstr_fmt(vk, sizeof(vk), "%s_v", key);
    UIWidget *val = ui_textbox_readonly(app, vk, value ? value : "");
    val->width = ui_fill();
    val->height = ui_px((f32)row_h);
    val->font_px = val_fpx;
    if (mono) val->flags |= UI_MONO;
    val->flags |= UI_ELLIPSIS;
    val->color = th->text;
    val->color_hot = th->text;
    if (value && cstr_len(value) > 20u) ui_tooltip(app, val, "%s", value);

    ui_end(app);
}

internal void mp_details_note(App *app, const AppState *st, const char *key,
                              const char *text, DrawColor color) {
    f32 fpx = mp_live_font_px(st);
    i32 row_h = mp_details_row_h(st);
    UIWidget *note = ui_label(app, key, "%s", text);
    note->width = ui_fill();
    note->height = ui_px((f32)row_h);
    note->font_px = Max(10.0f, fpx - 1.5f);
    note->flags |= UI_ELLIPSIS;
    note->color = color;
}

internal b32 mp_draw_details_modal(App *app, AppState *st, const MediaAPI *m, const MediaView *v) {
    (void)m;
    (void)v;
    const UITheme *th = ui_theme();
    const f32 fpx = mp_live_font_px(st);
    ui_push_font_px(app, fpx);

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

    i32 row_h = mp_details_row_h(st);
    i32 row_gap = mp_details_row_gap(st);
    i32 content_h = rows * row_h + Max(0, rows - 1) * row_gap;
    i32 foot_h = Max(26, (i32)(fpx + 12.0f));
    i32 scr_w = Max(0, app->input.screen_w);
    i32 scr_h = Max(0, app->input.screen_h);
    i32 sw = Max(460, scr_w);
    i32 sh = Max(360, scr_h);
    i32 mw = Clamp(420, sw - 48, Max(560, (i32)(fpx * 40.0f + 0.5f)));
    i32 max_mh = Max(220, sh - 32);
    i32 mh = Clamp(220, 37 + 24 + content_h + 8 + foot_h, max_mh);
    f32 card_wf = Min((f32)mw, Max(120.0f, (f32)scr_w - 32.0f));
    f32 card_hf = Min((f32)mh, Max(120.0f, (f32)scr_h - 32.0f));
    if (scr_w > 0 && card_wf > (f32)scr_w) card_wf = (f32)scr_w;
    if (scr_h > 0 && card_hf > (f32)scr_h) card_hf = (f32)scr_h;
    i32 card_w = (i32)card_wf;
    i32 card_h = (i32)card_hf;
    i32 mx = Max(0, (i32)(((f32)scr_w - card_wf) * 0.5f));
    i32 my = Max(0, (i32)(((f32)scr_h - card_hf) * 0.5f));
    i32 view_h = Max(1, card_h - 37 - 24 - 8 - foot_h);

    b32 details_open = 1;
    if (!ui_modal_begin(app, "mp_m_details", (f32)mw, (f32)mh, mp_t(st, MP_STR_CTX_DETAILS), &details_open)) {
        st->modal = MODAL_NONE;
        if (st->drag_mode == DRAG_DETAILS_SB) st->drag_mode = DRAG_NONE;
        ui_focus(app, NULL);
        ui_pop_font_px(app);
        return 0;
    }
    if (mp_back_pressed(app)) {
        ui_modal_end(app);
        ui_pop_font_px(app);
        st->modal = MODAL_NONE;
        if (st->drag_mode == DRAG_DETAILS_SB) st->drag_mode = DRAG_NONE;
        ui_focus(app, NULL);
        return 0;
    }

    b32 overflow = (content_h > view_h + 0.5f) ? 1 : 0;
    i32 body_x = mx + 12;
    i32 body_y = my + 37 + 12;
    i32 body_w = card_w - 24;
    i32 bar_x = body_x + body_w - SCROLLBAR_W;
    MpScrollResult sr = mp_scroll_panel(app, st,
                                        &st->details_scroll_px, &st->details_scroll_target,
                                        &st->details_scroll_grab, DRAG_DETAILS_SB,
                                        bar_x, body_y, overflow ? SCROLLBAR_W : 0, view_h,
                                        (f32)content_h, (f32)view_h, row_h,
                                        draw_rect(mx, my, card_w, card_h), 1, 1);

    UIWidget *brow = ui_row(app, "mp_dt_brow");
    brow->width = ui_fill();
    brow->height = ui_fill();
    brow->gap = overflow ? 6.0f : 0.0f;
    ui_begin(app, brow);

    UIWidget *content = ui_column(app, "mp_dt_content");
    content->width = ui_fill();
    content->height = ui_fill();
    content->gap = (f32)row_gap;
    content->scroll_y = (i32)(st->details_scroll_px + 0.5f);
    ui_begin(app, content);

    if (st->ctx_missing) {
        mp_details_note(app, st, "mp_dt_missing", mp_t(st, MP_STR_TIP_ROW_MISSING_DISK), th->err);
    }
    if (st->ctx_is_external) {
        mp_details_note(app, st, "mp_dt_external", mp_t(st, MP_STR_DETAILS_EXTERNAL), th->text_muted);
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
        xhdr->height = ui_px((f32)row_h);
        xhdr->font_px = Max(10.0f, fpx - 1.5f);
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

    ui_end(app); /* content */
    if (overflow) {
        ui_scrollbar_draw(app, "mp_dt_sb", SCROLLBAR_W, view_h, sr.thumb);
    }
    ui_end(app); /* brow */

    UIWidget *frow = ui_row(app, "mp_dt_foot");
    frow->width = ui_fill();
    frow->height = ui_px((f32)foot_h);
    frow->gap = 8.0f;
    ui_begin(app, frow);
    UIWidget *sp = ui_column(app, "mp_dt_sp");
    sp->width = ui_fill();
    sp->height = ui_px((f32)Max(22, foot_h - 2));
    UIWidget *close_btn = ui_button(app, "mp_dt_close", "%s", mp_t(st, MP_STR_BTN_CLOSE));
    ui_apply_role(close_btn, UI_ROLE_PRIMARY);
    close_btn->height = ui_px((f32)foot_h);
    if (ui_clicked(app, close_btn)) details_open = 0;
    ui_end(app);

    ui_modal_end(app);
    ui_pop_font_px(app);
    if (!details_open && st->modal == MODAL_DETAILS) {
        st->modal = MODAL_NONE;
        if (st->drag_mode == DRAG_DETAILS_SB) st->drag_mode = DRAG_NONE;
        ui_focus(app, NULL);
    }
    return sr.animating;
}
