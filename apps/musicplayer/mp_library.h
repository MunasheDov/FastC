#pragma once

static void mp_paint_pl_to_row(App *app, AppState *st, MpFrame *f, u32 abs_idx) {
    if (st->paint_last_row < 0) {
        st->paint_last_row = (i32)abs_idx;
        return;
    }
    if (st->paint_last_row == (i32)abs_idx) return;
    i32 step = (abs_idx > (u32)st->paint_last_row) ? 1 : -1;
    i32 cur = st->paint_last_row;
    u32 lib_cnt = Min(f->v->lib_count, (u32)MEDIA_WINDOW_ROWS);
    i32 guard = 0;
    while (cur != (i32)abs_idx && guard++ < 64) {
        cur += step;
        if (cur >= 0 && (u32)cur < f->v->filtered_tracks && f->m->playlist_add_lib_row) {
            b32 skip = 0;
            if ((u32)cur >= f->v->lib_offset && (u32)cur < f->v->lib_offset + lib_cnt) {
                const MediaRow *mr = &f->v->lib_rows[(u32)cur - f->v->lib_offset];
                skip = (mr->in_playlist || mr->missing) ? 1 : 0;
            }
            if (!skip) {
                if (!st->paint_dirty) {
                    mp_record_media_undo(app, st);
                    st->paint_dirty = 1;
                }
                f->m->playlist_add_lib_row((u32)cur);
            }
        }
    }
    st->paint_last_row = (i32)abs_idx;
}

