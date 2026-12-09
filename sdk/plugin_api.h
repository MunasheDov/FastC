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
#define FONT_BOLD_TAG ((mu_Font)(usize)1)

typedef struct {
    F32 x;
    F32 y;
} Vec2;

/* Generic host services provided to every app plugin */
typedef struct {
    U32   api_version;
    F32   (*measure_text)(S32 is_bold, F32 font_px, const char *text, S32 len);
    void  (*set_clipboard)(const char *text);
    F32   (*math_powf)(F32 x, F32 y);
    F32   (*math_cbrtf)(F32 x);
    F32   (*math_expf)(F32 x);
    /* Extension registry: plugins request optional host modules by name (e.g. "sysinfo") */
    void *(*get_extension)(const char *name);
} HostAPI;

/* Interchangeable InputPort payload fed from X11, UDP, crash-replay, or eval C snippets */
typedef struct {
    S32   screen_w;
    S32   screen_h;
    F32   dt;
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
} FrameInput;

/* Interchangeable OutputPort metadata returned by plugin step() */
typedef struct {
    S32         did_draw;
    S32         want_hand_cursor;
    F32         font_px;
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
