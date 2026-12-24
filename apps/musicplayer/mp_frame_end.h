#pragma once

static void mp_finish_frame(App *app, AppState *st, MpFrame *f) {
    /* OS-standard contextual mouse cursor feedback (with platform fallback). */
    if (!f->modal_open) {
        if (st->drag_mode == DRAG_PANE_SPLIT || st->drag_mode == DRAG_COL_DIV ||
            st->drag_mode == DRAG_COL_PL_LEN ||
            st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END ||
            f->div_hot || f->any_cdiv_hot || f->cdiv_pl_len_hot ||
            f->hover_part == 2 || f->hover_part == 3) {
            ui_set_cursor(app, UI_CURSOR_RESIZE_EW);
        } else if (st->drag_mode == DRAG_SCRUB || st->drag_mode == DRAG_PL_REORDER ||
                   st->drag_mode == DRAG_LIB_SCROLL || st->drag_mode == DRAG_PL_SCROLL ||
                   st->drag_mode == DRAG_COL_MENU_SB || st->drag_mode == DRAG_SONG_MENU_SB ||
                   st->drag_mode == DRAG_DETAILS_SB) {
            ui_set_cursor(app, UI_CURSOR_GRABBING);
        } else if (f->hover_part == 1 || f->lib_thumb.hot || f->pl_thumb.hot || f->any_song_row_hov) {
            ui_set_cursor(app, UI_CURSOR_HAND);
        }
    }

    /* Right-click Library Column Chooser Popup Menu */
    if (!f->modal_open && st->col_menu_open) {
        f->scroll_anim |= mp_draw_col_menu(app, st, f->m, f->v, f->open_col_menu);
    }

    /* Right-click Song Context Menu (Library and Playlist rows) */
    if (!f->modal_open && st->song_menu_open) {
        b32 just_opened = st->song_menu_just_opened ? 1 : 0;
        st->song_menu_just_opened = 0;
        f->scroll_anim |= mp_draw_song_menu(app, st, f->m, just_opened);
    }

    /* Floating Modals (Folder Picker / Command Palette / Updater / SoundFonts; click backdrop or Esc to dismiss) */
    if (st->modal == MODAL_FOLDER) {
        mp_draw_folder_modal(app, st, f->m, f->v);
    } else if (st->modal == MODAL_PALETTE) {
        f->scroll_anim |= mp_draw_palette_modal(app, st, f->m, f->v, &f->act_env);
    } else if (st->modal == MODAL_UPDATER) {
        mp_draw_updater_modal(app, st);
    } else if (st->modal == MODAL_SOUNDFONTS) {
        f->scroll_anim |= mp_draw_soundfonts_modal(app, st, f->m, f->v);
    } else if (st->modal == MODAL_SF_PICKER) {
        mp_draw_sf_picker_modal(app, st, f->m, f->v);
    } else if (st->modal == MODAL_HELP) {
        mp_draw_help_modal(app, st);
    } else if (st->modal == MODAL_OPTIONS) {
        f->font_changed |= mp_draw_options_modal(app, st, f->m);
    } else if (st->modal == MODAL_DETAILS) {
        f->scroll_anim |= mp_draw_details_modal(app, st, f->m, f->v);
    }

    /* Non-blocking Tufte Toast (bottom-right) & Animated SoundFont Drop-to-Dropdown Pill. */
    i32 toast_x = f->view_x + f->win_w - 110;
    i32 toast_y = Max(f->view_y + 12, f->scrub_y - 24);
    if (!f->v->drag_hover_active && st->toast_timer > 0.0f && st->toast_text[0]) {
        f32 t_alpha = (st->toast_timer < 0.45f) ? (st->toast_timer / 0.45f) : 1.0f;
        f32 tw = ui_measure_text_px(app, FONT_REGULAR, f->live_font_px, st->toast_text, -1);
        i32 bw = Clamp(160, (i32)(tw + 32.0f), Max(200, f->win_w - 24));
        i32 bh = Max(28, (i32)(f->live_font_px * 1.9f));
        i32 bx = Clamp(f->view_x + 8, f->view_x + f->win_w - bw - 12, f->view_x + f->win_w - bw - 8);
        i32 by = Max(f->view_y + 12, f->scrub_y - bh - 10);
        toast_x = bx + bw / 2;
        toast_y = by + bh / 2;
        UIWidget *tw_w = ui_column(app, "mp_toast");
        tw_w->flags |= UI_FLOATING | UI_POPUP | UI_PASS_THROUGH | UI_SHADOW;
        tw_w->x = bx;
        tw_w->y = by;
        tw_w->width = ui_px((f32)bw);
        tw_w->height = ui_px((f32)bh);
        MpToastDrawData td;
        MemoryZero(&td, sizeof(td));
        td.kind = st->toast_kind;
        td.alpha = t_alpha;
        s8_copy_z(s8_from_cstr(st->toast_text), td.text, sizeof(td.text));
        ui_custom_draw(app, tw_w, mp_draw_toast_overlay, &td, sizeof(td));
    }
    if (!f->v->drag_hover_active && st->sf_fly_t > 0.0f && st->toast_badge[0]) {
        f32 p = 1.0f - Clamp(0.0f, st->sf_fly_t, 1.0f);
        f32 inv = 1.0f - p;
        f32 ease = 1.0f - inv * inv * inv;
        f32 tx = (f32)toast_x;
        f32 ty = (f32)toast_y;
        if (f->v->has_track && f->v->track_format == MEDIA_FMT_MIDI && st->sf_dd_rect[2] > 10.0f) {
            tx = st->sf_dd_rect[0] + st->sf_dd_rect[2] * 0.5f;
            ty = st->sf_dd_rect[1] + st->sf_dd_rect[3] * 0.5f;
        }
        f32 cx = st->sf_fly_x0 + (tx - st->sf_fly_x0) * ease;
        f32 cy = st->sf_fly_y0 + (ty - st->sf_fly_y0) * ease - 22.0f * (4.0f * p * (1.0f - p));
        f32 pw = ui_measure_text_px(app, FONT_REGULAR, f->live_font_px, st->toast_badge, -1) + 24.0f;
        i32 fw = Clamp(64, (i32)pw, 240);
        i32 fh = Max(24, (i32)(f->live_font_px * 1.7f));
        i32 fx = Clamp(f->view_x + 4, (i32)(cx - (f32)fw * 0.5f), f->view_x + f->win_w - fw - 4);
        i32 fy = Clamp(f->view_y + 4, (i32)(cy - (f32)fh * 0.5f), f->view_y + f->win_h - fh - 4);
        UIWidget *fly_w = ui_column(app, "mp_sf_fly");
        fly_w->flags |= UI_FLOATING | UI_POPUP | UI_PASS_THROUGH | UI_SHADOW;
        fly_w->x = fx;
        fly_w->y = fy;
        fly_w->width = ui_px((f32)fw);
        fly_w->height = ui_px((f32)fh);
        MpFlyPillData fd;
        MemoryZero(&fd, sizeof(fd));
        fd.alpha = (p > 0.72f) ? ((1.0f - p) / 0.28f) : 1.0f;
        s8_copy_z(s8_from_cstr(st->toast_badge), fd.badge, sizeof(fd.badge));
        ui_custom_draw(app, fly_w, mp_draw_sf_fly_pill, &fd, sizeof(fd));
    }

    /* Adaptive OS Drag-Hover Overlay (explains exact drop action by filetype and target pane). */
    if (f->v->drag_hover_active) {
        MpDragOverlayData dd;
        MemoryZero(&dd, sizeof(dd));
        dd.lib_x = f->view_x;
        dd.lib_y = f->main_y;
        dd.lib_w = f->lib_w;
        dd.lib_h = f->main_h;
        dd.pl_x = f->pl_x;
        dd.pl_y = f->main_y;
        dd.pl_w = f->pl_w;
        dd.pl_h = f->main_h;
        b32 on_pl = (f->v->drag_hover_x >= (f32)f->pl_x && f->v->drag_hover_x < (f32)(f->pl_x + f->pl_w) &&
                     f->v->drag_hover_y >= (f32)f->main_y && f->v->drag_hover_y < (f32)(f->main_y + f->main_h)) ? 1 : 0;
        dd.on_playlist = on_pl;

        b32 known = f->v->drag_hover_known ? 1 : 0;
        u32 nf = f->v->drag_hover_folders;
        u32 na = f->v->drag_hover_audio;
        u32 ns = f->v->drag_hover_sf;
        u32 ni = f->v->drag_hover_ignored;
        const char *plus = f->v->drag_hover_capped ? "+" : "";
        b32 sf_only = (known && ns > 0u && na == 0u && nf == 0u) ? 1 : 0;
        b32 none_ok = (known && na == 0u && ns == 0u && nf == 0u) ? 1 : 0;
        dd.full_window = (sf_only || none_ok) ? 1 : 0;
        dd.is_sf_accent = sf_only;
        dd.is_warn = none_ok;

        /* Format sample SoundFont list when needed. */
        char sf_list[128];
        sf_list[0] = '\0';
        if (f->v->drag_hover_sf_sample_n == 1u) {
            s8_copy_z(s8_from_cstr(f->v->drag_hover_sf_samples[0]), sf_list, sizeof(sf_list));
        } else if (f->v->drag_hover_sf_sample_n >= 2u) {
            if (ns > 2u) {
                cstr_fmt(sf_list, sizeof(sf_list), mp_t(st, MP_STR_DROP_MORE_FMT),
                         f->v->drag_hover_sf_samples[0], f->v->drag_hover_sf_samples[1], ns - 2u, plus);
            } else {
                cstr_fmt(sf_list, sizeof(sf_list), "%s, %s",
                         f->v->drag_hover_sf_samples[0], f->v->drag_hover_sf_samples[1]);
            }
        }

        /* Format sample audio list when needed. */
        char au_list[140];
        au_list[0] = '\0';
        if (f->v->drag_hover_audio_sample_n == 1u) {
            s8_copy_z(s8_from_cstr(f->v->drag_hover_audio_samples[0]), au_list, sizeof(au_list));
        } else if (f->v->drag_hover_audio_sample_n == 2u) {
            cstr_fmt(au_list, sizeof(au_list), "%s, %s",
                     f->v->drag_hover_audio_samples[0], f->v->drag_hover_audio_samples[1]);
        } else if (f->v->drag_hover_audio_sample_n >= 3u) {
            cstr_fmt(au_list, sizeof(au_list), "%s, %s, %s",
                     f->v->drag_hover_audio_samples[0], f->v->drag_hover_audio_samples[1], f->v->drag_hover_audio_samples[2]);
        }

        if (sf_only) {
            s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_BADGE_SF)), dd.badge, sizeof(dd.badge));
            if (ns == 1u) s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_SF_ONE)), dd.title, sizeof(dd.title));
            else cstr_fmt(dd.title, sizeof(dd.title), mp_t(st, MP_STR_DROP_SF_MANY), ns, plus);
            if (sf_list[0]) s8_copy_z(s8_from_cstr(sf_list), dd.line1, sizeof(dd.line1));
            if (f->v->has_track && f->v->track_format == MEDIA_FMT_MIDI) {
                s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_SF_ACTIVATE)), dd.line2, sizeof(dd.line2));
            } else {
                s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_SF_REGISTER)), dd.line2, sizeof(dd.line2));
            }
            if (ni > 0u) {
                MpStrId skid = (ni == 1u && !f->v->drag_hover_capped) ? MP_STR_DROP_SKIP_ONE : MP_STR_DROP_SKIP_MANY;
                cstr_fmt(dd.line3, sizeof(dd.line3), mp_t(st, skid), ni, plus);
            }
        } else if (none_ok) {
            u32 n_ign = ni > 0u ? ni : f->v->drag_hover_items;
            MpStrId uid = (n_ign == 1u && !f->v->drag_hover_capped) ? MP_STR_DROP_UNSUP_ONE : MP_STR_DROP_UNSUP_MANY;
            s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_BADGE_UNSUP)), dd.badge, sizeof(dd.badge));
            s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_UNSUP_TITLE)), dd.title, sizeof(dd.title));
            cstr_fmt(dd.line1, sizeof(dd.line1), mp_t(st, uid), n_ign, plus);
            s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_UNSUP_FMTS)), dd.line2, sizeof(dd.line2));
        } else if (!known) {
            s8_copy_z(s8_from_cstr(mp_t(st, on_pl ? MP_STR_BADGE_PLAYLIST : MP_STR_BADGE_LIBRARY)), dd.badge, sizeof(dd.badge));
            if (on_pl) {
                s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_UNK_PL_TITLE)), dd.title, sizeof(dd.title));
                s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_UNK_PL_L1)), dd.line1, sizeof(dd.line1));
                s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_UNK_PL_L2)), dd.line2, sizeof(dd.line2));
                s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_BADGE_LIBRARY)), dd.other_title, sizeof(dd.other_title));
                s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_UNK_LIB_HINT)), dd.other_hint, sizeof(dd.other_hint));
            } else {
                s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_UNK_LIB_TITLE)), dd.title, sizeof(dd.title));
                s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_UNK_LIB_L1)), dd.line1, sizeof(dd.line1));
                s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_UNK_LIB_L2)), dd.line2, sizeof(dd.line2));
                s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_BADGE_PLAYLIST)), dd.other_title, sizeof(dd.other_title));
                s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_UNK_PL_HINT)), dd.other_hint, sizeof(dd.other_hint));
            }
        } else {
            s8_copy_z(s8_from_cstr(mp_t(st, on_pl ? MP_STR_BADGE_PLAYLIST : MP_STR_BADGE_LIBRARY)), dd.badge, sizeof(dd.badge));
            if (nf > 0u) {
                if (on_pl) {
                    if (nf == 1u && f->v->drag_hover_first_folder[0]) {
                        cstr_fmt(dd.title, sizeof(dd.title), mp_t(st, MP_STR_DROP_QUEUE_FOLDER_NAMED), f->v->drag_hover_first_folder);
                    } else {
                        cstr_fmt(dd.title, sizeof(dd.title), mp_t(st, MP_STR_DROP_QUEUE_FOLDERS), nf);
                    }
                    s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_BADGE_LIBRARY)), dd.other_title, sizeof(dd.other_title));
                    s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_OTHER_SWITCH_LIB)), dd.other_hint, sizeof(dd.other_hint));
                } else {
                    if (f->v->drag_hover_first_folder[0]) {
                        cstr_fmt(dd.title, sizeof(dd.title), mp_t(st, MP_STR_DROP_SWITCH_LIB_NAMED), f->v->drag_hover_first_folder);
                    } else {
                        s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_SWITCH_LIB)), dd.title, sizeof(dd.title));
                    }
                    s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_BADGE_PLAYLIST)), dd.other_title, sizeof(dd.other_title));
                    s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_OTHER_QUEUE_FOLDER)), dd.other_hint, sizeof(dd.other_hint));
                }
            } else {
                if (on_pl) {
                    if (na == 1u) s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_QUEUE_SONG_ONE)), dd.title, sizeof(dd.title));
                    else cstr_fmt(dd.title, sizeof(dd.title), mp_t(st, MP_STR_DROP_QUEUE_SONG_MANY), na, plus);
                    s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_BADGE_LIBRARY)), dd.other_title, sizeof(dd.other_title));
                    s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_OTHER_PIN_LIB)), dd.other_hint, sizeof(dd.other_hint));
                } else {
                    if (na == 1u) s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_ADD_SONG_ONE)), dd.title, sizeof(dd.title));
                    else cstr_fmt(dd.title, sizeof(dd.title), mp_t(st, MP_STR_DROP_ADD_SONG_MANY), na, plus);
                    s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_BADGE_PLAYLIST)), dd.other_title, sizeof(dd.other_title));
                    s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_OTHER_QUEUE_SONGS)), dd.other_hint, sizeof(dd.other_hint));
                }
            }

            if (na > 0u) {
                b32 one_a = (na == 1u && !f->v->drag_hover_capped) ? 1 : 0;
                if (nf == 0u && na <= 3u && au_list[0]) {
                    s8_copy_z(s8_from_cstr(au_list), dd.line1, sizeof(dd.line1));
                } else if (au_list[0]) {
                    cstr_fmt(dd.line1, sizeof(dd.line1), mp_t(st, one_a ? MP_STR_DROP_AUDIO_LIST_ONE : MP_STR_DROP_AUDIO_LIST_MANY),
                             na, plus,
                             au_list, (na > f->v->drag_hover_audio_sample_n || f->v->drag_hover_capped) ? ", ..." : "");
                } else {
                    MpStrId alid = on_pl
                        ? (one_a ? MP_STR_DROP_AUDIO_QUEUE_ONE : MP_STR_DROP_AUDIO_QUEUE_MANY)
                        : (one_a ? MP_STR_DROP_AUDIO_LOAD_ONE : MP_STR_DROP_AUDIO_LOAD_MANY);
                    cstr_fmt(dd.line1, sizeof(dd.line1), mp_t(st, alid), na, plus);
                }
            } else if (nf > 0u) {
                s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_NO_AUDIO_IN_DIR)), dd.line1, sizeof(dd.line1));
            }

            if (ns > 0u) {
                b32 one_s = (ns == 1u && !f->v->drag_hover_capped) ? 1 : 0;
                if (sf_list[0]) {
                    cstr_fmt(dd.line2, sizeof(dd.line2), mp_t(st, one_s ? MP_STR_DROP_SF_EXTRA_ONE_LIST : MP_STR_DROP_SF_EXTRA_LIST),
                             ns, plus, sf_list);
                } else {
                    cstr_fmt(dd.line2, sizeof(dd.line2), mp_t(st, one_s ? MP_STR_DROP_SF_EXTRA_ONE : MP_STR_DROP_SF_EXTRA),
                             ns, plus);
                }
                if (ni > 0u) {
                    MpStrId skid = (ni == 1u && !f->v->drag_hover_capped) ? MP_STR_DROP_SKIP_ONE : MP_STR_DROP_SKIP_MANY;
                    cstr_fmt(dd.line3, sizeof(dd.line3), mp_t(st, skid), ni, plus);
                }
            } else if (ni > 0u) {
                MpStrId skid = (ni == 1u && !f->v->drag_hover_capped) ? MP_STR_DROP_SKIP_ONE : MP_STR_DROP_SKIP_MANY;
                cstr_fmt(dd.line2, sizeof(dd.line2), mp_t(st, skid), ni, plus);
            } else if (on_pl) {
                s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_FOOT_PL)), dd.line2, sizeof(dd.line2));
            } else if (nf > 0u) {
                s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_FOOT_LIB_DIR)), dd.line2, sizeof(dd.line2));
            } else {
                s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_DROP_FOOT_LIB_PIN)), dd.line2, sizeof(dd.line2));
            }
        }

        UIWidget *ov_w = ui_column(app, "mp_drag_ov");
        ov_w->flags |= UI_FLOATING | UI_POPUP | UI_PASS_THROUGH;
        ov_w->x = f->view_x;
        ov_w->y = f->main_y;
        ov_w->width = ui_px((f32)f->win_w);
        ov_w->height = ui_px((f32)f->main_h);
        ui_custom_draw(app, ov_w, mp_draw_drag_hover_overlay, &dd, sizeof(dd));
    }

    /* Dynamic Window Title & OS Taskbar Media State (computed after actions/buttons for zero lag). */
    if (f->v->has_track && f->v->track_name[0]) {
        cstr_fmt(st->title_buf, sizeof(st->title_buf), "%s \xe2\x80\x94 %s%s",
                 mp_t(st, MP_STR_APP_TITLE),
                 f->v->paused ? mp_t(st, MP_STR_TITLE_PAUSED_PREFIX) : "", f->v->track_name);
        mp_utf8_trim_tail(st->title_buf);
    } else {
        s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_APP_TITLE)), st->title_buf, sizeof(st->title_buf));
    }
    app->window.title = st->title_buf;
    app->window.media_flags = WINDOW_MEDIA_ENABLED
                            | (f->v->playing ? WINDOW_MEDIA_PLAYING : 0u)
                            | (f->v->has_track ? WINDOW_MEDIA_CAN_NAV : 0u);

    /* Keep 60+ FPS VSync during active interaction/animation; during untouched playback,
     * event_driven=1 lets media_needs_redraw() pace calm ~6 Hz scrubber ticks (0 Hz when minimized/paused). */
    app->window.event_driven = (!f->v->scan_busy &&
                                !(f->v->has_track && !f->v->wave_ready) &&
                                !f->font_changed && !f->prof_preview_changed &&
                                !f->media_cmd_sent && !f->scroll_anim &&
                                st->toast_timer <= 0.0f && st->sf_fly_t <= 0.0f &&
                                !f->v->drag_hover_active &&
                                f->hover_part == 0 && !f->show_wave && !st->col_menu_open &&
                                !st->song_menu_open && st->drag_mode == DRAG_NONE);
}
