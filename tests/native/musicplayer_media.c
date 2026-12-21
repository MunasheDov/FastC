#include "mp_harness.h"
#include "mp_fixtures.h"

static f64 dfabs(f64 v) {
    return v < 0.0 ? -v : v;
}

static b32 media_external_scene(const char *root) {
    char mdir[1024];
    char sdir[1024];
    char ext_dir[1024];
    char ext_wav[1024];
    char state_file[1024];
    char f_erng[1024];
    char f_cyr[1024];
    char f_cjk[1024];
    char f_pcm[1024];
    MP_CHECK(mp_pathf(mdir, sizeof(mdir), "%s/music_dd", root));
    MP_CHECK(mp_pathf(sdir, sizeof(sdir), "%s/state_dd", root));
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
    MP_CHECK(mp_pathf(state_file, sizeof(state_file), "%s/musicplayer/state.ini", sdir));
    MP_CHECK(mp_pathf(ext_dir, sizeof(ext_dir), "%s/ext_drops", root));
    MP_CHECK(os_dir_ensure(ext_dir));
    MP_CHECK(mp_pathf(ext_wav, sizeof(ext_wav), "%s/pinned_bonus.wav", ext_dir));
    MP_CHECK(mp_fx_write_wav(ext_wav, 3.0, 523.25));
    char ext_abs[1024];
    MP_CHECK(os_path_realpath(ext_wav, ext_abs, sizeof(ext_abs)));

    MpEnv env;
    mp_env_init(&env, root, mdir, sdir);
    MpSession s2;
    MpWidgets w;
    MP_CHECK(mp_start(&s2, &env));
    MP_CHECK(mp_wait_scan(&s2, 4));
    MP_CHECK_HAS(mp_cmd(&s2, "input drop %s", ext_wav), "handled=1");
    MP_CHECK(mp_step(&s2, 3));
    MP_CHECK(mp_texts_has(&s2, "Music (5 "));
    MP_CHECK(mp_widget_row_exists(&s2, "ln_", "pinned_bonus.wav"));
    MP_CHECK_HAS(mp_cmd(&s2, "input drop %s", ext_wav), "handled=0");
    MP_CHECK(mp_step(&s2, 2));
    MP_CHECK(mp_texts_has(&s2, "Music (5 "));
    char er_key[64];
    MP_CHECK(mp_widget_row_key(&s2, "ln_", "pinned_bonus.wav", er_key, sizeof(er_key)));
    MP_CHECK(mp_click_widget(&s2, er_key));
    MP_CHECK(mp_step(&s2, 4));
    MP_CHECK(mp_state_contains(&s2, "title_buf", "pinned_bonus.wav"));
    MP_CHECK(mp_stop(&s2));
    char ext_line[1200];
    cstr_fmt(ext_line, sizeof(ext_line), "ext\t%s", ext_abs);
    MP_CHECK(mp_file_contains(state_file, ext_line));

    MpSession s2_ext;
    MP_CHECK(mp_start(&s2_ext, &env));
    MP_CHECK(mp_wait_scan(&s2_ext, 5));
    MP_CHECK(mp_widget_row_exists(&s2_ext, "ln_", "pinned_bonus.wav"));
    MP_CHECK(os_file_remove(ext_wav));
    MP_CHECK_HAS(mp_cmd(&s2_ext, "input verify-media"), "verify_submitted=1");
    b32 detected = 0;
    for (i32 i = 0; i < 25; i++) {
        MP_CHECK(mp_step(&s2_ext, 2));
        if (mp_texts_has(&s2_ext, "missing")) {
            detected = 1;
            break;
        }
        os_sleep_ms(20);
    }
    MP_CHECK(detected);
    MP_CHECK(mp_widget_exists(&s2_ext, "mp_miss_prune"));
    MP_CHECK(mp_audit_ok(&s2_ext));
    MP_CHECK(mp_widgets(&s2_ext, &w));
    const MpWidget *miss = mp_widget_row(&w, "ln_", "pinned_bonus.wav");
    MP_CHECK(miss != NULL);
    i32 missx = miss->cx;
    i32 missy = miss->cy;
    MP_CHECK(mp_click_at(&s2_ext, missx, missy));
    MP_CHECK(mp_step(&s2_ext, 3));
    MP_CHECK(mp_texts_has(&s2_ext, "File not found:"));
    MP_CHECK(mp_fx_write_wav(ext_wav, 3.0, 523.25));
    MP_CHECK(mp_click_at(&s2_ext, missx, missy));
    MP_CHECK(mp_step(&s2_ext, 4));
    MP_CHECK(mp_state_contains(&s2_ext, "title_buf", "pinned_bonus.wav"));
    MP_CHECK(!mp_widget_exists(&s2_ext, "mp_miss_prune"));
    MP_CHECK(os_file_remove(ext_wav));
    MP_CHECK_HAS(mp_cmd(&s2_ext, "input verify-media"), "verify_submitted=1");
    for (i32 i = 0; i < 25; i++) {
        MP_CHECK(mp_step(&s2_ext, 2));
        if (mp_widget_exists(&s2_ext, "mp_miss_prune")) break;
        os_sleep_ms(20);
    }
    MP_CHECK(mp_widget_exists(&s2_ext, "mp_miss_prune"));
    MP_CHECK(mp_click_widget(&s2_ext, "mp_miss_prune"));
    MP_CHECK(mp_step(&s2_ext, 3));
    MP_CHECK(!mp_widget_exists(&s2_ext, "mp_miss_prune"));
    MP_CHECK(!mp_widget_row_exists(&s2_ext, "ln_", "pinned_bonus.wav"));
    mp_ctrl_key(&s2_ext, "z");
    MP_CHECK(mp_step(&s2_ext, 2));
    MP_CHECK(mp_widget_exists(&s2_ext, "mp_miss_prune"));
    mp_ctrl_key(&s2_ext, "y");
    MP_CHECK(mp_step(&s2_ext, 2));
    MP_CHECK(!mp_widget_exists(&s2_ext, "mp_miss_prune"));

    char movable_ext[1024];
    char moved_dest[1024];
    MP_CHECK(mp_pathf(movable_ext, sizeof(movable_ext), "%s/moved_into_lib.wav", ext_dir));
    MP_CHECK(mp_pathf(moved_dest, sizeof(moved_dest), "%s/moved_into_lib.wav", mdir));
    MP_CHECK(mp_fx_write_wav(movable_ext, 2.0, 660.0));
    MP_CHECK_HAS(mp_cmd(&s2_ext, "input drop %s", movable_ext), "handled=1");
    MP_CHECK(mp_step(&s2_ext, 3));
    MP_CHECK(os_file_rename(movable_ext, moved_dest));
    MP_CHECK(mp_cmd(&s2_ext, "input verify-media") != NULL);
    b32 healed = 0;
    for (i32 i = 0; i < 25; i++) {
        MP_CHECK(mp_step(&s2_ext, 2));
        if (!mp_file_contains(state_file, "moved_into_lib.wav") &&
            !mp_widget_exists(&s2_ext, "mp_miss_prune")) {
            MP_CHECK(mp_widgets(&s2_ext, &w));
            i32 matches = 0;
            for (i32 r = 0; r < w.count; r++) {
                if (cstr_starts_with(w.items[r].key, "ln_") &&
                    cstr_find(w.items[r].label, "moved_into_lib.wav")) matches++;
            }
            if (matches == 1) {
                healed = 1;
                break;
            }
        }
        os_sleep_ms(20);
    }
    MP_CHECK(healed);
    MP_CHECK(os_file_remove(moved_dest));
    MP_CHECK(mp_cmd(&s2_ext, "input verify-media") != NULL);
    for (i32 i = 0; i < 25; i++) {
        MP_CHECK(mp_step(&s2_ext, 2));
        if (mp_widget_exists(&s2_ext, "mp_miss_prune")) break;
        os_sleep_ms(20);
    }
    MP_CHECK(mp_click_widget(&s2_ext, "mp_miss_prune"));
    MP_CHECK(mp_step(&s2_ext, 3));

    char album_dir[1024];
    char a1[1024];
    char a2[1024];
    MP_CHECK(mp_pathf(album_dir, sizeof(album_dir), "%s/dropped_album", root));
    MP_CHECK(os_dir_ensure(album_dir));
    MP_CHECK(mp_pathf(a1, sizeof(a1), "%s/01_intro.wav", album_dir));
    MP_CHECK(mp_pathf(a2, sizeof(a2), "%s/02_outro.wav", album_dir));
    MP_CHECK(mp_fx_write_wav(a1, 2.0, 440.0));
    MP_CHECK(mp_fx_write_wav(a2, 3.0, 554.37));
    MP_CHECK(mp_widgets(&s2_ext, &w));
    const MpWidget *pl_hdr = mp_widget(&w, "mp_pl_clr");
    MP_CHECK(pl_hdr != NULL);
    i32 pl_drop_x = pl_hdr->cx - 40;
    i32 pl_drop_y = pl_hdr->cy + 60;
    i32 pl_before_n = mp_widget_prefix_count(&w, "pn_");
    MP_CHECK(pl_before_n >= 0);
    MP_CHECK_HAS(mp_cmd(&s2_ext, "input drop-at %d %d %s", pl_drop_x, pl_drop_y, album_dir),
                 "handled=1");
    MP_CHECK(mp_step(&s2_ext, 3));
    MP_CHECK(mp_widget_row_exists(&s2_ext, "pn_", "01_intro.wav"));
    MP_CHECK(mp_widget_row_exists(&s2_ext, "pn_", "02_outro.wav"));
    MP_CHECK(mp_widget_row_exists(&s2_ext, "ln_", "alpha_track.wav"));
    mp_ctrl_key(&s2_ext, "z");
    MP_CHECK(mp_step(&s2_ext, 3));
    MP_CHECK(mp_widgets(&s2_ext, &w));
    MP_CHECK(mp_widget_prefix_count(&w, "pn_") == pl_before_n);
    MP_CHECK(!mp_widget_row_exists(&s2_ext, "pn_", "01_intro.wav"));
    mp_ctrl_key(&s2_ext, "y");
    MP_CHECK(mp_step(&s2_ext, 3));
    MP_CHECK(mp_widget_row_exists(&s2_ext, "pn_", "01_intro.wav"));
    MP_CHECK(mp_widget_row_exists(&s2_ext, "pn_", "02_outro.wav"));

    char intro_key[64];
    char alpha_key[64];
    MP_CHECK(mp_widget_row_key(&s2_ext, "ln_", "01_intro.wav", intro_key, sizeof(intro_key)));
    MP_CHECK(mp_widget_row_key(&s2_ext, "ln_", "alpha_track.wav", alpha_key, sizeof(alpha_key)));
    const char *intro_idx = cstr_find_char(intro_key, '_') + 1;
    const char *alpha_idx = cstr_find_char(alpha_key, '_') + 1;
    char lx_intro[64];
    char lx_alpha[64];
    cstr_fmt(lx_intro, sizeof(lx_intro), "lx_%s", intro_idx);
    cstr_fmt(lx_alpha, sizeof(lx_alpha), "lx_%s", alpha_idx);
    MP_CHECK(mp_widget_exists(&s2_ext, lx_intro));
    MP_CHECK(!mp_widget_exists(&s2_ext, lx_alpha));
    MP_CHECK(mp_audit_ok(&s2_ext));
    MP_CHECK(mp_click_widget(&s2_ext, lx_intro));
    MP_CHECK(mp_step(&s2_ext, 3));
    MP_CHECK(os_file_exists(a1));
    MP_CHECK(!mp_widget_row_exists(&s2_ext, "ln_", "01_intro.wav"));
    MP_CHECK(!mp_widget_row_exists(&s2_ext, "pn_", "01_intro.wav"));
    MP_CHECK(mp_state_contains(&s2_ext, "toast_text", "Removed added song"));
    MP_CHECK(mp_audit_ok(&s2_ext));
    mp_ctrl_key(&s2_ext, "z");
    MP_CHECK(mp_step(&s2_ext, 3));
    MP_CHECK(mp_widget_row_exists(&s2_ext, "ln_", "01_intro.wav"));
    mp_ctrl_key(&s2_ext, "y");
    MP_CHECK(mp_step(&s2_ext, 3));
    MP_CHECK(!mp_widget_row_exists(&s2_ext, "ln_", "01_intro.wav"));
    mp_ctrl_key(&s2_ext, "z");
    MP_CHECK(mp_step(&s2_ext, 3));
    char sub_dir[1024];
    MP_CHECK(mp_pathf(sub_dir, sizeof(sub_dir), "%s/sub", mdir));
    MP_CHECK_HAS(mp_cmd(&s2_ext, "input drop %s", sub_dir), "handled=1");
    MP_CHECK(mp_wait_scan(&s2_ext, 1));
    MP_CHECK(!mp_widget_row_exists(&s2_ext, "ln_", "01_intro.wav"));
    mp_ctrl_key(&s2_ext, "z");
    MP_CHECK(mp_wait_scan(&s2_ext, 6));
    MP_CHECK(mp_widget_row_exists(&s2_ext, "ln_", "alpha_track.wav"));
    mp_ctrl_key(&s2_ext, "y");
    MP_CHECK(mp_wait_scan(&s2_ext, 1));
    MP_CHECK(mp_stop(&s2_ext));
    return 1;
}

