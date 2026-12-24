#include "media_internal.h"
#include "fastc.h"

/* Immutable metadata, fresh caller-owned results for every operation. */
static const TrackItem tracks[] = {
    {.name="t1_starlight.mp3", .artist="Alice Composer", .title="Starlight", .album="Midnight Echoes", .year=2023, .genre="Rock", .extra_tags="mood=Chill\037composer=Johann Bach"},
    {.name="t2_sunrise.mp3", .artist="Bob Artist", .title="Sunrise", .album="Dawn", .year=2021, .genre="Ambient", .extra_tags="mood=Focus"},
    {.name="t3_sakamoto.flac", .artist="坂本龍一", .title="Merry", .album="Thousand Knives", .year=1978, .genre="Electronic", .extra_tags="mood=Chill\037label=Alfa"},
    {.name="t4_warm.wav", .artist="Charlie Wave", .title="Warm Tape", .album="Studio Sessions", .genre="Jazz", .year=2019},
    {.name="t5_untagged.wav"},
};

typedef struct {
    const char *query;
    const char *order; /* one-based track IDs */
    u32 column;
    b32 desc;
} Case;

static const Case cases[] = {
    {"author:alice", "1", MEDIA_SORT_ARTIST, 0},
    {"genre:rock", "1", MEDIA_SORT_ARTIST, 0},
    {"year:2020-2024", "12", MEDIA_SORT_ARTIST, 0},
    {"mood:chill", "13", MEDIA_SORT_ARTIST, 0},
    {"坂本龍一", "3", MEDIA_SORT_ARTIST, 0},
    {"missing:artist", "5", MEDIA_SORT_ARTIST, 0},
    {"-artist:bob mood:chill", "13", MEDIA_SORT_ARTIST, 0},
    {"-artist:alice mood:chill", "3", MEDIA_SORT_ARTIST, 0},
    {"strl", "1", MEDIA_SORT_ARTIST, 0},
    {"author:alc", "1", MEDIA_SORT_ARTIST, 0},
    {"skmt", "3", MEDIA_SORT_ARTIST, 0},
    {"album:\"Midnight Echoes\"", "1", MEDIA_SORT_ARTIST, 0},
    {"year:2050", "", MEDIA_SORT_ARTIST, 0},
    {"", "12435", MEDIA_SORT_ARTIST, 0},
    {"", "34215", MEDIA_SORT_ARTIST, 1},
    {"", "34215", MEDIA_SORT_YEAR, 0},
    {"", "12435", MEDIA_SORT_YEAR, 1},
    {"", "13245", MEDIA_SORT_CUSTOM, 0},
};

static volatile i32 g_test_wake_hits = 0;

static void test_wake_cb(void) {
    __atomic_add_fetch(&g_test_wake_hits, 1, __ATOMIC_RELAXED);
}

