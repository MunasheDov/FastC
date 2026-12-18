/*
 * wasm_main.c - Freestanding wasm32 export entry (no libc, no emscripten).
 *
 * Exports for the JS host page (export/wasm_host.js):
 *   fastc_init(app_dir_hint)      -> 1 ok
 *   fastc_frame(dt_ms)            -> runs one app_step, presents via hooks
 *   fastc_state_size()            -> AppState bytes (for host introspection)
 *   memory                        -> linear memory (host reads state if needed)
 *
 * Build (see Makefile wasm-export):
 *   clang --target=wasm32 -nostdlib -ffreestanding -O2 \
 *     -Iinclude -Ihost -Ithird_party/unravel -Ithird_party/stb \
 *     -Wl,--export=fastc_init -Wl,--export=fastc_frame ...
 *
 * libc gaps filled by export/freestanding.c (malloc/free/memcpy/clock stubs
 * backed by a static arena + imported JS clock when available).
 */

#include "host_internal.h"

extern u32 app_api_version(void);
extern u64 app_state_size(void);
extern void app_init(void *state, DrawStream *ds, const HostAPI *host);
extern FrameOutput app_step(void *state, Arena *arena, DrawStream *ds, FrameInput in, InputPrev prev);
extern void app_shutdown(void *state);

PlatformRuntime g_rt;

static HostAPI g_host_api;
static void *g_state = NULL;
static DrawStream *g_ds = NULL;
static Arena *g_arena = NULL;
static int g_inited = 0;
static double g_last_ms = 0.0;

extern double wasm_js_now_ms(void) __attribute__((weak));
extern void *wasm_js_audio_push(const float *samples, int frames, int channels)
    __attribute__((weak));

static double host_now_ms(void) {
    if (wasm_js_now_ms) return wasm_js_now_ms();
    return g_last_ms; /* frozen clock when no host clock: deterministic */
}

static i32 wasm_audio_push(const f32 *samples, i32 frames, i32 channels) {
    if (wasm_js_audio_push) {
        wasm_js_audio_push(samples, frames, channels);
        return frames;
    }
    return frames; /* analysis-only in freestanding v1 */
}

static i32 wasm_audio_tone(f32 freq, i32 ms, f32 vol) {
    (void)freq;
    (void)ms;
    (void)vol;
    return 0; /* tone generation lives in the JS host bridge (v1) */
}

static i32 wasm_audio_stats(AudioStats *out) {
    if (!out) return 0;
    MemoryZero(out, sizeof(*out));
    out->struct_size = (u32)sizeof(AudioStats);
    out->sample_rate = HOST_AUDIO_SAMPLE_RATE;
    out->channels = HOST_AUDIO_CHANNELS;
    out->backend_id = 4; /* wasm */
    out->running = wasm_js_audio_push ? 1u : 0u;
    return 1;
}

/* Minimal prefill (mirrors host/jit_host.c semantics, wasm-local copy so
   the freestanding link needs no JIT-host TUs). */
static void wasm_prefill(FrameInput *in, float dt) {
    FrameInput *prev = g_rt.has_prev_input ? &g_rt.prev_input : NULL;
    in->struct_size = (u32)sizeof(FrameInput);
    in->screen_w = g_rt.win_w;
    in->screen_h = g_rt.win_h;
    in->dt = dt;
    in->time_ns = (u64)(host_now_ms() * 1000000.0);
    in->mouse_x = g_rt.mouse_pos.x;
    in->mouse_y = g_rt.mouse_pos.y;
    in->mouse_dx = prev ? (in->mouse_x - prev->mouse_x) : 0.0f;
    in->mouse_dy = prev ? (in->mouse_y - prev->mouse_y) : 0.0f;
    for (int i = 0; i < 4; i++) {
        in->keys_went_down[i] |= g_rt.pending_keys_down[i];
        in->keys_went_up[i] |= g_rt.pending_keys_up[i];
        in->keys_repeat[i] |= g_rt.pending_keys_repeat[i];
    }
    in->mouse_went_down |= g_rt.pending_mouse_down;
    in->mouse_went_up |= g_rt.pending_mouse_up;
    if (g_rt.pending_nav_back) in->nav_back = 1;
    if (g_rt.pending_nav_forward) in->nav_forward = 1;
    if (g_rt.pending_font_inc) in->font_inc = 1;
    if (g_rt.pending_font_dec) in->font_dec = 1;
    if (g_rt.pending_font_reset) in->font_reset = 1;
    if (g_rt.pending_resized) in->resized = 1;
    in->wheel_x += g_rt.pending_wheel_x;
    in->wheel_y += g_rt.pending_wheel_y;
    if (g_rt.pending_text_len > 0) {
        u32 room = (u32)HOST_TEXT_INPUT_MAX - in->text_len;
        u32 n = g_rt.pending_text_len < room ? g_rt.pending_text_len : room;
        MemoryCopy(in->text + in->text_len, g_rt.pending_text, n);
        in->text_len += n;
    }
    MemoryZero(g_rt.pending_keys_down, sizeof(g_rt.pending_keys_down));
    MemoryZero(g_rt.pending_keys_up, sizeof(g_rt.pending_keys_up));
    MemoryZero(g_rt.pending_keys_repeat, sizeof(g_rt.pending_keys_repeat));
    g_rt.pending_mouse_down = 0;
    g_rt.pending_mouse_up = 0;
    g_rt.pending_nav_back = 0;
    g_rt.pending_nav_forward = 0;
    g_rt.pending_font_inc = 0;
    g_rt.pending_font_dec = 0;
    g_rt.pending_font_reset = 0;
    g_rt.pending_resized = 0;
    g_rt.pending_wheel_x = 0.0f;
    g_rt.pending_wheel_y = 0.0f;
    MemoryZero(g_rt.pending_text, sizeof(g_rt.pending_text));
    g_rt.pending_text_len = 0;
    MemoryCopy(in->keys_held, g_rt.held_keys, sizeof(in->keys_held));
    in->mouse_held = g_rt.held_mouse;
    in->modifiers = 0;
    if (platform_key_mask_get(in->keys_held, KEY_SHIFT)) in->modifiers |= MODIFIER_SHIFT;
    if (platform_key_mask_get(in->keys_held, KEY_CTRL)) in->modifiers |= MODIFIER_CTRL;
    if (platform_key_mask_get(in->keys_held, KEY_ALT)) in->modifiers |= MODIFIER_ALT;
    if ((in->keys_went_down[0] | in->keys_went_down[1] | in->keys_went_down[2] | in->keys_went_down[3]) ||
        in->mouse_went_down || in->text_len > 0 || in->wheel_x != 0.0f || in->wheel_y != 0.0f ||
        in->mouse_dx != 0.0f || in->mouse_dy != 0.0f || in->resized)
        in->has_events = 1;
}

