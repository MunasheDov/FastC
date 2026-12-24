/* Custom vertical splitter line with subtle grab grip */
internal void mp_draw_splitter(App *app, DrawRect bounds, void *raw) {
    i32 hot = raw ? *(const i32 *)raw : 0;
    const UITheme *th = ui_theme();
    app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h, th->canvas_bg);
    f32 cx = (f32)bounds.x + (f32)bounds.w * 0.5f;
    DrawColor line = hot ? th->focus_border : th->seam;
    app_rect(app, cx - (hot ? 1.0f : 0.5f), (f32)bounds.y, hot ? 2.0f : 1.0f, (f32)bounds.h, line);
    if (hot) {
        f32 my = (f32)bounds.y + (f32)bounds.h * 0.5f;
        app_rect(app, cx - 1.5f, my - 14.0f, 3.0f, 28.0f, th->focus_border);
    }
}

/* Dedicated header column-split resize handle (1px hairline at rest, 2px focus glow on hover/drag). */
internal void mp_draw_col_divider(App *app, DrawRect bounds, void *raw) {
    i32 hot = raw ? *(const i32 *)raw : 0;
    const UITheme *th = ui_theme();
    f32 cx = (f32)bounds.x + (f32)bounds.w * 0.5f;
    if (hot) {
        app_rect(app, (f32)bounds.x, (f32)bounds.y, (f32)bounds.w, (f32)bounds.h,
                 draw_color(th->focus_border.r, th->focus_border.g, th->focus_border.b, 36));
        app_rect(app, cx - 1.0f, (f32)bounds.y + 1.0f, 2.0f, Max(4.0f, (f32)bounds.h - 2.0f),
                 th->focus_border);
    } else {
        app_rect(app, cx - 0.5f, (f32)bounds.y + 4.0f, 1.0f, Max(4.0f, (f32)bounds.h - 8.0f),
                 draw_color(th->seam.r, th->seam.g, th->seam.b, 200));
    }
}

/* Ultra-subtle vertical column guide aligning list rows with header dividers. */
internal void mp_draw_col_guide(App *app, DrawRect bounds, void *raw) {
    i32 hot = raw ? *(const i32 *)raw : 0;
    const UITheme *th = ui_theme();
    f32 cx = (f32)bounds.x + (f32)bounds.w * 0.5f;
    DrawColor col = hot
        ? draw_color(th->focus_border.r, th->focus_border.g, th->focus_border.b, 130)
        : draw_color(th->seam.r, th->seam.g, th->seam.b, 85);
    app_rect(app, cx - 0.5f, (f32)bounds.y, 1.0f, (f32)bounds.h, col);
}

internal b32 mp_paint_rm_has(const AppState *st, i32 pidx) {
    if (st->paint_rm_start < 0 || st->paint_last_row < 0) return 0;
    i32 lo = Min(st->paint_rm_start, st->paint_last_row);
    i32 hi = Max(st->paint_rm_start, st->paint_last_row);
    return pidx >= lo && pidx <= hi;
}

internal void mp_commit_paint_remove(App *app, AppState *st, const MediaAPI *m, const MediaView *v) {
    if (st->paint_rm_start < 0 || st->paint_last_row < 0 || !m->playlist_remove_row) {
        st->paint_rm_start = -1;
        return;
    }
    i32 lo = Min(st->paint_rm_start, st->paint_last_row);
    i32 hi = Max(st->paint_rm_start, st->paint_last_row);
    if (m->undo_begin_group) m->undo_begin_group();
    b32 any = 0;
    for (i32 pidx = hi; pidx >= lo; --pidx) {
        if (pidx >= 0 && (u32)pidx < v->playlist_count) {
            if (!any) {
                mp_record_media_undo(app, st);
                any = 1;
            }
            m->playlist_remove_row((u32)pidx);
        }
    }
    if (m->undo_end_group) m->undo_end_group();
    if (any) undo_commit(app);
    st->paint_rm_start = -1;
}

