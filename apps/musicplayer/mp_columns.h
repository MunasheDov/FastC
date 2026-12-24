/* Concise Tufte multi-line hover tooltip: shows all 5 standard tags + custom/extended tags
 * on both Library and Playlist rows even when tag columns are hidden. */
internal b32 mp_format_track_tooltip(const AppState *st, const MediaAPI *m, const MediaView *v, const MediaRow *row,
                                     b32 always_show_name, char *out, usize cap) {
    if (!out || cap == 0u || !row) return 0;
    out[0] = '\0';
    b32 has_tags = m->row_has_tags(row);
    if (!row->missing && !has_tags && !row->has_crop && !row->is_external && !always_show_name) return 0;

    StrBuf sb = sb_from_buf(out, (u64)cap);
    if (row->missing) {
        char exp_p[MEDIA_PATH_MAX];
        m->format_expected_path(v, row, exp_p, sizeof(exp_p));
        sb_cstr(&sb, mp_t(st, MP_STR_TIP_TRACK_MISSING_HDR));
        sb_cstr(&sb, exp_p);
    } else if (row->title[0]) {
        sb_cstr(&sb, row->title);
        sb_cstr(&sb, "  (");
        sb_cstr(&sb, row->name);
        sb_cstr(&sb, ")");
    } else {
        sb_cstr(&sb, row->name);
    }

    if (row->artist[0] || row->album[0] || row->genre[0] || row->year > 0u) {
        sb_char(&sb, '\n');
        b32 first = 1;
        if (row->artist[0]) {
            sb_cstr(&sb, mp_t(st, MP_STR_TIP_TRACK_ARTIST));
            sb_cstr(&sb, row->artist);
            first = 0;
        }
        if (row->album[0]) {
            if (!first) sb_cstr(&sb, "  \xc2\xb7  ");
            sb_cstr(&sb, mp_t(st, MP_STR_TIP_TRACK_ALBUM));
            sb_cstr(&sb, row->album);
            if (row->year > 0u) {
                char yb[12];
                cstr_fmt(yb, sizeof(yb), " (%u)", (u32)row->year);
                sb_cstr(&sb, yb);
            }
            first = 0;
        } else if (row->year > 0u) {
            if (!first) sb_cstr(&sb, "  \xc2\xb7  ");
            char yb[24];
            cstr_fmt(yb, sizeof(yb), mp_t(st, MP_STR_TIP_TRACK_YEAR), (u32)row->year);
            sb_cstr(&sb, yb);
            first = 0;
        }
        if (row->genre[0]) {
            if (!first) sb_cstr(&sb, "  \xc2\xb7  ");
            sb_cstr(&sb, mp_t(st, MP_STR_TIP_TRACK_GENRE));
            sb_cstr(&sb, row->genre);
        }
    }

    if (row->extra_tags[0]) {
        const char *p = row->extra_tags;
        char kbuf[MEDIA_CUSTOM_KEY_MAX];
        char vbuf[MEDIA_TAG_EXTRA_MAX];
        for (i32 pair_i = 0; pair_i < 32 && p && sb.len + 12u < sb.cap; ++pair_i) {
            if (!mp_ctx_extra_tag_next(&p, kbuf, sizeof(kbuf), vbuf, sizeof(vbuf))) continue;
            char klbl[MEDIA_CUSTOM_KEY_MAX];
            mp_format_tag_key_label(kbuf, klbl, sizeof(klbl));
            sb_cstr(&sb, (pair_i % 3 == 0) ? "\n" : "  \xc2\xb7  ");
            sb_cstr(&sb, klbl);
            sb_cstr(&sb, ": ");
            sb_cstr(&sb, vbuf);
        }
    }

    if (row->has_crop && !row->missing) {
        char cs_s[20], ce_s[20];
        mp_format_time((f64)row->crop_start_sec, cs_s, sizeof(cs_s));
        f32 eff_end = (row->crop_end_sec > row->crop_start_sec + 0.05f) ? row->crop_end_sec : row->duration_sec;
        mp_format_time((f64)eff_end, ce_s, sizeof(ce_s));
        sb_cstr(&sb, mp_t(st, MP_STR_TIP_TRACK_CROP));
        sb_cstr(&sb, cs_s);
        sb_cstr(&sb, " \xe2\x80\x93 ");
        sb_cstr(&sb, ce_s);
    }
    if (row->is_external) {
        sb_cstr(&sb, mp_t(st, MP_STR_TIP_TRACK_EXTERNAL));
    }
    mp_utf8_trim_tail(out);
    return out[0] != '\0' ? 1 : 0;
}