__attribute__((export_name("fastc_init")))
int fastc_init_wasm(int win_w, int win_h) {
    MemoryZero(&g_rt, sizeof(g_rt));
    g_rt.win_w = win_w > 0 ? win_w : 1280;
    g_rt.win_h = win_h > 0 ? win_h : 800;
    if (app_api_version() != PLATFORM_PLUGIN_API_VERSION) return 0;
    if (!backend_init(0, g_rt.win_w, g_rt.win_h)) return 0;

    MemoryZero(&g_host_api, sizeof(g_host_api));
    g_host_api.api_version = PLATFORM_PLUGIN_API_VERSION;
    g_host_api.struct_size = (u32)sizeof(HostAPI);
    g_host_api.measure_text = backend_measure_text;
    g_host_api.set_clipboard = backend_set_clipboard;
    g_host_api.math_powf = NULL; /* filled below via libm-free shims */
    extern float wasm_powf(float, float);
    extern float wasm_cbrtf(float);
    extern float wasm_expf(float);
    g_host_api.math_powf = wasm_powf;
    g_host_api.math_cbrtf = wasm_cbrtf;
    g_host_api.math_expf = wasm_expf;
    g_host_api.get_extension = NULL;
    g_host_api.upload_texture = backend_upload_texture;
    g_host_api.rng_seed = NULL; /* set below */
    extern u64 wasm_rng_seed(void);
    g_host_api.rng_seed = wasm_rng_seed;
    extern i32 wasm_save_file(const char *, const void *, u64);
    extern i32 wasm_load_file(const char *, void *, u64, u64 *);
    g_host_api.save_file = wasm_save_file;
    g_host_api.load_file = wasm_load_file;
    g_host_api.audio_push = wasm_audio_push;
    g_host_api.audio_tone = wasm_audio_tone;
    g_host_api.audio_stats = wasm_audio_stats;

    u64 sz = app_state_size();
    g_state = os_mem_calloc(1, (usize)sz);
    if (!g_state) return 0;
    g_ds = &g_rt.draw_stream;
    draw_stream_init(g_ds);
    g_arena = &g_rt.frame_arena;
    static unsigned char arena_mem[4 * 1024 * 1024];
    *g_arena = arena_from_buffer(arena_mem, sizeof(arena_mem));
    app_init(g_state, g_ds, &g_host_api);
    g_last_ms = host_now_ms();
    g_inited = 1;
    return 1;
}

__attribute__((export_name("fastc_frame")))
int fastc_frame_wasm(float dt_ms) {
    if (!g_inited) return 0;
    backend_pump_events();
    FrameInput in;
    MemoryZero(&in, sizeof(in));
    float dt = dt_ms > 0.0f ? dt_ms * 0.001f : 0.0166667f;
    wasm_prefill(&in, dt);
    InputPrev prev = g_rt.has_prev_input ? (InputPrev)&g_rt.prev_input : NULL;
    *g_arena = arena_from_buffer(g_arena->base, g_arena->cap);
    /* arenas: rewind by reconstructing from base/cap */
    FrameOutput out = app_step(g_state, g_arena, g_ds, in, prev);
    if (out.did_draw) {
        Vec2 mp;
        mp.x = in.mouse_x;
        mp.y = in.mouse_y;
        backend_present(g_ds, &out, mp, g_rt.win_w, g_rt.win_h);
    }
    g_rt.prev_input = in;
    g_rt.has_prev_input = 1;
    g_last_ms = host_now_ms();
    return out.did_draw ? 1 : 0;
}

__attribute__((export_name("fastc_state_size")))
unsigned int fastc_state_size_wasm(void) {
    return (unsigned int)app_state_size();
}

__attribute__((export_name("fastc_shutdown")))
void fastc_shutdown_wasm(void) {
    if (g_inited && g_state) app_shutdown(g_state);
    if (g_ds) draw_stream_free(g_ds);
    backend_shutdown();
    g_inited = 0;
}