static i32 test_os_theme_and_wake(void) {
    char tmp[OS_PATH_MAX];
    if (!os_temp_dir_create("fc-theme-test", tmp, sizeof(tmp))) return 1;
    char music_dir[OS_PATH_MAX];
    cstr_fmt(music_dir, sizeof(music_dir), "%s/music", tmp);
    os_dir_ensure(music_dir);

    os_env_set("HOME", tmp);
    os_env_set("XDG_DATA_HOME", tmp);
    os_env_set("XDG_CONFIG_HOME", tmp);
    os_env_set("MUSICPLAYER_DIR", music_dir);

    i32 err = 0;
    os_env_set("FASTC_OS_THEME", "light");
    if (!os_prefers_light_theme()) {
        err = __LINE__;
        goto done;
    }
    if (!media_init(1)) {
        err = __LINE__;
        goto done;
    }
    __atomic_store_n(&g_test_wake_hits, 0, __ATOMIC_RELAXED);
    media_set_wake_fn(test_wake_cb);
    media_set_app_name("theme_test");
    if (!media_view() || media_view()->theme_id != (i32)UI_THEME_PAPER_LIGHT) {
        err = __LINE__;
        goto done;
    }

    /* Live OS theme flip updates non-explicit theme and fires wake callback. */
    i32 before_wake = __atomic_load_n(&g_test_wake_hits, __ATOMIC_RELAXED);
    os_env_set("FASTC_OS_THEME", "dark");
    media_sync_os_theme();
    if (media_view()->theme_id != (i32)UI_THEME_SLATE_DARK ||
        __atomic_load_n(&g_test_wake_hits, __ATOMIC_RELAXED) <= before_wake) {
        err = __LINE__;
        goto done;
    }

    /* Persisting unrelated options must NOT lock the OS-followed theme. */
    os_env_set("FASTC_OS_THEME", "light");
    media_sync_os_theme();
    media_set_volume(0.45f, 0);
    media_set_wake_fn(NULL);
    media_shutdown();

    os_env_set("FASTC_OS_THEME", "dark");
    if (!media_init(1)) {
        err = __LINE__;
        goto done;
    }
    media_set_app_name("theme_test");
    if (media_view()->theme_id != (i32)UI_THEME_SLATE_DARK) {
        err = __LINE__;
        goto done;
    }

    /* Explicit theme selection sticks live and across restarts (even Slate Dark on Light OS). */
    os_env_set("FASTC_OS_THEME", "light");
    media_sync_os_theme();
    if (media_view()->theme_id != (i32)UI_THEME_PAPER_LIGHT) {
        err = __LINE__;
        goto done;
    }
    media_set_theme_id((i32)UI_THEME_SLATE_DARK);
    media_sync_os_theme();
    if (media_view()->theme_id != (i32)UI_THEME_SLATE_DARK) {
        err = __LINE__;
        goto done;
    }
    media_shutdown();

    if (!media_init(1)) {
        err = __LINE__;
        goto done;
    }
    media_set_app_name("theme_test");
    if (media_view()->theme_id != (i32)UI_THEME_SLATE_DARK) {
        err = __LINE__;
        goto done;
    }
    media_sync_os_theme();
    if (media_view()->theme_id != (i32)UI_THEME_SLATE_DARK) {
        err = __LINE__;
        goto done;
    }
    media_shutdown();

    /* Legacy state.ini without theme\t line preserves non-zero opt theme as explicit. */
    char data_dir[OS_PATH_MAX];
    char state_path[OS_PATH_MAX];
    if (!os_app_data_dir("theme_test", data_dir, sizeof(data_dir)) ||
        cstr_fmt(state_path, sizeof(state_path), "%s/state.ini", data_dir) >= sizeof(state_path)) {
        err = __LINE__;
        goto done;
    }
    const char *legacy = "opt\t0\t0\t0.650\t0\t1\t1\t14.0\t2\t0\n";
    if (!os_file_write_atomic(state_path, legacy, (usize)cstr_len(legacy))) {
        err = __LINE__;
        goto done;
    }
    if (!media_init(1)) {
        err = __LINE__;
        goto done;
    }
    media_set_app_name("theme_test");
    if (media_view()->theme_id != (i32)UI_THEME_MIDNIGHT) {
        err = __LINE__;
        goto done;
    }
    media_sync_os_theme();
    if (media_view()->theme_id != (i32)UI_THEME_MIDNIGHT) {
        err = __LINE__;
        goto done;
    }

done:
    media_set_wake_fn(NULL);
    media_shutdown();
    os_dir_remove_tree(tmp);
    return err;
}

static void write_u16_le(u8 *p, u16 v) {
    p[0] = (u8)(v & 0xFFu);
    p[1] = (u8)((v >> 8) & 0xFFu);
}

static void write_u32_le(u8 *p, u32 v) {
    p[0] = (u8)(v & 0xFFu);
    p[1] = (u8)((v >> 8) & 0xFFu);
    p[2] = (u8)((v >> 16) & 0xFFu);
    p[3] = (u8)((v >> 24) & 0xFFu);
}