internal b32 mp_draw_col_menu(App *app, AppState *st, const MediaAPI *m, const MediaView *v, b32 just_opened) {
    if (!st->col_menu_open) return 0;
    const UITheme *th = ui_theme();
    const f32 menu_fpx = mp_live_font_px(st);
    ui_push_font_px(app, menu_fpx);

    static const struct { u32 bit; const char *key; MpStrId label_id; } STD_COLS[9] = {
        { MEDIA_COL_FILENAME, "mp_cm_filename", MP_STR_COL_FILENAME      },
        { MEDIA_COL_TAG_NAME, "mp_cm_tag_name", MP_STR_COL_NAME          },
        { MEDIA_COL_ARTIST,   "mp_cm_artist",   MP_STR_COL_ARTIST_AUTHOR },
        { MEDIA_COL_ALBUM,    "mp_cm_album",    MP_STR_COL_ALBUM         },
        { MEDIA_COL_TITLE,    "mp_cm_title",    MP_STR_COL_TITLE         },
        { MEDIA_COL_GENRE,    "mp_cm_genre",    MP_STR_COL_GENRE         },
        { MEDIA_COL_YEAR,     "mp_cm_year",     MP_STR_COL_YEAR          },
        { MEDIA_COL_LENGTH,   "mp_cm_len",      MP_STR_COL_LENGTH        },
        { MEDIA_COL_DATE,     "mp_cm_date",     MP_STR_COL_DATE          },
    };

    i32 row_h = Max(24, (i32)(menu_fpx + 11.0f));
    i32 gap_px = 1;
    i32 pad_px = 6;
    i32 chdr_h = row_h - 2;
    i32 sw = Max(320, app->input.screen_w);
    i32 sh = Max(240, app->input.screen_h);

    i32 custom_idx[8];
    i32 custom_n = 0;
    i32 custom_cap = (i32)Min(v->custom_tag_key_count, (u32)MEDIA_CUSTOM_KEYS_CAP);
    for (i32 i = 0; i < custom_cap && custom_n < 8; ++i) {
        if (v->custom_tag_keys[i][0]) custom_idx[custom_n++] = i;
    }

    /* Base section: 1 profile dropdown + 1px sep + 9 standard checkboxes + 1 "Date shows" button. */
    i32 base_inner_h = row_h + gap_px + 1 + gap_px + 10 * row_h + 9 * gap_px;
    i32 inner_h = base_inner_h;
    if (custom_n > 0) {
        inner_h += gap_px + 1 + gap_px + chdr_h + custom_n * (gap_px + row_h);
    }
    i32 max_menu_h = Max(120, sh - 12);
    i32 desired_h = pad_px * 2 + inner_h;
    b32 has_scroll = (desired_h > max_menu_h) ? 1 : 0;
    i32 menu_h = has_scroll ? max_menu_h : desired_h;
    i32 view_h = Max(1, menu_h - pad_px * 2);

    char dm_mod_buf[64], dm_add_buf[64];
    cstr_fmt(dm_mod_buf, sizeof(dm_mod_buf), mp_t(st, MP_STR_COL_MENU_DATE_SHOWS), mp_t(st, MP_STR_COL_MODIFIED));
    cstr_fmt(dm_add_buf, sizeof(dm_add_buf), mp_t(st, MP_STR_COL_MENU_DATE_SHOWS), mp_t(st, MP_STR_COL_ADDED));
    f32 max_tw = Max(ui_measure_text_px(app, FONT_REGULAR, menu_fpx, dm_mod_buf, -1),
                     ui_measure_text_px(app, FONT_REGULAR, menu_fpx, dm_add_buf, -1));
    for (i32 i = 0; i < 9; ++i) {
        f32 tw = ui_measure_text_px(app, FONT_REGULAR, menu_fpx, mp_t(st, STD_COLS[i].label_id), -1) + 22.0f;
        if (tw > max_tw) max_tw = tw;
    }
    for (i32 i = 0; i < custom_n; ++i) {
        const char *ckey = v->custom_tag_keys[custom_idx[i]];
        char wlbl[MEDIA_CUSTOM_KEY_MAX];
        mp_format_tag_key_label(ckey, wlbl, sizeof(wlbl));
        f32 tw = ui_measure_text_px(app, FONT_REGULAR, menu_fpx, wlbl, -1) + 22.0f;
        if (tw > max_tw) max_tw = tw;
    }
    i32 max_menu_w = Min(Max(320, (i32)(menu_fpx * 24.0f + 0.5f)), sw - 12);
    i32 min_menu_w = Max(188, (i32)(menu_fpx * 13.0f + 0.5f));
    i32 menu_w_base = Clamp(min_menu_w, (i32)(max_tw + 0.999f) + pad_px * 2 + 18, max_menu_w);
    i32 sb_gap = has_scroll ? 4 : 0;
    i32 menu_w = menu_w_base + (has_scroll ? SCROLLBAR_W + sb_gap : 0);
    if (menu_w > sw - 12) menu_w = sw - 12;
    i32 mx0 = Clamp(6, st->col_menu_x, Max(6, sw - menu_w - 6));
    i32 my0 = Clamp(6, st->col_menu_y, Max(6, sh - menu_h - 6));

    b32 dd_open = ui_dropdown_is_open(app);
    b32 click_outside = !just_opened && !dd_open &&
                        (mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT) ||
                         mouse_button_went_down(&app->input, MOUSE_BUTTON_RIGHT)) &&
                        (app->input.mouse_x < (f32)mx0 || app->input.mouse_x >= (f32)(mx0 + menu_w) ||
                         app->input.mouse_y < (f32)my0 || app->input.mouse_y >= (f32)(my0 + menu_h));
    if ((!dd_open && key_went_down(&app->input, KEY_ESCAPE)) || click_outside || mp_back_pressed(app)) {
        st->col_menu_open = 0;
        st->col_profile_preview = st->col_profile_idx;
        if (st->drag_mode == DRAG_COL_MENU_SB) st->drag_mode = DRAG_NONE;
        ui_pop_font_px(app);
        return 0;
    }

    i32 bar_x = mx0 + menu_w - pad_px - SCROLLBAR_W;
    i32 bar_y = my0 + pad_px;
    MpScrollResult sr = mp_scroll_panel(app, st,
                                        &st->col_menu_scroll_px, &st->col_menu_scroll_target,
                                        &st->col_menu_scroll_grab, DRAG_COL_MENU_SB,
                                        bar_x, bar_y, has_scroll ? SCROLLBAR_W : 0, view_h,
                                        (f32)inner_h, (f32)view_h, row_h,
                                        draw_rect(mx0, my0, menu_w, menu_h), !dd_open, !dd_open);

    UIWidget *pop = ui_column(app, "mp_col_menu");
    pop->flags |= UI_FLOATING | UI_POPUP | UI_DRAW_BACKGROUND | UI_SHADOW;
    pop->x = mx0;
    pop->y = my0;
    pop->width = ui_px((f32)menu_w);
    pop->height = ui_px((f32)menu_h);
    pop->padding = (f32)pad_px;
    pop->gap = 0.0f;
    pop->background = th->chrome_bg;
    pop->border = th->border;
    pop->radius = 4.0f;
    ui_begin(app, pop);

    UIWidget *brow = ui_row(app, "mp_cm_brow");
    brow->width = ui_fill();
    brow->height = ui_fill();
    brow->gap = has_scroll ? (f32)sb_gap : 0.0f;
    ui_begin(app, brow);

    UIWidget *content = ui_column(app, "mp_cm_content");
    content->width = ui_fill();
    content->height = ui_fill();
    content->gap = (f32)gap_px;
    content->scroll_y = (i32)(st->col_menu_scroll_px + 0.5f);
    ui_begin(app, content);

    /* Live-preview Column Profile dropdown at the top of the column menu. */
    i32 prof_choice = st->col_profile_idx;
    i32 prof_count = (st->col_profile_idx == MP_PROFILE_CUSTOM) ? (MP_PROFILE_COUNT + 1) : MP_PROFILE_COUNT;
    const char *prof_lbls[MP_PROFILE_COUNT + 1] = {
        mp_t(st, MP_STR_PROF_MINIMAL),
        mp_t(st, MP_STR_PROF_ARTIST),
        mp_t(st, MP_STR_PROF_ALBUM),
        mp_t(st, MP_STR_PROF_FULL),
        mp_t(st, MP_STR_PROF_CUSTOM),
    };
    UIWidget *prof_dd = ui_dropdown(app, "mp_col_profile_dd", &prof_choice, &st->col_profile_preview,
                                    prof_lbls, prof_count);
    prof_dd->width = ui_fill();
    prof_dd->height = ui_px((f32)row_h);
    prof_dd->background = th->panel_bg;
    prof_dd->border = th->seam;
    prof_dd->color = th->text_muted;
    prof_dd->tooltip = mp_t(st, MP_STR_TIP_COL_PROFILE);
    if (prof_choice != st->col_profile_idx && prof_choice >= 0 && prof_choice < MP_PROFILE_COUNT) {
        u32 next_mask = MP_COL_PROFILES[prof_choice].mask;
        undo_push(app, &st->col_mask, sizeof(st->col_mask));
        undo_push(app, &st->col_profile_idx, sizeof(st->col_profile_idx));
        st->col_mask = next_mask;
        st->last_col_mask = next_mask;
        st->col_profile_idx = prof_choice;
        st->col_profile_preview = prof_choice;
        undo_commit(app);
        if (m->set_columns) m->set_columns(st->col_mask, st->date_mode, st->custom_col_key);
    }
    ui_separator_h(app, "mp_cm_psep");

    for (i32 i = 0; i < 9; ++i) {
        b32 on = (st->col_mask & STD_COLS[i].bit) != 0u;
        b32 prev = on;
        UIWidget *cb = ui_checkbox(app, STD_COLS[i].key, &on, mp_t(st, STD_COLS[i].label_id));
        cb->width = ui_fill();
        cb->height = ui_px((f32)row_h);
        cb->flags |= UI_ELLIPSIS;
        if (STD_COLS[i].bit == MEDIA_COL_TAG_NAME) {
            cb->tooltip = mp_t(st, MP_STR_TIP_COL_TAG_NAME);
        }
        if (on != prev) {
            undo_push(app, &st->col_mask, sizeof(st->col_mask));
            if (on) st->col_mask |= STD_COLS[i].bit;
            else st->col_mask &= ~STD_COLS[i].bit;
            st->last_col_mask = st->col_mask;
            st->col_profile_idx = mp_profile_for_mask(st->col_mask);
            st->col_profile_preview = st->col_profile_idx;
            undo_commit(app);
            if (m->set_columns) m->set_columns(st->col_mask, st->date_mode, st->custom_col_key);
        }
    }

    UIWidget *dm_btn = ui_button(app, "mp_cm_dmode", "%s",
                                 st->date_mode ? dm_mod_buf : dm_add_buf);
    ui_apply_role(dm_btn, UI_ROLE_QUIET);
    dm_btn->width = ui_fill();
    dm_btn->height = ui_px((f32)row_h);
    dm_btn->pad_x = 6.0f;
    dm_btn->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
    dm_btn->color = th->text_muted;
    if (ui_clicked(app, dm_btn)) {
        i32 next_dm = !st->date_mode;
        undo_push(app, &st->date_mode, sizeof(st->date_mode));
        st->date_mode = next_dm;
        st->last_date_mode = next_dm;
        if (st->sort_col == MEDIA_SORT_CREATED || st->sort_col == MEDIA_SORT_MODIFIED) {
            undo_push(app, &st->sort_col, sizeof(st->sort_col));
            st->sort_col = next_dm ? MEDIA_SORT_MODIFIED : MEDIA_SORT_CREATED;
            if (m->set_sort) m->set_sort((u32)st->sort_col, st->sort_desc);
        }
        undo_commit(app);
        if (m->set_columns) m->set_columns(st->col_mask, st->date_mode, st->custom_col_key);
    }

    if (custom_n > 0) {
        ui_separator_h(app, "mp_cm_sep");
        UIWidget *chdr = ui_label(app, "mp_cm_chdr", "%s", mp_t(st, MP_STR_COL_MENU_CUSTOM_TAGS));
        chdr->width = ui_fill();
        chdr->height = ui_px((f32)chdr_h);
        chdr->pad_x = 4.0f;
        chdr->flags |= UI_BOLD | UI_ALIGN_LEFT;
        chdr->color = th->text_muted;

        for (i32 i = 0; i < custom_n; ++i) {
            const char *ckey = v->custom_tag_keys[custom_idx[i]];
            b32 active = ((st->col_mask & MEDIA_COL_CUSTOM) != 0u) && cstr_eq(st->custom_col_key, ckey);
            b32 prev = active;
            char wkey[32], wlbl[MEDIA_CUSTOM_KEY_MAX];
            cstr_fmt(wkey, sizeof(wkey), "mp_cm_x_%d", i);
            mp_format_tag_key_label(ckey, wlbl, sizeof(wlbl));
            UIWidget *cb = ui_checkbox(app, wkey, &active, wlbl);
            cb->width = ui_fill();
            cb->height = ui_px((f32)row_h);
            cb->flags |= UI_ELLIPSIS;
            if (active != prev) {
                undo_push(app, &st->col_mask, sizeof(st->col_mask));
                undo_push(app, st->custom_col_key, sizeof(st->custom_col_key));
                if (active) {
                    st->col_mask |= MEDIA_COL_CUSTOM;
                    s8_copy_z(s8_from_cstr(ckey), st->custom_col_key, sizeof(st->custom_col_key));
                } else {
                    st->col_mask &= ~MEDIA_COL_CUSTOM;
                    st->custom_col_key[0] = '\0';
                }
                st->last_col_mask = st->col_mask;
                s8_copy_z(s8_from_cstr(st->custom_col_key), st->last_custom_col_key, sizeof(st->last_custom_col_key));
                st->col_profile_idx = mp_profile_for_mask(st->col_mask);
                st->col_profile_preview = st->col_profile_idx;
                undo_commit(app);
                if (m->set_columns) m->set_columns(st->col_mask, st->date_mode, st->custom_col_key);
            }
        }
    }

    ui_end(app); /* content */
    if (has_scroll) {
        ui_scrollbar_draw(app, "mp_cm_sb", SCROLLBAR_W, view_h, sr.thumb);
    }
    ui_end(app); /* brow */
    ui_end(app); /* pop */
    ui_pop_font_px(app);
    return sr.animating;
}
