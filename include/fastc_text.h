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
    S32 total;
    S32 keywords;
    S32 idents;
    S32 numbers;
    S32 strings;
    S32 comments;
    S32 preproc;
    S32 punct;
} FastcTokStats;

S32 fastc_lex_c(const char *src, S32 len, U8 *tags, U32 *starts, S32 cap, FastcTokStats *out_stats);
S32 fastc_index_lines(const char *src, S32 len, S32 *line_off, S32 *line_cols, U8 *line_ascii,
                      S32 cap, S32 *out_capped);
S32 fastc_wrap_prefix(const char *src, const S32 *line_off, const S32 *line_cols,
                      const U8 *line_ascii, S32 nlines, S32 columns, S32 *line_prefix);
S32 fastc_fuzzy_score(const char *query, S32 query_length,
                      const char *candidate, S32 candidate_length);
S32 fastc_fuzzy_rank_pool(const char *query, S32 query_length,
                          const char *pool, const U32 *offsets, const U16 *lengths, S32 count,
                          S32 *out_indices, S32 *out_scores, S32 max_results);
S32 fastc_build_relpaths(const S32 *parents, const U32 *name_offsets, const U16 *name_lengths,
                         const char *names_pool, U32 names_cap, S32 count,
                         U32 *out_offsets, U16 *out_lengths, char *out_pool, U32 out_cap);
void fastc_sort_u32_pairs(S32 *indices, const U32 *keys, S32 count, S32 descending);
void fastc_sort_pool_strings(S32 *indices, S32 count, const char *pool, const U32 *offsets,
                             S32 offset_count, S32 descending);

#endif /* FASTC_TEXT_H */
