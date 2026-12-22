#ifndef FASTC_FILE_INDEX_API_H
#define FASTC_FILE_INDEX_API_H

#include "base.h"

/* Asynchronous, bounded directory index for the standalone treemap.
 * The service owns scanning/watching; callers acquire an immutable snapshot
 * and must release it before the next acquire. Queries never touch the disk. */

enum {
    TM_INDEX_MAX_NODES = 250000,
    TM_INDEX_NAMES_MAX = 12 * 1024 * 1024,
    TM_INDEX_DEPTH_MAX = 1024,
    TM_INDEX_ROOT_MAX = 1024,
    TM_INDEX_PATH_MAX = 4096,
    TM_INDEX_CHILDREN_MAX = 8192, /* legacy hint, not a scan limit */
};

enum {
    TM_INDEX_FLAG_SCANNING  = 1u << 0,
    TM_INDEX_FLAG_TRUNCATED = 1u << 1,
    TM_INDEX_FLAG_COMPLETE  = 1u << 2,
    TM_INDEX_FLAG_SUMMARIZED = 1u << 3, /* reduced detail, totals retained */
    TM_INDEX_FLAG_ERROR = 1u << 4, /* incomplete scan, also TRUNCATED */
};

enum {
    TM_NODE_DIR       = 1u << 0,
    TM_NODE_SYMLINK   = 1u << 1,
    TM_NODE_ERROR     = 1u << 2,
    TM_NODE_TRUNCATED = 1u << 3,
    TM_NODE_EXECUTABLE = 1u << 4,
    TM_NODE_SUMMARY = 1u << 5, /* real directory with folded descendants */
    TM_NODE_GROUP = 1u << 6, /* synthetic leaf: bytes/file_count of direct files */
};

typedef struct {
    u32 parent;
    u32 first_child;
    u32 next_sibling;
    u32 name_off;
    u16 name_len;
    u16 flags;
    u64 bytes;
    u64 mtime_sec;
    u32 file_count;
    u32 dir_count;
} FileIndexNode;

typedef struct {
    u64 generation;
    u32 flags;
    u32 node_count;
    u32 names_used;
    u32 reserved;
    u64 total_bytes;
    u64 scan_ms;
    char root[TM_INDEX_ROOT_MAX];
    const FileIndexNode *nodes;
    const char *names;
} FileIndexSnapshot;

typedef struct {
    u32 api_version;
    u32 struct_size;
    const FileIndexSnapshot *(*acquire)(void);
    void (*release)(const FileIndexSnapshot *snap);
    /* Absolute or relative directory. Starts an async scan; returns 1 accepted. */
    i32 (*set_root)(const char *root);
    void (*request_rescan)(void);
    u64 (*generation)(void);
    i32 (*busy)(void);
    /* 1 while a scan is running or a published result has not been observed. */
    i32 (*needs_redraw)(void);
    /* Wait bounded milliseconds for a scan generation newer than `since`. */
    i32 (*wait_generation)(u64 since, u32 timeout_ms);
    /* Host-side path reconstruction helper. Returns bytes written, 0 for groups, overflow or invalid. */
    u32 (*node_path)(const FileIndexSnapshot *snap, u32 node, char *out, u32 cap);
    /* Root-relative path lookup (rejects ".."). */
    i32 (*lookup)(const FileIndexSnapshot *snap, const char *relpath, u32 *out_node);
    /* Prefer detail under a root-relative directory. NULL/empty resets.
     * Async; does not rebase paths. Changing root clears this preference. */
    void (*focus)(const char *relpath);
} FileIndexAPI;

#endif
