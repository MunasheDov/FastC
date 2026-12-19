/* Shared native/freestanding-WASM bridge for the setup/draw guest API.
 * Compiled once per platform; per-app generated *_meta.c supplies the
 * type-safe AppState size and setup/draw thunks so this TU never depends
 * on any individual app's app_state.h.
 */
#define DRAW_STREAM_OPS
#include "fastc.h"

extern u64  fastc_app_state_size(void);
extern void fastc_app_setup(App *, void *);
extern void fastc_app_draw(App *, void *);

static App guest;

u32 app_api_version(void) { return PLATFORM_PLUGIN_API_VERSION; }
u64 app_state_size(void) { return fastc_app_state_size(); }

void app_init(void *state, DrawStream *ds, const HostAPI *host) {
    draw_stream_reset(ds);
    fastc_init(&guest, ds, host);
    fastc_app_setup(&guest, state);
}

FrameOutput app_step(void *state, Arena *arena, DrawStream *ds, FrameInput in) {
    (void)ds;
    undo_bind(&guest, state, (usize)fastc_app_state_size());
    fastc_begin(&guest, &in, arena);
    fastc_app_draw(&guest, state);
    return fastc_end(&guest);
}

void app_shutdown(void *state) {
    (void)state;
    fastc_shutdown(&guest);
}