static i32 test_pathological_hardening(void) {
    /* 1. Windows drive roots & UNC path handling. */
    if (!media_path_is_abs("\\\\server\\share\\track.mp3")) return __LINE__;
    if (!media_path_is_abs("//server/share/track.mp3")) return __LINE__;
    char rel[OS_PATH_MAX];
    if (!media_relpath_under_root("C:/", "C:/song.mp3", rel, sizeof(rel)) || !cstr_eq(rel, "song.mp3")) {
        return __LINE__;
    }
    if (!media_relpath_under_root("C:\\", "C:\\song.mp3", rel, sizeof(rel)) || !cstr_eq(rel, "song.mp3")) {
        return __LINE__;
    }
    char full[OS_PATH_MAX];
    if (!media_format_full_path("C:/", "song.mp3", full, sizeof(full)) || !cstr_eq(full, "C:/song.mp3")) {
        return __LINE__;
    }
    if (!media_format_full_path("C:/Music", "\\\\nas\\share\\a.mp3", full, sizeof(full)) ||
        !cstr_eq(full, "\\\\nas\\share\\a.mp3")) {
        return __LINE__;
    }

    char tmp[OS_PATH_MAX];
    if (!os_temp_dir_create("fc-hard-test", tmp, sizeof(tmp))) return __LINE__;
    char music_dir[OS_PATH_MAX];
    cstr_fmt(music_dir, sizeof(music_dir), "%s/music", tmp);
    os_dir_ensure(music_dir);
    os_env_set("HOME", tmp);
    os_env_set("XDG_DATA_HOME", tmp);
    os_env_set("XDG_CONFIG_HOME", tmp);
    os_env_set("MUSICPLAYER_DIR", music_dir);

    i32 err = 0;

    /* 2. Corrupt 16-byte ftyp-only MP4 must NOT probe valid or open/fork ffmpeg. */
    char m4a_path[OS_PATH_MAX];
    cstr_fmt(m4a_path, sizeof(m4a_path), "%s/corrupt.m4a", music_dir);
    static const u8 ftyp_only[16] = {
        0, 0, 0, 16, 'f', 't', 'y', 'p', 'M', '4', 'A', ' ', 0, 0, 0, 0
    };
    if (!os_file_write_all(m4a_path, ftyp_only, sizeof(ftyp_only))) {
        err = __LINE__;
        goto done;
    }
    f32 probe_dur = 0.0f;
    u32 probe_sr = 0u;
    if (media_codec_probe(m4a_path, MEDIA_FMT_MP4, &probe_dur, &probe_sr)) {
        err = __LINE__;
        goto done;
    }
    MediaDecoder *corrupt_mp4 = media_codec_open(m4a_path, MEDIA_FMT_MP4, &probe_dur, &probe_sr);
    if (corrupt_mp4) {
        media_codec_close(corrupt_mp4);
        err = __LINE__;
        goto done;
    }

    /* 3. Extreme sample-rate WAV (4 GHz) must be rejected on open. */
    char bad_sr_path[OS_PATH_MAX];
    cstr_fmt(bad_sr_path, sizeof(bad_sr_path), "%s/badsr.wav", tmp);
    u8 wav[48];
    MemoryZero(wav, sizeof(wav));
    MemoryCopy(wav + 0, "RIFF", 4);
    write_u32_le(wav + 4, 40u);
    MemoryCopy(wav + 8, "WAVEfmt ", 8);
    write_u32_le(wav + 16, 16u);
    write_u16_le(wav + 20, 1u);
    write_u16_le(wav + 22, 2u);
    write_u32_le(wav + 24, 4000000000u);
    write_u32_le(wav + 28, 1600000000u);
    write_u16_le(wav + 32, 4u);
    write_u16_le(wav + 34, 16u);
    MemoryCopy(wav + 36, "data", 4);
    write_u32_le(wav + 40, 4u);
    if (!os_file_write_all(bad_sr_path, wav, sizeof(wav))) {
        err = __LINE__;
        goto done;
    }
    MediaDecoder *bad_dec = media_codec_open(bad_sr_path, MEDIA_FMT_WAV, &probe_dur, &probe_sr);
    if (bad_dec) {
        media_codec_close(bad_dec);
        err = __LINE__;
        goto done;
    }

    /* 4. 44-byte 0-frame WAV played under MEDIA_LOOP_ONE must trip circuit breaker and stop. */
    char empty_wav_path[OS_PATH_MAX];
    cstr_fmt(empty_wav_path, sizeof(empty_wav_path), "%s/empty.wav", music_dir);
    write_u32_le(wav + 4, 36u);
    write_u32_le(wav + 24, 48000u);
    write_u32_le(wav + 28, 192000u);
    write_u32_le(wav + 40, 0u);
    if (!os_file_write_all(empty_wav_path, wav, 44u)) {
        err = __LINE__;
        goto done;
    }

    if (!media_init(1)) {
        err = __LINE__;
        goto done;
    }
    media_set_app_name("hard_test");

    /* 5. MEDIA_SORT_TAG_NAME must not be clamped to MEDIA_SORT_CUSTOM. */
    media_set_sort(MEDIA_SORT_TAG_NAME, 0);
    if (!media_view() || media_view()->sort_col != (u32)MEDIA_SORT_TAG_NAME) {
        err = __LINE__;
        goto done;
    }

    /* 6. NaN inputs must be ignored without corrupting volume/position. */
    union {
        u32 u;
        f32 f;
    } qnan;
    qnan.u = 0x7FC00000u;
    media_set_volume(0.5f, 0);
    media_set_volume(qnan.f, 0);
    media_seek(qnan.f);
    media_set_crop(qnan.f, 1.0f, 1);
    if (!media_f32_finite(media_view()->volume) || media_view()->volume < 0.49f || media_view()->volume > 0.51f) {
        err = __LINE__;
        goto done;
    }

    /* 7. TSV escaping round-trip for \t, \n, \r, \ in state.ini custom column key. */
    media_set_columns(MEDIA_COL_DEFAULT | MEDIA_COL_CUSTOM, 0, "a\tb\nc\rd\\e");
    media_shutdown();
    if (!media_init(1)) {
        err = __LINE__;
        goto done;
    }
    media_set_app_name("hard_test");
    if (!cstr_eq(media_view()->custom_col_key, "a\tb\nc\rd\\e")) {
        err = __LINE__;
        goto done;
    }

    /* 7b. Unbound playlist entries must NOT flash as missing while scan_revision == 0. */
    os_mutex_lock(g_media.mu);
    u32 saved_rev = g_media.view->scan_revision;
    g_media.view->scan_revision = 0u;
    media_push_playlist_entry_locked("pending_track.wav", 0ULL, -1);
    media_publish_view_locked();
    b32 pre_scan_clean = (g_media.view->playlist_missing == 0u &&
                          g_media.view->pl_count > 0u &&
                          g_media.view->pl_rows[0].missing == 0u) ? 1 : 0;
    g_media.view->scan_revision = saved_rev > 0u ? saved_rev : 1u;
    media_publish_view_locked();
    b32 post_scan_marked = (g_media.view->playlist_missing == 1u &&
                            g_media.view->pl_count > 0u &&
                            g_media.view->pl_rows[0].missing == 1u) ? 1 : 0;
    os_mutex_unlock(g_media.mu);
    media_playlist_clear();
    if (!pre_scan_clean || !post_scan_marked) {
        err = __LINE__;
        goto done;
    }

    /* Wait for scan to see empty.wav, then play under MEDIA_LOOP_ONE and verify circuit breaker stops it. */
    for (i32 w = 0; w < 100 && media_view()->filtered_tracks == 0u; ++w) {
        os_sleep_ms(10u);
    }
    if (media_view()->filtered_tracks == 0u) {
        err = __LINE__;
        goto done;
    }
    media_set_loop(MEDIA_LOOP_ONE);
    media_play_library_row(0u);
    b32 stopped = 0;
    for (i32 w = 0; w < 100; ++w) {
        os_sleep_ms(10u);
        if (media_view()->error_text[0] && !media_view()->playing) {
            stopped = 1;
            break;
        }
    }
    if (!stopped) {
        err = __LINE__;
        goto done;
    }

done:
    media_shutdown();
    os_dir_remove_tree(tmp);
    return err;
}