internal void mp_open_folder_modal(AppState *st, const MediaAPI *m, const MediaView *v) {
    mp_dismiss_menus_and_previews(st);
    st->modal = MODAL_FOLDER;
    st->modal_choice = 0;
    st->modal_scroll = 0;
    st->modal_focus_req = 1;
    if (v && v->music_dir[0]) {
        s8_copy_z(s8_from_cstr(v->music_dir), st->picker_path, sizeof(st->picker_path));
    } else {
        st->picker_path[0] = '\0';
    }
    s8_copy_z(s8_from_cstr(st->picker_path), st->last_browse_sent, sizeof(st->last_browse_sent));
    if (m && m->browse_dir) m->browse_dir(st->picker_path);
}

internal void mp_open_palette_modal(AppState *st) {
    mp_dismiss_menus_and_previews(st);
    st->modal = MODAL_PALETTE;
    st->modal_choice = 0;
    st->modal_scroll = 0;
    st->modal_focus_req = 1;
    st->palette_query[0] = '\0';
}

internal void mp_open_soundfonts_modal(AppState *st, const MediaAPI *m) {
    mp_dismiss_menus_and_previews(st);
    MemoryZero(&g_sfm_vlist, sizeof(g_sfm_vlist));
    g_sfm_drag_mode = 0;
    g_sfm_has_sb_bounds = 0;
    st->modal = MODAL_SOUNDFONTS;
    st->modal_choice = 0;
    st->sf_modal_scroll = 0;
    st->sf_modal_choice = 0;
    st->sf_def_preview = -1;
    st->sf_filter_buf[0] = '\0';
    st->sf_filter_focus_req = 0;
    st->modal_focus_req = 0;
    if (m && m->soundfont_rescan) m->soundfont_rescan();
}

internal void mp_open_sf_picker_modal(AppState *st, const MediaAPI *m, const MediaView *v,
                                      i32 return_modal, b32 set_as_default) {
    mp_dismiss_menus_and_previews(st);
    st->modal = MODAL_SF_PICKER;
    st->sf_picker_return_modal = return_modal;
    st->sf_picker_set_default = set_as_default ? 1 : 0;
    st->modal_choice = 0;
    st->modal_scroll = 0;
    st->modal_focus_req = 1;
    if (v && v->music_dir[0]) {
        s8_copy_z(s8_from_cstr(v->music_dir), st->picker_path, sizeof(st->picker_path));
    } else {
        st->picker_path[0] = '\0';
    }
    s8_copy_z(s8_from_cstr(st->picker_path), st->last_browse_sent, sizeof(st->last_browse_sent));
    if (m && m->browse_files) {
        m->browse_files(st->picker_path, MEDIA_BROWSE_SOUNDFONT);
    } else if (m && m->browse_dir) {
        m->browse_dir(st->picker_path);
    }
}

internal void mp_parent_dir(char *path, usize cap) {
    usize n = (usize)cstr_len(path);
    for (usize i = 0; i < n; ++i) {
        if (path[i] == '\\') path[i] = '/';
    }
    while (n > 1 && path[n - 1] == '/') {
        if (n == 3 && path[1] == ':') return;
        path[--n] = '\0';
    }
    const char *sl = cstr_find_last_char(path, '/');
    if (!sl) {
        if (n >= 2 && path[1] == ':') {
            path[2] = '/';
            path[3] = '\0';
        } else {
            s8_copy_z(s8_lit("/"), path, cap);
        }
    } else if (sl == path) {
        path[1] = '\0';
    } else if ((usize)(sl - path) == 2 && path[1] == ':') {
        path[3] = '\0';
    } else {
        usize d = (usize)(sl - path);
        path[d] = '\0';
    }
}

internal void mp_toggle_shuffle(App *app, AppState *st, const MediaAPI *m) {
    undo_push(app, &st->shuffle, sizeof(st->shuffle));
    st->shuffle = !st->shuffle;
    st->last_shuffle = st->shuffle;
    undo_commit(app);
    if (m->set_shuffle) m->set_shuffle(st->shuffle);
}

internal void mp_cycle_loop(App *app, AppState *st, const MediaAPI *m) {
    undo_push(app, &st->loop_mode, sizeof(st->loop_mode));
    st->loop_mode = (st->loop_mode + 1) % 3;
    st->last_loop_mode = st->loop_mode;
    undo_commit(app);
    if (m->set_loop) m->set_loop((u32)st->loop_mode);
}

