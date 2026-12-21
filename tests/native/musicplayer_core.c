#include "mp_harness.h"
#include "mp_fixtures.h"

static i32 iabs32(i32 v) {
    return v < 0 ? -v : v;
}

static const char *lstrip_arrow(const char *s) {
    for (;;) {
        if (s[0] == ' ') {
            s++;
        } else if ((u8)s[0] == 0xE2u && (u8)s[1] == 0x96u && (u8)s[2] == 0xB8u) {
            s += 3;
        } else {
            return s;
        }
    }
}

static void strip_paused(const char *raw, char *out, usize cap) {
    StrBuf sb = sb_from_buf(out, (u64)cap);
    usize skip = (usize)cstr_len("[Paused] ");
    const char *p = raw;
    while (*p) {
        if (cstr_starts_with(p, "[Paused] ")) {
            p += skip;
            continue;
        }
        sb_char(&sb, *p++);
    }
    if (cap > 0) out[sb.len < cap ? sb.len : cap - 1u] = '\0';
}

static b32 text_has_widget_label(MpWidgets *w, const char *key, const char *sub) {
    const MpWidget *widget = mp_widget(w, key);
    return widget && cstr_find(widget->label, sub) != NULL;
}

static b32 core_main_scene(const char *root) {
    char mdir[1024];
    char sdir[1024];
    char f_cjk[1024];
    char f_erng[1024];
    char f_cyr[1024];
    char f_tmp[1024];
    char f_pcm[1024];
    MP_CHECK(mp_pathf(mdir, sizeof(mdir), "%s/music_core", root));
    MP_CHECK(mp_pathf(sdir, sizeof(sdir), "%s/state_core", root));
    MP_CHECK(mp_pathf(f_erng, sizeof(f_erng), "%s/alpha_track.wav", mdir));
    MP_CHECK(mp_pathf(f_cyr, sizeof(f_cyr), "%s/Кириллица_трек.wav", mdir));
    MP_CHECK(mp_pathf(f_cjk, sizeof(f_cjk), "%s/日本語曲.wav", mdir));
    MP_CHECK(mp_pathf(f_pcm, sizeof(f_pcm), "%s/sub/raw_clip.pcm", mdir));
    MP_CHECK(mp_fx_write_wav(f_erng, 3.0, 261.6));
    MP_CHECK(mp_fx_write_wav(f_cyr, 5.0, 329.6));
    MP_CHECK(mp_fx_write_wav(f_cjk, 4.0, 440.0));
    MP_CHECK(mp_fx_write_pcm(f_pcm, 2.0, 523.2, 48000u, 0.0, 0.0));
    i64 base_t = 1700000000;
    MP_CHECK(mp_file_set_mtime(f_erng, base_t + 100, 0));
    MP_CHECK(mp_file_set_mtime(f_pcm, base_t + 200, 0));
    MP_CHECK(mp_file_set_mtime(f_cyr, base_t + 300, 0));
    MP_CHECK(mp_file_set_mtime(f_cjk, base_t + 400, 0));

    MpEnv env;
    mp_env_init(&env, root, mdir, sdir);
    MpSession s;
    MP_CHECK(mp_start(&s, &env));
    MpWidgets w;
    MP_CHECK(mp_wait_scan(&s, 4));
    MP_CHECK(mp_audit_ok(&s));
    MP_CHECK(!mp_texts_has(&s, "No track playing"));
    MP_CHECK(!mp_texts_has(&s, "Shift+Drag"));
    MP_CHECK(!mp_texts_has_exact(&s, "0.85"));
    MP_CHECK(!mp_texts_has_exact(&s, "85%"));
    MP_CHECK(!mp_texts_has_exact(&s, " 85%"));
    MP_CHECK(!mp_texts_has_exact(&s, "Vol"));
    MP_CHECK(!mp_texts_has_exact(&s, "Load"));
    MP_CHECK(!mp_texts_has_exact(&s, "#"));
    MP_CHECK(mp_texts_has(&s, "00:00 / 00:00"));
    MP_CHECK(mp_widgets(&s, &w));
    MP_CHECK(mp_widget(&w, "mp_rescan") == NULL);
    const MpWidget *wf = mp_widget(&w, "mp_filter");
    MP_CHECK(wf && wf->y >= 5 && wf->y <= 14);
    const MpWidget *of = mp_widget(&w, "mp_open_folder");
    const MpWidget *cb = mp_widget(&w, "mp_cmd_btn");
    MP_CHECK(of && of->y > 740 && cb && cb->y > 740);
    MP_CHECK(mp_widget(&w, "mp_sort_tag_name") != NULL);
    MP_CHECK(mp_widget(&w, "mp_sort_date") == NULL);
    MP_CHECK(mp_widget(&w, "mp_sort_len") == NULL);
    MP_CHECK(mp_widget(&w, "mp_back5") == NULL && mp_widget(&w, "mp_fwd5") == NULL &&
             mp_widget(&w, "mp_norm") == NULL);
    MP_CHECK(mp_widget(&w, "mp_options_btn") != NULL && mp_widget(&w, "mp_ver_btn") != NULL);
    const MpWidget *lg0 = mp_widget(&w, "lg_0");
    const MpWidget *sn = mp_widget(&w, "mp_sort_tag_name");
    MP_CHECK(lg0 && sn && lg0->x > sn->x);
    b32 all_names = 1;
    for (i32 pass = 0; pass < 4; pass++) {
        const char *want = pass == 0 ? "日本語曲.wav" : pass == 1 ? "Кириллица_трек.wav" :
                           pass == 2 ? "raw_clip.pcm" : "alpha_track.wav";
        b32 found = 0;
        MpWidgets wl;
        MP_CHECK(mp_widgets(&s, &wl));
        for (i32 i = 0; i < 4; i++) {
            char key[32];
            cstr_fmt(key, sizeof(key), "ln_%d", i);
            const MpWidget *row = mp_widget(&wl, key);
            if (row && cstr_find(row->label, want)) found = 1;
        }
        if (!found) all_names = 0;
    }
    MP_CHECK(all_names);

    /* Step 2: column menu, sorting, modified toggle, resize + undo. */
    MP_CHECK(mp_widgets(&s, &w));
    const MpWidget *nm_w = mp_widget(&w, "mp_sort_tag_name");
    MP_CHECK(nm_w != NULL);
    i32 nm_cx = nm_w->cx;
    i32 nm_cy = nm_w->cy;
    MP_CHECK(mp_rclick_at(&s, nm_cx, nm_cy));
    MP_CHECK(mp_step(&s, 2));
    const char *cbs[] = {"mp_cm_filename", "mp_cm_len", "mp_cm_date", "mp_cm_tag_name"};
    for (i32 i = 0; i < 4; i++) {
        MP_CHECK(mp_click_widget(&s, cbs[i]));
        MP_CHECK(mp_step(&s, 1));
    }
    MP_CHECK(mp_key(&s, "esc"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_click_widget(&s, "mp_sort_filename"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_widget_label_has(&s, "mp_sort_filename", "Filename"));
    MP_CHECK(mp_widgets(&s, &w));
    MP_CHECK(text_has_widget_label(&w, "ln_0", "alpha_track.wav"));
    MP_CHECK(mp_click_widget(&s, "mp_sort_len"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_widgets(&s, &w));
    MP_CHECK(text_has_widget_label(&w, "ln_0", "Кириллица_трек.wav"));
    const MpWidget *dt_w = mp_widget(&w, "mp_sort_date");
    MP_CHECK(dt_w != NULL);
    i32 dt_cx = dt_w->cx;
    i32 dt_cy = dt_w->cy;
    MP_CHECK(mp_rclick_at(&s, dt_cx, dt_cy));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_widget_exists(&s, "mp_cm_dmode"));
    MP_CHECK(mp_click_widget(&s, "mp_cm_dmode"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_key(&s, "esc"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_click_widget(&s, "mp_sort_date"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_widgets(&s, &w));
    MP_CHECK(text_has_widget_label(&w, "mp_sort_date", "Modified"));
    MP_CHECK(text_has_widget_label(&w, "ln_0", "日本語曲.wav"));
    const MpWidget *lenw = mp_widget(&w, "mp_sort_len");
    MP_CHECK(lenw != NULL);
    i32 col_before = lenw->w;
    i32 div_x = lenw->x - 3;
    i32 div_y = lenw->cy;
    MP_CHECK(mp_mousedown(&s, div_x, div_y));
    MP_CHECK(mp_step(&s, 1));
    MP_CHECK(mp_move(&s, div_x - 30, div_y));
    MP_CHECK(mp_step(&s, 1));
    MP_CHECK(mp_mouseup(&s, div_x - 30, div_y));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_widgets(&s, &w));
    MP_CHECK(mp_widget(&w, "mp_sort_len") && mp_widget(&w, "mp_sort_len")->w > col_before + 20);
    mp_ctrl_key(&s, "z");
    MP_CHECK(mp_widgets(&s, &w));
    MP_CHECK(mp_widget(&w, "mp_sort_len") &&
             iabs32(mp_widget(&w, "mp_sort_len")->w - col_before) <= 1);
    const MpWidget *fnw = mp_widget(&w, "mp_sort_filename");
    const MpWidget *lw2 = mp_widget(&w, "mp_sort_len");
    const MpWidget *dt2 = mp_widget(&w, "mp_sort_date");
    MP_CHECK(fnw && lw2 && dt2);
    i32 name_w_before = fnw->w;
    i32 len_before = lw2->w;
    i32 date_before = dt2->w;
    i32 dd_x = dt2->x - 3;
    i32 dd_y = dt2->cy;
    MP_CHECK(mp_mousedown(&s, dd_x, dd_y));
    MP_CHECK(mp_step(&s, 1));
    MP_CHECK(mp_move(&s, dd_x + 20, dd_y));
    MP_CHECK(mp_step(&s, 1));
    MP_CHECK(mp_mouseup(&s, dd_x + 20, dd_y));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_widgets(&s, &w));
    MP_CHECK(mp_widget(&w, "mp_sort_filename") &&
             iabs32(mp_widget(&w, "mp_sort_filename")->w - name_w_before) <= 1);
    MP_CHECK(mp_widget(&w, "mp_sort_date") && mp_widget(&w, "mp_sort_date")->w < date_before - 15);
    MP_CHECK(mp_widget(&w, "mp_sort_len") && mp_widget(&w, "mp_sort_len")->w > len_before + 15);
    mp_ctrl_key(&s, "z");
    MP_CHECK(mp_widgets(&s, &w));
    MP_CHECK(mp_widget(&w, "mp_sort_date") &&
             iabs32(mp_widget(&w, "mp_sort_date")->w - date_before) <= 1);

    /* Step 3: single-click play from library. */
    MP_CHECK(mp_widgets(&s, &w));
    MP_CHECK(!mp_state_get(&s, "lib_selected", f_tmp, sizeof(f_tmp)));
    const MpWidget *r0 = mp_widget(&w, "ln_0");
    MP_CHECK(r0 != NULL);
    MP_CHECK(mp_click_at(&s, r0->cx, r0->cy));
    MP_CHECK(mp_step(&s, 3));
    MP_CHECK(mp_texts_has(&s, "LIBRARY"));
    MP_CHECK(mp_texts_has_all(&s, "\xE2\x96\xB8", "日本語曲.wav"));
    MP_CHECK(mp_state_contains(&s, "title_buf", "Music Player"));
    MP_CHECK(mp_state_contains(&s, "title_buf", "日本語曲.wav"));

    /* Step 4: paint gutter, remove gutter, shift-click, clear, unified undo/redo. */
    MP_CHECK(mp_widgets(&s, &w));
    const MpWidget *g0 = mp_widget(&w, "lg_0");
    const MpWidget *g1 = mp_widget(&w, "lg_1");
    const MpWidget *g2 = mp_widget(&w, "lg_2");
    MP_CHECK(g0 && g1 && g2);
    i32 g0x = g0->cx;
    i32 g0y = g0->cy;
    i32 g1x = g1->cx;
    i32 g1y = g1->cy;
    i32 g2x = g2->cx;
    i32 g2y = g2->cy;
    MP_CHECK(mp_mousedown(&s, g0x, g0y));
    MP_CHECK(mp_step(&s, 1));
    MP_CHECK(mp_move(&s, g1x, g1y));
    MP_CHECK(mp_step(&s, 1));
    MP_CHECK(mp_move(&s, g2x, g2y));
    MP_CHECK(mp_step(&s, 1));
    MP_CHECK(mp_mouseup(&s, g2x, g2y));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_texts_has_all(&s, "Playlist (3 ", "00:11"));
    mp_ctrl_key(&s, "z");
    MP_CHECK(mp_texts_has(&s, "Playlist (0 "));
    mp_ctrl_key(&s, "y");
    MP_CHECK(mp_texts_has_all(&s, "Playlist (3 ", "00:11"));
    MP_CHECK(mp_widgets(&s, &w));
    const MpWidget *px0 = mp_widget(&w, "px_0");
    const MpWidget *pn0 = mp_widget(&w, "pn_0");
    const MpWidget *px1 = mp_widget(&w, "px_1");
    MP_CHECK(px0 && pn0 && px1 && px0->x < pn0->x);
    i32 px0x = px0->cx;
    i32 px0y = px0->cy;
    i32 px1x = px1->cx;
    i32 px1y = px1->cy;
    MP_CHECK(mp_mousedown(&s, px0x, px0y));
    MP_CHECK(mp_step(&s, 1));
    MP_CHECK(mp_move(&s, px1x, px1y));
    MP_CHECK(mp_step(&s, 1));
    MP_CHECK(mp_mouseup(&s, px1x, px1y));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_texts_has(&s, "Playlist (1 "));
    mp_ctrl_key(&s, "z");
    MP_CHECK(mp_texts_has_all(&s, "Playlist (3 ", "00:11"));
    MP_CHECK(mp_widgets(&s, &w));
    const MpWidget *r3 = mp_widget(&w, "ln_3");
    MP_CHECK(r3 != NULL);
    i32 r3x = r3->cx;
    i32 r3y = r3->cy;
    mp_shift_click(&s, r3x, r3y);
    MP_CHECK(mp_texts_has_all(&s, "Playlist (4 ", "00:14"));
    MP_CHECK(mp_widgets(&s, &w));
    const MpWidget *p3 = mp_widget(&w, "pn_3");
    MP_CHECK(p3 != NULL);
    i32 p3x = p3->cx;
    i32 p3y = p3->cy;
    mp_shift_click(&s, p3x, p3y);
    MP_CHECK(mp_texts_has_all(&s, "Playlist (3 ", "00:11"));
    mp_ctrl_key(&s, "z");
    MP_CHECK(mp_texts_has_all(&s, "Playlist (4 ", "00:14"));
    mp_ctrl_key(&s, "z");
    MP_CHECK(mp_texts_has_all(&s, "Playlist (3 ", "00:11"));
    MP_CHECK(mp_click_widget(&s, "mp_pl_clr"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_texts_has(&s, "Playlist (0 "));
    mp_ctrl_key(&s, "z");
    MP_CHECK(mp_texts_has(&s, "Playlist (3 "));

    /* Step 5: playlist playback indicator + split shift. */
    MP_CHECK(mp_widgets(&s, &w));
    const MpWidget *p0 = mp_widget(&w, "pn_0");
    MP_CHECK(p0 != NULL);
    MP_CHECK(mp_click_at(&s, p0->cx, p0->cy));
    MP_CHECK(mp_step(&s, 3));
    MP_CHECK(mp_texts_has(&s, "PLAYLIST"));
    MP_CHECK(mp_state_f64(&s, "split_ratio") < 0.50);

    /* Step 6: scrubber, crop pins, popover, wheel, clear crop + undo. */
    MP_CHECK(mp_click_widget(&s, "mp_play"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_widgets(&s, &w));
    MP_CHECK(mp_widget(&w, "mp_crop_in") == NULL && mp_widget(&w, "mp_crop_out") == NULL);
    i32 time_tx = 0;
    MP_CHECK(mp_texts_x(&s, " / ", &time_tx));
    i32 s_x = 5 + 3;
    i32 s_w = (time_tx - 12) - s_x;
    i32 bar_x = s_x + 10;
    i32 bar_w = s_w - 20;
    MP_CHECK(mp_widgets(&s, &w));
    const MpWidget *cc = mp_widget(&w, "mp_crop_clr");
    MP_CHECK(cc != NULL);
    i32 scrub_y_top = cc->y - 5;
    i32 rail_y = scrub_y_top + 8;
    i32 pin_y = scrub_y_top + 23;
    i32 pin1 = bar_x + (i32)((f64)bar_w * 0.25);
    i32 bar_end = bar_x + bar_w;
    i32 pin2 = bar_x + (i32)((f64)bar_w * 0.75);
    MP_CHECK(mp_mousedown(&s, bar_x, pin_y));
    MP_CHECK(mp_step(&s, 1));
    MP_CHECK(mp_move(&s, pin1, pin_y));
    MP_CHECK(mp_step(&s, 1));
    MP_CHECK(mp_mouseup(&s, pin1, pin_y));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_mousedown(&s, bar_end, pin_y));
    MP_CHECK(mp_step(&s, 1));
    MP_CHECK(mp_move(&s, pin2, pin_y));
    MP_CHECK(mp_step(&s, 1));
    MP_CHECK(mp_mouseup(&s, pin2, pin_y));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(!mp_widget_disabled(&s, "mp_crop_clr"));
    MP_CHECK(!mp_widget_label_has(&s, "pn_0", "[trim]"));
    MP_CHECK(mp_texts_has_all(&s, "Playlist (3 ", "00:09"));
    i32 rail_x = bar_x + (i32)((f64)bar_w * 0.50);
    MP_CHECK(mp_click_at(&s, rail_x, rail_y));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_texts_has(&s, "00:01 / 00:02"));
    MP_CHECK(mp_move(&s, pin1, pin_y));
    MP_CHECK(mp_step(&s, 3));
    MP_CHECK(mp_texts_has_prefix_and(&s, "In ", "Out "));
    MP_CHECK(mp_audit_ok(&s));
    MP_CHECK(mp_mousedown(&s, rail_x, rail_y));
    MP_CHECK(mp_step(&s, 3));
    MP_CHECK(mp_state_eq(&s, "drag_mode", "5"));
    MP_CHECK(mp_texts_has_all(&s, "(", "\xE2\x80\x93"));
    MP_CHECK(mp_audit_ok(&s));
    MP_CHECK(mp_mouseup(&s, rail_x, rail_y));
    MP_CHECK(mp_step(&s, 3));
    MP_CHECK(mp_state_eq(&s, "drag_mode", "0"));
    MP_CHECK(mp_state_eq(&s, "scrub_was_playing", "0"));
    MP_CHECK(mp_move(&s, rail_x, rail_y));
    MP_CHECK(mp_step(&s, 1));
    MP_CHECK(mp_scroll(&s, 0, -1));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_texts_has(&s, "00:00 / 00:02"));
    MP_CHECK(mp_widgets(&s, &w));
    const MpWidget *volw = mp_widget(&w, "mp_vol");
    MP_CHECK(volw != NULL);
    f64 vol_before = mp_state_f64(&s, "volume");
    MP_CHECK(mp_move(&s, volw->cx, volw->cy));
    MP_CHECK(mp_step(&s, 1));
    MP_CHECK(mp_scroll(&s, 0, -2));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_f64(&s, "volume") < vol_before - 0.05);
    mp_ctrl_key(&s, "z");
    MP_CHECK(iabs32((i32)((mp_state_f64(&s, "volume") - vol_before) * 1000.0)) < 10);
    MP_CHECK(mp_click_widget(&s, "mp_crop_clr"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_widget_disabled(&s, "mp_crop_clr"));
    MP_CHECK(mp_texts_has_all(&s, "Playlist (3 ", "00:11"));
    mp_ctrl_key(&s, "z");
    MP_CHECK(!mp_widget_disabled(&s, "mp_crop_clr"));
    MP_CHECK(mp_texts_has_all(&s, "Playlist (3 ", "00:09"));

    /* Step 7: loop & no-repeat shuffle. */
    MP_CHECK(mp_widgets(&s, &w));
    char before_labels[3][256];
    for (i32 i = 0; i < 3; i++) {
        char key[16];
        cstr_fmt(key, sizeof(key), "pn_%d", i);
        const MpWidget *row = mp_widget(&w, key);
        MP_CHECK(row != NULL);
        s8_copy_z(s8_from_cstr(lstrip_arrow(row->label)), before_labels[i], sizeof(before_labels[i]));
    }
    MP_CHECK(mp_click_widget(&s, "mp_loop"));
    MP_CHECK(mp_click_widget(&s, "mp_shuffle"));
    MP_CHECK(mp_step(&s, 2));
    char seq[3][256];
    char raw_tb[512];
    char tb[512];
    MP_CHECK(mp_state_get(&s, "title_buf", raw_tb, sizeof(raw_tb)));
    strip_paused(raw_tb, seq[0], sizeof(seq[0]));
    for (i32 i = 1; i < 3; i++) {
        MP_CHECK(mp_key(&s, "media_next"));
        MP_CHECK(mp_step(&s, 2));
        MP_CHECK(mp_state_get(&s, "title_buf", raw_tb, sizeof(raw_tb)));
        strip_paused(raw_tb, seq[i], sizeof(seq[i]));
    }
    MP_CHECK(!cstr_eq(seq[0], seq[1]) && !cstr_eq(seq[0], seq[2]) && !cstr_eq(seq[1], seq[2]));
    MP_CHECK(mp_key(&s, "media_play"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_contains(&s, "title_buf", "[Paused]"));
    MP_CHECK(mp_key(&s, "media_prev"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_get(&s, "title_buf", raw_tb, sizeof(raw_tb)));
    strip_paused(raw_tb, tb, sizeof(tb));
    MP_CHECK(cstr_eq(tb, seq[1]));
    MP_CHECK(mp_key(&s, "media_prev"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_get(&s, "title_buf", raw_tb, sizeof(raw_tb)));
    strip_paused(raw_tb, tb, sizeof(tb));
    MP_CHECK(cstr_eq(tb, seq[0]));
    MP_CHECK(mp_widgets(&s, &w));
    for (i32 i = 0; i < 3; i++) {
        char key[16];
        cstr_fmt(key, sizeof(key), "pn_%d", i);
        const MpWidget *row = mp_widget(&w, key);
        MP_CHECK(row && cstr_eq(lstrip_arrow(row->label), before_labels[i]));
    }
    MP_CHECK(mp_widgets(&s, &w));
    char lib_before[4][256];
    for (i32 i = 0; i < 4; i++) {
        char key[16];
        cstr_fmt(key, sizeof(key), "ln_%d", i);
        const MpWidget *row = mp_widget(&w, key);
        MP_CHECK(row != NULL);
        s8_copy_z(s8_from_cstr(lstrip_arrow(row->label)), lib_before[i], sizeof(lib_before[i]));
    }
    const MpWidget *lr0 = mp_widget(&w, "ln_0");
    MP_CHECK(lr0 != NULL);
    MP_CHECK(mp_click_at(&s, lr0->cx, lr0->cy));
    MP_CHECK(mp_step(&s, 2));
    char lib_seq[4][256];
    MP_CHECK(mp_state_get(&s, "title_buf", raw_tb, sizeof(raw_tb)));
    strip_paused(raw_tb, lib_seq[0], sizeof(lib_seq[0]));
    for (i32 i = 1; i < 4; i++) {
        MP_CHECK(mp_key(&s, "media_next"));
        MP_CHECK(mp_step(&s, 2));
        MP_CHECK(mp_state_get(&s, "title_buf", raw_tb, sizeof(raw_tb)));
        strip_paused(raw_tb, lib_seq[i], sizeof(lib_seq[i]));
    }
    for (i32 i = 0; i < 4; i++) {
        for (i32 j = i + 1; j < 4; j++) {
            MP_CHECK(!cstr_eq(lib_seq[i], lib_seq[j]));
        }
    }
    for (i32 i = 2; i >= 0; i--) {
        MP_CHECK(mp_key(&s, "media_prev"));
        MP_CHECK(mp_step(&s, 2));
        MP_CHECK(mp_state_get(&s, "title_buf", raw_tb, sizeof(raw_tb)));
        strip_paused(raw_tb, tb, sizeof(tb));
        MP_CHECK(cstr_eq(tb, lib_seq[i]));
    }
    MP_CHECK(mp_widgets(&s, &w));
    for (i32 i = 0; i < 4; i++) {
        char key[16];
        cstr_fmt(key, sizeof(key), "ln_%d", i);
        const MpWidget *row = mp_widget(&w, key);
        MP_CHECK(row && cstr_eq(lstrip_arrow(row->label), lib_before[i]));
    }

    /* Step 8: filter focus hotkey safety. */
    i32 shuf_before = mp_state_i32(&s, "shuffle");
    i32 mute_before = mp_state_i32(&s, "muted");
    MP_CHECK(mp_click_widget(&s, "mp_filter"));
    MP_CHECK(mp_step(&s, 1));
    MP_CHECK(mp_key(&s, "s"));
    MP_CHECK(mp_input_text(&s, "alpha"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_i32(&s, "shuffle") == shuf_before);
    MP_CHECK(mp_state_i32(&s, "muted") == mute_before);
    MP_CHECK(mp_texts_has(&s, "Music (1 / 4"));
    MP_CHECK(mp_click_widget(&s, "mp_flt_clr"));
    MP_CHECK(mp_step(&s, 2));

    /* Step 9: palette/folder modal dismissal, folder navigation, drop, palette interactions. */
    MP_CHECK(mp_click_widget(&s, "mp_cmd_btn"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_eq(&s, "modal", "2"));
    MP_CHECK(mp_click_at(&s, 10, 10));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_eq(&s, "modal", "0"));
    MP_CHECK(mp_click_widget(&s, "mp_open_folder"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_eq(&s, "modal", "1"));
    MP_CHECK(mp_click_at(&s, 10, 10));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_eq(&s, "modal", "0"));
    mp_ctrl_key(&s, "p");
    MP_CHECK(mp_audit_ok(&s));
    MP_CHECK(mp_texts_has(&s, "Open Music Folder"));
    MP_CHECK(mp_key(&s, "enter"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_audit_ok(&s));
    MP_CHECK(mp_texts_has(&s, "Open Music Folder"));
    MP_CHECK(mp_widget_label_eq(&s, "mp_bdir_0", "sub"));
    MP_CHECK(mp_click_widget(&s, "mp_bdir_0"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_click_widget(&s, "mp_mf_open"));
    MP_CHECK(mp_wait_scan(&s, 1));
    MP_CHECK(mp_click_widget(&s, "mp_open_folder"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_click_widget(&s, "mp_mf_up"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_click_widget(&s, "mp_mf_open"));
    MP_CHECK(mp_wait_scan(&s, 4));
    MP_CHECK(mp_click_widget(&s, "mp_open_folder"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_eq(&s, "modal", "1"));
    mp_ctrl_key(&s, "a");
    MP_CHECK(mp_input_text(&s, "\"%s/sub\"", mdir));
    MP_CHECK(mp_step(&s, 3));
    MP_CHECK(mp_key(&s, "enter"));
    MP_CHECK(mp_wait_scan(&s, 1));
    MP_CHECK(mp_state_eq(&s, "modal", "0"));
    MP_CHECK(mp_click_widget(&s, "mp_open_folder"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_eq(&s, "modal", "1"));
    MP_CHECK_HAS(mp_cmd(&s, "input drop %s", mdir), "handled=1");
    MP_CHECK(mp_wait_scan(&s, 4));
    MP_CHECK(mp_state_eq(&s, "modal", "0"));
    mp_ctrl_key(&s, "p");
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_widget_exists(&s, "mp_m_pal__sb"));
    MP_CHECK(mp_widget_exists(&s, "mp_m_pal__r0") && mp_widget_exists(&s, "mp_m_pal__r1"));
    MP_CHECK(mp_audit_ok(&s));
    MP_CHECK(mp_widgets(&s, &w));
    const MpWidget *pr0 = mp_widget(&w, "mp_m_pal__r0");
    const MpWidget *pclose = mp_widget(&w, "mp_m_pal__close");
    MP_CHECK(pr0 && pclose);
    i32 hdr_x = pr0->x + 20;
    i32 hdr_y = pclose->cy;
    const MpWidget *pr2 = mp_widget(&w, "mp_m_pal__r2");
    MP_CHECK(pr2 != NULL);
    i32 pr2x = pr2->cx;
    i32 pr2y = pr2->cy;
    MP_CHECK(mp_click_at(&s, hdr_x, hdr_y));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_eq(&s, "modal", "2"));
    MP_CHECK(mp_move(&s, pr2x, pr2y));
    MP_CHECK(mp_step(&s, 1));
    MP_CHECK(mp_scroll(&s, 0, -3));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(!mp_widget_exists(&s, "mp_m_pal__r0"));
    MP_CHECK(mp_widgets(&s, &w));
    const MpWidget *sb = mp_widget(&w, "mp_m_pal__sb");
    MP_CHECK(sb != NULL);
    i32 sb_x = sb->cx;
    i32 sb_y = sb->y + sb->h - 8;
    MP_CHECK(mp_click_at(&s, sb_x, sb_y));
    MP_CHECK(mp_step(&s, 14));
    MP_CHECK(mp_widget_exists(&s, "mp_m_pal__dd1009") || mp_widget_row_exists(&s, "mp_m_pal__r3", NULL));
    MP_CHECK(mp_input_text(&s, "crop clear"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_texts_has(&s, "Clear Song Crop"));
    MP_CHECK(mp_widget_exists(&s, "mp_m_pal__r0"));
    MP_CHECK(mp_click_widget(&s, "mp_m_pal__r0"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_eq(&s, "modal", "0"));
    mp_ctrl_key(&s, "p");
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_widget_exists(&s, "mp_m_pal__hback"));
    MP_CHECK(mp_click_widget(&s, "mp_m_pal__hback"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_eq_unquoted(&s, "palette_query", "crop clear"));
    MP_CHECK(mp_click_widget(&s, "mp_m_pal__hfwd"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_eq_unquoted(&s, "palette_query", ""));
    MP_CHECK(mp_input_text(&s, "setting"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_widget_exists(&s, "mp_m_pal__sl1001"));
    MP_CHECK(mp_widget_exists(&s, "mp_m_pal__cb1003"));
    MP_CHECK(mp_widget_exists(&s, "mp_m_pal__dd1007"));
    i32 shuf_pal = mp_state_i32(&s, "shuffle");
    MP_CHECK(mp_click_widget(&s, "mp_m_pal__cb1003"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_eq(&s, "modal", "2"));
    MP_CHECK(mp_state_i32(&s, "shuffle") != shuf_pal);
    MP_CHECK(mp_click_widget(&s, "mp_m_pal__cb1003"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_key(&s, "esc"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_eq(&s, "modal", "0"));

    /* Step 9b: options modal toggles, font preview, undo/redo. */
    MP_CHECK(mp_click_widget(&s, "mp_options_btn"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_widget_exists(&s, "mp_opt_seek_btns") && mp_widget_exists(&s, "mp_opt_midi"));
    MP_CHECK(mp_click_widget(&s, "mp_opt_seek_btns"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_widget_exists(&s, "mp_back5") && mp_widget_exists(&s, "mp_fwd5"));
    mp_ctrl_key(&s, "z");
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(!mp_widget_exists(&s, "mp_back5") && !mp_widget_exists(&s, "mp_fwd5"));
    MP_CHECK(mp_click_widget(&s, "mp_font_dd"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_widgets(&s, &w));
    const MpWidget *opt22 = mp_widget(&w, "mp_font_dd:22 px");
    MP_CHECK(opt22 != NULL);
    i32 dd_h_before = opt22->h;
    i32 opt22x = opt22->cx;
    i32 opt22y = opt22->cy;
    MP_CHECK(mp_move(&s, opt22x, opt22y));
    MP_CHECK(mp_step(&s, 3));
    MP_CHECK(mp_state_eq(&s, "font_preview_idx", "8"));
    MP_CHECK(mp_state_eq(&s, "font_idx", "3"));
    MP_CHECK(mp_widgets(&s, &w));
    MP_CHECK(mp_widget(&w, "mp_font_dd:22 px") &&
             mp_widget(&w, "mp_font_dd:22 px")->h == dd_h_before);
    MP_CHECK(mp_audit_ok(&s));
    MP_CHECK(mp_key(&s, "esc"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_eq(&s, "font_preview_idx", "3"));
    MP_CHECK(mp_state_eq(&s, "font_idx", "3"));
    MP_CHECK(mp_click_widget(&s, "mp_font_dd"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_click_widget(&s, "mp_font_dd:18 px"));
    MP_CHECK(mp_step(&s, 3));
    MP_CHECK(mp_state_eq(&s, "font_idx", "6"));
    MP_CHECK(mp_audit_ok(&s));
    mp_ctrl_key(&s, "z");
    MP_CHECK(mp_state_eq(&s, "font_idx", "3"));
    mp_ctrl_key(&s, "y");
    MP_CHECK(mp_key(&s, "esc"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_eq(&s, "font_idx", "6"));
    MP_CHECK(mp_stop(&s));

    /* Persistence and rename resilience. */
    char state_file[1024];
    MP_CHECK(mp_pathf(state_file, sizeof(state_file), "%s/musicplayer/state.ini", sdir));
    MP_CHECK(os_file_exists(state_file));
    char no_fastc[1024];
    MP_CHECK(mp_pathf(no_fastc, sizeof(no_fastc), "%s/fastc/musicplayer.ini", sdir));
    MP_CHECK(!os_file_exists(no_fastc));
    char renamed_cjk[1024];
    MP_CHECK(mp_pathf(renamed_cjk, sizeof(renamed_cjk), "%s/リネーム後_renamed.wav", mdir));
    MP_CHECK(os_file_rename(f_cjk, renamed_cjk));
    MpSession s2;
    MP_CHECK(mp_start(&s2, &env));
    MP_CHECK(mp_wait_scan(&s2, 4));
    MP_CHECK(mp_widgets(&s2, &w));
    b32 renamed_in_pl = 0;
    for (i32 i = 0; i < 3; i++) {
        char key[16];
        cstr_fmt(key, sizeof(key), "pn_%d", i);
        const MpWidget *row = mp_widget(&w, key);
        if (row && cstr_find(row->label, "リネーム後_renamed.wav") &&
            !cstr_find(row->label, "[trim]")) renamed_in_pl = 1;
    }
    MP_CHECK(renamed_in_pl);
    MP_CHECK(mp_texts_has_all(&s2, "Playlist (3 ", "00:09"));
    MP_CHECK(mp_state_eq(&s2, "font_idx", "6"));
    MP_CHECK(mp_file_contains(state_file, "リネーム後_renamed.wav"));
    MP_CHECK(mp_stop(&s2));
    return 1;
}

static b32 core_autocrop_scene(const char *root) {
    char sil_dir[1024];
    char sil_state[1024];
    char padded[1024];
    MP_CHECK(mp_pathf(sil_dir, sizeof(sil_dir), "%s/sil_music", root));
    MP_CHECK(mp_pathf(sil_state, sizeof(sil_state), "%s/sil_state", root));
    MP_CHECK(os_dir_ensure(sil_dir));
    MP_CHECK(os_dir_ensure(sil_state));
    MP_CHECK(mp_pathf(padded, sizeof(padded), "%s/padded_intro_outro.wav", sil_dir));
    MP_CHECK(mp_fx_write_wav_padded(padded, 1.5, 2.0, 1.5, 440.0));
    MpEnv env_sil;
    mp_env_init(&env_sil, root, sil_dir, sil_state);
    MpSession s_auto;
    MpWidgets w;
    MP_CHECK(mp_start(&s_auto, &env_sil));
    MP_CHECK(mp_wait_scan(&s_auto, 1));
    MP_CHECK(mp_widgets(&s_auto, &w));
    const MpWidget *r0 = mp_widget(&w, "ln_0");
    MP_CHECK(r0 != NULL);
    MP_CHECK(mp_click_at(&s_auto, r0->cx, r0->cy));
    b32 auto_ok = 0;
    for (i32 i = 0; i < 30; i++) {
        MP_CHECK(mp_step(&s_auto, 2));
        MP_CHECK(mp_widgets(&s_auto, &w));
        const MpWidget *cc = mp_widget(&w, "mp_crop_clr");
        if (cc && !cc->disabled && mp_texts_has(&s_auto, "/ 00:03")) {
            auto_ok = 1;
            break;
        }
        os_sleep_ms(20);
    }
    MP_CHECK(auto_ok);
    MP_CHECK(mp_widgets(&s_auto, &w));
    const MpWidget *cc = mp_widget(&w, "mp_crop_clr");
    MP_CHECK(cc != NULL);
    MP_CHECK(mp_move(&s_auto, cc->cx, cc->cy));
    MP_CHECK(mp_step(&s_auto, 2));
    MP_CHECK(mp_texts_has_prefix_and(&s_auto, "In ", "Out "));
    MP_CHECK(!mp_texts_has(&s_auto, "(auto)"));
    MP_CHECK(!mp_texts_has(&s_auto, "drag [ ]"));
    MP_CHECK(mp_audit_ok(&s_auto));
    MP_CHECK(mp_click_widget(&s_auto, "mp_crop_clr"));
    MP_CHECK(mp_step(&s_auto, 3));
    MP_CHECK(mp_widget_disabled(&s_auto, "mp_crop_clr"));
    MP_CHECK(mp_texts_has(&s_auto, "/ 00:05"));
    MP_CHECK(mp_stop(&s_auto));

    MpSession s_auto2;
    MP_CHECK(mp_start(&s_auto2, &env_sil));
    MP_CHECK(mp_wait_scan(&s_auto2, 1));
    MP_CHECK(mp_widgets(&s_auto2, &w));
    const MpWidget *r2 = mp_widget(&w, "ln_0");
    MP_CHECK(r2 != NULL);
    MP_CHECK(mp_click_at(&s_auto2, r2->cx, r2->cy));
    for (i32 i = 0; i < 10; i++) {
        MP_CHECK(mp_step(&s_auto2, 2));
        os_sleep_ms(20);
    }
    MP_CHECK(mp_widget_disabled(&s_auto2, "mp_crop_clr"));
    MP_CHECK(mp_texts_has(&s_auto2, "/ 00:05"));
    mp_ctrl_key(&s_auto2, "p");
    MP_CHECK(mp_input_text(&s_auto2, "Auto-Crop"));
    MP_CHECK(mp_step(&s_auto2, 2));
    MP_CHECK(mp_key(&s_auto2, "enter"));
    b32 recrop_ok = 0;
    for (i32 i = 0; i < 25; i++) {
        MP_CHECK(mp_step(&s_auto2, 2));
        if (!mp_widget_disabled(&s_auto2, "mp_crop_clr") && mp_texts_has(&s_auto2, "/ 00:03")) {
            recrop_ok = 1;
            break;
        }
        os_sleep_ms(20);
    }
    MP_CHECK(recrop_ok);
    mp_ctrl_key(&s_auto2, "z");
    MP_CHECK(mp_step(&s_auto2, 2));
    MP_CHECK(mp_widget_disabled(&s_auto2, "mp_crop_clr"));
    MP_CHECK(mp_texts_has(&s_auto2, "/ 00:05"));
    MP_CHECK(mp_stop(&s_auto2));
    return 1;
}

static b32 core_resume_scene(const char *root) {
    char rp_dir[1024];
    char rp_state[1024];
    char f_alpha[1024];
    char f_beta[1024];
    char f_gamma[1024];
    char f_renamed[1024];
    MP_CHECK(mp_pathf(rp_dir, sizeof(rp_dir), "%s/resume_play_music", root));
    MP_CHECK(mp_pathf(rp_state, sizeof(rp_state), "%s/resume_play_state", root));
    MP_CHECK(os_dir_ensure(rp_dir));
    MP_CHECK(os_dir_ensure(rp_state));
    MP_CHECK(mp_pathf(f_alpha, sizeof(f_alpha), "%s/01_alpha.wav", rp_dir));
    MP_CHECK(mp_pathf(f_beta, sizeof(f_beta), "%s/02_beta.wav", rp_dir));
    MP_CHECK(mp_pathf(f_gamma, sizeof(f_gamma), "%s/03_gamma.wav", rp_dir));
    MP_CHECK(mp_fx_write_wav(f_alpha, 8.0, 261.63));
    MP_CHECK(mp_fx_write_wav(f_beta, 8.0, 329.63));
    MP_CHECK(mp_fx_write_wav(f_gamma, 8.0, 392.00));
    MpEnv env_rp;
    mp_env_init(&env_rp, root, rp_dir, rp_state);
    MpSession srp1;
    MpWidgets w;
    MP_CHECK(mp_start(&srp1, &env_rp));
    MP_CHECK(mp_wait_scan(&srp1, 3));
    MP_CHECK(mp_click_widget(&srp1, "mp_sort_tag_name"));
    MP_CHECK(mp_step(&srp1, 2));
    MP_CHECK(mp_click_widget(&srp1, "ln_1"));
    MP_CHECK(mp_step(&srp1, 4));
    MP_CHECK(mp_state_contains(&srp1, "title_buf", "02_beta.wav"));
    MP_CHECK(mp_widgets(&srp1, &w));
    i32 time_tx = 0;
    MP_CHECK(mp_texts_x(&srp1, " / ", &time_tx));
    i32 s_x = 5 + 3;
    i32 s_w = (time_tx - 12) - s_x;
    i32 bar_x = s_x + 10;
    i32 bar_w = s_w - 20;
    const MpWidget *cc = mp_widget(&w, "mp_crop_clr");
    MP_CHECK(cc != NULL);
    i32 rail_y = cc->y - 5 + 8;
    MP_CHECK(mp_click_at(&srp1, bar_x + (i32)((f64)bar_w * 0.50), rail_y));
    MP_CHECK(mp_step(&srp1, 3));
    MP_CHECK(mp_texts_has(&srp1, "00:03 /") || mp_texts_has(&srp1, "00:04 /") ||
             mp_texts_has(&srp1, "00:05 /"));
    MP_CHECK(mp_stop(&srp1));

    char rp_ini[1024];
    MP_CHECK(mp_pathf(rp_ini, sizeof(rp_ini), "%s/musicplayer/state.ini", rp_state));
    MP_CHECK(mp_file_contains(rp_ini, "\nplay\t1\t-1\t"));
    MP_CHECK(mp_file_contains(rp_ini, "02_beta.wav"));
    MP_CHECK(mp_file_contains(rp_ini, "\t0.000\t02_beta.wav"));

    MpEnv env_resume;
    mp_env_init(&env_resume, root, NULL, rp_state);
    MpSession srp2;
    MP_CHECK(mp_start(&srp2, &env_resume));
    MP_CHECK(mp_wait_scan(&srp2, 3));
    for (i32 i = 0; i < 15; i++) {
        MP_CHECK(mp_step(&srp2, 2));
        if (mp_state_contains(&srp2, "title_buf", "02_beta.wav")) break;
        os_sleep_ms(20);
    }
    char tb[512];
    MP_CHECK(mp_state_get(&srp2, "title_buf", tb, sizeof(tb)));
    MP_CHECK(cstr_find(tb, "02_beta.wav") && cstr_find(tb, "[Paused]"));
    MP_CHECK(mp_texts_has(&srp2, "00:00 /"));
    MP_CHECK(mp_audit_ok(&srp2));
    MP_CHECK(mp_key(&srp2, "space"));
    MP_CHECK(mp_step(&srp2, 3));
    MP_CHECK(!mp_state_contains(&srp2, "title_buf", "[Paused]"));
    char gamma_key[64];
    char alpha_key[64];
    MP_CHECK(mp_widget_row_key(&srp2, "ln_", "03_gamma.wav", gamma_key, sizeof(gamma_key)));
    MP_CHECK(mp_widget_row_key(&srp2, "ln_", "01_alpha.wav", alpha_key, sizeof(alpha_key)));
    const char *gamma_idx = cstr_find_char(gamma_key, '_');
    const char *alpha_idx = cstr_find_char(alpha_key, '_');
    MP_CHECK(gamma_idx && alpha_idx);
    MP_CHECK(mp_click_widget(&srp2, gamma_key));
    MP_CHECK(mp_step(&srp2, 3));
    MP_CHECK(mp_state_contains(&srp2, "title_buf", "03_gamma.wav"));
    mp_ctrl_key(&srp2, "z");
    MP_CHECK(mp_step(&srp2, 3));
    MP_CHECK(mp_state_contains(&srp2, "title_buf", "02_beta.wav"));
    mp_ctrl_key(&srp2, "p");
    MP_CHECK(mp_input_text(&srp2, "Auto-Play on Launch"));
    MP_CHECK(mp_step(&srp2, 2));
    MP_CHECK(mp_key(&srp2, "enter"));
    MP_CHECK(mp_step(&srp2, 2));
    MP_CHECK(mp_state_eq(&srp2, "autoplay_on_launch", "1"));
    mp_ctrl_key(&srp2, "z");
    MP_CHECK(mp_step(&srp2, 2));
    MP_CHECK(mp_state_eq(&srp2, "autoplay_on_launch", "0"));
    mp_ctrl_key(&srp2, "y");
    MP_CHECK(mp_step(&srp2, 2));
    MP_CHECK(mp_state_eq(&srp2, "autoplay_on_launch", "1"));
    MP_CHECK(mp_key(&srp2, "esc"));
    MP_CHECK(mp_step(&srp2, 2));
    char lg_a[64];
    char lg_g[64];
    cstr_fmt(lg_a, sizeof(lg_a), "lg_%s", alpha_idx + 1);
    cstr_fmt(lg_g, sizeof(lg_g), "lg_%s", gamma_idx + 1);
    MP_CHECK(mp_click_widget(&srp2, lg_a));
    MP_CHECK(mp_step(&srp2, 2));
    MP_CHECK(mp_click_widget(&srp2, lg_g));
    MP_CHECK(mp_step(&srp2, 2));
    MP_CHECK(mp_click_widget(&srp2, "pn_1"));
    MP_CHECK(mp_step(&srp2, 4));
    MP_CHECK(mp_state_contains(&srp2, "title_buf", "03_gamma.wav"));
    MP_CHECK(mp_stop(&srp2));

    MP_CHECK(mp_file_contains(rp_ini, "\nplay\t2\t1\t"));
    MP_CHECK(mp_file_contains(rp_ini, "03_gamma.wav"));
    MP_CHECK(mp_file_contains(rp_ini, "\nautoplay\t1\n"));
    MP_CHECK(mp_pathf(f_renamed, sizeof(f_renamed), "%s/03_gamma_renamed.wav", rp_dir));
    MP_CHECK(os_file_rename(f_gamma, f_renamed));

    MpSession srp3;
    MP_CHECK(mp_start(&srp3, &env_resume));
    MP_CHECK(mp_wait_scan(&srp3, 3));
    for (i32 i = 0; i < 30; i++) {
        MP_CHECK(mp_step(&srp3, 2));
        if (mp_state_contains(&srp3, "title_buf", "03_gamma_renamed.wav")) break;
        os_sleep_ms(20);
    }
    MP_CHECK(mp_state_get(&srp3, "title_buf", tb, sizeof(tb)));
    MP_CHECK(cstr_find(tb, "03_gamma_renamed.wav") && !cstr_find(tb, "[Paused]"));
    MP_CHECK(mp_state_eq(&srp3, "autoplay_on_launch", "1"));
    MP_CHECK(mp_stop(&srp3));

    MP_CHECK(os_file_remove(f_renamed));
    MpSession srp4;
    MP_CHECK(mp_start(&srp4, &env_resume));
    MP_CHECK(mp_wait_scan(&srp4, 2));
    MP_CHECK(mp_step(&srp4, 4));
    MP_CHECK(!mp_state_contains(&srp4, "title_buf", "03_gamma_renamed.wav"));
    MP_CHECK(!mp_texts_has(&srp4, "File not found:"));
    MP_CHECK(mp_click_widget(&srp4, "mp_ver_btn"));
    MP_CHECK(mp_step(&srp4, 2));
    if (mp_widget_exists(&srp4, "mp_upd_clear_url")) {
        MP_CHECK(mp_click_widget(&srp4, "mp_upd_clear_url"));
        MP_CHECK(mp_step(&srp4, 1));
    }
    if (mp_widget_exists(&srp4, "mp_upd_clear_tok")) {
        MP_CHECK(mp_click_widget(&srp4, "mp_upd_clear_tok"));
        MP_CHECK(mp_step(&srp4, 1));
    }
    MP_CHECK(mp_click_widget(&srp4, "mp_upd_url_tb"));
    MP_CHECK(mp_step(&srp4, 1));
    MP_CHECK(mp_input_text(&srp4, "http://127.0.0.1:47155/mp"));
    MP_CHECK(mp_step(&srp4, 1));
    MP_CHECK(mp_click_widget(&srp4, "mp_upd_tok_tb"));
    MP_CHECK(mp_step(&srp4, 1));
    MP_CHECK(mp_input_text(&srp4, "tok_abc"));
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_widget_exists(&srp4, "mp_upd_clear_url"));
    MP_CHECK(mp_widget_exists(&srp4, "mp_upd_clear_tok"));
    MP_CHECK(mp_audit_ok(&srp4));
    MP_CHECK(mp_click_widget(&srp4, "mp_upd_clear_url"));
    MP_CHECK(mp_step(&srp4, 1));
    MP_CHECK(mp_click_widget(&srp4, "mp_upd_clear_tok"));
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_widget_label_eq(&srp4, "mp_upd_url_tb", ""));
    MP_CHECK(mp_widget_label_eq(&srp4, "mp_upd_tok_tb", ""));
    MP_CHECK(!mp_widget_exists(&srp4, "mp_upd_clear_url"));
    MP_CHECK(!mp_widget_exists(&srp4, "mp_upd_clear_tok"));
    MP_CHECK(mp_audit_ok(&srp4));
    MP_CHECK(mp_key(&srp4, "esc"));
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_click_widget(&srp4, "mp_help_btn"));
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_state_eq(&srp4, "modal", "6"));
    MP_CHECK(mp_audit_ok(&srp4));
    MP_CHECK(mp_key(&srp4, "f1"));
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_state_eq(&srp4, "modal", "0"));
    MP_CHECK(mp_key(&srp4, "f1"));
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_state_eq(&srp4, "modal", "6"));
    MP_CHECK(mp_click_widget(&srp4, "mp_h_done"));
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_state_eq(&srp4, "modal", "0"));
    mp_ctrl_key(&srp4, "p");
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_input_text(&srp4, "Quick Guide"));
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_key(&srp4, "enter"));
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_state_eq(&srp4, "modal", "6"));
    MP_CHECK(mp_key(&srp4, "esc"));
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_state_eq(&srp4, "modal", "0"));
    MP_CHECK(mp_keydown(&srp4, "shift"));
    MP_CHECK(mp_key(&srp4, "/"));
    MP_CHECK(mp_input_text(&srp4, "?"));
    MP_CHECK(mp_step(&srp4, 1));
    MP_CHECK(mp_keyup(&srp4, "shift"));
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_state_eq(&srp4, "modal", "6"));
    MP_CHECK(mp_input_text(&srp4, "?"));
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_state_eq(&srp4, "modal", "6"));
    MP_CHECK(mp_key(&srp4, "/"));
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_state_eq(&srp4, "modal", "6"));
    MP_CHECK(mp_keydown(&srp4, "shift"));
    MP_CHECK(mp_key(&srp4, "/"));
    MP_CHECK(mp_input_text(&srp4, "?"));
    MP_CHECK(mp_step(&srp4, 1));
    MP_CHECK(mp_keyup(&srp4, "shift"));
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_state_eq(&srp4, "modal", "0"));
    MP_CHECK(mp_key(&srp4, "/"));
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_state_eq(&srp4, "modal", "0"));
    MP_CHECK(mp_keydown(&srp4, "shift"));
    MP_CHECK(mp_key(&srp4, "/"));
    MP_CHECK(mp_input_text(&srp4, "?"));
    MP_CHECK(mp_step(&srp4, 1));
    MP_CHECK(mp_keyup(&srp4, "shift"));
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_state_eq(&srp4, "modal", "0"));
    MP_CHECK(mp_state_contains(&srp4, "filter_buf", "?"));
    MP_CHECK(mp_key(&srp4, "backspace"));
    MP_CHECK(mp_key(&srp4, "esc"));
    MP_CHECK(mp_step(&srp4, 2));
    MP_CHECK(mp_stop(&srp4));
    return 1;
}

typedef struct {
    const char *name;
    b32 (*run)(const char *root);
} CoreCase;

int main(void) {
    char root[512];
    if (!os_temp_dir_create("fastc-mp-core", root, sizeof(root))) return 1;
    const CoreCase cases[] = {
        {"core.main", core_main_scene},
        {"core.autocrop", core_autocrop_scene},
        {"core.resume", core_resume_scene},
    };
    b32 ok = 1;
    for (usize i = 0; i < ArrayCount(cases); i++) {
        u64 t0 = os_now_ns();
        if (!cases[i].run(root)) {
            os_stderr_fmt("MusicPlayer core case failed: %s\n", cases[i].name);
            mp_abort_session();
            ok = 0;
            break;
        }
        os_stdout_fmt("core case %s PASS (%.2f s)\n", cases[i].name,
                      (f64)(os_now_ns() - t0) / 1e9);
    }
    (void)os_dir_remove_tree(root);
    return ok ? 0 : 1;
}
