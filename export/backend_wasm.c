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
 * Drawing goes to imported JS hooks so the module links and runs headless
 * in Node/wasmtime-style hosts for logic tests, and renders for real when
 * a browser host provides the hooks.
 *
 * Audio: analysis/capture always run (host/audio.c wasm stub path);
 * audible output requires the JS host's WebAudio bridge (documented v1).
 */

#include <string.h>
#include "host_internal.h"

/* JS host hooks (module "env"): the host page MUST provide them (headless
   Node harnesses provide no-op counters). Weak would resolve to null under
   wasm-ld and silently skip drawing. */
extern void wasm_js_begin_frame(int win_w, int win_h);
extern void wasm_js_end_frame(void);
extern void wasm_js_present_rect(int x, int y, int w, int h, unsigned int rgba);
extern void wasm_js_present_sdf(float x, float y, float w, float h,
                                unsigned int c0, unsigned int c1,
                                unsigned int c2, unsigned int c3,
                                float r0, float r1, float r2, float r3,
                                float border, float softness);
extern void wasm_js_present_text(int x, int y, int len, const char *s,
                                 unsigned int rgba, int font_tag, float font_px);
extern void wasm_js_present_icon(int id, int x, int y, int w, int h, unsigned int rgba);
extern void wasm_js_set_title(const char *s);
extern void wasm_js_set_cursor(int cursor_kind);
extern void wasm_js_set_tooltip(const char *s, float mx, float my);
extern void wasm_js_clip(int x, int y, int w, int h);

static int g_w = 1280, g_h = 800;
static int g_last_cursor = -1;
static int g_had_tooltip = 0;

int backend_init(int headless, int win_w, int win_h) {
    (void)headless;
    g_w = win_w > 0 ? win_w : 1280;
    g_h = win_h > 0 ? win_h : 800;
    g_rt.win_w = g_w;
    g_rt.win_h = g_h;
    g_last_cursor = -1;
    g_had_tooltip = 0;
    return 1;
}

void backend_shutdown(void) {}

void backend_pump_events(void) {
    /* Input arrives via fastc_inject_* exports called by the host page
       (keyboard/mouse/text), which write directly into g_rt pending queues
       here. Nothing to poll in freestanding wasm. */
}

int backend_event_fd(void) { return -1; }

static unsigned int pack_rgba(DrawColor c) {
    return ((unsigned int)c.r) | ((unsigned int)c.g << 8) |
           ((unsigned int)c.b << 16) | ((unsigned int)c.a << 24);
}

static float wasm_font_tag_scale(i32 font_tag) {
    switch (font_tag) {
        case FONT_SMALL: return 0.85f;
        case FONT_LARGE: return 1.35f;
        case FONT_TITLE: return 1.65f;
        default:         return 1.0f;
    }
}

void backend_present(const DrawStream *ds, const FrameOutput *out, Vec2 mp, int win_w, int win_h) {
    int pw = win_w > 0 ? win_w : g_w;
    int ph = win_h > 0 ? win_h : g_h;
    float base_font_px = (out && out->font_px > 0.0f) ? out->font_px
                       : ((ds && ds->font_px > 0.0f) ? ds->font_px : 16.0f);

    if (out && out->window_title && out->window_title[0]) {
        wasm_js_set_title(out->window_title);
    }

    if (out) {
        int cursor = out->cursor_kind;
        if (cursor <= UI_CURSOR_DEFAULT && out->want_hand_cursor) {
            cursor = UI_CURSOR_HAND;
        }
        if (cursor < 0 || cursor >= UI_CURSOR_COUNT) {
            cursor = UI_CURSOR_DEFAULT;
        }
        if (cursor != g_last_cursor) {
            g_last_cursor = cursor;
            wasm_js_set_cursor(cursor);
        }
    }

    wasm_js_begin_frame(pw, ph);
    if (ds) {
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
                case DRAW_CMD_SDF: {
                    const DrawSDFRect *r = &cmd->u.sdf.rect;
                    wasm_js_present_sdf(r->x, r->y, r->w, r->h,
                                        pack_rgba(r->colors[0]), pack_rgba(r->colors[1]),
                                        pack_rgba(r->colors[2]), pack_rgba(r->colors[3]),
                                        r->radii[0], r->radii[1],
                                        r->radii[2], r->radii[3],
                                        r->border, r->softness);
                    break;
                }
                case DRAW_CMD_TEXT: {
                    const char *s = draw_stream_text_str(ds, cmd);
                    float px = cmd->u.text.font_px > 0.0f ? cmd->u.text.font_px : base_font_px;
                    wasm_js_present_text(cmd->u.text.pos.x, cmd->u.text.pos.y,
                                         (int)cmd->u.text.text_len, s,
                                         pack_rgba(cmd->u.text.color),
                                         cmd->u.text.font_tag, px);
                    break;
                }
                case DRAW_CMD_ICON:
                    if (cmd->u.icon.id > UI_ICON_NONE) {
                        wasm_js_present_icon(cmd->u.icon.id,
                                             cmd->u.icon.rect.x, cmd->u.icon.rect.y,
                                             cmd->u.icon.rect.w, cmd->u.icon.rect.h,
                                             pack_rgba(cmd->u.icon.color));
                    }
                    break;
                default:
                    break;
            }
        }
    }

    if (out && out->tooltip_text && out->tooltip_text[0]) {
        g_had_tooltip = 1;
        wasm_js_set_tooltip(out->tooltip_text, mp.x, mp.y);
    } else if (g_had_tooltip) {
        g_had_tooltip = 0;
        wasm_js_set_tooltip("", mp.x, mp.y);
    }

    wasm_js_end_frame();
}