static void mp_draw_library(App *app, AppState *st, MpFrame *f) {
    /* === Left Pane: Music Directory === */
    b32 src_is_lib = (f->v->play_source == MEDIA_SOURCE_LIBRARY && f->v->has_track);
    f->src_is_pl  = (f->v->play_source == MEDIA_SOURCE_PLAYLIST && f->v->has_track);

    UIWidget *lib_pane = ui_column(app, "mp_lib_pane");
    mp_style_box(lib_pane, f->lib_w, f->main_h, 0.0f, f->th->panel_bg);
    lib_pane->gap = 0;
    ui_begin(app, lib_pane);

    /* Compact Music pane header with inline filter (eliminates dedicated top bar). */
    UIWidget *lib_banner = ui_row(app, "mp_lib_banner");
    mp_style_box(lib_banner, f->lib_w, f->pane_title_h, 3.0f,
                 src_is_lib ? f->th->accent_subtle : f->th->chrome_bg);
    lib_banner->gap = 4;
    lib_banner->border = src_is_lib ? f->th->focus_border : f->th->seam;
    ui_begin(app, lib_banner);

    mp_format_time(f->v->library_total_sec, f->lib_dur_s, sizeof(f->lib_dur_s));

    const char *lib_name = mp_t(st, MP_STR_LIB_TITLE);
    f->miss_suf = mp_t(st, MP_STR_LIB_MISSING_SUFFIX);
    if (f->v->scan_revision == 0u && f->v->total_tracks == 0u) {
        cstr_fmt(f->lib_hdr_buf, sizeof(f->lib_hdr_buf), "%s (%s)",
                 lib_name, mp_t(st, MP_STR_LIB_SCANNING));
    } else if (f->v->filter_query[0] && f->v->missing_tracks > 0u) {
        cstr_fmt(f->lib_hdr_buf, sizeof(f->lib_hdr_buf), "%s (%u / %u \xc2\xb7 %s \xc2\xb7 %u %s)",
                 lib_name, f->v->filtered_tracks, f->v->total_tracks, f->lib_dur_s, f->v->missing_tracks, f->miss_suf);
    } else if (f->v->filter_query[0]) {
        cstr_fmt(f->lib_hdr_buf, sizeof(f->lib_hdr_buf), "%s (%u / %u \xc2\xb7 %s)",
                 lib_name, f->v->filtered_tracks, f->v->total_tracks, f->lib_dur_s);
    } else if (f->v->missing_tracks > 0u) {
        cstr_fmt(f->lib_hdr_buf, sizeof(f->lib_hdr_buf), "%s (%u \xc2\xb7 %s \xc2\xb7 %u %s)",
                 lib_name, f->v->total_tracks, f->lib_dur_s, f->v->missing_tracks, f->miss_suf);
    } else {
        cstr_fmt(f->lib_hdr_buf, sizeof(f->lib_hdr_buf), "%s (%u \xc2\xb7 %s)",
                 lib_name, f->v->total_tracks, f->lib_dur_s);
    }
    UIWidget *lib_title = ui_label(app, "mp_lib_t", "%s", f->lib_hdr_buf);
    lib_title->width = ui_fill();
    lib_title->height = ui_px((f32)f->title_ctrl_h);
    lib_title->pad_x = 4.0f;
    lib_title->flags |= UI_BOLD | UI_ELLIPSIS;
    lib_title->color = f->th->text;
    if (src_is_lib) {
        UIWidget *badge = ui_label(app, "mp_lib_badge", "%s", mp_t(st, MP_STR_BADGE_LIBRARY));
        badge->height = ui_px((f32)f->title_ctrl_h);
        badge->flags |= UI_BOLD;
        badge->color = f->th->ok;
    }

    /* Live-preview column mask (driven by mp_col_profile_dd inside right-click column menu or palette). */
    f->prof_preview_changed = (st->col_profile_preview != st->col_profile_idx);
    u32 live_col_mask = ((st->col_menu_open || st->modal == MODAL_PALETTE) &&
                         st->col_profile_preview >= 0 && st->col_profile_preview < MP_PROFILE_COUNT &&
                         st->col_profile_preview != st->col_profile_idx)
                        ? MP_COL_PROFILES[st->col_profile_preview].mask
                        : st->col_mask;
    live_col_mask &= MEDIA_COL_ALL_BITS;

    UIWidget *search_ico = ui_label(app, "mp_flt_ico", "");
    search_ico->icon = UI_ICON_SEARCH;
    search_ico->width = ui_px(18);
    search_ico->height = ui_px((f32)f->title_ctrl_h);
    search_ico->color = f->th->text_dim;

    UIWidget *flt_box = ui_textbox(app, "mp_filter", st->filter_buf, (i32)sizeof(st->filter_buf));
    flt_box->width = ui_px(Clamp(84, f->lib_w / 3 - 20, 176));
    flt_box->height = ui_px((f32)f->title_ctrl_h);
    flt_box->background = f->th->sunken_bg;
    flt_box->border = f->th->border;
    flt_box->radius = 3.0f;
    flt_box->tooltip = mp_t(st, MP_STR_TIP_FILTER);
    if (f->modal_open) flt_box->flags |= UI_DISABLED;
    if (!f->modal_open && st->filter_focus_req) {
        ui_focus(app, flt_box);
        st->filter_focus_req = 0;
    }
    if (!cstr_eq(st->filter_buf, st->last_filter_sent)) {
        s8_copy_z(s8_from_cstr(st->filter_buf), st->last_filter_sent, sizeof(st->last_filter_sent));
        if (f->m->set_filter) f->m->set_filter(st->filter_buf);
    }
    if (st->filter_buf[0]) {
        UIWidget *clr_f = ui_icon_button(app, "mp_flt_clr", UI_ICON_CLOSE, UI_ROLE_SECONDARY, mp_t(st, MP_STR_TIP_CLEAR_FILTER));
        clr_f->width = ui_px((f32)f->title_ctrl_h);
        clr_f->height = ui_px((f32)f->title_ctrl_h);
        if (f->modal_open) clr_f->flags |= UI_DISABLED;
        if (!f->modal_open && ui_clicked(app, clr_f)) {
            undo_push(app, st->filter_buf, sizeof(st->filter_buf));
            st->filter_buf[0] = '\0';
            st->last_filter_sent[0] = '\0';
            undo_commit(app);
            if (f->m->set_filter) f->m->set_filter("");
        }
    }
    ui_end(app);

    /* Dynamic Column Layout: all columns are optional & hideable; leftmost visible column flex-fills.
     * When every column is hidden (vis_count == 0), treat the Library list as empty (no scrollbar,
     * no clickable track rows, no transfer gutter buttons). */
    f->min_len_w  = Max(52, (i32)(ui_measure_text_px(app, FONT_MONO, f->live_font_px, "00:00", -1) + 10.0f));
    i32 min_date_w = Max(76, (i32)(ui_measure_text_px(app, FONT_MONO, f->live_font_px, "2026-12-31", -1) + 8.0f));
    i32 min_year_w = Max(46, (i32)(ui_measure_text_px(app, FONT_MONO, f->live_font_px, "2026", -1) + 10.0f));

    i32 vis_def[MP_LIB_COL_MAX];
    i32 vis_w[MP_LIB_COL_MAX];
    i32 vis_min[MP_LIB_COL_MAX];
    i32 vis_max[MP_LIB_COL_MAX];
    i32 vis_div_hot[MP_LIB_COL_MAX];
    i32 vis_count = 0;
    for (i32 ci = 0; ci < MP_LIB_COL_MAX; ++ci) {
        u32 bit = MP_LIB_COLS[ci].bit;
        if ((live_col_mask & bit) == 0u) continue;
        if (bit == MEDIA_COL_CUSTOM && !st->custom_col_key[0]) continue;
        i32 mn = (i32)MP_LIB_COLS[ci].min_w;
        if (bit == MEDIA_COL_LENGTH) mn = f->min_len_w;
        else if (bit == MEDIA_COL_DATE) mn = min_date_w;
        else if (bit == MEDIA_COL_YEAR) mn = min_year_w;
        vis_def[vis_count] = ci;
        vis_min[vis_count] = mn;
        vis_max[vis_count] = (i32)MP_LIB_COLS[ci].max_w;
        vis_w[vis_count] = (vis_count == 0)
                         ? mn
                         : Clamp(mn, (i32)st->col_widths[MP_LIB_COLS[ci].width_idx], vis_max[vis_count]);
        vis_div_hot[vis_count] = 0;
        vis_count++;
    }

    f32 eff_lib_content_px = (vis_count > 0) ? f->lib_content_px : 0.0f;
    f32 eff_lib_max_px     = (vis_count > 0) ? f->lib_max_px : 0.0f;
    b32 lib_has_sb = (eff_lib_max_px > 0.5f);
    i32 lib_sb_w   = lib_has_sb ? SCROLLBAR_W : 0;
    i32 lib_sb_gap = lib_has_sb ? SCROLLBAR_GUTTER_GAP : 0;

    i32 ext_rm_w = f->v->has_external_tracks ? 22 : 0;
    i32 fixed_chrome = GUTTER_W + ext_rm_w + GUTTER_SPLIT_GAP + lib_sb_w + lib_sb_gap;
    i32 min_primary_w = 56;
    while (vis_count > 1) {
        i32 dc = vis_count - 1;
        i32 avail = f->lib_w - fixed_chrome - COL_DIV_W * dc;
        if (avail >= min_primary_w + dc * 16) break;
        vis_count--;
    }
    i32 div_count = (vis_count > 1) ? (vis_count - 1) : 0;
    i32 cols_avail = Max(0, f->lib_w - fixed_chrome - COL_DIV_W * div_count);
    min_primary_w = Min(64, cols_avail);
    i32 song_area_w = cols_avail;
    i32 sum_right_w = 0;
    if (vis_count >= 1) {
        for (i32 k = 1; k < vis_count; ++k) sum_right_w += vis_w[k];
        i32 opt_budget = Max(0, cols_avail - min_primary_w);
        if (div_count > 0 && sum_right_w > opt_budget) {
            f32 scale = (sum_right_w > 0) ? ((f32)opt_budget / (f32)sum_right_w) : 1.0f;
            i32 floor_w = Max(0, opt_budget / div_count);
            sum_right_w = 0;
            for (i32 k = 1; k < vis_count; ++k) {
                i32 scaled = (i32)((f32)vis_w[k] * scale);
                vis_w[k] = Max(Min(vis_min[k], floor_w), scaled);
                sum_right_w += vis_w[k];
            }
            i32 shrink_guard = 0;
            while (sum_right_w > opt_budget && shrink_guard++ < 4096) {
                i32 widest = -1;
                for (i32 k = 1; k < vis_count; ++k) {
                    if (vis_w[k] > 0 && (widest < 0 || vis_w[k] > vis_w[widest])) widest = k;
                }
                if (widest < 0) break;
                vis_w[widest]--;
                sum_right_w--;
            }
        }
        vis_w[0] = Max(0, cols_avail - sum_right_w);
        song_area_w = vis_w[0] + sum_right_w + COL_DIV_W * div_count;
        i32 max_song_w = Max(0, f->lib_w - fixed_chrome);
        if (song_area_w > max_song_w) song_area_w = max_song_w;
    }

    /* Dedicated 6px interactive column-split dividers (exact 1:1 mouse tracking, zero sort collision). */
    f->in_lib_hdr = (!f->modal_open && !f->popup_block && f->my >= (f32)f->col_hdr_y && f->my < (f32)(f->col_hdr_y + f->hdr_row_h));
    f->any_cdiv_hot = 0;
    if (vis_count > 1) {
        f32 cur_div_x = (f32)(f->view_x + vis_w[0]);
        for (i32 k = 1; k < vis_count; ++k) {
            i32 hot = (st->drag_mode == DRAG_COL_DIV && st->col_drag_slot == k) ||
                      (f->in_lib_hdr && f->mx >= cur_div_x - 2.0f && f->mx <= cur_div_x + (f32)COL_DIV_W + 2.0f);
            vis_div_hot[k] = hot;
            if (hot) f->any_cdiv_hot = 1;
            if (f->in_lib_hdr && f->ldown && st->drag_mode == DRAG_NONE && hot) {
                u32 wi = MP_LIB_COLS[vis_def[k]].width_idx;
                undo_push(app, &st->col_widths[wi], sizeof(st->col_widths[wi]));
                if (k > 1) {
                    u32 prev_wi = MP_LIB_COLS[vis_def[k - 1]].width_idx;
                    undo_push(app, &st->col_widths[prev_wi], sizeof(st->col_widths[prev_wi]));
                    st->drag_start_val2 = Clamp(40.0f, (f32)vis_w[k - 1], 420.0f);
                } else {
                    st->drag_start_val2 = 0.0f;
                }
                st->drag_mode = DRAG_COL_DIV;
                st->col_drag_slot = k;
                st->drag_anchor_x = f->mx;
                st->drag_start_val = Clamp(40.0f, (f32)vis_w[k], 420.0f);
            }
            cur_div_x += (f32)(COL_DIV_W + vis_w[k]);
        }
    }
    if (st->drag_mode == DRAG_COL_DIV && f->lheld && st->col_drag_slot >= 1 && st->col_drag_slot < vis_count) {
        i32 k = st->col_drag_slot;
        u32 wi = MP_LIB_COLS[vis_def[k]].width_idx;
        f32 dx = f->mx - st->drag_anchor_x;
        if (k == 1) {
            f32 min_w1 = Max(40.0f, (f32)vis_min[1]);
            f32 max_fit = Min((f32)vis_max[1], (f32)(cols_avail - min_primary_w - (sum_right_w - vis_w[1])));
            if (max_fit < min_w1) max_fit = min_w1;
            st->col_widths[wi] = Clamp(40.0f, Clamp(min_w1, st->drag_start_val - dx, max_fit), 420.0f);
        } else {
            u32 prev_wi = MP_LIB_COLS[vis_def[k - 1]].width_idx;
            f32 min_prev = Max(40.0f, (f32)vis_min[k - 1]);
            f32 min_cur = Max(40.0f, (f32)vis_min[k]);
            f32 min_dx = Max(min_prev - st->drag_start_val2, st->drag_start_val - (f32)vis_max[k]);
            f32 max_dx = Min((f32)vis_max[k - 1] - st->drag_start_val2, st->drag_start_val - min_cur);
            if (min_dx > max_dx) min_dx = max_dx = 0.0f;
            f32 eff_dx = Clamp(min_dx, dx, max_dx);
            st->col_widths[wi] = Clamp(40.0f, st->drag_start_val - eff_dx, 420.0f);
            st->col_widths[prev_wi] = Clamp(40.0f, st->drag_start_val2 + eff_dx, 420.0f);
        }
    }

    b32 rdown = !f->modal_open && mouse_button_went_down(&app->input, MOUSE_BUTTON_RIGHT);
    f->open_col_menu = (f->in_lib_hdr && rdown && f->mx >= (f32)f->view_x && f->mx < (f32)(f->view_x + song_area_w));

    UIWidget *col_hdr = ui_row(app, "mp_col_hdr");
    mp_style_box(col_hdr, f->lib_w, f->hdr_row_h, 0.0f, f->th->chrome_bg);
    col_hdr->gap = 0;
    col_hdr->border = f->th->border;
    ui_begin(app, col_hdr);

    const char *arrow = st->sort_desc ? " \xe2\x96\xbe" : " \xe2\x96\xb4";
    u32 date_sort_id = st->date_mode ? MEDIA_SORT_MODIFIED : MEDIA_SORT_CREATED;
    if (vis_count == 0) {
        UIWidget *hempty = ui_button(app, "mp_sort_empty", "%s", mp_t(st, MP_STR_LIB_ALL_HIDDEN_HDR));
        ui_apply_role(hempty, UI_ROLE_QUIET);
        hempty->width = ui_px((f32)song_area_w);
        hempty->height = ui_px((f32)f->hdr_row_h);
        hempty->pad_x = 8.0f;
        hempty->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
        hempty->color = f->th->text_dim;
        hempty->tooltip = mp_t(st, MP_STR_TIP_COL_EMPTY);
        if (f->modal_open) hempty->flags |= UI_DISABLED;
        UISignal esig = ui_signal(app, hempty);
        if (!f->modal_open && (esig.clicked || esig.right_clicked)) {
            f->open_col_menu = 1;
        }
    } else {
        for (i32 k = 0; k < vis_count; ++k) {
            const MpLibColDef *cd = &MP_LIB_COLS[vis_def[k]];
            if (k > 0) {
                UIWidget *cdiv = ui_column(app, cd->div_key);
                cdiv->width = ui_px((f32)COL_DIV_W);
                cdiv->height = ui_px((f32)f->hdr_row_h);
                cdiv->tooltip = mp_t(st, MP_STR_TIP_COL_RESIZE);
                ui_custom_draw(app, cdiv, mp_draw_col_divider, &vis_div_hot[k], sizeof(vis_div_hot[k]));
            }

            u32 col_sort = (cd->bit == MEDIA_COL_DATE) ? date_sort_id : cd->sort_col;
            char lbl_buf[MEDIA_CUSTOM_KEY_MAX];
            const char *lbl = cd->label;
            if (cd->bit == MEDIA_COL_FILENAME)      lbl = mp_t(st, MP_STR_COL_FILENAME);
            else if (cd->bit == MEDIA_COL_TAG_NAME) lbl = mp_t(st, MP_STR_COL_NAME);
            else if (cd->bit == MEDIA_COL_TITLE)    lbl = mp_t(st, MP_STR_COL_TITLE);
            else if (cd->bit == MEDIA_COL_ARTIST)   lbl = mp_t(st, MP_STR_COL_ARTIST);
            else if (cd->bit == MEDIA_COL_ALBUM)    lbl = mp_t(st, MP_STR_COL_ALBUM);
            else if (cd->bit == MEDIA_COL_GENRE)    lbl = mp_t(st, MP_STR_COL_GENRE);
            else if (cd->bit == MEDIA_COL_YEAR)     lbl = mp_t(st, MP_STR_COL_YEAR);
            else if (cd->bit == MEDIA_COL_LENGTH)   lbl = mp_t(st, MP_STR_COL_LENGTH);
            else if (cd->bit == MEDIA_COL_DATE) {
                lbl = st->date_mode ? mp_t(st, MP_STR_COL_MODIFIED) : mp_t(st, MP_STR_COL_ADDED);
            } else if (cd->bit == MEDIA_COL_CUSTOM) {
                mp_format_tag_key_label(st->custom_col_key, lbl_buf, sizeof(lbl_buf));
                lbl = lbl_buf[0] ? lbl_buf : mp_t(st, MP_STR_COL_TAG_FALLBACK);
            }
            UIWidget *hb = ui_button(app, cd->hdr_key, "%s%s",
                                     lbl, (u32)st->sort_col == col_sort ? arrow : "");
            ui_apply_role(hb, UI_ROLE_QUIET);
            hb->width = ui_px((f32)vis_w[k]);
            hb->height = ui_px((f32)f->hdr_row_h);
            hb->pad_x = (k == 0) ? 8.0f : (cd->is_mono ? 4.0f : 6.0f);
            hb->flags |= ((k == 0 || !cd->is_mono) ? UI_ALIGN_LEFT : 0u) | UI_ELLIPSIS;
            ui_tooltip(app, hb, mp_t(st, MP_STR_TIP_COL_SORT), lbl);
            if ((u32)st->sort_col == col_sort) hb->flags |= UI_BOLD;
            if (f->modal_open) hb->flags |= UI_DISABLED;
            UISignal hsig = ui_signal(app, hb);
            if (!f->modal_open && hsig.right_clicked) {
                f->open_col_menu = 1;
            } else if (!f->modal_open && hsig.clicked && st->drag_mode == DRAG_NONE) {
                mp_set_sort(app, st, f->m, (i32)col_sort, cd->default_desc, 1, -1);
            }
        }
    }

    if (f->open_col_menu && !f->modal_open) {
        st->col_menu_open = 1;
        st->song_menu_open = 0;
        st->col_menu_scroll_px = 0.0f;
        st->col_menu_scroll_target = 0.0f;
        st->col_menu_scroll_grab = 0;
        st->col_menu_x = (i32)f->mx;
        st->col_menu_y = f->col_hdr_y + f->hdr_row_h + 1;
    }

    if (lib_has_sb) {
        UIWidget *sb_hdr_sp = ui_column(app, "mp_lib_sb_hdr");
        sb_hdr_sp->width = ui_px((f32)(lib_sb_w + lib_sb_gap));
        sb_hdr_sp->height = ui_px((f32)f->hdr_row_h);
    }

    UIWidget *g_hdr = ui_label(app, "mp_g_hdr", "");
    g_hdr->icon = UI_ICON_ARROW_RIGHT;
    g_hdr->width = ui_px((f32)GUTTER_W);
    g_hdr->height = ui_px((f32)f->hdr_row_h);
    g_hdr->color = f->th->text_dim;
    g_hdr->tooltip = mp_t(st, MP_STR_TIP_TRANSFER_GUTTER);

    UIWidget *g_gap_hdr = ui_column(app, "mp_g_gap_hdr");
    g_gap_hdr->width = ui_px((f32)GUTTER_SPLIT_GAP);
    g_gap_hdr->height = ui_px((f32)f->hdr_row_h);
    ui_end(app);

    /* Virtualized Library Rows (O(visible rows)) + Smooth Sub-Pixel Scroll + Right-Side Scrollbar */
    b32 in_lib = (vis_count > 0 && !f->modal_open && !f->popup_block &&
                  f->mx >= (f32)f->view_x && f->mx < (f32)(f->view_x + f->lib_w) &&
                  f->my >= (f32)f->lib_list_y && f->my < (f32)(f->lib_list_y + f->lib_list_h));
    if (in_lib && st->drag_mode == DRAG_NONE && app->input.wheel_y != 0.0f) {
        f32 lines = get_scroll_lines(&app->input, f->lib_vis);
        st->lib_scroll_target = Clamp(0.0f, st->lib_scroll_target - app->input.wheel_y * lines * (f32)f->list_row_h, eff_lib_max_px);
    }
    i32 lib_sb_x = f->view_x + song_area_w;
    f->lib_thumb = ui_scrollbar_update_px(
        app, lib_sb_x, f->lib_list_y, SCROLLBAR_W, f->lib_list_h,
        eff_lib_content_px, (f32)f->lib_list_h, &st->lib_scroll_px, &st->lib_scroll_target,
        vis_count > 0 && !f->modal_open && !f->popup_block, &st->drag_mode, DRAG_LIB_SCROLL, &st->scroll_drag_grab);
    f->scroll_anim = (vis_count > 0)
                    ? ui_scroll_smooth_step(&st->lib_scroll_px, &st->lib_scroll_target, eff_lib_max_px, app->input.dt)
                    : 0;
    i32 lib_first_row = (vis_count > 0 && f->v->filtered_tracks > 0)
                      ? Clamp(0, (i32)(st->lib_scroll_px / (f32)f->list_row_h), (i32)f->v->filtered_tracks - 1)
                      : 0;
    if (vis_count > 0) {
        st->lib_scroll = (i32)(st->lib_scroll_target / (f32)f->list_row_h + 0.5f);
    }
    u32 lib_cnt = Min(f->v->lib_count, (u32)MEDIA_WINDOW_ROWS);
    i32 lib_want = Min(f->lib_vis + 2, (i32)MEDIA_WINDOW_ROWS);
    b32 lib_win_miss = (vis_count > 0) &&
                       ((lib_first_row < (i32)f->v->lib_offset) ||
                        ((u32)(lib_first_row + lib_want) > f->v->lib_offset + lib_cnt &&
                         f->v->lib_offset + lib_cnt < f->v->filtered_tracks));
    if (lib_win_miss && f->m->set_lib_window) {
        i32 lead = Min(32, Max(0, (i32)MEDIA_WINDOW_ROWS - f->lib_vis) / 2);
        u32 next_off = (u32)Max(0, lib_first_row - lead);
        f->m->set_lib_window(next_off);
    }
    i32 lib_win_base = (vis_count > 0 && lib_first_row >= (i32)f->v->lib_offset)
                     ? Clamp(0, lib_first_row - (i32)f->v->lib_offset, (i32)lib_cnt)
                     : 0;
    i32 lib_sub_px = (vis_count > 0)
                   ? (i32)(st->lib_scroll_px - (f32)(lib_first_row * f->list_row_h) + 0.5f)
                   : 0;

    UIWidget *lib_body = ui_row(app, "mp_lib_body");
    mp_style_box(lib_body, f->lib_w, f->lib_list_h, 0.0f, f->th->panel_bg);
    lib_body->gap = 0;
    ui_begin(app, lib_body);

    UIWidget *lib_list = ui_column(app, "mp_lib_list");
    mp_style_box(lib_list, song_area_w, f->lib_list_h, 0.0f, f->th->panel_bg);
    lib_list->gap = 0;
    lib_list->scroll_y = lib_sub_px;
    ui_begin(app, lib_list);

    i32 lib_rows_to_draw = 0;
    if (vis_count == 0) {
        UIWidget *hid = ui_label(app, "mp_lib_hidden", "%s", mp_t(st, MP_STR_LIB_ALL_HIDDEN_MSG));
        hid->width = ui_fill();
        hid->height = ui_px((f32)(f->list_row_h + 4));
        hid->flags |= UI_ELLIPSIS;
        hid->color = f->th->text_muted;
    } else if (f->v->error_text[0] && f->v->total_tracks == 0) {
        UIWidget *err = ui_label(app, "mp_lib_err", "  %s", f->v->error_text);
        err->width = ui_fill();
        err->height = ui_px((f32)(f->list_row_h + 4));
        err->flags |= UI_ELLIPSIS;
        err->color = f->th->err;
    } else if (f->v->filtered_tracks == 0) {
        UIWidget *emp = ui_label(app, "mp_lib_empty", "%s",
            (f->v->scan_busy || f->v->scan_revision == 0u)
                ? mp_t(st, MP_STR_LIB_SCAN_EMPTY_HINT)
                : mp_t(st, MP_STR_LIB_EMPTY_HINT));
        emp->width = ui_fill();
        emp->height = ui_px((f32)(f->list_row_h + 4));
        emp->flags |= UI_ELLIPSIS;
        emp->color = f->th->text_muted;
    } else {
        i32 lib_avail = Max(0, (i32)lib_cnt - lib_win_base);
        i32 w_lib_safe = (ext_rm_w > 0 ? 5 : 4) + 2 * vis_count;
        i32 safe_lib_rows = Max(1, 3800 / Max(1, w_lib_safe + 6));
        lib_rows_to_draw = Min(Min(f->lib_vis + 2, Min(MEDIA_WINDOW_ROWS, safe_lib_rows)), lib_avail);
        for (i32 r = 0; r < lib_rows_to_draw; ++r) {
            const MediaRow *row = &f->v->lib_rows[lib_win_base + r];
            u32 abs_idx = f->v->lib_offset + (u32)(lib_win_base + r);
            i32 ry0 = f->lib_list_y + r * f->list_row_h - lib_sub_px;
            b32 row_hov = (!f->modal_open && !f->popup_block &&
                           (st->drag_mode == DRAG_NONE || st->drag_mode == DRAG_PAINT_PL) &&
                           f->mx >= (f32)f->view_x && f->mx < (f32)(f->view_x + song_area_w) &&
                           f->my >= (f32)f->lib_list_y && f->my < (f32)(f->lib_list_y + f->lib_list_h) &&
                           f->my >= (f32)ry0 && f->my < (f32)(ry0 + f->list_row_h));
            if (row_hov) f->any_song_row_hov = 1;

            char rk[32];
            cstr_fmt(rk, sizeof(rk), "lr_%d", r);
            UIWidget *rw = ui_row(app, rk);
            DrawColor stripe_bg = mp_row_stripe_bg(f->th);
            DrawColor rbg = row->is_playing ? mp_row_playing_bg(f->th, row_hov)
                          : row_hov         ? f->th->row_hover
                          : (abs_idx & 1u)  ? stripe_bg
                                            : f->th->panel_bg;
            mp_style_box(rw, song_area_w, f->list_row_h, 0.0f, rbg);
            rw->gap = 0;
            if (row->is_playing) {
                ui_custom_draw(app, rw, mp_draw_playing_accent, NULL, 0);
            }
            ui_begin(app, rw);

            DrawColor no_bg = draw_color(0, 0, 0, 0);
            DrawColor play_fg = f->th->ok;
            DrawColor miss_fg = f->th->err;
            DrawColor miss_tag_fg = f->th->err;

            char tip_buf[512];
            b32 has_tip = 0;
            if (row_hov && st->drag_mode == DRAG_NONE) {
                b32 always_tip = ((live_col_mask & MEDIA_COL_FILENAME) == 0u);
                has_tip = mp_format_track_tooltip(st, f->m, f->v, row, always_tip, tip_buf, sizeof(tip_buf));
            }

            b32 any_cell_pressed = 0;
            b32 any_cell_hovered = 0;
            b32 any_cell_right_clicked = 0;
            f32 cell_x = (f32)f->view_x;
            for (i32 k = 0; k < vis_count; ++k) {
                    const MpLibColDef *cd = &MP_LIB_COLS[vis_def[k]];
                    if (k > 0) {
                        char dgk[32];
                        cstr_fmt(dgk, sizeof(dgk), "ldg_%d_%d", k, r);
                        UIWidget *dg = ui_column(app, dgk);
                        dg->width = ui_px((f32)COL_DIV_W);
                        dg->height = ui_px((f32)f->list_row_h);
                        ui_custom_draw(app, dg, mp_draw_col_guide, &vis_div_hot[k], sizeof(vis_div_hot[k]));
                        cell_x += (f32)COL_DIV_W;
                    }

                    char cell_buf[MEDIA_NAME_MAX];
                    cell_buf[0] = '\0';
                    DrawColor cell_col = (k == 0)
                                       ? (row->missing ? miss_fg : row->is_playing ? play_fg : f->th->text)
                                       : (row->is_playing ? f->th->text : f->th->text_muted);
                    if (cd->bit == MEDIA_COL_FILENAME) {
                        s8_copy_z(s8_from_cstr(row->name), cell_buf, sizeof(cell_buf));
                    } else if (cd->bit == MEDIA_COL_TAG_NAME) {
                        const char *tname = row->title[0] ? row->title : row->name;
                        s8_copy_z(s8_from_cstr(tname), cell_buf, sizeof(cell_buf));
                    } else if (cd->bit == MEDIA_COL_ARTIST) {
                        s8_copy_z(s8_from_cstr(row->artist), cell_buf, sizeof(cell_buf));
                    } else if (cd->bit == MEDIA_COL_ALBUM) {
                        s8_copy_z(s8_from_cstr(row->album), cell_buf, sizeof(cell_buf));
                    } else if (cd->bit == MEDIA_COL_TITLE) {
                        s8_copy_z(s8_from_cstr(row->title), cell_buf, sizeof(cell_buf));
                    } else if (cd->bit == MEDIA_COL_GENRE) {
                        s8_copy_z(s8_from_cstr(row->genre), cell_buf, sizeof(cell_buf));
                    } else if (cd->bit == MEDIA_COL_YEAR) {
                        if (row->year > 0u) cstr_fmt(cell_buf, sizeof(cell_buf), "%u", (u32)row->year);
                        if (k > 0) cell_col = row->is_playing ? f->th->text_muted : f->th->text_dim;
                    } else if (cd->bit == MEDIA_COL_CUSTOM) {
                        f->m->lookup_extra_tag(row->extra_tags, st->custom_col_key, cell_buf, sizeof(cell_buf));
                    } else if (cd->bit == MEDIA_COL_LENGTH) {
                        if (row->missing) {
                            s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_MISSING_TAG)), cell_buf, sizeof(cell_buf));
                        } else if (row->duration_sec <= 0.0f && f->v->scan_busy) {
                            s8_copy_z(s8_lit("--:--"), cell_buf, sizeof(cell_buf));
                        } else {
                            mp_format_time((f64)f->m->row_effective_dur(row), cell_buf, sizeof(cell_buf));
                        }
                        cell_col = row->missing    ? miss_tag_fg
                                 : row->has_crop   ? f->th->warn
                                 : row->is_playing ? play_fg
                                                   : f->th->text_muted;
                    } else if (cd->bit == MEDIA_COL_DATE) {
                        mp_format_date(st->date_mode ? row->modified_sec : row->created_sec, cell_buf, sizeof(cell_buf));
                        if (k > 0) cell_col = row->is_playing ? f->th->text_muted : f->th->text_dim;
                    }

                    char ck[32];
                    if (k == 0) cstr_fmt(ck, sizeof(ck), "ln_%d", r);
                    else if (cd->bit == MEDIA_COL_LENGTH) cstr_fmt(ck, sizeof(ck), "ll_%d", r);
                    else if (cd->bit == MEDIA_COL_DATE) cstr_fmt(ck, sizeof(ck), "ld_%d", r);
                    else cstr_fmt(ck, sizeof(ck), "lc_%u_%d", cd->width_idx, r);

                    UIWidget *cb = (k == 0 && row->is_playing)
                                 ? ui_button(app, ck, "\xe2\x96\xb8 %s", cell_buf)
                                 : ui_button(app, ck, "%s", cell_buf);
                    ui_apply_role(cb, UI_ROLE_QUIET);
                    cb->width = ui_px((f32)vis_w[k]);
                    cb->height = ui_px((f32)f->list_row_h);
                    cb->pad_x = (k == 0) ? 8.0f : (cd->is_mono ? 3.0f : 6.0f);
                    cb->bg_hot = no_bg;
                    cb->bg_active = no_bg;
                    if (cd->is_mono) {
                        cb->flags |= UI_MONO | (k == 0 ? UI_ALIGN_LEFT : UI_ALIGN_CENTER) | UI_ELLIPSIS;
                    } else {
                        cb->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
                    }
                    if (k == 0 && row->is_playing) cb->flags |= UI_BOLD;
                    cb->color = cell_col;
                    cb->color_hot = cell_col;
                    if (has_tip && f->mx >= cell_x - 1.0f && f->mx < cell_x + (f32)vis_w[k] + 1.0f) {
                        ui_tooltip(app, cb, "%s", tip_buf);
                    }
                    cell_x += (f32)vis_w[k];
                    if (f->modal_open) cb->flags |= UI_DISABLED;
                    UISignal csig = ui_signal(app, cb);
                    if (csig.pressed) any_cell_pressed = 1;
                    if (csig.hovered) any_cell_hovered = 1;
                    if (csig.right_clicked) any_cell_right_clicked = 1;
            }

            if (any_cell_right_clicked && !f->modal_open && (!f->popup_block || st->song_menu_open) &&
                st->drag_mode == DRAG_NONE && !f->lheld) {
                mp_open_song_menu(st, f->m, f->v, row, (i32)f->mx, (i32)f->my);
            }

            b32 row_pressed = !f->modal_open && !f->popup_block && (any_cell_pressed ||
                                              (row_hov && f->ldown && st->drag_mode == DRAG_NONE));
            if (row_pressed) {
                st->active_list = 0;
                if (f->shift_held) {
                    if (!row->missing) {
                        st->drag_mode = DRAG_PAINT_PL;
                        st->paint_last_row = (i32)abs_idx;
                        st->paint_dirty = 0;
                        if (f->m->undo_begin_group) f->m->undo_begin_group();
                        if (!row->in_playlist) {
                            mp_record_media_undo(app, st);
                            st->paint_dirty = 1;
                            if (f->m->playlist_add_lib_row) f->m->playlist_add_lib_row(abs_idx);
                        }
                    }
                } else {
                    if (row->missing) {
                        /* Re-probe immediately on click: plays if file returned, otherwise reports missing. */
                        if (f->m->play_library_row) f->m->play_library_row(abs_idx);
                        f->media_cmd_sent = 1;
                    } else {
                        mp_record_media_undo(app, st);
                        if (f->m->play_library_row) f->m->play_library_row(abs_idx);
                        mp_opt_pos(st, f->v, 0.0f);
                        f->media_cmd_sent = 1;
                        if (st->split_ratio < 0.62f) {
                            undo_push(app, &st->split_ratio, sizeof(st->split_ratio));
                            st->split_ratio = 0.66f;
                        }
                        undo_commit(app);
                    }
                }
            }

            /* Continuous paint-drag over library rows */
            if (st->drag_mode == DRAG_PAINT_PL && f->lheld &&
                (row_hov || any_cell_hovered)) {
                mp_paint_pl_to_row(app, st, f, abs_idx);
            }

            ui_end(app); /* lr_%d */
        }
    }
    ui_end(app); /* mp_lib_list */

    /* Right-side overflow scrollbar + guarded non-interactive hairline gap before + transfer gutter */
    if (lib_has_sb) {
        ui_scrollbar_draw(app, "lib_sb", SCROLLBAR_W, f->lib_list_h, f->lib_thumb);
        UIWidget *sb_gap = ui_column(app, "mp_lib_sb_gap");
        sb_gap->width = ui_px((f32)SCROLLBAR_GUTTER_GAP);
        sb_gap->height = ui_px((f32)f->lib_list_h);
        i32 sb_hot = f->lib_thumb.hot ? 1 : 0;
        ui_custom_draw(app, sb_gap, mp_draw_col_guide, &sb_hot, sizeof(sb_hot));
    }

    /* Dedicated Transfer Gutter Column (optional x remove for user-added songs + arrow button + safe gap) */
    UIWidget *gut_col = ui_column(app, "mp_lib_gut_col");
    mp_style_box(gut_col, ext_rm_w + GUTTER_W + GUTTER_SPLIT_GAP, f->lib_list_h, 0.0f, f->th->panel_bg);
    gut_col->gap = 0;
    gut_col->scroll_y = lib_sub_px;
    ui_begin(app, gut_col);
    for (i32 r = 0; r < lib_rows_to_draw; ++r) {
        const MediaRow *row = &f->v->lib_rows[lib_win_base + r];
        u32 abs_idx = f->v->lib_offset + (u32)(lib_win_base + r);
        i32 ry0 = f->lib_list_y + r * f->list_row_h - lib_sub_px;
        b32 ext_row_hov = (!f->modal_open && !f->popup_block && row->is_external &&
                           f->mx >= (f32)f->view_x && f->mx < (f32)(f->view_x + f->lib_w) &&
                           f->my >= (f32)f->lib_list_y && f->my < (f32)(f->lib_list_y + f->lib_list_h) &&
                           f->my >= (f32)ry0 && f->my < (f32)(ry0 + f->list_row_h));
        if (ext_row_hov && !ui_has_text_focus(app) && key_went_down(&app->input, KEY_DELETE) &&
            f->m->remove_external_lib_row) {
            mp_record_media_undo(app, st);
            f->m->remove_external_lib_row(abs_idx);
            undo_commit(app);
            f->media_cmd_sent = 1;
        }
        char grk[32];
        cstr_fmt(grk, sizeof(grk), "lgr_%d", r);
        UIWidget *grw = ui_row(app, grk);
        DrawColor gbg = row->is_playing ? f->th->row_playing
                      : (abs_idx & 1u)  ? mp_row_stripe_bg(f->th)
                                        : f->th->panel_bg;
        mp_style_box(grw, ext_rm_w + GUTTER_W + GUTTER_SPLIT_GAP, f->list_row_h, 0.0f, gbg);
        grw->gap = 0;
        ui_begin(app, grw);

        if (ext_rm_w > 0) {
            if (row->is_external) {
                char xk[32];
                cstr_fmt(xk, sizeof(xk), "lx_%d", r);
                UIWidget *xbtn = ui_button(app, xk, "\xc3\x97");
                ui_apply_role(xbtn, UI_ROLE_QUIET);
                xbtn->width = ui_px((f32)ext_rm_w);
                xbtn->height = ui_px((f32)f->list_row_h);
                xbtn->padding = 0.0f;
                xbtn->color = f->th->text_dim;
                xbtn->color_hot = f->th->err;
                xbtn->tooltip = mp_t(st, MP_STR_TIP_EXT_REMOVE);
                if (f->modal_open) xbtn->flags |= UI_DISABLED;
                if (!f->modal_open && ui_clicked(app, xbtn) && f->m->remove_external_lib_row) {
                    mp_record_media_undo(app, st);
                    f->m->remove_external_lib_row(abs_idx);
                    undo_commit(app);
                    f->media_cmd_sent = 1;
                }
            } else {
                char xsp_k[32];
                cstr_fmt(xsp_k, sizeof(xsp_k), "lxs_%d", r);
                UIWidget *xsp = ui_column(app, xsp_k);
                xsp->width = ui_px((f32)ext_rm_w);
                xsp->height = ui_px((f32)f->list_row_h);
            }
        }

        char gk[32];
        cstr_fmt(gk, sizeof(gk), "lg_%d", r);
        UIWidget *gut = ui_icon_button(app, gk,
                                       row->in_playlist ? UI_ICON_CHECK : UI_ICON_ARROW_RIGHT,
                                       UI_ROLE_QUIET,
                                       row->missing
                                           ? mp_t(st, MP_STR_TIP_ROW_MISSING_DISK)
                                           : row->in_playlist
                                               ? mp_t(st, MP_STR_TIP_ROW_IN_PLAYLIST)
                                               : mp_t(st, MP_STR_TIP_ROW_ADD_PL));
        gut->width = ui_px((f32)GUTTER_W);
        gut->height = ui_px((f32)f->list_row_h);
        gut->padding = 0.0f;
        gut->color = row->in_playlist ? f->th->ok : f->th->text_dim;
        if (f->modal_open || row->missing) gut->flags |= UI_DISABLED;
        UISignal gsig = ui_signal(app, gut);
        if (!f->modal_open && !f->popup_block && !row->missing && gsig.pressed) {
            st->active_list = 0;
            st->drag_mode = DRAG_PAINT_PL;
            st->paint_last_row = (i32)abs_idx;
            st->paint_dirty = 0;
            if (f->m->undo_begin_group) f->m->undo_begin_group();
            if (!row->in_playlist) {
                mp_record_media_undo(app, st);
                st->paint_dirty = 1;
                if (f->m->playlist_add_lib_row) f->m->playlist_add_lib_row(abs_idx);
            }
        }
        if (st->drag_mode == DRAG_PAINT_PL && f->lheld && gsig.hovered) {
            mp_paint_pl_to_row(app, st, f, abs_idx);
        }

        char sk[32];
        cstr_fmt(sk, sizeof(sk), "ls_%d", r);
        UIWidget *safe_gap = ui_column(app, sk);
        safe_gap->width = ui_px((f32)GUTTER_SPLIT_GAP);
        safe_gap->height = ui_px((f32)f->list_row_h);

        ui_end(app); /* lgr_%d */
    }
    ui_end(app); /* mp_lib_gut_col */
    ui_end(app); /* mp_lib_body */
    ui_end(app); /* mp_lib_pane */
}
