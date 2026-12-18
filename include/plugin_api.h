#ifndef PLATFORM_PLUGIN_API_H
#define PLATFORM_PLUGIN_API_H

/*
 * Freestanding, versioned plugin contract (Eskil Steenberg / Dependable C style).
 * Zero libc headers — every app plugin includes this + its own app_state.h.
 */

#include "base.h"
#include "dependable_c.h"
#include "draw_stream.h"

#define PLATFORM_PLUGIN_API_VERSION 1

/* Font tags passed to mu_draw_text() and (S32)(usize)font to host->measure_text() */
#define FONT_REGULAR_TAG ((mu_Font)(usize)0)
#define FONT_BOLD_TAG    ((mu_Font)(usize)1)
#define FONT_SMALL_TAG   ((mu_Font)(usize)2)
#define FONT_LARGE_TAG   ((mu_Font)(usize)3)
#define FONT_TITLE_TAG   ((mu_Font)(usize)4)
#define FONT_MONO_ID     5
#define FONT_MONO_TAG    ((mu_Font)(usize)FONT_MONO_ID)
#define FONT_MONO_ADVANCE 0.625f /* 10 px at 16 px */

/* Custom RGBA texture icon IDs: pass MU_ICON_TEX(tex_id) to mu_draw_icon() */
#define MU_ICON_TEX_BASE 100
#define MU_ICON_TEX(id)  (MU_ICON_TEX_BASE + (id))
#define HOST_MAX_TEXTURES 32
#define HOST_AUDIO_SAMPLE_RATE 48000
#define HOST_AUDIO_CHANNELS 2

typedef struct {
    f32 x;
    f32 y;
} Vec2;

/* Audio introspection snapshot (host-filled; see audio_stats tool). */
typedef struct {
    u32   struct_size;
    i32   sample_rate;
    i32   channels;
    u64   frames_pushed;
    u64   frames_dropped;
    u64   xruns;            /* backend underruns/overflows (silence-primed) */
    u64   clips;
    f32   peak;
    f32   rms;
    f32   spectrum[32];     /* log-band energies 20Hz..20kHz, 0..~1 */
    u32   backend_id;       /* 0 none, 1 alsa, 2 pulse, 3 wasapi, 4 wasm, 5 null */
    u32   running;          /* backend stream active */
} AudioStats;

#include "project_view.h"
#include "recorder_view.h"
/* Generic host services provided to every app plugin */
typedef struct {
    u32   api_version;
    u32   struct_size;
    /* font_tag: 0=regular, 1=bold, 2=small (0.8x), 3=large (1.35x), 4=title (1.75x bold), 5=mono */
    f32   (*measure_text)(i32 font_tag, f32 font_px, const char *text, i32 len);
    void  (*set_clipboard)(const char *text);
    f32   (*math_powf)(f32 x, f32 y);
    f32   (*math_cbrtf)(f32 x);
    f32   (*math_expf)(f32 x);
    /* Extension registry: plugins request optional host modules by name (e.g. "sysinfo") */
    void *(*get_extension)(const char *name);
    /* Upload RGBA8888 pixels into texture slot 1..HOST_MAX_TEXTURES; draw via mu_draw_icon(ctx, MU_ICON_TEX(id), r, tint) */
    i32   (*upload_texture)(i32 tex_id, i32 w, i32 h, const u8 *rgba);
    /* Non-zero entropy seed from OS clock/urandom for PRNG initialization */
    u64   (*rng_seed)(void);
    /* Scoped persistence under <app_dir>/.save/<name> (returns 1 on success, 0 on error) */
    i32   (*save_file)(const char *name, const void *data, u64 size);
    i32   (*load_file)(const char *name, void *buf, u64 cap, u64 *out_size);
    /* Audio (appended API; check struct_size before use in old plugins).
       Samples are float32 interleaved in [-1,1] (clipped by host).
       audio_push returns frames accepted. audio_tone is a convenience
       oscillator blip (sine, 10% fade in/out). agent introspection via
       the audio_stats MCP tool (see docs/AGENTS.md). */
    i32   (*audio_push)(const f32 *samples, i32 frames, i32 channels);
    i32   (*audio_tone)(f32 freq_hz, i32 duration_ms, f32 volume);
    i32   (*audio_stats)(AudioStats *out_stats);
    const ProjectAPI *project;
    /* Co-loaded manifest plugin runtime (safe copy-out state reads, messaging, and moldable view panes). */
    i32   (*plugin_count)(void);
    i32   (*plugin_state_copy)(const char *name, void *dst, u64 cap, u64 *out_size);
    i32   (*plugin_send)(const char *name, const char *command);
    i32   (*plugin_publish)(const char *sender_name, const char *message);
    i32   (*plugin_poll_outbox)(const char *name, char *dst, u64 cap);
    i32   (*plugin_info)(i32 index, char *name_dst, u64 name_cap, i32 *out_has_draw);
    i32   (*plugin_draw_pane)(const char *name, void *app, i32 x, i32 y, i32 w, i32 h, i32 hovered, i32 locked);
    i32   (*plugin_query)(const char *name, const char *topic, void *dst, u64 cap, u64 *out_size);
    const RecorderAPI *recorder;
} HostAPI;


