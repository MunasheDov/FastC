#ifndef PLATFORM_PLUGIN_API_H
#define PLATFORM_PLUGIN_API_H

/*
 * Freestanding, versioned plugin contract (Eskil Steenberg / Dependable C style).
 * Zero libc headers — every app plugin includes this + its own app_state.h.
 */

#include "base.h"
#include "treemap_services.h"
#include "draw_stream.h"

#define PLATFORM_PLUGIN_API_VERSION 2

/* Font slot IDs passed to DrawStream and host->measure_text(). */
enum {
    FONT_REGULAR = 0,
    FONT_BOLD    = 1,
    FONT_SMALL   = 2,
    FONT_LARGE   = 3,
    FONT_TITLE   = 4,
    FONT_MONO    = 5,
};
#define FONT_MONO_ADVANCE 0.625f /* 10 px at 16 px */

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
#include "host_control_view.h"
#include "media_view.h"
#include "updater_view.h"

/* Flat-POD binary target reference (real source of truth; text URIs are edge adapters). */
typedef enum {
    TARGET_NONE     = 0,
    TARGET_NODE     = 1, /* file or directory in ProjectView (auto-heals via path_hash) */
    TARGET_PANE     = 2, /* workspace pane/tab */
    TARGET_DECISION = 3, /* agent decision item (by u64 fingerprint) */
    TARGET_SETTING  = 4, /* metadata-driven setting id */
    TARGET_SYMBOL   = 5, /* future: code symbol / Spall zone / commit */
} TargetKind;

enum {
    TARGET_FLAG_DIR    = 1u << 0,
    TARGET_FLAG_BINARY = 1u << 1,
    TARGET_FLAG_DIRTY  = 1u << 2,
    TARGET_FLAG_FILE   = 1u << 3,
};

typedef struct {
    u16 kind;     /* TargetKind */
    u16 flags;    /* TARGET_FLAG_* */
    i32 index;    /* node_idx / pane_idx / setting_id */
    i32 line;     /* optional 1-based line (0 = none) */
    u64 id_hash;  /* path_hash / decision_fp / symbol_hash */
} TargetRef;

/* Orthogonal placement modifier for navigation/open actions. */
typedef enum {
    PLACE_IN_PLACE  = 0,
    PLACE_NEW_TAB   = 1,
    PLACE_NEW_SPLIT = 2,
    PLACE_FLOATING  = 3,
} ActionPlacement;

/* Shared interaction context bitmask (derived per frame from active view + live state). */
enum {
    CTX_GLOBAL         = 1u << 0,
    CTX_WORKSPACE      = 1u << 1,  /* no blocking modal open */
    CTX_MODAL          = 1u << 2,
    CTX_TEXT_INPUT     = 1u << 3,  /* caret inside any text input — blocks bare-key hotkeys */
    CTX_POPUP          = 1u << 4,  /* floating popover/menu open */
    CTX_VIEW_TREEMAP   = 1u << 5,
    CTX_VIEW_SOURCE    = 1u << 6,
    CTX_VIEW_DIFF      = 1u << 7,
    CTX_VIEW_TABLE     = 1u << 8,
    CTX_VIEW_FILES     = 1u << 9,
    CTX_VIEW_DECISIONS = 1u << 10,
    CTX_LENS_GIT_DIFF  = 1u << 11, /* treemap is in Git Diff lens */
    CTX_TARGET_FILE    = 1u << 12,
    CTX_TARGET_DIR     = 1u << 13,
    CTX_TARGET_DIRTY   = 1u << 14,
    CTX_TARGET_BINARY  = 1u << 15,
    CTX_HAS_SELECTION  = 1u << 16,
    CTX_CAN_BACK       = 1u << 17,
    CTX_CAN_FORWARD    = 1u << 18,
    CTX_EMBEDDED_FOCUS = 1u << 19, /* embedded Applet Preview holds keyboard focus */
};

/* Viewer capability flags & flat descriptor registered by built-ins and auxiliary plugins. */
enum {
    VIEWER_CAP_NONE         = 0,
    VIEWER_CAP_FILE         = 1u << 0,
    VIEWER_CAP_DIR          = 1u << 1,
    VIEWER_CAP_BINARY       = 1u << 2,
    VIEWER_CAP_DIRTY        = 1u << 3,
    VIEWER_CAP_PROJECT_ROOT = 1u << 4,
    VIEWER_CAP_DECISION     = 1u << 5,
    VIEWER_CAP_TOOLTIP      = 1u << 6, /* viewer can describe targets for rich tooltips */
};

