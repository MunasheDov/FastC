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
    CHECK("step 10", "OK steps=10 ");
    CHECK("dump layout widgets", "clock.wav");
    CLICK("ln_0");
    CHECK("step 4", "OK steps=4 ");
    CHECK("dump state title_buf", "clock.wav");
    CHECK("media-clock 0", "OK frames=0 paused=0 playing=1\n");
    CHECK("media-clock 48001", "OK frames=48001 paused=0 playing=1\n");
    KEY("space");
    STEP();
    CHECK("media-clock 480000", "OK frames=48001 paused=1 playing=0\n");
    KEY("space");
    STEP();
    CHECK("media-clock 0", "OK frames=48001 paused=0 playing=1\n");
    CHECK("media-clock 23999", "OK frames=72000 paused=0 playing=1\n");
    STEP();
    CHECK("media-clock 0", "OK frames=72000 paused=0 playing=1\n");
    return 1;
}
