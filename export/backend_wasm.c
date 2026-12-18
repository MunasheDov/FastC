/*
 * backend_wasm.c - Freestanding wasm32 backend for the standalone export.
 *
 * Build: clang --target=wasm32 -nostdlib -ffreestanding (no emscripten,
 * no wasi sysroot). The JS host page (see export/wasm_host.js) owns the
 * canvas/WebAudio/input and drives frames via exported `fastc_frame`.
 *
 * This TU implements the backend seam only:
 *   backend_init/shutdown/pump_events/event_fd/present/measure_text/
 *   set_clipboard/upload_texture
 * Drawing goes to imported JS hooks (weak symbols default to no-op) so the
 * module links and runs headless in Node/wasmtime-style hosts for logic
 * tests, and renders for real when a browser host provides the hooks.
 *
 * Audio: analysis/capture always run (host/audio.c wasm stub path);
 * audible output requires the JS host's WebAudio bridge (documented v1).
 */

#include "host_internal.h"

/* JS host hooks. Strong imports (module "env"): the host page MUST provide
   them (headless Node harnesses provide no-op counters). Weak would resolve
   to null under wasm-ld and silently skip drawing. */
extern void wasm_js_present_rect(int x, int y, int w, int h, unsigned int rgba);
extern void wasm_js_present_text(int x, int y, int len, const char *s, unsigned int rgba);
extern void wasm_js_set_title(const char *s);
extern void wasm_js_clip(int x, int y, int w, int h);

static int g_w = 1280, g_h = 800;
static int g_last_hand = -1;

int backend_init(int headless, int win_w, int win_h) {
    (void)headless;
    g_w = win_w > 0 ? win_w : 1280;
    g_h = win_h > 0 ? win_h : 800;
    g_rt.win_w = g_w;
    g_rt.win_h = g_h;
    return 1;
}

void backend_shutdown(void) {}

void backend_pump_events(void) {
    /* Input arrives via wasm_js_inject_* exports called by the host page
       (keyboard/mouse/text), which write directly into g_rt pending queues
       here. Nothing to poll in freestanding wasm. */
}

int backend_event_fd(void) { return -1; }

static unsigned int pack_rgba(mu_Color c) {
    return ((unsigned int)c.r) | ((unsigned int)c.g << 8) |
           ((unsigned int)c.b << 16) | ((unsigned int)c.a << 24);
}

void backend_present(const DrawStream *ds, const FrameOutput *out, Vec2 mp, int win_w, int win_h) {
    (void)mp;
    (void)win_w;
    (void)win_h;
    if (out && out->window_title && out->window_title[0]) {
        wasm_js_set_title(out->window_title);
    }
    if (!ds) return;
    for (u32 i = 0; i < ds->cmd_count; ++i) {
        const DrawCmd *cmd = &ds->cmds[i];
        switch (cmd->type) {
            case DRAW_CMD_CLIP:
                wasm_js_clip(cmd->u.clip.rect.x, cmd->u.clip.rect.y,
                             cmd->u.clip.rect.w, cmd->u.clip.rect.h);
                break;
            case DRAW_CMD_RECT:
                wasm_js_present_rect(cmd->u.rect.rect.x, cmd->u.rect.rect.y,
                                     cmd->u.rect.rect.w, cmd->u.rect.rect.h,
                                     pack_rgba(cmd->u.rect.color));
                break;
            case DRAW_CMD_SDF:
                wasm_js_present_rect((int)cmd->u.sdf.rect.x, (int)cmd->u.sdf.rect.y,
                                     (int)cmd->u.sdf.rect.w, (int)cmd->u.sdf.rect.h,
                                     pack_rgba(cmd->u.sdf.rect.colors[0]));
                break;
            case DRAW_CMD_TEXT: {
                const char *s = draw_stream_text_str(ds, cmd);
                wasm_js_present_text(cmd->u.text.pos.x, cmd->u.text.pos.y,
                                     (int)cmd->u.text.text_len, s,
                                     pack_rgba(cmd->u.text.color));
                break;
            }
            case DRAW_CMD_ICON:
                /* Texture icons need the JS atlas upload (v1: skip). */
                break;
            default: break;
        }
    }
    (void)g_last_hand;
}

float backend_measure_text(i32 font_tag, float font_px, const char *text, i32 len) {
    /* Must match host scaling (0.8/1.35/1.75) for layout parity. */
    float scale = 1.0f;
    if (font_tag == 2) scale = 0.80f;
    else if (font_tag == 3) scale = 1.35f;
    else if (font_tag == 4) scale = 1.75f;
    if (!text || len <= 0) return 0.0f;
    float px = font_px * scale;
    return (float)len * (px * 0.55f);
}

void backend_set_clipboard(const char *text) {
    (void)text;
    /* Clipboard bridge is a JS host concern (navigator.clipboard). */
}

i32 backend_upload_texture(i32 tex_id, i32 w, i32 h, const u8 *rgba) {
    (void)tex_id;
    (void)w;
    (void)h;
    (void)rgba;
    return 0; /* v1: no texture upload in freestanding wasm */
}

/* ---- JS host injection points (called from wasm_host.js) ---- */
/* These write the same pending queues the X11 backend fills. */
__attribute__((export_name("fastc_inject_key")))
void wasm_inject_key(int keycode, int down) {
    if (keycode <= 0 || keycode >= 128) return;
    if (down) {
        if (!platform_key_mask_get(g_rt.held_keys, keycode))
            platform_key_mask_set(g_rt.pending_keys_down, keycode);
        platform_key_mask_set(g_rt.held_keys, keycode);
    } else {
        if (platform_key_mask_get(g_rt.held_keys, keycode))
            platform_key_mask_set(g_rt.pending_keys_up, keycode);
        platform_key_mask_clear(g_rt.held_keys, keycode);
    }
}

__attribute__((export_name("fastc_inject_mouse")))
void wasm_inject_mouse(int x, int y, int button, int down) {
    g_rt.mouse_pos.x = (float)x;
    g_rt.mouse_pos.y = (float)y;
    if (button >= 1 && button <= 3) {
        u32 bit = 1u << button;
        if (down) {
            if ((g_rt.held_mouse & bit) == 0) g_rt.pending_mouse_down |= bit;
            g_rt.held_mouse |= bit;
        } else {
            if ((g_rt.held_mouse & bit) != 0) g_rt.pending_mouse_up |= bit;
            g_rt.held_mouse &= ~bit;
        }
    }
}

__attribute__((export_name("fastc_inject_text")))
void wasm_inject_text(const char *s, int len) {
    if (!s || len <= 0) return;
    u32 room = (u32)HOST_TEXT_INPUT_MAX - g_rt.pending_text_len;
    u32 n = (u32)len < room ? (u32)len : room;
    if (n > 0) {
        memcpy(g_rt.pending_text + g_rt.pending_text_len, s, n);
        g_rt.pending_text_len += n;
    }
}

__attribute__((export_name("fastc_inject_wheel")))
void wasm_inject_wheel(float dx, float dy) {
    g_rt.pending_wheel_x += dx;
    g_rt.pending_wheel_y += dy;
}

__attribute__((export_name("fastc_resize")))
void wasm_resize(int w, int h) {
    if (w > 0 && h > 0) {
        g_rt.win_w = w;
        g_rt.win_h = h;
        g_rt.pending_resized = 1;
    }
}
