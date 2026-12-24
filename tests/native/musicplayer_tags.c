#include "mp_harness.h"
#include "mp_fixtures.h"

static b32 text_has_widget_label(MpWidgets *w, const char *key, const char *sub) {
    const MpWidget *widget = mp_widget(w, key);
    return widget && cstr_find(widget->label, sub) != NULL;
}

static b32 tags_set_filter(MpSession *s, const char *q) {
    MP_CHECK(mp_click_widget(s, "mp_filter"));
    MP_CHECK(mp_step(s, 1));
    mp_ctrl_key(s, "a");
    MP_CHECK(mp_key(s, "backspace"));
    MP_CHECK(mp_step(s, 1));
    if (q && q[0]) {
        MP_CHECK(mp_input_text(s, "%s", q));
    }
    MP_CHECK(mp_step(s, 3));
    MP_CHECK(mp_key(s, "esc"));
    MP_CHECK(mp_step(s, 2));
    return 1;
}

static void id3_text(MpBuf *body, b32 v24, const char *fid, u8 enc, const char *text) {
    MpBuf payload;
    MemoryZeroStruct(&payload);
    mp_buf_u8(&payload, enc);
    mp_buf_cstr(&payload, text);
    if (v24) mp_buf_id3v24(body, fid, payload.data, payload.len);
    else mp_buf_id3v23(body, fid, payload.data, payload.len);
    mp_buf_free(&payload);
}

static void id3_txxx(MpBuf *body, b32 v24, const char *key, const char *value) {
    MpBuf payload;
    MemoryZeroStruct(&payload);
    mp_buf_u8(&payload, 0x03u);
    mp_buf_cstr(&payload, key);
    mp_buf_u8(&payload, 0u);
    mp_buf_cstr(&payload, value);
    if (v24) mp_buf_id3v24(body, "TXXX", payload.data, payload.len);
    else mp_buf_id3v23(body, "TXXX", payload.data, payload.len);
    mp_buf_free(&payload);
}

