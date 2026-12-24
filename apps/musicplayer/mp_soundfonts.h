internal void mp_format_bytes_short(u64 bytes, char *out, usize cap) {
    if (!out || cap == 0u) return;
    if (bytes >= 1024u * 1024u) {
        cstr_fmt(out, cap, "%.1f MB", (f64)bytes / (1024.0 * 1024.0));
    } else if (bytes >= 1024u) {
        cstr_fmt(out, cap, "%.0f KB", (f64)bytes / 1024.0);
    } else {
        cstr_fmt(out, cap, "%llu B", (u64)bytes);
    }
}

/* Shared non-reentrant tooltip buffers (keeps TinyCC Guest stack frames small). */
static char g_mp_sf_tip_buf[MEDIA_SF_MAX + 3][512];
static char g_mp_sf_lbl_buf[MEDIA_SF_MAX + 3][112];
static const char *g_mp_sf_lbls[MEDIA_SF_MAX + 3];
static const char *g_mp_sf_tips[MEDIA_SF_MAX + 3];
static char g_mp_sf_refs[MEDIA_SF_MAX + 3][MEDIA_PATH_MAX];
static char g_mp_def_lbl_buf[MEDIA_SF_MAX + 2][112];
static const char *g_mp_def_lbls[MEDIA_SF_MAX + 2];
static const char *g_mp_def_tips[MEDIA_SF_MAX + 2];
static char g_mp_def_refs[MEDIA_SF_MAX + 2][MEDIA_PATH_MAX];
static char g_mp_sf_tip_scratch[640];

internal const char *mp_sf_src_label(const AppState *st, const MediaSoundFontEntry *e) {
    if (!e) return mp_t(st, MP_STR_SF_SRC_SYSTEM);
    if (e->missing) return mp_t(st, MP_STR_SF_SRC_MISSING);
    if (e->source == MEDIA_SF_SRC_USER_ADDED) return mp_t(st, MP_STR_SF_SRC_ADDED);
    if (e->source == MEDIA_SF_SRC_MUSIC_DIR) return mp_t(st, MP_STR_SF_SRC_MUSIC_DIR);
    if (e->source == MEDIA_SF_SRC_USER_DIR) return mp_t(st, MP_STR_SF_SRC_USER);
    return mp_t(st, MP_STR_SF_SRC_SYSTEM);
}

internal b32 mp_path_eq(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        u8 ca = (u8)*a++;
        u8 cb = (u8)*b++;
        if (ca == '\\') ca = '/';
        if (cb == '\\') cb = '/';
#ifdef _WIN32
        if (ca >= 'A' && ca <= 'Z') ca = (u8)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (u8)(cb + ('a' - 'A'));
#endif
        if (ca != cb) return 0;
    }
    return (*a == '\0' && *b == '\0') ? 1 : 0;
}

internal const MediaSoundFontEntry *mp_find_sf_entry(const MediaView *v, const char *path) {
    if (!v || !path || !path[0]) return NULL;
    for (u32 i = 0; i < v->sf_count && i < MEDIA_SF_MAX; ++i) {
        if (mp_path_eq(v->sf_entries[i].path, path)) {
            return &v->sf_entries[i];
        }
    }
    return NULL;
}

internal void mp_format_opl3_tooltip(const AppState *st, const char *action_hint, char *out, usize cap) {
    if (!out || cap == 0u) return;
    StrBuf sb = sb_from_buf(out, (u64)cap);
    sb_cstr(&sb, mp_t(st, MP_STR_SF_TIP_OPL3_BODY));
    if (action_hint && action_hint[0]) {
        sb_char(&sb, '\n');
        sb_cstr(&sb, action_hint);
    }
}

internal void mp_format_sf_tooltip(const AppState *st, const MediaSoundFontEntry *e, const char *action_hint,
                                   char *out, usize cap) {
    if (!out || cap == 0u) return;
    out[0] = '\0';
    if (!e) {
        mp_format_opl3_tooltip(st, action_hint, out, cap);
        return;
    }

    StrBuf sb = sb_from_buf(out, (u64)cap);
    const char *title = e->bank_name[0] ? e->bank_name : e->name;
    sb_cstr(&sb, title);
    sb_cstr(&sb, "  \xc2\xb7  ");
    sb_cstr(&sb, e->is_sf3 ? "SF3" : "SF2");
    if (e->ver_major > 0u) {
        char vbuf[24];
        cstr_fmt(vbuf, sizeof(vbuf), " %u.%u", (u32)e->ver_major, (u32)e->ver_minor);
        sb_cstr(&sb, vbuf);
    }
    if (!e->missing && e->preset_count > 0u) {
        char pbuf[48];
        MpStrId pid = (e->preset_count == 1u) ? MP_STR_SF_TIP_PRESET_ONE : MP_STR_SF_TIP_PRESET_MANY;
        cstr_fmt(pbuf, sizeof(pbuf), mp_t(st, pid), e->preset_count);
        sb_cstr(&sb, pbuf);
    }
    sb_cstr(&sb, "  \xc2\xb7  ");
    if (e->missing) {
        sb_cstr(&sb, mp_t(st, MP_STR_SF_SRC_MISSING));
    } else {
        char sz_buf[24];
        mp_format_bytes_short(e->file_size, sz_buf, sizeof(sz_buf));
        sb_cstr(&sb, sz_buf);
    }

    if (e->author[0]) {
        sb_cstr(&sb, mp_t(st, MP_STR_SF_TIP_AUTHOR));
        sb_cstr(&sb, e->author);
    }
    if (e->comment[0]) {
        sb_cstr(&sb, mp_t(st, MP_STR_SF_TIP_NOTES));
        usize clen = (usize)cstr_len(e->comment);
        if (clen > 108u) {
            char note[112];
            usize cut = mp_copy_utf8_trunc_n(e->comment, 104u, note, sizeof(note) - 3u);
            note[cut] = '.';
            note[cut + 1u] = '.';
            note[cut + 2u] = '.';
            note[cut + 3u] = '\0';
            sb_cstr(&sb, note);
        } else {
            sb_cstr(&sb, e->comment);
        }
    }

    sb_char(&sb, '\n');
    sb_cstr(&sb, mp_sf_src_label(st, e));
    sb_cstr(&sb, ": ");
    sb_cstr(&sb, e->path);

    if (e->missing) {
        sb_cstr(&sb, mp_t(st, MP_STR_SF_TIP_MISSING_HEAL));
    } else if (action_hint && action_hint[0]) {
        sb_char(&sb, '\n');
        sb_cstr(&sb, action_hint);
    }
}

