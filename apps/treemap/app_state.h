#ifndef TREEMAP_APP_STATE_H
#define TREEMAP_APP_STATE_H

#include "base.h"

enum {
    TM_APP_PATH_MAX = 1024,
    TM_APP_FAV_MAX = 16,
    TM_APP_RECENT_MAX = 12,
    TM_APP_NAV_MAX = 32,
    TM_APP_QUERY_MAX = 256,
    TM_HIDDEN_MAX = 32,
    TM_HIDDEN_PATH_MAX = 256,
};

enum {
    TM_MODAL_NONE = 0,
    TM_MODAL_ROOT = 1,
    TM_MODAL_RENAME = 2,
    TM_MODAL_MOVE = 3,
    TM_MODAL_PERM_DELETE = 4,
    TM_MODAL_EMPTY_TRASH = 5,
    TM_MODAL_OPTIONS = 6,
    TM_MODAL_HELP = 7,
};

enum {
    TM_METRIC_BYTES = 0,
    TM_METRIC_FILES = 1,
    TM_METRIC_LINES = 2,
    TM_METRIC_COUNT = 3,
};

enum {
    TM_MENU_NONE = 0,
    TM_MENU_CONTEXT = 2,
    TM_MENU_HIDDEN = 3,
};

typedef struct {
    i32 initialized;
    i32 lens;
    i32 lens_preview;
    i32 metric;
    i32 metric_preview;
    i32 theme_idx;
    i32 theme_preview;
    i32 theme_last;
    i32 preview_enabled;
    i32 hide_wrappers;
    i32 hide_binaries;
    i32 hidden_count;
    char hidden_paths[TM_HIDDEN_MAX][TM_HIDDEN_PATH_MAX];
    i32 git_diff_style;
    i32 git_diff_style_preview;
    i32 git_diff_log_scale;
    f32 git_diff_intensity;
    f32 git_diff_center_hue;
    f32 git_diff_center_chroma;
    f32 chroma_boost;
    f32 split_ratio;
    f32 anim_speed;
    u32 dir_color_seed;

    char last_root[TM_APP_PATH_MAX];
    i32 fav_count;
    char favorites[TM_APP_FAV_MAX][TM_APP_PATH_MAX];
    i32 recent_count;
    char recents[TM_APP_RECENT_MAX][TM_APP_PATH_MAX];
    i32 persist_dirty;

    char root[TM_APP_PATH_MAX];
    u64 index_gen;
    i32 scanning;
    i32 truncated;
    u64 total_bytes;
    u32 node_count;
    u64 scan_ms;

    char zoom_path[TM_APP_PATH_MAX];
    char nav[TM_APP_NAV_MAX][TM_APP_PATH_MAX];
    i32 nav_len;
    i32 nav_pos;

    char hover_path[TM_APP_PATH_MAX];
    i32 hover_valid;
    char selected_path[TM_APP_PATH_MAX];
    i32 selected_valid;
    u64 hover_since_ms;
    u64 last_click_ms;
    char last_click_path[TM_APP_PATH_MAX];

    i32 viewer_open;
    char viewer_path[TM_APP_PATH_MAX];
    i32 viewer_scroll;
    i32 viewer_wrap;
    u64 viewer_click_ms;

    char preview_req_path[TM_APP_PATH_MAX];
    i32 preview_req_want_diff;
    u64 preview_req_generation;
    i32 preview_req_valid;
    i32 preview_scroll;

    i32 menu_kind;
    i32 menu_x;
    i32 menu_y;
    char menu_path[TM_APP_PATH_MAX];
    i32 menu_is_dir;
    i32 menu_just_opened;
    i32 menu_sel;
    i32 hidden_scroll;

    i32 modal;
    char modal_path[TM_APP_PATH_MAX];
    char modal_input[TM_APP_PATH_MAX];
    i32 modal_is_dir;
    char browse_req[TM_APP_PATH_MAX];
    u32 browse_rev;
    i32 browse_pending;
    i32 browse_choice;
    i32 browse_scroll;

    i32 find_open;
    char find_query[TM_APP_QUERY_MAX];
    i32 find_focus;

    i32 palette_open;
    char palette_query[TM_APP_QUERY_MAX];
    char palette_last_query[TM_APP_QUERY_MAX];
    i32 palette_sel;
    i32 palette_count;
    i32 palette_dirty;
    i32 palette_focus_req;

    i32 modal_focus_req;
    i32 find_focus_req;
    i32 toast_role;

    char toast[192];
    u64 toast_until_ms;

    u64 op_id;
    u32 op_seen_state;
    u32 op_seen_kind;
    i32 op_reported;
    i64 op_pid;
    u64 op_rev_seen;
    i32 last_undo_kind; /* 1 = AppState edit, 2 = file operation */
    i32 pick_pending;

    i32 can_undo;
    i32 can_redo;
    i32 git_repo;
    char git_branch[64];

    i32 splitter_drag;
    i32 anim_active;
    i32 cv_x;
    i32 cv_y;
    i32 cv_w;
    i32 cv_h;
    i32 cv_valid;
    i32 pv_x;
    i32 pv_y;
    i32 pv_w;
    i32 pv_h;
    i32 pv_valid;
    i32 vw_x;
    i32 vw_y;
    i32 vw_w;
    i32 vw_h;
    i32 vw_valid;

    char root_input[TM_APP_PATH_MAX];
    i32 start_scroll;
    i32 view_wait_frames;
} AppState;

#endif
