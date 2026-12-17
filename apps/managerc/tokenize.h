/* Revision-bound C tokenizer for ManagerC.
 * Uses Zig-style (tag, start) parallel arrays with a trailing sentinel offset
 * so every span [start[i], start[i+1]) recovers length in O(1) at 5 B/span
 * without re-lexing or storing pointers in AppState.
 * Delegates the pure byte scan to native -O2 fastc_lex_c() for sub-ms latency. */

enum {
    TOK_NONE    = FASTC_TOK_NONE,
    TOK_IDENT   = FASTC_TOK_IDENT,
    TOK_KEYWORD = FASTC_TOK_KEYWORD,
    TOK_NUMBER  = FASTC_TOK_NUMBER,
    TOK_STRING  = FASTC_TOK_STRING,
    TOK_COMMENT = FASTC_TOK_COMMENT,
    TOK_PREPROC = FASTC_TOK_PREPROC,
    TOK_PUNCT   = FASTC_TOK_PUNCT,
};

typedef FastcTokStats TokStats;

enum { TOK_MAX = PROJECT_SOURCE_MAX };

typedef struct {
    uint64 revision;
    const ProjectView *view;
    int32 length;
    int32 span_count;
    TokStats stats;
    U8  tag[TOK_MAX];
    U32 start[TOK_MAX + 1];
} TokenIndex;

static TokenIndex g_tokens;

static void tok_rebuild(const ProjectView *v) {
    int len = (v && v->selected[0]) ? (int)v->length : 0;
    if (len < 0) len = 0;
    if (len > PROJECT_SOURCE_MAX) len = PROJECT_SOURCE_MAX;
    uint64 rev = v ? v->source_revision : 0;
    if (g_tokens.view == v && g_tokens.revision == rev && g_tokens.length == len)
        return;

    prof_begin("tok_rebuild");
    g_tokens.view = v;
    g_tokens.revision = rev;
    g_tokens.length = len;
    g_tokens.span_count = fastc_lex_c(v ? v->source : 0, len,
                                      g_tokens.tag, g_tokens.start, TOK_MAX,
                                      &g_tokens.stats);
    prof_end();
}

static int tok_find_index(int off) {
    int lo = 0, hi = g_tokens.span_count;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if ((int)g_tokens.start[mid + 1] <= off) lo = mid + 1;
        else hi = mid;
    }
    return lo < g_tokens.span_count ? lo : -1;
}

static mu_Color tok_color(U8 kind) {
    switch (kind) {
        case TOK_KEYWORD: return (mu_Color){130, 175, 255, 255};
        case TOK_NUMBER:  return (mu_Color){245, 195, 115, 255};
        case TOK_STRING:  return (mu_Color){155, 220, 145, 255};
        case TOK_COMMENT: return (mu_Color){118, 148, 132, 255};
        case TOK_PREPROC: return (mu_Color){230, 145, 200, 255};
        case TOK_PUNCT:   return (mu_Color){172, 184, 202, 255};
        default:          return LIGHT_FG;
    }
}