internal void mp_toggle_mute(App *app, AppState *st, const MediaAPI *m) {
    undo_push(app, &st->muted, sizeof(st->muted));
    st->muted = !st->muted;
    st->last_muted = st->muted;
    undo_commit(app);
    if (m->set_volume) m->set_volume(st->volume, st->muted);
}

internal void mp_set_sort(App *app, AppState *st, const MediaAPI *m,
                          i32 col, i32 desc, b32 toggle_same, i32 set_date_mode) {
    if (set_date_mode >= 0) undo_push(app, &st->date_mode, sizeof(st->date_mode));
    undo_push(app, &st->sort_col, sizeof(st->sort_col));
    undo_push(app, &st->sort_desc, sizeof(st->sort_desc));
    if (set_date_mode >= 0) st->date_mode = set_date_mode;
    if (toggle_same && st->sort_col == col) {
        st->sort_desc = !st->sort_desc;
    } else {
        st->sort_col = col;
        st->sort_desc = desc;
    }
    undo_commit(app);
    if (m->set_sort) m->set_sort((u32)st->sort_col, st->sort_desc);
}

enum { OPT_POS = 1u, OPT_CROP = 2u };

internal void mp_opt_pos(AppState *st, const MediaView *v, f32 pos) {
    st->opt_view_rev = v->revision;
    st->opt_pos = Max(0.0f, pos);
    st->opt_mask |= OPT_POS;
}

internal void mp_opt_crop(AppState *st, const MediaView *v, f32 cs, f32 ce) {
    st->opt_view_rev = v->revision;
    st->opt_crop_start = Max(0.0f, cs);
    st->opt_crop_end = Max(0.0f, ce);
    st->opt_mask |= OPT_CROP;
}

internal void mp_effective_playhead(const AppState *st, const MediaView *v,
                                    f32 *out_cs, f32 *out_ce, f32 *out_eff_end,
                                    f32 *out_pos, b32 *out_cropped) {
    f32 dur = v->duration_sec;
    f32 cs = (st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END)
           ? st->crop_preview_start
           : ((st->opt_mask & OPT_CROP) ? st->opt_crop_start : v->crop_start_sec);
    f32 ce = (st->drag_mode == DRAG_CROP_START || st->drag_mode == DRAG_CROP_END)
           ? st->crop_preview_end
           : ((st->opt_mask & OPT_CROP) ? st->opt_crop_end : v->crop_end_sec);
    f32 pos = (st->drag_mode == DRAG_SCRUB)
            ? st->scrub_preview_sec
            : ((st->opt_mask & OPT_POS) ? st->opt_pos : v->position_sec);
    f32 eff_end = (ce > cs + 0.05f && ce < dur - 0.02f) ? ce : dur;
    if (out_cs) *out_cs = cs;
    if (out_ce) *out_ce = ce;
    if (out_eff_end) *out_eff_end = eff_end;
    if (out_pos) *out_pos = pos;
    if (out_cropped) *out_cropped = v->has_track && (cs > 0.01f || (ce > 0.05f && ce < dur - 0.02f));
}

/* ---- Declarative Context, Actions & YouTube-Style Keymap (Shared include/keymap.h) ---- */
enum {
    MP_CTX_GLOBAL        = (1u << 0),
    MP_CTX_MODAL         = (1u << 1),
    MP_CTX_POPUP         = (1u << 2),
    MP_CTX_TEXT_INPUT    = (1u << 3),
    MP_CTX_LIST_LIBRARY  = (1u << 4),
    MP_CTX_LIST_PLAYLIST = (1u << 5),
    MP_CTX_HELP_OPEN     = (1u << 6),
};

