internal b32 mp_draw_palette_modal(App *app, AppState *st, const MediaAPI *m, const MediaView *v,
                                   const MpActionEnv *env) {
    typedef struct {
        i32         action;
        i32         arg;
        MpStrId     label_id;
        const char *extra_hint;
    } MpPalCmdDef;

    static const MpPalCmdDef CMDS[] = {
        { MP_ACT_OPEN_FOLDER,    0,   MP_STR_CMD_OPEN_FOLDER,     NULL      },
        { MP_ACT_RESCAN,         0,   MP_STR_CMD_RESCAN,          NULL      },
        { MP_ACT_FOCUS_FILTER,   0,   MP_STR_CMD_FOCUS_FILTER,    NULL      },
        { MP_ACT_PLAY_PAUSE,     0,   MP_STR_CMD_PLAY_PAUSE,      "Space/K" },
        { MP_ACT_SEEK_REL,       -10, MP_STR_CMD_SEEK_BACK10,     "J"       },
        { MP_ACT_SEEK_REL,       +10, MP_STR_CMD_SEEK_FWD10,      "L"       },
        { MP_ACT_SEEK_REL,       -5,  MP_STR_CMD_SEEK_BACK5,      "Left"    },
        { MP_ACT_SEEK_REL,       +5,  MP_STR_CMD_SEEK_FWD5,       "Right"   },
        { MP_ACT_SEEK_PCT,       0,   MP_STR_CMD_JUMP_START,      "0-9"     },
        { MP_ACT_NEXT_TRACK,     0,   MP_STR_CMD_NEXT_TRACK,      NULL      },
        { MP_ACT_PREV_TRACK,     0,   MP_STR_CMD_PREV_TRACK,      NULL      },
        { MP_ACT_CROP_IN,        0,   MP_STR_CMD_CROP_IN,         NULL      },
        { MP_ACT_CROP_OUT,       0,   MP_STR_CMD_CROP_OUT,        NULL      },
        { MP_ACT_CROP_AUTO,      0,   MP_STR_CMD_CROP_AUTO,       NULL      },
        { MP_ACT_CROP_CLEAR,     0,   MP_STR_CMD_CROP_CLEAR,      NULL      },
        { MP_ACT_PL_CLEAR,       0,   MP_STR_CMD_PL_CLEAR,        NULL      },
        { MP_ACT_PRUNE_MISSING,  0,   MP_STR_CMD_PRUNE_MISSING,   NULL      },
        { MP_ACT_SORT_ADDED,     0,   MP_STR_CMD_SORT_ADDED,      NULL      },
        { MP_ACT_SORT_MOD,       0,   MP_STR_CMD_SORT_MOD,        NULL      },
        { MP_ACT_SORT_NAME,      0,   MP_STR_CMD_SORT_NAME,       NULL      },
        { MP_ACT_SORT_TAG_NAME,  0,   MP_STR_CMD_SORT_TAG_NAME,   NULL      },
        { MP_ACT_SORT_LEN,       0,   MP_STR_CMD_SORT_LEN,        NULL      },
        { MP_ACT_SORT_ARTIST,    0,   MP_STR_CMD_SORT_ARTIST,     NULL      },
        { MP_ACT_SORT_ALBUM,     0,   MP_STR_CMD_SORT_ALBUM,      NULL      },
        { MP_ACT_SORT_TITLE,     0,   MP_STR_CMD_SORT_TITLE,      NULL      },
        { MP_ACT_SORT_GENRE,     0,   MP_STR_CMD_SORT_GENRE,      NULL      },
        { MP_ACT_SORT_YEAR,      0,   MP_STR_CMD_SORT_YEAR,       NULL      },
        { MP_ACT_OPEN_SOUNDFONTS, 0,  MP_STR_CMD_OPEN_SOUNDFONTS, NULL      },
        { MP_ACT_ADD_SOUNDFONT,   0,  MP_STR_CMD_ADD_SOUNDFONT,   NULL      },
        { MP_ACT_OPEN_HELP,       0,  MP_STR_CMD_OPEN_HELP,       "F1 / ?"  },
        { MP_ACT_OPEN_OPTIONS,    0,  MP_STR_CMD_OPEN_OPTIONS,    NULL      },
        { MP_ACT_OPEN_UPDATER,   0,   MP_STR_CMD_OPEN_UPDATER,    NULL      },
    };
    const i32 total_cmds = (i32)(sizeof(CMDS) / sizeof(CMDS[0]));

    const char *theme_opts[UI_THEME_COUNT] = {
        mp_t(st, MP_STR_THEME_SLATE_DARK),
        mp_t(st, MP_STR_THEME_PAPER_LIGHT),
        mp_t(st, MP_STR_THEME_MIDNIGHT),
        mp_t(st, MP_STR_THEME_HIGH_CONTRAST),
    };
    const char *repeat_opts[3] = {
        mp_t(st, MP_STR_REPEAT_OFF),
        mp_t(st, MP_STR_REPEAT_ALL),
        mp_t(st, MP_STR_REPEAT_ONE),
    };
    const char *profile_opts[MP_PROFILE_COUNT] = {
        mp_t(st, MP_STR_PROF_MINIMAL),
        mp_t(st, MP_STR_PROF_ARTIST),
        mp_t(st, MP_STR_PROF_ALBUM),
        mp_t(st, MP_STR_PROF_FULL),
    };

    enum {
        MP_PAL_SET_VOLUME   = 1001,
        MP_PAL_SET_MUTE     = 1002,
        MP_PAL_SET_SHUFFLE  = 1003,
        MP_PAL_SET_NORM     = 1004,
        MP_PAL_SET_AUTOPLAY = 1005,
        MP_PAL_SET_REPEAT   = 1006,
        MP_PAL_SET_THEME    = 1007,
        MP_PAL_SET_FONT     = 1008,
        MP_PAL_SET_PROFILE  = 1009,
        MP_PAL_SET_LANG     = 1010,
        MP_PAL_SET_SEEK_BTNS = 1011,
    };

    if (st->modal_focus_req) {
        ui_focus(app, NULL);
        st->modal_focus_req = 0;
    }

    char hints[48][24];
    UIPaletteItem items[48];
    i32 n = 0;

    for (i32 i = 0; i < total_cmds && n < 48; ++i) {
        MemoryZero(&items[n], sizeof(items[n]));
        if (CMDS[i].action == MP_ACT_OPEN_SOUNDFONTS) {
            const char *gname = v->sf_global_resolved_name[0] ? v->sf_global_resolved_name : "OPL3 FM";
            mp_copy_utf8_trunc(gname, hints[i], sizeof(hints[i]));
        } else if (CMDS[i].extra_hint && CMDS[i].extra_hint[0]) {
            mp_copy_utf8_trunc(CMDS[i].extra_hint, hints[i], sizeof(hints[i]));
        } else {
            mp_format_shortcut(CMDS[i].action, hints[i], (i32)sizeof(hints[i]));
        }
        items[n].label = mp_t(st, CMDS[i].label_id);
        items[n].hint = hints[i][0] ? hints[i] : NULL;
        items[n].id = i;
        items[n].kind = (u8)UI_PAL_ACTION;
        n++;
    }

    /* Real inline setting & config widgets inside the Command Palette! */
    i32 prof_val = Clamp(0, st->col_profile_idx, MP_PROFILE_COUNT - 1);
    i32 prof_prev = prof_val;

    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_VOLUME);
        items[n].category = mp_t(st, MP_STR_CAT_AUDIO);
        items[n].id = MP_PAL_SET_VOLUME;
        items[n].kind = (u8)UI_PAL_SLIDER;
        items[n].float_val = &st->volume;
        items[n].float_min = 0.0f;
        items[n].float_max = 1.0f;
        items[n].float_step = 0.05f;
        items[n].float_scale = 100.0f;
        items[n].float_fmt = "%.0f%%";
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_MUTE);
        items[n].category = mp_t(st, MP_STR_CAT_AUDIO);
        items[n].id = MP_PAL_SET_MUTE;
        items[n].kind = (u8)UI_PAL_TOGGLE;
        items[n].bool_val = &st->muted;
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_SHUFFLE);
        items[n].category = mp_t(st, MP_STR_CAT_PLAYBACK);
        items[n].id = MP_PAL_SET_SHUFFLE;
        items[n].kind = (u8)UI_PAL_TOGGLE;
        items[n].bool_val = &st->shuffle;
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_REPEAT);
        items[n].category = mp_t(st, MP_STR_CAT_PLAYBACK);
        items[n].id = MP_PAL_SET_REPEAT;
        items[n].kind = (u8)UI_PAL_DROPDOWN;
        items[n].enum_val = &st->loop_mode;
        items[n].enum_options = repeat_opts;
        items[n].enum_count = 3;
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_NORM);
        items[n].category = mp_t(st, MP_STR_CAT_AUDIO);
        items[n].id = MP_PAL_SET_NORM;
        items[n].kind = (u8)UI_PAL_TOGGLE;
        items[n].bool_val = &st->normalize;
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_AUTOPLAY);
        items[n].category = mp_t(st, MP_STR_CAT_PLAYBACK);
        items[n].id = MP_PAL_SET_AUTOPLAY;
        items[n].kind = (u8)UI_PAL_TOGGLE;
        items[n].bool_val = &st->autoplay_on_launch;
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_SEEK_BTNS);
        items[n].category = mp_t(st, MP_STR_CAT_PLAYBACK);
        items[n].id = MP_PAL_SET_SEEK_BTNS;
        items[n].kind = (u8)UI_PAL_TOGGLE;
        items[n].bool_val = &st->show_seek_btns;
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_THEME);
        items[n].category = mp_t(st, MP_STR_CAT_APPEARANCE);
        items[n].id = MP_PAL_SET_THEME;
        items[n].kind = (u8)UI_PAL_DROPDOWN;
        items[n].enum_val = &st->theme_idx;
        items[n].enum_preview = &st->theme_preview;
        items[n].enum_options = theme_opts;
        items[n].enum_count = UI_THEME_COUNT;
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_FONT);
        items[n].category = mp_t(st, MP_STR_CAT_APPEARANCE);
        items[n].id = MP_PAL_SET_FONT;
        items[n].kind = (u8)UI_PAL_DROPDOWN;
        items[n].enum_val = &st->font_idx;
        items[n].enum_preview = &st->font_preview_idx;
        items[n].enum_options = MP_FONT_LABELS;
        items[n].enum_count = MP_FONT_COUNT;
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_LANG);
        items[n].category = mp_t(st, MP_STR_CAT_APPEARANCE);
        items[n].id = MP_PAL_SET_LANG;
        items[n].kind = (u8)UI_PAL_DROPDOWN;
        items[n].enum_val = &st->lang_idx;
        items[n].enum_preview = &st->lang_preview_idx;
        items[n].enum_options = mp_i18n_names();
        items[n].enum_count = mp_i18n_count();
        n++;
    }
    if (n < 48) {
        MemoryZero(&items[n], sizeof(items[n]));
        items[n].label = mp_t(st, MP_STR_SET_PROFILE);
        items[n].category = mp_t(st, MP_STR_CAT_COLUMNS);
        items[n].id = MP_PAL_SET_PROFILE;
        items[n].kind = (u8)UI_PAL_DROPDOWN;
        items[n].enum_val = &prof_val;
        items[n].enum_preview = &prof_prev;
        items[n].enum_options = profile_opts;
        items[n].enum_count = MP_PROFILE_COUNT;
        n++;
    }

    UIPaletteConfig pcfg;
    MemoryZero(&pcfg, sizeof(pcfg));
    pcfg.title = mp_t(st, MP_STR_PAL_TITLE);
    pcfg.width_px = 580.0f;
    pcfg.max_height_px = 428.0f;
    pcfg.light_scrim = 1;
    pcfg.tip_hist_back = mp_t(st, MP_STR_PAL_TIP_HIST_BACK);
    pcfg.tip_hist_fwd = mp_t(st, MP_STR_PAL_TIP_HIST_FWD);
    pcfg.empty_label = mp_t(st, MP_STR_PAL_EMPTY);
    pcfg.no_match_label = mp_t(st, MP_STR_PAL_NO_MATCH);

    b32 pal_open = 1;
    ui_push_font_px(app, 14.0f);
    UIPaletteResult pres = ui_command_palette_ex(app, "mp_m_pal", &pal_open,
                                                 st->palette_query, (i32)sizeof(st->palette_query),
                                                 &st->modal_choice, items, n, &pcfg);
    ui_pop_font_px(app);

    if (st->modal == MODAL_PALETTE && ui_dropdown_is_open(app) && prof_prev != prof_val) {
        st->col_profile_preview = Clamp(0, prof_prev, MP_PROFILE_COUNT - 1);
    } else if (st->col_profile_preview != st->col_profile_idx && !st->col_menu_open) {
        st->col_profile_preview = st->col_profile_idx;
    }

    /* Apply inline setting changes immediately. */
    if (pres.changed_id == MP_PAL_SET_VOLUME || pres.changed_id == MP_PAL_SET_MUTE) {
        st->last_volume = st->volume;
        st->last_muted = st->muted;
        if (m && m->set_volume) m->set_volume(st->volume, st->muted);
    } else if (pres.changed_id == MP_PAL_SET_SHUFFLE) {
        st->last_shuffle = st->shuffle;
        if (m && m->set_shuffle) m->set_shuffle(st->shuffle);
    } else if (pres.changed_id == MP_PAL_SET_REPEAT) {
        st->last_loop_mode = st->loop_mode;
        if (m && m->set_loop) m->set_loop((u32)st->loop_mode);
    } else if (pres.changed_id == MP_PAL_SET_NORM) {
        st->last_normalize = st->normalize;
        if (m && m->set_normalize) m->set_normalize(st->normalize);
    } else if (pres.changed_id == MP_PAL_SET_AUTOPLAY) {
        st->last_autoplay_on_launch = st->autoplay_on_launch;
        if (m && m->set_autoplay) m->set_autoplay(st->autoplay_on_launch);
    } else if (pres.changed_id == MP_PAL_SET_SEEK_BTNS) {
        st->last_show_seek_btns = st->show_seek_btns;
        if (m && m->set_show_seek_btns) m->set_show_seek_btns(st->show_seek_btns);
    } else if (pres.changed_id == MP_PAL_SET_THEME) {
        st->theme_last = st->theme_idx;
        st->theme_preview = st->theme_idx;
        ui_set_theme_preset((UIThemeId)st->theme_idx);
        if (m && m->set_theme_id) m->set_theme_id(st->theme_idx);
    } else if (pres.changed_id == MP_PAL_SET_FONT) {
        st->last_font_idx = st->font_idx;
        st->font_preview_idx = st->font_idx;
        if (m && m->set_font_px) m->set_font_px(MP_FONT_SIZES[Clamp(0, st->font_idx, MP_FONT_COUNT - 1)]);
    } else if (pres.changed_id == MP_PAL_SET_LANG) {
        i32 next_lang = Clamp(0, st->lang_idx, mp_i18n_count() - 1);
        st->lang_idx = next_lang;
        st->last_lang_idx = next_lang;
        st->lang_preview_idx = next_lang;
        if (m && m->set_lang) m->set_lang(mp_i18n_code(next_lang));
    } else if (pres.changed_id == MP_PAL_SET_PROFILE) {
        mp_dispatch_action(app, st, m, v, MP_ACT_COL_PROFILE, prof_val, env);
    }

    if (!pal_open) {
        mp_dismiss_menus_and_previews(st);
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
    }
    if (pres.triggered_id >= 0 && pres.triggered_id < total_cmds) {
        mp_dismiss_menus_and_previews(st);
        st->modal = MODAL_NONE;
        ui_focus(app, NULL);
        mp_dispatch_action(app, st, m, v, CMDS[pres.triggered_id].action, CMDS[pres.triggered_id].arg, env);
    }
    return pres.animating;
}
