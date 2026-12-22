#ifndef FASTC_H
#define FASTC_H
#include "plugin_api.h"
#include "fastc_text.h"

enum {
    WINDOW_MEDIA_ENABLED = 1u << 0, /* expose OS taskbar/thumbnail Prev/Play/Next controls */
    WINDOW_MEDIA_PLAYING = 1u << 1, /* show Pause icon instead of Play */
    WINDOW_MEDIA_CAN_NAV = 1u << 2, /* enable Prev/Next transport buttons */
};
/* Persistent desired settings; runtime state is never part of AppState. */
typedef struct { const char *title; Vec2 size; b32 event_driven; u32 media_flags; } AppWindowSettings;
typedef struct { f32 size; } AppTextSettings;
typedef struct UIStorage UIStorage;
typedef struct App {
    AppWindowSettings window;
    AppTextSettings text;
    FrameInput input;
    const HostAPI *host;
    UIStorage *ui;
    /* When set, the app owns Ctrl+Z/Ctrl+Y and mouse Back/Forward. The toolkit
     * still tracks edits and undo_perform() applies them, but does not map the
     * shortcuts itself. Default 0 keeps toolkit-driven undo for other apps. */
    b32 custom_undo;
} App;

typedef enum { UI_SIZE_PX, UI_SIZE_FILL, UI_SIZE_PERCENT, UI_SIZE_TEXT, UI_SIZE_CHILDREN } UISizeKind;
typedef struct { UISizeKind kind; f32 value; } UISize;
typedef struct { b32 hovered, pressed, held, clicked, double_clicked, changed, middle_clicked, right_clicked; } UISignal;
/* Monotonic per-appearance handle inherited across matched two-tree frames. */
typedef struct { u64 id; } UIHandle;
enum {
    UI_DRAW_BACKGROUND = 1,
    UI_INTERACTIVE     = 2,
    UI_DISABLED        = 4,
    UI_MONO            = 8,
    UI_FLOATING        = 16,
    UI_BOLD            = 32,
    UI_RAISED          = 64,
    UI_SUNKEN          = 128,
    UI_SHADOW          = 256,
    UI_ELLIPSIS        = 512,
    UI_ALIGN_LEFT      = 1024,
    UI_ALIGN_CENTER    = 2048,
    UI_PASS_THROUGH    = 4096,
    UI_POPUP           = 8192,
    UI_DRAW_CHECKBOX   = 16384,
    UI_CHECKED         = 32768,
    UI_ICON_RIGHT      = 65536,
    UI_FOCUS_UNDERLINE = 131072,
    UI_LAYOUT_ROW      = 262144,
    UI_NO_TEXT         = 524288,
    UI_READONLY        = 1048576,
};

typedef enum {
    UI_ROLE_NONE = 0,
    UI_ROLE_QUIET = 1,
    UI_ROLE_SECONDARY = 2,
    UI_ROLE_PRIMARY = 3,
    UI_ROLE_DANGER = 4,
    UI_ROLE_CHECKBOX = 5,
    UI_ROLE_PILL = 6,
    UI_ROLE_DROPDOWN = 7,
} UIRole;

typedef enum {
    UI_THEME_SLATE_DARK = 0,
    UI_THEME_PAPER_LIGHT = 1,
    UI_THEME_MIDNIGHT = 2,
    UI_THEME_HIGH_CONTRAST = 3,
    UI_THEME_COUNT = 4,
} UIThemeId;

