/* Shared native/freestanding-WASM bridge for the setup/draw guest API.
 * Compile with the selected app directory on the include path. Runtime UI
 * storage belongs to this single-app host, never to persistent AppState.
 */
#include "fastc.h"
#include "app_state.h"
#include <string.h>

extern void setup(App *, AppState *) __attribute__((weak));
extern void draw(App *, AppState *);

static App guest;

static int guest_text_width(mu_Font font, const char *text, int len) {
    if (len < 0) len = (int)strlen(text);
    if (guest.host && guest.host->measure_text)
        return (int)guest.host->measure_text((S32)(usize)font, guest.text.size, text, len);
    return (int)(len * guest.text.size * 0.55f);
}

static int guest_text_height(mu_Font font) {
    (void)font;
    return (int)guest.text.size;
}

U32 app_api_version(void) { return PLATFORM_PLUGIN_API_VERSION; }
U64 app_state_size(void) { return (U64)sizeof(AppState); }

void app_init(void *state, mu_Context *ctx, const HostAPI *host) {
    mu_init(ctx);
    ctx->text_width = guest_text_width;
    ctx->text_height = guest_text_height;
    fastc_init(&guest, ctx, host);
    if (setup) setup(&guest, (AppState *)state);
}

FrameOutput app_step(void *state, Arena *arena, mu_Context *ctx,
                     FrameInput in, InputPrev prev) {
    (void)ctx;
    (void)prev;
    undo_bind(&guest, state, sizeof(AppState));
    fastc_begin(&guest, &in, arena);
    draw(&guest, (AppState *)state);
    return fastc_end(&guest);
}

void app_shutdown(void *state) {
    (void)state;
    fastc_shutdown(&guest);
}