int main(int argc, char **argv) {
    enum { N = sizeof(tracks) / sizeof(tracks[0]), CASES = sizeof(cases) / sizeof(cases[0]) };
    i32 runs = argc == 2 && cstr_eq(argv[1], "--bench") ? 10000 : 1;
    u64 begin = os_now_ns();
    for (i32 run = 0; run < runs; run++) {
        for (i32 i = 0; i < CASES; i++) {
            const Case *c = &cases[(i + run) % CASES];
            MediaLibraryQuery lib = {tracks, N, c->column, c->desc, "mood"};
            u32 ids[N] = {0};
            u32 count = media_library_query(&lib, c->query, ids, N);
            char actual[N + 1] = {0};
            if (count > N) return 1;
            for (u32 j = 0; j < count; j++) actual[j] = (char)('1' + ids[j]);
            if (!cstr_eq(actual, c->order)) {
                os_stderr_fmt("filter=%s col=%u desc=%d expected=%s actual=%s\n", c->query, c->column, c->desc, c->order, actual);
                return 1;
            }
        }
    }
    if (runs == 1) {
        i32 terr = test_os_theme_and_wake();
        if (terr != 0) {
            os_stderr_fmt("library: os_theme_and_wake failed at line %d\n", terr);
            return 1;
        }
        i32 herr = test_pathological_hardening();
        if (herr != 0) {
            os_stderr_fmt("library: pathological_hardening failed at line %d\n", herr);
            return 1;
        }
    }
    os_stderr_fmt("library: cases=%d runs=%d ns_per_matrix=%llu\n", CASES, runs, (os_now_ns() - begin) / (u64)runs);
    return 0;
}
