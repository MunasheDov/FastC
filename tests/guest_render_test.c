/* Exercise the actual private wire codec without starting a Guest or GL. */
#include "os.h"
#include "../host/guest.c"
#include <assert.h>

PlatformRuntime g_rt;

int main(void) {
    g_rt.sup.clang_mu = os_mutex_create();
    g_rt.sup.clang_done = 1;
    g_rt.sup.clang_gen = 3;
    g_rt.sup.clang_warns = 7;
    DrawStream *ds = &g_rt.draw_stream;
    draw_stream_init(ds);
    /* More clip resets than the clip stack can hold: these are renderer states,
       not stack pushes. Include empty text before later sibling panels. */
    const DrawSDFRect sdf = {
        -2.5f, 8.25f, 48.5f, 32.75f,
        {{1, 2, 3, 255}, {4, 5, 6, 128}, {7, 8, 9, 64}, {10, 11, 12, 0}},
        {1, 2.5f, 3, 4}, 1.25f, 0.5f
    };
    for (int i = 0; i < 40; ++i) {
        draw_stream_clip_raw(ds, draw_rect(10, 10, 20, 20));
        draw_stream_text_raw(ds, 0, draw_vec2(12, 12), draw_color(255, 255, 255, 255), "", 0);
        draw_stream_sdf_raw(ds, sdf);
        draw_stream_clip_raw(ds, draw_rect(0, 0, DRAW_STREAM_UNCLIPPED, DRAW_STREAM_UNCLIPPED));
        draw_stream_rect_raw(ds, draw_rect(200, 100, 80, 60), draw_color(1, 2, 3, 255));
        draw_stream_icon_raw(ds, UI_ICON_CHECK, draw_rect(210, 110, 16, 16), draw_color(4, 5, 6, 255));
    }
    FrameOutput out = {0};
    out.window_title = "odd"; /* Also exercise unaligned wire records. */
    unsigned char *original = NULL, *replayed = NULL;
    u32 original_len = 0, replayed_len = 0;
    assert(build_frame_payload(&out, &original, &original_len) == 0);
    const FrameWireHeader *header = (const FrameWireHeader *)original;
    assert(header->clang_done == 1 && header->clang_gen == 3);
    assert(header->clang_warns == 7 && header->clang_errs == 0);
    assert(header->cmd_count == 40 * 6);
    assert(validate_frame(original, original_len));
    assert(!validate_frame(original, original_len - 1));
    unsigned char *record = original + sizeof(*header) + header->title_len +
                            header->tooltip_len + 2 * sizeof(WireCmd) + 1;
    WireCmd saved;
    MemoryCopy(&saved, record, sizeof(saved));
    assert(saved.type == DRAW_CMD_SDF);
    WireCmd bad = saved;
    bad.u.sdf.radii[3] = NAN;
    MemoryCopy(record, &bad, sizeof(bad));
    assert(!validate_frame(original, original_len));
    bad = saved;
    bad.u.sdf.softness = -1;
    MemoryCopy(record, &bad, sizeof(bad));
    assert(!validate_frame(original, original_len));
    MemoryCopy(record, &saved, sizeof(saved));
    replay_wire_commands(original, original_len);
    assert(ds->clip_depth == 0);
    assert(ds->cmd_count == 40 * 6);
    assert(ds->cmds[0].type == DRAW_CMD_CLIP && ds->cmds[0].u.clip.rect.x == 10);
    assert(ds->cmds[1].type == DRAW_CMD_TEXT && ds->cmds[1].u.text.text_len == 0);
    assert(ds->cmds[2].type == DRAW_CMD_SDF);
    assert(MemoryMatch(&ds->cmds[2].u.sdf.rect, &sdf, sizeof(sdf)));
    assert(ds->cmds[3].type == DRAW_CMD_CLIP && ds->cmds[3].u.clip.rect.x == 0);
    assert(build_frame_payload(&out, &replayed, &replayed_len) == 0);
    assert(original_len == replayed_len);
    assert(MemoryMatch(original, replayed, original_len));
    os_mem_free(original);
    os_mem_free(replayed);

    /* Exceed the legacy 256 KiB MU_COMMANDLIST_SIZE cap (4500 SDFs > 360 KiB). */
    draw_stream_reset(ds);
    for (int i = 0; i < 4500; ++i) {
        DrawSDFRect r = sdf;
        r.x = (float)i;
        draw_stream_sdf_raw(ds, r);
    }
    unsigned char *big = NULL;
    u32 big_len = 0;
    assert(build_frame_payload(&out, &big, &big_len) == 0);
    assert(big_len > 256 * 1024);
    assert(validate_frame(big, big_len));
    replay_wire_commands(big, big_len);
    assert(ds->cmd_count == 4500);
    assert(ds->cmds[4499].type == DRAW_CMD_SDF && ds->cmds[4499].u.sdf.rect.x == 4499.0f);
    os_mem_free(big);

    draw_stream_free(ds);
    os_stdout_fmt("guest render round-trip: PASS\n");
    return 0;
}