float backend_measure_text(i32 font_tag, float font_px, const char *text, i32 len) {
    /* Match host scaling for layout parity. */
    if (!text || len <= 0) return 0.0f;
    float base_px = font_px > 0.0f ? font_px : 16.0f;
    float px = base_px * wasm_font_tag_scale(font_tag);
    float advance = (font_tag == FONT_MONO) ? FONT_MONO_ADVANCE : 0.55f;
    return (float)len * (px * advance);
}

void backend_set_clipboard(const char *text) {
    (void)text;
    /* Clipboard bridge is a JS host concern (navigator.clipboard). */
}

void backend_set_image_provider(BackendImageFn fn) {
    (void)fn;
}

/* ---- JS host injection points (called from wasm_host.js) ---- */
/* These write the same pending queues the X11 backend fills. */
__attribute__((export_name("fastc_inject_key")))
void wasm_inject_key(int keycode, int down) {
    if (keycode <= 0 || keycode >= 128) return;
    if (down) {
        if (!platform_key_mask_get(g_rt.in.held_keys, keycode))
            platform_key_mask_set(g_rt.in.pending_keys_down, keycode);
        platform_key_mask_set(g_rt.in.held_keys, keycode);
    } else {
        if (platform_key_mask_get(g_rt.in.held_keys, keycode))
            platform_key_mask_set(g_rt.in.pending_keys_up, keycode);
        platform_key_mask_clear(g_rt.in.held_keys, keycode);
    }
}

__attribute__((export_name("fastc_inject_mouse")))
void wasm_inject_mouse(int x, int y, int button, int down) {
    g_rt.in.mouse_pos.x = (float)x;
    g_rt.in.mouse_pos.y = (float)y;
    if (button >= MOUSE_BUTTON_LEFT && button <= MOUSE_BUTTON_FORWARD) {
        u32 bit = 1u << button;
        if (down) {
            if ((g_rt.in.held_mouse & bit) == 0) g_rt.in.pending_mouse_down |= bit;
            g_rt.in.held_mouse |= bit;
        } else {
            if ((g_rt.in.held_mouse & bit) != 0) g_rt.in.pending_mouse_up |= bit;
            g_rt.in.held_mouse &= ~bit;
        }
    }
}

static char g_wasm_text_scratch[HOST_TEXT_INPUT_MAX];

__attribute__((export_name("fastc_text_scratch")))
char *wasm_text_scratch(void) {
    return g_wasm_text_scratch;
}

__attribute__((export_name("fastc_inject_text")))
void wasm_inject_text(const char *s, int len) {
    if (!s || len <= 0) return;
    u32 room = (u32)HOST_TEXT_INPUT_MAX - g_rt.in.pending_text_len;
    u32 n = (u32)len < room ? (u32)len : room;
    if (n > 0) {
        memcpy(g_rt.in.pending_text + g_rt.in.pending_text_len, s, n);
        g_rt.in.pending_text_len += n;
    }
}

__attribute__((export_name("fastc_inject_wheel")))
void wasm_inject_wheel(float dx, float dy) {
    g_rt.in.pending_wheel_x += dx;
    g_rt.in.pending_wheel_y += dy;
}

__attribute__((export_name("fastc_resize")))
void wasm_resize(int w, int h) {
    if (w > 0 && h > 0) {
        g_rt.win_w = w;
        g_rt.win_h = h;
        g_rt.in.pending_resized = 1;
    }
}