typedef struct {
    DrawColor canvas_bg;
    DrawColor panel_bg;
    DrawColor sunken_bg;
    DrawColor chrome_bg;
    DrawColor chrome_active_bg;
    DrawColor control_bg;
    DrawColor control_hot_bg;
    DrawColor control_active_bg;
    DrawColor primary_bg;
    DrawColor primary_hot_bg;
    DrawColor primary_border;
    DrawColor danger_bg;
    DrawColor danger_border;
    DrawColor seam;
    DrawColor border;
    DrawColor border_hot;
    DrawColor focus_border;
    DrawColor accent_fill;
    DrawColor text;
    DrawColor text_muted;
    DrawColor text_dim;
    DrawColor popup_bg;
    DrawColor popup_border;
    DrawColor ok;
    DrawColor warn;
    DrawColor err;
    DrawColor accent_subtle;
    DrawColor row_hover;
    DrawColor row_selected;
    DrawColor row_playing;
    DrawColor scrim;
    DrawColor text_on_accent;
    b32 is_light;
} UITheme;
/* Limits: 2047 authored widgets, 64 nested scopes/defaults, 256 KiB formatted
 * text per frame. Widget/scope exhaustion and invalid textbox buffers fail
 * deterministically with a diagnostic and abort; formatted text truncates.
 * Match scope operations and keep below the nesting limit.
 * Textbox supports caret movement, mouse/keyboard selection, horizontal scroll,
 * and Ctrl+A / Ctrl+C / Ctrl+X / Ctrl+V clipboard editing (no IME).
 * Built-in value editors apply input during construction; UI_DISABLED must
 * have been set on the preceding frame to suppress those edits.
 * Editable frame-scoped description. Geometry and identity stay UI-owned.
 * Percent uses 0..1. Fill shares remaining main-axis space equally; on the
 * cross axis it fills the parent. Fixed/content overflow is clipped, not shrunk.
 * Content-sized parents treat fill/percent children as intrinsic-sized. */
typedef struct UIWidget {
    UISize width, height;
    f32 padding, gap;
    f32 pad_x, pad_y;    /* optional separate horizontal/vertical padding (<=0 uses padding) */
    DrawColor color, background;
    DrawColor bg_hot, bg_active;
    DrawColor border, border_hot; /* optional 1px enclosing border when .a > 0 */
    DrawColor color_hot, accent;
    f32 radius;      /* optional corner radius in px (0 = sharp or style default) */
    f32 font_px;     /* optional per-widget font size override in px (0 = inherit app->text.size) */
    const char *text;
    const char *tooltip; /* optional hover tooltip (supports '\n' for secondary lines) */
    u32 flags;
    i32 icon;            /* optional UIIcon drawn centered (icon-only), leading, or right (UI_ICON_RIGHT) */
    u8 role;             /* optional UIRole semantic styling preset resolved by the unified pipeline */
    /* Called after layout for visible widgets, before children. Only submit
     * app_rect / app_text draws (screen coordinates, clipped to the widget).
     * Prefer ui_custom_draw() to copy stack-local context safely into frame storage. */
    void (*custom_draw)(App *, DrawRect bounds, void *data);
    void *draw_data;
    /* UI_FLOATING: screen origin, ui_px width and height, outside parent
     * flow and clip. Floating subtrees paint above normal widgets. */
    int x, y;
    int scroll_y; /* Pixel offset of column children within the parent clip. */
} UIWidget;

/* Screen-space overlays, drawn after widgets in submission order (or inside
 * custom_draw, clipped to the widget). Colors and radii run TL, TR, BR, BL.
 * Zero border fills. Returned pointer stays address-stable until fastc_end
 * (or custom_draw flush). */
typedef DrawSDFRect AppRect;
AppRect *app_rect(App *, f32 x, f32 y, f32 w, f32 h, DrawColor color);
/* Clipped text overlay in submission order with app_rect. Pass zero-area clip
 * to inherit the active screen/custom_draw clip. */
void app_text(App *, f32 x, f32 y, DrawRect clip, DrawColor color, u32 flags, const char *format, ...) FASTC_PRINTF(7, 8);
/* Vector UI icon overlay in submission order with app_rect / app_text. */
void app_icon(App *, i32 icon_id, DrawRect rect, DrawColor color);
/* Image overlay: draws RGBA texture `image_id` (from PreviewAPI) stretched to rect. */
void app_image(App *, u32 image_id, DrawRect rect, DrawColor tint);
/* Attach a custom_draw callback with an optional frame-scoped copy of `data`
 * (safe to pass stack-local structs; valid through fastc_end). */
