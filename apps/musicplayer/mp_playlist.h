#pragma once

static void mp_draw_playlist(App *app, AppState *st, MpFrame *f) {
    /* === Center Vertical Split Divider === */
    UIWidget *div_w = ui_column(app, "mp_div");
    mp_style_box(div_w, DIVIDER_W, f->main_h, 0.0f, f->th->canvas_bg);
    i32 div_state = (f->div_hot || st->drag_mode == DRAG_PANE_SPLIT) ? 1 : 0;
    ui_custom_draw(app, div_w, mp_draw_splitter, &div_state, sizeof(div_state));

    /* === Right Pane: Persistent Playlist (Mirrored × Remove Gutter Adjacent to Split) === */
    UIWidget *pl_pane = ui_column(app, "mp_pl_pane");
    mp_style_box(pl_pane, f->pl_w, f->main_h, 0.0f, f->th->panel_bg);
    pl_pane->gap = 0;
    ui_begin(app, pl_pane);

    UIWidget *pl_banner = ui_row(app, "mp_pl_hdr");
    mp_style_box(pl_banner, f->pl_w, f->pane_title_h, 3.0f,
                 f->src_is_pl ? f->th->accent_subtle : f->th->chrome_bg);
    pl_banner->gap = 4;
    pl_banner->border = f->src_is_pl ? f->th->focus_border : f->th->seam;
    ui_begin(app, pl_banner);

    mp_format_time(f->v->playlist_total_sec, f->pl_dur_s, sizeof(f->pl_dur_s));

    const char *pl_name = mp_t(st, MP_STR_PL_TITLE);
    if (f->v->scan_revision == 0u && f->v->playlist_count > 0u && f->v->playlist_total_sec <= 0.0) {
        cstr_fmt(f->pl_hdr_buf, sizeof(f->pl_hdr_buf), "%s (%u)",
                 pl_name, f->v->playlist_count);
    } else if (f->v->playlist_missing > 0u) {
        cstr_fmt(f->pl_hdr_buf, sizeof(f->pl_hdr_buf), "%s (%u \xc2\xb7 %s \xc2\xb7 %u %s)",
                 pl_name, f->v->playlist_count, f->pl_dur_s, f->v->playlist_missing, f->miss_suf);
    } else {
        cstr_fmt(f->pl_hdr_buf, sizeof(f->pl_hdr_buf), "%s (%u \xc2\xb7 %s)",
                 pl_name, f->v->playlist_count, f->pl_dur_s);
    }
    UIWidget *pl_title = ui_label(app, "mp_pl_t", "%s", f->pl_hdr_buf);
    pl_title->tooltip = mp_t(st, MP_STR_TIP_PL_HEADER);
    pl_title->width = ui_fill();
    pl_title->height = ui_px((f32)f->title_ctrl_h);
    pl_title->pad_x = 4.0f;
    pl_title->flags |= UI_BOLD | UI_ELLIPSIS;
    pl_title->color = f->th->text;

    if (f->src_is_pl) {
        UIWidget *pbadge = ui_label(app, "mp_pl_badge", "%s", mp_t(st, MP_STR_BADGE_PLAYLIST));
        pbadge->height = ui_px((f32)f->title_ctrl_h);
        pbadge->flags |= UI_BOLD;
        pbadge->color = f->th->ok;
    }

    const char *clr_lbl = mp_t(st, MP_STR_BTN_CLEAR);
    UIWidget *pl_clr = ui_button(app, "mp_pl_clr", "%s", clr_lbl);
    ui_apply_role(pl_clr, UI_ROLE_SECONDARY);
    f32 clr_w = ui_measure_text_px(app, FONT_REGULAR, f->live_font_px, clr_lbl, -1) + 18.0f;
    pl_clr->width = ui_px(Max(48.0f, clr_w));
    pl_clr->height = ui_px((f32)f->title_ctrl_h);
    pl_clr->flags |= UI_ELLIPSIS;
    pl_clr->tooltip = mp_t(st, MP_STR_TIP_PL_CLEAR);
    if (f->v->playlist_count == 0 || f->modal_open) pl_clr->flags |= UI_DISABLED;
    if (!f->modal_open && f->v->playlist_count > 0 && ui_clicked(app, pl_clr) && f->m->playlist_clear) {
        mp_record_media_undo(app, st);
        f->m->playlist_clear();
        undo_commit(app);
    }
    ui_end(app);

    /* Mirrored Playlist Column Header: [Safe Gap | × Remove Gutter | Track | div | Length | (sb)] */
    b32 pl_has_sb = (f->pl_max_px > 0.5f);
    i32 pl_sb_w   = pl_has_sb ? SCROLLBAR_W : 0;
    i32 pl_avail  = Max(0, f->pl_w - GUTTER_SPLIT_GAP - GUTTER_W - pl_sb_w - COL_DIV_W);
    i32 max_pl_len_w = Min(160, Max(0, pl_avail - Min(64, pl_avail)));
    i32 min_pl_len_w = Min(f->min_len_w, max_pl_len_w);
    i32 pl_len_w = Clamp(min_pl_len_w, (i32)st->col_widths[MEDIA_COL_IDX_PL_LEN], max_pl_len_w);
    i32 pl_name_w = Max(0, pl_avail - pl_len_w);
    i32 pl_row_w = Max(0, f->pl_w - pl_sb_w);

    f32 x_div_pl_len = (f32)(f->pl_x + GUTTER_SPLIT_GAP + GUTTER_W + pl_name_w);
    f->cdiv_pl_len_hot = (st->drag_mode == DRAG_COL_PL_LEN) ||
                          (f->in_lib_hdr && f->mx >= x_div_pl_len - 2.0f && f->mx <= x_div_pl_len + (f32)COL_DIV_W + 2.0f);
    if (f->in_lib_hdr && f->ldown && st->drag_mode == DRAG_NONE && f->cdiv_pl_len_hot) {
        undo_push(app, &st->col_widths[MEDIA_COL_IDX_PL_LEN], sizeof(st->col_widths[MEDIA_COL_IDX_PL_LEN]));
        st->drag_mode = DRAG_COL_PL_LEN;
        st->drag_anchor_x = f->mx;
        st->drag_start_val = Clamp(40.0f, (f32)pl_len_w, 200.0f);
    }
    if (st->drag_mode == DRAG_COL_PL_LEN && f->lheld) {
        f32 dx = f->mx - st->drag_anchor_x;
        st->col_widths[MEDIA_COL_IDX_PL_LEN] = Clamp(40.0f, Clamp((f32)min_pl_len_w, st->drag_start_val - dx, (f32)max_pl_len_w), 200.0f);
    }

    UIWidget *pl_col = ui_row(app, "mp_pl_col");
    mp_style_box(pl_col, f->pl_w, f->hdr_row_h, 0.0f, f->th->chrome_bg);
    pl_col->gap = 0;
    pl_col->border = f->th->border;
    ui_begin(app, pl_col);

    UIWidget *pl_gap_hdr = ui_column(app, "mp_pl_gap_hdr");
    pl_gap_hdr->width = ui_px((f32)GUTTER_SPLIT_GAP);
    pl_gap_hdr->height = ui_px((f32)f->hdr_row_h);

    UIWidget *pc_rm = ui_label(app, "mp_pc_rm", "");
    pc_rm->icon = UI_ICON_CLOSE;
    pc_rm->width = ui_px((f32)GUTTER_W);
    pc_rm->height = ui_px((f32)f->hdr_row_h);
    pc_rm->color = f->th->text_dim;
    pc_rm->tooltip = mp_t(st, MP_STR_TIP_PL_RM_GUTTER);

    UIWidget *pc_trk = ui_label(app, "mp_pc_trk", "%s", mp_t(st, MP_STR_COL_TRACK));
    pc_trk->width = ui_px((f32)pl_name_w);
    pc_trk->height = ui_px((f32)f->hdr_row_h);
    pc_trk->pad_x = 6.0f;
    pc_trk->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
    pc_trk->color = f->th->text_muted;

    UIWidget *cdiv_pl_len = ui_column(app, "mp_cdiv_pl_len");
    cdiv_pl_len->width = ui_px((f32)COL_DIV_W);
    cdiv_pl_len->height = ui_px((f32)f->hdr_row_h);
    cdiv_pl_len->tooltip = mp_t(st, MP_STR_TIP_PL_COL_RESIZE);
    ui_custom_draw(app, cdiv_pl_len, mp_draw_col_divider, &f->cdiv_pl_len_hot, sizeof(f->cdiv_pl_len_hot));

    UIWidget *pc_len = ui_label(app, "mp_pc_len", "%s", mp_t(st, MP_STR_COL_LENGTH));
    pc_len->width = ui_px((f32)pl_len_w);
    pc_len->height = ui_px((f32)f->hdr_row_h);
    pc_len->flags |= UI_ALIGN_CENTER | UI_ELLIPSIS;
    pc_len->color = f->th->text_muted;
    if (pl_has_sb) {
        UIWidget *pl_sb_hdr = ui_column(app, "mp_pl_sb_hdr");
        pl_sb_hdr->width = ui_px((f32)pl_sb_w);
        pl_sb_hdr->height = ui_px((f32)f->hdr_row_h);
    }
    ui_end(app);

    b32 in_pl = (!f->modal_open && !f->popup_block && f->mx >= (f32)f->pl_x && f->mx < (f32)(f->view_x + f->win_w) &&
                 f->my >= (f32)f->pl_list_y && f->my < (f32)(f->pl_list_y + f->pl_list_h));
    if (in_pl && st->drag_mode == DRAG_NONE && app->input.wheel_y != 0.0f) {
        f32 lines = get_scroll_lines(&app->input, f->pl_vis);
        st->pl_scroll_target = Clamp(0.0f, st->pl_scroll_target - app->input.wheel_y * lines * (f32)f->list_row_h, f->pl_max_px);
    }
    i32 pl_sb_x = f->pl_x + pl_row_w;
    f->pl_thumb = ui_scrollbar_update_px(
        app, pl_sb_x, f->pl_list_y, SCROLLBAR_W, f->pl_list_h,
        f->pl_content_px, (f32)f->pl_list_h, &st->pl_scroll_px, &st->pl_scroll_target,
        !f->modal_open && !f->popup_block, &st->drag_mode, DRAG_PL_SCROLL, &st->scroll_drag_grab);
    if (st->drag_mode != DRAG_PAINT_REMOVE) {
        f->scroll_anim |= ui_scroll_smooth_step(&st->pl_scroll_px, &st->pl_scroll_target, f->pl_max_px, app->input.dt);
    }
    i32 pl_first_row = (f->v->playlist_count > 0)
                     ? Clamp(0, (i32)(st->pl_scroll_px / (f32)f->list_row_h), (i32)f->v->playlist_count - 1)
                     : 0;
    st->pl_scroll = (i32)(st->pl_scroll_target / (f32)f->list_row_h + 0.5f);
    u32 pl_cnt = Min(f->v->pl_count, (u32)MEDIA_WINDOW_ROWS);
    i32 pl_want = Min(f->pl_vis + 2, (i32)MEDIA_WINDOW_ROWS);
    b32 pl_win_miss = (pl_first_row < (i32)f->v->pl_offset) ||
                      ((u32)(pl_first_row + pl_want) > f->v->pl_offset + pl_cnt &&
                       f->v->pl_offset + pl_cnt < f->v->playlist_count);
    if (pl_win_miss && f->m->set_pl_window) {
        i32 lead = Min(32, Max(0, (i32)MEDIA_WINDOW_ROWS - f->pl_vis) / 2);
        u32 next_off = (u32)Max(0, pl_first_row - lead);
        f->m->set_pl_window(next_off);
    }
    i32 pl_win_base = (pl_first_row >= (i32)f->v->pl_offset)
                    ? Clamp(0, pl_first_row - (i32)f->v->pl_offset, (i32)pl_cnt)
                    : 0;
    i32 pl_sub_px = (i32)(st->pl_scroll_px - (f32)(pl_first_row * f->list_row_h) + 0.5f);

    UIWidget *pl_body = ui_row(app, "mp_pl_body");
    mp_style_box(pl_body, f->pl_w, f->pl_list_h, 0.0f, f->th->panel_bg);
    pl_body->gap = 0;
    ui_begin(app, pl_body);

    UIWidget *pl_list = ui_column(app, "mp_pl_list");
    mp_style_box(pl_list, pl_row_w, f->pl_list_h, 0.0f, f->th->panel_bg);
    pl_list->gap = 0;
    pl_list->scroll_y = pl_sub_px;
    ui_begin(app, pl_list);

    if (f->v->playlist_count > 0) {
        i32 pl_rows_avail = Max(0, (i32)pl_cnt - pl_win_base);
        i32 rows_to_draw = Min(Min(f->pl_vis + 2, MEDIA_WINDOW_ROWS), pl_rows_avail);
        i32 pl_song_x0 = f->pl_x + GUTTER_SPLIT_GAP + GUTTER_W;
        i32 pl_song_x1 = f->pl_x + pl_row_w;
        for (i32 r = 0; r < rows_to_draw; ++r) {
            const MediaRow *row = &f->v->pl_rows[pl_win_base + r];
            u32 pidx = f->v->pl_offset + (u32)(pl_win_base + r);
            b32 marked_rm = (st->drag_mode == DRAG_PAINT_REMOVE && mp_paint_rm_has(st, (i32)pidx));
            i32 ry0 = f->pl_list_y + r * f->list_row_h - pl_sub_px;
            b32 row_hov = (!f->modal_open && !f->popup_block &&
                           (st->drag_mode == DRAG_NONE || st->drag_mode == DRAG_PL_REORDER ||
                            st->drag_mode == DRAG_PAINT_REMOVE) &&
                           f->mx >= (f32)pl_song_x0 && f->mx < (f32)pl_song_x1 &&
                           f->my >= (f32)f->pl_list_y && f->my < (f32)(f->pl_list_y + f->pl_list_h) &&
                           f->my >= (f32)ry0 && f->my < (f32)(ry0 + f->list_row_h));
            if (row_hov) f->any_song_row_hov = 1;

            char rk[32];
            cstr_fmt(rk, sizeof(rk), "pr_%d", r);
            UIWidget *rw = ui_row(app, rk);
            DrawColor rm_bg = draw_color(f->th->danger_bg.r, f->th->danger_bg.g, f->th->danger_bg.b,
                                         f->th->is_light ? 90 : 210);
            DrawColor rbg = marked_rm       ? rm_bg
                          : row->is_playing ? mp_row_playing_bg(f->th, row_hov)
                          : row_hov         ? f->th->row_hover
                          : (pidx & 1u)     ? mp_row_stripe_bg(f->th)
                                            : f->th->panel_bg;
            mp_style_box(rw, pl_row_w, f->list_row_h, 0.0f, rbg);
            rw->gap = 0;
            if (row->is_playing && !marked_rm) {
                ui_custom_draw(app, rw, mp_draw_playing_accent, NULL, 0);
            }
            ui_begin(app, rw);

            /* Mirrored safe non-interactive gap between split divider and × remove gutter */
            char psk[32];
            cstr_fmt(psk, sizeof(psk), "ps_%d", r);
            UIWidget *pl_gap = ui_column(app, psk);
            pl_gap->width = ui_px((f32)GUTTER_SPLIT_GAP);
            pl_gap->height = ui_px((f32)f->list_row_h);

            /* Mirrored × remove gutter: click or drag down to paint removals atomically */
            char xk[32];
            cstr_fmt(xk, sizeof(xk), "px_%d", r);
            UIWidget *rm = ui_icon_button(app, xk, UI_ICON_CLOSE, UI_ROLE_QUIET,
                                          mp_t(st, MP_STR_TIP_PL_ROW_RM));
            rm->width = ui_px((f32)GUTTER_W);
            rm->height = ui_px((f32)f->list_row_h);
            rm->padding = 0.0f;
            rm->color = marked_rm ? f->th->err : f->th->text_dim;
            if (f->modal_open) rm->flags |= UI_DISABLED;
            UISignal rsig = ui_signal(app, rm);
            if (!f->modal_open && !f->popup_block && rsig.pressed) {
                st->active_list = 1;
                st->drag_mode = DRAG_PAINT_REMOVE;
                st->paint_rm_base = 0;
                st->paint_rm_start = (i32)pidx;
                st->paint_last_row = (i32)pidx;
            }

            DrawColor no_bg = draw_color(0, 0, 0, 0);
            DrawColor play_fg = f->th->ok;
            DrawColor miss_fg = f->th->err;
            DrawColor miss_tag_fg = f->th->err;

            char pl_tip[512];
            b32 has_pl_tip = 0;
            if (row_hov && st->drag_mode == DRAG_NONE) {
                has_pl_tip = mp_format_track_tooltip(st, f->m, f->v, row, 0, pl_tip, sizeof(pl_tip));
            }
            char nk[32];
            cstr_fmt(nk, sizeof(nk), "pn_%d", r);
            UIWidget *nb = ui_button(app, nk, "%s%s",
                                     row->is_playing ? "\xe2\x96\xb8 " : "",
                                     row->name);
            ui_apply_role(nb, UI_ROLE_QUIET);
            nb->width = ui_px((f32)pl_name_w);
            nb->height = ui_px((f32)f->list_row_h);
            nb->pad_x = 6.0f;
            nb->bg_hot = no_bg;
            nb->bg_active = no_bg;
            nb->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            if (row->is_playing) nb->flags |= UI_BOLD;
            nb->color = marked_rm       ? f->th->err
                      : row->missing    ? miss_fg
                      : row->is_playing ? play_fg
                                        : f->th->text;
            nb->color_hot = nb->color;
            if (has_pl_tip && f->mx < (f32)(pl_song_x0 + pl_name_w + COL_DIV_W)) {
                ui_tooltip(app, nb, "%s", pl_tip);
            }
            if (f->modal_open) nb->flags |= UI_DISABLED;
            UISignal nsig = ui_signal(app, nb);

            char pdk[32];
            cstr_fmt(pdk, sizeof(pdk), "pd_%d", r);
            UIWidget *pdg = ui_column(app, pdk);
            pdg->width = ui_px((f32)COL_DIV_W);
            pdg->height = ui_px((f32)f->list_row_h);
            ui_custom_draw(app, pdg, mp_draw_col_guide, &f->cdiv_pl_len_hot, sizeof(f->cdiv_pl_len_hot));

            char lbuf[24];
            if (row->missing) {
                s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_MISSING_TAG)), lbuf, sizeof(lbuf));
            } else if (row->track_id == 0xFFFFFFFFu && f->v->scan_revision == 0u) {
                s8_copy_z(s8_lit("--:--"), lbuf, sizeof(lbuf));
            } else {
                mp_format_time((f64)f->m->row_effective_dur(row), lbuf, sizeof(lbuf));
            }
            char lk[32];
            cstr_fmt(lk, sizeof(lk), "pl_%d", r);
            UIWidget *ll = ui_button(app, lk, "%s", lbuf);
            ui_apply_role(ll, UI_ROLE_QUIET);
            ll->width = ui_px((f32)pl_len_w);
            ll->height = ui_px((f32)f->list_row_h);
            ll->pad_x = 3.0f;
            ll->bg_hot = no_bg;
            ll->bg_active = no_bg;
            ll->flags |= UI_MONO | UI_ALIGN_CENTER | UI_ELLIPSIS;
            ll->color = marked_rm       ? f->th->err
                      : row->missing    ? miss_tag_fg
                      : row->has_crop   ? f->th->warn
                      : row->is_playing ? play_fg
                                        : f->th->text_muted;
            ll->color_hot = ll->color;
            if (has_pl_tip && f->mx >= (f32)(pl_song_x0 + pl_name_w)) {
                ui_tooltip(app, ll, "%s", pl_tip);
            }
            if (f->modal_open) ll->flags |= UI_DISABLED;
            UISignal lsig = ui_signal(app, ll);

            if (!f->modal_open && (!f->popup_block || st->song_menu_open) &&
                st->drag_mode == DRAG_NONE && !f->lheld &&
                (nsig.right_clicked || lsig.right_clicked)) {
                mp_open_song_menu(st, f->m, f->v, row, (i32)f->mx, (i32)f->my);
            }

            b32 row_mid = !f->modal_open && !f->popup_block &&
                          (nsig.middle_clicked || lsig.middle_clicked || (row_hov && f->mdown));
            b32 row_pressed = !f->modal_open && !f->popup_block && (nsig.pressed || lsig.pressed ||
                                              (row_hov && f->ldown && st->drag_mode == DRAG_NONE));
            if (row_mid) {
                st->active_list = 1;
                if (f->m->playlist_remove_row) {
                    mp_record_media_undo(app, st);
                    f->m->playlist_remove_row(pidx);
                    undo_commit(app);
                }
            } else if (row_pressed) {
                st->active_list = 1;
                if (f->shift_held) {
                    st->drag_mode = DRAG_PAINT_REMOVE;
                    st->paint_rm_base = 0;
                    st->paint_rm_start = (i32)pidx;
                    st->paint_last_row = (i32)pidx;
                } else {
                    st->drag_mode = DRAG_PL_REORDER;
                    st->pl_drag_from = (i32)pidx;
                    st->paint_dirty = 0;
                    if (f->m->undo_begin_group) f->m->undo_begin_group();
                }
            }
            if (st->drag_mode == DRAG_PAINT_REMOVE && f->lheld &&
                (rsig.hovered || row_hov || nsig.hovered || lsig.hovered)) {
                st->paint_last_row = (i32)pidx;
            }
            if (st->drag_mode == DRAG_PL_REORDER && f->lheld && (row_hov || nsig.hovered || lsig.hovered) &&
                st->pl_drag_from >= 0 && st->pl_drag_from != (i32)pidx) {
                if (f->m->playlist_move_row) {
                    if (!st->paint_dirty) {
                        mp_record_media_undo(app, st);
                        st->paint_dirty = 1;
                    }
                    f->m->playlist_move_row((u32)st->pl_drag_from, pidx);
                    st->pl_drag_from = (i32)pidx;
                }
            }

            ui_end(app);
        }
    }
    ui_end(app); /* mp_pl_list */
    if (pl_has_sb) {
        ui_scrollbar_draw(app, "pl_sb", SCROLLBAR_W, f->pl_list_h, f->pl_thumb);
    }
    ui_end(app); /* mp_pl_body */
    ui_end(app); /* mp_pl_pane */
    ui_end(app); /* mp_split */
}
