#pragma once

// Owned by draw; act_env points into this same frame.
typedef struct MpFrame {
    /* Frame setup and input */
    const UITheme *th;
    const MediaAPI *m;
    const MediaView *v;
    b32 media_cmd_sent;
    f32 live_font_px;
    i32 pane_title_h;
    i32 hdr_row_h;
    i32 list_row_h;
    i32 title_ctrl_h;
    i32 ctrl_h;
    i32 scrub_bar_h;
    i32 trans_bar_h;
    i32 view_x;
    i32 view_y;
    i32 win_w;
    i32 win_h;
    f32 mx;
    f32 my;
    b32 show_notice;
    i32 notice_bar_h;
    i32 main_y;
    i32 main_h;
    i32 lib_w;
    i32 pl_w;
    i32 pl_x;
    i32 col_hdr_y;
    i32 lib_list_y;
    i32 lib_list_h;
    i32 lib_vis;
    f32 lib_content_px;
    f32 lib_max_px;
    i32 pl_list_y;
    i32 pl_list_h;
    i32 pl_vis;
    f32 pl_content_px;
    f32 pl_max_px;
    b32 modal_open;
    b32 popup_block;
    MpActionEnv act_env;
    b32 ldown;
    b32 lheld;
    b32 mdown;
    b32 shift_held;
    i32 div_hot;
    b32 any_song_row_hov;

    /* Library */
    b32 src_is_pl;
    char lib_dur_s[32];
    char lib_hdr_buf[128];
    const char *miss_suf;
    b32 prof_preview_changed;
    i32 min_len_w;
    b32 in_lib_hdr;
    b32 any_cdiv_hot;
    b32 open_col_menu;
    UIScrollThumb lib_thumb;
    b32 scroll_anim;

    /* Playlist */
    char pl_dur_s[32];
    char pl_hdr_buf[128];
    i32 cdiv_pl_len_hot;
    UIScrollThumb pl_thumb;

    /* Transport */
    i32 scrub_y;
    i32 hover_part;
    char time_buf[48];
    b32 font_changed;
    b32 show_wave;
} MpFrame;