void ui_custom_draw(App *, UIWidget *, void (*fn)(App *, DrawRect bounds, void *data),
                    const void *data, usize data_size);
/* Replay a secondary DrawStream translated into bounds and clipped to the active
 * ui_custom_draw widget clip (used by live embedded applet panels). */
void ui_blit_draw_stream(App *, DrawRect bounds, const DrawStream *src);

UISize ui_px(f32 value);
UISize ui_fill(void);
UISize ui_percent(f32 fraction);
UISize ui_text_size(void);
UISize ui_children_size(void);
const UITheme *ui_theme(void);
const UITheme *ui_theme_preset(UIThemeId id);
const char *ui_theme_preset_name(UIThemeId id);
UIThemeId ui_theme_active_id(void);
void ui_set_theme(const UITheme *theme);
void ui_set_theme_preset(UIThemeId id);
UITheme ui_theme_with_accent(const UITheme *base, DrawColor accent);
void ui_apply_role(UIWidget *w, UIRole role);
UIWidget *ui_box(App *, const char *key, u32 flags);
UIWidget *ui_column(App *, const char *key);
UIWidget *ui_row(App *, const char *key);
UIWidget *ui_button(App *, const char *key, const char *format, ...) FASTC_PRINTF(3, 4);
UIWidget *ui_label(App *, const char *key, const char *format, ...) FASTC_PRINTF(3, 4);
UIWidget *ui_checkbox(App *, const char *key, b32 *value, const char *label);
UIWidget *ui_slider(App *, const char *key, f32 *value, f32 minimum, f32 maximum);
UIWidget *ui_textbox(App *, const char *key, char *buffer, i32 capacity);
/* Selectable, copyable plain text (no edits; Ctrl+A/C, mouse/keyboard selection). */
UIWidget *ui_textbox_readonly(App *, const char *key, const char *text);
/* Optional visual divider inserted before `before_index` inside ui_dropdown_ex(). */
typedef struct {
    i32 before_index;
    const char *title;
} UIDropdownSection;
/* Live-preview dropdown: *value is committed [0..count-1]. While open, hovering
 * or arrow-keying an option sets *preview immediately without mutating *value;
 * click/Enter commits *value (with undo), Escape/click-outside cancels. */
UIWidget *ui_dropdown(App *, const char *key, i32 *value, i32 *preview,
                      const char *const *options, i32 count);
UIWidget *ui_dropdown_tips(App *, const char *key, i32 *value, i32 *preview_out,
                           const char *const *options,
                           const char *const *option_tooltips, i32 count);
UIWidget *ui_dropdown_ex(App *, const char *key, i32 *value, i32 *preview,
                         const char *const *options, i32 count,
                         const UIDropdownSection *section);
void ui_tooltip(App *, UIWidget *, const char *format, ...) FASTC_PRINTF(3, 4);
void ui_set_tooltip(App *, const char *format, ...) FASTC_PRINTF(2, 3);
/* Focus a current-frame textbox for subsequent input; NULL clears focus. */
void ui_focus(App *, UIWidget *);
UIWidget *ui_progress(App *, const char *key, f32 fraction);
void ui_begin(App *, UIWidget *);
void ui_end(App *);
void ui_push_size(App *, UISize width, UISize height);
void ui_pop_size(App *);
/* Pin font size (px) for all widgets authored inside the scope (e.g. a live-preview
 * font-size dropdown that must keep its own size steady while previewing the app). */
void ui_push_font_px(App *, f32 font_px);
void ui_pop_font_px(App *);
/* Override the implicit root viewport padding (defaults to 10px per frame). */
void ui_set_root_padding(App *, f32 pad);
/* Request a semantic OS mouse cursor (UICursor) for this frame; overrides built-in widget defaults. */
void ui_set_cursor(App *, i32 cursor);
/* Signals use last frame's clipped geometry matched via two-tree sibling walk.
 * New appearances and resize frames do not interact. Click fires on press
 * (clicked aliases pressed). Local keys should be unique per kind within a parent. */
