#ifndef FASTC_H
#define FASTC_H
#include "plugin_api.h"
#include "fastc_text.h"

/* Persistent desired settings; runtime state is never part of AppState. */
typedef struct { const char *title; Vec2 size; B32 event_driven; } AppWindowSettings;
typedef struct { F32 size; } AppTextSettings;
typedef struct UIStorage UIStorage;
typedef struct App {
    AppWindowSettings window;
    AppTextSettings text;
    FrameInput input;
    const HostAPI *host;
    UIStorage *ui;
} App;

typedef enum { UI_SIZE_PX, UI_SIZE_FILL, UI_SIZE_PERCENT, UI_SIZE_TEXT, UI_SIZE_CHILDREN } UISizeKind;
typedef struct { UISizeKind kind; F32 value; } UISize;
typedef struct { B32 hovered, pressed, held, clicked, changed; } UISignal;
/* Monotonic per-appearance handle inherited across matched two-tree frames. */
typedef struct { U64 id; } UIHandle;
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
};
/* Limits: 1023 authored widgets, 64 nested scopes/defaults, 64 KiB formatted
 * text per frame. Widget/scope exhaustion and invalid textbox buffers fail
 * deterministically with a diagnostic and abort; formatted text truncates.
 * Match scope operations and keep below the nesting limit.
 * Textbox is append/backspace-only (no selection, cursor navigation or IME).
 * Built-in value editors apply input during construction; UI_DISABLED must
 * have been set on the preceding frame to suppress those edits.
 * Editable frame-scoped description. Geometry and identity stay UI-owned.
 * Percent uses 0..1. Fill shares remaining main-axis space equally; on the
 * cross axis it fills the parent. Fixed/content overflow is clipped, not shrunk.
 * Content-sized parents treat fill/percent children as intrinsic-sized. */
typedef struct UIWidget {
    UISize width, height;
    F32 padding, gap;
    mu_Color color, background;
    mu_Color border; /* optional 1px enclosing border when border.a > 0 */
    F32 radius;      /* optional corner radius in px (0 = sharp or style default) */
    const char *text;
    const char *tooltip; /* optional hover tooltip (supports '\n' for secondary lines) */
    U32 flags;
    S32 icon;            /* optional UIIcon drawn centered (icon-only) or leading */
    /* Called after layout for visible widgets, before children. Only submit
     * app_rect / app_text draws (screen coordinates, clipped to the widget).
     * Data must outlive draw() through fastc_end; never pass a draw-local address. */
    void (*custom_draw)(App *, mu_Rect bounds, void *data);
    void *draw_data;
    /* UI_FLOATING: screen origin, ui_px width and height, outside parent
     * flow and clip. Floating subtrees paint above normal widgets. */
    int x, y;
    int scroll_y; /* Pixel offset of column children within the parent clip. */
} UIWidget;

/* Screen-space overlays, drawn after widgets in submission order (or inside
 * custom_draw, clipped to the widget). Colors and radii run TL, TR, BR, BL.
 * Zero border fills. Edit until fastc_end only. Returns NULL outside a frame
 * or after 2048 submissions. If the command buffer fills, remaining overlays
 * are omitted. */
typedef mu_SDFRect AppRect;
AppRect *app_rect(App *, F32 x, F32 y, F32 w, F32 h, mu_Color color);
/* Clipped text overlay in submission order with app_rect. Pass zero-area clip
 * to inherit the active screen/custom_draw clip. */
void app_text(App *, F32 x, F32 y, mu_Rect clip, mu_Color color, U32 flags, const char *format, ...);

UISize ui_px(F32 value);
UISize ui_fill(void);
UISize ui_percent(F32 fraction);
UISize ui_text_size(void);
UISize ui_children_size(void);
UIWidget *ui_column(App *, const char *key);
UIWidget *ui_row(App *, const char *key);
UIWidget *ui_button(App *, const char *key, const char *format, ...);
UIWidget *ui_label(App *, const char *key, const char *format, ...);
UIWidget *ui_checkbox(App *, const char *key, B32 *value, const char *label);
UIWidget *ui_slider(App *, const char *key, F32 *value, F32 minimum, F32 maximum);
UIWidget *ui_textbox(App *, const char *key, char *buffer, S32 capacity);
/* Live-preview dropdown: *value is committed [0..count-1]. While open, hovering
 * or arrow-keying an option sets *preview immediately without mutating *value;
 * click/Enter commits *value (with undo), Escape/click-outside cancels. */
UIWidget *ui_dropdown(App *, const char *key, S32 *value, S32 *preview,
                      const char *const *options, S32 count);
/* Optional one-shot divider drawn before option `before_index` in the next ui_dropdown. */
void ui_dropdown_section(App *, S32 before_index, const char *title);
void ui_tooltip(App *, UIWidget *, const char *format, ...);
void ui_set_tooltip(App *, const char *format, ...);
/* Focus a current-frame textbox for subsequent input; NULL clears focus. */
void ui_focus(App *, UIWidget *);
UIWidget *ui_progress(App *, const char *key, F32 fraction);
void ui_begin(App *, UIWidget *);
void ui_end(App *);
void ui_push_size(App *, UISize width, UISize height);
void ui_pop_size(App *);
/* Signals use last frame's clipped geometry matched via two-tree sibling walk.
 * New appearances and resize frames do not interact. Click fires on press
 * (clicked aliases pressed). Local keys should be unique per kind within a parent. */
UISignal ui_signal(App *, UIWidget *);
B32 ui_clicked(App *, UIWidget *);
UIHandle ui_handle(App *, UIWidget *);
B32 ui_handle_alive(App *, UIHandle);
/* Non-zero if the pointer is over a UI_FLOATING container/popup or a dropdown
 * popup menu is open (suppresses hover/scroll/click-through on background canvases). */
B32 ui_pointer_in_floating(App *);
/* Push state ranges BEFORE mutation, commit after the entire action. Only
 * ranges within the bound state are tracked. Editors automatically group
 * checkbox presses, slider drags and textbox typing. Ctrl+Z undoes; Ctrl+Y
 * or Ctrl+Shift+Z redoes. Reset history when changing state layouts. */
void undo_push(App *, void *block, usize size);
void undo_commit(App *);
/* Host: bind before fastc_begin. Save history separately from state; NULL
 * queries size, short buffers return 0. Load returns nonzero on success;
 * (NULL, 0) clears history. */
void undo_bind(App *, void *state, usize size);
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
#endif