typedef enum {
    MP_ACT_NONE = 0,
    MP_ACT_OPEN_FOLDER,
    MP_ACT_COMMAND_PALETTE,
    MP_ACT_FOCUS_FILTER,
    MP_ACT_RESCAN,
    MP_ACT_PLAY_PAUSE,
    MP_ACT_SEEK_REL,
    MP_ACT_SEEK_PCT,
    MP_ACT_VOL_STEP,
    MP_ACT_NEXT_TRACK,
    MP_ACT_PREV_TRACK,
    MP_ACT_SHUFFLE,
    MP_ACT_LOOP,
    MP_ACT_MUTE,
    MP_ACT_NORMALIZE,
    MP_ACT_AUTOPLAY,
    MP_ACT_CROP_IN,
    MP_ACT_CROP_OUT,
    MP_ACT_CROP_CLEAR,
    MP_ACT_CROP_AUTO,
    MP_ACT_PL_CLEAR,
    MP_ACT_PRUNE_MISSING,
    MP_ACT_SORT_ADDED,
    MP_ACT_SORT_MOD,
    MP_ACT_SORT_NAME,
    MP_ACT_SORT_TAG_NAME,
    MP_ACT_SORT_LEN,
    MP_ACT_SORT_ARTIST,
    MP_ACT_SORT_ALBUM,
    MP_ACT_SORT_TITLE,
    MP_ACT_SORT_GENRE,
    MP_ACT_SORT_YEAR,
    MP_ACT_COL_PROFILE,
    MP_ACT_LIST_HOME,
    MP_ACT_LIST_END,
    MP_ACT_LIST_PAGE_UP,
    MP_ACT_LIST_PAGE_DOWN,
    MP_ACT_OPEN_UPDATER,
    MP_ACT_OPEN_SOUNDFONTS,
    MP_ACT_ADD_SOUNDFONT,
    MP_ACT_OPEN_HELP,
    MP_ACT_OPEN_OPTIONS,
} MpActionId;

#define MP_FORBID_BARE (MP_CTX_MODAL | MP_CTX_POPUP | MP_CTX_TEXT_INPUT)

