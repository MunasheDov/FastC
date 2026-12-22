#ifndef FASTC_LINE_COUNT_API_H
#define FASTC_LINE_COUNT_API_H

#include "base.h"
#include "file_index_api.h"

/* Bounded asynchronous line counter for the active file-index snapshot.
 * Counts are keyed by node index and published with the index generation. */

enum {
    TM_LINE_MAX_FILE_BYTES = 4 * 1024 * 1024,
    TM_LINE_TOTAL_BYTES = 256 * 1024 * 1024,
    TM_LINE_MAX_FILES = 65536,
    TM_LINE_UNKNOWN = 0xffffffffu,
    TM_LENS_SCAN_CAP = 1024 * 1024,
    TM_LENS_LINT_RULES = 6,
    TM_LENS_IMPORTS_MAX = 24,
    TM_LENS_REPEAT_PEER_NONE = 0xffffffffu,
};

/* Per-node lens data matching ManagerC's project scanner (files) and its
 * directory aggregation: text/binary classification, line counts, lint
 * status/counts, import coupling, and repetition report data. */
typedef struct {
    u32 lines;
    u32 code_lines;
    u32 repeat_total;
    u32 repeat_tokens;
    u32 repeat_peer;
    u32 repeat_line;
    u32 repeat_peer_line;
    u16 fan_in;
    u16 fan_out;
    u16 lint_total;
    u8 binary;
    u8 lint_checked;
    u8 repeat_kind;
    u8 reserved;
} TmLensNode;

typedef struct {
    u32 max_fan_in;
    u32 max_fan_out;
    u32 lint_max_file;
} TmLensSummary;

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
    /* Copies per-node lens data and summary maxima for the published scan. */
    i32 (*copy_lens)(TmLensNode *out, u32 cap, TmLensSummary *out_summary,
                     u64 *out_generation, i32 *out_running);
    /* Single-node lens data lookup for the published scan; returns 1 on hit. */
    i32 (*get_lens)(u32 node, TmLensNode *out);
    i32 (*running)(void);
} LineCountAPI;

#endif
