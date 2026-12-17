/* Exercise the actual private wire codec without starting a Guest or GL. */
#include "../host/guest.c"
#include <assert.h>

PlatformRuntime g_rt;

static int text_width(mu_Font font, const char *s, int len) {
    (void)font;
    return (len < 0 ? (int)strlen(s) : len) * 8;
}
static int text_height(mu_Font font) { (void)font; return 16; }

int main(void) {
    pthread_mutex_init(&g_rt.clang_mu, NULL);
    g_rt.clang_done = 1;
    g_rt.clang_gen = 3;
    g_rt.clang_warns = 7;
    mu_Context *ctx = &g_rt.mu_ctx;
    mu_init(ctx);
    ctx->text_width = text_width;
    ctx->text_height = text_height;
    mu_begin(ctx);
    /* More resets than the clip stack can hold: these are renderer states,
       not stack pushes. Include empty text before later sibling panels. */
    const mu_SDFRect sdf = {
        -2.5f, 8.25f, 48.5f, 32.75f,
        {{1,2,3,255}, {4,5,6,128}, {7,8,9,64}, {10,11,12,0}},
        {1, 2.5f, 3, 4}, 1.25f, 0.5f
    };
    for (int i = 0; i < 40; ++i) {
        mu_set_clip(ctx, mu_rect(10, 10, 20, 20));
        mu_Command *cmd = mu_push_command(ctx, MU_COMMAND_TEXT, sizeof(mu_TextCommand));
        cmd->text.font = NULL;
        cmd->text.pos = mu_vec2(12, 12);
        cmd->text.color = mu_color(255, 255, 255, 255);
        cmd->text.str[0] = '\0';
        cmd = mu_push_command(ctx, MU_COMMAND_SDF, sizeof(mu_SDFCommand));
        cmd->sdf.rect = sdf;
        mu_set_clip(ctx, mu_rect(0, 0, 0x1000000, 0x1000000));
        cmd = mu_push_command(ctx, MU_COMMAND_RECT, sizeof(mu_RectCommand));
        cmd->rect.rect = mu_rect(200, 100, 80, 60);
        cmd->rect.color = mu_color(1, 2, 3, 255);
        cmd = mu_push_command(ctx, MU_COMMAND_ICON, sizeof(mu_IconCommand));
        cmd->icon.id = MU_ICON_CHECK;
        cmd->icon.rect = mu_rect(210, 110, 16, 16);
        cmd->icon.color = mu_color(4, 5, 6, 255);
    }
    mu_end(ctx);
    FrameOutput out = {0};
    out.window_title = "odd"; /* Also exercise unaligned wire records. */
    unsigned char *original = NULL, *replayed = NULL;
    uint32 original_len = 0, replayed_len = 0;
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
    memcpy(&saved, record, sizeof(saved));
    assert(saved.type == MU_COMMAND_SDF);
    WireCmd bad = saved;
    bad.u.sdf.radii[3] = NAN;
    memcpy(record, &bad, sizeof(bad));
    assert(!validate_frame(original, original_len));
    bad = saved;
    bad.u.sdf.softness = -1;
    memcpy(record, &bad, sizeof(bad));
    assert(!validate_frame(original, original_len));
    memcpy(record, &saved, sizeof(saved));
    mu_begin(ctx);
    replay_wire_commands(original, original_len);
    assert(ctx->clip_stack.idx == 0);
    mu_end(ctx);
    mu_Command *cmd = NULL;
    assert(mu_next_command(ctx, &cmd) && cmd->type == MU_COMMAND_CLIP && cmd->clip.rect.x == 10);
    assert(mu_next_command(ctx, &cmd) && cmd->type == MU_COMMAND_TEXT);
    assert(mu_next_command(ctx, &cmd) && cmd->type == MU_COMMAND_SDF);
    assert(memcmp(&cmd->sdf.rect, &sdf, sizeof(sdf)) == 0);
    assert(mu_next_command(ctx, &cmd) && cmd->type == MU_COMMAND_CLIP && cmd->clip.rect.x == 0);
    assert(build_frame_payload(&out, &replayed, &replayed_len) == 0);
    assert(original_len == replayed_len);
    assert(memcmp(original, replayed, original_len) == 0);
    free(original);
    free(replayed);
    puts("guest render round-trip: PASS");
    return 0;
}
