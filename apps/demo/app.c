/*
 * Minimal 100% libc-free demo plugin (~75 LOC) proving the reusable platform
 * runs any app via: bin/fastc --app apps/demo
 */

#include "plugin_api.h"
#include "app_state.h"

global const HostAPI *g_host = NULL;
global F32 g_font_px = 18.0f;

internal int demo_text_w(mu_Font font, const char *str, int len) {
    if (!g_host || !str) return 0;
    if (len < 0) len = (int)cstring8_length(str);
    return (int)f32_ceil(g_host->measure_text((S32)(usize)font, g_font_px, str, len));
}
internal int demo_text_h(mu_Font font) {
    F32 scale = 1.0f;
    switch ((S32)(usize)font) {
        case 2: scale = 0.80f; break;
        case 3: scale = 1.35f; break;
        case 4: scale = 1.75f; break;
        default: break;
    }
    return (int)f32_ceil(g_font_px * scale);
}

U32 app_api_version(void) { return PLATFORM_PLUGIN_API_VERSION; }
U64 app_state_size(void)  { return (U64)sizeof(AppState); }

void app_init(void *raw, mu_Context *ctx, const HostAPI *host) {
    AppState *st = (AppState *)raw;
    g_host = host;
    MemoryZeroStruct(st);
    st->step_size = 1;
    st->font_px = 18.0f;
    st->redraw_frames = 2;
    mu_init(ctx);
    ctx->text_width = demo_text_w;
    ctx->text_height = demo_text_h;
}

void app_reloaded(void *raw, mu_Context *ctx, const HostAPI *host) {
    AppState *st = (AppState *)raw;
    g_host = host;
    mu_init(ctx);
    ctx->text_width = demo_text_w;
    ctx->text_height = demo_text_h;
    if (st->font_px <= 0.0f) st->font_px = 18.0f;
    if (st->step_size <= 0) st->step_size = 1;
    st->redraw_frames = 2;
}

FrameOutput app_step(void *raw, Arena *arena, mu_Context *ctx, FrameInput in, InputPrev prev) {
    (void)prev;
    AppState *st = (AppState *)raw;
    FrameOutput out;
    MemoryZeroStruct(&out);
    arena_clear(arena);

    if (in.has_events || in.resized) st->redraw_frames = Max(st->redraw_frames, 2);
    if (st->redraw_frames > 0) {
        st->redraw_frames--;
        out.did_draw = 1;
        g_font_px = st->font_px > 0.0f ? st->font_px : 18.0f;
        ctx->style->size.y = (int)g_font_px + 8;

        mu_begin(ctx);
        int opt = MU_OPT_NOTITLE | MU_OPT_NORESIZE | MU_OPT_NOCLOSE;
        if (mu_begin_window_ex(ctx, "DemoRoot", mu_rect(0, 0, in.screen_w, in.screen_h), opt)) {
            mu_get_current_container(ctx)->rect = mu_rect(0, 0, in.screen_w, in.screen_h);
            mu_layout_row(ctx, 1, (int[]){-1}, 32);
            mu_label(ctx, "Live-C Platform Demo Plugin (apps/demo/app.c)");

            StrBuf sb = sb_from_arena(arena, 64);
            sb_cstr(&sb, "Counter: "); sb_s64(&sb, st->counter);
            sb_cstr(&sb, "   (step="); sb_s64(&sb, st->step_size); sb_char(&sb, ')');
            mu_layout_row(ctx, 1, (int[]){-1}, 30);
            mu_label(ctx, sb_cstr_out(&sb));

            mu_layout_row(ctx, 3, (int[]){120, 120, 120}, 32);
            if (mu_button(ctx, "+ Increment")) st->counter += st->step_size;
            if (mu_button(ctx, "- Decrement")) st->counter -= st->step_size;
            if (mu_button(ctx, "Reset"))       st->counter = 0;
            mu_end_window(ctx);
        }
        mu_end(ctx);
    }
    out.font_px = g_font_px;
    out.tooltip_text = "";
    return out;
}

void app_shutdown(void *raw) { (void)raw; }
