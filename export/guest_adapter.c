/* Shared native/freestanding-WASM bridge for the setup/draw guest API.
 * Compile with the selected app directory on the include path. Runtime UI
 * storage belongs to this single-app host, never to persistent AppState.
 */
#include <stdlib.h>
#include <string.h>
#define DRAW_STREAM_OPS
#include "fastc.h"
#include "app_state.h"

extern void setup(App *, AppState *) __attribute__((weak));
extern void draw(App *, AppState *);

static App guest;

U32 app_api_version(void) { return PLATFORM_PLUGIN_API_VERSION; }
U64 app_state_size(void) { return (U64)sizeof(AppState); }

void app_init(void *state, DrawStream *ds, const HostAPI *host) {
    draw_stream_reset(ds);
    fastc_init(&guest, ds, host);
    if (setup) setup(&guest, (AppState *)state);
}

FrameOutput app_step(void *state, Arena *arena, DrawStream *ds,
                     FrameInput in, InputPrev prev) {
    (void)ds;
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
