#ifndef PLATFORM_PLUGIN_API_H
#define PLATFORM_PLUGIN_API_H

/*
 * Freestanding, versioned plugin contract (Eskil Steenberg / Dependable C style).
 * Zero libc headers — every app plugin includes this + its own app_state.h.
 */

#include "base.h"
#include "dependable_c.h"
#include "microui.h"

#define PLATFORM_PLUGIN_API_VERSION 1

/* Font tags passed to mu_draw_text() and (S32)(usize)font to host->measure_text() */
#define FONT_REGULAR_TAG ((mu_Font)(usize)0)
#define FONT_BOLD_TAG    ((mu_Font)(usize)1)
#define FONT_SMALL_TAG   ((mu_Font)(usize)2)
#define FONT_LARGE_TAG   ((mu_Font)(usize)3)
#define FONT_TITLE_TAG   ((mu_Font)(usize)4)

/* Custom RGBA texture icon IDs: pass MU_ICON_TEX(tex_id) to mu_draw_icon() */
#define MU_ICON_TEX_BASE 100
#define MU_ICON_TEX(id)  (MU_ICON_TEX_BASE + (id))
#define HOST_MAX_TEXTURES 32

typedef struct {
    F32 x;
    F32 y;
} Vec2;

/* Generic host services provided to every app plugin */
typedef struct {
    U32   api_version;
    U32   struct_size;
    /* font_tag: 0=regular, 1=bold, 2=small (0.8x), 3=large (1.35x), 4=title (1.75x bold) */
    F32   (*measure_text)(S32 font_tag, F32 font_px, const char *text, S32 len);
    void  (*set_clipboard)(const char *text);
    F32   (*math_powf)(F32 x, F32 y);
    F32   (*math_cbrtf)(F32 x);
    F32   (*math_expf)(F32 x);
    /* Extension registry: plugins request optional host modules by name (e.g. "sysinfo") */
    void *(*get_extension)(const char *name);
    /* Upload RGBA8888 pixels into texture slot 1..HOST_MAX_TEXTURES; draw via mu_draw_icon(ctx, MU_ICON_TEX(id), r, tint) */
    S32   (*upload_texture)(S32 tex_id, S32 w, S32 h, const U8 *rgba);
    /* Non-zero entropy seed from OS clock/urandom for PRNG initialization */
    U64   (*rng_seed)(void);
    /* Scoped persistence under <app_dir>/.save/<name> (returns 1 on success, 0 on error) */
    S32   (*save_file)(const char *name, const void *data, U64 size);
    S32   (*load_file)(const char *name, void *buf, U64 cap, U64 *out_size);
} HostAPI;

/* Freestanding key codes (0..127) for FrameInput.keys_down / keys_pressed */
enum {
    KEY_NONE      = 0,
    KEY_LEFT      = 1,
    KEY_RIGHT     = 2,
    KEY_UP        = 3,
    KEY_DOWN      = 4,
    KEY_BACKSPACE = 8,
    KEY_TAB       = 9,
    KEY_ENTER     = 13,
    KEY_SHIFT     = 16,
    KEY_CTRL      = 17,
    KEY_ALT       = 18,
    KEY_ESCAPE    = 27,
    KEY_SPACE     = 32
    /* Printable ASCII '0'..'9' (48..57) and 'a'..'z' (97..122) use their ASCII values */
};

/* Interchangeable InputPort payload fed from X11, UDP, crash-replay, or eval C snippets */
typedef struct {
    U32   struct_size;
    S32   screen_w;
    S32   screen_h;
    F32   dt;
    U64   time_ns;          /* monotonic nanoseconds since platform start */
    Vec2  mouse_pos;
    S32   nav_back;
    S32   nav_forward;
    S32   font_inc;
    S32   font_dec;
    S32   font_reset;
    F32   wheel_x;
    F32   wheel_y;
    S32   ctrl_held;
    S32   has_events;
    S32   resized;
    U32   keys_down[4];     /* 128-bit bitmask of currently held keys */
    U32   keys_pressed[4];  /* 128-bit bitmask of keys freshly pressed this frame */
} FrameInput;

internal inline B32 input_key_down(const FrameInput *in, S32 key) {
    if (!in || key <= 0 || key >= 128) return 0;
    return (in->keys_down[key >> 5] & (1u << (key & 31))) != 0;
}

internal inline B32 input_key_pressed(const FrameInput *in, S32 key) {
    if (!in || key <= 0 || key >= 128) return 0;
    return (in->keys_pressed[key >> 5] & (1u << (key & 31))) != 0;
}

/* Interchangeable OutputPort metadata returned by plugin step() */
typedef struct {
    S32         did_draw;
    S32         want_continuous_redraw;
    S32         want_hand_cursor;
    F32         font_px;
    const char *window_title;
    const char *tooltip_text;
    F32         copy_toast_timer;
    Vec2        copy_toast_pos;
} FrameOutput;

/* Standard entry points exported by every app plugin (app.c) */
typedef struct {
    U32         (*api_version)(void);
    U64         (*state_size)(void);
    void        (*init)(void *state, mu_Context *ctx, const HostAPI *host);
    void        (*reloaded)(void *state, mu_Context *ctx, const HostAPI *host);
    FrameOutput (*step)(void *state, Arena *frame_arena, mu_Context *ctx, FrameInput input);
    void        (*shutdown)(void *state);
} PluginProcs;

#endif /* PLATFORM_PLUGIN_API_H */
