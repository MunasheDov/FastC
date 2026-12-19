#ifndef FASTC_TEXT_H
#define FASTC_TEXT_H

/*
 * Fast, pure, deterministic text indexing & C lexing helpers.
 * Compiled natively (-O2) into the runtime so TCC -b Guest apps get
 * sub-millisecond tokenization and line indexing on large files without
 * sacrificing replay determinism or bounds safety.
 */

#include "base.h"

enum {
    FASTC_TOK_NONE = 0,
    FASTC_TOK_IDENT,
    FASTC_TOK_KEYWORD,
    FASTC_TOK_NUMBER,
    FASTC_TOK_STRING,
    FASTC_TOK_COMMENT,
    FASTC_TOK_PREPROC,
    FASTC_TOK_PUNCT,
};

typedef struct {
    i32 total;
    i32 keywords;
    i32 idents;
    i32 numbers;
    i32 strings;
    i32 comments;
    i32 preproc;
    i32 punct;
} FastcTokStats;

/* Buffer contract: when cap > 0, `tags` must hold at least `cap` elements and
 * `starts` must hold at least `cap + 1` elements (the trailing sentinel is
 * written at `starts[return_value]`, at most `starts[cap]`). When cap <= 0,
 * no output array element is written and 0 is returned. */
i32 fastc_lex_c(const char *src, i32 len, u8 *tags, u32 *starts, i32 cap, FastcTokStats *out_stats);
/* Buffer contract: when cap > 0, `line_cols` and `line_ascii` must hold at
 * least `cap` elements and `line_off` must hold at least `cap + 1` elements
 * (the trailing sentinel is written at `line_off[return_value]`, at most
 * `line_off[cap]`). When cap <= 0, no output array element is written and 0
 * is returned. */
i32 fastc_index_lines(const char *src, i32 len, i32 *line_off, i32 *line_cols, u8 *line_ascii,
                      i32 cap, i32 *out_capped);
i32 fastc_wrap_prefix(const char *src, const i32 *line_off, const i32 *line_cols,
                      const u8 *line_ascii, i32 nlines, i32 columns, i32 *line_prefix);
i32 fastc_fuzzy_score(const char *query, i32 query_length,
                      const char *candidate, i32 candidate_length);
i32 fastc_fuzzy_rank_pool(const char *query, i32 query_length,
                          const char *pool, const u32 *offsets, const u16 *lengths, i32 count,
                          i32 *out_indices, i32 *out_scores, i32 max_results);
i32 fastc_build_relpaths(const i32 *parents, const u32 *name_offsets, const u16 *name_lengths,
                         const char *names_pool, u32 names_cap, i32 count,
                         u32 *out_offsets, u16 *out_lengths, char *out_pool, u32 out_cap);
void fastc_sort_u32_pairs(i32 *indices, const u32 *keys, i32 count, i32 descending);
void fastc_sort_pool_strings(i32 *indices, i32 count, const char *pool, const u32 *offsets,
                             i32 offset_count, i32 descending);
void fastc_mem_copy(void *dst, const void *src, u64 size);
void fastc_mem_zero(void *dst, u64 size);

#endif /* FASTC_TEXT_H */
