#ifndef FASTC_FILE_OPS_API_H
#define FASTC_FILE_OPS_API_H

#include "base.h"
#include "file_index_api.h"

/* Asynchronous filesystem mutations with a persisted undo journal.
 * Paths are relative to the active root (which the file-index service owns).
 * Operations never overwrite an existing destination. */

enum {
    TM_FILEOP_MOVE = 1,
    TM_FILEOP_RENAME = 2,
    TM_FILEOP_TRASH = 3,
    TM_FILEOP_DELETE_PERMANENT = 4,
    TM_FILEOP_MKDIR = 5,
    TM_FILEOP_LAUNCH = 6,
    TM_FILEOP_UNDO = 7,
    TM_FILEOP_REDO = 8,
    TM_FILEOP_EMPTY_TRASH = 9,
};

enum {
    TM_FILEOP_FLAG_PERMANENT = 1u << 0,
};

enum {
    TM_FILEOP_STATE_IDLE = 0,
    TM_FILEOP_STATE_RUNNING = 1,
    TM_FILEOP_STATE_DONE = 2,
    TM_FILEOP_STATE_FAILED = 3,
};

typedef struct {
    i32 kind;
    i32 flags;
    char src[TM_INDEX_PATH_MAX];
    char dst[TM_INDEX_PATH_MAX];
} FileOpRequest;

typedef struct {
    u64 id;
    u32 kind;
    u32 state;
    i32 error_code;
    u32 item_count;
    u64 bytes_total;
    u64 bytes_done;
    i32 can_undo;
    i32 can_redo;
    i64 pid;
    char message[192];
} FileOpStatus;

typedef struct {
    u32 api_version;
    u32 struct_size;
    /* Submit an operation; returns an op id (0 if rejected immediately).
     * The caller polls status() using the returned id. */
    u64 (*submit)(const FileOpRequest *req);
    i32 (*status)(u64 id, FileOpStatus *out);
    u64 (*latest_id)(void);
    u64 (*undo)(void);
    u64 (*redo)(void);
    i32 (*can_undo)(void);
    i32 (*can_redo)(void);
    i32 (*available)(void); /* 1 when the trash/undo journal is usable */
    /* Bumped after every completed mutation or undo/redo, for UI sync. */
    u64 (*revision)(void);
} FileOpsAPI;

#endif
