#ifndef FASTC_LINE_COUNT_API_H
#define FASTC_LINE_COUNT_API_H

#include "base.h"
#include "file_index_api.h"

/* Bounded asynchronous line counter for the active file-index snapshot.
 * Counts are keyed by node index and published with the index generation. */

enum {
    TM_LINE_MAX_FILE_BYTES = 4 * 1024 * 1024,
    TM_LINE_TOTAL_BYTES = 128 * 1024 * 1024,
    TM_LINE_MAX_FILES = 65536,
    TM_LINE_UNKNOWN = 0xffffffffu,
};

typedef struct {
    u32 api_version;
    u32 struct_size;
    /* Starts or coalesces a scan for the current index generation. Safe to
     * call every frame while the Line count metric is active. */
    void (*request)(void);
    /* Increments when a completed count set is published or consumed. */
    u64 (*revision)(void);
    /* Copies published node counts (up to cap). Returns 1 when a result is
     * available; out_generation identifies the index snapshot it matches. */
    i32 (*copy)(u32 *out, u32 cap, u64 *out_generation, u32 *out_count, i32 *out_running);
    i32 (*running)(void);
} LineCountAPI;

#endif