static const KeymapBinding MP_KEYMAP[] = {
    /* Global modals & search */
    { KM_KEY('o', MODIFIER_CTRL, 0),            MP_CTX_GLOBAL, 0,                             MP_ACT_OPEN_FOLDER,     0, 0 },
    { KM_KEY('p', MODIFIER_CTRL, 0),            MP_CTX_GLOBAL, 0,                             MP_ACT_COMMAND_PALETTE, 0, 0 },
    { KM_KEY('f', MODIFIER_CTRL, 0),            MP_CTX_GLOBAL, MP_CTX_MODAL | MP_CTX_POPUP,   MP_ACT_FOCUS_FILTER,    0, 0 },
    { KM_KEY('/', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_FOCUS_FILTER,    0, 0 },
    { KM_KEY(KEY_F1, 0, 0),                     MP_CTX_GLOBAL,    0,                             MP_ACT_OPEN_HELP,       0, 0 },
    { KM_KEY('/', MODIFIER_SHIFT, 0),           MP_CTX_GLOBAL,    MP_FORBID_BARE,                MP_ACT_OPEN_HELP,       0, 0 },
    { KM_KEY('?', 0, 0),                        MP_CTX_GLOBAL,    MP_FORBID_BARE,                MP_ACT_OPEN_HELP,       0, 0 },
    { KM_KEY('?', MODIFIER_SHIFT, 0),           MP_CTX_GLOBAL,    MP_FORBID_BARE,                MP_ACT_OPEN_HELP,       0, 0 },
    { KM_KEY('/', MODIFIER_SHIFT, 0),           MP_CTX_HELP_OPEN, 0,                             MP_ACT_OPEN_HELP,       0, 0 },
    { KM_KEY('?', 0, 0),                        MP_CTX_HELP_OPEN, 0,                             MP_ACT_OPEN_HELP,       0, 0 },
    { KM_KEY('?', MODIFIER_SHIFT, 0),           MP_CTX_HELP_OPEN, 0,                             MP_ACT_OPEN_HELP,       0, 0 },

    /* Hardware media keys & OS taskbar thumbnail Prev/Play/Next buttons (always active) */
    { KM_KEY(KEY_MEDIA_PLAY_PAUSE, 0, 0),       MP_CTX_GLOBAL, 0,                             MP_ACT_PLAY_PAUSE,      0, 0 },
    { KM_KEY(KEY_MEDIA_NEXT, 0, 0),             MP_CTX_GLOBAL, 0,                             MP_ACT_NEXT_TRACK,      0, 0 },
    { KM_KEY(KEY_MEDIA_PREV, 0, 0),             MP_CTX_GLOBAL, 0,                             MP_ACT_PREV_TRACK,      0, 0 },

    /* YouTube-style playback & transport controls */
    { KM_KEY(KEY_SPACE, 0, 0),                  MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_PLAY_PAUSE,      0, 0 },
    { KM_KEY('k', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_PLAY_PAUSE,      0, 0 },
    { KM_KEY('j', 0, 1),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_REL,        0, -10 },
    { KM_KEY('l', 0, 1),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_REL,        0, +10 },
    { KM_KEY(KEY_LEFT, 0, 1),                   MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_REL,        0, -5 },
    { KM_KEY(KEY_RIGHT, 0, 1),                  MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_REL,        0, +5 },
    { KM_KEY(KEY_UP, 0, 1),                     MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_VOL_STEP,        0, +5 },
    { KM_KEY(KEY_DOWN, 0, 1),                   MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_VOL_STEP,        0, -5 },
    { KM_KEY('m', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_MUTE,            0, 0 },
    { KM_KEY('n', MODIFIER_SHIFT, 0),           MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_NEXT_TRACK,      0, 0 },
    { KM_KEY('p', MODIFIER_SHIFT, 0),           MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_PREV_TRACK,      0, 0 },
    { KM_KEY('0', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 0 },
    { KM_KEY('1', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 10 },
    { KM_KEY('2', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 20 },
    { KM_KEY('3', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 30 },
    { KM_KEY('4', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 40 },
    { KM_KEY('5', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 50 },
    { KM_KEY('6', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 60 },
    { KM_KEY('7', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 70 },
    { KM_KEY('8', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 80 },
    { KM_KEY('9', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SEEK_PCT,        0, 90 },

    /* Mode & non-destructive crop shortcuts */
    { KM_KEY('r', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_LOOP,            0, 0 },
    { KM_KEY('s', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_SHUFFLE,         0, 0 },
    { KM_KEY('i', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_CROP_IN,         0, 0 },
    { KM_KEY('o', 0, 0),                        MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_CROP_OUT,        0, 0 },

    /* Long-list navigation (routes to active/hovered list: Library or Playlist) */
    { KM_KEY(KEY_HOME, 0, 0),                   MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_LIST_HOME,       0, 0 },
    { KM_KEY(KEY_END, 0, 0),                    MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_LIST_END,        0, 0 },
    { KM_KEY(KEY_PAGEUP, 0, 1),                 MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_LIST_PAGE_UP,    0, 0 },
    { KM_KEY(KEY_PAGEDOWN, 0, 1),               MP_CTX_GLOBAL, MP_FORBID_BARE,                MP_ACT_LIST_PAGE_DOWN,  0, 0 },
};

internal void mp_format_shortcut(MpActionId action, char *out, i32 cap) {
    keymap_format_shortcut_table(MP_KEYMAP, (i32)(sizeof(MP_KEYMAP) / sizeof(MP_KEYMAP[0])),
                                 (i32)action, 0, out, cap);
}

typedef struct {
    i32 list_row_h;
    i32 lib_vis;
    f32 lib_max_px;
    i32 pl_vis;
    f32 pl_max_px;
    b32 *media_cmd_sent;
} MpActionEnv;

internal void mp_dispatch_action(App *app, AppState *st, const MediaAPI *m, const MediaView *v,
                                 MpActionId action, i32 arg, const MpActionEnv *env) {
    if (!app || !st || !m || !v || action == MP_ACT_NONE) return;
    f32 cur_cs = 0.0f, cur_ce = 0.0f, eff_end = 0.0f, cur_pos = 0.0f;
    b32 is_cropped = 0;
    mp_effective_playhead(st, v, &cur_cs, &cur_ce, &eff_end, &cur_pos, &is_cropped);
    (void)is_cropped;

    switch (action) {
        case MP_ACT_OPEN_FOLDER:
            if (st->modal == MODAL_FOLDER) {
                mp_dismiss_menus_and_previews(st);
                st->modal = MODAL_NONE;
                ui_focus(app, NULL);
            } else if (m && m->open_native_picker) {
                mp_dismiss_menus_and_previews(st);
                m->open_native_picker(MEDIA_BROWSE_DIR, v->music_dir, 0, 0);
            } else {
                mp_open_folder_modal(st, m, v);
            }
            break;
        case MP_ACT_COMMAND_PALETTE:
            if (st->modal == MODAL_PALETTE) {
                mp_dismiss_menus_and_previews(st);
                st->modal = MODAL_NONE;
                ui_focus(app, NULL);
            } else {
                mp_open_palette_modal(st);
            }
            break;
        case MP_ACT_FOCUS_FILTER:
            st->filter_focus_req = 1;
            break;
        case MP_ACT_RESCAN:
            if (m->rescan) m->rescan();
            break;
        case MP_ACT_OPEN_UPDATER: {
            const UpdaterAPI *u = (app->host && app->host->updater) ? app->host->updater : NULL;
            const UpdaterView *uv = u ? u->view : NULL;
            mp_dismiss_menus_and_previews(st);
            st->modal = MODAL_UPDATER;
            if (uv) {
                s8_copy_z(s8_from_cstr(uv->feed_url), st->upd_url_buf, sizeof(st->upd_url_buf));
                s8_copy_z(s8_from_cstr(uv->access_token), st->upd_tok_buf, sizeof(st->upd_tok_buf));
                st->upd_url_loaded = 1;
            }
            if (u && u->check_now && uv && uv->configured && uv->auto_check &&
                (uv->state == UPDATER_IDLE || uv->state == UPDATER_UP_TO_DATE || uv->state == UPDATER_ERROR)) {
                u->check_now();
            }
        } break;
        case MP_ACT_OPEN_SOUNDFONTS:
            if (st->modal == MODAL_SOUNDFONTS) {
                mp_dismiss_menus_and_previews(st);
                MemoryZero(&g_sfm_vlist, sizeof(g_sfm_vlist));
                g_sfm_drag_mode = 0;
                g_sfm_has_sb_bounds = 0;
                st->modal = MODAL_NONE;
                ui_focus(app, NULL);
            } else {
                mp_open_soundfonts_modal(st, m);
            }
            break;
        case MP_ACT_ADD_SOUNDFONT: {
            b32 active_midi = (v->has_track && v->track_format == MEDIA_FMT_MIDI) ? 1 : 0;
            mp_dismiss_menus_and_previews(st);
            st->sf_picker_return_modal = MODAL_NONE;
            if (m && m->open_native_picker) {
                m->open_native_picker(MEDIA_BROWSE_SOUNDFONT, v->music_dir, active_midi, active_midi ? 0 : 1);
            } else {
                mp_open_sf_picker_modal(st, m, v, MODAL_NONE, active_midi ? 0 : 1);
            }
        } break;
        case MP_ACT_OPEN_HELP:
            if (st->modal == MODAL_HELP) {
                mp_dismiss_menus_and_previews(st);
                st->modal = MODAL_NONE;
                ui_focus(app, NULL);
            } else if (st->modal == MODAL_NONE) {
                mp_dismiss_menus_and_previews(st);
                st->modal = MODAL_HELP;
                ui_focus(app, NULL);
            }
            break;
        case MP_ACT_OPEN_OPTIONS:
            if (st->modal == MODAL_OPTIONS) {
                mp_dismiss_menus_and_previews(st);
                st->modal = MODAL_NONE;
                ui_focus(app, NULL);
            } else if (st->modal == MODAL_NONE) {
                mp_dismiss_menus_and_previews(st);
                st->modal = MODAL_OPTIONS;
                ui_focus(app, NULL);
            }
            break;
        case MP_ACT_PLAY_PAUSE:
            if (v->has_track) {
                mp_record_media_undo(app, st);
                if (m->set_paused) m->set_paused(v->playing ? 1 : 0);
                undo_commit(app);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
            } else if (v->playlist_count > 0 && m->play_playlist_row) {
                mp_record_media_undo(app, st);
                m->play_playlist_row(0);
                undo_commit(app);
                mp_opt_pos(st, v, 0.0f);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
            } else if (v->filtered_tracks > 0 && m->play_library_row) {
                mp_record_media_undo(app, st);
                m->play_library_row(0);
                undo_commit(app);
                mp_opt_pos(st, v, 0.0f);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
            }
            break;
        case MP_ACT_SEEK_REL:
            if (v->has_track && v->duration_sec > 0.01f && m->seek) {
                f32 next_p = Clamp(cur_cs, cur_pos + (f32)arg, eff_end);
                mp_record_media_undo(app, st);
                m->seek(next_p);
                undo_commit(app);
                mp_opt_pos(st, v, next_p);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
            }
            break;
        case MP_ACT_SEEK_PCT:
            if (v->has_track && v->duration_sec > 0.01f && m->seek) {
                f32 span = Max(0.0f, eff_end - cur_cs);
                f32 frac = Clamp(0.0f, (f32)arg / 100.0f, 0.99f);
                f32 next_p = Clamp(cur_cs, cur_cs + span * frac, eff_end);
                mp_record_media_undo(app, st);
                m->seek(next_p);
                undo_commit(app);
                mp_opt_pos(st, v, next_p);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
            }
            break;
        case MP_ACT_VOL_STEP: {
            f32 next_v = Clamp(0.0f, st->volume + (f32)arg / 100.0f, 1.0f);
            if (next_v != st->volume || (arg > 0 && st->muted)) {
                undo_push(app, &st->volume, sizeof(st->volume));
                undo_push(app, &st->muted, sizeof(st->muted));
                st->volume = next_v;
                if (arg > 0 && st->muted) st->muted = 0;
                st->last_volume = st->volume;
                st->last_muted = st->muted;
                undo_commit(app);
                if (m->set_volume) m->set_volume(st->volume, st->muted);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
            }
            break;
        }
        case MP_ACT_NEXT_TRACK:
            if (v->has_track) {
                mp_record_media_undo(app, st);
                if (m->to_end) m->to_end();
                undo_commit(app);
                mp_opt_pos(st, v, 0.0f);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
            }
            break;
        case MP_ACT_PREV_TRACK:
            if (v->has_track) {
                mp_record_media_undo(app, st);
                if (m->to_start) m->to_start();
                undo_commit(app);
                mp_opt_pos(st, v, cur_cs);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
            }
            break;
        case MP_ACT_SHUFFLE:
            mp_toggle_shuffle(app, st, m);
            break;
        case MP_ACT_LOOP:
            mp_cycle_loop(app, st, m);
            break;
        case MP_ACT_MUTE:
            mp_toggle_mute(app, st, m);
            break;
        case MP_ACT_NORMALIZE:
            undo_push(app, &st->normalize, sizeof(st->normalize));
            st->normalize = !st->normalize;
            st->last_normalize = st->normalize;
            undo_commit(app);
            if (m->set_normalize) m->set_normalize(st->normalize);
            break;
        case MP_ACT_AUTOPLAY:
            undo_push(app, &st->autoplay_on_launch, sizeof(st->autoplay_on_launch));
            st->autoplay_on_launch = !st->autoplay_on_launch;
            st->last_autoplay_on_launch = st->autoplay_on_launch;
            undo_commit(app);
            if (m->set_autoplay) m->set_autoplay(st->autoplay_on_launch);
            break;
        case MP_ACT_CROP_IN:
            if (v->has_track && m->set_crop) {
                f32 next_in = Clamp(0.0f, cur_pos, Max(0.0f, eff_end - 0.15f));
                mp_record_media_undo(app, st);
                m->set_crop(next_in, cur_ce, 1);
                mp_opt_crop(st, v, next_in, cur_ce);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
                undo_commit(app);
            }
            break;
        case MP_ACT_CROP_OUT:
            if (v->has_track && m->set_crop) {
                f32 dur = Max(0.0f, v->duration_sec);
                f32 min_out = (dur > 0.15f) ? Min(dur, cur_cs + 0.15f) : dur;
                f32 next_out = Clamp(min_out, cur_pos, dur);
                mp_record_media_undo(app, st);
                m->set_crop(cur_cs, next_out, 1);
                mp_opt_crop(st, v, cur_cs, next_out);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
                undo_commit(app);
            }
            break;
        case MP_ACT_CROP_CLEAR:
            if (v->has_track && m->clear_crop) {
                mp_record_media_undo(app, st);
                m->clear_crop();
                mp_opt_crop(st, v, 0.0f, 0.0f);
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
                undo_commit(app);
            }
            break;
        case MP_ACT_CROP_AUTO:
            if (v->has_track && m->auto_crop) {
                mp_record_media_undo(app, st);
                m->auto_crop();
                if (env && env->media_cmd_sent) *env->media_cmd_sent = 1;
                undo_commit(app);
            }
            break;
        case MP_ACT_PL_CLEAR:
            if (v->playlist_count > 0 && m->playlist_clear) {
                mp_record_media_undo(app, st);
                m->playlist_clear();
                undo_commit(app);
            }
            break;
        case MP_ACT_PRUNE_MISSING:
            if (m->prune_missing && (v->missing_tracks > 0u || v->playlist_missing > 0u)) {
                mp_record_media_undo(app, st);
                m->prune_missing();
                undo_commit(app);
            }
            break;
        case MP_ACT_SORT_ADDED:
            mp_set_sort(app, st, m, MEDIA_SORT_CREATED, 1, 0, 0);
            break;
        case MP_ACT_SORT_MOD:
            mp_set_sort(app, st, m, MEDIA_SORT_MODIFIED, 1, 0, 1);
            break;
        case MP_ACT_SORT_NAME:
            mp_set_sort(app, st, m, MEDIA_SORT_NAME, 0, 0, -1);
            break;
        case MP_ACT_SORT_TAG_NAME:
            mp_set_sort(app, st, m, MEDIA_SORT_TAG_NAME, 0, 0, -1);
            break;
        case MP_ACT_SORT_LEN:
            mp_set_sort(app, st, m, MEDIA_SORT_LENGTH, 1, 0, -1);
            break;
        case MP_ACT_SORT_ARTIST:
            mp_set_sort(app, st, m, MEDIA_SORT_ARTIST, 0, 0, -1);
            break;
        case MP_ACT_SORT_ALBUM:
            mp_set_sort(app, st, m, MEDIA_SORT_ALBUM, 0, 0, -1);
            break;
        case MP_ACT_SORT_TITLE:
            mp_set_sort(app, st, m, MEDIA_SORT_TITLE, 0, 0, -1);
            break;
        case MP_ACT_SORT_GENRE:
            mp_set_sort(app, st, m, MEDIA_SORT_GENRE, 0, 0, -1);
            break;
        case MP_ACT_SORT_YEAR:
            mp_set_sort(app, st, m, MEDIA_SORT_YEAR, 1, 0, -1);
            break;
        case MP_ACT_COL_PROFILE: {
            i32 pidx = Clamp(0, arg, MP_PROFILE_COUNT - 1);
            u32 next_mask = MP_COL_PROFILES[pidx].mask;
            if (st->col_mask != next_mask) {
                undo_push(app, &st->col_mask, sizeof(st->col_mask));
                undo_push(app, &st->col_profile_idx, sizeof(st->col_profile_idx));
                st->col_mask = next_mask;
                st->last_col_mask = next_mask;
                st->col_profile_idx = pidx;
                st->col_profile_preview = pidx;
                undo_commit(app);
                if (m->set_columns) m->set_columns(st->col_mask, st->date_mode, st->custom_col_key);
            }
        } break;
        case MP_ACT_LIST_HOME:
        case MP_ACT_LIST_END:
        case MP_ACT_LIST_PAGE_UP:
        case MP_ACT_LIST_PAGE_DOWN:
            if (env && env->list_row_h > 0) {
                f32 *cur_px = (st->active_list == 1) ? &st->pl_scroll_px     : &st->lib_scroll_px;
                f32 *tgt_px = (st->active_list == 1) ? &st->pl_scroll_target : &st->lib_scroll_target;
                i32 vis     = (st->active_list == 1) ? env->pl_vis           : env->lib_vis;
                f32 max_px  = (st->active_list == 1) ? env->pl_max_px        : env->lib_max_px;
                f32 page_px = (f32)(Max(1, vis - 1) * env->list_row_h);
                f32 glide   = (f32)(5 * env->list_row_h);
                f32 dst     = *tgt_px;
                if (action == MP_ACT_LIST_HOME)           dst = 0.0f;
                else if (action == MP_ACT_LIST_END)       dst = max_px;
                else if (action == MP_ACT_LIST_PAGE_UP)   dst = *tgt_px - page_px;
                else if (action == MP_ACT_LIST_PAGE_DOWN) dst = *tgt_px + page_px;
                ui_scroll_jump_smooth(cur_px, tgt_px, dst, max_px, glide);
            }
            break;
        default:
            break;
    }
}

typedef struct {
    MpActionId action;
    i32 arg;
    const char *label;
    const char *extra_hint; /* optional non-keymap hint override (e.g. "0-9") */
} MpPaletteCmd;