internal void mp_draw_sf_picker_modal(App *app, AppState *st, const MediaAPI *m, const MediaView *v) {
    const UITheme *th = ui_theme();
    ui_push_font_px(app, 14.0f);
    f32 fpx = 14.0f;
    i32 m_ctrl_h = 26;
    i32 m_row_h  = 24;
    i32 m_meta_h = 20;
    i32 cancel_w = Max(64, (i32)(ui_measure_text_px(app, FONT_REGULAR, fpx, mp_t(st, MP_STR_BTN_CANCEL), -1) + 20.0f));
    i32 add_w    = Max(72, (i32)(ui_measure_text_px(app, FONT_REGULAR, fpx, mp_t(st, MP_STR_BTN_ADD), -1) + 24.0f));

    i32 sw = Max(480, app->input.screen_w);
    i32 sh = Max(360, app->input.screen_h);
    i32 fw = Clamp(380, sw - 40, 580);
    i32 chrome_h = 37 + 24 + m_ctrl_h + m_ctrl_h + m_meta_h + 28 + 24;
    i32 max_rows = Clamp(3, (sh - chrome_h - 60) / m_row_h, 11);
    i32 count = (i32)Min(v->browse_count, (u32)MEDIA_BROWSE_MAX);
    i32 vis_rows = Min(max_rows, Max(1, count));
    i32 fh = Clamp(260, chrome_h + vis_rows * m_row_h, sh - 32);

    b32 modal_alive = 1;
    if (!ui_modal_begin(app, "mp_m_sfpick", (f32)fw, (f32)fh, mp_t(st, MP_STR_MODAL_SF_PICKER_TITLE), &modal_alive)) {
        mp_dismiss_menus_and_previews(st);
        st->modal = st->sf_picker_return_modal;
        ui_focus(app, NULL);
        ui_pop_font_px(app);
        return;
    }

    UIWidget *prow = ui_row(app, "mp_sfp_prow");
    prow->width = ui_fill();
    prow->height = ui_px((f32)(m_ctrl_h + 2));
    prow->gap = 6;
    ui_begin(app, prow);

    UIWidget *up_btn = ui_button(app, "mp_sfp_up", "..");
    ui_apply_role(up_btn, UI_ROLE_SECONDARY);
    up_btn->width = ui_px((f32)Max(32, m_ctrl_h + 6));
    up_btn->height = ui_px((f32)m_ctrl_h);
    up_btn->tooltip = mp_t(st, MP_STR_TIP_PARENT_DIR);
    if (ui_clicked(app, up_btn)) {
        mp_parent_dir(st->picker_path, sizeof(st->picker_path));
        st->modal_choice = 0;
        st->modal_scroll = 0;
        if (m->browse_files) m->browse_files(st->picker_path, MEDIA_BROWSE_SOUNDFONT);
        s8_copy_z(s8_from_cstr(st->picker_path), st->last_browse_sent, sizeof(st->last_browse_sent));
    }

    UIWidget *pbox = ui_textbox(app, "mp_sfp_path", st->picker_path, (i32)sizeof(st->picker_path));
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
        if (m->browse_files) m->browse_files(st->picker_path, MEDIA_BROWSE_SOUNDFONT);
    }
    ui_end(app);

    char info[160];
    if (v->browse_valid && v->browse_mode == MEDIA_BROWSE_SOUNDFONT) {
        s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_MODAL_SF_PICKER_READY)), info, sizeof(info));
    } else {
        MpStrId sfid = (v->browse_audio_count == 1u) ? MP_STR_MODAL_SF_PICKER_ONE : MP_STR_MODAL_SF_PICKER_MANY;
        cstr_fmt(info, sizeof(info), mp_t(st, sfid), v->browse_audio_count);
    }
    UIWidget *meta = ui_label(app, "mp_sfp_meta", "%s", info);
    meta->width = ui_fill();
    meta->height = ui_px((f32)m_meta_h);
    meta->flags |= UI_ELLIPSIS;
    meta->color = (v->browse_valid && v->browse_mode == MEDIA_BROWSE_SOUNDFONT) ? th->ok : th->text_muted;

    mp_picker_list_scroll(app, st, pbox, count, max_rows);

    b32 pick_entry = key_went_down(&app->input, KEY_TAB) && count > 0;
    i32 pick_idx = st->modal_choice;

    UIWidget *list = ui_column(app, "mp_sfp_list");
    list->width = ui_fill();
    list->height = ui_fill();
    list->gap = 0;
    ui_begin(app, list);
    if (count == 0) {
        UIWidget *none = ui_label(app, "mp_sfp_none", "%s", mp_t(st, MP_STR_MODAL_SF_PICKER_NONE));
        none->width = ui_fill();
        none->height = ui_px((f32)m_row_h);
        none->color = th->text_dim;
    } else {
        i32 end_i = Min(count, st->modal_scroll + max_rows);
        for (i32 i = st->modal_scroll; i < end_i; ++i) {
            char bk[32];
            cstr_fmt(bk, sizeof(bk), "mp_sfpe_%d", i - st->modal_scroll);
            b32 is_d = v->browse_entry_is_dir[i] != 0u;
            UIWidget *b = ui_button(app, bk, "%s%s", is_d ? "" : "  ", v->browse_entries[i]);
            ui_apply_role(b, UI_ROLE_QUIET);
            b->width = ui_fill();
            b->height = ui_px((f32)m_row_h);
            if (is_d) b->icon = UI_ICON_FOLDER;
            b->pad_x = 6.0f;
            b->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            b->color = is_d ? th->text_muted : th->text;
            if (i == st->modal_choice) b->background = th->row_selected;
            if (ui_clicked(app, b)) {
                pick_entry = 1;
                pick_idx = i;
            }
        }
    }
    ui_end(app);

    b32 set_def = st->sf_picker_set_default;
    UIWidget *def_cb = ui_checkbox(app, "mp_sfp_def_cb", &set_def,
                                   mp_t(st, MP_STR_MODAL_SF_PICKER_SET_DEF));
    def_cb->font_px = 12.5f;
    st->sf_picker_set_default = set_def ? 1 : 0;

    UIWidget *frow = ui_row(app, "mp_sfp_acts");
    frow->width = ui_fill();
    frow->height = ui_px((f32)m_ctrl_h);
    frow->gap = 6;
    ui_begin(app, frow);

    UIWidget *fsp = ui_column(app, "mp_sfp_sp");
    fsp->width = ui_fill();
    fsp->height = ui_px((f32)m_ctrl_h);

    UIWidget *cancel_btn = ui_button(app, "mp_sfp_cancel", "%s", mp_t(st, MP_STR_BTN_CANCEL));
    ui_apply_role(cancel_btn, UI_ROLE_SECONDARY);
    cancel_btn->width = ui_px((f32)cancel_w);
    cancel_btn->height = ui_px((f32)m_ctrl_h);
    cancel_btn->tooltip = mp_t(st, MP_STR_TIP_CLOSE_DIALOG);

    b32 can_add = (v->browse_valid && v->browse_mode == MEDIA_BROWSE_SOUNDFONT) ? 1 : 0;
    UIWidget *add_btn = ui_button(app, "mp_sfp_add", "%s", mp_t(st, MP_STR_BTN_ADD));
    ui_apply_role(add_btn, UI_ROLE_PRIMARY);
    add_btn->width = ui_px((f32)add_w);
    add_btn->height = ui_px((f32)m_ctrl_h);
    if (!can_add) add_btn->flags |= UI_DISABLED;
    ui_end(app);

    ui_modal_end(app);
    ui_pop_font_px(app);

    if (!modal_alive || ui_clicked(app, cancel_btn)) {
        mp_dismiss_menus_and_previews(st);
        st->modal = st->sf_picker_return_modal;
        ui_focus(app, NULL);
        return;
    }
    if (pick_entry && pick_idx >= 0 && pick_idx < count) {
        char base_dir[MEDIA_PATH_MAX];
        s8_copy_z(s8_from_cstr(v->browse_dir), base_dir, sizeof(base_dir));
        if (can_add) {
            mp_parent_dir(base_dir, sizeof(base_dir));
        }
        char next_path[512];
        usize bdir_len = (usize)cstr_len(base_dir);
        if (bdir_len > 0 && base_dir[bdir_len - 1] == '/') {
            cstr_fmt(next_path, sizeof(next_path), "%s%s", base_dir, v->browse_entries[pick_idx]);
        } else {
            cstr_fmt(next_path, sizeof(next_path), "%s/%s", base_dir, v->browse_entries[pick_idx]);
        }
        mp_copy_utf8_trunc(next_path, st->picker_path, sizeof(st->picker_path));
        mp_copy_utf8_trunc(next_path, st->last_browse_sent, sizeof(st->last_browse_sent));
        st->modal_choice = 0;
        st->modal_scroll = 0;
        if (m->browse_files) m->browse_files(st->picker_path, MEDIA_BROWSE_SOUNDFONT);
        return;
    }
    if ((ui_clicked(app, add_btn) || key_went_down(&app->input, KEY_ENTER)) && can_add) {
        if (m->soundfont_add) {
            b32 active_midi = (v->has_track && v->track_format == MEDIA_FMT_MIDI) ? 1 : 0;
            mp_record_media_undo(app, st);
            m->soundfont_add(v->browse_dir, active_midi, st->sf_picker_set_default);
            undo_commit(app);
        }
        mp_dismiss_menus_and_previews(st);
        st->modal = st->sf_picker_return_modal;
        ui_focus(app, NULL);
    }
}

