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
};

enum {
    TM_FOCUS_NONE = 0,
    TM_FOCUS_FIND = 1,
    TM_FOCUS_PALETTE = 2,
    TM_FOCUS_MODAL = 3,
    TM_FOCUS_ROOT = 4,
};

enum {
    TM_MENU_NONE = 0,
    TM_MENU_LENS = 1,
    TM_MENU_CONTEXT = 2,
};

typedef struct {
    i32 initialized;
    i32 lens;
    i32 preview_enabled;
    i32 preview_split_pct;
    i32 anim_speed_pct;
    i32 options_open;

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

    i32 focus_field;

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

    char root_input[TM_APP_PATH_MAX];
    char root_input_focus;
    i32 start_scroll;
    i32 view_wait_frames;
} AppState;

#endif
