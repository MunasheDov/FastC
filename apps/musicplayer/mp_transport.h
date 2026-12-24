#pragma once

static void mp_draw_transport(App *app, AppState *st, MpFrame *f) {
    /* ---- 1b. Quiet Tufte Missing-File / Error Notice Strip (0px when healthy) ---- */
    if (f->show_notice) {
        UIWidget *nbar = ui_row(app, "mp_notice_bar");
        mp_style_box(nbar, 0, f->notice_bar_h, 3.0f, f->th->danger_bg);
        nbar->gap = 6;
        nbar->border = f->th->danger_border;
        ui_begin(app, nbar);

        char nmsg[320];
        b32 unavailable = f->v->audio_output == MEDIA_AUDIO_UNAVAILABLE;
        if (unavailable) {
            s8_copy_z(s8_lit(MEDIA_AUDIO_UNAVAILABLE_TEXT), nmsg, sizeof(nmsg));
        } else if (f->v->error_text[0]) {
            s8_copy_z(s8_from_cstr(f->v->error_text), nmsg, sizeof(nmsg));
        } else {
            u32 miss_n = Max(f->v->missing_tracks, f->v->playlist_missing);
            MpStrId mid = (miss_n == 1u) ? MP_STR_NOTICE_MISSING_ONE : MP_STR_NOTICE_MISSING_MANY;
            cstr_fmt(nmsg, sizeof(nmsg), mp_t(st, mid), miss_n);
        }
        UIWidget *nlbl = ui_label(app, "mp_notice_lbl", "%s", nmsg);
        nlbl->width = ui_fill();
        nlbl->height = ui_px((f32)(f->notice_bar_h - 6));
        nlbl->pad_x = 6.0f;
        nlbl->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
        nlbl->color = f->th->text_on_accent;

        if (!unavailable || f->v->missing_tracks || f->v->playlist_missing) {
            const char *rs_lbl = mp_t(st, MP_STR_BTN_RESCAN);
            i32 rescan_w = Max(64, (i32)(ui_measure_text_px(app, FONT_REGULAR, f->live_font_px, rs_lbl, -1) + 16.0f));
            UIWidget *btn_rs = ui_button(app, "mp_miss_rescan", "%s", rs_lbl);
            ui_apply_role(btn_rs, UI_ROLE_SECONDARY);
            btn_rs->width = ui_px((f32)rescan_w);
            btn_rs->height = ui_px((f32)(f->notice_bar_h - 6));
            btn_rs->tooltip = mp_t(st, MP_STR_TIP_NOTICE_RESCAN);
            if (f->modal_open) btn_rs->flags |= UI_DISABLED;
            if (!f->modal_open && ui_clicked(app, btn_rs) && f->m->rescan) {
                f->m->rescan();
                f->media_cmd_sent = 1;
            }
        }

        if (f->v->missing_tracks > 0u || f->v->playlist_missing > 0u) {
            const char *pr_lbl = mp_t(st, MP_STR_BTN_REMOVE_MISSING);
            i32 prune_w = Max(112, (i32)(ui_measure_text_px(app, FONT_REGULAR, f->live_font_px, pr_lbl, -1) + 16.0f));
            UIWidget *btn_pr = ui_button(app, "mp_miss_prune", "%s", pr_lbl);
            ui_apply_role(btn_pr, UI_ROLE_DANGER);
            btn_pr->width = ui_px((f32)prune_w);
            btn_pr->height = ui_px((f32)(f->notice_bar_h - 6));
            btn_pr->tooltip = mp_t(st, MP_STR_TIP_NOTICE_PRUNE);
            if (f->modal_open) btn_pr->flags |= UI_DISABLED;
            if (!f->modal_open && ui_clicked(app, btn_pr) && f->m->prune_missing) {
                mp_record_media_undo(app, st);
                f->m->prune_missing();
                f->media_cmd_sent = 1;
                undo_commit(app);
            }
        }
        ui_end(app);
    }

    /* ---- 2. Tufte-Minimal Scrubber + Crop Strip (Wheel-Scrollable!) ---- */
    f->scrub_y = f->main_y + f->main_h + f->notice_bar_h;
    UIWidget *scrub_bar = ui_row(app, "mp_scrub_bar");
    mp_style_box(scrub_bar, 0, f->scrub_bar_h, 3.0f, f->th->chrome_bg);
    scrub_bar->gap = 4;
    scrub_bar->border = f->th->border;
    ui_begin(app, scrub_bar);

    f32 cur_dur = f->v->duration_sec;
    f32 cur_cs = 0.0f, cur_ce = 0.0f, eff_end = 0.0f, cur_pos = 0.0f;
    b32 is_cropped = 0;
    mp_effective_playhead(st, f->v, &cur_cs, &cur_ce, &eff_end, &cur_pos, &is_cropped);

    /* Reserve right-side width for tabular time + subtle Clear Crop button */
    f32 time_tw = ui_measure_text_px(app, FONT_MONO, f->live_font_px, "00:00 / 00:00", -1) + 16.0f;
    i32 time_w = Max(112, (i32)time_tw);
    const char *crop_clr_lbl = mp_t(st, MP_STR_BTN_CLEAR_CROP);
    f32 crop_clr_tw = ui_measure_text_px(app, FONT_REGULAR, f->live_font_px, crop_clr_lbl, -1) + 16.0f;
    i32 crop_clr_w = Max(72, (i32)crop_clr_tw);
    i32 avail_scrub_row = Max(40, f->win_w - 6 - 8);
    if (time_w + crop_clr_w + 48 > avail_scrub_row) {
        crop_clr_w = Max(44, Min(crop_clr_w, avail_scrub_row / 3));
        time_w = Max(64, Min(time_w, avail_scrub_row - crop_clr_w - 48));
    }
    i32 right_total = time_w + crop_clr_w + 4 * 2;
    i32 s_x = f->view_x + 3;
    i32 s_w = Max(24, f->win_w - 6 - right_total);
    i32 s_y = f->scrub_y + 3;
    i32 s_h = f->scrub_bar_h - 6;
    f32 bar_x = (f32)s_x + 10.0f;
    f32 bar_w = Max(16.0f, (f32)s_w - 20.0f);
    f->hover_part = 0;

    if (!f->modal_open && !f->popup_block && f->v->has_track && cur_dur > 0.01f) {
        f32 x_cs = bar_x + (Clamp(0.0f, cur_cs, cur_dur) / cur_dur) * bar_w;
        f32 x_ce = bar_x + (Clamp(0.0f, eff_end, cur_dur) / cur_dur) * bar_w;
        b32 in_scrub = (f->mx >= (f32)s_x && f->mx < (f32)(s_x + s_w) && f->my >= (f32)s_y && f->my < (f32)(s_y + s_h));
        if (in_scrub) {
            /* Two non-overlapping vertical hit lanes aligned 1:1 with mp_draw_scrubber. */
            f32 pin_lane_y = (f32)s_y + Max(4.0f, (f32)(s_h - 24) * 0.5f) + 11.0f;
            if (f->my < pin_lane_y) {
                f->hover_part = 1;
            } else {
                f32 d_cs = (f->mx >= x_cs) ? (f->mx - x_cs) : (x_cs - f->mx);
                f32 d_ce = (f->mx >= x_ce) ? (f->mx - x_ce) : (x_ce - f->mx);
                if (d_cs <= 11.0f && d_cs <= d_ce) f->hover_part = 2;
                else if (d_ce <= 11.0f) f->hover_part = 3;
            }

            /* Mouse wheel adjustment on scrubber & trim handles (Shift for fine precision). */
            if (app->input.wheel_y != 0.0f && st->drag_mode == DRAG_NONE) {
                if (f->hover_part == 2 && f->m->set_crop) {
                    f32 delta = app->input.wheel_y * (f->shift_held ? 0.1f : 0.5f);
                    f32 max_s = Max(0.0f, eff_end - 0.25f);
                    f32 next_s = Clamp(0.0f, cur_cs + delta, max_s);
                    if (next_s != cur_cs) {
                        mp_record_media_undo(app, st);
                        f->m->set_crop(next_s, cur_ce, 1);
                        mp_opt_crop(st, f->v, next_s, cur_ce);
                        f->media_cmd_sent = 1;
                        undo_commit(app);
                    }
                } else if (f->hover_part == 3 && f->m->set_crop) {
                    f32 delta = app->input.wheel_y * (f->shift_held ? 0.1f : 0.5f);
                    f32 min_e = Min(cur_dur, cur_cs + 0.25f);
                    f32 next_e = Clamp(min_e, eff_end + delta, cur_dur);
                    f32 store_e = (next_e >= cur_dur - 0.1f) ? 0.0f : next_e;
                    if (store_e != cur_ce) {
                        mp_record_media_undo(app, st);
                        f->m->set_crop(cur_cs, store_e, 1);
                        mp_opt_crop(st, f->v, cur_cs, store_e);
                        f->media_cmd_sent = 1;
                        undo_commit(app);
                    }
                } else if (f->hover_part == 1 && f->m->seek) {
                    f32 delta = app->input.wheel_y * (f->shift_held ? 0.5f : 3.0f);
                    f32 next_p = Clamp(cur_cs, cur_pos + delta, eff_end);
                    mp_record_media_undo(app, st);
                    f->m->seek(next_p);
                    undo_commit(app);
                    mp_opt_pos(st, f->v, next_p);
                    f->media_cmd_sent = 1;
                }
            }

            if (f->ldown && st->drag_mode == DRAG_NONE && f->hover_part != 0) {
                f32 t = Clamp(0.0f, (f->mx - bar_x) / bar_w, 1.0f) * cur_dur;
                if (f->hover_part == 2) {
                    st->drag_mode = DRAG_CROP_START;
                    st->drag_track_hash = f->v->track_hash;
                    st->crop_preview_start = cur_cs;
                    st->crop_preview_end = cur_ce;
                    st->drag_start_val = cur_cs;
                    st->drag_start_val2 = cur_ce;
                } else if (f->hover_part == 3) {
                    st->drag_mode = DRAG_CROP_END;
                    st->drag_track_hash = f->v->track_hash;
                    st->crop_preview_start = cur_cs;
                    st->crop_preview_end = eff_end;
                    st->drag_start_val = cur_cs;
                    st->drag_start_val2 = eff_end;
                } else {
                    st->drag_mode = DRAG_SCRUB;
                    st->drag_track_hash = f->v->track_hash;
                    st->scrub_was_playing = (f->v->playing && !f->v->paused) ? 1 : 0;
                    st->scrub_preview_sec = Clamp(cur_cs, t, eff_end);
                    if (f->m->undo_begin_group) f->m->undo_begin_group();
                    if (st->scrub_was_playing && f->m->set_paused) f->m->set_paused(1);
                    mp_opt_pos(st, f->v, st->scrub_preview_sec);
                    f->media_cmd_sent = 1;
                }
            }
        }
        if (f->lheld) {
            f32 t = Clamp(0.0f, (f->mx - bar_x) / bar_w, 1.0f) * cur_dur;
            if (st->drag_mode == DRAG_SCRUB) {
                /* Visual-only preview while holding/dragging; audio stays cut until release. */
                st->scrub_preview_sec = Clamp(cur_cs, t, eff_end);
                mp_opt_pos(st, f->v, st->scrub_preview_sec);
            } else if (st->drag_mode == DRAG_CROP_START) {
                /* Visual-only preview while dragging (commits cleanly on release; zero seek stutter). */
                f32 max_s = Max(0.0f, (st->crop_preview_end > 0.05f ? st->crop_preview_end : cur_dur) - 0.25f);
                st->crop_preview_start = Clamp(0.0f, t, max_s);
            } else if (st->drag_mode == DRAG_CROP_END) {
                f32 min_e = Min(cur_dur, st->crop_preview_start + 0.25f);
                f32 next_e = Clamp(min_e, t, cur_dur);
                st->crop_preview_end = (next_e >= cur_dur - 0.15f) ? 0.0f : next_e;
            }
        }
    }

    /* Recompute live scrubber/crop coordinates immediately after scrubber input (zero 1-frame lag). */
    mp_effective_playhead(st, f->v, &cur_cs, &cur_ce, &eff_end, &cur_pos, &is_cropped);

    UIWidget *scrub_w = ui_column(app, "mp_scrubber");
    scrub_w->width = ui_fill();
    scrub_w->height = ui_px((f32)s_h);

    /* Always show tabular time readout (00:00 / 00:00 when idle). */

    if (f->v->has_track) {
        char pos_s[20], dur_s[20];
        mp_format_time((f64)Max(0.0f, cur_pos - cur_cs), pos_s, sizeof(pos_s));
        mp_format_time((f64)Max(0.0f, eff_end - cur_cs), dur_s, sizeof(dur_s));
        cstr_fmt(f->time_buf, sizeof(f->time_buf), "%s / %s", pos_s, dur_s);
    } else {
        s8_copy_z(s8_lit("00:00 / 00:00"), f->time_buf, sizeof(f->time_buf));
    }
    UIWidget *time_lbl = ui_label(app, "mp_time_lbl", "%s", f->time_buf);
    time_lbl->width = ui_px((f32)time_w);
    time_lbl->height = ui_px((f32)s_h);
    time_lbl->flags |= UI_MONO | UI_ALIGN_CENTER | UI_ELLIPSIS;
    time_lbl->color = f->v->has_track ? f->th->text_muted : f->th->text_dim;

    /* Subtle framed Clear Crop button centered vertically inside the scrubber strip. */
    i32 clr_h = Clamp(20, f->ctrl_h - 4, s_h);
    UIWidget *clr_wrap = ui_column(app, "mp_crop_clr_wrap");
    clr_wrap->width = ui_px((f32)crop_clr_w);
    clr_wrap->height = ui_px((f32)s_h);
    clr_wrap->pad_y = (f32)Max(0, (s_h - clr_h) / 2);
    ui_begin(app, clr_wrap);
    UIWidget *clr_crop = ui_button(app, "mp_crop_clr", "%s", crop_clr_lbl);
    ui_apply_role(clr_crop, UI_ROLE_PILL);
    clr_crop->background = f->th->panel_bg;
    clr_crop->border = is_cropped ? f->th->border : f->th->seam;
    clr_crop->color = is_cropped ? f->th->text_muted : f->th->text_dim;
    clr_crop->width = ui_px((f32)crop_clr_w);
    clr_crop->height = ui_px((f32)clr_h);
    clr_crop->flags |= UI_ELLIPSIS;
    if (!is_cropped || f->modal_open) clr_crop->flags |= UI_DISABLED;
    UISignal clr_sig = ui_signal(app, clr_crop);
    if (!f->modal_open && is_cropped && clr_sig.clicked && f->m->clear_crop) {
        mp_record_media_undo(app, st);
        f->m->clear_crop();
        mp_opt_crop(st, f->v, 0.0f, 0.0f);
        f->media_cmd_sent = 1;
        undo_commit(app);
    }
    ui_end(app); /* mp_crop_clr_wrap */
    ui_end(app); /* mp_scrub_bar */

    /* ---- 3. Compact Transport Bar + Framed Action Buttons + Wheel-Scrollable Volume ---- */
    i32 ico_btn_w = Max(28, f->ctrl_h + 2);
    i32 play_btn_w = Max(42, f->ctrl_h + 16);
    f32 sf_dd_x = (f32)f->view_x + 4.0f;
    UIWidget *trans = ui_row(app, "mp_trans");
    mp_style_box(trans, 0, f->trans_bar_h, 4.0f, f->th->chrome_active_bg);
    trans->gap = 5;
    ui_begin(app, trans);

    UIWidget *btn_start = ui_icon_button(app, "mp_to_start", UI_ICON_SKIP_PREV, UI_ROLE_SECONDARY,
                                         mp_t(st, MP_STR_TIP_TO_START));
    btn_start->width = ui_px((f32)ico_btn_w);
    btn_start->height = ui_px((f32)f->ctrl_h);
    sf_dd_x += (f32)ico_btn_w + 5.0f;
    if (!f->v->has_track || f->modal_open) btn_start->flags |= UI_DISABLED;
    if (!f->modal_open && f->v->has_track && ui_clicked(app, btn_start)) {
        mp_dispatch_action(app, st, f->m, f->v, MP_ACT_PREV_TRACK, 0, &f->act_env);
    }

    if (st->show_seek_btns) {
        UIWidget *btn_back5 = ui_button(app, "mp_back5", "-5s");
        ui_apply_role(btn_back5, UI_ROLE_SECONDARY);
        f32 back5_tw = ui_measure_text_px(app, FONT_REGULAR, f->live_font_px, "-5s", -1) + 14.0f;
        f32 back5_w = Max(34.0f, back5_tw);
        btn_back5->width = ui_px(back5_w);
        btn_back5->height = ui_px((f32)f->ctrl_h);
        sf_dd_x += back5_w + 5.0f;
        btn_back5->flags |= UI_ELLIPSIS;
        btn_back5->tooltip = mp_t(st, MP_STR_TIP_BACK5);
        if (!f->v->has_track || f->modal_open) btn_back5->flags |= UI_DISABLED;
        if (!f->modal_open && f->v->has_track && ui_clicked(app, btn_back5)) {
            mp_dispatch_action(app, st, f->m, f->v, MP_ACT_SEEK_REL, -5, &f->act_env);
        }
    }

    /* Focal Play/Pause button: calm neutral framed chrome matching every other button, crisp icon, no tooltip. */
    b32 show_playing = (st->drag_mode == DRAG_SCRUB) ? (st->scrub_was_playing != 0) : (f->v->playing != 0);
    UIWidget *btn_play = ui_icon_button(app, "mp_play",
                                        show_playing ? UI_ICON_PAUSE : UI_ICON_PLAY,
                                        UI_ROLE_SECONDARY, NULL);
    btn_play->width = ui_px((f32)play_btn_w);
    btn_play->height = ui_px((f32)f->ctrl_h);
    sf_dd_x += (f32)play_btn_w + 5.0f;
    if (f->modal_open) btn_play->flags |= UI_DISABLED;
    if (!f->modal_open && ui_clicked(app, btn_play)) {
        mp_dispatch_action(app, st, f->m, f->v, MP_ACT_PLAY_PAUSE, 0, &f->act_env);
    }

    if (st->show_seek_btns) {
        UIWidget *btn_fwd5 = ui_button(app, "mp_fwd5", "+5s");
        ui_apply_role(btn_fwd5, UI_ROLE_SECONDARY);
        f32 fwd5_tw = ui_measure_text_px(app, FONT_REGULAR, f->live_font_px, "+5s", -1) + 14.0f;
        f32 fwd5_w = Max(34.0f, fwd5_tw);
        btn_fwd5->width = ui_px(fwd5_w);
        btn_fwd5->height = ui_px((f32)f->ctrl_h);
        sf_dd_x += fwd5_w + 5.0f;
        btn_fwd5->flags |= UI_ELLIPSIS;
        btn_fwd5->tooltip = mp_t(st, MP_STR_TIP_FWD5);
        if (!f->v->has_track || f->modal_open) btn_fwd5->flags |= UI_DISABLED;
        if (!f->modal_open && f->v->has_track && ui_clicked(app, btn_fwd5)) {
            mp_dispatch_action(app, st, f->m, f->v, MP_ACT_SEEK_REL, +5, &f->act_env);
        }
    }

    UIWidget *btn_end = ui_icon_button(app, "mp_to_end", UI_ICON_SKIP_NEXT, UI_ROLE_SECONDARY,
                                       mp_t(st, MP_STR_TIP_TO_END));
    btn_end->width = ui_px((f32)ico_btn_w);
    btn_end->height = ui_px((f32)f->ctrl_h);
    sf_dd_x += (f32)ico_btn_w + 5.0f;
    if (!f->v->has_track || f->modal_open) btn_end->flags |= UI_DISABLED;
    if (!f->modal_open && f->v->has_track && ui_clicked(app, btn_end)) {
        mp_dispatch_action(app, st, f->m, f->v, MP_ACT_NEXT_TRACK, 0, &f->act_env);
    }

    ui_separator_v(app, "mp_tsep1", (f32)f->ctrl_h);
    sf_dd_x += 1.0f + 5.0f;

    const char *loop_tips[3] = {
        mp_t(st, MP_STR_TIP_LOOP_OFF),
        mp_t(st, MP_STR_TIP_LOOP_ALL),
        mp_t(st, MP_STR_TIP_LOOP_ONE),
    };
    UIWidget *btn_loop = ui_icon_toggle_button(app, "mp_loop",
                                               (st->loop_mode == MEDIA_LOOP_ONE) ? UI_ICON_REPEAT_ONE : UI_ICON_REPEAT,
                                               st->loop_mode != MEDIA_LOOP_OFF,
                                               loop_tips[Clamp(0, st->loop_mode, 2)]);
    btn_loop->width = ui_px((f32)ico_btn_w);
    btn_loop->height = ui_px((f32)f->ctrl_h);
    sf_dd_x += (f32)ico_btn_w + 5.0f;
    if (f->modal_open) btn_loop->flags |= UI_DISABLED;
    if (!f->modal_open && ui_clicked(app, btn_loop)) mp_dispatch_action(app, st, f->m, f->v, MP_ACT_LOOP, 0, &f->act_env);

    UIWidget *btn_shuf = ui_icon_toggle_button(app, "mp_shuffle", UI_ICON_SHUFFLE,
                                               st->shuffle != 0,
                                               st->shuffle ? mp_t(st, MP_STR_TIP_SHUFFLE_ON) : mp_t(st, MP_STR_TIP_SHUFFLE_OFF));
    btn_shuf->width = ui_px((f32)ico_btn_w);
    btn_shuf->height = ui_px((f32)f->ctrl_h);
    sf_dd_x += (f32)ico_btn_w + 5.0f;
    if (f->modal_open) btn_shuf->flags |= UI_DISABLED;
    if (!f->modal_open && ui_clicked(app, btn_shuf)) mp_dispatch_action(app, st, f->m, f->v, MP_ACT_SHUFFLE, 0, &f->act_env);

    /* MIDI-only SoundFont selector (0px chrome when playing non-MIDI formats).
     * Commits on click/Enter only (no hover disk loads). Right-click opens Global/Manager modal. */
    if (f->v->has_track && f->v->track_format == MEDIA_FMT_MIDI) {
        ui_separator_v(app, "mp_tsep_sf", (f32)f->ctrl_h);
        sf_dd_x += 1.0f + 5.0f;

        i32 sf_n = 0;
        i32 sf_cur = 0;

        const char *gref = cstr_eq(f->v->sf_default_ref, MEDIA_SF_OPL3_REF)
                               ? ""
                               : (f->v->sf_default_ref[0] ? f->v->sf_default_ref : f->v->sf_auto_path);
        const MediaSoundFontEntry *ge = mp_find_sf_entry(f->v, gref);
        if (!ge && !cstr_eq(f->v->sf_default_ref, MEDIA_SF_OPL3_REF) && f->v->sf_auto_path[0]) {
            ge = mp_find_sf_entry(f->v, f->v->sf_auto_path);
        }
        b32 g_is_opl3 = (ge == NULL) ? 1 : 0;

        cstr_fmt(g_mp_sf_lbl_buf[sf_n], sizeof(g_mp_sf_lbl_buf[sf_n]), mp_t(st, MP_STR_SF_DEFAULT_FMT),
                 f->v->sf_global_resolved_name[0] ? f->v->sf_global_resolved_name : "OPL3 FM");
        g_mp_sf_lbls[sf_n] = g_mp_sf_lbl_buf[sf_n];
        {
            const char *ghint = mp_t(st, MP_STR_SF_TIP_USE_GLOBAL);
            if (ge) {
                mp_format_sf_tooltip(st, ge, ghint,
                                     g_mp_sf_tip_buf[sf_n], sizeof(g_mp_sf_tip_buf[sf_n]));
            } else {
                mp_format_opl3_tooltip(st, ghint,
                                       g_mp_sf_tip_buf[sf_n], sizeof(g_mp_sf_tip_buf[sf_n]));
            }
            g_mp_sf_tips[sf_n] = g_mp_sf_tip_buf[sf_n];
        }
        g_mp_sf_refs[sf_n][0] = '\0';
        sf_n++;

        b32 ovr_is_opl3 = (f->v->track_sf_is_override && cstr_eq(f->v->track_sf_override_ref, MEDIA_SF_OPL3_REF)) ? 1 : 0;
        if (!g_is_opl3) {
            s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_SF_OPL3_BUILT_IN)), g_mp_sf_lbl_buf[sf_n], sizeof(g_mp_sf_lbl_buf[sf_n]));
            g_mp_sf_lbls[sf_n] = g_mp_sf_lbl_buf[sf_n];
            mp_format_opl3_tooltip(st, mp_t(st, MP_STR_SF_TIP_USE_OPL3_SONG),
                                   g_mp_sf_tip_buf[sf_n], sizeof(g_mp_sf_tip_buf[sf_n]));
            g_mp_sf_tips[sf_n] = g_mp_sf_tip_buf[sf_n];
            s8_copy_z(s8_lit(MEDIA_SF_OPL3_REF), g_mp_sf_refs[sf_n], sizeof(g_mp_sf_refs[sf_n]));
            if (ovr_is_opl3) sf_cur = sf_n;
            sf_n++;
        }

        u32 sf_cap = Min(f->v->sf_count, (u32)MEDIA_SF_MAX);
        for (u32 i = 0; i < sf_cap; ++i) {
            const MediaSoundFontEntry *e = &f->v->sf_entries[i];
            if (ge && mp_path_eq(ge->path, e->path)) continue;
            b32 is_ovr = (f->v->track_sf_is_override && mp_path_eq(f->v->track_sf_override_ref, e->path)) ? 1 : 0;
            if (e->missing) {
                cstr_fmt(g_mp_sf_lbl_buf[sf_n], sizeof(g_mp_sf_lbl_buf[sf_n]), mp_t(st, MP_STR_SF_MISSING_FMT), e->name);
            } else {
                s8_copy_z(s8_from_cstr(e->name), g_mp_sf_lbl_buf[sf_n], sizeof(g_mp_sf_lbl_buf[sf_n]));
            }
            g_mp_sf_lbls[sf_n] = g_mp_sf_lbl_buf[sf_n];
            mp_format_sf_tooltip(st, e, mp_t(st, MP_STR_SF_TIP_USE_SONG),
                                 g_mp_sf_tip_buf[sf_n], sizeof(g_mp_sf_tip_buf[sf_n]));
            g_mp_sf_tips[sf_n] = g_mp_sf_tip_buf[sf_n];
            s8_copy_z(s8_from_cstr(e->path), g_mp_sf_refs[sf_n], sizeof(g_mp_sf_refs[sf_n]));
            if (is_ovr) sf_cur = sf_n;
            sf_n++;
        }

        i32 add_idx = sf_n;
        s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_SF_ADD_OPT)), g_mp_sf_lbl_buf[sf_n], sizeof(g_mp_sf_lbl_buf[sf_n]));
        g_mp_sf_lbls[sf_n] = g_mp_sf_lbl_buf[sf_n];
        s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_SF_TIP_BROWSE_ADD)),
                  g_mp_sf_tip_buf[sf_n], sizeof(g_mp_sf_tip_buf[sf_n]));
        g_mp_sf_tips[sf_n] = g_mp_sf_tip_buf[sf_n];
        g_mp_sf_refs[sf_n][0] = '\0';
        sf_n++;

        i32 sf_choice = sf_cur;
        ui_push_font_px(app, 13.0f);
        f32 sf_tw = ui_measure_text_px(app, FONT_REGULAR, 13.0f, g_mp_sf_lbls[sf_cur], -1) + 32.0f;
        f32 sf_max_w = (f->win_w < 860) ? 124.0f : 176.0f;
        f32 sf_dd_w = Clamp(96.0f, sf_tw, sf_max_w);
        UIWidget *sf_dd = ui_dropdown_tips(app, "mp_sf_dd", &sf_choice, &st->sf_dd_preview,
                                           g_mp_sf_lbls, g_mp_sf_tips, sf_n);
        sf_dd->width = ui_px(sf_dd_w);
        sf_dd->height = ui_px((f32)f->ctrl_h);
        if (f->v->track_sf_missing) {
            sf_dd->background = f->th->danger_bg;
            sf_dd->border = f->th->danger_border;
            sf_dd->color = f->th->text_on_accent;
        } else if (f->v->track_sf_is_override) {
            sf_dd->background = f->th->accent_subtle;
            sf_dd->border = f->th->focus_border;
            sf_dd->color = f->th->text;
        } else {
            sf_dd->background = f->th->panel_bg;
            sf_dd->border = f->th->seam;
            sf_dd->color = f->th->text_muted;
        }
        {
            const MediaSoundFontEntry *eff_e = mp_find_sf_entry(f->v, f->v->track_sf_effective_path);
            const char *thint = mp_t(st, MP_STR_SF_TIP_PICK_HINT);
            if (eff_e) {
                mp_format_sf_tooltip(st, eff_e, thint,
                                     g_mp_sf_tip_scratch, sizeof(g_mp_sf_tip_scratch));
            } else {
                mp_format_opl3_tooltip(st, thint,
                                       g_mp_sf_tip_scratch, sizeof(g_mp_sf_tip_scratch));
            }
            if (f->v->track_sf_missing) {
                ui_tooltip(app, sf_dd, mp_t(st, MP_STR_SF_TIP_CHOSEN_MISSING),
                           g_mp_sf_tip_scratch);
            } else {
                ui_tooltip(app, sf_dd, "%s", g_mp_sf_tip_scratch);
            }
        }
        if (f->modal_open) sf_dd->flags |= UI_DISABLED;
        UISignal sf_sig = ui_signal(app, sf_dd);
        st->sf_dd_rect[0] = sf_dd_x;
        st->sf_dd_rect[1] = (f32)(f->view_y + f->win_h - f->ctrl_h - 6);
        st->sf_dd_rect[2] = sf_dd_w;
        st->sf_dd_rect[3] = (f32)f->ctrl_h;
        ui_pop_font_px(app);

        if (!f->modal_open && sf_sig.right_clicked) {
            mp_open_soundfonts_modal(st, f->m);
        } else if (!f->modal_open && sf_choice != sf_cur && sf_choice >= 0 && sf_choice < sf_n) {
            if (sf_choice == add_idx) {
                st->sf_picker_return_modal = MODAL_NONE;
                if (f->m && f->m->open_native_picker) {
                    f->m->open_native_picker(MEDIA_BROWSE_SOUNDFONT, f->v->music_dir, 1, 0);
                } else {
                    mp_open_sf_picker_modal(st, f->m, f->v, MODAL_NONE, 0);
                }
            } else if (f->m->soundfont_set_track) {
                mp_record_media_undo(app, st);
                f->m->soundfont_set_track(g_mp_sf_refs[sf_choice]);
                undo_commit(app);
                f->media_cmd_sent = 1;
            }
        }

        b32 ovr_matches_global = (f->v->track_sf_is_override &&
                                  ((g_is_opl3 && cstr_eq(f->v->track_sf_override_ref, MEDIA_SF_OPL3_REF)) ||
                                   (ge && mp_path_eq(ge->path, f->v->track_sf_override_ref)))) ? 1 : 0;
        if (f->v->track_sf_is_override && !ovr_matches_global && !f->v->track_sf_missing && f->win_w >= 860) {
            ui_push_font_px(app, 12.0f);
            const char *sd_lbl = mp_t(st, MP_STR_SF_SET_DEFAULT);
            f32 sd_w = ui_measure_text_px(app, FONT_REGULAR, 12.0f, sd_lbl, -1) + 14.0f;
            UIWidget *btn_sd = ui_button(app, "mp_sf_set_def", "%s", sd_lbl);
            ui_apply_role(btn_sd, UI_ROLE_QUIET);
            btn_sd->width = ui_px(Max(68.0f, sd_w));
            btn_sd->height = ui_px((f32)f->ctrl_h);
            btn_sd->color = f->th->text_muted;
            btn_sd->tooltip = mp_t(st, MP_STR_SF_TIP_MAKE_DEFAULT);
            if (f->modal_open) btn_sd->flags |= UI_DISABLED;
            if (!f->modal_open && ui_clicked(app, btn_sd) && f->m->soundfont_set_default && f->m->soundfont_set_track) {
                mp_record_media_undo(app, st);
                if (f->m->undo_begin_group) f->m->undo_begin_group();
                f->m->soundfont_set_default(f->v->track_sf_override_ref);
                f->m->soundfont_set_track("");
                if (f->m->undo_end_group) f->m->undo_end_group();
                undo_commit(app);
                f->media_cmd_sent = 1;
            }
            ui_pop_font_px(app);
        }
    }

    UIWidget *spacer = ui_column(app, "mp_trans_sp");
    spacer->width = ui_fill();
    spacer->height = ui_px((f32)f->ctrl_h);

    /* Subtle Tufte update pill when actionable, or quiet low-ink version readout at rest
     * (clicking either opens Software Updates / Settings). */
    const UpdaterAPI *uapi = (app->host && app->host->updater) ? app->host->updater : NULL;
    const UpdaterView *uview = uapi ? uapi->view : NULL;
    const char *ver_str = (uview && uview->current_version[0])
                        ? uview->current_version
