/* Revision-bound C tokenizer for ManagerC.
 * Uses Zig-style (tag, start) parallel arrays with a trailing sentinel offset
 * so every span [start[i], start[i+1]) recovers length in O(1) at 5 B/span
 * without re-lexing or storing pointers in AppState. */

enum {
    TOK_NONE = 0,
    TOK_IDENT,
    TOK_KEYWORD,
    TOK_NUMBER,
    TOK_STRING,
    TOK_COMMENT,
    TOK_PREPROC,
    TOK_PUNCT,
};

typedef struct {
    int32 total;
    int32 keywords;
    int32 idents;
    int32 numbers;
    int32 strings;
    int32 comments;
    int32 preproc;
    int32 punct;
} TokStats;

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

static int tok_is_alpha(U8 c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int tok_is_digit(U8 c) {
    return c >= '0' && c <= '9';
}

static int tok_is_ident(U8 c) {
    return tok_is_alpha(c) || tok_is_digit(c);
}

static int tok_is_keyword(const char *s, int n) {
    static const char *const kw[] = {
        "auto", "break", "case", "char", "const", "continue", "default", "do",
        "double", "else", "enum", "extern", "float", "for", "goto", "if",
        "inline", "int", "long", "register", "restrict", "return", "short",
        "signed", "sizeof", "static", "struct", "switch", "typedef", "union",
        "unsigned", "void", "volatile", "while", "_Alignas", "_Alignof",
        "_Atomic", "_Bool", "_Complex", "_Generic", "_Noreturn", "_Static_assert",
        "_Thread_local", "NULL", "true", "false",
    };
    int count = (int)(sizeof(kw) / sizeof(kw[0]));
    for (int i = 0; i < count; i++) {
        const char *k = kw[i];
        int j = 0;
        while (j < n && k[j] && k[j] == s[j]) j++;
        if (j == n && k[j] == 0) return 1;
    }
    return 0;
}

static void tok_push(TokenIndex *t, U8 kind, int pos) {
    if (t->span_count >= TOK_MAX) return;
    t->tag[t->span_count] = kind;
    t->start[t->span_count] = (U32)pos;
    t->span_count++;
}

static void tok_rebuild(const ProjectView *v) {
    int len = (v && v->selected[0]) ? (int)v->length : 0;
    if (len < 0) len = 0;
    if (len > PROJECT_SOURCE_MAX) len = PROJECT_SOURCE_MAX;
    if (g_tokens.view == v && g_tokens.revision == (v ? v->revision : 0) && g_tokens.length == len)
        return;

    g_tokens.view = v;
    g_tokens.revision = v ? v->revision : 0;
    g_tokens.length = len;
    g_tokens.span_count = 0;
    g_tokens.stats = (TokStats){0};

    const char *s = v ? v->source : 0;
    int i = 0, line_start = 1;
    while (s && i < len) {
        U8 c = (U8)s[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v') {
            int begin = i;
            while (i < len) {
                U8 w = (U8)s[i];
                if (w == '\n') line_start = 1;
                if (w != ' ' && w != '\t' && w != '\r' && w != '\n' && w != '\f' && w != '\v') break;
                i++;
            }
            tok_push(&g_tokens, TOK_NONE, begin);
            continue;
        }
        if (line_start && c == '#') {
            int begin = i;
            while (i < len) {
                if (s[i] == '\\' && i + 1 < len && s[i + 1] == '\n') { i += 2; continue; }
                if (s[i] == '\\' && i + 2 < len && s[i + 1] == '\r' && s[i + 2] == '\n') { i += 3; continue; }
                if (s[i] == '\n') break;
                i++;
            }
            tok_push(&g_tokens, TOK_PREPROC, begin);
            g_tokens.stats.preproc++;
            g_tokens.stats.total++;
            line_start = 0;
            continue;
        }
        line_start = 0;

        if (c == '/' && i + 1 < len && s[i + 1] == '/') {
            int begin = i;
            i += 2;
            while (i < len && s[i] != '\n') i++;
            tok_push(&g_tokens, TOK_COMMENT, begin);
            g_tokens.stats.comments++;
            g_tokens.stats.total++;
            continue;
        }
        if (c == '/' && i + 1 < len && s[i + 1] == '*') {
            int begin = i;
            i += 2;
            while (i + 1 < len && !(s[i] == '*' && s[i + 1] == '/')) i++;
            if (i + 1 < len) i += 2;
            else i = len;
            tok_push(&g_tokens, TOK_COMMENT, begin);
            g_tokens.stats.comments++;
            g_tokens.stats.total++;
            continue;
        }
        if (c == '"' || c == '\'') {
            int begin = i;
            U8 quote = c;
            i++;
            while (i < len && (U8)s[i] != quote && s[i] != '\n') {
                if (s[i] == '\\' && i + 1 < len) i += 2;
                else i++;
            }
            if (i < len && (U8)s[i] == quote) i++;
            tok_push(&g_tokens, TOK_STRING, begin);
            g_tokens.stats.strings++;
            g_tokens.stats.total++;
            continue;
        }
        if (tok_is_digit(c) || (c == '.' && i + 1 < len && tok_is_digit((U8)s[i + 1]))) {
            int begin = i;
            i++;
            while (i < len && (tok_is_ident((U8)s[i]) || s[i] == '.')) i++;
            tok_push(&g_tokens, TOK_NUMBER, begin);
            g_tokens.stats.numbers++;
            g_tokens.stats.total++;
            continue;
        }
        if (tok_is_alpha(c)) {
            int begin = i;
            i++;
            while (i < len && tok_is_ident((U8)s[i])) i++;
            if (tok_is_keyword(s + begin, i - begin)) {
                tok_push(&g_tokens, TOK_KEYWORD, begin);
                g_tokens.stats.keywords++;
            } else {
                tok_push(&g_tokens, TOK_IDENT, begin);
                g_tokens.stats.idents++;
            }
            g_tokens.stats.total++;
            continue;
        }
        tok_push(&g_tokens, TOK_PUNCT, i);
        g_tokens.stats.punct++;
        g_tokens.stats.total++;
        i++;
    }
    g_tokens.start[g_tokens.span_count] = (U32)len;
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