typedef struct {
    char scheme[32];      /* "treemap", "source", "diff", "miller", "spall", ... */
    char label[48];       /* "Treemap", "Source", "Git Diff", ... */
    u32  accepts;         /* VIEWER_CAP_* traits supported */
    u32  requires_all;    /* VIEWER_CAP_* traits required (0 = none) */
    char extensions[128]; /* comma list ".spall,.trace", "*" for any text file, or "" */
    u32  preferred_ctx;   /* ContextBits bonus when active */
    i32  base_priority;   /* tie-breaker (format-specific > generic text > fallback) */
} ViewerCap;

/* Multi-instance pane draw contract for auxiliary ViewPlugins. */
typedef struct {
    i32 x;
    i32 y;
    i32 w;
    i32 h;
    u32 instance_id;
    i32 hovered;
    i32 locked;
    i32 is_primary;
    i32 can_interact;
    i32 want_redraw; /* out: plugin sets non-zero while animating or dwelling */
} PluginPaneParams;

/* Optional inline pane header slot rendered inside the host app's 32px pane header. */
typedef struct {
    u32 instance_id;
    i32 pane_x;
    i32 pane_y;
    i32 pane_w;
    i32 middle_budget;
    i32 locked;
    i32 is_primary;
    i32 inline_splits;
} PluginPaneHeaderParams;

/* Generic host services provided to every app plugin */
typedef struct {
    u32   api_version;
    u32   struct_size;
    /* font_tag: 0=regular, 1=bold, 2=small (0.8x), 3=large (1.35x), 4=title (1.75x bold), 5=mono */
    f32   (*measure_text)(i32 font_tag, f32 font_px, const char *text, i32 len);
    void  (*set_clipboard)(const char *text);
    /* Audio: float32 interleaved samples in [-1, 1] (clipped by host). */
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
    /* Typed binary RPC + multi-instance pane & inline header hooks. */
    i32   (*plugin_call)(const char *name, u32 op, const void *in, u64 in_size,
                         void *out, u64 out_cap, u64 *out_size);
    i32   (*plugin_draw_pane_ex)(const char *name, void *app, PluginPaneParams *params);
    i32   (*plugin_draw_header)(const char *name, void *app, PluginPaneHeaderParams *params);
    i32   (*plugin_viewer_caps)(const char *name, ViewerCap *out_cap);
    const HostControlAPI *control;
    const MediaAPI *media;
    const UpdaterAPI *updater;
    /* Read-only app asset bytes (e.g. "mp_i18n.fcbin"); pointer valid for module lifetime. */
    const void *(*asset_get)(const char *name, usize *out_len);
    /* Optional combined standalone services (file index, ops, preview, store, agent bridge). */
    const TreemapServices *treemap;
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
    KEY_END              = 22,
    KEY_DELETE           = 23,
    KEY_MEDIA_PREV       = 24,
    KEY_MEDIA_PLAY_PAUSE = 25,
    KEY_MEDIA_NEXT       = 26,
    KEY_ESCAPE           = 27,
    KEY_F1               = 28,
    KEY_SPACE            = 32
};

/* Mouse buttons (bit indices into FrameInput.mouse_held/went_down/went_up) */
enum {
    MOUSE_BUTTON_NONE    = 0,
    MOUSE_BUTTON_LEFT    = 1,
    MOUSE_BUTTON_RIGHT   = 2,
    MOUSE_BUTTON_MIDDLE  = 3,
    MOUSE_BUTTON_BACK    = 4,
    MOUSE_BUTTON_FORWARD = 5
};

/* Modifier bits in FrameInput.modifiers (held set, either side) */
enum {
    MODIFIER_NONE  = 0,
    MODIFIER_SHIFT = 1,
    MODIFIER_CTRL  = 2,
    MODIFIER_ALT   = 4
};

#define HOST_TEXT_INPUT_MAX 256

/*
 * Interchangeable InputPort payload, prefilled by the host once per frame
 * from X11, MCP input injection, crash-replay, or eval snippets, then passed by
 * value to app_step. Naming follows karl2d (`key_went_down`, `key_is_held`,
 * `mouse_button_went_down`, `get_mouse_wheel_delta`, `get_typed_runes`...):
 * the *_went_* / mouse-delta fields are precomputed host-side deltas against
 * the previous frame (see input_key_went_down() etc. below); plugins never
 * need their own prev-frame bookkeeping.
 */