#ifdef FASTC_APP_VERSION
                        : FASTC_APP_VERSION;
#else
                        : "dev";
#endif
    if (uview && (uview->state == UPDATER_AVAILABLE || uview->state == UPDATER_DOWNLOADING ||
                  uview->state == UPDATER_READY_RESTART || uview->rolled_back)) {
        char ulbl[48];
        if (uview->state == UPDATER_READY_RESTART) {
            cstr_fmt(ulbl, sizeof(ulbl), mp_t(st, MP_STR_PILL_UPD_RESTART), uview->available_version);
        } else if (uview->state == UPDATER_DOWNLOADING) {
            i32 pct = uview->download_total > 0
                ? (i32)((uview->download_bytes * 100u) / uview->download_total)
                : 0;
            cstr_fmt(ulbl, sizeof(ulbl), mp_t(st, MP_STR_PILL_UPD_DOWNLOADING), pct);
        } else if (uview->state == UPDATER_AVAILABLE) {
            cstr_fmt(ulbl, sizeof(ulbl), mp_t(st, MP_STR_PILL_UPD_READY), uview->available_version);
        } else {
            s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_PILL_UPD_ROLLED_BACK)), ulbl, sizeof(ulbl));
        }
        ui_push_font_px(app, 13.0f);
        UIWidget *upill = ui_button(app, "mp_upd_pill", "%s", ulbl);
        ui_apply_role(upill, uview->state == UPDATER_READY_RESTART ? UI_ROLE_PRIMARY : UI_ROLE_PILL);
        upill->height = ui_px((f32)f->ctrl_h);
        upill->color = (uview->state == UPDATER_READY_RESTART)
            ? f->th->text_on_accent
            : (uview->rolled_back ? f->th->warn : f->th->ok);
        ui_tooltip(app, upill, mp_t(st, MP_STR_TIP_UPD_PILL), ver_str);
        if (f->modal_open) upill->flags |= UI_DISABLED;
        if (!f->modal_open && ui_clicked(app, upill)) {
            if (uview->state == UPDATER_READY_RESTART && uapi->apply_and_restart) {
                uapi->apply_and_restart();
            } else {
                mp_dispatch_action(app, st, f->m, f->v, MP_ACT_OPEN_UPDATER, 0, &f->act_env);
            }
        }
        ui_pop_font_px(app);
    } else if (f->win_w >= 560) {
        char vlbl[32];
        cstr_fmt(vlbl, sizeof(vlbl), "v%s", ver_str);
        ui_push_font_px(app, 12.0f);
        f32 ver_w = ui_measure_text_px(app, FONT_MONO, 12.0f, vlbl, -1) + 12.0f;
        UIWidget *vbtn = ui_button(app, "mp_ver_btn", "%s", vlbl);
        ui_apply_role(vbtn, UI_ROLE_QUIET);
        vbtn->width = ui_px(Max(38.0f, ver_w));
        vbtn->height = ui_px((f32)f->ctrl_h);
        vbtn->flags |= UI_MONO | UI_ALIGN_CENTER | UI_ELLIPSIS;
        vbtn->color = f->th->text_dim;
        vbtn->color_hot = f->th->text_muted;
        ui_tooltip(app, vbtn, mp_t(st, MP_STR_TIP_VER_BTN), ver_str);
        if (f->modal_open) vbtn->flags |= UI_DISABLED;
        if (!f->modal_open && ui_clicked(app, vbtn)) {
            mp_dispatch_action(app, st, f->m, f->v, MP_ACT_OPEN_UPDATER, 0, &f->act_env);
        }
        ui_pop_font_px(app);
    }

    f->font_changed = (st->font_idx != st->last_font_idx ||
                        st->lang_idx != st->last_lang_idx ||
                        st->theme_idx != st->theme_last);

    /* Options (Gear), Folder, Command Palette & Help framed buttons in transport bar. */
    UIWidget *opt_btn = ui_icon_button(app, "mp_options_btn", UI_ICON_GEAR, UI_ROLE_SECONDARY,
                                       mp_t(st, MP_STR_TIP_OPTIONS));
    opt_btn->width = ui_px((f32)ico_btn_w);
    opt_btn->height = ui_px((f32)f->ctrl_h);
    if (f->modal_open) opt_btn->flags |= UI_DISABLED;
    if (!f->modal_open && ui_clicked(app, opt_btn)) {
        mp_dispatch_action(app, st, f->m, f->v, MP_ACT_OPEN_OPTIONS, 0, &f->act_env);
    }
    UIWidget *open_dir_btn = ui_icon_button(app, "mp_open_folder", UI_ICON_FOLDER, UI_ROLE_SECONDARY, NULL);
    open_dir_btn->width = ui_px((f32)ico_btn_w);
    open_dir_btn->height = ui_px((f32)f->ctrl_h);
    ui_tooltip(app, open_dir_btn, mp_t(st, MP_STR_TIP_OPEN_FOLDER),
               f->v->music_dir[0] ? f->v->music_dir : mp_t(st, MP_STR_NONE_PAREN));
    if (f->modal_open) open_dir_btn->flags |= UI_DISABLED;
    if (!f->modal_open && ui_clicked(app, open_dir_btn)) {
        mp_dispatch_action(app, st, f->m, f->v, MP_ACT_OPEN_FOLDER, 0, &f->act_env);
    }

    UIWidget *cmd_btn = ui_icon_button(app, "mp_cmd_btn", UI_ICON_COMMAND, UI_ROLE_SECONDARY,
                                       mp_t(st, MP_STR_TIP_PALETTE));
    cmd_btn->width = ui_px((f32)ico_btn_w);
    cmd_btn->height = ui_px((f32)f->ctrl_h);
    if (f->modal_open) cmd_btn->flags |= UI_DISABLED;
    if (!f->modal_open && ui_clicked(app, cmd_btn)) {
        mp_open_palette_modal(st);
    }

    UIWidget *help_btn = ui_button(app, "mp_help_btn", "?");
    ui_apply_role(help_btn, UI_ROLE_SECONDARY);
    help_btn->width = ui_px((f32)ico_btn_w);
    help_btn->height = ui_px((f32)f->ctrl_h);
    help_btn->flags |= UI_BOLD | UI_ALIGN_CENTER;
    help_btn->tooltip = mp_t(st, MP_STR_TIP_HELP);
    if (f->modal_open) help_btn->flags |= UI_DISABLED;
    if (!f->modal_open && ui_clicked(app, help_btn)) {
        mp_dispatch_action(app, st, f->m, f->v, MP_ACT_OPEN_HELP, 0, &f->act_env);
    }

    ui_separator_v(app, "mp_tsep2", (f32)f->ctrl_h);

    UIWidget *btn_mute = ui_icon_button(app, "mp_mute",
                                        st->muted ? UI_ICON_VOLUME_MUTE : UI_ICON_VOLUME,
                                        st->muted ? UI_ROLE_DANGER : UI_ROLE_SECONDARY,
                                        mp_t(st, MP_STR_TIP_MUTE));
    btn_mute->width = ui_px((f32)ico_btn_w);
    btn_mute->height = ui_px((f32)f->ctrl_h);
    if (f->modal_open) btn_mute->flags |= UI_DISABLED;
    if (!f->modal_open && ui_clicked(app, btn_mute)) mp_dispatch_action(app, st, f->m, f->v, MP_ACT_MUTE, 0, &f->act_env);

    f32 prev_vol = st->volume;
    UIWidget *vol_sl = ui_slider(app, "mp_vol", &st->volume, 0.0f, 1.0f);
    vol_sl->width = ui_px((f->win_w < 480) ? 48.0f : (f->win_w < 780) ? 80.0f : 114.0f);
    vol_sl->height = ui_px((f32)f->ctrl_h);
    vol_sl->flags |= UI_NO_TEXT;
    vol_sl->accent = st->muted ? f->th->border : f->th->accent_fill;
    if (f->modal_open) vol_sl->flags |= UI_DISABLED;
    if (!f->modal_open && st->volume != prev_vol) {
        st->last_volume = st->volume;
        if (f->m->set_volume) f->m->set_volume(st->volume, st->muted);
    }

    ui_end(app); /* mp_trans */
    ui_end(app); /* mp_root */

    /* Finalize scrubber & waveform draw state AFTER all crop/transport buttons ran (zero stale frame!). */
    mp_effective_playhead(st, f->v, &cur_cs, &cur_ce, &eff_end, &cur_pos, &is_cropped);
    ScrubberDrawData sdata = {
        .duration = cur_dur,
        .position = cur_pos,
        .crop_start = cur_cs,
        .crop_end = cur_ce,
        .has_track = f->v->has_track,
        .drag_mode = st->drag_mode,
        .hover_part = f->hover_part,
    };
    ui_custom_draw(app, scrub_w, mp_draw_scrubber, &sdata, sizeof(sdata));

    /* Contextual Tufte Audio Strength Graph Popover above scrubber when cropping or scrubbing. */
    f->show_wave = (!f->modal_open && f->v->has_track && cur_dur > 0.01f &&
                     (st->drag_mode == DRAG_SCRUB ||
                      st->drag_mode == DRAG_CROP_START ||
                      st->drag_mode == DRAG_CROP_END ||
                      f->hover_part == 2 || f->hover_part == 3 ||
                      clr_sig.hovered));
    if (f->show_wave) {
        UIWidget *wpop = ui_column(app, "mp_wave_pop");
        wpop->flags |= UI_FLOATING | UI_POPUP | UI_PASS_THROUGH | UI_SHADOW;
        wpop->x = s_x;
        wpop->y = Max(f->view_y + 4, f->scrub_y - WAVE_POP_H - 2);
        wpop->width = ui_px((f32)s_w);
        wpop->height = ui_px((f32)WAVE_POP_H);
        WavePopoverData wdata;
        MemoryZero(&wdata, sizeof(wdata));
        wdata.duration = cur_dur;
        wdata.position = cur_pos;
        wdata.crop_start = cur_cs;
        wdata.crop_end = cur_ce;
        wdata.drag_mode = st->drag_mode;
        wdata.hover_part = f->hover_part;
        wdata.wave_ready = f->v->wave_ready;
        wdata.lang_idx = mp_live_lang(st);
        wdata.thresh_u8 = f->v->wave_thresh_u8;
        if (f->v->wave_ready) {
            MemoryCopy(wdata.peak, f->v->wave_peak, MEDIA_WAVE_BINS);
            MemoryCopy(wdata.rms,  f->v->wave_rms,  MEDIA_WAVE_BINS);
            MemoryCopy(wdata.freq, f->v->wave_freq, MEDIA_WAVE_BINS);
        }
        ui_custom_draw(app, wpop, mp_draw_wave_popover, &wdata, sizeof(wdata));
    }
}
