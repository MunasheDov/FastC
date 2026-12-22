#ifndef FASTC_PREVIEW_API_H
#define FASTC_PREVIEW_API_H

#include "base.h"
#include "file_index_api.h"

/* Asynchronous preview data for the standalone treemap. One preview is
 * requested at a time; stale results are cancelled/coalesced. Text and diff
 * payloads are bounded; images are decoded off the UI thread. */

enum {
    TM_GIT_NONE = 0,
    TM_GIT_MODIFIED = 1,
    TM_GIT_ADDED = 2,
    TM_GIT_UNTRACKED = 3,
    TM_GIT_CONFLICT = 4,
};

typedef struct {
    u32 status;
    u32 added;
    u32 deleted;
    u32 commits;
    u32 last_commit;
} TmGitFileInfo;

typedef struct {
    u32 modified;
    u32 added;
    u32 untracked;
    u32 conflict;
    u32 max_diff;
    u32 max_commits;
    u32 now;
    u32 truncated;
} TmGitSummary;

enum {
    TM_PREVIEW_KIND_NONE = 0,
    TM_PREVIEW_KIND_TEXT = 1,
    TM_PREVIEW_KIND_IMAGE = 2,
    TM_PREVIEW_KIND_BINARY = 3,
    TM_PREVIEW_KIND_DIFF = 4,
    TM_PREVIEW_KIND_DIR = 5,
    TM_PREVIEW_KIND_MESSAGE = 6,
};

enum {
    TM_PREVIEW_STATE_IDLE = 0,
    TM_PREVIEW_STATE_LOADING = 1,
    TM_PREVIEW_STATE_READY = 2,
    TM_PREVIEW_STATE_ERROR = 3,
};

enum {
    TM_PREVIEW_FLAG_TRUNCATED = 1u << 0,
    TM_PREVIEW_FLAG_BINARY = 1u << 1,
    TM_PREVIEW_FLAG_UNCHANGED = 1u << 2,
    TM_PREVIEW_FLAG_IMAGE = 1u << 3,
};

enum {
    TM_PREVIEW_TEXT_MAX = 32 * 1024 * 1024,
    TM_PREVIEW_DIFF_MAX = 1024 * 1024,
    TM_PREVIEW_IMAGE_MAX_BYTES = 64 * 1024 * 1024,
    TM_PREVIEW_IMAGE_MAX_PIXELS = 40 * 1000 * 1000,
    TM_PREVIEW_IMAGE_MAX_DIM = 16384,
    TM_PREVIEW_HEX_MAX = 64 * 1024,
    TM_PREVIEW_STRINGS_MAX = 32 * 1024,
    TM_PREVIEW_DETAIL_MAX = 4096,
};

typedef struct {
    u64 token;
    u64 generation;
    u32 state;
    u32 kind;
    u32 flags;
    u32 image_id;
    u32 image_w;
    u32 image_h;
    u32 line_count;
    u32 binary_format; /* 0 none, 1 ELF, 2 PE, 3 script, 4 other */
    u32 text_len;
    u32 detail_len;
    u32 strings_len;
    u32 reserved;
    u64 file_bytes;
    u64 bytes_loaded;
    char path[512];
    char message[160];
    const char *text;
    const char *detail;
    const char *strings;
} PreviewSnapshot;

typedef struct {
    u32 api_version;
    u32 struct_size;
    /* Request preview for a root-relative path. `want_diff` selects Git diff
     * when available; otherwise the natural text/image/binary/dir view. */
    const PreviewSnapshot *(*acquire)(void);
    void (*release)(const PreviewSnapshot *snap);
    void (*request)(const char *relpath, i32 want_diff, u64 root_generation);
    void (*cancel)(void);
    /* Sets the open root for preview reads and git queries. */
    void (*set_root)(const char *root);
    /* Backend image provider: returns RGBA8 pixels for an image preview id. */
    const u8 *(*image_pixels)(u32 image_id, i32 *out_w, i32 *out_h, i32 *out_stride);
    i32 (*needs_redraw)(void);
    /* Cached Git repository detection for the open root (probed off-thread).
     * Returns 1 inside a work tree, 0 otherwise; branch is optional. */
    i32 (*repo_state)(char *branch, u32 branch_cap);
    /* 1 while a repository probe/snapshot refresh is still running. */
    i32 (*repo_busy)(void);
    /* Git working-tree status for the open root (probed off-thread). */
    i32 (*git_file)(const char *relpath, TmGitFileInfo *out);
    i32 (*git_summary)(TmGitSummary *out);
    u64 (*git_revision)(void);
    void (*git_refresh)(void);
    /* Sets the app-root-relative folder whose repository/status is active
     * (empty for the root). Git paths are mapped back to root-relative keys. */
    void (*set_git_scope)(const char *rel_scope);
    /* Request syntax tokenization for the current text preview (C first). */
    void (*request_syntax)(u32 first_line, u32 line_count);
} PreviewAPI;

#endif