/* Freestanding key codes (0..127). Printable ASCII uses its ASCII value:
   'a'..'z' (97..122), '0'..'9' (48..57), SPACE = 32, etc. */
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
    KEY_PAGEUP    = 19,
    KEY_PAGEDOWN  = 20,
    KEY_HOME      = 21,
    KEY_END       = 22,
    KEY_DELETE    = 23,
    KEY_ESCAPE    = 27,
    KEY_SPACE     = 32
};

/* Mouse buttons (bit indices into FrameInput.mouse_held/went_down/went_up) */
enum {
    MOUSE_BUTTON_NONE   = 0,
    MOUSE_BUTTON_LEFT   = 1,
    MOUSE_BUTTON_RIGHT  = 2,
    MOUSE_BUTTON_MIDDLE = 3
};

/* Modifier bits in FrameInput.modifiers (held set, either side) */
enum {
    MODIFIER_NONE  = 0,
    MODIFIER_SHIFT = 1,
    MODIFIER_CTRL  = 2,
    MODIFIER_ALT   = 4
};

#define HOST_TEXT_INPUT_MAX 64

/*
 * Interchangeable InputPort payload, prefilled by the host once per frame
 * from X11, MCP input injection, crash-replay, or eval snippets, then passed by
 * value to app_step. Naming follows karl2d (`key_went_down`, `key_is_held`,
 * `mouse_button_went_down`, `get_mouse_wheel_delta`, `get_typed_runes`...):
 * the *_went_* / mouse-delta fields are precomputed host-side deltas against
 * the previous frame (see input_key_went_down() etc. below); plugins never
 * need their own prev-frame bookkeeping.
 *
 * LAYOUT RULE (Marshal): this struct is also described by a Marshal schema
 * (see host/input_schema.h / `dump input`) used for inspection and
 * old->new migration. Marshal lays fields out packed with NO padding, so
 * this struct must stay alignment-free in C too: all 4-byte fields first
 * (the sole U64, time_ns, sits at offset 16), byte flags last, and explicit
 * `reserved` tail padding so packed size == C sizeof. Insert new 4-byte
 * fields before the U8 flag block and shrink `reserved` accordingly.
 */
typedef struct {
    u32   struct_size;
    i32   screen_w;
    i32   screen_h;
    f32   dt;
    u64   time_ns;          /* monotonic ns since host start; offset 16 keeps C==packed Marshal layout */
    f32   mouse_x;
    f32   mouse_y;
    f32   mouse_dx;         /* movement since previous frame (pixels) */
    f32   mouse_dy;
    f32   wheel_x;          /* wheel clicks this frame (get_mouse_wheel_delta_horizontal) */
    f32   wheel_y;          /* wheel clicks this frame, +up (get_mouse_wheel_delta) */
    u32   keys_held[4];     /* 128-bit mask: currently held keys */
    u32   keys_went_down[4];/* 128-bit mask: pressed this frame (no OS repeat) */
    u32   keys_went_up[4];  /* 128-bit mask: released this frame */
    u32   keys_repeat[4];   /* 128-bit mask: OS auto-repeat fired this frame */
    u32   mouse_held;       /* bitmask of MOUSE_BUTTON_* currently held */
    u32   mouse_went_down;  /* bitmask pressed this frame */
    u32   mouse_went_up;    /* bitmask released this frame */
    u32   modifiers;        /* bitmask of MODIFIER_* currently held */
    u8    text[HOST_TEXT_INPUT_MAX]; /* typed runes this frame (UTF-8/ASCII), NUL-padded */
    u32   text_len;         /* valid bytes in text[] (<= HOST_TEXT_INPUT_MAX) */
    u8    has_events;
    u8    resized;
    u8    nav_back;
    u8    nav_forward;
    u8    font_inc;
    u8    font_dec;
    u8    font_reset;
    u8    reserved[5];      /* explicit tail padding: packed Marshal size == sizeof(FrameInput) */
} FrameInput;