typedef struct {
    u32   struct_size;
    i32   screen_w;
    i32   screen_h;
    f32   dt;
    u64   time_ns;          /* monotonic ns since host start */
    f32   mouse_x;
    f32   mouse_y;
    f32   mouse_dx;         /* movement since previous frame (pixels) */
    f32   mouse_dy;
    f32   wheel_x;          /* wheel clicks this frame (get_mouse_wheel_delta_horizontal) */
    f32   wheel_y;          /* wheel clicks this frame, +up (get_mouse_wheel_delta) */
    f32   scroll_lines;     /* OS lines per wheel notch (>0), or <0 for OS page-scroll mode */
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
    u8    reserved[1];      /* explicit tail padding */
} FrameInput;

internal inline b32 input_bit_test(const u32 mask[4], i32 key) {
    if (key <= 0 || key >= 128) return 0;
    return (mask[key >> 5] & (1u << (key & 31))) != 0;
}

/* FrameInput queries (karl2d style). `in` is the current prefilled frame. */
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
/* Repeatable navigation/edit actions only. Activation and cancel use key_went_down. */
internal inline b32 key_down_or_repeat(const FrameInput *in, i32 key) {
    return key_went_down(in, key) || key_repeat(in, key);
}
internal inline b32 mouse_button_is_held(const FrameInput *in, i32 button) {
    if (!in || button <= 0 || button > MOUSE_BUTTON_FORWARD) return 0;
    return (in->mouse_held & (1u << button)) != 0;
}
internal inline b32 mouse_button_went_down(const FrameInput *in, i32 button) {
    if (!in || button <= 0 || button > MOUSE_BUTTON_FORWARD) return 0;
    return (in->mouse_went_down & (1u << button)) != 0;
}
internal inline b32 mouse_button_went_up(const FrameInput *in, i32 button) {
    if (!in || button <= 0 || button > MOUSE_BUTTON_FORWARD) return 0;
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
/* Effective vertical scroll lines per wheel notch (honors OS mouse wheel config). */
internal inline f32 get_scroll_lines(const FrameInput *in, i32 page_rows) {
    f32 s = (in && in->scroll_lines != 0.0f) ? in->scroll_lines : 3.0f;
    if (s < 0.0f) return (f32)Max(1, page_rows - 1);
    return Clamp(1.0f, s, 30.0f);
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

/* Semantic OS mouse cursor shapes (platform backends apply safe fallbacks when unavailable). */
typedef enum {
    UI_CURSOR_DEFAULT     = 0,  /* Standard arrow pointer */
    UI_CURSOR_HAND        = 1,  /* Clickable button / link / tab */
    UI_CURSOR_TEXT        = 2,  /* Text input / selectable text (I-beam) */
    UI_CURSOR_RESIZE_EW   = 3,  /* Horizontal split / column divider / left-right edge */
    UI_CURSOR_RESIZE_NS   = 4,  /* Vertical split / top-bottom edge */
    UI_CURSOR_RESIZE_NWSE = 5,  /* Diagonal corner resize (TL-BR) */
    UI_CURSOR_RESIZE_NESW = 6,  /* Diagonal corner resize (TR-BL) */
    UI_CURSOR_MOVE        = 7,  /* Window / panel move drag */
    UI_CURSOR_GRAB        = 8,  /* Grabbable handle (slider / scrubber / draggable item) */
    UI_CURSOR_GRABBING    = 9,  /* Actively dragging / scrubbing / reordering */
    UI_CURSOR_NOT_ALLOWED = 10, /* Disabled / invalid drop target */
    UI_CURSOR_COUNT       = 11,
} UICursor;

/* Interchangeable OutputPort metadata returned by plugin step() */
typedef struct {
    i32         did_draw;
    i32         want_continuous_redraw;
    i32         want_hand_cursor;
    i32         cursor_kind;      /* UICursor */
    i32         theme_id;         /* UIThemeId */
    i32         tooltip_theme_id; /* UIThemeId for tooltip overlay (supports embedded previews) */
    u32         media_flags;      /* WINDOW_MEDIA_* OS taskbar transport state */
    f32         font_px;
    const char *window_title;
    Vec2        window_size; /* desired pixels; nonpositive dimensions mean no request */
    const char *tooltip_text;
    i32         ime_active;  /* 1 when a textbox has focus and reports caret rect */
    i32         ime_x;       /* caret X in logical client pixels */
    i32         ime_y;       /* caret top Y in logical client pixels */
    i32         ime_h;       /* caret / line height in logical client pixels */
} FrameOutput;

struct App;
/* App entry points resolved from the active Guest module. */
typedef struct {
    void (*setup)(struct App *app, void *state);
    void (*on_reload)(struct App *app, void *state);
    void (*draw)(struct App *app, void *state);
} PluginProcs;

#endif /* PLATFORM_PLUGIN_API_H */