static b32 media_scroll_fast_scene(MpEnv *env_fast, f64 tgt_default) {
    MpSession s_fast;
    MP_CHECK(mp_start(&s_fast, env_fast));
    MP_CHECK(mp_wait_scan(&s_fast, 260));
    MP_CHECK(mp_move(&s_fast, 200, 300));
    MP_CHECK(mp_scroll(&s_fast, 0, -1));
    MP_CHECK(mp_step(&s_fast, 1));
    f64 tgt_fast = mp_state_f64(&s_fast, "lib_scroll_target");
    MP_CHECK(tgt_fast > tgt_default * 1.9);
    MP_CHECK(mp_stop(&s_fast));
    return 1;
}

static b32 media_big_scene(const char *root) {
    char big_dir[1024];
    char big_state[1024];
    MP_CHECK(mp_pathf(big_dir, sizeof(big_dir), "%s/big_music", root));
    MP_CHECK(mp_pathf(big_state, sizeof(big_state), "%s/big_state", root));
    MP_CHECK(os_dir_ensure(big_dir));
    MP_CHECK(os_dir_ensure(big_state));
    for (i32 i = 0; i < 260; i++) {
        char path[1200];
        MP_CHECK(mp_pathf(path, sizeof(path), "%s/track_%04d.wav", big_dir, i));
        MP_CHECK(mp_fx_write_tiny_8k_wav(path));
    }
    MpEnv env_big;
    mp_env_init(&env_big, root, big_dir, big_state);
    MpSession s3;
    MpWidgets w;
    MP_CHECK(mp_start(&s3, &env_big));
    MP_CHECK(mp_wait_scan(&s3, 260));
    MP_CHECK(mp_key(&s3, "home"));
    MP_CHECK(mp_step(&s3, 18));
    MP_CHECK(dfabs(mp_state_f64(&s3, "lib_scroll_px")) < 0.5);
    MP_CHECK(mp_move(&s3, 200, 300));
    MP_CHECK(mp_scroll(&s3, 0, -1));
    MP_CHECK(mp_step(&s3, 1));
    f64 px1 = mp_state_f64(&s3, "lib_scroll_px");
    f64 tgt1 = mp_state_f64(&s3, "lib_scroll_target");
    MP_CHECK(px1 > 0.5 && px1 < tgt1);
    MP_CHECK(mp_step(&s3, 20));
    f64 px_end = mp_state_f64(&s3, "lib_scroll_px");
    MP_CHECK(dfabs(px_end - tgt1) < 1.0);
    MpEnv env_fast = env_big;
    mp_env_add(&env_fast, "FASTC_SCROLL_LINES=7");
    if (!media_scroll_fast_scene(&env_fast, tgt1)) {
        (void)mp_stop(&s3);
        return 0;
    }
    MP_CHECK(mp_move(&s3, 200, 300));
    for (i32 i = 0; i < 55; i++) {
        MP_CHECK(mp_scroll(&s3, 0, -1));
        MP_CHECK(mp_step(&s3, 1));
    }
    MP_CHECK(mp_step(&s3, 18));
    MP_CHECK(mp_state_i32(&s3, "lib_scroll") >= 130);
    MP_CHECK(mp_key(&s3, "home"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_state_i32(&s3, "lib_scroll") == 0);
    MP_CHECK(mp_key(&s3, "pagedown"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_state_i32(&s3, "lib_scroll") >= 10);
    MP_CHECK(mp_key(&s3, "pageup"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_state_i32(&s3, "lib_scroll") == 0);
    MP_CHECK(mp_key(&s3, "end"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_state_i32(&s3, "lib_scroll") >= 200);
    MP_CHECK(mp_key(&s3, "home"));
    b32 have_rows = 0;
    for (i32 i = 0; i < 15; i++) {
        MP_CHECK(mp_step(&s3, 2));
        MP_CHECK(mp_widgets(&s3, &w));
        if (mp_widget(&w, "ln_0") && mp_widget(&w, "lg_0")) {
            have_rows = 1;
            break;
        }
    }
    MP_CHECK(have_rows);
    const MpWidget *ln0 = mp_widget(&w, "ln_0");
    const MpWidget *lg0 = mp_widget(&w, "lg_0");
    MP_CHECK(ln0 && lg0);
    i32 sb_x = ln0->x + ln0->w + 5;
    i32 sb_y_top = ln0->y + 10;
    i32 sb_y_mid = sb_y_top + 240;
    MP_CHECK(sb_x + 5 < lg0->x);
    MP_CHECK(mp_mousedown(&s3, sb_x, sb_y_top));
    MP_CHECK(mp_step(&s3, 1));
    MP_CHECK(mp_move(&s3, sb_x, sb_y_mid));
    MP_CHECK(mp_step(&s3, 1));
    MP_CHECK(mp_mouseup(&s3, sb_x, sb_y_mid));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_state_i32(&s3, "lib_scroll") > 40);
    MP_CHECK(mp_texts_has(&s3, "Playlist (0"));
    MP_CHECK(mp_click_widget(&s3, "ln_1"));
    MP_CHECK(mp_step(&s3, 3));
    char t_len[512];
    char t_date[512];
    MP_CHECK(mp_state_get(&s3, "title_buf", t_len, sizeof(t_len)));
    MP_CHECK(cstr_find(t_len, "track_"));
    MP_CHECK(mp_click_widget(&s3, "ln_2"));
    MP_CHECK(mp_step(&s3, 3));
    MP_CHECK(mp_state_get(&s3, "title_buf", t_date, sizeof(t_date)));
    MP_CHECK(cstr_find(t_date, "track_") && !cstr_eq(t_date, t_len));
    f64 vol0 = mp_state_f64(&s3, "volume");
    MP_CHECK(mp_key(&s3, "down"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_state_f64(&s3, "volume") < vol0 - 0.03);
    MP_CHECK(mp_key(&s3, "up"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(dfabs(mp_state_f64(&s3, "volume") - vol0) < 0.02);
    MP_CHECK(mp_key(&s3, "k"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_state_contains(&s3, "title_buf", "[Paused]"));
    MP_CHECK(mp_key(&s3, "k"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(!mp_state_contains(&s3, "title_buf", "[Paused]"));
    MP_CHECK(mp_key(&s3, "r"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_state_i32(&s3, "loop_mode") == 1);
    MP_CHECK(mp_key(&s3, "m"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_state_i32(&s3, "muted") == 1);
    MP_CHECK(mp_key(&s3, "/"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_input_text(&s3, "k"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_state_eq_unquoted(&s3, "filter_buf", "k"));
    MP_CHECK(!mp_state_contains(&s3, "title_buf", "[Paused]"));
    MP_CHECK(mp_key(&s3, "esc"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_key(&s3, "k"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_state_contains(&s3, "title_buf", "[Paused]"));
    MP_CHECK(mp_click_widget(&s3, "mp_options_btn"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_click_widget(&s3, "mp_font_dd"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_click_widget(&s3, "mp_font_dd:22 px"));
    MP_CHECK(mp_step(&s3, 3));
    MP_CHECK(mp_key(&s3, "esc"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_audit_ok(&s3));
    mp_ctrl_key(&s3, "p");
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_audit_ok(&s3));
    MP_CHECK(mp_key(&s3, "esc"));
    MP_CHECK(mp_step(&s3, 1));
    mp_ctrl_key(&s3, "o");
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_audit_ok(&s3));
    MP_CHECK(mp_key(&s3, "esc"));
    MP_CHECK(mp_step(&s3, 1));
    MP_CHECK(mp_click_widget(&s3, "mp_options_btn"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_click_widget(&s3, "mp_font_dd"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_click_widget(&s3, "mp_font_dd:14 px"));
    MP_CHECK(mp_step(&s3, 3));
    MP_CHECK(mp_key(&s3, "esc"));
    MP_CHECK(mp_step(&s3, 2));
    if (mp_widget_exists(&s3, "mp_flt_clr")) {
        MP_CHECK(mp_click_widget(&s3, "mp_flt_clr"));
        MP_CHECK(mp_step(&s3, 2));
    }
    MP_CHECK(mp_key(&s3, "home"));
    MP_CHECK(mp_step(&s3, 16));
    MP_CHECK(mp_widgets(&s3, &w));
    char t_a[256];
    char t_b[256];
    const MpWidget *ln0b = mp_widget(&w, "ln_0");
    const MpWidget *ln1b = mp_widget(&w, "ln_1");
    MP_CHECK(ln0b && ln1b);
    s8_copy_z(s8_from_cstr(mp_lstrip_arrow(ln0b->label)), t_a, sizeof(t_a));
    s8_copy_z(s8_from_cstr(mp_lstrip_arrow(ln1b->label)), t_b, sizeof(t_b));
    MP_CHECK(mp_click_widget(&s3, "ln_0"));
    MP_CHECK(mp_step(&s3, 3));
    MP_CHECK(mp_state_contains(&s3, "title_buf", t_a));
    MP_CHECK(mp_texts_has(&s3, "LIBRARY"));
    MP_CHECK(mp_click_widget(&s3, "ln_1"));
    MP_CHECK(mp_step(&s3, 3));
    MP_CHECK(mp_state_contains(&s3, "title_buf", t_b));
    mp_ctrl_key(&s3, "z");
    MP_CHECK(mp_state_contains(&s3, "title_buf", t_a));
    mp_ctrl_key(&s3, "y");
    MP_CHECK(mp_state_contains(&s3, "title_buf", t_b));
    MP_CHECK(mp_key(&s3, "k"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_state_contains(&s3, "title_buf", "[Paused]"));
    mp_ctrl_key(&s3, "z");
    MP_CHECK(!mp_state_contains(&s3, "title_buf", "[Paused]"));
    mp_ctrl_key(&s3, "y");
    MP_CHECK(mp_state_contains(&s3, "title_buf", "[Paused]"));
    MP_CHECK(mp_key(&s3, "k"));
    MP_CHECK(mp_step(&s3, 2));
    MP_CHECK(mp_click_widget(&s3, "lg_1"));
    MP_CHECK(mp_step(&s3, 3));
    MP_CHECK(mp_texts_has(&s3, "PLAYLIST"));
    MP_CHECK(mp_state_contains(&s3, "title_buf", t_b));
    mp_ctrl_key(&s3, "z");
    MP_CHECK(mp_texts_has(&s3, "LIBRARY"));
    MP_CHECK(mp_state_contains(&s3, "title_buf", t_b));
    mp_ctrl_key(&s3, "y");
    MP_CHECK(mp_texts_has(&s3, "PLAYLIST"));
    MP_CHECK(mp_click_widget(&s3, "lg_0"));
    MP_CHECK(mp_step(&s3, 3));
    MP_CHECK(mp_texts_has(&s3, "Playlist (2 "));
    MP_CHECK(mp_click_widget(&s3, "px_0"));
    MP_CHECK(mp_step(&s3, 3));
    MP_CHECK(mp_texts_has(&s3, "Playlist (1 "));
    MP_CHECK(mp_texts_has(&s3, "PLAYLIST"));
    MP_CHECK(mp_state_contains(&s3, "title_buf", t_a));
    mp_ctrl_key(&s3, "z");
    MP_CHECK(mp_texts_has(&s3, "Playlist (2 "));
    MP_CHECK(mp_state_contains(&s3, "title_buf", t_b));
    MP_CHECK(mp_move(&s3, 200, 300));
    MP_CHECK(mp_step(&s3, 1));
    MP_CHECK(mp_key(&s3, "end"));
    MP_CHECK(mp_step(&s3, 18));
    MP_CHECK(mp_state_i32(&s3, "lib_scroll") >= 200);
    MP_CHECK(mp_click_widget(&s3, "mp_pl_clr"));
    MP_CHECK(mp_step(&s3, 20));
    MP_CHECK(mp_texts_has(&s3, "LIBRARY"));
    MP_CHECK(mp_state_contains(&s3, "title_buf", t_b));
    MP_CHECK(mp_state_i32(&s3, "lib_scroll") <= 5);
    mp_ctrl_key(&s3, "z");
    MP_CHECK(mp_step(&s3, 3));
    MP_CHECK(mp_texts_has(&s3, "PLAYLIST"));
    MP_CHECK(mp_click_widget(&s3, "px_1"));
    MP_CHECK(mp_step(&s3, 3));
    MP_CHECK(mp_texts_has(&s3, "Playlist (1 "));
    MP_CHECK(mp_move(&s3, 200, 300));
    MP_CHECK(mp_step(&s3, 1));
    MP_CHECK(mp_key(&s3, "end"));
    MP_CHECK(mp_step(&s3, 18));
    MP_CHECK(mp_state_i32(&s3, "lib_scroll") >= 200);
    MP_CHECK(mp_click_widget(&s3, "px_0"));
    MP_CHECK(mp_step(&s3, 20));
    MP_CHECK(mp_texts_has(&s3, "Playlist (0 "));
    MP_CHECK(mp_texts_has(&s3, "LIBRARY"));
    MP_CHECK(mp_state_contains(&s3, "title_buf", t_b));
    MP_CHECK(mp_state_i32(&s3, "lib_scroll") <= 5);
    MP_CHECK(mp_stop(&s3));
    return 1;
}

static b32 media_edge_scene(const char *root) {
    char edge_dir[1024];
    char edge_state[1024];
    char p[1024];
    MP_CHECK(mp_pathf(edge_dir, sizeof(edge_dir), "%s/edge_cases", root));
    MP_CHECK(mp_pathf(edge_state, sizeof(edge_state), "%s/edge_state", root));
    MP_CHECK(os_dir_ensure(edge_dir));
    MP_CHECK(os_dir_ensure(edge_state));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/01_padded_tone.wav", edge_dir));
    MP_CHECK(mp_fx_write_edge_padded_wav(p));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/02_empty.mp3", edge_dir));
    MP_CHECK(mp_write_file(p, "", 0u));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/03_garbage.opus", edge_dir));
    MpBuf b;
    MemoryZeroStruct(&b);
    mp_buf_cstr(&b, "OggS");
    for (i32 i = 0; i < 64; i++) mp_buf_u8(&b, 0xFFu);
    MP_CHECK(mp_write_file(p, b.data, b.len));
    mp_buf_free(&b);
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/04_corrupt.m4a", edge_dir));
    MemoryZeroStruct(&b);
    u8 m4a_head[16] = {0, 0, 0, 0x18, 'f', 't', 'y', 'p', 'M', '4', 'A', ' ',
                       0, 0, 0, 0};
    mp_buf_put(&b, m4a_head, sizeof(m4a_head));
    for (i32 i = 0; i < 40; i++) mp_buf_u8(&b, 0xFFu);
    MP_CHECK(mp_write_file(p, b.data, b.len));
    mp_buf_free(&b);
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/05_corrupt.webm", edge_dir));
    MemoryZeroStruct(&b);
    u8 wm_head[8] = {0x1A, 0x45, 0xDF, 0xA3, 0xFF, 0xFF, 0xFF, 0xFF};
    mp_buf_put(&b, wm_head, sizeof(wm_head));
    for (i32 i = 0; i < 32; i++) mp_buf_u8(&b, 0u);
    MP_CHECK(mp_write_file(p, b.data, b.len));
    mp_buf_free(&b);
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/06_bomb.mid", edge_dir));
    MemoryZeroStruct(&b);
    mp_buf_cstr(&b, "MThd");
    mp_buf_u32_be(&b, 6u);
    static const u8 mthd_body[6] = {0u, 0u, 0u, 1u, 0u, 1u};
    mp_buf_put(&b, mthd_body, sizeof(mthd_body));
    static const u8 bomb_exact[22] = {
        0x00u, 0xFFu, 0x51u, 0x03u, 0xFFu, 0xFFu, 0xFFu,
        0xFFu, 0xFFu, 0xFFu, 0x7Fu, 0x90u, 0x45u, 0x64u,
        0x00u, 0x80u, 0x45u, 0x00u, 0x00u, 0xFFu, 0x2Fu, 0x00u,
    };
    mp_buf_cstr(&b, "MTrk");
    mp_buf_u32_be(&b, 22u);
    mp_buf_put(&b, bomb_exact, sizeof(bomb_exact));
    MP_CHECK(mp_write_file(p, b.data, b.len));
    mp_buf_free(&b);

    MpEnv env_edge;
    mp_env_init(&env_edge, root, edge_dir, edge_state);
    u64 t_edge = os_now_ns();
    MpSession sedge;
    MP_CHECK(mp_start(&sedge, &env_edge));
    MP_CHECK(mp_wait_scan(&sedge, 6));
    f64 edge_scan_ms = (f64)(os_now_ns() - t_edge) / 1e6;
    MP_CHECK(edge_scan_ms < 2000.0);
    char meta[1200];
    MP_CHECK(mp_pathf(meta, sizeof(meta), "%s/musicplayer/meta.tsv", edge_state));
    for (i32 i = 0; i < 40; i++) {
        MP_CHECK(mp_step(&sedge, 2));
        if (os_file_exists(meta)) break;
        os_sleep_ms(20);
    }
    MP_CHECK(os_file_exists(meta));
    usize mlen = 0;
    u8 *mdata = os_file_read_alloc(meta, 1024u * 1024u, &mlen);
    MP_CHECK(mdata != NULL);
    b32 bomb_ok = 0;
    const char *mp = (const char *)mdata;
    while (*mp) {
        const char *nl = cstr_find_char(mp, '\n');
        usize len = nl ? (usize)(nl - mp) : (usize)cstr_len(mp);
        char line[1024];
        usize copy = len < sizeof(line) - 1u ? len : sizeof(line) - 1u;
        MemoryCopy(line, mp, copy);
        line[copy] = '\0';
        if (cstr_find(line, "06_bomb.mid")) {
            const char *t1 = cstr_find_char(line, '\t');
            if (t1) {
                const char *t2 = cstr_find_char(t1 + 1, '\t');
                if (t2) {
                    f64 dur = cstr_parse_f64_prefix(t2 + 1, NULL);
                    if (dur > 0.0 && dur <= 3600.01) bomb_ok = 1;
                }
            }
        }
        if (!nl) break;
        mp = nl + 1;
    }
    os_mem_free(mdata);
    MP_CHECK(bomb_ok);
    MP_CHECK(mp_click_widget(&sedge, "mp_sort_tag_name"));
    MP_CHECK(mp_step(&sedge, 2));
    MP_CHECK(mp_click_widget(&sedge, "ln_0"));
    for (i32 i = 0; i < 30; i++) {
        MP_CHECK(mp_step(&sedge, 2));
        if (mp_texts_has(&sedge, "00:01")) break;
        os_sleep_ms(20);
    }
    MP_CHECK(mp_state_contains(&sedge, "title_buf", "01_padded_tone.wav"));
    b32 got_crop = 0;
    for (i32 i = 0; i < 50; i++) {
        MP_CHECK(mp_step(&sedge, 2));
        if (mp_texts_has(&sedge, "/ 00:01") || mp_texts_has(&sedge, "/ 00:02")) {
            got_crop = 1;
            break;
        }
        os_sleep_ms(20);
    }
    MP_CHECK(got_crop);
    MP_CHECK(mp_click_widget(&sedge, "mp_crop_clr"));
    MP_CHECK(mp_step(&sedge, 3));
    MP_CHECK(mp_texts_has(&sedge, "/ 00:04"));
    mp_ctrl_key(&sedge, "p");
    MP_CHECK(mp_step(&sedge, 2));
    MP_CHECK(mp_input_text(&sedge, "Auto-Crop"));
    MP_CHECK(mp_step(&sedge, 2));
    MP_CHECK(mp_key(&sedge, "enter"));
    for (i32 i = 0; i < 30; i++) {
        MP_CHECK(mp_step(&sedge, 2));
        if (mp_texts_has(&sedge, "/ 00:01") || mp_texts_has(&sedge, "/ 00:02")) break;
        os_sleep_ms(20);
    }
    MP_CHECK(mp_texts_has(&sedge, "/ 00:01") || mp_texts_has(&sedge, "/ 00:02"));
    MP_CHECK(!mp_state_contains(&sedge, "title_buf", "[Paused]"));
    for (i32 r = 1; r <= 5; r++) {
        char key[16];
        cstr_fmt(key, sizeof(key), "ln_%d", r);
        MP_CHECK(mp_click_widget(&sedge, key));
        MP_CHECK(mp_step(&sedge, 3));
    }
    MP_CHECK(mp_click_widget(&sedge, "ln_0"));
    MP_CHECK(mp_step(&sedge, 4));
    MP_CHECK(mp_state_contains(&sedge, "title_buf", "01_padded_tone.wav"));
    MP_CHECK(mp_audit_ok(&sedge));
    MP_CHECK(mp_stop(&sedge));
    os_stdout_fmt("edge scan %.0f ms\n", edge_scan_ms);
    return 1;
}

static b32 media_launch_scene(const char *root) {
    char music[1024];
    char state[1024];
    char extra[1024];
    char p[1024];
    MP_CHECK(mp_pathf(music, sizeof(music), "%s/launch_args_music", root));
    MP_CHECK(mp_pathf(state, sizeof(state), "%s/launch_args_state", root));
    MP_CHECK(mp_pathf(extra, sizeof(extra), "%s/launch_args_extra", root));
    MP_CHECK(os_dir_ensure(music));
    MP_CHECK(os_dir_ensure(state));
    MP_CHECK(os_dir_ensure(extra));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/library_song.wav", music));
    MP_CHECK(mp_fx_write_wav(p, 8.0, 440.0));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/02_later.wav", extra));
    MP_CHECK(mp_fx_write_wav(p, 8.0, 329.6));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/01_first.wav", extra));
    MP_CHECK(mp_fx_write_wav(p, 8.0, 261.6));
    MP_CHECK(mp_pathf(p, sizeof(p), "%s/03_new.wav", extra));
    MP_CHECK(mp_fx_write_wav(p, 8.0, 493.9));
    MpEnv env_launch;
    mp_env_init(&env_launch, root, music, state);
    MpSession sl;
    char f1[1024];
    char f2[1024];
    char f3[1024];
    MP_CHECK(mp_pathf(f1, sizeof(f1), "%s/01_first.wav", extra));
    MP_CHECK(mp_pathf(f2, sizeof(f2), "%s/02_later.wav", extra));
    MP_CHECK(mp_pathf(f3, sizeof(f3), "%s/03_new.wav", extra));
    MP_CHECK(mp_start(&sl, &env_launch));
    MP_CHECK(mp_wait_scan(&sl, 1));
    MP_CHECK_HAS(mp_cmd(&sl, "input file-args %s|%s", f1, f2), "file_args=1");
    MP_CHECK(mp_step(&sl, 3));
    MP_CHECK(mp_state_contains(&sl, "title_buf", "01_first.wav"));
    MP_CHECK(mp_texts_has(&sl, "Playlist (2 "));
    MP_CHECK(mp_widget_row_exists(&sl, "ln_", "01_first.wav"));
    i32 cursor_launch = mp_state_i32(&sl, "media_undo_cursor");
    MP_CHECK_HAS(mp_cmd(&sl, "input file-args %s|%s", f1, f2), "file_args=1");
    MP_CHECK(mp_step(&sl, 3));
    MP_CHECK(mp_state_i32(&sl, "media_undo_cursor") == cursor_launch);
    MP_CHECK(mp_texts_has(&sl, "Playlist (2 "));
    mp_ctrl_key(&sl, "z");
    MP_CHECK(mp_step(&sl, 3));
    MP_CHECK(!mp_state_contains(&sl, "title_buf", "01_first.wav"));
    MP_CHECK(mp_texts_has(&sl, "Playlist (0 "));
    MP_CHECK(!mp_widget_row_exists(&sl, "ln_", "01_first.wav") &&
             !mp_widget_row_exists(&sl, "ln_", "02_later.wav"));
    mp_ctrl_key(&sl, "z");
    MP_CHECK(mp_step(&sl, 2));
    MP_CHECK(!mp_state_contains(&sl, "title_buf", "01_first.wav"));
    mp_ctrl_key(&sl, "y");
    MP_CHECK(mp_step(&sl, 3));
    MP_CHECK(mp_state_contains(&sl, "title_buf", "01_first.wav"));
    MP_CHECK(mp_texts_has(&sl, "Playlist (2 "));
    MP_CHECK(mp_audit_ok(&sl));
    MP_CHECK(mp_stop(&sl));

    MpSession sl2;
    MP_CHECK(mp_start(&sl2, &env_launch));
    MP_CHECK(mp_wait_scan(&sl2, 3));
    MP_CHECK(mp_step(&sl2, 4));
    MP_CHECK(mp_texts_has(&sl2, "Playlist (2 "));
    MP_CHECK_HAS(mp_cmd(&sl2, "input file-args %s", f3), "file_args=1");
    MP_CHECK(mp_step(&sl2, 3));
    MP_CHECK(mp_state_contains(&sl2, "title_buf", "03_new.wav"));
    MP_CHECK(mp_texts_has(&sl2, "Playlist (3 "));
    mp_ctrl_key(&sl2, "z");
    MP_CHECK(mp_step(&sl2, 3));
    MP_CHECK(mp_texts_has(&sl2, "Playlist (2 "));
    MP_CHECK(!mp_state_contains(&sl2, "title_buf", "03_new.wav"));
    mp_ctrl_key(&sl2, "y");
    MP_CHECK(mp_step(&sl2, 3));
    MP_CHECK(mp_state_contains(&sl2, "title_buf", "03_new.wav"));
    MP_CHECK(mp_texts_has(&sl2, "Playlist (3 "));
    MP_CHECK(mp_stop(&sl2));
    return 1;
}

typedef struct {
    const char *name;
    b32 (*run)(const char *root);
} MediaCase;

int main(void) {
    char root[512];
    if (!os_temp_dir_create("fastc-mp-media", root, sizeof(root))) return 1;
    const MediaCase cases[] = {
        {"media.external", media_external_scene},
        {"media.big", media_big_scene},
        {"media.edge", media_edge_scene},
        {"media.launch", media_launch_scene},
    };
    b32 ok = 1;
    for (usize i = 0; i < ArrayCount(cases); i++) {
        u64 t0 = os_now_ns();
        if (!cases[i].run(root)) {
            os_stderr_fmt("MusicPlayer media case failed: %s\n", cases[i].name);
            mp_abort_session();
            ok = 0;
            break;
        }
        os_stdout_fmt("media case %s PASS (%.2f s)\n", cases[i].name,
                      (f64)(os_now_ns() - t0) / 1e9);
    }
    (void)os_dir_remove_tree(root);
    return ok ? 0 : 1;
}
