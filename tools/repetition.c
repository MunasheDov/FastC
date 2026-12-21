#include "base.h"
#include "os.h"

/* Native verified C token clone scanner and advisory checker. */

enum {
    REP_MIN = 36,
    REP_BUCKET = 160,
    REP_MAX_PAIRS = 1500000,
    REP_MAX_STEPS = 16000000,
    REP_MAX_WARNINGS = 20,
    REP_PATH_CAP = 1024,
    REP_SHAPE_TABLE_BITS = 20,
    REP_SHAPE_TABLE = 1 << REP_SHAPE_TABLE_BITS,
    REP_MAX_BINDINGS = 2048,
    REP_END_CAP = 131072,
    REP_MAX_NAMES = 512,
    REP_NAME_CAP = 256,
};

typedef struct {
    u32 off;
    u32 len;
    u32 line;
    u8 is_id;
} RepTok;

typedef struct {
    char path[REP_PATH_CAP];
    u8 *data;
    usize data_len;
    RepTok *toks;
    usize ntoks, cap_toks;
    u32 *wins;
    usize nwins, cap_wins;
    u8 *covered;
    i32 best_n;
    b32 best_exact;
    i32 loc_peer;
    u32 loc_line;
    u32 loc_other;
    u8 loc_kind;
    b32 partial;
} RepSource;

typedef struct {
    RepSource *items;
    usize count, cap;
} RepList;

typedef struct {
    i32 src_idx;
    u32 start;
    i32 next;
} RepEntry;

typedef struct {
    u64 hash;
    i32 rep_src;
    u32 rep_start;
    i32 first;
    i32 last;
    u32 count;
    b32 saturated;
    i32 next_group;
} RepShapeGroup;

typedef struct {
    u32 a;
    u32 b;
    i32 delta;
    u32 end;
    u8 used;
} RepEnd;

typedef struct {
    RepTok *a;
    RepTok *b;
    u32 pos;
} RepBinding;

typedef struct {
    RepBinding *fwd;
    RepBinding *rev;
} RepVerifyWork;

enum { REP_KIND_NONE = 0, REP_KIND_EXACT = 1, REP_KIND_RENAMED = 2 };

static const char *const REP_KEYWORDS[] = {
    "auto", "break", "case", "char", "const", "continue", "default", "do",
    "double", "else", "enum", "extern", "float", "for", "goto", "if", "inline",
    "int", "long", "register", "restrict", "return", "short", "signed", "sizeof",
    "static", "struct", "switch", "typedef", "union", "unsigned", "void",
    "volatile", "while", "_Alignas", "_Alignof", "_Atomic", "_Bool", "_Complex",
    "_Generic", "_Imaginary", "_Noreturn", "_Static_assert", "_Thread_local",
    "alignas", "alignof", "bool", "constexpr", "false", "nullptr", "static_assert",
    "thread_local", "true", "typeof", "typeof_unqual",
};

static const char *const REP_OPERATIONS[] = {
    "if", "while", "for", "switch", "return", "break", "continue",
    "++", "--", "=", "+=", "-=", "*=", "/=", "%=", "|=", "^=", "&=", "<<=", ">>=",
};

static const char *const REP_SKIP_DIRS[] = {
    "vendor", "vendors", "vendored", "third_party", "third-party", "thirdparty",
    "external", "deps", "node_modules", "build", "bin", "dist", "out", "generated",
    "gen", "cmakefiles",
};

static void *vec_grow(void *data, usize *cap, usize need, usize elem) {
    if (need <= *cap) return data;
    usize next = *cap ? *cap : 16u;
    while (next < need) next *= 2u;
    void *grown = os_mem_realloc(data, next * elem);
    if (grown) *cap = next;
    return grown;
}

static b32 bytes_eq(const u8 *a, usize alen, const u8 *b, usize blen) {
    return alen == blen && MemoryMatch(a, b, alen);
}

static b32 tok_bytes_eq(const RepSource *a, const RepTok *ta, const RepSource *b, const RepTok *tb) {
    return bytes_eq(a->data + ta->off, (usize)ta->len, b->data + tb->off, (usize)tb->len);
}

static b32 tok_eq_lit(const RepSource *s, const RepTok *t, const char *lit) {
    usize len = (usize)cstr_len(lit);
    return (usize)t->len == len && MemoryMatch(s->data + t->off, lit, len);
}

static b32 tok_is_keyword(const RepSource *s, const RepTok *t) {
    for (usize i = 0; i < ArrayCount(REP_KEYWORDS); i++) {
        if (tok_eq_lit(s, t, REP_KEYWORDS[i])) return 1;
    }
    return 0;
}

static b32 tok_is_operation(const RepSource *s, const RepTok *t) {
    if (t->is_id) return 0;
    for (usize i = 0; i < ArrayCount(REP_OPERATIONS); i++) {
        if (tok_eq_lit(s, t, REP_OPERATIONS[i])) return 1;
    }
    return 0;
}

