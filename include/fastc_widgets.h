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
void ui_widgets_set_close_tooltip(const char *tooltip);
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

/* --- Unified Fuzzy Command Palette (Actions, Inline Settings, History) --- */
typedef struct {
    const char *label;
    const char *hint;
    const char *category;
    i32 id;
} UICommandItem;

typedef enum {
    UI_PAL_ACTION   = 0,  /* standard clickable / Enter-triggerable command */
    UI_PAL_TOGGLE   = 1,  /* inline checkbox widget (stays open on toggle) */
    UI_PAL_SLIDER   = 2,  /* inline track-style slider widget (stays open on drag/wheel/nudge) */
    UI_PAL_DROPDOWN = 3,  /* inline live-preview dropdown widget (stays open on select) */
} UIPaletteItemKind;

typedef struct {
    const char *label;
    const char *hint;
    const char *category;
    i32         id;
    u8          kind;          /* UIPaletteItemKind */
    u8          checked;       /* active checkmark on UI_PAL_ACTION */
    u8          is_dir;        /* accent color for directory entries */
    u8          _pad;
    b32        *bool_val;      /* UI_PAL_TOGGLE */
    f32        *float_val;     /* UI_PAL_SLIDER */
    f32         float_min;
    f32         float_max;
    f32         float_step;    /* optional keyboard nudge step (0 = 5% of range) */
    f32         float_scale;   /* optional display multiplier (0 -> 1.0, e.g. 100.0 for %) */
    const char *float_fmt;     /* optional printf format for value readout (e.g. "%.0f%%", "%.0f px") */
    i32        *enum_val;      /* UI_PAL_DROPDOWN committed index */
    i32        *enum_preview;  /* optional UI_PAL_DROPDOWN live-preview index */
    const char *const *enum_options;
    i32         enum_count;
} UIPaletteItem;

typedef struct {
    const char *title;           /* NULL -> "Command Palette" */
    const char *subtitle;        /* optional status/URI line below search box */
    const char *mode_btn_label;  /* optional header switch button label */
    f32         width_px;        /* 0 -> 580 */
    f32         max_height_px;   /* 0 -> 428 */
    b32         prefiltered;     /* 1 -> items already filtered/ordered by caller */
    b32         light_scrim;     /* 1 -> translucent scrim for live visual previews */
    const char *tip_hist_back;   /* NULL -> "Previous in history (Alt+Left / Mouse Back)" */
    const char *tip_hist_fwd;    /* NULL -> "Next in history (Alt+Right / Mouse Forward)" */
    const char *empty_label;     /* NULL -> "No commands" */
    const char *no_match_label;  /* NULL -> "No matching commands" */
} UIPaletteConfig;

typedef struct {
    i32 triggered_id;            /* >= 0 if an action was executed (palette closes) */
    i32 changed_id;              /* >= 0 if an inline setting widget changed value */
    i32 slider_released_id;      /* >= 0 if an inline slider finished a drag */
    i32 highlighted_id;          /* >= 0 id of currently highlighted item */
    b32 mode_btn_clicked;
    b32 query_changed;
    b32 enter_unhandled;         /* Enter pressed with 0 matches (e.g. direct URI) */
    b32 animating;               /* 1 while smooth scroll is settling */
} UIPaletteResult;

UIPaletteResult ui_command_palette_ex(App *app, const char *key, b32 *open_flag,
                                      char *query_buf, i32 query_cap, i32 *selected_idx,
                                      const UIPaletteItem *items, i32 item_count,
                                      const UIPaletteConfig *cfg);

i32 ui_command_palette(App *app, const char *key, b32 *open_flag,
                       char *query_buf, i32 query_cap, i32 *selected_idx,
                       const UICommandItem *items, i32 item_count);

/* --- Live-Preview Theme Dropdown --- */
UIWidget *ui_theme_dropdown_ex(App *app, const char *key,
                               i32 *committed_id, i32 *preview_id,
                               const char *const *labels, const char *tooltip,
                               b32 *out_changed);
b32 ui_theme_dropdown(App *app, const char *key, i32 *committed_id, i32 *preview_id);

/* --- Keyboard Shortcut Cheatsheet Modal --- */
typedef struct {
    const char *keys;
    const char *desc;
} UIKeybindEntry;

void ui_keybind_sheet(App *app, const char *key, b32 *open_flag,
                      const char *title, const UIKeybindEntry *entries, i32 count);

#endif /* FASTC_WIDGETS_H */