UISignal ui_signal(App *, UIWidget *);
b32 ui_clicked(App *, UIWidget *);
UIHandle ui_handle(App *, UIWidget *);
b32 ui_handle_alive(App *, UIHandle);
/* Non-zero if the pointer is over a UI_FLOATING container/popup or a dropdown
 * popup menu is open (suppresses hover/scroll/click-through on background canvases). */
b32 ui_pointer_in_floating(App *);
/* Non-zero if the pointer is over a Layer 2+ popup/drawer/modal (UI_POPUP) or a
 * dropdown menu is open; excludes Layer 1 floating workspace panes. */
b32 ui_pointer_in_popup(App *);
/* Non-zero if a ui_dropdown popup menu is currently open (or was open at frame start). */
b32 ui_dropdown_is_open(App *);
/* Programmatically open or close a ui_dropdown widget (e.g. clicking its full parent row). */
void ui_dropdown_toggle(App *, UIWidget *);
/* Non-zero if the currently hovered interactive widget is a slider. */
b32 ui_hover_is_slider(App *);
/* Smart scroll-wheel ownership: scroll containers call ui_scroll_claim_wheel() when consuming
 * wheel events; child wheel-capable widgets (sliders) yield wheel while locked until the user
 * intentionally moves the pointer or pauses scrolling (~350 ms). */
void ui_scroll_claim_wheel(App *);
b32 ui_scroll_wheel_locked(App *);
/* Non-zero if an interactive UI widget currently has pointer hover. */
b32 ui_has_hover(App *);
/* Non-zero if any textbox (or specifically `w`) currently has keyboard focus. */
b32 ui_has_focus(App *);
/* Non-zero only when the currently focused widget is an active text input (UI_KIND_TEXTBOX). */
b32 ui_has_text_focus(App *);
b32 ui_is_focused(App *, UIWidget *);
/* Push state ranges BEFORE mutation, commit after the entire action. Only
 * ranges within the bound state are tracked. Editors automatically group
 * checkbox presses, slider drags and textbox typing. Ctrl+Z undoes; Ctrl+Y
 * or Ctrl+Shift+Z redoes. Reset history when changing state layouts. */
void undo_push(App *, void *block, usize size);
void undo_commit(App *);
/* Apply one toolkit undo (redo=0) or redo (redo=1) step. Returns 1 when a
 * step was applied, 0 when no history exists in that direction. */
b32 undo_perform(App *, b32 redo);
/* Host: bind before fastc_begin. Save history separately from state; NULL
 * queries size, short buffers return 0. Load returns nonzero on success;
 * (NULL, 0) clears history. */
void undo_bind(App *, void *state, usize size);
void undo_bind_slot(App *, i32 slot, void *state, usize size);
usize undo_save(App *, void *dst, usize capacity);
int undo_load(App *, const void *src, usize size);
void fastc_init(App *, DrawStream *, const HostAPI *);
void fastc_begin(App *, FrameInput *, Arena *);
FrameOutput fastc_end(App *);
void fastc_reset_ui(App *);
void fastc_shutdown(App *);
/* Optional Spall profiling zones (no-op when profiler is disabled). */
void prof_begin(const char *name);
void prof_end(void);

/* Shared text width measurement at explicit font size with proportional fallback. */
static inline f32 ui_measure_text_px(const App *app, i32 font_tag, f32 font_px,
                                     const char *text, i32 len) {
    if (!text) return 0.0f;
    if (len < 0) len = (i32)cstr_len(text);
    if (len <= 0) return 0.0f;
    f32 fpx = font_px > 0.0f ? font_px : ((app && app->text.size > 0.0f) ? app->text.size : 14.0f);
    if (app && app->host && app->host->measure_text) {
        return app->host->measure_text(font_tag, fpx, text, len);
    }
    f32 ratio = (font_tag == FONT_MONO) ? FONT_MONO_ADVANCE
              : (font_tag == 1)            ? 0.58f
              : 0.55f;
    return (f32)len * fpx * ratio;
}