static u64 hash_bytes(u64 h, const u8 *data, usize len) {
    for (usize i = 0; i < len; i++) {
        h ^= data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static u64 tok_shape_hash(const RepSource *s, const RepTok *t) {
    if (t->is_id) return 0x9e3779b97f4a7c15ULL;
    return hash_bytes(1469598103934665603ULL, s->data + t->off, (usize)t->len);
}

static b32 tok_shape_eq(const RepSource *a, const RepTok *ta, const RepSource *b, const RepTok *tb) {
    if (ta->is_id != tb->is_id) return 0;
    if (ta->is_id) return 1;
    return tok_bytes_eq(a, ta, b, tb);
}

static u64 window_hash(const RepSource *s, u32 start) {
    u64 h = 1469598103934665603ULL;
    for (u32 k = 0; k < REP_MIN; k++) {
        u64 sh = tok_shape_hash(s, &s->toks[start + k]);
        h = hash_bytes(h, (const u8 *)&sh, sizeof(sh));
    }
    return h;
}

static u64 pattern_hash(const RepSource *s, u32 start, u32 *window_offsets, u32 *id_count) {
    u64 h = 1469598103934665603ULL;
    *id_count = 0;
    for (u32 k = 0; k < REP_MIN; k++) {
        const RepTok *t = &s->toks[start + k];
        if (!t->is_id) {
            u64 sh = tok_shape_hash(s, t);
            h = hash_bytes(h, (const u8 *)&sh, sizeof(sh));
            continue;
        }
        u32 found = 0xffffffffu;
        for (u32 i = 0; i < *id_count; i++) {
            const RepTok *prev = &s->toks[start + window_offsets[i]];
            if (tok_bytes_eq(s, prev, s, t)) {
                found = i;
                break;
            }
        }
        u32 code;
        if (found == 0xffffffffu && *id_count < REP_MIN) {
            window_offsets[*id_count] = k;
            code = *id_count;
            (*id_count)++;
        } else if (found != 0xffffffffu) {
            code = found;
        } else {
            code = *id_count;
        }
        h = hash_bytes(h, (const u8 *)&code, sizeof(code));
    }
    return h;
}

static void source_free(RepSource *s) {
    os_mem_free(s->data);
    os_mem_free(s->toks);
    os_mem_free(s->wins);
    os_mem_free(s->covered);
    MemoryZeroStruct(s);
    s->loc_peer = -1;
}

static b32 source_add_tok(RepSource *s, u32 off, u32 len, u32 line, b32 is_id) {
    RepTok *grown = (RepTok *)vec_grow(s->toks, &s->cap_toks, s->ntoks + 1u, sizeof(RepTok));
    if (!grown) return 0;
    s->toks = grown;
    s->toks[s->ntoks].off = off;
    s->toks[s->ntoks].len = len;
    s->toks[s->ntoks].line = line;
    s->toks[s->ntoks].is_id = is_id ? 1 : 0;
    s->ntoks++;
    return 1;
}

static b32 source_add_window(RepSource *s, u32 start) {
    u32 *grown = (u32 *)vec_grow(s->wins, &s->cap_wins, s->nwins + 1u, sizeof(u32));
    if (!grown) return 0;
    s->wins = grown;
    s->wins[s->nwins++] = start;
    return 1;
}

static b32 is_ident_start(u8 c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static b32 is_ident_char(u8 c) {
    return is_ident_start(c) || (c >= '0' && c <= '9');
}

static b32 is_space_char(u8 c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static b32 tokenize_source(RepSource *s) {
    const u8 *d = s->data;
    usize n = s->data_len;
    usize i = 0;
    u32 line = 1;
    while (i < n) {
        u8 c = d[i];
        if (is_space_char(c)) {
            if (c == '\n') line++;
            i++;
            continue;
        }
        if (c == '/' && i + 1u < n && d[i + 1u] == '/') {
            i += 2u;
            while (i < n && d[i] != '\n') i++;
            continue;
        }
        if (c == '/' && i + 1u < n && d[i + 1u] == '*') {
            i += 2u;
            while (i < n) {
                if (d[i] == '\n') line++;
                if (d[i] == '*' && i + 1u < n && d[i + 1u] == '/') {
                    i += 2u;
                    break;
                }
                i++;
            }
            continue;
        }
        if (c == '\\' && i + 1u < n && (d[i + 1u] == '\n' ||
            (d[i + 1u] == '\r' && i + 2u < n && d[i + 2u] == '\n'))) {
            if (d[i + 1u] == '\n') i += 2u;
            else i += 3u;
            line++;
            continue;
        }
        usize tok_start = i;
        u32 tok_line = line;
        usize prefix = 0;
        if (c == 'u' && i + 2u < n && d[i + 1u] == '8' && (d[i + 2u] == '"' || d[i + 2u] == '\'')) prefix = 2u;
        else if ((c == 'L' || c == 'u' || c == 'U') && i + 1u < n &&
                 (d[i + 1u] == '"' || d[i + 1u] == '\'')) prefix = 1u;
        if (prefix > 0u || c == '"' || c == '\'') {
            usize qpos = i + prefix;
            u8 quote = d[qpos];
            i = qpos + 1u;
            while (i < n) {
                if (d[i] == '\\' && i + 1u < n) {
                    if (d[i + 1u] == '\n') line++;
                    i += 2u;
                    continue;
                }
                if (d[i] == quote) {
                    i++;
                    break;
                }
                if (d[i] == '\n') break;
                i++;
            }
            if (!source_add_tok(s, (u32)tok_start, (u32)(i - tok_start), tok_line, 0)) return 0;
            continue;
        }
        if ((c >= '0' && c <= '9') || (c == '.' && i + 1u < n && d[i + 1u] >= '0' && d[i + 1u] <= '9')) {
            i++;
            if (c == '.') i = tok_start + 2u;
            while (i < n) {
                u8 ch = d[i];
                if ((ch == 'e' || ch == 'E' || ch == 'p' || ch == 'P') && i + 1u < n &&
                    (d[i + 1u] == '+' || d[i + 1u] == '-')) {
                    i += 2u;
                } else if (is_ident_char(ch) || ch == '.') {
                    i++;
                } else {
                    break;
                }
            }
            if (!source_add_tok(s, (u32)tok_start, (u32)(i - tok_start), tok_line, 0)) return 0;
            continue;
        }
        if (is_ident_start(c)) {
            i++;
            while (i < n && is_ident_char(d[i])) i++;
            RepTok tmp = { (u32)tok_start, (u32)(i - tok_start), tok_line, 1 };
            b32 keyword = tok_is_keyword(s, &tmp);
            if (!source_add_tok(s, tmp.off, tmp.len, tmp.line, keyword ? 0 : 1)) return 0;
            continue;
        }
        static const char *const ops3[] = { ">>=", "<<=", "..." };
        static const char *const ops2[] = {
            "->", "++", "--", "<<", ">>", "&&", "||", "+=", "-=", "*=", "/=", "%=",
            "|=", "^=", "&=", "==", "!=", "<=", ">=", "##",
        };
        usize op_len = 1u;
        for (usize k = 0; k < ArrayCount(ops3); k++) {
            usize l = (usize)cstr_len(ops3[k]);
            if (i + l <= n && MemoryMatch(d + i, ops3[k], l)) {
                op_len = l;
                break;
            }
        }
        if (op_len == 1u) {
            for (usize k = 0; k < ArrayCount(ops2); k++) {
                usize l = (usize)cstr_len(ops2[k]);
                if (i + l <= n && MemoryMatch(d + i, ops2[k], l)) {
                    op_len = l;
                    break;
                }
            }
        }
        i += op_len;
        if (!source_add_tok(s, (u32)tok_start, (u32)op_len, tok_line, 0)) return 0;
    }
    i32 last_op = -(i32)REP_MIN;
    for (usize e = 0; e < s->ntoks; e++) {
        if (tok_is_operation(s, &s->toks[e])) last_op = (i32)e;
        if (e >= REP_MIN - 1u && (i32)e - last_op < REP_MIN) {
            if (!source_add_window(s, (u32)(e - REP_MIN + 1u))) return 0;
        }
    }
    usize cover = s->ntoks ? s->ntoks : 1u;
    s->covered = (u8 *)os_mem_alloc(cover);
    if (!s->covered) return 0;
    MemoryZero(s->covered, cover);
    return 1;
}

static b32 eligible_path(const char *path) {
    for (const char *p = path; *p; p++) {
        if (*p == '\t' || *p == '\r' || *p == '\n') return 0;
    }
    usize len = (usize)cstr_len(path);
    if (len == 0u || len >= REP_PATH_CAP) return 0;
    char lower[REP_PATH_CAP];
    for (usize i = 0; i <= len; i++) {
        char c = path[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        lower[i] = c;
    }
    const char *name = path;
    for (usize i = 0; i < len; i++) {
        if (path[i] == '/') name = path + i + 1u;
    }
    usize nlen = (usize)cstr_len(name);
    if (nlen < 2u || nlen >= REP_NAME_CAP) return 0;
    char lname[REP_NAME_CAP];
    for (usize i = 0; i <= nlen; i++) {
        char c = name[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        lname[i] = c;
    }
    if (!(s8_ends_with(s8_from_cstr(lname), s8_lit(".c")) ||
          s8_ends_with(s8_from_cstr(lname), s8_lit(".h")))) return 0;
    char stem[REP_NAME_CAP];
    usize stem_len = nlen - 2u;
    MemoryCopy(stem, lname, stem_len);
    stem[stem_len] = '\0';
    static const char *const bad_suffix[] = {
        "_generated", "-generated", ".generated", "_gen", "-gen", ".gen", ".pb", ".tab",
    };
    for (usize i = 0; i < ArrayCount(bad_suffix); i++) {
        if (s8_ends_with(s8_from_cstr(stem), s8_from_cstr(bad_suffix[i]))) return 0;
    }
    usize dir_end = (usize)(name - path);
    usize pos = 0;
    while (pos < dir_end) {
        usize start = pos;
        while (pos < dir_end && path[pos] != '/') pos++;
        usize dlen = pos - start;
        if (dlen >= REP_NAME_CAP) return 0;
        char dir[REP_NAME_CAP];
        for (usize i = 0; i < dlen; i++) {
            char c = path[start + i];
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
            dir[i] = c;
        }
        dir[dlen] = '\0';
        if (dir[0] == '.' || s8_starts_with(s8_from_cstr(dir), s8_lit("cmake-build-")) ||
            s8_starts_with(s8_from_cstr(dir), s8_lit("build-"))) return 0;
        for (usize i = 0; i < ArrayCount(REP_SKIP_DIRS); i++) {
            if (cstr_eq(dir, REP_SKIP_DIRS[i])) return 0;
        }
        pos++;
    }
    return 1;
}

static b32 generated_header(const u8 *data, usize len) {
    u8 lower[512];
    usize n = len < sizeof(lower) ? len : sizeof(lower);
    for (usize i = 0; i < n; i++) {
        u8 c = data[i];
        if (c >= 'A' && c <= 'Z') c = (u8)(c - 'A' + 'a');
        lower[i] = c;
    }
    static const char *const phrases[] = {
        "auto-generated", "auto generated", "autogenerated",
        "generated by", "generated file", "do not edit",
    };
    for (usize k = 0; k < ArrayCount(phrases); k++) {
        usize plen = (usize)cstr_len(phrases[k]);
        if (plen > n) continue;
        for (usize i = 0; i + plen <= n; i++) {
            if (!MemoryMatch(lower + i, phrases[k], plen)) continue;
            if (i > 0u && is_ident_char(lower[i - 1u])) continue;
            if (i + plen < n && is_ident_char(lower[i + plen])) continue;
            return 1;
        }
    }
    return 0;
}

static b32 path_less(const char *a, const char *b) {
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (u8)*a < (u8)*b;
}

static void list_add(RepList *list, RepSource *src) {
    RepSource *grown = (RepSource *)vec_grow(list->items, &list->cap, list->count + 1u, sizeof(RepSource));
    if (!grown) return;
    list->items = grown;
    list->items[list->count++] = *src;
    MemoryZeroStruct(src);
    src->loc_peer = -1;
}

static void list_sort(RepList *list) {
    for (usize i = 1; i < list->count; i++) {
        RepSource key = list->items[i];
        usize j = i;
        while (j > 0u && path_less(key.path, list->items[j - 1u].path)) {
            list->items[j] = list->items[j - 1u];
            j--;
        }
        list->items[j] = key;
    }
}

static b32 add_source_file(RepList *list, const char *root, const char *rel) {
    char full[REP_PATH_CAP];
    if (cstr_fmt(full, sizeof(full), "%s/%s", root, rel) >= sizeof(full)) return 1;
    usize len = 0;
    u8 *data = os_file_read_alloc(full, 64u * 1024u * 1024u, &len);
    if (!data) return 1;
    if (generated_header(data, len)) {
        os_mem_free(data);
        return 1;
    }
    RepSource src;
    MemoryZeroStruct(&src);
    src.loc_peer = -1;
    s8_copy_z(s8_from_cstr(rel), src.path, sizeof(src.path));
    src.data = data;
    src.data_len = len;
    if (!tokenize_source(&src)) {
        source_free(&src);
        return 0;
    }
    list_add(list, &src);
    return 1;
}

static void sort_names(char *names, usize count) {
    for (usize i = 1; i < count; i++) {
        char key[REP_NAME_CAP];
        MemoryCopy(key, names + i * REP_NAME_CAP, REP_NAME_CAP);
        usize j = i;
        while (j > 0u && path_less(key, names + (j - 1u) * REP_NAME_CAP)) {
            MemoryCopy(names + j * REP_NAME_CAP, names + (j - 1u) * REP_NAME_CAP, REP_NAME_CAP);
            j--;
        }
        MemoryCopy(names + j * REP_NAME_CAP, key, REP_NAME_CAP);
    }
}

static b32 collect_sources(const char *root, RepList *list) {
    char *stack = (char *)os_mem_alloc((usize)1024 * REP_PATH_CAP);
    char *names = (char *)os_mem_alloc((usize)REP_MAX_NAMES * REP_NAME_CAP);
    if (!stack || !names) {
        os_mem_free(stack);
        os_mem_free(names);
        return 0;
    }
    usize depth = 1;
    stack[0] = '\0';
    b32 ok = 1;
    while (depth > 0u && ok) {
        depth--;
        char current[REP_PATH_CAP];
        s8_copy_z(s8_from_cstr(stack + depth * REP_PATH_CAP), current, sizeof(current));
        char dir_path[REP_PATH_CAP];
        if (current[0]) cstr_fmt(dir_path, sizeof(dir_path), "%s/%s", root, current);
        else cstr_fmt(dir_path, sizeof(dir_path), "%s", root);
        OsDir *dir = os_dir_open(dir_path);
        if (!dir) continue;
        usize name_count = 0;
        char name[REP_NAME_CAP];
        OsStat st;
        while (os_dir_next_stat(dir, name, sizeof(name), &st) && name_count < REP_MAX_NAMES) {
            if (cstr_eq(name, ".") || cstr_eq(name, "..")) continue;
            s8_copy_z(s8_from_cstr(name), names + name_count * REP_NAME_CAP, REP_NAME_CAP);
            name_count++;
        }
        os_dir_close(dir);
        sort_names(names, name_count);
        for (usize i = 0; i < name_count && ok; i++) {
            const char *entry_name = names + i * REP_NAME_CAP;
            char rel[REP_PATH_CAP];
            if (current[0]) cstr_fmt(rel, sizeof(rel), "%s/%s", current, entry_name);
            else cstr_fmt(rel, sizeof(rel), "%s", entry_name);
            char full[REP_PATH_CAP];
            if (cstr_fmt(full, sizeof(full), "%s/%s", root, rel) >= sizeof(full)) continue;
            OsStat lst;
            if (!os_lstat(full, &lst) || lst.is_symlink) continue;
            if (lst.is_dir) {
                char probe[REP_PATH_CAP];
                cstr_fmt(probe, sizeof(probe), "%s/x.c", rel);
                if (!eligible_path(probe)) continue;
                if (depth >= 1024u) {
                    ok = 0;
                    break;
                }
                s8_copy_z(s8_from_cstr(rel), stack + depth * REP_PATH_CAP, REP_PATH_CAP);
                depth++;
            } else if (eligible_path(rel)) {
                if (!add_source_file(list, root, rel)) ok = 0;
            }
        }
    }
    os_mem_free(names);
    os_mem_free(stack);
    list_sort(list);
    return ok;
}

static void mark_all_partial(RepList *files) {
    for (usize i = 0; i < files->count; i++) files->items[i].partial = 1;
}

static void source_record(RepSource *self, u32 i, RepSource *peer, i32 peer_idx,
                          u32 j, u32 n, b32 exact) {
    for (u32 k = 0; k < n && i + k < self->ntoks; k++) self->covered[i + k] = 1u;
    if ((i32)n > self->best_n || ((i32)n == self->best_n && exact && !self->best_exact)) {
        self->best_n = (i32)n;
        self->best_exact = exact;
        self->loc_peer = peer_idx;
        self->loc_line = self->toks[i].line;
        self->loc_other = peer->toks[j].line;
        self->loc_kind = exact ? REP_KIND_EXACT : REP_KIND_RENAMED;
    }
}

static void verify_run(const RepSource *a, u32 i, const RepSource *b, u32 j, u32 limit,
                       RepVerifyWork *work, u32 *out_n, b32 *out_exact, u32 *out_advance) {
    u32 fwd_count = 0, rev_count = 0;
    b32 exact = 1;
    for (u32 k = 0; k < limit; k++) {
        const RepTok *ta = &a->toks[i + k];
        const RepTok *tb = &b->toks[j + k];
        if (!tok_shape_eq(a, ta, b, tb)) {
            *out_n = k;
            *out_exact = exact;
            *out_advance = k;
            return;
        }
        if (ta->is_id) {
            b32 fwd_found = 0;
            b32 rev_found = 0;
            for (u32 z = 0; z < fwd_count; z++) {
                if (!tok_bytes_eq(a, work->fwd[z].a, a, ta)) continue;
                if (!tok_bytes_eq(b, work->fwd[z].b, b, tb)) {
                    *out_n = k;
                    *out_exact = exact;
                    *out_advance = work->fwd[z].pos + 1u;
                    return;
                }
                fwd_found = 1;
                break;
            }
            for (u32 z = 0; z < rev_count; z++) {
                if (!tok_bytes_eq(b, work->rev[z].b, b, tb)) continue;
                if (!tok_bytes_eq(a, work->rev[z].a, a, ta)) {
                    *out_n = k;
                    *out_exact = exact;
                    *out_advance = work->rev[z].pos + 1u;
                    return;
                }
                rev_found = 1;
                break;
            }
            if (!fwd_found && fwd_count < REP_MAX_BINDINGS) {
                work->fwd[fwd_count].a = (RepTok *)ta;
                work->fwd[fwd_count].b = (RepTok *)tb;
                work->fwd[fwd_count].pos = k;
                fwd_count++;
            }
            if (!rev_found && rev_count < REP_MAX_BINDINGS) {
                work->rev[rev_count].a = (RepTok *)ta;
                work->rev[rev_count].b = (RepTok *)tb;
                work->rev[rev_count].pos = k;
                rev_count++;
            }
            if (!tok_bytes_eq(a, ta, b, tb)) exact = 0;
        }
    }
    *out_n = limit;
    *out_exact = exact;
    *out_advance = limit;
}

typedef void (*RepNotify)(void *ctx, i32 a_idx, u32 i, i32 b_idx, u32 j, u32 n, b32 exact);

static b32 shapes_equal(const RepSource *a, u32 i, const RepSource *b, u32 j) {
    for (u32 k = 0; k < REP_MIN; k++) {
        if (!tok_shape_eq(a, &a->toks[i + k], b, &b->toks[j + k])) return 0;
    }
    return 1;
}

static u32 end_hash(u32 a, u32 b, i32 delta) {
    u64 h = ((u64)a << 32) ^ (u64)b ^ ((u64)(u32)delta << 13);
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    return (u32)h;
}

static b32 detect_clones(RepList *files, RepNotify notify, void *ctx) {
    i32 *heads = (i32 *)os_mem_alloc(sizeof(i32) * REP_SHAPE_TABLE);
    RepVerifyWork *work = (RepVerifyWork *)os_mem_alloc(sizeof(RepVerifyWork));
    RepEnd *ends = (RepEnd *)os_mem_alloc(sizeof(RepEnd) * REP_END_CAP);
    RepBinding *fwd = (RepBinding *)os_mem_alloc(sizeof(RepBinding) * REP_MAX_BINDINGS);
    RepBinding *rev = (RepBinding *)os_mem_alloc(sizeof(RepBinding) * REP_MAX_BINDINGS);
    RepShapeGroup *groups = NULL;
    usize group_count = 0, group_cap = 0;
    RepEntry *entries = NULL;
    usize entry_count = 0, entry_cap = 0;
    if (!heads || !work || !ends || !fwd || !rev) {
        os_mem_free(heads);
        os_mem_free(work);
        os_mem_free(ends);
        os_mem_free(fwd);
        os_mem_free(rev);
        return 0;
    }
    for (usize i = 0; i < REP_SHAPE_TABLE; i++) heads[i] = -1;
    MemoryZero(ends, sizeof(RepEnd) * REP_END_CAP);
    work->fwd = fwd;
    work->rev = rev;
    i64 pairs = REP_MAX_PAIRS;
    i64 steps = REP_MAX_STEPS;
    for (usize a_idx = 0; a_idx < files->count; a_idx++) {
        RepSource *a = &files->items[a_idx];
        for (usize wi = 0; wi < a->nwins; wi++) {
            u32 i = a->wins[wi];
            u64 h = window_hash(a, i);
            i32 slot = (i32)(h & (REP_SHAPE_TABLE - 1u));
            i32 group_idx = -1;
            for (i32 gi = heads[slot]; gi >= 0; gi = groups[gi].next_group) {
                RepShapeGroup *g = &groups[gi];
                if (g->hash != h) continue;
                if (!shapes_equal(a, i, &files->items[g->rep_src], g->rep_start)) continue;
                group_idx = gi;
                break;
            }
            if (group_idx < 0) {
                RepShapeGroup *grown = (RepShapeGroup *)vec_grow(groups, &group_cap,
                                                                 group_count + 1u, sizeof(RepShapeGroup));
                if (!grown) {
                    mark_all_partial(files);
                    goto done;
                }
                groups = grown;
                group_idx = (i32)group_count++;
                RepShapeGroup *g = &groups[group_idx];
                g->hash = h;
                g->rep_src = (i32)a_idx;
                g->rep_start = i;
                g->first = -1;
                g->last = -1;
                g->count = 0;
                g->saturated = 0;
                g->next_group = heads[slot];
                heads[slot] = group_idx;
            }
            RepShapeGroup *group = &groups[group_idx];
            if (group->count >= REP_BUCKET) {
                if (!group->saturated) {
                    for (i32 ei = group->first; ei >= 0; ei = entries[ei].next) {
                        files->items[entries[ei].src_idx].partial = 1;
                    }
                    group->saturated = 1;
                }
                a->partial = 1;
                continue;
            }
            for (i32 ei = group->first; ei >= 0; ei = entries[ei].next) {
                i32 b_idx = entries[ei].src_idx;
                u32 j = entries[ei].start;
                if ((i32)a_idx == b_idx && (i32)i - (i32)j < REP_MIN) continue;
                i32 delta = (i32)i - (i32)j;
                u32 eh = end_hash((u32)a_idx, (u32)b_idx, delta) & (REP_END_CAP - 1u);
                RepEnd *found = NULL;
                for (u32 probes = 0; probes < REP_END_CAP; probes++) {
                    RepEnd *e = &ends[eh];
                    if (!e->used) break;
                    if (e->a == (u32)a_idx && e->b == (u32)b_idx && e->delta == delta) {
                        found = e;
                        break;
                    }
                    eh = (eh + 1u) & (REP_END_CAP - 1u);
                }
                if (found && found->end > i) continue;
                if (pairs <= 0 || steps <= 0) {
                    mark_all_partial(files);
                    goto done;
                }
                RepSource *b = &files->items[b_idx];
                u32 limit = (u32)(a->ntoks - i);
                u32 blim = (u32)(b->ntoks - j);
                if (blim < limit) limit = blim;
                if ((i32)a_idx == b_idx && (u32)delta < limit) limit = (u32)delta;
                u32 verify_limit = limit;
                if ((i64)verify_limit > steps) verify_limit = (u32)steps;
                u32 n = 0, advance = 0;
                b32 exact = 0;
                verify_run(a, i, b, j, verify_limit, work, &n, &exact, &advance);
                if ((i64)n == steps && n < limit) {
                    a->partial = 1;
                    b->partial = 1;
                }
                pairs--;
                steps -= (i64)n + 1;
                if (n >= REP_MIN) {
                    u32 end_value = ((i32)a_idx != b_idx || n < (u32)delta) ? i + advance : i + 1u;
                    u32 eslot = end_hash((u32)a_idx, (u32)b_idx, delta) & (REP_END_CAP - 1u);
                    for (u32 probes = 0; probes < REP_END_CAP; probes++) {
                        RepEnd *e = &ends[eslot];
                        if (!e->used || (e->a == (u32)a_idx && e->b == (u32)b_idx && e->delta == delta)) {
                            e->used = 1;
                            e->a = (u32)a_idx;
                            e->b = (u32)b_idx;
                            e->delta = delta;
                            e->end = end_value;
                            break;
                        }
                        eslot = (eslot + 1u) & (REP_END_CAP - 1u);
                    }
                    source_record(a, i, b, b_idx, j, n, exact);
                    source_record(b, j, a, (i32)a_idx, i, n, exact);
                    if (notify) {
                        notify(ctx, (i32)a_idx, i, b_idx, j, n, exact);
                        notify(ctx, b_idx, j, (i32)a_idx, i, n, exact);
                    }
                }
            }
            RepEntry *grown_entries = (RepEntry *)vec_grow(entries, &entry_cap,
                                                           entry_count + 1u, sizeof(RepEntry));
            if (!grown_entries) {
                mark_all_partial(files);
                goto done;
            }
            entries = grown_entries;
            i32 new_idx = (i32)entry_count++;
            entries[new_idx].src_idx = (i32)a_idx;
            entries[new_idx].start = i;
            entries[new_idx].next = -1;
            if (group->last >= 0) entries[group->last].next = new_idx;
            else group->first = new_idx;
            group->last = new_idx;
            group->count++;
        }
    }
done:
    os_mem_free(heads);
    os_mem_free(groups);
    os_mem_free(entries);
    os_mem_free(ends);
    os_mem_free(fwd);
    os_mem_free(rev);
    os_mem_free(work);
    return 1;
}

static void free_list(RepList *list) {
    for (usize i = 0; i < list->count; i++) source_free(&list->items[i]);
    os_mem_free(list->items);
    MemoryZeroStruct(list);
}

static const char *kind_name(u8 kind) {
    if (kind == REP_KIND_EXACT) return "exact";
    if (kind == REP_KIND_RENAMED) return "renamed";
    return "none";
}

static i32 repetition_scan(const char *root) {
    RepList files;
    MemoryZeroStruct(&files);
    if (!collect_sources(root, &files) || !detect_clones(&files, NULL, NULL)) {
        free_list(&files);
        os_stderr_fmt("ERR repetition scan failed\n");
        return 1;
    }
    usize cap = 64u * 1024u;
    for (usize i = 0; i < files.count; i++) cap += files.items[i].ntoks * 4u + 128u;
    char *report = (char *)os_mem_alloc(cap);
    if (!report) {
        free_list(&files);
        return 1;
    }
    usize used = 0;
    for (usize i = 0; i < files.count; i++) {
        RepSource *s = &files.items[i];
        usize covered = 0;
        for (usize k = 0; k < s->ntoks; k++) covered += s->covered[k] ? 1u : 0u;
        char peer[REP_PATH_CAP] = "-";
        u32 line = 0, other = 0;
        if (s->loc_peer >= 0 && (usize)s->loc_peer < files.count) {
            s8_copy_z(s8_from_cstr(files.items[s->loc_peer].path), peer, sizeof(peer));
            line = s->loc_line;
            other = s->loc_other;
        }
        const char *kind = s->partial ? "partial" : kind_name(s->loc_kind);
        used += cstr_fmt(report + used, cap - used, "%s\t%u\t%u\t%s\t%u\t%u\t%s\n",
                         s->path, (u32)s->ntoks, (u32)covered, peer, line, other, kind);
    }
    char tmp[REP_PATH_CAP], dst[REP_PATH_CAP];
    cstr_fmt(tmp, sizeof(tmp), "%s/.fastc-repetition.tsv.tmp", root);
    cstr_fmt(dst, sizeof(dst), "%s/.fastc-repetition.tsv", root);
    b32 ok = os_file_write_all(tmp, report, used) && os_file_rename(tmp, dst);
    os_mem_free(report);
    usize partial = 0;
    for (usize i = 0; i < files.count; i++) partial += files.items[i].partial ? 1u : 0u;
    os_stdout_fmt("%u files, %u partial\n", (u32)files.count, (u32)partial);
    free_list(&files);
    return ok ? 0 : 1;
}

typedef struct {
    u64 key;
    i32 count;
} RepCounter;

typedef struct {
    RepCounter *items;
    usize count, cap;
} RepCounterMap;

static i32 counter_get(const RepCounterMap *map, u64 key) {
    for (usize i = 0; i < map->count; i++) {
        if (map->items[i].key == key) return map->items[i].count;
    }
    return 0;
}

static void counter_add(RepCounterMap *map, u64 key, i32 delta) {
    for (usize i = 0; i < map->count; i++) {
        if (map->items[i].key == key) {
            map->items[i].count += delta;
            return;
        }
    }
    if (delta == 0) return;
    RepCounter *grown = (RepCounter *)vec_grow(map->items, &map->cap, map->count + 1u, sizeof(RepCounter));
    if (!grown) return;
    map->items = grown;
    map->items[map->count].key = key;
    map->items[map->count].count = delta;
    map->count++;
}

typedef struct {
    u32 *lines;
    usize count, cap;
} RepLineList;

static b32 line_list_has(const RepLineList *list, u32 line) {
    for (usize i = 0; i < list->count; i++) {
        if (list->lines[i] == line) return 1;
    }
    return 0;
}

static void line_list_add(RepLineList *list, u32 line) {
    if (line_list_has(list, line)) return;
    u32 *grown = (u32 *)vec_grow(list->lines, &list->cap, list->count + 1u, sizeof(u32));
    if (!grown) return;
    list->lines = grown;
    list->lines[list->count++] = line;
}

typedef struct {
    RepList *files;
    RepLineList *added;
    RepCounterMap *delta;
    u32 *window_offsets;
    u32 path_count;
    struct RepWarning *warnings;
    usize warning_count, warning_cap;
} RepCheckCtx;

typedef struct RepWarning {
    i32 path_idx;
    u32 line;
    u32 n;
    i32 peer_idx;
    u32 other_line;
    b32 exact;
} RepWarning;

static void check_advise(void *vctx, i32 a_idx, u32 i, i32 b_idx, u32 j, u32 n, b32 exact) {
    RepCheckCtx *ctx = (RepCheckCtx *)vctx;
    if (a_idx < 0 || (u32)a_idx >= ctx->path_count) return;
    RepSource *a = &ctx->files->items[a_idx];
    RepSource *b = &ctx->files->items[b_idx];
    RepLineList *lines = &ctx->added[a_idx];
    if (lines->count == 0u) return;
    for (u32 k = i; k + REP_MIN <= i + n; k++) {
        u32 idc = 0;
        u64 ph = pattern_hash(a, k, ctx->window_offsets, &idc);
        if (counter_get(ctx->delta, ph) <= 0) continue;
        for (u32 t = k; t < k + REP_MIN; t++) {
            u32 line = a->toks[t].line;
            if (!line_list_has(lines, line)) continue;
            i32 existing = -1;
            for (usize wi = 0; wi < ctx->warning_count; wi++) {
                if (ctx->warnings[wi].path_idx == a_idx && ctx->warnings[wi].line == line) {
                    existing = (i32)wi;
                    break;
                }
            }
            if (existing < 0 || n > ctx->warnings[existing].n) {
                if (existing < 0) {
                    RepWarning *grown = (RepWarning *)vec_grow(ctx->warnings, &ctx->warning_cap,
                                                                ctx->warning_count + 1u, sizeof(RepWarning));
                    if (!grown) return;
                    ctx->warnings = grown;
                    existing = (i32)ctx->warning_count++;
                    ctx->warnings[existing].path_idx = a_idx;
                    ctx->warnings[existing].line = line;
                }
                ctx->warnings[existing].n = n;
                ctx->warnings[existing].peer_idx = b_idx;
                ctx->warnings[existing].other_line = b->toks[j + (t - i)].line;
                ctx->warnings[existing].exact = exact;
            }
            return;
        }
    }
}

static i32 warning_compare(const RepWarning *a, const RepWarning *b, const RepList *files) {
    i32 pc = 0;
    const char *pa = files->items[a->path_idx].path;
    const char *pb = files->items[b->path_idx].path;
    while (*pa && *pa == *pb) {
        pa++;
        pb++;
    }
    pc = (u8)*pa < (u8)*pb ? -1 : ((u8)*pa > (u8)*pb ? 1 : 0);
    if (pc != 0) return pc;
    return a->line < b->line ? -1 : (a->line > b->line ? 1 : 0);
}

static i32 repetition_check(const char *root, const char *base) {
    char ref_arg[REP_PATH_CAP];
    cstr_fmt(ref_arg, sizeof(ref_arg), "%s^{commit}", base);
    const char *rev_argv[] = { "git", "rev-parse", "--verify", "--end-of-options", ref_arg, NULL };
    char *base_out = NULL;
    usize base_len = 0;
    if (os_exec_git(root, rev_argv, &base_out, &base_len, 4096u, 15000) != 0) {
        os_stderr_fmt("ERR invalid base %s\n", base);
        return 1;
    }
    while (base_len > 0u && (base_out[base_len - 1u] == '\n' || base_out[base_len - 1u] == '\r')) {
        base_out[--base_len] = '\0';
    }
    const char *diff_argv[] = { "git", "diff", "--no-renames", "--name-only", "-z", base_out, "--", ".", NULL };
    const char *new_argv[] = { "git", "ls-files", "--others", "--exclude-standard", "-z", "--", ".", NULL };
    char *diff_out = NULL, *new_out = NULL;
    usize diff_len = 0, new_len = 0;
    if (os_exec_git(root, diff_argv, &diff_out, &diff_len, 4u * 1024u * 1024u, 15000) != 0 ||
        os_exec_git(root, new_argv, &new_out, &new_len, 4u * 1024u * 1024u, 15000) != 0) {
        os_mem_free(base_out);
        os_mem_free(diff_out);
        os_mem_free(new_out);
        os_stderr_fmt("ERR git change query failed\n");
        return 1;
    }
    char **paths = (char **)os_mem_alloc(sizeof(char *) * 4096u);
    u32 path_count = 0;
    usize total = diff_len + new_len;
    char *combined = (char *)os_mem_alloc(total + 2u);
    if (!paths || !combined) {
        os_mem_free(paths);
        os_mem_free(combined);
        os_mem_free(base_out);
        os_mem_free(diff_out);
        os_mem_free(new_out);
        return 1;
    }
    MemoryCopy(combined, diff_out, diff_len);
    MemoryCopy(combined + diff_len, new_out, new_len);
    combined[total] = '\0';
    usize pos = 0;
    while (pos < total && path_count < 4096u) {
        usize start = pos;
        while (pos < total && combined[pos] != '\0') pos++;
        if (pos > start) {
            usize plen = pos - start;
            if (plen < REP_PATH_CAP) {
                char copy[REP_PATH_CAP];
                MemoryCopy(copy, combined + start, plen);
                copy[plen] = '\0';
                if (eligible_path(copy)) {
                    char *heap = (char *)os_mem_alloc(plen + 1u);
                    if (heap) {
                        MemoryCopy(heap, copy, plen + 1u);
                        paths[path_count++] = heap;
                    }
                }
            }
        }
        pos++;
    }
    os_mem_free(combined);
    os_mem_free(diff_out);
    os_mem_free(new_out);
    if (path_count == 0u) {
        os_stdout_fmt("repetition: no C/H changes\n");
        os_mem_free(base_out);
        for (u32 i = 0; i < path_count; i++) os_mem_free(paths[i]);
        os_mem_free(paths);
        return 0;
    }
    for (u32 i = 1; i < path_count; i++) {
        char *key = paths[i];
        u32 j = i;
        while (j > 0u && path_less(key, paths[j - 1u])) {
            paths[j] = paths[j - 1u];
            j--;
        }
        paths[j] = key;
    }
    RepList files;
    MemoryZeroStruct(&files);
    if (!collect_sources(root, &files)) {
        free_list(&files);
        os_mem_free(base_out);
        for (u32 i = 0; i < path_count; i++) os_mem_free(paths[i]);
        os_mem_free(paths);
        return 1;
    }
    RepCounterMap delta;
    MemoryZeroStruct(&delta);
    RepLineList *added = (RepLineList *)os_mem_alloc(sizeof(RepLineList) * files.count);
    u32 *window_offsets = (u32 *)os_mem_alloc(sizeof(u32) * REP_MIN);
    if (!added || !window_offsets) {
        os_mem_free(added);
        os_mem_free(window_offsets);
        os_mem_free(delta.items);
        free_list(&files);
        os_mem_free(base_out);
        for (u32 i = 0; i < path_count; i++) os_mem_free(paths[i]);
        os_mem_free(paths);
        return 1;
    }
    MemoryZero(added, sizeof(RepLineList) * files.count);
    for (u32 pi = 0; pi < path_count; pi++) {
        const char *pth = paths[pi];
        const char *tree_argv[] = { "git", "ls-tree", "-z", base_out, "--", pth, NULL };
        char *tree_out = NULL;
        usize tree_len = 0;
        b32 has_old = 0;
        if (os_exec_git(root, tree_argv, &tree_out, &tree_len, 65536u, 15000) == 0 &&
            tree_len >= 3u && tree_out[0] == '1' && tree_out[1] == '0' && tree_out[2] == '0') {
            has_old = 1;
        }
        if (has_old) {
            char sha[65];
            const char *tab = tree_out ? cstr_find_char(tree_out, '\t') : NULL;
            usize pre = tab ? (usize)(tab - tree_out) : tree_len;
            const char *last_space = NULL;
            for (usize k = 0; k < pre; k++) {
                if (tree_out[k] == ' ') last_space = tree_out + k;
            }
            if (last_space) {
                usize slen = pre - (usize)(last_space - tree_out) - 1u;
                if (slen > 64u) slen = 64u;
                MemoryCopy(sha, last_space + 1u, slen);
                sha[slen] = '\0';
                const char *blob_argv[] = { "git", "cat-file", "blob", sha, NULL };
                char *blob_out = NULL;
                usize blob_len = 0;
                if (os_exec_git(root, blob_argv, &blob_out, &blob_len, 64u * 1024u * 1024u, 15000) == 0) {
                    if (!generated_header((const u8 *)blob_out, blob_len)) {
                        RepSource before;
                        MemoryZeroStruct(&before);
                        before.loc_peer = -1;
                        s8_copy_z(s8_from_cstr(pth), before.path, sizeof(before.path));
                        before.data = (u8 *)blob_out;
                        before.data_len = blob_len;
                        if (tokenize_source(&before)) {
                            for (usize wi = 0; wi < before.nwins; wi++) {
                                u32 idc = 0;
                                u64 ph = pattern_hash(&before, before.wins[wi], window_offsets, &idc);
                                counter_add(&delta, ph, -1);
                            }
                        }
                        source_free(&before);
                    } else {
                        os_mem_free(blob_out);
                    }
                } else {
                    os_mem_free(blob_out);
                }
            }
        } else {
            os_mem_free(tree_out);
        }
        if (has_old && tree_out) os_mem_free(tree_out);
        i32 file_idx = -1;
        for (usize fi = 0; fi < files.count; fi++) {
            if (cstr_eq(files.items[fi].path, pth)) {
                file_idx = (i32)fi;
                break;
            }
        }
        if (file_idx < 0) continue;
        RepSource *cur = &files.items[file_idx];
        for (usize wi = 0; wi < cur->nwins; wi++) {
            u32 idc = 0;
            u64 ph = pattern_hash(cur, cur->wins[wi], window_offsets, &idc);
            counter_add(&delta, ph, 1);
        }
        if (!has_old) {
            for (usize t = 0; t < cur->ntoks; t++) line_list_add(&added[file_idx], cur->toks[t].line);
        } else {
            const char *udiff_argv[] = {
                "git", "diff", "--no-ext-diff", "--no-textconv", "-U0", base_out, "--", pth, NULL,
            };
            char *ud = NULL;
            usize ud_len = 0;
            if (os_exec_git(root, udiff_argv, &ud, &ud_len, 16u * 1024u * 1024u, 15000) == 0) {
                const char *q = ud;
                while ((q = cstr_find(q, "@@ -")) != NULL) {
                    const char *plus = cstr_find_char(q, '+');
                    if (!plus) break;
                    plus++;
                    const char *end = NULL;
                    u64 start_line = cstr_parse_u64_prefix(plus, 10, &end);
                    u64 count_line = 1u;
                    if (end && *end == ',') count_line = cstr_parse_u64_prefix(end + 1u, 10, &end);
                    for (u64 z = 0; z < count_line && z < 4096u; z++) {
                        line_list_add(&added[file_idx], (u32)(start_line + z));
                    }
                    q = end ? end : plus;
                }
                os_mem_free(ud);
            }
        }
    }
    RepCheckCtx cctx;
    MemoryZeroStruct(&cctx);
    cctx.files = &files;
    cctx.added = added;
    cctx.delta = &delta;
    cctx.window_offsets = window_offsets;
    cctx.path_count = (u32)files.count;
    (void)detect_clones(&files, check_advise, &cctx);
    for (usize i = 1; i < cctx.warning_count; i++) {
        RepWarning key = cctx.warnings[i];
        usize j = i;
        while (j > 0u && warning_compare(&key, &cctx.warnings[j - 1u], &files) < 0) {
            cctx.warnings[j] = cctx.warnings[j - 1u];
            j--;
        }
        cctx.warnings[j] = key;
    }
    usize show = cctx.warning_count < REP_MAX_WARNINGS ? cctx.warning_count : REP_MAX_WARNINGS;
    for (usize i = 0; i < show; i++) {
        RepWarning *w = &cctx.warnings[i];
        const char *kind = w->exact ? "exact" : "renamed";
        const char *a_path = files.items[w->path_idx].path;
        const char *b_path = files.items[w->peer_idx].path;
        b32 mirror = (cstr_eq(a_path, "host/os_linux.c") && cstr_eq(b_path, "host/os_win32.c")) ||
                     (cstr_eq(a_path, "host/os_win32.c") && cstr_eq(b_path, "host/os_linux.c"));
        os_stdout_fmt("%s:%u: warning: new %s%s repetition (%u tokens) with %s:%u\n",
                      a_path, w->line, kind, mirror ? " platform-mirror" : "",
                      w->n, b_path, w->other_line);
    }
    b32 partial = 0;
    for (usize i = 0; i < files.count; i++) {
        if (files.items[i].partial) partial = 1;
    }
    os_stdout_fmt("repetition: %u warnings (showing up to %u)%s\n",
                  (u32)cctx.warning_count, (u32)REP_MAX_WARNINGS,
                  partial ? "; partial: candidate limit" : "");
    for (usize i = 0; i < files.count; i++) os_mem_free(added[i].lines);
    os_mem_free(added);
    os_mem_free(window_offsets);
    os_mem_free(cctx.warnings);
    os_mem_free(delta.items);
    free_list(&files);
    os_mem_free(base_out);
    for (u32 i = 0; i < path_count; i++) os_mem_free(paths[i]);
    os_mem_free(paths);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        os_stderr_fmt("usage: repetition <scan|check> <root> [--base REV]\n");
        return 2;
    }
    const char *command = argv[1];
    const char *root = argv[2];
    const char *base = "HEAD";
    for (i32 i = 3; i < argc; i++) {
        if (cstr_eq(argv[i], "--base") && i + 1 < argc) base = argv[++i];
        else {
            os_stderr_fmt("ERR unknown argument: %s\n", argv[i]);
            return 2;
        }
    }
    if (cstr_eq(command, "scan")) return repetition_scan(root);
    if (cstr_eq(command, "check")) return repetition_check(root, base);
    os_stderr_fmt("ERR unknown command: %s\n", command);
    return 2;
}
