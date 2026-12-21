#ifndef TREEMAP_APP_STATE_H
#define TREEMAP_APP_STATE_H

#include "base.h"

enum {
    TM_APP_PATH_MAX = 1024,
    TM_APP_FAV_MAX = 16,
    TM_APP_RECENT_MAX = 12,
    TM_APP_NAV_MAX = 32,
    TM_APP_QUERY_MAX = 256,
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
    TM_METRIC_COUNT = 2,
};

enum {
    TM_MENU_NONE = 0,
    TM_MENU_CONTEXT = 2,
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
    f32 split_ratio;
    f32 anim_speed;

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
    i32 menu_sel;

    i32 modal;
    char modal_path[TM_APP_PATH_MAX];
    char modal_input[TM_APP_PATH_MAX];
    i32 modal_is_dir;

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

    i32 can_undo;
    i32 can_redo;
    i32 git_repo;
    char git_branch[64];

    i32 splitter_drag;
    i32 anim_active;
    i32 cv_x, cv_y, cv_w, cv_h, cv_valid;
    i32 pv_x, pv_y, pv_w, pv_h, pv_valid;
    i32 vw_x, vw_y, vw_w, vw_h, vw_valid;

    char root_input[TM_APP_PATH_MAX];
    i32 start_scroll;
    i32 view_wait_frames;
} AppState;

#endif