/* Borrowed previous-frame snapshot for user-computed deltas (keyboard/mouse
   went-up are precomputed; use this only for custom comparisons, e.g.
   "mouse moved since last frame" -> in->mouse_dx already answers it).
   Host keeps it valid until the next step; never cached across reloads. */
typedef const FrameInput *InputPrev;

internal inline b32 input_bit_test(const u32 mask[4], i32 key) {
    if (key <= 0 || key >= 128) return 0;
    return (mask[key >> 5] & (1u << (key & 31))) != 0;
}

/* karl2d-style queries. `in` is the current prefilled frame; `prev` is the
   host-retained previous frame (may be NULL on the very first frame). */
internal inline b32 key_is_held(const FrameInput *in, i32 key) {
    return in ? input_bit_test(in->keys_held, key) : 0;
}
internal inline b32 key_went_down(const FrameInput *in, i32 key) {
    return in ? input_bit_test(in->keys_went_down, key) : 0;
}
internal inline b32 key_went_up(const FrameInput *in, i32 key) {
    return in ? input_bit_test(in->keys_went_up, key) : 0;
}
internal inline b32 key_repeat(const FrameInput *in, i32 key) {
    return in ? input_bit_test(in->keys_repeat, key) : 0;
}
internal inline b32 mouse_button_is_held(const FrameInput *in, i32 button) {
    if (!in || button <= 0 || button > 3) return 0;
    return (in->mouse_held & (1u << button)) != 0;
}
internal inline b32 mouse_button_went_down(const FrameInput *in, i32 button) {
    if (!in || button <= 0 || button > 3) return 0;
    return (in->mouse_went_down & (1u << button)) != 0;
}
internal inline b32 mouse_button_went_up(const FrameInput *in, i32 button) {
    if (!in || button <= 0 || button > 3) return 0;
    return (in->mouse_went_up & (1u << button)) != 0;
}
internal inline Vec2 get_mouse_position(const FrameInput *in) {
    Vec2 v;
    v.x = 0.0f;
    v.y = 0.0f;
    if (in) {
        v.x = in->mouse_x;
        v.y = in->mouse_y;
    }
    return v;
}
internal inline Vec2 get_mouse_delta(const FrameInput *in) {
    Vec2 v;
    v.x = 0.0f;
    v.y = 0.0f;
    if (in) {
        v.x = in->mouse_dx;
        v.y = in->mouse_dy;
    }
    return v;
}
internal inline f32 get_mouse_wheel_delta(const FrameInput *in) {
    return in ? in->wheel_y : 0.0f;
}
internal inline f32 get_mouse_wheel_delta_horizontal(const FrameInput *in) {
    return in ? in->wheel_x : 0.0f;
}
/* Typed runes this frame (ASCII/UTF-8 bytes). Valid only for this frame. */
internal inline const u8 *get_typed_runes(const FrameInput *in, u32 *out_len) {
    if (out_len) *out_len = 0;
    if (!in) return NULL;
    if (out_len) *out_len = Min(in->text_len, (u32)HOST_TEXT_INPUT_MAX);
    return in->text;
}
internal inline b32 get_held_modifier_ctrl(const FrameInput *in) {
    return in ? ((in->modifiers & MODIFIER_CTRL) != 0) : 0;
}

/* (Legacy input_key_down/input_key_pressed aliases removed in the UDP-strip cleanup; use key_is_held/key_went_down.) */

/* Interchangeable OutputPort metadata returned by plugin step() */
typedef struct {
    i32         did_draw;
    i32         want_continuous_redraw;
    i32         want_hand_cursor;
    f32         font_px;
    const char *window_title;
    Vec2        window_size; /* desired pixels; nonpositive dimensions mean no request */
    const char *tooltip_text;
    f32         copy_toast_timer;
    Vec2        copy_toast_pos;
} FrameOutput;

struct App;
/* Legacy entries plus optional FastC entry points, populated by the host. */
typedef struct {
    u32         (*api_version)(void);
    u64         (*state_size)(void);
    void        (*init)(void *state, DrawStream *ds, const HostAPI *host);
    void        (*reloaded)(void *state, DrawStream *ds, const HostAPI *host);
    FrameOutput (*step)(void *state, Arena *frame_arena, DrawStream *ds, FrameInput input, InputPrev prev);
    void        (*shutdown)(void *state);
    void        (*setup)(struct App *app, void *state);
    void        (*on_reload)(struct App *app, void *state);
    void        (*draw)(struct App *app, void *state);
} PluginProcs;

#endif /* PLATFORM_PLUGIN_API_H */