static b32 tags_columns_scene(const char *root) {
    char tag_dir[1024];
    char tag_state[1024];
    char p[1024];
    char meta[1024];
    MP_CHECK(mp_pathf(tag_dir, sizeof(tag_dir), "%s/tagged_music", root));
    MP_CHECK(mp_pathf(tag_state, sizeof(tag_state), "%s/tagged_state", root));
    MP_CHECK(os_dir_ensure(tag_dir));
    MP_CHECK(os_dir_ensure(tag_state));

    MpBuf body;
    MemoryZeroStruct(&body);
    id3_text(&body, 0, "TPE1", 0x03u, "Alice Composer");
    id3_text(&body, 0, "TALB", 0x03u, "Midnight Echoes");
    id3_text(&body, 0, "TIT2", 0x03u, "Starlight");
    id3_text(&body, 0, "TCON", 0x00u, "(17)");
    id3_text(&body, 0, "TYER", 0x00u, "2023");
    id3_text(&body, 0, "TCOM", 0x03u, "Johann Bach");
    id3_txxx(&body, 0, "mood", "Chill");
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/t1_starlight.mp3", tag_dir));
    MP_CHECK(mp_fx_write_tagged_mp3(p, 3, &body));
    mp_buf_free(&body);

    MemoryZeroStruct(&body);
    id3_text(&body, 1, "TPE1", 0x03u, "Bob Artist");
    id3_text(&body, 1, "TALB", 0x03u, "Dawn");
    id3_text(&body, 1, "TIT2", 0x03u, "Sunrise");
    id3_text(&body, 1, "TCON", 0x03u, "Ambient");
    id3_text(&body, 1, "TDRC", 0x03u, "2021-06-15");
    id3_txxx(&body, 1, "mood", "Focus");
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/t2_sunrise.mp3", tag_dir));
    MP_CHECK(mp_fx_write_tagged_mp3(p, 4, &body));
    mp_buf_free(&body);

    const char *flac_comments[] = {
        "ARTIST=坂本龍一", "ALBUM=Thousand Knives", "TITLE=Merry",
        "GENRE=Electronic", "DATE=1978", "MOOD=Chill", "LABEL=Alfa",
    };
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/t3_sakamoto.flac", tag_dir));
    MP_CHECK(mp_fx_write_tagged_flac(p, flac_comments, 7));

    const char *wav_pairs[] = {
        "IART", "Charlie Wave", "IPRD", "Studio Sessions", "INAM", "Warm Tape",
        "IGNR", "Jazz", "ICRD", "2019", "ICMT", "Recorded live",
    };
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/t4_warm.wav", tag_dir));
    MP_CHECK(mp_fx_write_tagged_wav(p, 3.0, wav_pairs, 6));

    MP_CHECK(mp_pathf(p, sizeof(p), "%s/t5_untagged.wav", tag_dir));
    MP_CHECK(mp_fx_write_wav(p, 3.0, 330.0));

    MpEnv env_tag;
    mp_env_init(&env_tag, root, tag_dir, tag_state);
    MpSession st1;
    MpWidgets w;
    MP_CHECK(mp_start(&st1, &env_tag));
    MP_CHECK(mp_wait_scan(&st1, 5));
    MP_CHECK(mp_pathf(meta, sizeof(meta), "%s/musicplayer/meta.tsv", tag_state));
    for (i32 i = 0; i < 40; i++) {
        MP_CHECK(mp_step(&st1, 2));
        if (os_file_exists(meta)) break;
        os_sleep_ms(20);
    }
    MP_CHECK(mp_file_contains(meta, "# FastC MediaMeta v2\t"));
    MP_CHECK(mp_file_contains(meta, "Alice Composer"));
    MP_CHECK(mp_file_contains(meta, "坂本龍一"));
    MP_CHECK(mp_file_contains(meta, "Charlie Wave"));
    MP_CHECK(mp_file_contains(meta, "mood=Chill"));
    MP_CHECK(mp_file_contains(meta, "composer=Johann Bach"));
    MP_CHECK(mp_widgets(&st1, &w));
    MP_CHECK(mp_widget(&w, "mp_sort_tag_name") != NULL);
    MP_CHECK(mp_widget(&w, "mp_sort_artist") == NULL && mp_widget(&w, "mp_sort_len") == NULL);
    MP_CHECK(mp_widget(&w, "mp_col_profile_dd") == NULL);
    MP_CHECK(mp_audit_ok(&st1));

    /* Song right-click menu + details modal from a Library row. */
    char st_key[32];
    MP_CHECK(mp_widget_row_key(&st1, "ln_", "Starlight", st_key, sizeof(st_key)));
    MP_CHECK(mp_widgets(&st1, &w));
    const MpWidget *st_row = mp_widget(&w, st_key);
    MP_CHECK(st_row != NULL);
    i32 st_x = st_row->cx;
    i32 st_y = st_row->cy;
    MP_CHECK(mp_rclick_at(&st1, st_x, st_y));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widget_exists(&st1, "mp_ctx_show") && mp_widget_exists(&st1, "mp_ctx_details"));
    MP_CHECK(mp_widget_label_eq(&st1, "mp_ctx_show", "Show in Folder"));
    MP_CHECK(mp_widget_label_eq(&st1, "mp_ctx_details", "Details"));
    MP_CHECK(mp_audit_ok(&st1));
    MP_CHECK(mp_key(&st1, "esc"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(!mp_widget_exists(&st1, "mp_ctx_details"));
    MP_CHECK(mp_rclick_at(&st1, st_x, st_y));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widget_exists(&st1, "mp_ctx_details"));
    MP_CHECK(mp_click_at(&st1, 10, 10));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(!mp_widget_exists(&st1, "mp_ctx_details"));
    MP_CHECK(mp_state_eq(&st1, "modal", "0"));
    MP_CHECK(mp_rclick_at(&st1, st_x, st_y));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_click_widget(&st1, "mp_ctx_details"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_state_eq(&st1, "modal", "8"));
    MP_CHECK(mp_widget_exists(&st1, "mp_dt_close"));
    MP_CHECK(mp_widget_label_eq(&st1, "mp_dt_close", "Close"));
    MP_CHECK(mp_widget_exists(&st1, "mp_dt_fn_v"));
    MP_CHECK(mp_widget_label_eq(&st1, "mp_dt_fn_v", "t1_starlight.mp3"));
    MP_CHECK(mp_click_widget(&st1, "mp_dt_fn_v"));
    MP_CHECK(mp_step(&st1, 1));
    MP_CHECK(mp_input_text(&st1, "zz"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widget_label_eq(&st1, "mp_dt_fn_v", "t1_starlight.mp3"));
    MP_CHECK(mp_texts_has(&st1, "t1_starlight.mp3"));
    MP_CHECK(mp_texts_has(&st1, "MP3"));
    MP_CHECK(mp_texts_has(&st1, "Starlight"));
    MP_CHECK(mp_texts_has(&st1, "Alice Composer"));
    MP_CHECK(mp_texts_has(&st1, "Midnight Echoes"));
    MP_CHECK(mp_texts_has(&st1, "2023"));
    MP_CHECK(mp_texts_has(&st1, "44.1 kHz"));
    MP_CHECK(mp_texts_has(&st1, "Mood"));
    MP_CHECK(mp_texts_has(&st1, "Chill"));
    MP_CHECK(mp_audit_ok(&st1));
    MP_CHECK(mp_click_widget(&st1, "mp_dt_close"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_state_eq(&st1, "modal", "0"));

    MP_CHECK(tags_set_filter(&st1, "author:alice"));
    MP_CHECK(mp_texts_has(&st1, "Music (1 / 5"));
    MP_CHECK(mp_widget_label_eq(&st1, "ln_0", "Starlight"));
    MP_CHECK(tags_set_filter(&st1, "genre:rock"));
    MP_CHECK(mp_texts_has(&st1, "Music (1 / 5"));
    MP_CHECK(tags_set_filter(&st1, "mood:chill"));
    MP_CHECK(mp_texts_has(&st1, "Music (2 / 5"));
    MP_CHECK(tags_set_filter(&st1, "坂本龍一"));
    MP_CHECK(mp_texts_has(&st1, "Music (1 / 5"));
    MP_CHECK(tags_set_filter(&st1, "missing:artist"));
    MP_CHECK(mp_texts_has(&st1, "Music (1 / 5"));
    MP_CHECK(mp_widget_label_eq(&st1, "ln_0", "t5_untagged.wav"));
    MP_CHECK(tags_set_filter(&st1, "strl"));
    MP_CHECK(mp_texts_has(&st1, "Music (1 / 5"));
    MP_CHECK(mp_widget_label_eq(&st1, "ln_0", "Starlight"));
    MP_CHECK(tags_set_filter(&st1, ""));
    MP_CHECK(mp_texts_has(&st1, "Music (5 ·"));

    MP_CHECK(mp_widgets(&st1, &w));
    const MpWidget *hdr0 = mp_widget(&w, "mp_sort_tag_name");
    MP_CHECK(hdr0 != NULL);
    i32 hdr0x = hdr0->cx;
    i32 hdr0y = hdr0->cy;
    MP_CHECK(mp_rclick_at(&st1, hdr0x, hdr0y));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widget_exists(&st1, "mp_col_profile_dd"));
    MP_CHECK(mp_click_widget(&st1, "mp_col_profile_dd"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widgets(&st1, &w));
    const MpWidget *art_opt = mp_widget(&w, "mp_col_profile_dd:Artist");
    MP_CHECK(art_opt != NULL);
    i32 art_optx = art_opt->cx;
    i32 art_opty = art_opt->cy;
    MP_CHECK(mp_move(&st1, art_optx, art_opty));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widget_exists(&st1, "mp_sort_artist"));
    MP_CHECK(mp_key(&st1, "esc"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_key(&st1, "esc"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(!mp_widget_exists(&st1, "mp_sort_artist"));

    mp_ctrl_key(&st1, "p");
    MP_CHECK(mp_input_text(&st1, "Full Tags"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widget_exists(&st1, "mp_m_pal__dd1009"));
    MP_CHECK(mp_click_widget(&st1, "mp_m_pal__dd1009"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_click_widget(&st1, "mp_m_pal__dd1009:Full Tags"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_key(&st1, "esc"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widgets(&st1, &w));
    const char *full_cols[] = {
        "mp_sort_filename", "mp_sort_tag_name", "mp_sort_title", "mp_sort_artist",
        "mp_sort_album", "mp_sort_genre", "mp_sort_year", "mp_sort_len",
    };
    for (i32 i = 0; i < 8; i++) MP_CHECK(mp_widget(&w, full_cols[i]) != NULL);
    MP_CHECK(mp_audit_ok(&st1));

    MP_CHECK(mp_click_widget(&st1, "mp_sort_artist"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widgets(&st1, &w));
    MP_CHECK(mp_widget_label_eq(&st1, "ln_0", "t1_starlight.mp3"));
    MP_CHECK(mp_widget_label_eq(&st1, "ln_4", "t5_untagged.wav"));
    MP_CHECK(mp_click_widget(&st1, "mp_sort_artist"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widgets(&st1, &w));
    MP_CHECK(mp_widget_label_eq(&st1, "ln_4", "t5_untagged.wav"));

    MP_CHECK(mp_widgets(&st1, &w));
    const MpWidget *hdr_n = mp_widget(&w, "mp_sort_filename");
    MP_CHECK(hdr_n != NULL);
    i32 hdr_nx = hdr_n->cx;
    i32 hdr_ny = hdr_n->cy;
    MP_CHECK(mp_rclick_at(&st1, hdr_nx, hdr_ny));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widget_exists(&st1, "mp_cm_filename") && mp_widget_exists(&st1, "mp_cm_tag_name"));
    MP_CHECK(mp_widget_exists(&st1, "mp_cm_x_0"));
    MP_CHECK(mp_click_widget(&st1, "mp_cm_x_0"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_key(&st1, "esc"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widgets(&st1, &w));
    MP_CHECK(mp_widget(&w, "mp_sort_custom") != NULL);
    MP_CHECK(text_has_widget_label(&w, "mp_sort_custom", "Mood"));
    MP_CHECK(mp_audit_ok(&st1));

    MP_CHECK(mp_widgets(&st1, &w));
    const MpWidget *hdr_c = mp_widget(&w, "mp_sort_filename");
    MP_CHECK(hdr_c != NULL);
    i32 hdr_cx = hdr_c->cx;
    i32 hdr_cy = hdr_c->cy;
    MP_CHECK(mp_rclick_at(&st1, hdr_cx, hdr_cy));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_click_widget(&st1, "mp_col_profile_dd"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_click_widget(&st1, "mp_col_profile_dd:Artist"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_key(&st1, "esc"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widgets(&st1, &w));
    MP_CHECK(mp_widget(&w, "mp_sort_tag_name") != NULL && mp_widget(&w, "mp_sort_filename") == NULL);
    MP_CHECK(mp_click_widget(&st1, "mp_sort_tag_name"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widgets(&st1, &w));
    b32 has_starlight = 0;
    b32 has_untagged = 0;
    for (i32 i = 0; i < 5; i++) {
        char key[16];
        cstr_fmt(key, sizeof(key), "ln_%d", i);
        const MpWidget *row = mp_widget(&w, key);
        if (row && cstr_eq(row->label, "Starlight")) has_starlight = 1;
        if (row && cstr_eq(row->label, "t5_untagged.wav")) has_untagged = 1;
    }
    MP_CHECK(has_starlight && has_untagged);
    const MpWidget *hdr_n2 = mp_widget(&w, "mp_sort_tag_name");
    MP_CHECK(hdr_n2 != NULL);
    i32 hdr_n2x = hdr_n2->cx;
    i32 hdr_n2y = hdr_n2->cy;
    MP_CHECK(mp_rclick_at(&st1, hdr_n2x, hdr_n2y));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_click_widget(&st1, "mp_cm_x_0"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_key(&st1, "esc"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widgets(&st1, &w));
    const MpWidget *art_col = mp_widget(&w, "mp_sort_artist");
    MP_CHECK(art_col != NULL);
    i32 art_w_before = art_col->w;
    i32 adiv_x = art_col->x - 3;
    i32 adiv_y = art_col->cy;
    MP_CHECK(mp_mousedown(&st1, adiv_x, adiv_y));
    MP_CHECK(mp_step(&st1, 1));
    MP_CHECK(mp_move(&st1, adiv_x - 36, adiv_y));
    MP_CHECK(mp_step(&st1, 1));
    MP_CHECK(mp_mouseup(&st1, adiv_x - 36, adiv_y));
    MP_CHECK(mp_step(&st1, 3));
    MP_CHECK(mp_widgets(&st1, &w));
    const MpWidget *art_resized = mp_widget(&w, "mp_sort_artist");
    MP_CHECK(art_resized != NULL);
    i32 art_w_resized = art_resized->w;
    MP_CHECK(art_w_resized > art_w_before + 25);
    MP_CHECK(mp_click_widget(&st1, "lg_0"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widget_exists(&st1, "pn_0") && mp_widget_exists(&st1, "pl_0"));

    /* Playlist row right-click menu: details opens and closes, reveal is a safe headless no-op. */
    MP_CHECK(mp_widgets(&st1, &w));
    const MpWidget *pn0 = mp_widget(&w, "pn_0");
    MP_CHECK(pn0 != NULL);
    i32 pn0x = pn0->cx;
    i32 pn0y = pn0->cy;
    MP_CHECK(mp_rclick_at(&st1, pn0x, pn0y));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widget_exists(&st1, "mp_ctx_details"));
    MP_CHECK(mp_click_widget(&st1, "mp_ctx_details"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_state_eq(&st1, "modal", "8"));
    MP_CHECK(mp_widget_exists(&st1, "mp_dt_close"));
    MP_CHECK(mp_audit_ok(&st1));
    MP_CHECK(mp_key(&st1, "esc"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_state_eq(&st1, "modal", "0"));
    MP_CHECK(mp_rclick_at(&st1, pn0x, pn0y));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(mp_widget_exists(&st1, "mp_ctx_show"));
    MP_CHECK(mp_click_widget(&st1, "mp_ctx_show"));
    MP_CHECK(mp_step(&st1, 2));
    MP_CHECK(!mp_widget_exists(&st1, "mp_ctx_details"));
    MP_CHECK(mp_state_eq(&st1, "modal", "0"));
    MP_CHECK(mp_stop(&st1));

    MpSession st2;
    MP_CHECK(mp_start(&st2, &env_tag));
    MP_CHECK(mp_wait_scan(&st2, 5));
    MP_CHECK(mp_step(&st2, 3));
    MP_CHECK(mp_widgets(&st2, &w));
    MP_CHECK(mp_widget(&w, "mp_sort_artist") != NULL);
    MP_CHECK(mp_widget(&w, "mp_sort_custom") != NULL);
    MP_CHECK(text_has_widget_label(&w, "mp_sort_custom", "Mood"));
    MP_CHECK(mp_widget(&w, "mp_sort_artist") &&
             art_w_resized - mp_widget(&w, "mp_sort_artist")->w <= 2 &&
             mp_widget(&w, "mp_sort_artist")->w - art_w_resized <= 2);
    MP_CHECK(mp_audit_ok(&st2));

    /* 15a: song-click undo/redo, normalize toggle, clear filter, pinned dropdowns, hide columns. */
    MP_CHECK(mp_widgets(&st2, &w));
    char wav_keys[2][32];
    i32 wav_n = 0;
    for (i32 i = 0; i < w.count && wav_n < 2; i++) {
        const MpWidget *row = &w.items[i];
        if (cstr_starts_with(row->key, "ln_") &&
            (cstr_find(row->label, "Warm Tape") || cstr_find(row->label, "t5_untagged"))) {
            s8_copy_z(s8_from_cstr(row->key), wav_keys[wav_n], sizeof(wav_keys[wav_n]));
            wav_n++;
        }
    }
    MP_CHECK(wav_n == 2);
    MP_CHECK(mp_click_widget(&st2, wav_keys[0]));
    MP_CHECK(mp_step(&st2, 3));
    char tb_a[512];
    char tb_b[512];
    MP_CHECK(mp_state_get(&st2, "title_buf", tb_a, sizeof(tb_a)));
    MP_CHECK(!cstr_eq(tb_a, "\"Music Player\""));
    MP_CHECK(mp_click_widget(&st2, wav_keys[1]));
    MP_CHECK(mp_step(&st2, 3));
    MP_CHECK(mp_state_get(&st2, "title_buf", tb_b, sizeof(tb_b)));
    MP_CHECK(!cstr_eq(tb_b, tb_a) && !cstr_eq(tb_b, "\"Music Player\""));
    mp_ctrl_key(&st2, "z");
    for (i32 i = 0; i < 40; i++) {
        MP_CHECK(mp_step(&st2, 2));
        if (mp_state_eq(&st2, "title_buf", tb_a)) break;
        os_sleep_ms(10);
    }
    MP_CHECK(mp_state_eq(&st2, "title_buf", tb_a));
    mp_ctrl_key(&st2, "y");
    for (i32 i = 0; i < 40; i++) {
        MP_CHECK(mp_step(&st2, 2));
        if (mp_state_eq(&st2, "title_buf", tb_b)) break;
        os_sleep_ms(10);
    }
    MP_CHECK(mp_state_eq(&st2, "title_buf", tb_b));
    i32 norm0 = mp_state_i32(&st2, "normalize");
    MP_CHECK(mp_click_widget(&st2, "mp_options_btn"));
    MP_CHECK(mp_step(&st2, 2));
    MP_CHECK(mp_click_widget(&st2, "mp_norm"));
    MP_CHECK(mp_step(&st2, 2));
    MP_CHECK(mp_state_i32(&st2, "normalize") == 1 - norm0);
    mp_ctrl_key(&st2, "z");
    MP_CHECK(mp_step(&st2, 2));
    MP_CHECK(mp_state_i32(&st2, "normalize") == norm0);
    mp_ctrl_key(&st2, "y");
    MP_CHECK(mp_step(&st2, 2));
    MP_CHECK(mp_state_i32(&st2, "normalize") == 1 - norm0);
    MP_CHECK(mp_key(&st2, "esc"));
    MP_CHECK(mp_step(&st2, 2));
    MP_CHECK(mp_click_widget(&st2, "mp_filter"));
    MP_CHECK(mp_step(&st2, 1));
    MP_CHECK(mp_input_text(&st2, "alice"));
    MP_CHECK(mp_step(&st2, 3));
    MP_CHECK(mp_key(&st2, "esc"));
    MP_CHECK(mp_step(&st2, 2));
    MP_CHECK(mp_widget_exists(&st2, "mp_flt_clr"));
    MP_CHECK(mp_click_widget(&st2, "mp_flt_clr"));
    MP_CHECK(mp_step(&st2, 2));
    MP_CHECK(mp_state_eq_unquoted(&st2, "filter_buf", ""));
    mp_ctrl_key(&st2, "z");
    MP_CHECK(mp_step(&st2, 2));
    MP_CHECK(mp_state_contains(&st2, "filter_buf", "alice"));
    mp_ctrl_key(&st2, "y");
    MP_CHECK(mp_step(&st2, 2));
    MP_CHECK(mp_state_eq_unquoted(&st2, "filter_buf", ""));
    MP_CHECK(mp_click_widget(&st2, "mp_options_btn"));
    MP_CHECK(mp_step(&st2, 2));
    MP_CHECK(mp_click_widget(&st2, "mp_font_dd"));
    MP_CHECK(mp_step(&st2, 2));
    MP_CHECK(mp_widgets(&st2, &w));
    const MpWidget *dd_trig0 = mp_widget(&w, "mp_font_dd");
    const MpWidget *dd_opt0 = mp_widget(&w, "mp_font_dd:22 px");
    MP_CHECK(dd_trig0 && dd_opt0);
    MpWidget trig0 = *dd_trig0;
    MpWidget opt0 = *dd_opt0;
    MP_CHECK(mp_move(&st2, dd_opt0->cx, dd_opt0->cy));
    MP_CHECK(mp_step(&st2, 3));
    MP_CHECK(mp_widgets(&st2, &w));
    const MpWidget *dd_trig1 = mp_widget(&w, "mp_font_dd");
    const MpWidget *dd_opt1 = mp_widget(&w, "mp_font_dd:22 px");
    MP_CHECK(dd_trig1 && dd_opt1);
    MP_CHECK(dd_trig1->x == trig0.x && dd_trig1->y == trig0.y &&
             dd_trig1->w == trig0.w && dd_trig1->h == trig0.h);
    MP_CHECK(dd_opt1->x == opt0.x && dd_opt1->y == opt0.y &&
             dd_opt1->w == opt0.w && dd_opt1->h == opt0.h);
    MP_CHECK(mp_audit_ok(&st2));
    MP_CHECK(mp_key(&st2, "esc"));
    MP_CHECK(mp_step(&st2, 2));
    MP_CHECK(mp_widget_label_eq(&st2, "mp_font_dd", trig0.label));
    MP_CHECK(mp_key(&st2, "esc"));
    MP_CHECK(mp_step(&st2, 2));
    MP_CHECK(mp_widgets(&st2, &w));
    const MpWidget *hdr_all = mp_widget(&w, "mp_sort_tag_name");
    MP_CHECK(hdr_all != NULL);
    i32 hdr_allx = hdr_all->cx;
    i32 hdr_ally = hdr_all->cy;
    MP_CHECK(mp_rclick_at(&st2, hdr_allx, hdr_ally));
    MP_CHECK(mp_step(&st2, 2));
    const char *hide_boxes[] = {"mp_cm_tag_name", "mp_cm_artist", "mp_cm_len",
                                "mp_cm_date", "mp_cm_x_0"};
    for (i32 i = 0; i < 5; i++) {
        MP_CHECK(mp_click_widget(&st2, hide_boxes[i]));
        MP_CHECK(mp_step(&st2, 1));
    }
    MP_CHECK(mp_key(&st2, "esc"));
    MP_CHECK(mp_step(&st2, 2));
    MP_CHECK(mp_widget_exists(&st2, "mp_sort_empty"));
    MP_CHECK(!mp_widget_exists(&st2, "ln_0") && !mp_widget_exists(&st2, "lg_0"));
    MP_CHECK(mp_state_eq(&st2, "col_mask", "0"));
    MP_CHECK(mp_audit_ok(&st2));
    MP_CHECK(mp_stop(&st2));

    MpSession st3;
    MP_CHECK(mp_start(&st3, &env_tag));
    MP_CHECK(mp_wait_scan(&st3, 5));
    MP_CHECK(mp_step(&st3, 2));
    MP_CHECK(mp_state_eq(&st3, "col_mask", "0"));
    MP_CHECK(mp_widget_exists(&st3, "mp_sort_empty"));
    MP_CHECK(!mp_widget_exists(&st3, "ln_0") && !mp_widget_exists(&st3, "lg_0"));
    char prev_title[512];
    MP_CHECK(mp_state_get(&st3, "title_buf", prev_title, sizeof(prev_title)));
    MP_CHECK(mp_click_at(&st3, 200, 180));
    MP_CHECK(mp_step(&st3, 3));
    MP_CHECK(mp_state_eq(&st3, "title_buf", prev_title));
    MP_CHECK(mp_audit_ok(&st3));
    MP_CHECK(mp_click_widget(&st3, "mp_sort_empty"));
    MP_CHECK(mp_step(&st3, 2));
    MP_CHECK(mp_widget_exists(&st3, "mp_cm_filename"));
    MP_CHECK(mp_click_widget(&st3, "mp_cm_filename"));
    MP_CHECK(mp_step(&st3, 2));
    MP_CHECK(mp_key(&st3, "esc"));
    MP_CHECK(mp_step(&st3, 2));
    MP_CHECK(mp_widget_exists(&st3, "mp_sort_filename"));
    MP_CHECK(mp_widget_exists(&st3, "ln_0"));
    MP_CHECK(mp_stop(&st3));
    return 1;
}


static b32 has_nocase(const char *hay, const char *needle) {
    return s8_find_nocase(s8_from_cstr(hay), s8_from_cstr(needle)) >= 0;
}

static b32 tags_refresh_scene(const char *root) {
    char tr_dir[1024];
    char tr_state[1024];
    char tr_wav[1024];
    char meta[1024];
    MP_CHECK(mp_pathf(tr_dir, sizeof(tr_dir), "%s/tag_refresh_music", root));
    MP_CHECK(mp_pathf(tr_state, sizeof(tr_state), "%s/tag_refresh_state", root));
    MP_CHECK(os_dir_ensure(tr_dir));
    MP_CHECK(os_dir_ensure(tr_state));
    MP_CHECK(mp_pathf(tr_wav, sizeof(tr_wav), "%s/track_edit.wav", tr_dir));
    const char *pairs_old[] = {"IART", "Old Artist", "IPRD", "Old Album"};
    MP_CHECK(mp_fx_write_tagged_wav(tr_wav, 2.0, pairs_old, 2));
    MpEnv env_tr;
    mp_env_init(&env_tr, root, tr_dir, tr_state);
    MpSession str1;
    MpWidgets w;
    MP_CHECK(mp_start(&str1, &env_tr));
    MP_CHECK(mp_wait_scan(&str1, 1));
    MP_CHECK(mp_widgets(&str1, &w));
    const MpWidget *hdr_tr = mp_widget(&w, "mp_sort_tag_name");
    MP_CHECK(hdr_tr != NULL);
    i32 hx = hdr_tr->cx;
    i32 hy = hdr_tr->cy;
    MP_CHECK(mp_rclick_at(&str1, hx, hy));
    MP_CHECK(mp_step(&str1, 2));
    MP_CHECK(mp_click_widget(&str1, "mp_col_profile_dd"));
    MP_CHECK(mp_step(&str1, 2));
    MP_CHECK(mp_click_widget(&str1, "mp_col_profile_dd:Album"));
    MP_CHECK(mp_step(&str1, 2));
    MP_CHECK(mp_key(&str1, "esc"));
    MP_CHECK(mp_step(&str1, 3));
    MP_CHECK(mp_texts_has(&str1, "Old Artist"));
    const char *pairs_new[] = {"IART", "Fresh Composer", "IPRD", "New Edition"};
    MP_CHECK(mp_fx_write_tagged_wav(tr_wav, 2.0, pairs_new, 2));
    OsFileStamp st_fresh;
    MP_CHECK(mp_file_stamp_now(tr_wav, &st_fresh));
    MP_CHECK(mp_file_set_mtime(tr_wav, st_fresh.sec + 2, st_fresh.nsec));
    MP_CHECK_HAS(mp_cmd(&str1, "input verify-media"), "verify_submitted=1");
    b32 refreshed = 0;
    for (i32 i = 0; i < 30; i++) {
        MP_CHECK(mp_step(&str1, 2));
        if (mp_texts_has(&str1, "Fresh Composer") && mp_texts_has(&str1, "New Edition")) {
            refreshed = 1;
            break;
        }
        os_sleep_ms(20);
    }
    MP_CHECK(refreshed);
    MP_CHECK(!mp_texts_has(&str1, "Old Artist"));
    OsFileStamp st_before_same;
    MP_CHECK(mp_file_stamp_now(tr_wav, &st_before_same));
    OsStat stat_before;
    MP_CHECK(os_stat(tr_wav, &stat_before));
    const char *pairs_same[] = {"IART", "SameSizeArtist", "IPRD", "SameSizeAlb"};
    MP_CHECK(mp_fx_write_tagged_wav(tr_wav, 2.0, pairs_same, 2));
    MP_CHECK(mp_file_set_mtime(tr_wav, st_before_same.sec, st_before_same.nsec));
    OsStat stat_after;
    MP_CHECK(os_stat(tr_wav, &stat_after));
    MP_CHECK(stat_after.size == stat_before.size);
    mp_ctrl_key(&str1, "p");
    MP_CHECK(mp_step(&str1, 2));
    MP_CHECK(mp_input_text(&str1, "Rescan Music Folder"));
    MP_CHECK(mp_step(&str1, 2));
    MP_CHECK(mp_key(&str1, "enter"));
    b32 refreshed_force = 0;
    for (i32 i = 0; i < 30; i++) {
        MP_CHECK(mp_step(&str1, 2));
        if (mp_texts_has(&str1, "SameSizeArtist")) {
            refreshed_force = 1;
            break;
        }
        os_sleep_ms(20);
    }
    MP_CHECK(refreshed_force);
    MP_CHECK(mp_stop(&str1));

    MpSession str2;
    MP_CHECK(mp_start(&str2, &env_tr));
    MP_CHECK(mp_wait_scan(&str2, 1));
    MP_CHECK(mp_step(&str2, 3));
    MP_CHECK(mp_texts_has(&str2, "SameSizeArtist"));
    char sub_dir[1024];
    char sub_a[1024];
    char sub_b[1024];
    MP_CHECK(mp_pathf(sub_dir, sizeof(sub_dir), "%s/album_sub", tr_dir));
    MP_CHECK(os_dir_ensure(sub_dir));
    MP_CHECK(mp_pathf(sub_a, sizeof(sub_a), "%s/sub_alpha.wav", sub_dir));
    MP_CHECK(mp_pathf(sub_b, sizeof(sub_b), "%s/sub_beta.wav", sub_dir));
    const char *pairs_sub[] = {"IART", "SubArtist", "IPRD", "SubAlbum"};
    MP_CHECK(mp_fx_write_tagged_wav(sub_a, 1.5, pairs_sub, 2));
    MP_CHECK(mp_cmd(&str2, "input verify-media") != NULL);
    for (i32 i = 0; i < 30; i++) {
        MP_CHECK(mp_step(&str2, 2));
        if (mp_texts_has(&str2, "sub_alpha.wav") || mp_texts_has(&str2, "SubArtist")) break;
        os_sleep_ms(20);
    }
    MP_CHECK(mp_click_widget(&str2, "mp_sort_tag_name"));
    MP_CHECK(mp_step(&str2, 2));
    char row_key[64];
    MP_CHECK(mp_widget_row_key(&str2, "ln_", "track_edit.wav", row_key, sizeof(row_key)));
    const char *row_idx = cstr_find_char(row_key, '_') + 1;
    char lg_key[64];
    cstr_fmt(lg_key, sizeof(lg_key), "lg_%s", row_idx);
    MP_CHECK(mp_click_widget(&str2, row_key));
    MP_CHECK(mp_step(&str2, 4));
    MP_CHECK(mp_state_contains(&str2, "title_buf", "track_edit.wav"));
    MP_CHECK(mp_click_widget(&str2, lg_key));
    MP_CHECK(mp_step(&str2, 3));
    MP_CHECK(mp_texts_has(&str2, "Playlist (1"));
    MP_CHECK(mp_key(&str2, "right"));
    MP_CHECK(mp_step(&str2, 2));
    MP_CHECK(mp_key(&str2, "i"));
    MP_CHECK(mp_step(&str2, 3));

    char tr_renamed[1024];
    char tr_retagged[1024];
    MP_CHECK(mp_pathf(tr_renamed, sizeof(tr_renamed), "%s/renamed_song.wav", tr_dir));
    MP_CHECK(os_file_rename(tr_wav, tr_renamed));
    MP_CHECK_HAS(mp_cmd(&str2, "input verify-media"), "verify_submitted=1");
    b32 got_ren = 0;
    for (i32 i = 0; i < 40; i++) {
        MP_CHECK(mp_step(&str2, 2));
        if (mp_state_contains(&str2, "title_buf", "renamed_song.wav")) {
            got_ren = 1;
            break;
        }
        os_sleep_ms(20);
    }
    MP_CHECK(got_ren);
    char join[32768];
    MP_CHECK(mp_texts_join(&str2, join, sizeof(join)));
    MP_CHECK(cstr_find(join, "renamed_song.wav") && !cstr_find(join, "track_edit.wav") &&
             !has_nocase(join, "missing"));
    MP_CHECK(mp_pathf(tr_retagged, sizeof(tr_retagged), "%s/mp3tag_renamed.wav", tr_dir));
    const char *pairs_retag[] = {"IART", "Renamed Maestro", "IPRD", "Final Edition"};
    MP_CHECK(mp_fx_write_tagged_wav(tr_retagged, 2.0, pairs_retag, 2));
    MP_CHECK(os_file_remove(tr_renamed));
    MP_CHECK_HAS(mp_cmd(&str2, "input verify-media"), "verify_submitted=1");
    b32 got_retag = 0;
    for (i32 i = 0; i < 40; i++) {
        MP_CHECK(mp_step(&str2, 2));
        MP_CHECK(mp_texts_join(&str2, join, sizeof(join)));
        if (mp_state_contains(&str2, "title_buf", "mp3tag_renamed.wav") &&
            cstr_find(join, "Renamed Maestro")) {
            got_retag = 1;
            break;
        }
        os_sleep_ms(20);
    }
    MP_CHECK(got_retag);
    MP_CHECK(mp_texts_join(&str2, join, sizeof(join)));
    MP_CHECK(cstr_find(join, "Final Edition") && !has_nocase(join, "missing"));
    MP_CHECK(os_file_rename(sub_a, sub_b));
    OsFileStamp st_sub;
    MP_CHECK(mp_file_stamp_now(sub_dir, &st_sub));
    MP_CHECK(mp_file_set_mtime(sub_dir, st_sub.sec + 2, st_sub.nsec));
    MP_CHECK_HAS(mp_cmd(&str2, "input verify-media"), "verify_submitted=1");
    b32 got_sub = 0;
    for (i32 i = 0; i < 40; i++) {
        MP_CHECK(mp_step(&str2, 2));
        MP_CHECK(mp_texts_join(&str2, join, sizeof(join)));
        if (cstr_find(join, "sub_beta.wav") && !cstr_find(join, "sub_alpha.wav") &&
            !has_nocase(join, "missing")) {
            got_sub = 1;
            break;
        }
        os_sleep_ms(20);
    }
    MP_CHECK(got_sub);
    mp_ctrl_key(&str2, "z");
    MP_CHECK(mp_step(&str2, 3));
    mp_ctrl_key(&str2, "z");
    MP_CHECK(mp_step(&str2, 3));
    mp_ctrl_key(&str2, "z");
    MP_CHECK(mp_step(&str2, 3));
    MP_CHECK(mp_texts_has(&str2, "Playlist (0"));
    mp_ctrl_key(&str2, "y");
    MP_CHECK(mp_step(&str2, 3));
    MP_CHECK(mp_texts_join(&str2, join, sizeof(join)));
    MP_CHECK(cstr_find(join, "Playlist (1") && cstr_find(join, "mp3tag_renamed.wav") &&
             !has_nocase(join, "missing"));
    mp_ctrl_key(&str2, "y");
    MP_CHECK(mp_step(&str2, 3));
    mp_ctrl_key(&str2, "y");
    MP_CHECK(mp_step(&str2, 3));
    MP_CHECK(mp_state_contains(&str2, "title_buf", "mp3tag_renamed.wav"));
    MP_CHECK(mp_audit_ok(&str2));
    MP_CHECK(mp_stop(&str2));
    (void)meta;
    return 1;
}

static i32 music_count_texts(MpSession *s) {
    MpTexts t;
    if (!mp_texts(s, &t)) return -1;
    for (i32 i = 0; i < t.count; i++) {
        if (cstr_starts_with(t.items[i].text, "Music (")) {
            return (i32)cstr_parse_i64_prefix(t.items[i].text + 7, NULL);
        }
    }
    return -1;
}

static i32 formats_set_filter_count(MpSession *s, const char *q) {
    if (mp_widget_exists(s, "mp_flt_clr")) {
        (void)mp_click_widget(s, "mp_flt_clr");
        (void)mp_step(s, 2);
    }
    (void)mp_click_widget(s, "mp_filter");
    (void)mp_step(s, 1);
    if (q && q[0]) {
        (void)mp_input_text(s, "%s", q);
        (void)mp_step(s, 3);
    }
    (void)mp_key(s, "esc");
    (void)mp_step(s, 2);
    return music_count_texts(s);
}

static b32 tags_formats_scene(const char *root) {
    char fmt_dir[1024];
    char fmt_state[1024];
    char p[1024];
    char meta[1024];
    MP_CHECK(mp_pathf(fmt_dir, sizeof(fmt_dir), "%s/extra_formats", root));
    MP_CHECK(mp_pathf(fmt_state, sizeof(fmt_state), "%s/extra_state", root));
    MP_CHECK(os_dir_ensure(fmt_dir));
    MP_CHECK(os_dir_ensure(fmt_state));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/01_opl_song.mid", fmt_dir));
    MP_CHECK(mp_fx_write_test_midi(p, "OPL Theme"));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/02_track.opus", fmt_dir));
    MP_CHECK(mp_fx_write_ogg_opus(p, "Opus Artist", "Energetic", 96000, 100000));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/03_stream.oga", fmt_dir));
    MP_CHECK(mp_fx_write_ogg_opus(p, "Oga Artist", "Calm", 144000, 0));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/04_audio.m4a", fmt_dir));
    MP_CHECK(mp_fx_write_mp4(p, "M4A Singer", "M4A Song", 0));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/05_video_audio.mp4", fmt_dir));
    MP_CHECK(mp_fx_write_mp4(p, "MP4 Band", "Video Song", 1));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/06_clip.webm", fmt_dir));
    MP_CHECK(mp_fx_write_webm(p, "WebM Creator", "WebM Audio", 1));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/07_nodur.webm", fmt_dir));
    MP_CHECK(mp_fx_write_webm(p, "WebM Live", "Streamed WebM", 0));
    MpEnv env_fmt;
    mp_env_init(&env_fmt, root, fmt_dir, fmt_state);
    MpSession sfmt;
    MP_CHECK(mp_start(&sfmt, &env_fmt));
    MP_CHECK(mp_wait_scan(&sfmt, 7));
    MP_CHECK(mp_pathf(meta, sizeof(meta), "%s/musicplayer/meta.tsv", fmt_state));
    for (i32 i = 0; i < 40; i++) {
        MP_CHECK(mp_step(&sfmt, 2));
        if (os_file_exists(meta)) break;
        os_sleep_ms(20);
    }
    MP_CHECK(mp_file_contains(meta, "OPL Theme"));
    MP_CHECK(mp_file_contains(meta, "Opus Artist") && mp_file_contains(meta, "mood=Energetic"));
    MP_CHECK(mp_file_contains(meta, "Oga Artist"));
    MP_CHECK(mp_file_contains(meta, "M4A Singer") && mp_file_contains(meta, "MP4 Band"));
    MP_CHECK(mp_file_contains(meta, "WebM Creator"));
    MP_CHECK(mp_file_contains(meta, "07_nodur.webm") && mp_file_contains(meta, "WebM Live"));
    usize mlen = 0;
    u8 *mdata = os_file_read_alloc(meta, 1024u * 1024u, &mlen);
    MP_CHECK(mdata != NULL);
    b32 nodur_ok = 0;
    const char *mp = (const char *)mdata;
    while (*mp) {
        const char *nl = cstr_find_char(mp, '\n');
        usize len = nl ? (usize)(nl - mp) : (usize)cstr_len(mp);
        char line[1024];
        usize copy = len < sizeof(line) - 1u ? len : sizeof(line) - 1u;
        MemoryCopy(line, mp, copy);
        line[copy] = '\0';
        if (cstr_find(line, "07_nodur.webm")) {
            const char *t = line;
            for (i32 col = 0; col < 3 && t; col++) t = cstr_find_char(t, '\t');
            if (t) {
                f64 dur = cstr_parse_f64_prefix(t + 1, NULL);
                if (dur >= 1.0) nodur_ok = 1;
            }
        }
        if (!nl) break;
        mp = nl + 1;
    }
    os_mem_free(mdata);
    MP_CHECK(nodur_ok);
    MP_CHECK(mp_click_widget(&sfmt, "mp_sort_tag_name"));
    MP_CHECK(mp_step(&sfmt, 2));
    MP_CHECK(mp_widget_exists(&sfmt, "mp_ver_btn"));
    MP_CHECK(mp_audit_ok(&sfmt));
    /* Sorted by Tag Name ascending: 02_track.opus (0), 03_stream.oga (1), M4A Song (2),
     * OPL Theme / 01_opl_song.mid (3), Streamed WebM (4), Video Song (5), WebM Audio / 06_clip.webm (6). */
    MP_CHECK(mp_click_widget(&sfmt, "ln_3"));
    MP_CHECK(mp_step(&sfmt, 4));
    MP_CHECK(mp_state_contains(&sfmt, "title_buf", "01_opl_song.mid"));
    MP_CHECK(mp_click_widget(&sfmt, "ln_0"));
    for (i32 i = 0; i < 15; i++) {
        MP_CHECK(mp_step(&sfmt, 2));
        if (mp_state_contains(&sfmt, "title_buf", "02_track.opus")) break;
        os_sleep_ms(20);
    }
    MP_CHECK(mp_state_contains(&sfmt, "title_buf", "02_track.opus"));
    MP_CHECK(!mp_widget_exists(&sfmt, "mp_notice_bar"));
    MP_CHECK(mp_click_widget(&sfmt, "ln_6"));
    MP_CHECK(mp_step(&sfmt, 4));
    MP_CHECK(mp_state_contains(&sfmt, "title_buf", "06_clip.webm"));
    mp_ctrl_key(&sfmt, "z");
    MP_CHECK(mp_step(&sfmt, 3));
    MP_CHECK(mp_state_contains(&sfmt, "title_buf", "02_track.opus"));
    MP_CHECK(formats_set_filter_count(&sfmt, "artist:\"Opus Artist\"") == 1);
    MP_CHECK(formats_set_filter_count(&sfmt, "artist:'M4A Singer'") == 1);
    MP_CHECK(formats_set_filter_count(&sfmt, "\"WebM Creator\"") == 1);
    MP_CHECK(formats_set_filter_count(&sfmt, "-artist:\"Opus Artist\"") == 6);
    MP_CHECK(formats_set_filter_count(&sfmt, "artist:\"") == 7);
    MP_CHECK(formats_set_filter_count(&sfmt, "artist:\"\"") == 1);
    (void)formats_set_filter_count(&sfmt, "");
    MP_CHECK(mp_audit_ok(&sfmt));
    MP_CHECK(mp_stop(&sfmt));
    return 1;
}


static i32 count_widget_prefix(MpSession *s, const char *prefix) {
    MpWidgets w;
    if (!mp_widgets(s, &w)) return -1;
    return mp_widget_prefix_count(&w, prefix);
}

static b32 tags_soundfonts_scene(const char *root) {
    char sf_dir[1024];
    char sf_state[1024];
    char sf_ext_dir[1024];
    char p[1024];
    char sf_ini[1024];
    MP_CHECK(mp_pathf(sf_dir, sizeof(sf_dir), "%s/sf_music", root));
    MP_CHECK(mp_pathf(sf_state, sizeof(sf_state), "%s/sf_state", root));
    MP_CHECK(mp_pathf(sf_ext_dir, sizeof(sf_ext_dir), "%s/sf_external", root));
    MP_CHECK(os_dir_ensure(sf_dir));
    MP_CHECK(os_dir_ensure(sf_state));
    MP_CHECK(os_dir_ensure(sf_ext_dir));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/01_midi_alpha.mid", sf_dir));
    MP_CHECK(mp_fx_write_test_midi(p, "OPL Theme"));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/02_midi_beta.mid", sf_dir));
    MP_CHECK(mp_fx_write_test_midi(p, "SF2 Theme"));
    const char *no_pairs[] = {"", ""};
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/03_plain.wav", sf_dir));
    MP_CHECK(mp_fx_write_tagged_wav(p, 2.0, no_pairs, 0));
    MpEnv env_sf0;
    mp_env_init(&env_sf0, root, sf_dir, sf_state);
    mp_env_add(&env_sf0, "FASTC_SOUNDFONT_NO_SYSTEM=1");
    mp_env_add(&env_sf0, "FASTC_SOUNDFONT=");
    MpSession ssf0;
    MP_CHECK(mp_start(&ssf0, &env_sf0));
    MP_CHECK(mp_wait_scan(&ssf0, 3));
    MP_CHECK(mp_click_widget(&ssf0, "mp_sort_tag_name"));
    MP_CHECK(mp_step(&ssf0, 2));
    /* Sorted by Tag Name ascending: 03_plain.wav (0), OPL Theme / 01_midi_alpha.mid (1), SF2 Theme / 02_midi_beta.mid (2). */
    MP_CHECK(mp_click_widget(&ssf0, "ln_0"));
    MP_CHECK(mp_step(&ssf0, 4));
    MP_CHECK(mp_state_contains(&ssf0, "title_buf", "03_plain.wav"));
    MP_CHECK(!mp_widget_exists(&ssf0, "mp_sf_dd"));
    MP_CHECK(mp_click_widget(&ssf0, "ln_1"));
    MP_CHECK(mp_step(&ssf0, 4));
    MP_CHECK(mp_key(&ssf0, "space"));
    MP_CHECK(mp_step(&ssf0, 2));
    MP_CHECK(mp_state_contains(&ssf0, "title_buf", "01_midi_alpha.mid"));
    MP_CHECK(mp_widget_label_has(&ssf0, "mp_sf_dd", "Default (OPL3 FM)"));
    MP_CHECK(mp_audit_ok(&ssf0));
    MP_CHECK(mp_stop(&ssf0));

    char sf_auto_file[1024];
    char sf_custom_file[1024];
    MP_CHECK(mp_pathf(sf_auto_file, sizeof(sf_auto_file), "%s/AutoGM.sf2", sf_dir));
    MP_CHECK(mp_pathf(sf_custom_file, sizeof(sf_custom_file), "%s/CustomBrass.sf2", sf_ext_dir));
    MP_CHECK(mp_fx_write_minimal_sf2(sf_auto_file, "AutoGM", 440.0));
    MP_CHECK(mp_fx_write_minimal_sf2(sf_custom_file, "CustomBrass", 554.37));
    MpSession ssf1;
    MP_CHECK(mp_start(&ssf1, &env_sf0));
    MP_CHECK(mp_wait_scan(&ssf1, 3));
    b32 sf_ready = 0;
    for (i32 i = 0; i < 100; i++) {
        MP_CHECK(mp_step(&ssf1, 2));
        if (mp_widget_exists(&ssf1, "mp_sf_dd")) {
            sf_ready = 1;
            break;
        }
        os_sleep_ms(20);
    }
    MP_CHECK(sf_ready);
    MP_CHECK(mp_widget_label_has(&ssf1, "mp_sf_dd", "Default (AutoGM)"));
    MP_CHECK(mp_audit_ok(&ssf1));
    MP_CHECK(mp_click_widget(&ssf1, "mp_sf_dd"));
    MP_CHECK(mp_step(&ssf1, 2));
    MP_CHECK(!mp_widget_exists(&ssf1, "mp_sf_dd:AutoGM"));
    MP_CHECK(mp_click_widget(&ssf1, "mp_sf_dd:OPL3 FM (Built-in)"));
    MP_CHECK(mp_step(&ssf1, 4));
    MP_CHECK(mp_widget_label_has(&ssf1, "mp_sf_dd", "OPL3 FM (Built-in)"));
    MP_CHECK(mp_widget_exists(&ssf1, "mp_sf_set_def"));
    MP_CHECK(mp_audit_ok(&ssf1));
    MP_CHECK(mp_click_widget(&ssf1, "ln_2"));
    MP_CHECK(mp_step(&ssf1, 4));
    MP_CHECK(mp_key(&ssf1, "space"));
    MP_CHECK(mp_step(&ssf1, 2));
    MP_CHECK(mp_state_contains(&ssf1, "title_buf", "02_midi_beta.mid"));
    MP_CHECK(mp_widget_label_has(&ssf1, "mp_sf_dd", "Default (AutoGM)"));
    MP_CHECK(mp_click_widget(&ssf1, "mp_sf_dd"));
    MP_CHECK(mp_step(&ssf1, 2));
    MP_CHECK(mp_click_widget(&ssf1, "mp_sf_dd:+ Add SoundFont..."));
    MP_CHECK(mp_step(&ssf1, 3));
    MP_CHECK(mp_widget_exists(&ssf1, "mp_sfp_path"));
    MP_CHECK(mp_click_widget(&ssf1, "mp_sfp_path"));
    MP_CHECK(mp_step(&ssf1, 1));
    mp_ctrl_key(&ssf1, "a");
    MP_CHECK(mp_key(&ssf1, "backspace"));
    MP_CHECK(mp_input_text(&ssf1, "%s", sf_custom_file));
    MP_CHECK(mp_step(&ssf1, 4));
    MP_CHECK(mp_audit_ok(&ssf1));
    MP_CHECK(mp_click_widget(&ssf1, "mp_sfp_add"));
    MP_CHECK(mp_step(&ssf1, 4));
    MP_CHECK(mp_widget_label_has(&ssf1, "mp_sf_dd", "CustomBrass"));
    mp_ctrl_key(&ssf1, "z");
    MP_CHECK(mp_step(&ssf1, 4));
    MP_CHECK(mp_widget_label_has(&ssf1, "mp_sf_dd", "Default (AutoGM)"));
    mp_ctrl_key(&ssf1, "y");
    MP_CHECK(mp_step(&ssf1, 4));
    MP_CHECK(mp_widget_label_has(&ssf1, "mp_sf_dd", "CustomBrass"));
    mp_ctrl_key(&ssf1, "p");
    MP_CHECK(mp_step(&ssf1, 2));
    MP_CHECK(mp_input_text(&ssf1, "MIDI SoundFonts"));
    MP_CHECK(mp_step(&ssf1, 2));
    MP_CHECK(mp_key(&ssf1, "enter"));
    MP_CHECK(mp_step(&ssf1, 3));
    MP_CHECK(mp_widget_exists(&ssf1, "mp_sf_def_dd") && mp_widget_exists(&ssf1, "mp_sfm_filter"));
    MP_CHECK(mp_audit_ok(&ssf1));
    mp_ctrl_key(&ssf1, "f");
    MP_CHECK(mp_step(&ssf1, 1));
    MP_CHECK(mp_input_text(&ssf1, "cbrs"));
    MP_CHECK(mp_step(&ssf1, 2));
    MpWidgets w;
    MP_CHECK(mp_widgets(&ssf1, &w));
    i32 sf_btn_count = 0;
    b32 custom_btn = 0;
    for (i32 i = 0; i < w.count; i++) {
        if (cstr_starts_with(w.items[i].key, "mp_sfb_")) {
            sf_btn_count++;
            if (cstr_find(w.items[i].label, "CustomBrass")) custom_btn = 1;
        }
    }
    MP_CHECK(sf_btn_count == 1 && custom_btn);
    MP_CHECK(mp_widget(&w, "mp_sfx_0") != NULL);
    MP_CHECK(mp_key(&ssf1, "esc"));
    MP_CHECK(mp_step(&ssf1, 2));
    MP_CHECK(mp_state_eq(&ssf1, "modal", "4"));
    MP_CHECK(mp_state_eq_unquoted(&ssf1, "sf_filter_buf", ""));
    i32 sf_count_before = count_widget_prefix(&ssf1, "mp_sfb_");
    MP_CHECK(sf_count_before >= 1);
    MP_CHECK(mp_click_widget(&ssf1, "mp_sfx_0"));
    MP_CHECK(mp_step(&ssf1, 3));
    MP_CHECK(count_widget_prefix(&ssf1, "mp_sfb_") == sf_count_before - 1);
    MP_CHECK(mp_state_contains(&ssf1, "toast_text", "Removed SoundFont"));
    mp_ctrl_key(&ssf1, "z");
    MP_CHECK(mp_step(&ssf1, 3));
    MP_CHECK(count_widget_prefix(&ssf1, "mp_sfb_") == sf_count_before);
    mp_ctrl_key(&ssf1, "y");
    MP_CHECK(mp_step(&ssf1, 3));
    MP_CHECK(count_widget_prefix(&ssf1, "mp_sfb_") == sf_count_before - 1);
    mp_ctrl_key(&ssf1, "z");
    MP_CHECK(mp_step(&ssf1, 3));
    MP_CHECK(mp_click_widget(&ssf1, "mp_sfm_done"));
    MP_CHECK(mp_step(&ssf1, 2));
    MP_CHECK(mp_stop(&ssf1));

    MP_CHECK(mp_pathf(sf_ini, sizeof(sf_ini), "%s/musicplayer/state.ini", sf_state));
    MP_CHECK(mp_file_contains(sf_ini, "sf\t") && mp_file_contains(sf_ini, "CustomBrass.sf2"));
    MP_CHECK(mp_file_contains(sf_ini, "sft\t") && mp_file_contains(sf_ini, "@opl3"));

    char sf_healed[1024];
    MP_CHECK(mp_pathf(sf_healed, sizeof(sf_healed), "%s/CustomBrass_Moved.sf2", sf_dir));
    MP_CHECK(os_file_rename(sf_custom_file, sf_healed));
    MpSession ssf2;
    MP_CHECK(mp_start(&ssf2, &env_sf0));
    MP_CHECK(mp_wait_scan(&ssf2, 3));
    b32 healed_ready = 0;
    for (i32 i = 0; i < 100; i++) {
        MP_CHECK(mp_step(&ssf2, 2));
        if (mp_widget_label_has(&ssf2, "mp_sf_dd", "CustomBrass_Moved")) {
            healed_ready = 1;
            break;
        }
        os_sleep_ms(20);
    }
    MP_CHECK(healed_ready);
    MP_CHECK(mp_click_widget(&ssf2, "ln_1"));
    MP_CHECK(mp_step(&ssf2, 4));
    MP_CHECK(mp_state_contains(&ssf2, "title_buf", "01_midi_alpha.mid"));
    MP_CHECK(mp_widget_label_has(&ssf2, "mp_sf_dd", "OPL3 FM (Built-in)"));
    MP_CHECK_HAS(mp_cmd(&ssf2, "input mouse-back"), "OK");
    MP_CHECK(mp_step(&ssf2, 4));
    MP_CHECK(mp_state_contains(&ssf2, "title_buf", "02_midi_beta.mid"));
    MP_CHECK_HAS(mp_cmd(&ssf2, "input mouse-forward"), "OK");
    MP_CHECK(mp_step(&ssf2, 4));
    MP_CHECK(mp_state_contains(&ssf2, "title_buf", "01_midi_alpha.mid"));

    char sf_drop_file[1024];
    MP_CHECK(mp_pathf(sf_drop_file, sizeof(sf_drop_file), "%s/DroppedOrgan.sf2", sf_ext_dir));
    MP_CHECK(mp_fx_write_minimal_sf2(sf_drop_file, "DroppedOrgan", 659.25));
    MP_CHECK_HAS(mp_cmd(&ssf2, "input drop-at 420 260 %s", sf_drop_file), "handled=1");
    MP_CHECK(mp_step(&ssf2, 2));
    MP_CHECK(mp_state_f64(&ssf2, "sf_fly_t") > 0.0);
    MP_CHECK(mp_state_contains(&ssf2, "toast_badge", "DroppedOrgan"));
    MP_CHECK(mp_state_eq_unquoted(&ssf2, "toast_text", ""));
    MP_CHECK(mp_audit_ok(&ssf2));
    mp_ctrl_key(&ssf2, "p");
    MP_CHECK(mp_step(&ssf2, 2));
    MP_CHECK(mp_input_text(&ssf2, "MIDI SoundFonts"));
    MP_CHECK(mp_step(&ssf2, 2));
    MP_CHECK(mp_key(&ssf2, "enter"));
    MP_CHECK(mp_step(&ssf2, 3));
    mp_ctrl_key(&ssf2, "f");
    MP_CHECK(mp_step(&ssf2, 1));
    MP_CHECK(mp_input_text(&ssf2, "DroppedOrgan"));
    MP_CHECK(mp_step(&ssf2, 2));
    MP_CHECK(mp_click_widget(&ssf2, "mp_sfx_0"));
    MP_CHECK(mp_step(&ssf2, 3));
    MP_CHECK(mp_click_widget(&ssf2, "mp_sfm_done"));
    MP_CHECK(mp_step(&ssf2, 2));
    MP_CHECK_HAS(mp_cmd(&ssf2, "input drop-at 420 260 %s", sf_drop_file), "handled=1");
    MP_CHECK(mp_step(&ssf2, 3));
    MP_CHECK(mp_click_widget(&ssf2, "mp_sf_dd"));
    MP_CHECK(mp_step(&ssf2, 2));
    MP_CHECK(mp_widgets(&ssf2, &w));
    i32 organ_hits = 0;
    for (i32 i = 0; i < w.count; i++) {
        if (cstr_starts_with(w.items[i].key, "mp_sf_dd:") &&
            cstr_find(w.items[i].label, "DroppedOrgan")) organ_hits++;
    }
    MP_CHECK(organ_hits == 1);
    MP_CHECK(mp_key(&ssf2, "esc"));
    MP_CHECK(mp_step(&ssf2, 2));

    MP_CHECK(mp_click_widget(&ssf2, "ln_0"));
    MP_CHECK(mp_step(&ssf2, 4));
    char nonmidi_file[1024];
    MP_CHECK(mp_pathf(nonmidi_file, sizeof(nonmidi_file), "%s/NonMidiPiano.sf2", sf_ext_dir));
    MP_CHECK(mp_fx_write_minimal_sf2(nonmidi_file, "NonMidiPiano", 523.25));
    MP_CHECK_HAS(mp_cmd(&ssf2, "input drop-at 360 220 %s", nonmidi_file), "handled=1");
    MP_CHECK(mp_step(&ssf2, 2));
    MP_CHECK(mp_state_contains(&ssf2, "toast_text", "NonMidiPiano"));
    MpTexts tt;
    MP_CHECK(mp_texts(&ssf2, &tt));
    b32 toast_found = 0;
    for (i32 i = 0; i < tt.count; i++) {
        if (cstr_find(tt.items[i].text, "NonMidiPiano") &&
            cstr_find(tt.items[i].text, "SoundFont added") && tt.items[i].x > 640) {
            toast_found = 1;
        }
    }
    MP_CHECK(toast_found);
    MP_CHECK(mp_audit_ok(&ssf2));

    char mixed_dir[1024];
    char mixed_txt[1024];
    char mixed_sf[1024];
    MP_CHECK(mp_pathf(mixed_dir, sizeof(mixed_dir), "%s/mixed_drop", root));
    MP_CHECK(os_dir_ensure(mixed_dir));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/song_one.wav", mixed_dir));
    MP_CHECK(mp_fx_write_wav(p, 0.5, 440.0));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/song_two.wav", mixed_dir));
    MP_CHECK(mp_fx_write_wav(p, 0.5, 554.37));
    MP_CHECK(mp_pathf(mixed_sf, sizeof(mixed_sf), "%s/HoverFont.sf2", mixed_dir));
    MP_CHECK(mp_fx_write_minimal_sf2(mixed_sf, "HoverFont", 587.33));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/readme.txt", mixed_dir));
    MP_CHECK(mp_write_text(p, "not music"));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/cover.jpg", mixed_dir));
    const u8 fake_jpg[] = {0xFFu, 0xD8u, 0xFFu, 0xE0u, 'f', 'a', 'k', 'e', 'j', 'p', 'g'};
    MP_CHECK(mp_write_file(p, fake_jpg, sizeof(fake_jpg)));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/notes.pdf", mixed_dir));
    MP_CHECK(mp_write_text(p, "%PDF-1.4 fake"));
    char join[32768];
    MP_CHECK_HAS(mp_cmd(&ssf2, "input drag-hover 200 300 %s", mixed_dir), "OK");
    MP_CHECK(mp_step(&ssf2, 2));
    MP_CHECK(mp_texts_join(&ssf2, join, sizeof(join)));
    MP_CHECK(cstr_find(join, "Switch Library to \"mixed_drop\""));
    MP_CHECK(cstr_find(join, "2 audio files") && cstr_find(join, "HoverFont") &&
             cstr_find(join, "3 non-audio files will be skipped"));
    MP_CHECK(mp_audit_ok(&ssf2));
    MP_CHECK_HAS(mp_cmd(&ssf2, "input drag-hover 1050 300 %s", mixed_dir), "OK");
    MP_CHECK(mp_step(&ssf2, 2));
    MP_CHECK(mp_texts_join(&ssf2, join, sizeof(join)));
    MP_CHECK(cstr_find(join, "Queue Folder \"mixed_drop\" in Playlist"));
    MP_CHECK(cstr_find(join, "2 audio files") && cstr_find(join, "HoverFont") &&
             cstr_find(join, "3 non-audio files will be skipped"));
    MP_CHECK(mp_audit_ok(&ssf2));
    MP_CHECK_HAS(mp_cmd(&ssf2, "input drag-hover 500 300 %s", mixed_sf), "OK");
    MP_CHECK(mp_step(&ssf2, 2));
    MP_CHECK(mp_texts_join(&ssf2, join, sizeof(join)));
    MP_CHECK(cstr_find(join, "SOUNDFONT") && cstr_find(join, "Add SoundFont") &&
             cstr_find(join, "HoverFont"));
    MP_CHECK(mp_audit_ok(&ssf2));
    char bad_txt[1024];
    char bad_pdf[1024];
    MP_CHECK(mp_pathf(bad_txt, sizeof(bad_txt), "%s/readme.txt", mixed_dir));
    MP_CHECK(mp_pathf(bad_pdf, sizeof(bad_pdf), "%s/notes.pdf", mixed_dir));
    MP_CHECK_HAS(mp_cmd(&ssf2, "input drag-hover 500 300 %s|%s", bad_txt, bad_pdf), "OK");
    MP_CHECK(mp_step(&ssf2, 2));
    MP_CHECK(mp_texts_join(&ssf2, join, sizeof(join)));
    MP_CHECK(cstr_find(join, "UNSUPPORTED") && cstr_find(join, "2 unsupported files will be ignored"));
    MP_CHECK(mp_audit_ok(&ssf2));
    MP_CHECK_HAS(mp_cmd(&ssf2, "input drag-hover 1050 300"), "OK");
    MP_CHECK(mp_step(&ssf2, 2));
    MP_CHECK(mp_texts_has(&ssf2, "Queue Folders or Songs in Playlist"));
    MP_CHECK(mp_audit_ok(&ssf2));
    MP_CHECK_HAS(mp_cmd(&ssf2, "input drag-leave"), "OK");
    MP_CHECK(mp_step(&ssf2, 2));
    MP_CHECK(!mp_texts_has(&ssf2, "Queue Folders or Songs in Playlist"));
    MP_CHECK_HAS(mp_cmd(&ssf2, "input drop-at 1050 300 %s", mixed_dir), "handled=1");
    MP_CHECK(mp_step(&ssf2, 4));
    MP_CHECK(mp_texts_join(&ssf2, join, sizeof(join)));
    MP_CHECK(cstr_find(join, "song_one.wav") && cstr_find(join, "song_two.wav"));
    MP_CHECK(!cstr_find(join, "readme.txt") && !cstr_find(join, "cover.jpg") &&
             !cstr_find(join, "notes.pdf"));
    MP_CHECK(mp_audit_ok(&ssf2));
    MP_CHECK(mp_click_widget(&ssf2, "ln_1"));
    MP_CHECK(mp_step(&ssf2, 3));
    char bad_sf[1024];
    MP_CHECK(mp_pathf(bad_sf, sizeof(bad_sf), "%s/CorruptTrunc.sf2", sf_ext_dir));
    static const u8 corrupt_sf[] = "RIFF\040\0\0\0sfbkLIST\004\0\0\0pdta\xFF\xFF\xFF\xFF";
    MP_CHECK(mp_write_file(bad_sf, corrupt_sf, sizeof(corrupt_sf) - 1u));
    MP_CHECK_HAS(mp_cmd(&ssf2, "input drop %s", bad_sf), "OK");
    MP_CHECK(mp_step(&ssf2, 4));
    MP_CHECK(mp_audit_ok(&ssf2));
    if (os_file_exists("/usr/share/sounds/sf2/TimGM6mb.sf2")) {
        MP_CHECK_HAS(mp_cmd(&ssf2, "input drop /usr/share/sounds/sf2/TimGM6mb.sf2"), "OK");
        MP_CHECK(mp_step(&ssf2, 4));
        MP_CHECK(mp_widget_label_has(&ssf2, "mp_sf_dd", "TimGM6mb"));
    }
    (void)mixed_txt;
    MP_CHECK(mp_stop(&ssf2));
    return 1;
}

static b32 make_base_files(const char *root, const char *tag, char *mdir, usize mcap,
                           char *sdir, usize scap) {
    char p[1024];
    MP_CHECK(mp_pathf(mdir, mcap, "%s/music_%s", root, tag));
    MP_CHECK(mp_pathf(sdir, scap, "%s/state_%s", root, tag));
    MP_CHECK(os_dir_ensure(mdir));
    MP_CHECK(os_dir_ensure(sdir));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/alpha_track.wav", mdir));
    MP_CHECK(mp_fx_write_wav(p, 3.0, 261.6));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/Кириллица_трек.wav", mdir));
    MP_CHECK(mp_fx_write_wav(p, 5.0, 329.6));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/日本語曲.wav", mdir));
    MP_CHECK(mp_fx_write_wav(p, 4.0, 440.0));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/sub/raw_clip.pcm", mdir));
    MP_CHECK(mp_fx_write_pcm(p, 2.0, 523.2, 48000u, 0.0, 0.0));
    return 1;
}

static b32 tags_i18n_scene(const char *root) {
    char mdir_i18n[1024];
    char sdir_i18n[1024];
    char mdir_os[1024];
    char sdir_os[1024];
    char state_i18n[1024];
    char state_os[1024];
    MP_CHECK(make_base_files(root, "i18n", mdir_i18n, sizeof(mdir_i18n),
                             sdir_i18n, sizeof(sdir_i18n)));
    MP_CHECK(mp_pathf(state_i18n, sizeof(state_i18n), "%s/musicplayer/state.ini", sdir_i18n));
    MpEnv env_i18n;
    mp_env_init(&env_i18n, root, mdir_i18n, sdir_i18n);
    MpSession si;
    MpWidgets w;
    char join[32768];
    MP_CHECK(mp_start(&si, &env_i18n));
    MP_CHECK(mp_wait_scan(&si, 4));
    MP_CHECK(mp_click_widget(&si, "mp_options_btn"));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_widget_exists(&si, "mp_lang_dd"));
    MP_CHECK(mp_widget_label_eq(&si, "mp_lang_dd", "English"));
    MP_CHECK(mp_click_widget(&si, "mp_lang_dd"));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_widgets(&si, &w));
    const MpWidget *ja_opt = NULL;
    for (i32 i = 0; i < w.count; i++) {
        if (cstr_eq(w.items[i].key, "mp_lang_dd:日本語")) ja_opt = &w.items[i];
    }
    MP_CHECK(ja_opt != NULL);
    i32 ja_x = ja_opt->cx;
    i32 ja_y = ja_opt->cy;
    MP_CHECK(mp_move(&si, ja_x, ja_y));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_texts_join(&si, join, sizeof(join)));
    MP_CHECK(cstr_find(join, "ライブラリ") && cstr_find(join, "プレイリスト"));
    MP_CHECK(mp_audit_ok(&si));
    MP_CHECK(mp_key(&si, "esc"));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_texts_join(&si, join, sizeof(join)));
    MP_CHECK(cstr_find(join, "Music (") && cstr_find(join, "Playlist ("));
    MP_CHECK(mp_key(&si, "esc"));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_click_widget(&si, "mp_cmd_btn"));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_input_text(&si, "Language"));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_widget_exists(&si, "mp_m_pal__dd1010"));
    MP_CHECK(mp_click_widget(&si, "mp_m_pal__dd1010"));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_click_widget(&si, "mp_m_pal__dd1010:日本語"));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_texts_join(&si, join, sizeof(join)));
    MP_CHECK(cstr_find(join, "コマンドパレット") && cstr_find(join, "設定: 表示言語"));
    MP_CHECK(mp_audit_ok(&si));
    MP_CHECK(mp_key(&si, "esc"));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_click_widget(&si, "mp_options_btn"));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_widget_label_eq(&si, "mp_theme_dd", "スレートダーク"));
    MP_CHECK(mp_click_widget(&si, "mp_theme_dd"));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_widgets(&si, &w));
    const char *ja_themes[] = {"スレートダーク", "ペーパーライト", "ミッドナイト",
                               "ハイコントラスト"};
    for (i32 i = 0; i < 4; i++) {
        char key[128];
        cstr_fmt(key, sizeof(key), "mp_theme_dd:%s", ja_themes[i]);
        MP_CHECK(mp_widget(&w, key) != NULL);
    }
    MP_CHECK(mp_audit_ok(&si));
    MP_CHECK(mp_key(&si, "esc"));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_key(&si, "esc"));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_widgets(&si, &w));
    const char *tip_keys[] = {"mp_options_btn", "mp_loop", "mp_open_folder", "mp_filter"};
    const char *tip_vals[] = {"オプション", "リピート", "音楽フォルダを開く", "曲を検索"};
    for (i32 i = 0; i < 4; i++) {
        const MpWidget *tw = mp_widget(&w, tip_keys[i]);
        MP_CHECK(tw != NULL);
        i32 tx = tw->cx;
        i32 ty = tw->cy;
        MP_CHECK(mp_move(&si, tx, ty));
        MP_CHECK(mp_step_dt(&si, 40, 20.0) != NULL);
        MP_CHECK_HAS(mp_cmd(&si, "dump tooltip"), tip_vals[i]);
    }
    MP_CHECK(mp_audit_ok(&si));
    MP_CHECK(mp_click_widget(&si, "mp_help_btn"));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_texts_join(&si, join, sizeof(join)));
    MP_CHECK(cstr_find(join, "クイックガイド") && cstr_find(join, "再生操作"));
    MP_CHECK(mp_widgets(&si, &w));
    const MpWidget *hclose = mp_widget(&w, "mp_m_help__close");
    MP_CHECK(hclose != NULL);
    i32 hcx = hclose->cx;
    i32 hcy = hclose->cy;
    MP_CHECK(mp_move(&si, hcx, hcy));
    MP_CHECK(mp_step_dt(&si, 40, 20.0) != NULL);
    MP_CHECK_HAS(mp_cmd(&si, "dump tooltip"), "閉じる");
    MP_CHECK(mp_audit_ok(&si));
    MP_CHECK(mp_key(&si, "esc"));
    MP_CHECK(mp_step(&si, 2));
    mp_ctrl_key(&si, "z");
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_texts_has(&si, "Music ("));
    mp_ctrl_key(&si, "y");
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_texts_has(&si, "ライブラリ"));

    /* Localized song context menu and details modal labels. */
    MP_CHECK(mp_widgets(&si, &w));
    const MpWidget *ja_row = mp_widget(&w, "ln_0");
    MP_CHECK(ja_row != NULL);
    i32 ja_rx = ja_row->cx;
    i32 ja_ry = ja_row->cy;
    MP_CHECK(mp_rclick_at(&si, ja_rx, ja_ry));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_widget_label_eq(&si, "mp_ctx_show", "フォルダで表示"));
    MP_CHECK(mp_widget_label_eq(&si, "mp_ctx_details", "詳細"));
    MP_CHECK(mp_audit_ok(&si));
    MP_CHECK(mp_click_widget(&si, "mp_ctx_details"));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_state_eq(&si, "modal", "8"));
    MP_CHECK(mp_widget_label_eq(&si, "mp_dt_close", "閉じる"));
    MP_CHECK(mp_texts_has(&si, "詳細"));
    MP_CHECK(mp_texts_has(&si, "ファイル名"));
    MP_CHECK(mp_texts_has(&si, "場所"));
    MP_CHECK(mp_texts_has(&si, "形式"));
    MP_CHECK(mp_texts_has(&si, "サイズ"));
    MP_CHECK(mp_texts_has(&si, "サンプルレート"));
    MP_CHECK(mp_audit_ok(&si));
    MP_CHECK(mp_key(&si, "esc"));
    MP_CHECK(mp_step(&si, 2));
    MP_CHECK(mp_state_eq(&si, "modal", "0"));
    MP_CHECK(mp_stop(&si));
    MP_CHECK(mp_file_contains(state_i18n, "lang\tja"));
    MpSession si2;
    MP_CHECK(mp_start(&si2, &env_i18n));
    MP_CHECK(mp_wait_scan(&si2, 4));
    MP_CHECK(mp_texts_has(&si2, "ライブラリ"));
    MP_CHECK(mp_audit_ok(&si2));
    MP_CHECK(mp_stop(&si2));

    MP_CHECK(make_base_files(root, "i18n_os", mdir_os, sizeof(mdir_os),
                             sdir_os, sizeof(sdir_os)));
    MP_CHECK(mp_pathf(state_os, sizeof(state_os), "%s/musicplayer/state.ini", sdir_os));
    MpEnv env_os;
    mp_env_init(&env_os, root, mdir_os, sdir_os);
    MpEnv env_ja = env_os;
    mp_env_add(&env_ja, "LC_ALL=ja_JP.UTF-8");
    MpSession sos;
    MP_CHECK(mp_start(&sos, &env_ja));
    MP_CHECK(mp_wait_scan(&sos, 4));
    MP_CHECK(mp_texts_has(&sos, "ライブラリ"));
    MP_CHECK(mp_click_widget(&sos, "mp_shuffle"));
    MP_CHECK(mp_step(&sos, 2));
    if (os_file_exists(state_os)) {
        MP_CHECK(!mp_file_contains(state_os, "\nlang\t"));
    }
    MP_CHECK(mp_click_widget(&sos, "mp_options_btn"));
    MP_CHECK(mp_step(&sos, 2));
    MP_CHECK(mp_click_widget(&sos, "mp_lang_dd"));
    MP_CHECK(mp_step(&sos, 2));
    MP_CHECK(mp_click_widget(&sos, "mp_lang_dd:English"));
    MP_CHECK(mp_step(&sos, 2));
    MP_CHECK(mp_widget_label_eq(&sos, "mp_lang_dd", "English"));
    MP_CHECK(mp_stop(&sos));
    MP_CHECK(mp_file_contains(state_os, "lang\ten"));
    MpSession sos2;
    MP_CHECK(mp_start(&sos2, &env_ja));
    MP_CHECK(mp_wait_scan(&sos2, 4));
    MP_CHECK(mp_texts_has(&sos2, "Music ("));
    MP_CHECK(mp_stop(&sos2));
    return 1;
}

