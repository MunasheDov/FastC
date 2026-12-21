#ifndef UI_CORE_INTERNAL_H
#define UI_CORE_INTERNAL_H

/* Hashless two-tree immediate UI (sibling-walk correspondence + monotonic
 * lifetime handles) emitting directly into FastC's pointer-free DrawStream. */
#include "fastc.h"
#include "os.h"

#define UI_MAX_WIDGETS 2048
#define UI_MAX_SCOPES 64
#define UI_TEXT_BYTES (256 * 1024)
#define UI_OVERLAY_CHUNK 2048
#define UI_OVERLAY_CHUNKS_MAX 32

typedef enum {
    UI_KIND_ROOT = 0,
    UI_KIND_COLUMN,
    UI_KIND_ROW,
    UI_KIND_LABEL,
    UI_KIND_BUTTON,
    UI_KIND_CHECKBOX,
    UI_KIND_SLIDER,
    UI_KIND_TEXTBOX,
    UI_KIND_PROGRESS,
    UI_KIND_DROPDOWN,
} UIKind;

typedef struct {
    u8 kind; /* 0 = rect, 1 = text, 2 = icon, 3 = image */
    union {
        AppRect rect;
        struct {
            f32 x, y;
            DrawRect clip;
            DrawColor color;
            u32 flags;
            usize text_off;
        } text;
        struct {
            i32 id;
            DrawRect rect;
            DrawColor color;
        } icon;
        struct {
            u32 image_id;
            DrawRect rect;
            DrawColor tint;
        } image;
    } u;
    u32 pad;
} UIOverlay;

typedef struct UINode {
    UIWidget w;
    u64 lifetime;
    u8 kind, claimed;
    char name[64];
    char label[64];
    int parent, row, floating;
    int first_child, last_child, next_sibling;
    int prev_match, next_match;
    f32 natural[2];
    DrawRect rect, clip, hit;
    UISignal signal;
    f32 progress;
} UINode;

typedef struct {
    UINode nodes[UI_MAX_WIDGETS];
    int paint_order[UI_MAX_WIDGETS];
    int count, paint_count, duplicate_count;
} UITree;

typedef struct {
    int cur_node;
    int prior_node;
    int prior_cursor;
} UIScope;

enum { UNDO_SLOTS_LIMIT = 4097 }; /* slot 0 = primary + up to 4096 aux plugins */
typedef struct {
    u8 *state;
    usize size;
} UndoTarget;

typedef struct {
    UndoTarget *targets;
    int target_cap;
    u8 *data;
    usize capacity, cursor, end, used;
    u64 owner;
    int slider;
} Undo;

struct UIStorage {
    Undo undo;
    DrawStream *ds;
    Arena *frame_arena;
    void (*bound_reg)(void *, usize);
    UIOverlay *overlay_chunks[UI_OVERLAY_CHUNKS_MAX];
    int overlay_count;
    char *overlay_strings;
    usize overlay_text_used;
    usize overlay_text_cap;
    int in_custom_draw;
    int custom_first;
    usize custom_first_text;
    DrawRect custom_clip;
    UITree trees[2];
    int cur, in_frame;
    UIScope scopes[UI_MAX_SCOPES];
    int depth, sizes, font_px_depth, text_used, valid_previous;
    UISize widths[UI_MAX_SCOPES], heights[UI_MAX_SCOPES];
    f32 font_px_stack[UI_MAX_SCOPES];
    char strings[UI_TEXT_BYTES];
    u64 next_lifetime, active, focus, hover;
    int focus_is_text, hover_is_text, hover_is_slider;
    u64 scroll_wheel_lock_ns;
    f32 scroll_lock_x, scroll_lock_y;
    int ime_active, ime_x, ime_y, ime_h;
    u64 last_click_target, last_click_ns;
    f32 last_click_x, last_click_y;
    u64 tooltip_hover, tooltip_target;
    f32 tooltip_hover_sec, tooltip_warm_sec;
    int tooltip_visible;
    int forwarded_tooltip_theme;
    char explicit_tooltip[2048];
    char forwarded_tooltip[2048];
    char active_tooltip[2048];
    u64 dropdown_open;
    i32 dropdown_kbd;
    int dropdown_scroll;
    int dropdown_was_open;
    int dropdown_pinned;
    DrawRect dropdown_pin_trigger;
    DrawRect dropdown_pin_popup;
    f32 dropdown_pin_font_px;
    int pointer_in_floating;
    int pointer_in_popup;
    char pending_dropdown_path[256];
    i32 pending_dropdown_kbd;
    int pending_dropdown_scroll;
    DrawRect pending_dropdown_rect;
    char pending_focus_path[256];
    int screen_w, screen_h;
    i32 cursor_override;
    u64 tb_owner;
    int tb_caret;
    int tb_anchor;
    f32 tb_scroll_x;
    u64 tb_last_hash;
    int tb_dragging;
    int tb_click_count;
    u64 tb_click_ns;
    f32 tb_click_x;
    f32 tb_click_y;
};

