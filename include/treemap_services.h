#ifndef FASTC_TREEMAP_SERVICES_H
#define FASTC_TREEMAP_SERVICES_H

#include "base.h"
#include "file_index_api.h"
#include "file_ops_api.h"
#include "line_count_api.h"
#include "preview_api.h"
#include "app_store_api.h"

/* Combined optional service bundle for standalone apps (currently treemap).
 * Linked only when an app declares `services = treemap, ...` in app.conf. */

enum {
    TM_SERVICES_API_VERSION = 4u,
    TM_UI_STATE_PATH_MAX = 512,
    TM_BROWSE_MAX = 128,
    TM_BROWSE_NAME_MAX = 128,
    TM_BROWSE_PATH_MAX = 1024,
};

typedef struct {
    u32 revision;
    i32 valid;
    char path[TM_BROWSE_PATH_MAX];
    char dir[TM_BROWSE_PATH_MAX];
    u32 count;
    u32 dir_count;
    u32 file_count;
    char entries[TM_BROWSE_MAX][TM_BROWSE_NAME_MAX];
    u8 is_dir[TM_BROWSE_MAX];
} TmBrowseView;

typedef struct {
    i32 lens;
    i32 lens_preview;
    i32 metric;
    i32 metric_preview;
    i32 area_metric;
    u64 visible_code;
    i32 line_ready;
    i32 line_running;
    i32 tile_count;
    i32 pinned;
    i32 fav_count;
    i32 recent_count;
    i32 ui_git_repo;
    i32 theme;
    i32 theme_preview;
    u32 dir_color_seed;
    i32 hidden_count;
    i32 hide_wrappers;
    i32 hide_binaries;
    i32 git_modified;
    i32 git_added;
    i32 git_untracked;
    i32 git_conflict;
    i32 git_max_diff;
    i32 preview_enabled;
    i32 viewer_open;
    i32 modal;
    i32 find_open;
    i32 find_count;
    i32 palette_open;
    i32 menu_kind;
    char zoom[TM_UI_STATE_PATH_MAX];
    char selected[TM_UI_STATE_PATH_MAX];
    char hover[TM_UI_STATE_PATH_MAX];
    char viewer[TM_UI_STATE_PATH_MAX];
} TreemapUiState;

typedef struct TreemapServices {
    u32 api_version;
    u32 struct_size;
    const FileIndexAPI *files;
    const FileOpsAPI *ops;
    const LineCountAPI *lines;
    const PreviewAPI *preview;
    const AppStoreAPI *store;
    /* Opens a root across the index, file-ops and preview services. */
    i32 (*set_root)(const char *root);
    const char *(*current_root)(void);
    /* Suggested starting folder (cwd, or home fallback). */
    const char *(*default_root)(void);
    /* True when a root-relative path is an executable regular file. */
    i32 (*can_launch)(const char *relpath);
    /* UI/control bridge: commands are queued by host services and drained by
     * the app each frame. See host/treemap_ctl.h for the wire grammar. */
    i32 (*poll_control)(char *out, u32 cap, u64 *out_seq); /* out: one request line; returns 1 if present */
    void (*answer_control)(u64 seq, const char *json);
    i32 (*control_pending)(void);
    i32 (*needs_redraw)(void);
    i32 (*quit_requested)(void);
    void (*publish_ui)(const TreemapUiState *ui);
    i32 (*get_ui)(TreemapUiState *out);
    /* Asynchronous folder browser for the Open folder dialog. Paths may be
     * absolute, root-relative, or ~. Out-of-range/partial paths list matching
     * subfolders of the nearest existing parent. */
    void (*browse_dir)(const char *path);
    u32 (*browse_revision)(void);
    i32 (*browse_get)(TmBrowseView *out);
    /* Async native folder picker. start returns 1 when a worker accepted it;
     * poll returns 0 idle, 1 running, 2 selected, 3 unavailable, 4 cancelled. */
    i32 (*pick_folder_start)(const char *title, const char *start_dir);
    i32 (*pick_folder_poll)(char *out, u32 cap);
} TreemapServices;

#endif
