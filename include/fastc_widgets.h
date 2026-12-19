#ifndef FASTC_WIDGETS_H
#define FASTC_WIDGETS_H

/* FastC Unified Reusable Widget Toolkit.
 * Built directly on top of fastc.h, ui_scroll.h, fastc_text.h, and the mutable
 * UITheme. Zero libc dependencies, zero recursion, fully freestanding for Host,
 * TCC Guest, Win64, and WASM32 targets. */

#include "fastc.h"
#include "ui_scroll.h"
#include "fastc_text.h"

#define FASTC_MODAL_MAX_DEPTH 4
#define FASTC_PALETTE_MAX_ITEMS 128

/* --- Icon Buttons --- */
UIWidget *ui_icon_button(App *app, const char *key, i32 icon, UIRole role,
                         const char *tooltip);
UIWidget *ui_icon_toggle_button(App *app, const char *key, i32 icon, b32 active,
                                const char *tooltip);

/* --- 1px Tufte Hairline Separators --- */
UIWidget *ui_separator_v(App *app, const char *key, f32 height_px);
UIWidget *ui_separator_h(App *app, const char *key);

/* --- Interactive Splitters & Column Resize Dividers --- */
b32 ui_splitter_v(App *app, const char *key, f32 *ratio,
                  f32 min_ratio, f32 max_ratio, f32 total_px,
                  f32 default_ratio, i32 *drag_mode, i32 drag_id);
b32 ui_col_divider(App *app, const char *key, f32 *col_w,
                   f32 min_w, f32 max_w, f32 default_w,
                   b32 invert_dx, i32 *drag_mode, i32 drag_id);

/* --- Modal Dialogs (dimmed scrim, centered card, Esc + backdrop dismiss) --- */
b32 ui_modal_begin(App *app, const char *key, f32 width_px, f32 max_height_px,
                   const char *title, b32 *open_flag);
void ui_modal_end(App *app);

/* --- Toast / Status Bar --- */
UIWidget *ui_toast_bar(App *app, const char *key, const char *message, UIRole tone,
                       const char *action_label,
                       b32 *out_action_clicked, b32 *out_dismissed);

/* --- Horizontal Scrubber / Range Bar --- */
typedef struct {
    f32 height_px;
    f32 track_h_px;
    f32 mark_start;
    f32 mark_end;
    b32 show_marks;
    f32 wheel_step;
    DrawColor track_color; /* .a == 0 uses theme sunken_bg */
    DrawColor fill_color;  /* .a == 0 uses theme accent_fill */
    DrawColor head_color;  /* .a == 0 uses theme text */
    DrawColor mark_color;  /* .a == 0 uses theme accent_subtle */
    const char *tooltip;
} UIScrubberOpts;

typedef struct {
    b32 changed;
    b32 hovered;
    b32 dragging;
    f32 hover_frac;
    DrawRect bounds;
} UIScrubberResult;

UIScrubberResult ui_scrubber(App *app, const char *key, f32 *frac,
                             b32 interactive, const UIScrubberOpts *opts);

/* --- Virtualized Smooth-Scroll List Controller --- */
typedef struct {
    f32 scroll_px;
    f32 target_px;
    i32 selected;
    i32 drag_grab;
} UIVListState;

typedef struct {
    i32 first_row;
    i32 end_row;
    i32 vis_rows;
    i32 scroll_offset_px;
    f32 max_scroll_px;
    b32 animating;
    b32 selection_changed;
    UIScrollThumb thumb;
} UIVListResult;

UIVListResult ui_vlist_update(App *app, UIVListState *st,
                              i32 total_rows, i32 row_h, f32 view_h,
                              DrawRect list_rect, i32 bar_w,
                              b32 can_interact, b32 allow_keys,
                              i32 *drag_mode, i32 drag_id);
void ui_vlist_ensure_visible(UIVListState *st, i32 row,
                             i32 total_rows, i32 row_h, f32 view_h);

/* --- Fuzzy Command Palette --- */
typedef struct {
    const char *label;
    const char *hint;
    const char *category;
    i32 id;
} UICommandItem;

i32 ui_command_palette(App *app, const char *key, b32 *open_flag,
                       char *query_buf, i32 query_cap, i32 *selected_idx,
                       const UICommandItem *items, i32 item_count);

/* --- Live-Preview Theme Dropdown --- */
b32 ui_theme_dropdown(App *app, const char *key, i32 *committed_id, i32 *preview_id);

/* --- Keyboard Shortcut Cheatsheet Modal --- */
typedef struct {
    const char *keys;
    const char *desc;
} UIKeybindEntry;

void ui_keybind_sheet(App *app, const char *key, b32 *open_flag,
                      const char *title, const UIKeybindEntry *entries, i32 count);

#endif /* FASTC_WIDGETS_H */
