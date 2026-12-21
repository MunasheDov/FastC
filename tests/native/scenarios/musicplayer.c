#include "test_api.h"

b32 scenario_musicplayer(void) {
    CHECK("step 1", "OK");
    CHECK("dump layout widgets", "mp_options_btn");
    CLICK("mp_options_btn");
    STEP();
    CHECK("dump state modal", "modal = 7\n");
    CHECK("dump layout widgets", "mp_font_dd");

    CLICK("mp_font_dd");
    STEP();
    CHECK("dump layout widgets", "mp_font_dd:22 px");
    for (i32 i = 0; i < 5; ++i) {
        KEY("down");
        STEP();
    }
    CHECK("dump state font_preview_idx", "font_preview_idx = 8\n");
    CHECK("dump state font_idx", "font_idx = 3\n");
    KEY("esc");
    STEP();
    CHECK("dump state font_preview_idx", "font_preview_idx = 3\n");
    CHECK("dump state font_idx", "font_idx = 3\n");
    CLICK("mp_opt_done");
    STEP();
    CHECK("dump state modal", "modal = 0\n");
    return 1;
}

b32 scenario_no_audio(void) {
    STEP();
    CHECK("dump layout text", "Audio output unavailable");
    KEY("space");
    STEP();
    CHECK("dump layout text", "Audio output unavailable");
    return 1;
}

b32 scenario_clock(void) {
    CHECK("step 3", "OK steps=3 ");
    CHECK("dump state loop_mode", "loop_mode = 0\n");
    CHECK("dump layout widgets", "clock.wav");
    KEY("r");
    STEP();
    CLICK("clock.wav");
    CHECK("step 4", "OK steps=4 ");
    CHECK("dump state title_buf", "clock.wav");
    CHECK("media-clock reset", "OK frames=0 paused=0 playing=1 position=0\n");
    CHECK("media-clock 48001", "OK frames=48001 paused=0 playing=1 position=48001\n");
    KEY("space");
    STEP();
    CHECK("media-clock 480000", "OK frames=48001 paused=1 playing=0 position=48001\n");
    KEY("space");
    STEP();
    CHECK("media-clock 0", "OK frames=48001 paused=0 playing=1 position=48001\n");
    CHECK("media-clock 23999", "OK frames=72000 paused=0 playing=1 position=72000\n");
    STEP();
    CHECK("media-clock 0", "OK frames=72000 paused=0 playing=1 position=72000\n");
    KEY("right");
    STEP();
    CHECK("media-clock 0", "position=312000\n");
    CHECK("media-clock 72000", "position=0\n");
    STEP();
    CHECK("dump state title_buf", "second.wav");
    KEY("r");
    STEP();
    CHECK("dump state loop_mode", "loop_mode = 2\n");
    CHECK("media-clock 384000", "paused=0 playing=1 position=0\n");
    STEP();
    CHECK("dump state title_buf", "second.wav");
    KEY("r");
    STEP();
    CHECK("dump state loop_mode", "loop_mode = 0\n");
    CHECK("media-clock 0", "paused=0 playing=1 position=0\n");

    return 1;
}

b32 scenario_import(void) {
    CHECK("step 5", "OK steps=5 ");
    CHECK("dump undo", "OK undo cursor=");
    /* Start with an indexed library; playlist membership alone masks duplicates. */
    CHECK("dump layout text", "Music (2 ");
    char dir[320];
    char cmd[768];
    cstr_fmt(dir, sizeof dir, "%s/import", session_root());
    if (!session_wavs(dir, "one", "two")) return 0;
    cstr_fmt(cmd, sizeof cmd, "input file-args %s/one.wav|%s/one.wav", dir, dir);
    CHECK(cmd, "OK file_args=1 paths=2");
    STEP();
    CHECK("dump layout text", "Music (3 ");
    cstr_fmt(cmd, sizeof cmd, "input file-args %s|%s/two.wav", dir, dir);
    CHECK(cmd, "OK file_args=1 paths=2");
    STEP();
    CHECK("dump layout text", "Music (4 ");
    return 1;
}
