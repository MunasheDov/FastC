/*
 * Pure-data UI state persisted across libtcc hot reloads via Unravel Marshal.
 * Keep this file clean Dependable C struct syntax (no host pointers or complex macros)
 * so marshal_parser_from_c_code() can parse and migrate it across schema changes!
 */

typedef struct {
    int32  active_section;
    int32  has_preview_section;
    int32  preview_section;

    int32  safe_tri_active;
    float  safe_tri_anchor_x;
    float  safe_tri_anchor_y;
    float  safe_tri_top_x;
    float  safe_tri_top_y;
    float  safe_tri_bot_x;
    float  safe_tri_bot_y;

    int32  viz_mode;
    int32  heat_ramp;
    int32  has_preview_ramp;
    int32  preview_ramp;

    float  font_px;
    float  scroll_rem_x;
    float  scroll_rem_y;
    float  scroll_accum_x;
    float  scroll_accum_y;
    int32  reset_scroll;

    int32  history[64];
    int32  history_len;
    int32  history_idx;

    int32  live_paused;
    float  mouse_x;
    float  mouse_y;
    float  copy_toast_timer;
    float  copy_toast_x;
    float  copy_toast_y;
    int32  hovering_clickable;

    double poll_accum;
    double cpu_poll_accum;
    int32  redraw_frames;
} AppState;