static inline f32 ui_measure_text(const App *app, i32 font_tag, const char *text, i32 len) {
    f32 fpx = (app && app->text.size > 0.0f) ? app->text.size : 14.0f;
    return ui_measure_text_px(app, font_tag, fpx, text, len);
}

/* Shared UTF-8 ellipsis label fitter.
 * Pass known_full_w < 0 or ellipsis_w <= 0 to measure on demand; min_chars > 0 suppresses
 * unreadable stub labels on narrow treemap tiles. */
static inline void ui_fit_ellipsis_px(const App *app, i32 font_tag, f32 font_px,
                                      const char *src, f32 max_w, f32 known_full_w,
                                      f32 ellipsis_w, i32 min_chars, char *out, i32 cap) {
    if (!out || cap <= 0) return;
    out[0] = '\0';
    if (!src || !src[0] || max_w <= 8.0f || cap < 5) return;

    i32 len = (i32)cstring8_length(src);
    if (len >= cap) len = cap - 1;
    f32 fpx = font_px > 0.0f ? font_px : ((app && app->text.size > 0.0f) ? app->text.size : 14.0f);
    b32 has_measure = (app && app->host && app->host->measure_text);
    f32 approx_char = (font_tag == FONT_MONO) ? FONT_MONO_ADVANCE
                    : (font_tag == 1)            ? 0.58f
                    : 0.55f;

    f32 full_w = known_full_w;
    if (full_w < 0.0f) {
        full_w = has_measure
            ? app->host->measure_text(font_tag, fpx, src, len)
            : (f32)len * fpx * approx_char;
    }
    if (full_w <= max_w + 0.5f) {
        MemoryMove(out, src, (usize)len);
        out[len] = '\0';
        return;
    }

    static const char ell[4] = "\xe2\x80\xa6";
    f32 ew = ellipsis_w;
    if (ew <= 0.0f) {
        ew = has_measure ? app->host->measure_text(font_tag, fpx, ell, 3) : 10.0f;
    }
    f32 avail = max_w - ew;
    if (avail <= 2.0f) return;

    i32 limit = Min(len, cap - 4);
    i32 est = full_w > 0.0f ? (i32)((f32)len * (avail / full_w)) : limit;
    est = Clamp(0, est, limit);
    i32 lo = est;
    if (has_measure) {
        f32 w0 = app->host->measure_text(font_tag, fpx, src, est);
        if (w0 <= avail) {
            while (lo < limit) {
                i32 nxt = lo + 1;
                if (app->host->measure_text(font_tag, fpx, src, nxt) > avail) break;
                lo = nxt;
            }
        } else {
            while (lo > 0) {
                lo--;
                if (app->host->measure_text(font_tag, fpx, src, lo) <= avail) break;
            }
        }
    }
    while (lo > 0 && ((u8)src[lo] & 0xc0u) == 0x80u) lo--;
    while (lo > 0 && src[lo - 1] == ' ') lo--;
    if (min_chars > 0) {
        i32 kept_chars = 0;
        for (i32 idx = 0; idx < lo; ++idx) {
            if (((u8)src[idx] & 0xc0u) != 0x80u) kept_chars++;
        }
        if (kept_chars < min_chars) return;
    }
    if (lo > 0) MemoryMove(out, src, (usize)lo);
    out[lo + 0] = '\xe2';
    out[lo + 1] = '\x80';
    out[lo + 2] = '\xa6';
    out[lo + 3] = '\0';
}

static inline void ui_fit_ellipsis(const App *app, i32 font_tag, const char *src,
                                   f32 max_w, f32 known_full_w, f32 ellipsis_w,
                                   i32 min_chars, char *out, i32 cap) {
    ui_fit_ellipsis_px(app, font_tag, 0.0f, src, max_w, known_full_w, ellipsis_w, min_chars, out, cap);
}
#endif