static b32 mp_begin_frame(App *app, AppState *st, MpFrame *f) {
    f->th = ui_theme();
    f->m = (app->host && app->host->media) ? app->host->media : NULL;
    f->v = f->m ? f->m->view : NULL;

    if (!st->initialized) setup(app, st);
    ui_widgets_set_close_tooltip(mp_t(st, MP_STR_TIP_MODAL_CLOSE));
    ui_set_root_padding(app, (f32)ROOT_PAD);
    if (!mp_f32_finite(st->split_ratio) || st->split_ratio < 0.25f || st->split_ratio > 0.80f) st->split_ratio = 0.62f;
    if (!mp_f32_finite(st->volume)) st->volume = 0.65f;
    st->volume = Clamp(0.0f, st->volume, 1.0f);
    if (!mp_f32_finite(st->last_volume)) st->last_volume = st->volume;
    st->last_volume = Clamp(0.0f, st->last_volume, 1.0f);
    st->col_mask &= MEDIA_COL_ALL_BITS;
    if (!mp_f32_finite(st->col_widths[MEDIA_COL_IDX_PL_LEN]) ||
        st->col_widths[MEDIA_COL_IDX_PL_LEN] < 40.0f || st->col_widths[MEDIA_COL_IDX_PL_LEN] > 200.0f) {
        st->col_widths[MEDIA_COL_IDX_PL_LEN] = 64.0f;
    }
    for (i32 ci = 1; ci < MP_LIB_COL_MAX; ++ci) {
        u32 wi = MP_LIB_COLS[ci].width_idx;
        if (!mp_f32_finite(st->col_widths[wi]) || st->col_widths[wi] < 40.0f || st->col_widths[wi] > 420.0f) {
            st->col_widths[wi] = MP_LIB_COLS[ci].default_w;
        }
    }
    st->col_profile_idx = Clamp(0, st->col_profile_idx, MP_PROFILE_CUSTOM);
    st->col_profile_preview = Clamp(0, st->col_profile_preview, MP_PROFILE_CUSTOM);
    if (!st->col_menu_open && st->modal != MODAL_PALETTE) {
        st->col_profile_preview = st->col_profile_idx;
    }
    if (st->font_idx < 0 || st->font_idx >= MP_FONT_COUNT) st->font_idx = MP_FONT_DEFAULT;
    if (st->font_preview_idx < 0 || st->font_preview_idx >= MP_FONT_COUNT) st->font_preview_idx = st->font_idx;
    if (st->last_font_idx < 0 || st->last_font_idx >= MP_FONT_COUNT) st->last_font_idx = st->font_idx;
    st->theme_idx = Clamp(0, st->theme_idx, UI_THEME_COUNT - 1);
    st->theme_preview = Clamp(0, st->theme_preview, UI_THEME_COUNT - 1);
    st->theme_last = Clamp(0, st->theme_last, UI_THEME_COUNT - 1);
    if (st->modal != MODAL_OPTIONS && st->modal != MODAL_PALETTE) {
        st->theme_preview = st->theme_idx;
        st->font_preview_idx = st->font_idx;
        st->lang_preview_idx = st->lang_idx;
    }

    if (!f->m || !f->v) {
        UIWidget *root = ui_column(app, "mp_offline");
        mp_style_box(root, 0, 0, 20.0f, f->th->canvas_bg);
        ui_begin(app, root);
        UIWidget *lbl = ui_label(app, "mp_no_media", "%s", mp_t(st, MP_STR_OFFLINE_MSG));
        lbl->color = f->th->text_muted;
        ui_end(app);
        return 0;
    }

    if (!f->v->music_dir[0] && !f->v->scan_busy && f->m->set_app_name) {
        f->m->set_app_name("musicplayer");
    }

    /* Native OS picker fallback (opens built-in picker modal if OS dialog unavailable or headless). */
    if (f->v->picker_fallback_seq != st->last_picker_fb_seq) {
        st->last_picker_fb_seq = f->v->picker_fallback_seq;
        if (f->v->picker_fallback_mode == MEDIA_BROWSE_SOUNDFONT) {
            mp_open_sf_picker_modal(st, f->m, f->v, st->sf_picker_return_modal, f->v->picker_fallback_default);
        } else {
            mp_open_folder_modal(st, f->m, f->v);
        }
    }

    /* Host-originated transient toast & SoundFont drop animation feedback. */
    if (f->v->toast_seq != st->last_toast_seq) {
        st->last_toast_seq = f->v->toast_seq;
        if (f->v->toast_text[0]) {
            b32 has_sf_drop = (f->v->toast_kind == MEDIA_TOAST_SF && f->v->toast_badge[0] &&
                               f->v->toast_drop_x >= 0.0f && f->v->toast_drop_y >= 0.0f) ? 1 : 0;
            b32 sf_dd_visible = (f->v->has_track && f->v->track_format == MEDIA_FMT_MIDI &&
                                 st->modal == MODAL_NONE) ? 1 : 0;
            st->toast_kind = f->v->toast_kind;
            s8_copy_z(s8_from_cstr(f->v->toast_badge), st->toast_badge, sizeof(st->toast_badge));
            /* When on a MIDI track with the SoundFont dropdown visible, animate the pill straight
             * into the dropdown and skip the redundant toast. Otherwise show a clean bottom-right toast. */
            if (has_sf_drop && sf_dd_visible) {
                st->sf_fly_x0 = f->v->toast_drop_x;
                st->sf_fly_y0 = f->v->toast_drop_y;
                st->sf_fly_t = 1.0f;
                st->toast_text[0] = '\0';
                st->toast_timer = 0.0f;
            } else {
                st->sf_fly_t = 0.0f;
                s8_copy_z(s8_from_cstr(f->v->toast_text), st->toast_text, sizeof(st->toast_text));
                st->toast_duration = (f->v->toast_kind == MEDIA_TOAST_ERR) ? 3.8f : 2.8f;
                st->toast_timer = st->toast_duration;
            }
        }
    }
    {
        f32 toast_dt = Clamp(0.0f, app->input.dt, 0.1f);
        if (st->toast_timer > 0.0f) {
            st->toast_timer -= toast_dt;
            if (st->toast_timer <= 0.0f) {
                st->toast_timer = 0.0f;
                st->toast_text[0] = '\0';
            }
        }
        if (st->sf_fly_t > 0.0f) {
            st->sf_fly_t -= toast_dt / 0.42f;
            if (st->sf_fly_t < 0.0f) st->sf_fly_t = 0.0f;
        }
    }

    /* Detect external music_dir changes (e.g. dropping a folder onto the window):
     * reset library scroll and dismiss the folder picker if it was open. */
    if (f->v->music_dir[0]) {
        if (!st->last_music_dir[0]) {
            s8_copy_z(s8_from_cstr(f->v->music_dir), st->last_music_dir, sizeof(st->last_music_dir));
        } else if (!cstr_eq(f->v->music_dir, st->last_music_dir)) {
            s8_copy_z(s8_from_cstr(f->v->music_dir), st->last_music_dir, sizeof(st->last_music_dir));
            st->lib_scroll = 0;
            st->lib_scroll_px = 0.0f;
            st->lib_scroll_target = 0.0f;
            if (st->modal == MODAL_FOLDER) {
                st->modal = MODAL_NONE;
                ui_focus(app, NULL);
            }
        }
    }

    /* Clear optimistic scrubber overrides once Host publishes a newer MediaView revision. */
    if (st->opt_mask && f->v->revision != st->opt_view_rev) {
        st->opt_mask = 0;
    }
    f->media_cmd_sent = 0;

    /* Unified Ctrl+Z / Ctrl+Y sync with Host dynamic playlist/crop/drop snapshots. */
    if (st->media_undo_cursor != st->synced_undo_cursor) {
        st->synced_undo_cursor = st->media_undo_cursor;
        st->last_host_undo_cursor = st->media_undo_cursor;
        if (f->m->sync_undo_cursor) f->m->sync_undo_cursor(st->media_undo_cursor);
    } else if (f->v->undo_max < st->media_undo_cursor) {
        /* Host undo history was reset (e.g. host_restart) or rejected a speculative step. */
        st->media_undo_cursor = f->v->undo_cursor;
        st->synced_undo_cursor = f->v->undo_cursor;
        st->last_host_undo_cursor = f->v->undo_cursor;
    } else if (f->v->undo_cursor != st->last_host_undo_cursor) {
        if (f->v->undo_cursor > st->media_undo_cursor) {
            undo_push(app, &st->media_undo_cursor, sizeof(st->media_undo_cursor));
            st->media_undo_cursor = f->v->undo_cursor;
            st->synced_undo_cursor = f->v->undo_cursor;
            undo_commit(app);
        }
        st->last_host_undo_cursor = f->v->undo_cursor;
    }

    /* Sync initial persisted sort/columns/loop/shuffle/volume once Host attaches app config,
     * so standalone Frame 1 renders with saved prefs immediately (zero flash/jump). */
    b32 prefs_ready = (f->v->music_dir[0] != '\0' || f->v->scan_revision > 0u) ? 1 : 0;
    if (!st->prefs_synced && prefs_ready) {
        st->prefs_synced = 1;
        if (f->v->scan_revision > 0u) st->last_scan_rev = (i32)f->v->scan_revision;
        st->sort_col = (i32)f->v->sort_col;
        st->sort_desc = f->v->sort_desc ? 1 : 0;
        st->col_mask = f->v->col_mask & MEDIA_COL_ALL_BITS;
        st->last_col_mask = st->col_mask;
        st->date_mode = (f->v->col_date_mode || f->v->sort_col == MEDIA_SORT_MODIFIED) ? 1 : 0;
        st->last_date_mode = st->date_mode;
        s8_copy_z(s8_from_cstr(f->v->custom_col_key), st->custom_col_key, sizeof(st->custom_col_key));
        s8_copy_z(s8_from_cstr(f->v->custom_col_key), st->last_custom_col_key, sizeof(st->last_custom_col_key));
        for (u32 ci = 0u; ci < MEDIA_COL_COUNT; ++ci) {
            if (f->v->col_widths[ci] >= 40.0f && f->v->col_widths[ci] <= 420.0f) {
                st->col_widths[ci] = f->v->col_widths[ci];
                st->last_col_widths[ci] = f->v->col_widths[ci];
            }
        }
        st->col_profile_idx = mp_profile_for_mask(st->col_mask);
        st->col_profile_preview = st->col_profile_idx;
        st->loop_mode = (i32)f->v->loop_mode;
        st->shuffle = f->v->shuffle ? 1 : 0;
        st->normalize = f->v->normalize ? 1 : 0;
        st->autoplay_on_launch = f->v->autoplay_on_launch ? 1 : 0;
        st->show_seek_btns = f->v->show_seek_btns ? 1 : 0;
        st->volume = mp_f32_finite(f->v->volume) ? Clamp(0.0f, f->v->volume, 1.0f) : 0.65f;
        st->muted = f->v->muted ? 1 : 0;
        st->last_loop_mode = st->loop_mode;
        st->last_shuffle = st->shuffle;
        st->last_normalize = st->normalize;
        st->last_autoplay_on_launch = st->autoplay_on_launch;
        st->last_show_seek_btns = st->show_seek_btns;
        st->last_volume = st->volume;
        st->last_muted = st->muted;
        if (f->v->font_px >= 10.0f && f->v->font_px <= 28.0f) {
            i32 fi = mp_font_idx_for_px(f->v->font_px);
            st->font_idx = fi;
            st->font_preview_idx = fi;
            st->last_font_idx = fi;
        }
        if (!st->lang_synced) {
            i32 lid = mp_lang_index_by_code(f->v->lang_code);
            st->lang_idx = lid;
            st->lang_preview_idx = lid;
            st->last_lang_idx = lid;
            st->lang_synced = 1;
        }
        if (st->media_undo_cursor == 0 && (f->v->scan_revision > 0u || f->v->undo_cursor > 0)) {
            st->media_undo_cursor = f->v->undo_cursor;
            st->synced_undo_cursor = f->v->undo_cursor;
            st->last_host_undo_cursor = f->v->undo_cursor;
        }
    } else if (st->prefs_synced) {
        if (st->last_scan_rev == 0 && f->v->scan_revision > 0u) {
            st->last_scan_rev = (i32)f->v->scan_revision;
            if (st->media_undo_cursor == 0) {
                st->media_undo_cursor = f->v->undo_cursor;
                st->synced_undo_cursor = f->v->undo_cursor;
                st->last_host_undo_cursor = f->v->undo_cursor;
            }
        }
        if ((i32)f->v->sort_col != st->sort_col || (f->v->sort_desc ? 1 : 0) != st->sort_desc) {
            if (f->m->set_sort) f->m->set_sort((u32)st->sort_col, st->sort_desc);
        }
        if (st->col_mask != st->last_col_mask || st->date_mode != st->last_date_mode ||
            !cstr_eq(st->custom_col_key, st->last_custom_col_key)) {
            st->last_col_mask = st->col_mask;
            st->last_date_mode = st->date_mode;
            s8_copy_z(s8_from_cstr(st->custom_col_key), st->last_custom_col_key, sizeof(st->last_custom_col_key));
            st->col_profile_idx = mp_profile_for_mask(st->col_mask);
            st->col_profile_preview = st->col_profile_idx;
            if (f->m->set_columns) f->m->set_columns(st->col_mask, st->date_mode, st->custom_col_key);
        }
        if (st->drag_mode == DRAG_NONE) {
            for (u32 ci = 0u; ci < MEDIA_COL_COUNT; ++ci) {
                f32 diff = st->col_widths[ci] - st->last_col_widths[ci];
                if (diff < -0.25f || diff > 0.25f) {
                    st->last_col_widths[ci] = st->col_widths[ci];
                    if (f->m->set_col_width) f->m->set_col_width(ci, st->col_widths[ci]);
                }
            }
        }
        /* Propagate Ctrl+Z / Ctrl+Y restored playback toggles & volume back to Host audio engine. */
        if (st->loop_mode != st->last_loop_mode) {
            st->last_loop_mode = st->loop_mode;
            if (f->m->set_loop) f->m->set_loop((u32)st->loop_mode);
        }
        if (st->shuffle != st->last_shuffle) {
            st->last_shuffle = st->shuffle;
            if (f->m->set_shuffle) f->m->set_shuffle(st->shuffle);
        }
        if (st->normalize != st->last_normalize) {
            st->last_normalize = st->normalize;
            if (f->m->set_normalize) f->m->set_normalize(st->normalize);
        }
        if (st->autoplay_on_launch != st->last_autoplay_on_launch) {
            st->last_autoplay_on_launch = st->autoplay_on_launch;
            if (f->m->set_autoplay) f->m->set_autoplay(st->autoplay_on_launch);
        }
        if (st->show_seek_btns != st->last_show_seek_btns) {
            st->last_show_seek_btns = st->show_seek_btns;
            if (f->m->set_show_seek_btns) f->m->set_show_seek_btns(st->show_seek_btns);
        }
        if (st->volume != st->last_volume || st->muted != st->last_muted) {
            st->last_volume = st->volume;
            st->last_muted = st->muted;
            if (f->m->set_volume) f->m->set_volume(st->volume, st->muted);
        }
    }

    /* Sync initial persisted/OS theme immediately, persist explicit user changes (including undo),
     * and follow live OS theme updates when the user has not explicitly chosen a theme. */
    if (!st->theme_synced) {
        i32 tid = Clamp(0, f->v->theme_id, UI_THEME_COUNT - 1);
        st->theme_idx = tid;
        st->theme_preview = tid;
        st->theme_last = tid;
        st->theme_synced = 1;
    } else if (st->theme_idx != st->theme_last) {
        st->theme_last = st->theme_idx;
        st->theme_preview = st->theme_idx;
        if (f->m->set_theme_id) f->m->set_theme_id(st->theme_idx);
    } else if (st->theme_preview == st->theme_idx) {
        i32 host_tid = Clamp(0, f->v->theme_id, UI_THEME_COUNT - 1);
        if (host_tid != st->theme_last) {
            st->theme_idx = host_tid;
            st->theme_preview = host_tid;
            st->theme_last = host_tid;
        }
    }
    ui_set_theme_preset((UIThemeId)Clamp(0, st->theme_preview, UI_THEME_COUNT - 1));
    f->th = ui_theme();

    /* Persist committed language changes (including Ctrl+Z / Ctrl+Y undo). */
    if (st->lang_idx != st->last_lang_idx) {
        st->lang_idx = Clamp(0, st->lang_idx, mp_i18n_count() - 1);
        st->last_lang_idx = st->lang_idx;
        st->lang_preview_idx = st->lang_idx;
        if (f->m->set_lang) f->m->set_lang(mp_i18n_code(st->lang_idx));
    }

    /* Persist committed font size changes (including Ctrl+Z / Ctrl+Y undo) and apply live preview size. */
    if (st->font_idx != st->last_font_idx) {
        st->last_font_idx = st->font_idx;
        st->font_preview_idx = st->font_idx;
        if (f->m->set_font_px) f->m->set_font_px(MP_FONT_SIZES[Clamp(0, st->font_idx, MP_FONT_COUNT - 1)]);
    }
    f->live_font_px = MP_FONT_SIZES[Clamp(0, st->font_preview_idx, MP_FONT_COUNT - 1)];
    app->text.size = f->live_font_px;
    f->pane_title_h = Max(26, (i32)(f->live_font_px + 14.0f));
    f->hdr_row_h    = Max(22, (i32)(f->live_font_px + 10.0f));
    f->list_row_h   = Max(20, (i32)(f->live_font_px + 10.0f));
    f->title_ctrl_h = f->pane_title_h - 6;
    f->ctrl_h       = Max(26, (i32)(f->live_font_px + 12.0f));
    f->scrub_bar_h  = Max(38, (i32)(f->live_font_px + 24.0f));
    f->trans_bar_h  = Max(34, f->ctrl_h + 8);

    f->view_x = ROOT_PAD;
    f->view_y = ROOT_PAD;
    f->win_w = Max(1, app->input.screen_w - ROOT_PAD * 2);
    f->win_h = Max(1, app->input.screen_h - ROOT_PAD * 2);
    f->mx = app->input.mouse_x;
    f->my = app->input.mouse_y;

    /* Compute split & list viewport geometry up front so keymap list-nav has exact page sizes. */
    b32 missing_ready = (f->v->scan_revision > 0u) ? 1 : 0;
    f->show_notice = (f->v->audio_output == MEDIA_AUDIO_UNAVAILABLE ||
                       (missing_ready && (f->v->missing_tracks > 0u || f->v->playlist_missing > 0u)) ||
                       (f->v->error_text[0] && f->v->total_tracks > 0u)) ? 1 : 0;
    f->notice_bar_h = f->show_notice ? Max(26, f->ctrl_h + 2) : 0;
    f->main_y = f->view_y;
    f->main_h = Max(40, f->win_h - f->notice_bar_h - f->scrub_bar_h - f->trans_bar_h);
    i32 usable_w = Max(2, f->win_w - DIVIDER_W);
    i32 min_lib_w = (usable_w >= 480) ? 260 : Max(1, (usable_w * 260) / 480);
    i32 min_pl_w = (usable_w >= 480) ? 220 : Max(1, (usable_w * 220) / 480);
    if (min_lib_w + min_pl_w > usable_w) min_pl_w = Max(1, usable_w - min_lib_w);
    f->lib_w = Clamp(min_lib_w, (i32)((f32)usable_w * st->split_ratio), Max(min_lib_w, usable_w - min_pl_w));
    f->pl_w = Max(1, usable_w - f->lib_w);
    i32 div_x = f->view_x + f->lib_w;
    f->pl_x = f->view_x + f->lib_w + DIVIDER_W;

    if (f->m->set_playlist_rect &&
        (st->last_pl_rect[0] != f->pl_x || st->last_pl_rect[1] != f->main_y ||
         st->last_pl_rect[2] != f->pl_w || st->last_pl_rect[3] != f->main_h)) {
        st->last_pl_rect[0] = f->pl_x;
        st->last_pl_rect[1] = f->main_y;
        st->last_pl_rect[2] = f->pl_w;
        st->last_pl_rect[3] = f->main_h;
        f->m->set_playlist_rect(f->pl_x, f->main_y, f->pl_w, f->main_h);
    }

    f->col_hdr_y = f->main_y + f->pane_title_h;
    f->lib_list_y = f->col_hdr_y + f->hdr_row_h;
    f->lib_list_h = Max(f->list_row_h, f->main_h - f->pane_title_h - f->hdr_row_h);
    u32 budget_col_mask = ((st->col_menu_open || st->modal == MODAL_PALETTE) &&
                           st->col_profile_preview >= 0 && st->col_profile_preview < MP_PROFILE_COUNT &&
                           st->col_profile_preview != st->col_profile_idx)
                        ? MP_COL_PROFILES[st->col_profile_preview].mask
                        : st->col_mask;
    budget_col_mask &= MEDIA_COL_ALL_BITS;
    i32 budget_cols = 0;
    for (i32 ci = 0; ci < MP_LIB_COL_MAX; ++ci) {
        u32 bit = MP_LIB_COLS[ci].bit;
        if ((budget_col_mask & bit) == 0u) continue;
        if (bit == MEDIA_COL_CUSTOM && !st->custom_col_key[0]) continue;
        budget_cols++;
    }
    i32 w_per_lib_row = (f->v->has_external_tracks ? 5 : 4) + 2 * budget_cols;
    i32 w_per_pl_row = 6;
    i32 w_per_pair = Max(1, w_per_lib_row + w_per_pl_row);
    i32 max_vis_budget = Min((i32)MEDIA_WINDOW_ROWS, Max(1, (3800 / w_per_pair) - 2));
    f->lib_vis = Clamp(1, f->lib_list_h / f->list_row_h, max_vis_budget);
    f->lib_content_px = (f32)((i32)f->v->filtered_tracks * f->list_row_h);
    f->lib_max_px = Max(0.0f, f->lib_content_px - (f32)f->lib_list_h);

    f->pl_list_y = f->lib_list_y;
    f->pl_list_h = f->lib_list_h;
    f->pl_vis = Clamp(1, f->pl_list_h / f->list_row_h, max_vis_budget);
    f->pl_content_px = (f32)((i32)f->v->playlist_count * f->list_row_h);
    f->pl_max_px = Max(0.0f, f->pl_content_px - (f32)f->pl_list_h);

    /* Auto-scroll Library or Playlist into view when playback context shifts or track changes off-screen
     * (e.g., removing the last playing song from Playlist, clearing Playlist, or Undo/Redo). */
    if (f->v->has_track && f->v->play_source == MEDIA_SOURCE_LIBRARY && f->v->lib_playing_idx >= 0 &&
        st->drag_mode != DRAG_LIB_SCROLL &&
        (st->last_play_source != (i32)f->v->play_source || st->last_lib_playing_idx != f->v->lib_playing_idx)) {
        f32 row_top = (f32)(f->v->lib_playing_idx * f->list_row_h);
        f32 row_bot = row_top + (f32)f->list_row_h;
        if (row_top < st->lib_scroll_target || row_bot > st->lib_scroll_target + (f32)f->lib_list_h) {
            f32 dst = Clamp(0.0f, row_top - (f32)f->lib_list_h * 0.4f, f->lib_max_px);
            ui_scroll_jump_smooth(&st->lib_scroll_px, &st->lib_scroll_target, dst,
                                  f->lib_max_px, (f32)(5 * f->list_row_h));
        }
    } else if (f->v->has_track && f->v->play_source == MEDIA_SOURCE_PLAYLIST && f->v->playlist_playing_idx >= 0 &&
               st->drag_mode != DRAG_PL_SCROLL && st->drag_mode != DRAG_PAINT_REMOVE &&
               (st->last_play_source != (i32)f->v->play_source || st->last_pl_playing_idx != f->v->playlist_playing_idx)) {
        f32 row_top = (f32)(f->v->playlist_playing_idx * f->list_row_h);
        f32 row_bot = row_top + (f32)f->list_row_h;
        if (row_top < st->pl_scroll_target || row_bot > st->pl_scroll_target + (f32)f->pl_list_h) {
            f32 dst = Clamp(0.0f, row_top - (f32)f->pl_list_h * 0.4f, f->pl_max_px);
            ui_scroll_jump_smooth(&st->pl_scroll_px, &st->pl_scroll_target, dst,
                                  f->pl_max_px, (f32)(5 * f->list_row_h));
        }
    }
    st->last_play_source = (i32)f->v->play_source;
    st->last_lib_playing_idx = f->v->lib_playing_idx;
    st->last_pl_playing_idx = f->v->playlist_playing_idx;

    f->modal_open = (st->modal != MODAL_NONE);
    f->popup_block = ui_pointer_in_popup(app) || st->col_menu_open || st->song_menu_open;

    /* Own history shortcuts: mouse Back dismisses the active popup first, then falls back to undo. */
    {
        b32 ctrl_held = ((app->input.modifiers & MODIFIER_CTRL) != 0 || key_is_held(&app->input, KEY_CTRL));
        b32 alt_held = ((app->input.modifiers & MODIFIER_ALT) != 0 || key_is_held(&app->input, KEY_ALT));
        b32 key_undo = 0;
        b32 key_redo = 0;
        if (ctrl_held) {
            b32 y = key_went_down(&app->input, 'y');
            if (y || key_went_down(&app->input, 'z')) {
                if (y || (app->input.modifiers & MODIFIER_SHIFT) || key_is_held(&app->input, KEY_SHIFT)) key_redo = 1;
                else key_undo = 1;
            }
        }
        b32 mouse_back = mouse_button_went_down(&app->input, MOUSE_BUTTON_BACK) || app->input.nav_back;
        b32 mouse_fwd = mouse_button_went_down(&app->input, MOUSE_BUTTON_FORWARD) || app->input.nav_forward;
        b32 alt_back = alt_held && key_went_down(&app->input, KEY_LEFT);
        b32 back_consumed = 0;
        if (mouse_back || alt_back) {
            if (st->song_menu_open) {
                st->song_menu_open = 0;
                if (st->drag_mode == DRAG_SONG_MENU_SB) st->drag_mode = DRAG_NONE;
                back_consumed = 1;
            } else if (st->col_menu_open) {
                st->col_menu_open = 0;
                st->col_profile_preview = st->col_profile_idx;
                if (st->drag_mode == DRAG_COL_MENU_SB) st->drag_mode = DRAG_NONE;
                back_consumed = 1;
            } else if (st->modal == MODAL_DETAILS) {
                st->modal = MODAL_NONE;
                if (st->drag_mode == DRAG_DETAILS_SB) st->drag_mode = DRAG_NONE;
                ui_focus(app, NULL);
                back_consumed = 1;
            }
            if (back_consumed) {
                app->input.mouse_went_down &= ~(1u << MOUSE_BUTTON_BACK);
                app->input.nav_back = 0;
                app->input.keys_went_down[KEY_LEFT >> 5] &= ~(1u << (KEY_LEFT & 31));
                f->modal_open = (st->modal != MODAL_NONE);
                f->popup_block = ui_pointer_in_popup(app) || st->col_menu_open || st->song_menu_open;
            }
        }
        if (st->drag_mode == DRAG_NONE) {
            if (key_undo || key_redo) {
                app->input.text_len = 0;
                if (undo_perform(app, key_redo ? 1 : 0)) {
                    f->media_cmd_sent = 1;
                }
            } else if (!back_consumed && st->modal != MODAL_PALETTE &&
                       !mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT)) {
                if (mouse_back && undo_perform(app, 0)) f->media_cmd_sent = 1;
                else if (mouse_fwd && undo_perform(app, 1)) f->media_cmd_sent = 1;
            }
        }
    }

    /* Track which list (Library vs Playlist) is hovered/active for Home/End/PgUp/PgDn. */
    if (!f->modal_open && !f->popup_block && f->my >= (f32)f->main_y && f->my < (f32)(f->main_y + f->main_h)) {
        if (f->mx >= (f32)f->view_x && f->mx < (f32)(f->view_x + f->lib_w)) st->active_list = 0;
        else if (f->mx >= (f32)f->pl_x && f->mx < (f32)(f->view_x + f->win_w)) st->active_list = 1;
    }

    /* Esc cleanly unfocuses the inline Filter textbox when no modal/popup is open. */
    if (!f->modal_open && !f->popup_block && ui_has_text_focus(app) && key_went_down(&app->input, KEY_ESCAPE)) {
        ui_focus(app, NULL);
    }

    /* Unified declarative keymap dispatch (shared include/fastc_keymap.h). */
    f->act_env = (MpActionEnv){
        .list_row_h = f->list_row_h,
        .lib_vis = f->lib_vis,
        .lib_max_px = f->lib_max_px,
        .pl_vis = f->pl_vis,
        .pl_max_px = f->pl_max_px,
        .media_cmd_sent = &f->media_cmd_sent,
    };
    u32 mp_ctx = MP_CTX_GLOBAL
               | (f->modal_open ? MP_CTX_MODAL : 0u)
               | ((st->modal == MODAL_HELP) ? MP_CTX_HELP_OPEN : 0u)
               | (f->popup_block ? MP_CTX_POPUP : 0u)
               | (ui_has_text_focus(app) ? MP_CTX_TEXT_INPUT : 0u)
               | ((st->active_list == 1) ? MP_CTX_LIST_PLAYLIST : MP_CTX_LIST_LIBRARY);
    KeymapBinding kb_hit;
    if (keymap_resolve_table(app, MP_KEYMAP, (i32)(sizeof(MP_KEYMAP) / sizeof(MP_KEYMAP[0])),
                             mp_ctx, &kb_hit)) {
        mp_dispatch_action(app, st, f->m, f->v, (MpActionId)kb_hit.verb, kb_hit.arg, &f->act_env);
        f->modal_open = (st->modal != MODAL_NONE);
    }

    f->ldown = !f->modal_open && mouse_button_went_down(&app->input, MOUSE_BUTTON_LEFT);
    f->lheld = !f->modal_open && mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT);
    f->mdown = !f->modal_open && mouse_button_went_down(&app->input, MOUSE_BUTTON_MIDDLE);
    f->shift_held = (app->input.modifiers & MODIFIER_SHIFT) != 0 || key_is_held(&app->input, KEY_SHIFT);

    /* Cancel active scrub/crop drags if the track disappeared or changed mid-drag. */
    if ((st->drag_mode == DRAG_SCRUB || st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END) &&
        (!f->v->has_track || f->v->track_hash != st->drag_track_hash)) {
        if (st->drag_mode == DRAG_SCRUB && f->m->undo_end_group) f->m->undo_end_group();
        st->scrub_was_playing = 0;
        st->drag_mode = DRAG_NONE;
    }

    /* Release active drags cleanly & commit grouped undo strokes. */
    b32 raw_lheld = mouse_button_is_held(&app->input, MOUSE_BUTTON_LEFT);
    b32 keep_details_sb = (st->drag_mode == DRAG_DETAILS_SB && st->modal == MODAL_DETAILS && raw_lheld);
    if (!f->lheld && !keep_details_sb && st->drag_mode != DRAG_NONE) {
        if (st->drag_mode == DRAG_PAINT_PL) {
            if (f->m->undo_end_group) f->m->undo_end_group();
            if (st->paint_dirty) undo_commit(app);
            st->paint_dirty = 0;
        } else if (st->drag_mode == DRAG_PL_REORDER) {
            if (f->m->undo_end_group) f->m->undo_end_group();
            if (st->paint_dirty) {
                undo_commit(app);
            } else if (st->pl_drag_from >= 0 && (u32)st->pl_drag_from < f->v->playlist_count &&
                       f->mx >= (f32)f->pl_x && f->mx < (f32)(f->view_x + f->win_w) &&
                       f->my >= (f32)f->pl_list_y && f->my < (f32)(f->pl_list_y + f->pl_list_h)) {
                /* Clean single-click on a Playlist row plays immediately (undoable with split shift). */
                b32 pl_missing = 0;
                b32 pl_unbound = 0;
                if ((u32)st->pl_drag_from >= f->v->pl_offset &&
                    (u32)st->pl_drag_from < f->v->pl_offset + f->v->pl_count) {
                    const MediaRow *pr = &f->v->pl_rows[(u32)st->pl_drag_from - f->v->pl_offset];
                    pl_missing = pr->missing ? 1 : 0;
                    pl_unbound = (pr->track_id == 0xFFFFFFFFu && f->v->scan_revision == 0u) ? 1 : 0;
                }
                if (pl_unbound) {
                    /* Ignore clicks on unbound pre-scan playlist rows. */
                } else if (pl_missing) {
                    if (f->m->play_playlist_row) f->m->play_playlist_row((u32)st->pl_drag_from);
                    f->media_cmd_sent = 1;
                } else {
                    mp_record_media_undo(app, st);
                    if (f->m->play_playlist_row) f->m->play_playlist_row((u32)st->pl_drag_from);
                    mp_opt_pos(st, f->v, 0.0f);
                    f->media_cmd_sent = 1;
                    if (st->split_ratio > 0.48f) {
                        undo_push(app, &st->split_ratio, sizeof(st->split_ratio));
                        st->split_ratio = 0.44f;
                    }
                    undo_commit(app);
                }
            }
            st->paint_dirty = 0;
        } else if (st->drag_mode == DRAG_PAINT_REMOVE) {
            mp_commit_paint_remove(app, st, f->m, f->v);
        } else if (st->drag_mode == DRAG_SCRUB) {
            if (f->v->has_track && f->v->track_hash == st->drag_track_hash) {
                if (f->m->seek) f->m->seek(st->scrub_preview_sec);
                if (st->scrub_was_playing && f->m->set_paused) f->m->set_paused(0);
                mp_record_media_undo(app, st);
                mp_opt_pos(st, f->v, st->scrub_preview_sec);
                f->media_cmd_sent = 1;
                undo_commit(app);
            }
            st->scrub_was_playing = 0;
            if (f->m->undo_end_group) f->m->undo_end_group();
        } else if (st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END) {
            f32 dcs = st->crop_preview_start - st->drag_start_val;
            f32 dce = st->crop_preview_end - st->drag_start_val2;
            b32 changed = (dcs < -0.001f || dcs > 0.001f || dce < -0.001f || dce > 0.001f);
            if (f->v->has_track && f->v->track_hash == st->drag_track_hash && changed) {
                mp_record_media_undo(app, st);
                if (f->m->set_crop) f->m->set_crop(st->crop_preview_start, st->crop_preview_end, 1);
                mp_opt_crop(st, f->v, st->crop_preview_start, st->crop_preview_end);
                f->media_cmd_sent = 1;
                undo_commit(app);
            }
        } else if (st->drag_mode == DRAG_PANE_SPLIT || st->drag_mode == DRAG_COL_DIV ||
                   st->drag_mode == DRAG_COL_PL_LEN) {
            undo_commit(app);
            if (st->drag_mode == DRAG_COL_DIV || st->drag_mode == DRAG_COL_PL_LEN) {
                for (u32 ci = 0u; ci < MEDIA_COL_COUNT; ++ci) {
                    f32 diff = st->col_widths[ci] - st->last_col_widths[ci];
                    if (diff < -0.25f || diff > 0.25f) {
                        st->last_col_widths[ci] = st->col_widths[ci];
                        if (f->m->set_col_width) f->m->set_col_width(ci, st->col_widths[ci]);
                    }
                }
            }
        }
        st->drag_mode = DRAG_NONE;
        st->col_drag_slot = -1;
        st->paint_last_row = -1;
        st->pl_drag_from = -1;
    }

    /* ================= Root Vertical Layout (Zero Outer Padding, Zero Top Bar) ================= */
    UIWidget *root = ui_column(app, "mp_root");
    mp_style_box(root, 0, 0, 0.0f, f->th->canvas_bg);
    root->gap = 0;
    ui_begin(app, root);

    /* ---- 1. Main Split Area: [Music Dir | sb | → | gap | Split | gap | × | Playlist | sb] ---- */
    if (st->drag_mode == DRAG_PANE_SPLIT && f->lheld) {
        st->split_ratio = Clamp(0.25f, (f->mx - (f32)f->view_x) / (f32)Max(1, f->win_w), 0.80f);
        f->lib_w = Clamp(min_lib_w, (i32)((f32)usable_w * st->split_ratio), Max(min_lib_w, usable_w - min_pl_w));
        f->pl_w = Max(1, usable_w - f->lib_w);
        div_x = f->view_x + f->lib_w;
        f->pl_x = f->view_x + f->lib_w + DIVIDER_W;
    }

    f->div_hot = (!f->modal_open && !f->popup_block && f->my >= (f32)f->main_y && f->my < (f32)(f->main_y + f->main_h) &&
                   f->mx >= (f32)(div_x - 3) && f->mx <= (f32)(div_x + DIVIDER_W + 3));
    if (f->div_hot && f->ldown && st->drag_mode == DRAG_NONE) {
        undo_push(app, &st->split_ratio, sizeof(st->split_ratio));
        st->drag_mode = DRAG_PANE_SPLIT;
    }
    f->any_song_row_hov = 0;

    UIWidget *split_row = ui_row(app, "mp_split");
    mp_style_box(split_row, 0, f->main_h, 0.0f, f->th->canvas_bg);
    split_row->gap = 0;
    ui_begin(app, split_row);
    return 1;
}