internal b32 mp_draw_soundfonts_modal(App *app, AppState *st, const MediaAPI *m, const MediaView *v) {
    const UITheme *th = ui_theme();
    ui_push_font_px(app, 14.0f);
    i32 scr_w = Max(0, app->input.screen_w);
    i32 scr_h = Max(0, app->input.screen_h);
    i32 sw = Max(200, scr_w);
    i32 sh = Max(200, scr_h);
    i32 mw = Clamp(Min(440, sw - 20), sw - 40, 580);
    i32 mh = Clamp(Min(340, sh - 20), sh - 40, 460);

    b32 sf_open = 1;
    if (!ui_modal_begin(app, "mp_m_sf", (f32)mw, (f32)mh, mp_t(st, MP_STR_MODAL_SF_TITLE), &sf_open)) {
        if (st->sf_filter_buf[0] && key_went_down(&app->input, KEY_ESCAPE)) {
            st->sf_filter_buf[0] = '\0';
            st->sf_modal_scroll = 0;
            st->sf_modal_choice = 0;
            g_sfm_vlist.scroll_px = 0.0f;
            g_sfm_vlist.target_px = 0.0f;
        } else {
            mp_dismiss_menus_and_previews(st);
            MemoryZero(&g_sfm_vlist, sizeof(g_sfm_vlist));
            g_sfm_drag_mode = 0;
            g_sfm_has_sb_bounds = 0;
            st->modal = MODAL_NONE;
            ui_focus(app, NULL);
        }
        ui_pop_font_px(app);
        return 0;
    }

    i32 def_n = 0;
    i32 def_cur = 0;

    const MediaSoundFontEntry *auto_e = mp_find_sf_entry(v, v->sf_auto_path);
    b32 auto_is_opl3 = (auto_e == NULL) ? 1 : 0;

    cstr_fmt(g_mp_def_lbl_buf[def_n], sizeof(g_mp_def_lbl_buf[def_n]), mp_t(st, MP_STR_SF_AUTO_FMT),
             v->sf_auto_name[0] ? v->sf_auto_name : "OPL3 FM");
    g_mp_def_lbls[def_n] = g_mp_def_lbl_buf[def_n];
    {
        const char *auto_hint = mp_t(st, MP_STR_SF_TIP_AUTO_HINT);
        if (auto_e) {
            mp_format_sf_tooltip(st, auto_e, auto_hint,
                                 g_mp_sf_tip_buf[def_n], sizeof(g_mp_sf_tip_buf[def_n]));
        } else {
            mp_format_opl3_tooltip(st, auto_hint,
                                   g_mp_sf_tip_buf[def_n], sizeof(g_mp_sf_tip_buf[def_n]));
        }
        g_mp_def_tips[def_n] = g_mp_sf_tip_buf[def_n];
    }
    g_mp_def_refs[def_n][0] = '\0';
    def_n++;

    b32 def_is_opl3_explicit = cstr_eq(v->sf_default_ref, MEDIA_SF_OPL3_REF);
    if (!auto_is_opl3 || def_is_opl3_explicit) {
        s8_copy_z(s8_from_cstr(mp_t(st, MP_STR_SF_OPL3_BUILT_IN)), g_mp_def_lbl_buf[def_n], sizeof(g_mp_def_lbl_buf[def_n]));
        g_mp_def_lbls[def_n] = g_mp_def_lbl_buf[def_n];
        mp_format_opl3_tooltip(st, mp_t(st, MP_STR_SF_TIP_SET_OPL3_DEF),
                               g_mp_sf_tip_buf[def_n], sizeof(g_mp_sf_tip_buf[def_n]));
        g_mp_def_tips[def_n] = g_mp_sf_tip_buf[def_n];
        s8_copy_z(s8_lit(MEDIA_SF_OPL3_REF), g_mp_def_refs[def_n], sizeof(g_mp_def_refs[def_n]));
        if (def_is_opl3_explicit) def_cur = def_n;
        def_n++;
    }

    for (u32 i = 0; i < v->sf_count && i < MEDIA_SF_MAX; ++i) {
        const MediaSoundFontEntry *e = &v->sf_entries[i];
        b32 is_explicit = (v->sf_default_ref[0] && cstr_eq(v->sf_default_ref, e->path)) ? 1 : 0;
        if (auto_e && cstr_eq(auto_e->path, e->path) && !is_explicit) continue;
        if (e->missing) {
            cstr_fmt(g_mp_def_lbl_buf[def_n], sizeof(g_mp_def_lbl_buf[def_n]), mp_t(st, MP_STR_SF_MISSING_FMT), e->name);
        } else {
            s8_copy_z(s8_from_cstr(e->name), g_mp_def_lbl_buf[def_n], sizeof(g_mp_def_lbl_buf[def_n]));
        }
        g_mp_def_lbls[def_n] = g_mp_def_lbl_buf[def_n];
        mp_format_sf_tooltip(st, e, mp_t(st, MP_STR_SF_TIP_SET_DEF),
                             g_mp_sf_tip_buf[def_n], sizeof(g_mp_sf_tip_buf[def_n]));
        g_mp_def_tips[def_n] = g_mp_sf_tip_buf[def_n];
        s8_copy_z(s8_from_cstr(e->path), g_mp_def_refs[def_n], sizeof(g_mp_def_refs[def_n]));
        if (is_explicit) def_cur = def_n;
        def_n++;
    }

    UIWidget *drow = ui_row(app, "mp_sfm_drow");
    drow->width = ui_fill();
    drow->height = ui_px(28);
    drow->gap = 8;
    ui_begin(app, drow);
    {
        UIWidget *dlbl = ui_label(app, "mp_sfm_dlbl", "%s", mp_t(st, MP_STR_MODAL_SF_DEFAULT_LBL));
        dlbl->height = ui_px(26);
        dlbl->color = th->text_muted;

        i32 next_def = def_cur;
        UIWidget *ddd = ui_dropdown_tips(app, "mp_sf_def_dd", &next_def, &st->sf_def_preview,
                                         g_mp_def_lbls, g_mp_def_tips, def_n);
        ddd->width = ui_fill();
        ddd->height = ui_px(26);
        {
            const char *cur_ref = (def_cur == 0) ? v->sf_auto_path : g_mp_def_refs[def_cur];
            const MediaSoundFontEntry *cur_e = (cur_ref && !cstr_eq(cur_ref, MEDIA_SF_OPL3_REF))
                                                   ? mp_find_sf_entry(v, cur_ref)
                                                   : NULL;
            const char *dhint = mp_t(st, MP_STR_SF_TIP_DEF_DESC);
            if (cur_e) {
                mp_format_sf_tooltip(st, cur_e, dhint,
                                     g_mp_sf_tip_scratch, sizeof(g_mp_sf_tip_scratch));
            } else {
                mp_format_opl3_tooltip(st, dhint,
                                       g_mp_sf_tip_scratch, sizeof(g_mp_sf_tip_scratch));
            }
            ui_tooltip(app, ddd, "%s", g_mp_sf_tip_scratch);
        }
        if (next_def != def_cur && next_def >= 0 && next_def < def_n && m->soundfont_set_default) {
            mp_record_media_undo(app, st);
            m->soundfont_set_default(g_mp_def_refs[next_def]);
            undo_commit(app);
        }
    }
    ui_end(app);

    b32 active_midi = (v->has_track && v->track_format == MEDIA_FMT_MIDI) ? 1 : 0;
    if (active_midi) {
        UIWidget *trow = ui_row(app, "mp_sfm_trow");
        trow->width = ui_fill();
        trow->height = ui_px(24);
        trow->gap = 8;
        ui_begin(app, trow);
        {
            const char *eff_n = v->track_sf_effective_name[0] ? v->track_sf_effective_name : "OPL3 FM";
            UIWidget *tlbl = ui_label(app, "mp_sfm_tlbl", mp_t(st, MP_STR_MODAL_SF_ACTIVE_FMT),
                                      eff_n,
                                      v->track_sf_is_override ? mp_t(st, MP_STR_MODAL_SF_PER_SONG) : mp_t(st, MP_STR_MODAL_SF_USING_DEF),
                                      v->track_sf_missing ? mp_t(st, MP_STR_MODAL_SF_FALLBACK_SUF) : "");
            tlbl->width = ui_fill();
            tlbl->height = ui_px(22);
            tlbl->font_px = 12.5f;
            tlbl->flags |= UI_ELLIPSIS;
            tlbl->color = v->track_sf_missing ? th->err : (v->track_sf_is_override ? th->ok : th->text_muted);

            if (v->track_sf_is_override) {
                UIWidget *clr = ui_button(app, "mp_sfm_tclr", "%s", mp_t(st, MP_STR_SF_USE_DEFAULT));
                ui_apply_role(clr, UI_ROLE_QUIET);
                clr->height = ui_px(22);
                clr->font_px = 12.0f;
                if (ui_clicked(app, clr) && m->soundfont_set_track) {
                    mp_record_media_undo(app, st);
                    m->soundfont_set_track("");
                    undo_commit(app);
                }
            }
        }
        ui_end(app);
    }

    /* Search bar (Ctrl+F focuses filter; Esc clears filter first before closing modal). */
    b32 sf_ctrl = (app->input.modifiers & MODIFIER_CTRL) != 0 || key_is_held(&app->input, KEY_CTRL);
    if (sf_ctrl && key_went_down(&app->input, 'f')) {
        st->sf_filter_focus_req = 1;
    }

    UIWidget *frow = ui_row(app, "mp_sfm_frow");
    frow->width = ui_fill();
    frow->height = ui_px(26);
    frow->gap = 6;
    ui_begin(app, frow);
    {
        UIWidget *flbl = ui_label(app, "mp_sfm_flbl", "%s", mp_t(st, MP_STR_MODAL_SF_SEARCH));
        flbl->height = ui_px(24);
        flbl->font_px = 12.5f;
        flbl->color = th->text_dim;

        UIWidget *ftb = ui_textbox(app, "mp_sfm_filter", st->sf_filter_buf, (i32)sizeof(st->sf_filter_buf));
        ftb->width = ui_fill();
        ftb->height = ui_px(24);
        ftb->font_px = 12.5f;
        ftb->tooltip = mp_t(st, MP_STR_SF_TIP_FILTER);
        if (st->sf_filter_focus_req) {
            ui_focus(app, ftb);
            st->sf_filter_focus_req = 0;
        }
        if (st->sf_filter_buf[0]) {
            UIWidget *fclr = ui_button(app, "mp_sfm_fclr", "\xc3\x97");
            ui_apply_role(fclr, UI_ROLE_QUIET);
            fclr->width = ui_px(24);
            fclr->height = ui_px(24);
            fclr->tooltip = mp_t(st, MP_STR_SF_TIP_FILTER_CLR);
            if (ui_clicked(app, fclr)) {
                st->sf_filter_buf[0] = '\0';
                st->sf_modal_scroll = 0;
                st->sf_modal_choice = 0;
            }
        }
    }
    ui_end(app);

    /* Fuzzy-filter & score-rank SoundFont catalog across name, bank, author, and path. */
    u32 sf_cap = Min(v->sf_count, (u32)MEDIA_SF_MAX);
    i32 sf_vis_idx[MEDIA_SF_MAX];
    i32 sf_vis_n = m->rank_soundfonts(v, st->sf_filter_buf, sf_vis_idx);
    sf_vis_n = Clamp(0, sf_vis_n, (i32)sf_cap);
    b32 sf_has_q = (st->sf_filter_buf[0] != '\0') ? 1 : 0;
    char hdr_buf[160];
    if (sf_has_q) {
        cstr_fmt(hdr_buf, sizeof(hdr_buf), mp_t(st, MP_STR_MODAL_SF_HDR_MATCH),
                 sf_vis_n, sf_cap);
    } else {
        cstr_fmt(hdr_buf, sizeof(hdr_buf),
                 mp_t(st, MP_STR_MODAL_SF_HDR_ALL),
                 sf_cap);
    }
    UIWidget *hdr = ui_label(app, "mp_sfm_hdr", "%s", hdr_buf);
    hdr->width = ui_fill();
    hdr->flags |= UI_ELLIPSIS;
    hdr->font_px = 12.0f;
    hdr->color = th->text_dim;

    b32 sf_dd_open = ui_dropdown_is_open(app);
    i32 list_max_rows = active_midi ? 5 : 6;
    b32 sf_kb_moved = 0;
    if (sf_vis_n > 0) {
        if (!sf_dd_open) {
            if (key_down_or_repeat(&app->input, KEY_DOWN)) {
                st->sf_modal_choice = (st->sf_modal_choice + 1) % sf_vis_n;
                sf_kb_moved = 1;
            }
            if (key_down_or_repeat(&app->input, KEY_UP)) {
                st->sf_modal_choice = (st->sf_modal_choice + sf_vis_n - 1) % sf_vis_n;
                sf_kb_moved = 1;
            }
        }
        st->sf_modal_choice = Clamp(0, st->sf_modal_choice, sf_vis_n - 1);
        i32 sel_idx = sf_vis_idx[st->sf_modal_choice];
        if (!sf_dd_open && sel_idx >= 0 && sel_idx < (i32)sf_cap) {
            if (key_went_down(&app->input, KEY_ENTER)) {
                const MediaSoundFontEntry *sel = &v->sf_entries[sel_idx];
                if (!sel->missing && (active_midi || !cstr_eq(v->sf_default_ref, sel->path))) {
                    mp_record_media_undo(app, st);
                    if (active_midi && m->soundfont_set_track) m->soundfont_set_track(sel->path);
                    else if (m->soundfont_set_default) m->soundfont_set_default(sel->path);
                    undo_commit(app);
                }
            }
            if (!ui_has_text_focus(app) && key_went_down(&app->input, KEY_DELETE) && m->soundfont_remove) {
                const MediaSoundFontEntry *sel = &v->sf_entries[sel_idx];
                mp_record_media_undo(app, st);
                m->soundfont_remove(sel->path);
                undo_commit(app);
            }
        }
    } else {
        st->sf_modal_choice = 0;
    }

    const i32 sf_row_step = 28;
    const f32 sf_view_h = (f32)(list_max_rows * sf_row_step);
    b32 sf_show_sb = (sf_vis_n > list_max_rows) ? 1 : 0;
    if (sf_kb_moved && sf_vis_n > 0) {
        ui_vlist_ensure_visible(&g_sfm_vlist, st->sf_modal_choice, sf_vis_n, sf_row_step, sf_view_h);
    }
    f32 card_wf = Min((f32)mw, Max(120.0f, (f32)scr_w - 32.0f));
    if (scr_w > 0 && card_wf > (f32)scr_w) card_wf = (f32)scr_w;
    i32 card_x = Max(0, (i32)(((f32)scr_w - card_wf) * 0.5f));
    i32 body_x = card_x + 12;
    i32 card_y = Max(0, (scr_h - mh) / 2);
    DrawRect sf_list_rect = g_sfm_has_sb_bounds
        ? draw_rect(body_x, g_sfm_sb_bounds.y,
                    Max(10, g_sfm_sb_bounds.x + g_sfm_sb_bounds.w - body_x), g_sfm_sb_bounds.h)
        : draw_rect(body_x, card_y + (active_midi ? 164 : 132),
                    Max(20, (i32)card_wf - 24), Max(60, Min((i32)sf_view_h, mh - 180)));
    UIVListResult sf_vr = ui_vlist_update(app, &g_sfm_vlist, sf_vis_n, sf_row_step, sf_view_h,
                                          sf_list_rect, sf_show_sb ? 10 : 0, !sf_dd_open, 0,
                                          &g_sfm_drag_mode, 1);
    if (sf_vr.thumb.hot || sf_vr.thumb.dragging) ui_set_cursor(app, UI_CURSOR_HAND);
    st->sf_modal_scroll = sf_vr.first_row;

    UIWidget *sbrow = ui_row(app, "mp_sfm_brow");
    sbrow->width = ui_fill();
    sbrow->height = ui_fill();
    sbrow->gap = sf_show_sb ? 6 : 0;
    ui_begin(app, sbrow);

    UIWidget *slist = ui_column(app, "mp_sfm_list");
    slist->width = ui_fill();
    slist->height = ui_fill();
    slist->gap = 2;
    slist->scroll_y = (f32)sf_vr.scroll_offset_px;
    ui_begin(app, slist);
    if (v->sf_count == 0u) {
        UIWidget *empty = ui_label(app, "mp_sfm_empty", "%s", mp_t(st, MP_STR_MODAL_SF_EMPTY));
        empty->width = ui_fill();
        empty->height = ui_px(26);
        empty->font_px = 12.5f;
        empty->color = th->text_muted;
    } else if (sf_vis_n == 0) {
        UIWidget *empty = ui_label(app, "mp_sfm_empty", mp_t(st, MP_STR_MODAL_SF_NO_MATCH), st->sf_filter_buf);
        empty->width = ui_fill();
        empty->height = ui_px(26);
        empty->font_px = 12.5f;
        empty->color = th->text_muted;
        empty->flags |= UI_ELLIPSIS;
    } else {
        i32 start_i = Clamp(0, sf_vr.first_row, sf_vis_n);
        i32 end_i = Clamp(start_i, sf_vr.end_row, sf_vis_n);
        for (i32 vi = start_i; vi < end_i; ++vi) {
            if (sf_vis_idx[vi] < 0 || sf_vis_idx[vi] >= (i32)sf_cap) continue;
            const MediaSoundFontEntry *e = &v->sf_entries[sf_vis_idx[vi]];
            i32 rel_row = vi - start_i;
            char rk[32];
            cstr_fmt(rk, sizeof(rk), "mp_sfr_%d", rel_row);
            UIWidget *row = ui_row(app, rk);
            row->width = ui_fill();
            row->height = ui_px(26);
            row->gap = 6;
            if (vi == st->sf_modal_choice) {
                row->flags |= UI_DRAW_BACKGROUND;
                row->background = th->row_hover;
            }
            ui_begin(app, row);

            const char *src_lbl = mp_sf_src_label(st, e);
            char sz_buf[24];
            if (e->missing) s8_copy_z(s8_lit("--"), sz_buf, sizeof(sz_buf));
            else mp_format_bytes_short(e->file_size, sz_buf, sizeof(sz_buf));

            b32 is_eff = active_midi && v->track_sf_effective_path[0] &&
                         cstr_eq(v->track_sf_effective_path, e->path);

            char bk[32];
            cstr_fmt(bk, sizeof(bk), "mp_sfb_%d", rel_row);
            UIWidget *btn = ui_button(app, bk, "%s%s", is_eff ? "\xe2\x96\xb8 " : "", e->name);
            ui_apply_role(btn, UI_ROLE_QUIET);
            btn->width = ui_fill();
            btn->height = ui_px(24);
            btn->flags |= UI_ALIGN_LEFT | UI_ELLIPSIS;
            if (is_eff) btn->flags |= UI_BOLD;
            btn->color = e->missing ? th->err : (is_eff ? th->ok : th->text);
            mp_format_sf_tooltip(st, e,
                                 active_midi ? mp_t(st, MP_STR_SF_TIP_USE_ACTIVE_MIDI)
                                             : mp_t(st, MP_STR_SF_TIP_SET_DEF),
                                 g_mp_sf_tip_scratch, sizeof(g_mp_sf_tip_scratch));
            ui_tooltip(app, btn, "%s", g_mp_sf_tip_scratch);
            if (e->missing) btn->flags |= UI_DISABLED;
            if (!e->missing && ui_clicked(app, btn)) {
                st->sf_modal_choice = vi;
                if (active_midi || !cstr_eq(v->sf_default_ref, e->path)) {
                    mp_record_media_undo(app, st);
                    if (active_midi && m->soundfont_set_track) {
                        m->soundfont_set_track(e->path);
                    } else if (m->soundfont_set_default) {
                        m->soundfont_set_default(e->path);
                    }
                    undo_commit(app);
                }
            }

            char sk[32];
            cstr_fmt(sk, sizeof(sk), "mp_sfs_%d", rel_row);
            UIWidget *slbl = ui_label(app, sk, "%s  %s", src_lbl, sz_buf);
            slbl->height = ui_px(24);
            slbl->font_px = 11.5f;
            slbl->flags |= UI_MONO;
            slbl->color = e->missing ? th->err : th->text_dim;

            char xk[32];
            cstr_fmt(xk, sizeof(xk), "mp_sfx_%d", rel_row);
            UIWidget *rm = ui_button(app, xk, "\xc3\x97");
            ui_apply_role(rm, UI_ROLE_QUIET);
            rm->width = ui_px(24);
            rm->height = ui_px(24);
            rm->color = th->text_dim;
            rm->color_hot = th->err;
            rm->tooltip = mp_t(st, MP_STR_SF_TIP_REMOVE);
            if (ui_clicked(app, rm) && m->soundfont_remove) {
                mp_record_media_undo(app, st);
                m->soundfont_remove(e->path);
                undo_commit(app);
            }
            ui_end(app);
        }
    }
    ui_end(app); /* slist */
    if (sf_show_sb) {
        UIWidget *sf_sb = ui_box(app, "mp_sfm_sb", UI_INTERACTIVE);
        sf_sb->width = ui_px(10.0f);
        sf_sb->height = ui_fill();
        MpModalSbDraw sbd;
        MemoryZero(&sbd, sizeof(sbd));
        f32 sf_content_px = (f32)sf_vis_n * (f32)sf_row_step;
        sbd.thumb_frac = (sf_content_px > 1.0f) ? (sf_view_h / sf_content_px) : 1.0f;
        sbd.scroll_frac = (sf_vr.max_scroll_px > 0.5f) ? (g_sfm_vlist.scroll_px / sf_vr.max_scroll_px) : 0.0f;
        sbd.hot = sf_vr.thumb.hot;
        sbd.dragging = sf_vr.thumb.dragging;
        sbd.out_bounds = &g_sfm_sb_bounds;
        sbd.out_has_bounds = &g_sfm_has_sb_bounds;
        ui_custom_draw(app, sf_sb, mp_draw_modal_sb, &sbd, sizeof(sbd));
    }
    ui_end(app); /* sbrow */

    UIWidget *arow = ui_row(app, "mp_sfm_acts");
    arow->width = ui_fill();
    arow->height = ui_px(28);
    arow->gap = 8;
    ui_begin(app, arow);
    {
        UIWidget *rsb = ui_button(app, "mp_sfm_rescan", "%s", mp_t(st, MP_STR_BTN_RESCAN));
        ui_apply_role(rsb, UI_ROLE_SECONDARY);
        rsb->height = ui_px(26);
        rsb->tooltip = mp_t(st, MP_STR_SF_TIP_RESCAN);
        if (ui_clicked(app, rsb) && m->soundfont_rescan) {
            m->soundfont_rescan();
        }

        UIWidget *addb = ui_button(app, "mp_sfm_add", "+ %s", mp_t(st, MP_STR_MODAL_SF_ADD));
        ui_apply_role(addb, UI_ROLE_SECONDARY);
        addb->height = ui_px(26);
        if (ui_clicked(app, addb)) {
            st->sf_picker_return_modal = MODAL_SOUNDFONTS;
            if (m && m->open_native_picker) {
                m->open_native_picker(MEDIA_BROWSE_SOUNDFONT, v->music_dir, active_midi, active_midi ? 0 : 1);
            } else {
                mp_open_sf_picker_modal(st, m, v, MODAL_SOUNDFONTS, active_midi ? 0 : 1);
            }
        }

        UIWidget *sp = ui_column(app, "mp_sfm_sp");
        sp->width = ui_fill();
        sp->height = ui_px(26);

        UIWidget *doneb = ui_button(app, "mp_sfm_done", "%s", mp_t(st, MP_STR_BTN_DONE));
        ui_apply_role(doneb, UI_ROLE_PRIMARY);
        doneb->height = ui_px(26);
        if (ui_clicked(app, doneb)) sf_open = 0;
    }
    ui_end(app);

    b32 esc_had_filter = (st->sf_filter_buf[0] != '\0' && key_went_down(&app->input, KEY_ESCAPE)) ? 1 : 0;
    ui_modal_end(app);
    ui_pop_font_px(app);
    if (!sf_open && st->modal == MODAL_SOUNDFONTS) {
        if (esc_had_filter) {
            st->sf_filter_buf[0] = '\0';
            st->sf_modal_scroll = 0;
            st->sf_modal_choice = 0;
            g_sfm_vlist.scroll_px = 0.0f;
            g_sfm_vlist.target_px = 0.0f;
        } else {
            mp_dismiss_menus_and_previews(st);
            MemoryZero(&g_sfm_vlist, sizeof(g_sfm_vlist));
            g_sfm_drag_mode = 0;
            g_sfm_has_sb_bounds = 0;
            st->modal = MODAL_NONE;
            ui_focus(app, NULL);
        }
    }
    return sf_vr.animating;
}