static b32 tags_scroll_scene(const char *root) {
    char mdir[1024];
    char sdir[1024];
    char p[1024];
    MP_CHECK(mp_pathf(mdir, sizeof(mdir), "%s/scroll_music", root));
    MP_CHECK(mp_pathf(sdir, sizeof(sdir), "%s/scroll_state", root));
    MP_CHECK(os_dir_ensure(mdir));
    MP_CHECK(os_dir_ensure(sdir));

    MpBuf body;
    MemoryZeroStruct(&body);
    id3_text(&body, 0, "TIT2", 0x03u, "Scroll Track");
    id3_text(&body, 0, "TPE1", 0x03u, "Scroll Artist");
    for (i32 i = 0; i < 12; ++i) {
        char key[16];
        char val[16];
        cstr_fmt(key, sizeof(key), "tag%d", i);
        cstr_fmt(val, sizeof(val), "value%d", i);
        id3_txxx(&body, 0, key, val);
    }
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/scroll.mp3", mdir));
    MP_CHECK(mp_fx_write_tagged_mp3(p, 3, &body));
    mp_buf_free(&body);

    MpEnv env;
    mp_env_init(&env, root, mdir, sdir);
    MpSession s;
    MpWidgets w;
    MP_CHECK(mp_start_size(&s, &env, "800x400"));
    MP_CHECK(mp_wait_scan(&s, 1));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_audit_ok(&s));

    MP_CHECK(mp_click_widget(&s, "mp_options_btn"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_click_widget(&s, "mp_font_dd"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_click_widget(&s, "mp_font_dd:22 px"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_key(&s, "esc"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_eq(&s, "font_idx", "8"));

    /* Column menu overflows at 22 px on an 800x400 viewport; wheel and keys scroll it. */
    MP_CHECK(mp_widgets(&s, &w));
    const MpWidget *hdr = mp_widget(&w, "mp_sort_tag_name");
    MP_CHECK(hdr != NULL);
    i32 hx = hdr->cx;
    i32 hy = hdr->cy;
    MP_CHECK(mp_rclick_at(&s, hx, hy));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_widget_exists(&s, "mp_cm_filename"));
    MP_CHECK(mp_widgets(&s, &w));
    const MpWidget *cm_fn = mp_widget(&w, "mp_cm_filename");
    MP_CHECK(cm_fn != NULL && cm_fn->h >= 32);
    MP_CHECK(mp_audit_ok(&s));
    MP_CHECK(mp_state_f64(&s, "col_menu_scroll_px") == 0.0);
    MP_CHECK(mp_move(&s, hx, hy + 80));
    MP_CHECK(mp_scroll(&s, 0, -10));
    MP_CHECK(mp_step(&s, 8));
    MP_CHECK(mp_state_f64(&s, "col_menu_scroll_px") > 0.5);
    MP_CHECK(mp_widget_exists(&s, "mp_cm_x_7"));
    MP_CHECK(mp_audit_ok(&s));
    MP_CHECK(mp_key(&s, "home"));
    MP_CHECK(mp_step(&s, 4));
    MP_CHECK(mp_state_f64(&s, "col_menu_scroll_target") < 0.5);
    MP_CHECK(mp_cmd(&s, "input mouse-back") != NULL);
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(!mp_widget_exists(&s, "mp_cm_filename"));
    MP_CHECK(mp_state_eq(&s, "font_idx", "8"));

    /* Song menu scales with the user font size; details modal scrolls and obeys undo/redo. */
    MP_CHECK(mp_widgets(&s, &w));
    const MpWidget *row0 = mp_widget(&w, "ln_0");
    MP_CHECK(row0 != NULL);
    i32 rx = row0->cx;
    i32 ry = row0->cy;
    MP_CHECK(mp_rclick_at(&s, rx, ry));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_widgets(&s, &w));
    const MpWidget *show = mp_widget(&w, "mp_ctx_show");
    MP_CHECK(show != NULL && show->h >= 32);
    MP_CHECK(mp_cmd(&s, "input nav back") != NULL);
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(!mp_widget_exists(&s, "mp_ctx_details"));
    MP_CHECK(mp_state_eq(&s, "font_idx", "8"));
    MP_CHECK(mp_rclick_at(&s, rx, ry));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_click_widget(&s, "mp_ctx_details"));
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_eq(&s, "modal", "8"));
    MP_CHECK(mp_widgets(&s, &w));
    const MpWidget *fnv = mp_widget(&w, "mp_dt_fn_v");
    MP_CHECK(fnv != NULL && fnv->h >= 34);
    MP_CHECK(mp_audit_ok(&s));
    MP_CHECK(mp_move(&s, 400, 200));
    MP_CHECK(mp_scroll(&s, 0, -10));
    MP_CHECK(mp_step(&s, 3));
    MP_CHECK(mp_state_f64(&s, "details_scroll_px") > 0.5);
    MP_CHECK(mp_audit_ok(&s));
    MP_CHECK(mp_key(&s, "home"));
    MP_CHECK(mp_step(&s, 4));
    mp_ctrl_key(&s, "z");
    MP_CHECK(mp_state_eq(&s, "font_idx", "3"));
    MP_CHECK(mp_widgets(&s, &w));
    fnv = mp_widget(&w, "mp_dt_fn_v");
    MP_CHECK(fnv != NULL && fnv->h <= 24);
    MP_CHECK(mp_audit_ok(&s));
    mp_ctrl_key(&s, "y");
    MP_CHECK(mp_state_eq(&s, "font_idx", "8"));
    MP_CHECK(mp_widgets(&s, &w));
    fnv = mp_widget(&w, "mp_dt_fn_v");
    MP_CHECK(fnv != NULL && fnv->h >= 34);
    MP_CHECK(mp_cmd(&s, "input mouse-back") != NULL);
    MP_CHECK(mp_step(&s, 2));
    MP_CHECK(mp_state_eq(&s, "modal", "0"));
    MP_CHECK(mp_state_eq(&s, "font_idx", "8"));
    MP_CHECK(mp_audit_ok(&s));
    MP_CHECK(mp_stop(&s));
    return 1;
}

typedef struct {
    const char *name;
    b32 (*run)(const char *root);
} TagCase;

int main(void) {
    char root[512];
    if (!os_temp_dir_create("fastc-mp-tags", root, sizeof(root))) return 1;
    const TagCase cases[] = {
        {"tags.columns", tags_columns_scene},
        {"tags.refresh", tags_refresh_scene},
        {"tags.formats", tags_formats_scene},
        {"tags.soundfonts", tags_soundfonts_scene},
        {"tags.i18n", tags_i18n_scene},
        {"tags.scroll", tags_scroll_scene},
    };
    b32 ok = 1;
    for (usize i = 0; i < ArrayCount(cases); i++) {
        u64 t0 = os_now_ns();
        if (!cases[i].run(root)) {
            os_stderr_fmt("MusicPlayer tags case failed: %s\n", cases[i].name);
            mp_abort_session();
            ok = 0;
            break;
        }
        os_stdout_fmt("tags case %s PASS (%.2f s)\n", cases[i].name,
                      (f64)(os_now_ns() - t0) / 1e9);
    }
    (void)os_dir_remove_tree(root);
    return ok ? 0 : 1;
}