static inline f32 positive(f32 x) { return x > 0 ? x : 0; }
static inline DrawRect intersect(DrawRect a, DrawRect b) {
    int x = Max(a.x, b.x), y = Max(a.y, b.y);
    return draw_rect(x, y, Max(0, Min(a.x + a.w, b.x + b.w) - x),
                   Max(0, Min(a.y + a.h, b.y + b.h) - y));
}
static inline int inside(DrawRect r, f32 x, f32 y) {
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}
static inline void ui_fail(const char *message) {
    os_stderr_fmt("FastC UI: %s\n", message);
    os_abort();
}
static inline UINode *node(UIWidget *w) { return (UINode *)w; }
static inline UITree *cur_tree(UIStorage *u) { return &u->trees[u->cur]; }
static inline UITree *prev_tree(UIStorage *u) { return &u->trees[u->cur ^ 1]; }

static inline void copy_short(char *dst, usize cap, const char *src) {
    s8_copy_z(s8_from_cstr(src), dst, cap);
}

static inline i32 widget_font(const UIWidget *w) {
    if (w->flags & UI_MONO) return FONT_MONO;
    if (w->flags & UI_BOLD) return FONT_BOLD;
    return FONT_REGULAR;
}

static inline f32 widget_font_px(const App *a, const UIWidget *w) {
    if (w && w->font_px > 0.0f) return w->font_px;
    return (a && a->text.size > 0.0f) ? a->text.size : 14.0f;
}

static inline f32 measure_str(App *a, const UIWidget *w, const char *s, int len) {
    return ui_measure_text_px(a, widget_font(w), widget_font_px(a, w), s, len);
}

static inline f32 widget_pad_x(const UIWidget *w) {
    return w->pad_x > 0.0f ? w->pad_x : positive(w->padding);
}

#ifdef _WIN32
#define UI_PRIVATE
#else
#define UI_PRIVATE __attribute__((visibility("hidden")))
#endif
static inline int tb_clamp_utf8(const char *buf, int len, int pos) {
    if (pos <= 0) return 0;
    if (pos >= len) return len;
    while (pos > 0 && ((u8)buf[pos] & 0xc0) == 0x80) pos--;
    return pos;
}

UI_PRIVATE UIOverlay *ui_overlay_slot(UIStorage *u, int index);
UI_PRIVATE void ui_free_overlays(UIStorage *u);
UI_PRIVATE UINode *ui_core_build(App *app, UIKind kind, const char *key, int row, int interactive);
UI_PRIVATE void ui_core_widget_text(App *a, UIWidget *w, const char *fmt, ...);
UI_PRIVATE void ui_core_intrinsic_all(App *a, int axis);
UI_PRIVATE void ui_core_layout_all(App *a, DrawRect screen);
UI_PRIVATE void ui_core_undo_track(App *a, u64 owner, int slider, void *ptr, usize size);

#endif
