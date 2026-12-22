#include "treemap_ctl.h"
#include "treemap_services.h"
#include "file_index_api.h"
#include "line_count.h"
#include "file_ops_api.h"
#include "preview_api.h"
#include "fs_index.h"
#include "file_ops.h"
#include "preview.h"
#include "os.h"
#include "host_internal.h"

/* Local agent control surface for the standalone treemap.
 *
 * Transport: newline-delimited text requests, one JSON object per response.
 * Requests may be sent over a user-only local socket by a running UI or over
 * stdin/stdout with --headless --stdio. Index queries are answered directly
 * from the published snapshot; UI commands are queued to the app thread; file
 * mutations use the asynchronous file-ops service and poll for completion. */

enum {
    CTL_LINE_MAX = 8192,
    CTL_REPLY_MAX = 262144,
    CTL_ARGS_MAX = 16,
    CTL_UI_WAIT_MS = 5000,
    CTL_OP_WAIT_MS = 5000,
    CTL_SEARCH_CAP = 2000,
    CTL_EXT_CAP = 32,
};

typedef struct {
    OsMutex *mu;
    OsCond *cond;
    i32 enabled;
    i32 stdio_mode;
    i32 headless;
    volatile i32 stop;
    volatile i32 quit;
    char sock_path[OS_PATH_MAX];
    OsLocalServer *srv;
    OsThread *srv_thread;
    i32 srv_thread_started;
    i32 dirty;
    i32 ui_has;
    i32 ui_delivered;
    i32 ui_answered;
    u64 ui_seq;
    char ui_line[CTL_LINE_MAX];
    char ui_reply[CTL_REPLY_MAX];
} CtlState;

static CtlState g_ctl;
static TreemapUiState g_ui_state;

static void ctl_lock(void) {
    if (g_ctl.mu) os_mutex_lock(g_ctl.mu);
}

static void ctl_unlock(void) {
    if (g_ctl.mu) os_mutex_unlock(g_ctl.mu);
}

static void j_quote_n(StrBuf *sb, const char *s, usize len) {
    static const char *hex = "0123456789abcdef";
    sb_char(sb, '"');
    for (usize i = 0; i < len; ++i) {
        u8 c = (u8)s[i];
        if (c == '"' || c == '\\') {
            sb_char(sb, '\\');
            sb_char(sb, (char)c);
        } else if (c == '\n') {
            sb_cstr(sb, "\\n");
        } else if (c == '\r') {
            sb_cstr(sb, "\\r");
        } else if (c == '\t') {
            sb_cstr(sb, "\\t");
        } else if (c < 0x20) {
            sb_cstr(sb, "\\u00");
            sb_char(sb, hex[(c >> 4) & 15]);
            sb_char(sb, hex[c & 15]);
        } else {
            sb_char(sb, (char)c);
        }
    }
    sb_char(sb, '"');
}

static void j_quote(StrBuf *sb, const char *s) {
    if (!s) s = "";
    j_quote_n(sb, s, (usize)cstr_len(s));
}

static void j_bool(StrBuf *sb, i32 v) {
    sb_cstr(sb, v ? "true" : "false");
}

static void j_key(StrBuf *sb, const char *key) {
    sb_char(sb, ',');
    j_quote(sb, key);
    sb_char(sb, ':');
}

static void ctl_error_json(char *out, u32 cap, const char *code, const char *msg) {
    StrBuf sb = sb_from_buf(out, cap);
    sb_cstr(&sb, "{\"ok\":false,\"error\":");
    j_quote(&sb, msg ? msg : "error");
    sb_cstr(&sb, ",\"code\":");
    j_quote(&sb, code ? code : "error");
    sb_char(&sb, '}');
}

static i32 ctl_split_args(char *line, char **argv, i32 max) {
    i32 n = 0;
    char *p = line;
    while (*p && n < max) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        if (!*p) break;
        char *dst = p;
        char *start = dst;
        if (*p == '"' || *p == '\'') {
            char quote = *p++;
            while (*p && *p != quote) {
                if (*p == '\\' && p[1]) p++;
                *dst++ = *p++;
            }
            if (*p == quote) p++;
        } else {
            while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
                if (*p == '\\' && p[1]) p++;
                *dst++ = *p++;
            }
            if (*p) p++;
        }
        *dst = '\0';
        argv[n++] = start;
    }
    return n;
}

static const char *arg_flag(i32 argc, char **argv, const char *flag) {
    for (i32 i = 0; i + 1 < argc; ++i) {
        if (cstr_eq(argv[i], flag)) return argv[i + 1];
    }
    return NULL;
}

static i32 arg_has(i32 argc, char **argv, const char *flag) {
    for (i32 i = 0; i < argc; ++i) {
        if (cstr_eq(argv[i], flag)) return 1;
    }
    return 0;
}

static const char *arg_positional(i32 argc, char **argv, i32 which) {
    i32 seen = 0;
    for (i32 i = 0; i < argc; ++i) {
        if (!argv[i] || !argv[i][0]) continue;
        if (argv[i][0] == '-') {
            if (i + 1 < argc && (cstr_eq(argv[i], "--limit") || cstr_eq(argv[i], "--offset") ||
                                 cstr_eq(argv[i], "--sort") || cstr_eq(argv[i], "--order") ||
                                 cstr_eq(argv[i], "--under"))) {
                i++;
            }
            continue;
        }
        if (seen == which) return argv[i];
        seen++;
    }
    return NULL;
}

static u64 arg_u64(i32 argc, char **argv, const char *flag, u64 def, u64 max) {
    const char *s = arg_flag(argc, argv, flag);
    if (!s) return def;
    const char *end = NULL;
    u64 v = cstr_parse_u64_prefix(s, 10, &end);
    if (!end || end == s) return def;
    return v > max ? max : v;
}

static void json_begin_ok(StrBuf *sb, const char *cmd, const FileIndexSnapshot *snap) {
    const FileIndexAPI *idx = fs_index_api();
    i32 scanning = 0;
    if (snap) {
        scanning = (snap->flags & TM_INDEX_FLAG_SCANNING) || !(snap->flags & TM_INDEX_FLAG_COMPLETE);
    } else {
        scanning = idx->busy();
    }
    sb_char(sb, '{');
    sb_cstr(sb, "\"ok\":true,\"cmd\":");
    j_quote(sb, cmd);
    j_key(sb, "root");
    j_quote(sb, snap ? snap->root : fs_index_current_root());
    j_key(sb, "generation");
    sb_u64(sb, snap ? snap->generation : idx->generation());
    j_key(sb, "scanning");
    j_bool(sb, scanning);
    j_key(sb, "truncated");
    j_bool(sb, snap && (snap->flags & TM_INDEX_FLAG_TRUNCATED));
    j_key(sb, "summarized");
    j_bool(sb, snap && (snap->flags & TM_INDEX_FLAG_SUMMARIZED));
    j_key(sb, "scan_error");
    j_bool(sb, snap && (snap->flags & TM_INDEX_FLAG_ERROR));
}

static void node_name_copy(const FileIndexSnapshot *snap, u32 node, char *out, u32 cap) {
    out[0] = '\0';
    if (!snap || node >= snap->node_count || cap == 0) return;
    const FileIndexNode *n = &snap->nodes[node];
    u32 len = n->name_len < cap - 1 ? (u32)n->name_len : cap - 1;
    if (len > 0 && n->name_off + len <= snap->names_used) {
        MemoryCopy(out, snap->names + n->name_off, len);
    }
    out[len] = '\0';
}

static i32 emit_node_json(StrBuf *sb, const FileIndexSnapshot *snap, u32 node, u32 cap) {
    if (node >= snap->node_count) return 0;
    char path[TM_INDEX_PATH_MAX];
    char name[512];
    path[0] = '\0';
    name[0] = '\0';
    fs_index_node_path(snap, node, path, sizeof(path));
    node_name_copy(snap, node, name, sizeof(name));
    u32 need = (u32)cstr_len(path) * 2u + (u32)cstr_len(name) * 2u + 1024u;
    if (sb->len + need >= cap) return 0;
    const FileIndexNode *n = &snap->nodes[node];
    sb_char(sb, '{');
    sb_cstr(sb, "\"path\":");
    j_quote(sb, path);
    sb_cstr(sb, ",\"name\":");
    j_quote(sb, node == 0 ? "/" : name);
    sb_cstr(sb, ",\"bytes\":");
    sb_u64(sb, n->bytes);
    sb_cstr(sb, ",\"dir\":");
    j_bool(sb, (n->flags & TM_NODE_DIR) != 0);
    sb_cstr(sb, ",\"symlink\":");
    j_bool(sb, (n->flags & TM_NODE_SYMLINK) != 0);
    sb_cstr(sb, ",\"files\":");
    sb_u64(sb, n->file_count);
    sb_cstr(sb, ",\"dirs\":");
    sb_u64(sb, n->dir_count);
    sb_cstr(sb, ",\"mtime\":");
    sb_u64(sb, n->mtime_sec);
    sb_cstr(sb, ",\"flags\":");
    sb_u64(sb, n->flags);
    const LineCountAPI *lc = line_count_api();
    TmLensNode lens;
    MemoryZeroStruct(&lens);
    if (!(n->flags & (TM_NODE_GROUP | TM_NODE_SUMMARY)) && lc && lc->get_lens && lc->get_lens(node, &lens)) {
        sb_cstr(sb, ",\"lines\":");
        sb_u64(sb, lens.lines);
        sb_cstr(sb, ",\"code_lines\":");
        sb_u64(sb, lens.code_lines);
        sb_cstr(sb, ",\"binary\":");
        j_bool(sb, lens.binary != 0);
        sb_cstr(sb, ",\"lint_total\":");
        sb_u64(sb, lens.lint_total);
        sb_cstr(sb, ",\"fan_in\":");
        sb_u64(sb, lens.fan_in);
        sb_cstr(sb, ",\"fan_out\":");
        sb_u64(sb, lens.fan_out);
        sb_cstr(sb, ",\"repeat_kind\":");
        sb_u64(sb, lens.repeat_kind);
        sb_cstr(sb, ",\"repeat_total\":");
        sb_u64(sb, lens.repeat_total);
        sb_cstr(sb, ",\"repeat_tokens\":");
        sb_u64(sb, lens.repeat_tokens);
    }
    sb_char(sb, '}');
    return 1;
}

typedef struct {
    const FileIndexSnapshot *snap;
    i32 mode; /* 0 bytes, 1 name, 2 mtime */
    i32 asc;
} NodeSortCtx;

static i32 node_sort_precedes(const NodeSortCtx *ctx, u32 a, u32 b) {
    const FileIndexNode *na = &ctx->snap->nodes[a];
    const FileIndexNode *nb = &ctx->snap->nodes[b];
    i32 r = 0;
    if (ctx->mode == 0) {
        if (na->bytes > nb->bytes) r = 1;
        else if (na->bytes < nb->bytes) r = -1;
    } else if (ctx->mode == 1) {
        char sa[512];
        char sb[512];
        node_name_copy(ctx->snap, a, sa, sizeof(sa));
        node_name_copy(ctx->snap, b, sb, sizeof(sb));
        r = cstr_cmp(sa, sb);
    } else {
        if (na->mtime_sec > nb->mtime_sec) r = 1;
        else if (na->mtime_sec < nb->mtime_sec) r = -1;
    }
    if (r == 0) return a < b;
    return ctx->asc ? (r < 0) : (r > 0);
}

static void node_heapsort(u32 *arr, u32 n, const NodeSortCtx *ctx) {
    if (!arr || n < 2) return;
    for (u32 start = n / 2; start > 0; --start) {
        u32 root = start - 1;
        for (;;) {
            u32 child = root * 2 + 1;
            if (child >= n) break;
            if (child + 1 < n && node_sort_precedes(ctx, arr[child], arr[child + 1])) child++;
            if (node_sort_precedes(ctx, arr[root], arr[child])) {
                u32 tmp = arr[root];
                arr[root] = arr[child];
                arr[child] = tmp;
                root = child;
            } else {
                break;
            }
        }
    }
    for (u32 end = n; end > 1; --end) {
        u32 tmp = arr[0];
        arr[0] = arr[end - 1];
        arr[end - 1] = tmp;
        u32 root = 0;
        for (;;) {
            u32 child = root * 2 + 1;
            if (child >= end - 1) break;
            if (child + 1 < end - 1 && node_sort_precedes(ctx, arr[child], arr[child + 1])) child++;
            if (node_sort_precedes(ctx, arr[root], arr[child])) {
                u32 t = arr[root];
                arr[root] = arr[child];
                arr[child] = t;
                root = child;
            } else {
                break;
            }
        }
    }
}

static void ctl_cmd_sizes(StrBuf *sb, u32 cap, i32 argc, char **argv, const char *cmd) {
    const FileIndexAPI *idx = fs_index_api();
    const FileIndexSnapshot *snap = idx->acquire();
    if (!snap) {
        sb_cstr(sb, "{\"ok\":false,\"error\":\"index unavailable\",\"code\":\"no_index\"}");
        return;
    }
    const char *path = arg_positional(argc, argv, 0);
    u32 node = 0;
    if (path && path[0] && !fs_index_lookup(snap, path, &node)) {
        idx->release(snap);
        sb_cstr(sb, "{\"ok\":false,\"code\":\"not_found\",\"error\":");
        j_quote(sb, "path not found");
        sb_char(sb, '}');
        return;
    }
    const char *sort = arg_flag(argc, argv, "--sort");
    const char *order = arg_flag(argc, argv, "--order");
    NodeSortCtx ctx;
    ctx.snap = snap;
    ctx.mode = 0;
    ctx.asc = 0;
    if (sort) {
        if (cstr_eq(sort, "name")) ctx.mode = 1;
        else if (cstr_eq(sort, "mtime")) ctx.mode = 2;
    }
    if (order && cstr_eq(order, "asc")) ctx.asc = 1;
    u64 limit = arg_u64(argc, argv, "--limit", 25, 1000);
    u64 offset = arg_u64(argc, argv, "--offset", 0, TM_INDEX_MAX_NODES);

    u32 *arr = NULL;
    u32 total = 0;
    u32 count = 0;
    if (snap->nodes[node].flags & TM_NODE_DIR) {
        u32 child = snap->nodes[node].first_child;
        u32 guard = 0;
        arr = (u32 *)os_mem_alloc(sizeof(u32) * snap->node_count);
        if (!arr) {
            idx->release(snap);
            ctl_error_json(NULL, 0, "oom", "out of memory");
            sb_cstr(sb, "{\"ok\":false,\"code\":\"oom\",\"error\":\"out of memory\"}");
            return;
        }
        while (child != 0xffffffffu && child < snap->node_count &&
               guard < snap->node_count) {
            arr[count++] = child;
            child = snap->nodes[child].next_sibling;
            guard++;
            total++;
        }
        if (child != 0xffffffffu) total++;
    } else {
        arr = (u32 *)os_mem_alloc(sizeof(u32));
        if (arr) {
            arr[0] = node;
            count = 1;
            total = 1;
        }
    }
    node_heapsort(arr, count, &ctx);
    json_begin_ok(sb, cmd, snap);
    j_key(sb, "path");
    {
        char pbuf[TM_INDEX_PATH_MAX];
        pbuf[0] = '\0';
        fs_index_node_path(snap, node, pbuf, sizeof(pbuf));
        j_quote(sb, pbuf);
    }
    j_key(sb, "total");
    sb_u64(sb, total);
    j_key(sb, "offset");
    sb_u64(sb, offset);
    j_key(sb, "items");
    sb_char(sb, '[');
    u32 emitted = 0;
    i32 more = 0;
    for (u32 i = 0; arr && i < count; ++i) {
        if ((u64)i < offset) continue;
        if ((u64)emitted >= limit) {
            more = 1;
            break;
        }
        u32 before = sb->len;
        if (emitted > 0) sb_char(sb, ',');
        if (!emit_node_json(sb, snap, arr[i], cap)) {
            sb->len = before;
            sb->buf[sb->len] = '\0';
            more = 1;
            break;
        }
        emitted++;
    }
    sb_char(sb, ']');
    j_key(sb, "more");
    j_bool(sb, more || ((u64)emitted + offset < total));
    sb_char(sb, '}');
    os_mem_free(arr);
    idx->release(snap);
}

static i32 is_descendant_of(const FileIndexSnapshot *snap, u32 node, u32 ancestor) {
    if (ancestor == 0) return node != 0;
    u32 cur = node;
    u32 guard = 0;
    while (cur != 0 && cur != 0xffffffffu && guard++ < TM_INDEX_DEPTH_MAX + 4) {
        if (cur == ancestor) return node != ancestor;
        cur = snap->nodes[cur].parent;
    }
    return 0;
}

static void ctl_cmd_top(StrBuf *sb, u32 cap, i32 argc, char **argv) {
    const FileIndexAPI *idx = fs_index_api();
    const FileIndexSnapshot *snap = idx->acquire();
    if (!snap) {
        sb_cstr(sb, "{\"ok\":false,\"code\":\"no_index\",\"error\":\"index unavailable\"}");
        return;
    }
    i32 want_files = 1;
    i32 want_dirs = 0;
    if (arg_has(argc, argv, "--dirs")) {
        want_files = 0;
        want_dirs = 1;
    } else if (arg_has(argc, argv, "--all")) {
        want_files = 1;
        want_dirs = 1;
    }
    const char *under = arg_flag(argc, argv, "--under");
    u32 under_node = 0;
    if (under && under[0] && !fs_index_lookup(snap, under, &under_node)) {
        idx->release(snap);
        sb_cstr(sb, "{\"ok\":false,\"code\":\"not_found\",\"error\":\"path not found\"}");
        return;
    }
    u64 limit = arg_u64(argc, argv, "--limit", 25, 1000);
    u32 *arr = (u32 *)os_mem_alloc(sizeof(u32) * (snap->node_count ? snap->node_count : 1));
    u32 count = 0;
    if (!arr) {
        idx->release(snap);
        sb_cstr(sb, "{\"ok\":false,\"code\":\"oom\",\"error\":\"out of memory\"}");
        return;
    }
    for (u32 i = 1; i < snap->node_count; ++i) {
        const FileIndexNode *n = &snap->nodes[i];
        i32 is_dir = (n->flags & TM_NODE_DIR) != 0;
        if (is_dir && !want_dirs) continue;
        if (!is_dir && !want_files) continue;
        if (under && under[0] && !is_descendant_of(snap, i, under_node)) continue;
        arr[count++] = i;
    }
    NodeSortCtx ctx;
    ctx.snap = snap;
    ctx.mode = 0;
    ctx.asc = 0;
    node_heapsort(arr, count, &ctx);
    json_begin_ok(sb, "top", snap);
    j_key(sb, "total");
    sb_u64(sb, count);
    j_key(sb, "items");
    sb_char(sb, '[');
    u32 emitted = 0;
    for (u32 i = 0; i < count && (u64)emitted < limit; ++i) {
        u32 before = sb->len;
        if (emitted > 0) sb_char(sb, ',');
        if (!emit_node_json(sb, snap, arr[i], cap)) {
            sb->len = before;
            sb->buf[sb->len] = '\0';
            break;
        }
        emitted++;
    }
    sb_char(sb, ']');
    sb_char(sb, '}');
    os_mem_free(arr);
    idx->release(snap);
}

static void ctl_cmd_stat(StrBuf *sb, u32 cap, i32 argc, char **argv) {
    const FileIndexAPI *idx = fs_index_api();
    const FileIndexSnapshot *snap = idx->acquire();
    if (!snap) {
        sb_cstr(sb, "{\"ok\":false,\"code\":\"no_index\",\"error\":\"index unavailable\"}");
        return;
    }
    const char *path = arg_positional(argc, argv, 0);
    u32 node = 0;
    if (!path || !fs_index_lookup(snap, path, &node)) {
        idx->release(snap);
        sb_cstr(sb, "{\"ok\":false,\"code\":\"not_found\",\"error\":\"path not found\"}");
        return;
    }
    json_begin_ok(sb, "stat", snap);
    j_key(sb, "node");
    if (!emit_node_json(sb, snap, node, cap)) {
        sb_cstr(sb, "null");
    }
    sb_char(sb, '}');
    idx->release(snap);
}

static u8 fold_ci(u8 c) {
    return (c >= 'A' && c <= 'Z') ? (u8)(c + 32) : c;
}

static i32 contains_ci(const char *hay, const char *needle) {
    usize nlen = (usize)cstr_len(needle);
    if (nlen == 0) return 1;
    usize hlen = (usize)cstr_len(hay);
    if (nlen > hlen) return 0;
    for (usize i = 0; i + nlen <= hlen; ++i) {
        usize j = 0;
        for (; j < nlen; ++j) {
            if (fold_ci((u8)hay[i + j]) != fold_ci((u8)needle[j])) break;
        }
        if (j == nlen) return 1;
    }
    return 0;
}

static i32 glob_match_ci(const char *pat, const char *text) {
    const char *p = pat;
    const char *t = text;
    const char *star = NULL;
    const char *star_t = NULL;
    u32 guard = 0;
    while (*t && guard++ < 4096) {
        if (*p == '?' || (*p && *p != '*' && fold_ci((u8)*p) == fold_ci((u8)*t))) {
            p++;
            t++;
        } else if (*p == '*') {
            star = p++;
            star_t = t;
        } else if (star) {
            p = star + 1;
            t = ++star_t;
        } else {
            return 0;
        }
    }
    while (*p == '*') p++;
    return *p == '\0';
}

typedef struct {
    u32 node;
    u32 score;
} SearchHit;

static i32 search_precedes(const FileIndexSnapshot *snap, const SearchHit *a, const SearchHit *b) {
    if (a->score != b->score) return a->score < b->score;
    if (snap->nodes[a->node].bytes != snap->nodes[b->node].bytes)
        return snap->nodes[a->node].bytes > snap->nodes[b->node].bytes;
    return a->node < b->node;
}

static void search_heapsort(const FileIndexSnapshot *snap, SearchHit *arr, u32 n) {
    if (!arr || n < 2) return;
    for (u32 start = n / 2; start > 0; --start) {
        u32 root = start - 1;
        for (;;) {
            u32 child = root * 2 + 1;
            if (child >= n) break;
            if (child + 1 < n && search_precedes(snap, &arr[child], &arr[child + 1])) child++;
            if (search_precedes(snap, &arr[root], &arr[child])) {
                SearchHit tmp = arr[root];
                arr[root] = arr[child];
                arr[child] = tmp;
                root = child;
            } else {
                break;
            }
        }
    }
    for (u32 end = n; end > 1; --end) {
        SearchHit tmp = arr[0];
        arr[0] = arr[end - 1];
        arr[end - 1] = tmp;
        u32 root = 0;
        for (;;) {
            u32 child = root * 2 + 1;
            if (child >= end - 1) break;
            if (child + 1 < end - 1 && search_precedes(snap, &arr[child], &arr[child + 1])) child++;
            if (search_precedes(snap, &arr[root], &arr[child])) {
                SearchHit t = arr[root];
                arr[root] = arr[child];
                arr[child] = t;
                root = child;
            } else {
                break;
            }
        }
    }
}

static void ctl_cmd_search(StrBuf *sb, u32 cap, i32 argc, char **argv) {
    const FileIndexAPI *idx = fs_index_api();
    const FileIndexSnapshot *snap = idx->acquire();
    if (!snap) {
        sb_cstr(sb, "{\"ok\":false,\"code\":\"no_index\",\"error\":\"index unavailable\"}");
        return;
    }
    const char *query = arg_positional(argc, argv, 0);
    if (!query || !query[0]) {
        idx->release(snap);
        sb_cstr(sb, "{\"ok\":false,\"code\":\"invalid\",\"error\":\"search text required\"}");
        return;
    }
    i32 glob = arg_has(argc, argv, "--glob");
    u64 limit = arg_u64(argc, argv, "--limit", 25, 1000);
    SearchHit *hits = (SearchHit *)os_mem_alloc(sizeof(SearchHit) * CTL_SEARCH_CAP);
    if (!hits) {
        idx->release(snap);
        sb_cstr(sb, "{\"ok\":false,\"code\":\"oom\",\"error\":\"out of memory\"}");
        return;
    }
    u32 hit_count = 0;
    usize qlen = (usize)cstr_len(query);
    for (u32 i = 1; i < snap->node_count && hit_count < CTL_SEARCH_CAP; ++i) {
        char name[512];
        node_name_copy(snap, i, name, sizeof(name));
        i32 score = -1;
        if (glob) {
            if (glob_match_ci(query, name)) score = 1;
        } else if (contains_ci(name, query)) {
            if ((usize)cstr_len(name) == qlen) score = 0;
            else if (fold_ci((u8)name[0]) == fold_ci((u8)query[0]) &&
                     contains_ci(name, query) && cstr_nlen(name, qlen) == qlen) score = 1;
            else score = 2;
        }
        if (score >= 0) {
            hits[hit_count].node = i;
            hits[hit_count].score = (u32)score;
            hit_count++;
        }
    }
    search_heapsort(snap, hits, hit_count);
    json_begin_ok(sb, "search", snap);
    j_key(sb, "total");
    sb_u64(sb, hit_count);
    j_key(sb, "items");
    sb_char(sb, '[');
    u32 emitted = 0;
    for (u32 i = 0; i < hit_count && (u64)emitted < limit; ++i) {
        u32 before = sb->len;
        if (emitted > 0) sb_char(sb, ',');
        sb_cstr(sb, "{\"score\":");
        sb_u64(sb, hits[i].score);
        sb_cstr(sb, ",\"node\":");
        if (!emit_node_json(sb, snap, hits[i].node, cap)) {
            sb->len = before;
            sb->buf[sb->len] = '\0';
            break;
        }
        sb_char(sb, '}');
        emitted++;
    }
    sb_char(sb, ']');
    sb_char(sb, '}');
    os_mem_free(hits);
    idx->release(snap);
}

typedef struct {
    char ext[16];
    u64 bytes;
    u32 count;
} ExtStat;

static void ext_of_name(const char *name, char *out, usize cap) {
    out[0] = '\0';
    const char *dot = cstr_find_last_char(name, '.');
    if (!dot || dot[1] == '\0' || dot == name) return;
    usize len = (usize)cstr_len(dot + 1);
    if (len >= cap) len = cap - 1;
    for (usize i = 0; i < len; ++i) out[i] = (char)fold_ci((u8)dot[1 + i]);
    out[len] = '\0';
}

static void ctl_cmd_stats(StrBuf *sb, u32 cap, i32 argc, char **argv) {
    (void)cap;
    const FileIndexAPI *idx = fs_index_api();
    const FileIndexSnapshot *snap = idx->acquire();
    if (!snap) {
        sb_cstr(sb, "{\"ok\":false,\"code\":\"no_index\",\"error\":\"index unavailable\"}");
        return;
    }
    const char *under = arg_flag(argc, argv, "--under");
    u32 under_node = 0;
    if (under && under[0] && !fs_index_lookup(snap, under, &under_node)) {
        idx->release(snap);
        sb_cstr(sb, "{\"ok\":false,\"code\":\"not_found\",\"error\":\"path not found\"}");
        return;
    }
    ExtStat exts[CTL_EXT_CAP];
    MemoryZero(exts, sizeof(exts));
    u32 ext_count = 0;
    u64 total_bytes = 0;
    u32 file_count = 0;
    u32 dir_count = 0;
    for (u32 i = 1; i < snap->node_count; ++i) {
        const FileIndexNode *n = &snap->nodes[i];
        if (under && under[0] && !is_descendant_of(snap, i, under_node)) continue;
        if (n->flags & TM_NODE_DIR) {
            dir_count++;
            continue;
        }
        if (n->flags & (TM_NODE_SYMLINK | TM_NODE_GROUP)) continue;
        file_count++;
        total_bytes += n->bytes;
        char name[512];
        node_name_copy(snap, i, name, sizeof(name));
        char ext[16];
        ext_of_name(name, ext, sizeof(ext));
        if (!ext[0]) cstr_fmt(ext, sizeof(ext), "(none)");
        u32 slot = ext_count;
        for (u32 e = 0; e < ext_count; ++e) {
            if (cstr_eq(exts[e].ext, ext)) {
                slot = e;
                break;
            }
        }
        if (slot == ext_count) {
            if (ext_count >= CTL_EXT_CAP) continue;
            cstr_fmt(exts[slot].ext, sizeof(exts[slot].ext), "%s", ext);
            ext_count++;
        }
        exts[slot].bytes += n->bytes;
        exts[slot].count++;
    }
    for (u32 i = 1; i < ext_count; ++i) {
        ExtStat key = exts[i];
        i32 j = (i32)i - 1;
        while (j >= 0 && exts[j].bytes < key.bytes) {
            exts[j + 1] = exts[j];
            j--;
        }
        exts[j + 1] = key;
    }
    if (snap->flags & TM_INDEX_FLAG_SUMMARIZED) {
        const FileIndexNode *scope = &snap->nodes[under_node];
        total_bytes = scope->bytes;
        file_count = scope->file_count;
        dir_count = scope->dir_count;
    }
    json_begin_ok(sb, "stats", snap);
    j_key(sb, "files");
    sb_u64(sb, file_count);
    j_key(sb, "dirs");
    sb_u64(sb, dir_count);
    j_key(sb, "bytes");
    sb_u64(sb, total_bytes);
    j_key(sb, "extensions");
    sb_char(sb, '[');
    for (u32 i = 0; i < ext_count; ++i) {
        if (i > 0) sb_char(sb, ',');
        sb_cstr(sb, "{\"ext\":");
        j_quote(sb, exts[i].ext);
        sb_cstr(sb, ",\"bytes\":");
        sb_u64(sb, exts[i].bytes);
        sb_cstr(sb, ",\"count\":");
        sb_u64(sb, exts[i].count);
        sb_char(sb, '}');
    }
    sb_cstr(sb, "]}");
    idx->release(snap);
}

static void ctl_cmd_status(StrBuf *sb) {
    const FileIndexAPI *idx = fs_index_api();
    const FileIndexSnapshot *snap = idx->acquire();
    json_begin_ok(sb, "status", snap);
    if (snap) {
        j_key(sb, "nodes");
        sb_u64(sb, snap->node_count);
        j_key(sb, "files");
        sb_u64(sb, snap->node_count ? snap->nodes[0].file_count : 0);
        j_key(sb, "dirs");
        sb_u64(sb, snap->node_count ? snap->nodes[0].dir_count : 0);
        j_key(sb, "bytes");
        sb_u64(sb, snap->total_bytes);
        j_key(sb, "scan_ms");
        sb_u64(sb, snap->scan_ms);
    }
    j_key(sb, "index_max_nodes");
    sb_u64(sb, TM_INDEX_MAX_NODES);
    j_key(sb, "can_undo");
    j_bool(sb, file_ops_api()->can_undo() > 0);
    j_key(sb, "can_redo");
    j_bool(sb, file_ops_api()->can_redo() > 0);
    const PreviewAPI *pv = preview_api();
    char branch[64];
    branch[0] = '\0';
    i32 repo = pv->repo_state(branch, sizeof(branch));
    j_key(sb, "git_repo");
    j_bool(sb, repo);
    j_key(sb, "git_branch");
    j_quote(sb, branch);
    TmGitSummary git_sum;
    MemoryZeroStruct(&git_sum);
    i32 has_git_sum = (pv->git_summary && pv->git_summary(&git_sum)) ? 1 : 0;
    const PreviewSnapshot *pv_snap = pv->acquire();
    if (pv_snap) {
        j_key(sb, "preview_state");
        sb_u64(sb, pv_snap->state);
        j_key(sb, "preview_kind");
        sb_u64(sb, pv_snap->kind);
        j_key(sb, "preview_path");
        j_quote(sb, pv_snap->path);
        pv->release(pv_snap);
    }
    TreemapUiState ui;
    MemoryZeroStruct(&ui);
    if (treemap_ctl_get_ui(&ui)) {
        j_key(sb, "lens");
        sb_u64(sb, (u64)(ui.lens >= 0 ? ui.lens : 0));
        j_key(sb, "lens_preview");
        sb_u64(sb, (u64)(ui.lens_preview >= 0 ? ui.lens_preview : 0));
        j_key(sb, "metric");
        sb_u64(sb, (u64)(ui.metric >= 0 ? ui.metric : 0));
        j_key(sb, "metric_preview");
        sb_u64(sb, (u64)(ui.metric_preview >= 0 ? ui.metric_preview : 0));
        j_key(sb, "area_metric");
        sb_u64(sb, (u64)ui.area_metric);
        j_key(sb, "visible_code");
        sb_u64(sb, ui.visible_code);
        j_key(sb, "line_ready");
        j_bool(sb, ui.line_ready != 0);
        j_key(sb, "line_running");
        j_bool(sb, ui.line_running != 0);
        j_key(sb, "tile_count");
        sb_u64(sb, (u64)(ui.tile_count >= 0 ? ui.tile_count : 0));
        j_key(sb, "pinned");
        j_bool(sb, ui.pinned != 0);
        j_key(sb, "fav_count");
        sb_u64(sb, (u64)(ui.fav_count >= 0 ? ui.fav_count : 0));
        j_key(sb, "recent_count");
        sb_u64(sb, (u64)(ui.recent_count >= 0 ? ui.recent_count : 0));
        j_key(sb, "ui_git_repo");
        j_bool(sb, ui.ui_git_repo != 0);
        j_key(sb, "theme");
        sb_u64(sb, (u64)(ui.theme >= 0 ? ui.theme : 0));
        j_key(sb, "theme_preview");
        sb_u64(sb, (u64)(ui.theme_preview >= 0 ? ui.theme_preview : 0));
        j_key(sb, "dir_color_seed");
        sb_u64(sb, (u64)ui.dir_color_seed);
        j_key(sb, "hidden_count");
        sb_u64(sb, (u64)(ui.hidden_count >= 0 ? ui.hidden_count : 0));
        j_key(sb, "hide_wrappers");
        j_bool(sb, ui.hide_wrappers != 0);
        j_key(sb, "hide_binaries");
        j_bool(sb, ui.hide_binaries != 0);
        j_key(sb, "git_modified");
        sb_u64(sb, (u64)(has_git_sum ? git_sum.modified : (u32)(ui.git_modified > 0 ? ui.git_modified : 0)));
        j_key(sb, "git_added");
        sb_u64(sb, (u64)(has_git_sum ? git_sum.added : (u32)(ui.git_added > 0 ? ui.git_added : 0)));
        j_key(sb, "git_untracked");
        sb_u64(sb, (u64)(has_git_sum ? git_sum.untracked : (u32)(ui.git_untracked > 0 ? ui.git_untracked : 0)));
        j_key(sb, "git_conflict");
        sb_u64(sb, (u64)(has_git_sum ? git_sum.conflict : (u32)(ui.git_conflict > 0 ? ui.git_conflict : 0)));
        j_key(sb, "git_max_diff");
        sb_u64(sb, (u64)(has_git_sum ? git_sum.max_diff : (u32)(ui.git_max_diff > 0 ? ui.git_max_diff : 0)));
        j_key(sb, "preview_enabled");
        j_bool(sb, ui.preview_enabled != 0);
        j_key(sb, "viewer_open");
        j_bool(sb, ui.viewer_open != 0);
        j_key(sb, "zoom");
        j_quote(sb, ui.zoom);
        j_key(sb, "selection");
        j_quote(sb, ui.selected);
        j_key(sb, "hover");
        j_quote(sb, ui.hover);
        j_key(sb, "viewer");
        j_quote(sb, ui.viewer);
        j_key(sb, "modal");
        sb_u64(sb, (u64)(ui.modal >= 0 ? ui.modal : 0));
        j_key(sb, "find_open");
        j_bool(sb, ui.find_open != 0);
        j_key(sb, "find_count");
        sb_u64(sb, (u64)(ui.find_count >= 0 ? ui.find_count : 0));
        j_key(sb, "palette_open");
        j_bool(sb, ui.palette_open != 0);
        j_key(sb, "menu_kind");
        sb_u64(sb, (u64)(ui.menu_kind >= 0 ? ui.menu_kind : 0));
    }
    if (snap) idx->release(snap);
    sb_char(sb, '}');
}

static void ctl_cmd_op(StrBuf *sb, i32 argc, char **argv) {
    const char *id_s = arg_positional(argc, argv, 0);
    if (!id_s) {
        sb_cstr(sb, "{\"ok\":false,\"code\":\"invalid\",\"error\":\"op id required\"}");
        return;
    }
    const char *end = NULL;
    u64 id = cstr_parse_u64_prefix(id_s, 10, &end);
    FileOpStatus st;
    MemoryZeroStruct(&st);
    if (id == 0 || !end || end == id_s || !file_ops_api()->status(id, &st)) {
        sb_cstr(sb, "{\"ok\":false,\"code\":\"not_found\",\"error\":\"op not found\"}");
        return;
    }
    sb_cstr(sb, "{\"ok\":true,\"cmd\":\"op\"");
    j_key(sb, "id");
    sb_u64(sb, id);
    j_key(sb, "kind");
    sb_u64(sb, st.kind);
    j_key(sb, "state");
    j_quote(sb, st.state == TM_FILEOP_STATE_RUNNING ? "running" :
                   (st.state == TM_FILEOP_STATE_DONE ? "done" : "failed"));
    j_key(sb, "message");
    j_quote(sb, st.message);
    j_key(sb, "can_undo");
    j_bool(sb, st.can_undo > 0);
    j_key(sb, "can_redo");
    j_bool(sb, st.can_redo > 0);
    sb_char(sb, '}');
}

static i32 ctl_resolve_rel(const char *root, const char *rel, char *out, u32 cap) {
    if (!root || !root[0] || !rel || !rel[0]) return 0;
    if (rel[0] == '/' || rel[0] == '\\') return 0;
    const char *p = rel;
    while (*p) {
        while (*p == '/') p++;
        const char *start = p;
        while (*p && *p != '/') p++;
        if (p - start == 2 && start[0] == '.' && start[1] == '.') return 0;
    }
    return cstr_fmt(out, cap, "%s/%s", root, rel) < (usize)cap;
}

static void ctl_cmd_read(StrBuf *sb, i32 argc, char **argv) {
    const FileIndexAPI *idx = fs_index_api();
    const FileIndexSnapshot *snap = idx->acquire();
    if (!snap) {
        sb_cstr(sb, "{\"ok\":false,\"code\":\"no_index\",\"error\":\"index unavailable\"}");
        return;
    }
    const char *path = arg_positional(argc, argv, 0);
    u64 offset = arg_u64(argc, argv, "--offset", 0, 1ULL << 40);
    u64 max_bytes = arg_u64(argc, argv, "--max-bytes", 16384, 65536);
    if (!path) {
        idx->release(snap);
        sb_cstr(sb, "{\"ok\":false,\"code\":\"invalid\",\"error\":\"path required\"}");
        return;
    }
    char abs[TM_INDEX_PATH_MAX];
    if (!ctl_resolve_rel(snap->root, path, abs, sizeof(abs))) {
        idx->release(snap);
        sb_cstr(sb, "{\"ok\":false,\"code\":\"invalid\",\"error\":\"invalid path\"}");
        return;
    }
    OsStat st;
    if (!os_stat(abs, &st) || !st.is_file) {
        idx->release(snap);
        sb_cstr(sb, "{\"ok\":false,\"code\":\"not_found\",\"error\":\"file not found\"}");
        return;
    }
    u8 *buf = (u8 *)os_mem_alloc((usize)max_bytes + 1);
    if (!buf) {
        idx->release(snap);
        sb_cstr(sb, "{\"ok\":false,\"code\":\"oom\",\"error\":\"out of memory\"}");
        return;
    }
    usize got = 0;
    i32 ok = max_bytes > 0 && os_file_read_range(abs, offset, buf, (usize)max_bytes, &got);
    if (!ok) got = 0;
    buf[got] = '\0';
    json_begin_ok(sb, "read", snap);
    j_key(sb, "path");
    j_quote(sb, path);
    j_key(sb, "offset");
    sb_u64(sb, offset);
    j_key(sb, "bytes");
    sb_u64(sb, got);
    j_key(sb, "truncated");
    j_bool(sb, st.size > offset + got);
    j_key(sb, "text");
    j_quote_n(sb, (const char *)buf, got);
    sb_char(sb, '}');
    os_mem_free(buf);
    idx->release(snap);
}

static void op_state_text(u32 state, const char **text) {
    if (state == TM_FILEOP_STATE_DONE) *text = "done";
    else if (state == TM_FILEOP_STATE_FAILED) *text = "failed";
    else if (state == TM_FILEOP_STATE_RUNNING) *text = "running";
    else *text = "idle";
}

static void ctl_wait_and_report_op(StrBuf *sb, u64 id) {
    FileOpStatus st;
    MemoryZeroStruct(&st);
    st.state = TM_FILEOP_STATE_RUNNING;
    i64 deadline = os_now_ms() + CTL_OP_WAIT_MS;
    for (u32 spin = 0; spin < 2500; ++spin) {
        if (!file_ops_api()->status(id, &st)) break;
        if (st.state == TM_FILEOP_STATE_DONE || st.state == TM_FILEOP_STATE_FAILED) break;
        if (os_now_ms() >= deadline) break;
        os_sleep_ms(2);
    }
    const char *state_text = "idle";
    op_state_text(st.state, &state_text);
    sb_cstr(sb, "{\"ok\":");
    j_bool(sb, st.state == TM_FILEOP_STATE_DONE);
    sb_cstr(sb, ",\"cmd\":\"op\",\"id\":");
    sb_u64(sb, id);
    sb_cstr(sb, ",\"state\":");
    j_quote(sb, state_text);
    sb_cstr(sb, ",\"message\":");
    j_quote(sb, st.message);
    sb_cstr(sb, ",\"can_undo\":");
    j_bool(sb, st.can_undo > 0);
    sb_cstr(sb, ",\"can_redo\":");
    j_bool(sb, st.can_redo > 0);
    sb_cstr(sb, ",\"pid\":");
    sb_u64(sb, (u64)(st.pid > 0 ? st.pid : 0));
    sb_char(sb, '}');
}

static void ctl_cmd_mutation(StrBuf *sb, const char *cmd, i32 argc, char **argv) {
    FileOpRequest req;
    MemoryZeroStruct(&req);
    if (cstr_eq(cmd, "move")) {
        const char *src = arg_positional(argc, argv, 0);
        const char *dst = arg_positional(argc, argv, 1);
        if (!src || !dst) {
            sb_cstr(sb, "{\"ok\":false,\"code\":\"invalid\",\"error\":\"move requires src and destination directory\"}");
            return;
        }
        req.kind = TM_FILEOP_MOVE;
        cstr_fmt(req.src, sizeof(req.src), "%s", src);
        cstr_fmt(req.dst, sizeof(req.dst), "%s", dst);
    } else if (cstr_eq(cmd, "rename")) {
        const char *src = arg_positional(argc, argv, 0);
        const char *name = arg_positional(argc, argv, 1);
        if (!src || !name) {
            sb_cstr(sb, "{\"ok\":false,\"code\":\"invalid\",\"error\":\"rename requires path and new name\"}");
            return;
        }
        req.kind = TM_FILEOP_RENAME;
        cstr_fmt(req.src, sizeof(req.src), "%s", src);
        cstr_fmt(req.dst, sizeof(req.dst), "%s", name);
    } else if (cstr_eq(cmd, "delete")) {
        const char *path = NULL;
        i32 permanent = arg_has(argc, argv, "--permanent");
        for (i32 i = 0; i < argc; ++i) {
            if (argv[i][0] == '-') continue;
            path = argv[i];
            break;
        }
        if (!path) {
            sb_cstr(sb, "{\"ok\":false,\"code\":\"invalid\",\"error\":\"delete requires a path\"}");
            return;
        }
        req.kind = permanent ? TM_FILEOP_DELETE_PERMANENT : TM_FILEOP_TRASH;
        cstr_fmt(req.src, sizeof(req.src), "%s", path);
    } else if (cstr_eq(cmd, "mkdir")) {
        const char *path = arg_positional(argc, argv, 0);
        if (!path) {
            sb_cstr(sb, "{\"ok\":false,\"code\":\"invalid\",\"error\":\"mkdir requires a path\"}");
            return;
        }
        req.kind = TM_FILEOP_MKDIR;
        cstr_fmt(req.src, sizeof(req.src), "%s", path);
    } else if (cstr_eq(cmd, "launch")) {
        const char *path = arg_positional(argc, argv, 0);
        if (!path) {
            sb_cstr(sb, "{\"ok\":false,\"code\":\"invalid\",\"error\":\"launch requires a path\"}");
            return;
        }
        req.kind = TM_FILEOP_LAUNCH;
        cstr_fmt(req.src, sizeof(req.src), "%s", path);
    } else if (cstr_eq(cmd, "undo")) {
        req.kind = TM_FILEOP_UNDO;
    } else if (cstr_eq(cmd, "redo")) {
        req.kind = TM_FILEOP_REDO;
    } else if (cstr_eq(cmd, "empty-trash")) {
        req.kind = TM_FILEOP_EMPTY_TRASH;
    } else {
        sb_cstr(sb, "{\"ok\":false,\"code\":\"unknown\",\"error\":\"unknown mutation\"}");
        return;
    }
    u64 id = file_ops_api()->submit(&req);
    if (id == 0) {
        sb_cstr(sb, "{\"ok\":false,\"code\":\"busy\",\"error\":\"operation queue full or no root open\"}");
        return;
    }
    ctl_wait_and_report_op(sb, id);
}

static i32 ctl_is_ui_command(const char *cmd) {
    return cstr_eq(cmd, "open") || cstr_eq(cmd, "zoom") || cstr_eq(cmd, "selection") ||
           cstr_eq(cmd, "lens") || cstr_eq(cmd, "metric") || cstr_eq(cmd, "preview") ||
           cstr_eq(cmd, "root") || cstr_eq(cmd, "pin") || cstr_eq(cmd, "unpin") ||
           cstr_eq(cmd, "show") || cstr_eq(cmd, "click") || cstr_eq(cmd, "type") ||
           cstr_eq(cmd, "hover") || cstr_eq(cmd, "key") || cstr_eq(cmd, "back") ||
           cstr_eq(cmd, "mouseback") || cstr_eq(cmd, "mouseforward");
}

static void ctl_exec_ui(StrBuf *sb, const char *line) {
    ctl_lock();
    if (!g_ctl.enabled && !g_ctl.stdio_mode) {
        ctl_unlock();
        sb_cstr(sb, "{\"ok\":false,\"code\":\"no_ui\",\"error\":\"no running treemap UI\"}");
        return;
    }
    if (g_ctl.ui_has && !g_ctl.ui_answered) {
        ctl_unlock();
        sb_cstr(sb, "{\"ok\":false,\"code\":\"busy\",\"error\":\"another UI command is pending\"}");
        return;
    }
    u64 seq = ++g_ctl.ui_seq;
    cstr_fmt(g_ctl.ui_line, sizeof(g_ctl.ui_line), "%s", line);
    g_ctl.ui_has = 1;
    g_ctl.ui_delivered = 0;
    g_ctl.ui_answered = 0;
    g_ctl.dirty = 1;
    if (g_ctl.cond) os_cond_broadcast(g_ctl.cond);
    for (u32 spin = 0; spin < (u32)(CTL_UI_WAIT_MS / 10); ++spin) {
        if (g_ctl.ui_answered && g_ctl.ui_seq == seq) break;
        if (g_ctl.cond) os_cond_wait_ms(g_ctl.cond, g_ctl.mu, 10);
        else os_sleep_ms(10);
    }
    if (g_ctl.ui_answered && g_ctl.ui_seq == seq) {
        const char *reply = g_ctl.ui_reply;
        if (reply[0] == '{') {
            sb_cstr(sb, reply);
        } else {
            sb_cstr(sb, "{\"ok\":true,\"result\":");
            j_quote(sb, reply);
            sb_char(sb, '}');
        }
        g_ctl.ui_has = 0;
        g_ctl.ui_delivered = 0;
        g_ctl.ui_answered = 0;
    } else {
        if (g_ctl.ui_seq == seq) {
            g_ctl.ui_has = 0;
            g_ctl.ui_delivered = 0;
            g_ctl.ui_answered = 0;
        }
        sb_cstr(sb, "{\"ok\":false,\"code\":\"ui_timeout\",\"error\":\"UI did not answer\"}");
    }
    ctl_unlock();
}

static i32 ctl_key_code(const char *kn) {
    if (!kn) return 0;
    if (cstr_eq(kn, "esc") || cstr_eq(kn, "escape")) return KEY_ESCAPE;
    if (cstr_eq(kn, "enter")) return KEY_ENTER;
    if (cstr_eq(kn, "delete")) return KEY_DELETE;
    if (cstr_eq(kn, "backspace")) return KEY_BACKSPACE;
    if (cstr_eq(kn, "tab")) return KEY_TAB;
    if (cstr_eq(kn, "space")) return KEY_SPACE;
    if (cstr_eq(kn, "up")) return KEY_UP;
    if (cstr_eq(kn, "down")) return KEY_DOWN;
    if (cstr_eq(kn, "left")) return KEY_LEFT;
    if (cstr_eq(kn, "right")) return KEY_RIGHT;
    if (cstr_eq(kn, "pageup")) return KEY_PAGEUP;
    if (cstr_eq(kn, "pagedown")) return KEY_PAGEDOWN;
    if (cstr_eq(kn, "home")) return KEY_HOME;
    if (cstr_eq(kn, "end")) return KEY_END;
    if (cstr_eq(kn, "f1")) return KEY_F1;
    if (kn[0] && !kn[1]) return (u8)kn[0];
    return 0;
}

/* Synthetic input is injected into the host staging state so the normal
 * input_prefill_frame()/fastc_begin() hover + focus pipeline sees it exactly
 * like real mouse/keyboard input. */
static i32 ctl_inject_input(char *work, StrBuf *sb) {
    char orig[CTL_LINE_MAX];
    cstr_fmt(orig, sizeof(orig), "%s", work);
    char *argv[CTL_ARGS_MAX];
    i32 argc = ctl_split_args(work, argv, CTL_ARGS_MAX);
    if (argc <= 0) return 0;
    const char *cmd = argv[0];
    if (cstr_eq(cmd, "hover")) {
        if (argc < 3) return 0;
        i64 x = cstr_parse_i64_prefix(argv[1], NULL);
        i64 y = cstr_parse_i64_prefix(argv[2], NULL);
        g_rt.in.mouse_pos.x = (f32)x;
        g_rt.in.mouse_pos.y = (f32)y;
        g_rt.force_redraw = 1;
        sb_cstr(sb, "{\"ok\":true,\"cmd\":\"hover\"}");
        return 1;
    }
    if (cstr_eq(cmd, "click") || cstr_eq(cmd, "rclick")) {
        if (argc < 3) return 0;
        i64 x = cstr_parse_i64_prefix(argv[1], NULL);
        i64 y = cstr_parse_i64_prefix(argv[2], NULL);
        u32 bit = cstr_eq(cmd, "rclick") ? (1u << MOUSE_BUTTON_RIGHT) : (1u << MOUSE_BUTTON_LEFT);
        g_rt.in.mouse_pos.x = (f32)x;
        g_rt.in.mouse_pos.y = (f32)y;
        g_rt.in.pending_mouse_down |= bit;
        g_rt.in.pending_mouse_up |= bit;
        g_rt.force_redraw = 1;
        if (cstr_eq(cmd, "rclick")) sb_cstr(sb, "{\"ok\":true,\"cmd\":\"rclick\"}");
        else sb_cstr(sb, "{\"ok\":true,\"cmd\":\"click\"}");
        return 1;
    }
    if (cstr_eq(cmd, "type")) {
        const char *rest = orig;
        while (*rest == ' ') rest++;
        if (cstr_starts_with(rest, "type")) rest += 4;
        if (*rest == ' ') rest++;
        usize len = (usize)cstr_len(rest);
        u32 room = (u32)(HOST_TEXT_INPUT_MAX - g_rt.in.pending_text_len);
        u32 take = (u32)(len < room ? len : room);
        if (take > 0) {
            MemoryCopy(g_rt.in.pending_text + g_rt.in.pending_text_len, rest, take);
            g_rt.in.pending_text_len += take;
        }
        g_rt.force_redraw = 1;
        sb_cstr(sb, "{\"ok\":true,\"cmd\":\"type\"}");
        return 1;
    }
    if (cstr_eq(cmd, "mouseback") || cstr_eq(cmd, "mouseforward")) {
        u32 bit = cstr_eq(cmd, "mouseback") ? (1u << MOUSE_BUTTON_BACK)
                                             : (1u << MOUSE_BUTTON_FORWARD);
        g_rt.in.pending_mouse_down |= bit;
        g_rt.in.pending_mouse_up |= bit;
        g_rt.force_redraw = 1;
        sb_cstr(sb, cstr_eq(cmd, "mouseback") ? "{\"ok\":true,\"cmd\":\"mouseback\"}"
                                              : "{\"ok\":true,\"cmd\":\"mouseforward\"}");
        return 1;
    }
    if (cstr_eq(cmd, "key")) {
        if (argc < 2) return 0;
        const char *kn = argv[1];
        u32 mods = 0;
        for (;;) {
            if (cstr_starts_with(kn, "ctrl+")) {
                mods |= MODIFIER_CTRL;
                kn += 5;
            } else if (cstr_starts_with(kn, "shift+")) {
                mods |= MODIFIER_SHIFT;
                kn += 6;
            } else if (cstr_starts_with(kn, "alt+")) {
                mods |= MODIFIER_ALT;
                kn += 4;
            } else {
                break;
            }
        }
        i32 key = ctl_key_code(kn);
        if (key <= 0 || key >= 128) {
            sb_cstr(sb, "{\"ok\":false,\"error\":\"unknown key\"}");
            return 1;
        }
        if (mods) g_rt.in.pending_modifiers |= mods;
        g_rt.in.pending_keys_down[key >> 5] |= (1u << (key & 31));
        g_rt.force_redraw = 1;
        sb_cstr(sb, "{\"ok\":true,\"cmd\":\"key\"}");
        return 1;
    }
    return 0;
}

static void ctl_execute_line(char *line, char *out, u32 cap, i32 allow_ui) {
    if (!out || cap < 64) return;
    out[0] = '\0';
    char work[CTL_LINE_MAX];
    cstr_fmt(work, sizeof(work), "%s", line ? line : "");
    char *argv[CTL_ARGS_MAX];
    i32 argc = ctl_split_args(work, argv, CTL_ARGS_MAX);
    if (argc <= 0) {
        ctl_error_json(out, cap, "empty", "empty command");
        return;
    }
    const char *cmd = argv[0];
    char **args = argv + 1;
    i32 nargs = argc - 1;
    StrBuf sb = sb_from_buf(out, cap);
    if (cstr_eq(cmd, "hover") || cstr_eq(cmd, "click") || cstr_eq(cmd, "rclick") ||
        cstr_eq(cmd, "mouseback") || cstr_eq(cmd, "mouseforward") ||
        cstr_eq(cmd, "type") || cstr_eq(cmd, "key")) {
        char inj_work[CTL_LINE_MAX];
        cstr_fmt(inj_work, sizeof(inj_work), "%s", line ? line : "");
        if (ctl_inject_input(inj_work, &sb)) return;
    }
    if (cstr_eq(cmd, "help")) {
        sb_cstr(&sb, "{\"ok\":true,\"cmd\":\"help\",\"commands\":[\"status\",\"stat\",\"sizes\",\"children\",\"top\",\"search\",\"stats\",\"read\",\"op\",\"rescan\",\"move\",\"rename\",\"delete\",\"mkdir\",\"launch\",\"undo\",\"redo\",\"empty-trash\",\"open\",\"zoom\",\"selection\",\"lens\",\"metric\",\"preview\",\"root\",\"pin\",\"unpin\",\"show\",\"quit\"]}");
        return;
    }
    if (cstr_eq(cmd, "status")) {
        ctl_cmd_status(&sb);
        return;
    }
    if (cstr_eq(cmd, "stat")) {
        ctl_cmd_stat(&sb, cap, nargs, args);
        return;
    }
    if (cstr_eq(cmd, "sizes")) {
        ctl_cmd_sizes(&sb, cap, nargs, args, "sizes");
        return;
    }
    if (cstr_eq(cmd, "children")) {
        ctl_cmd_sizes(&sb, cap, nargs, args, "children");
        return;
    }
    if (cstr_eq(cmd, "top")) {
        ctl_cmd_top(&sb, cap, nargs, args);
        return;
    }
    if (cstr_eq(cmd, "search")) {
        ctl_cmd_search(&sb, cap, nargs, args);
        return;
    }
    if (cstr_eq(cmd, "stats")) {
        ctl_cmd_stats(&sb, cap, nargs, args);
        return;
    }
    if (cstr_eq(cmd, "read")) {
        ctl_cmd_read(&sb, nargs, args);
        return;
    }
    if (cstr_eq(cmd, "op")) {
        ctl_cmd_op(&sb, nargs, args);
        return;
    }
    if (cstr_eq(cmd, "rescan")) {
        fs_index_api()->request_rescan();
        sb_cstr(&sb, "{\"ok\":true,\"cmd\":\"rescan\",\"accepted\":true}");
        return;
    }
    if (cstr_eq(cmd, "move") || cstr_eq(cmd, "rename") || cstr_eq(cmd, "delete") ||
        cstr_eq(cmd, "mkdir") || cstr_eq(cmd, "launch") || cstr_eq(cmd, "undo") ||
        cstr_eq(cmd, "redo") || cstr_eq(cmd, "empty-trash")) {
        ctl_cmd_mutation(&sb, cmd, nargs, args);
        return;
    }
    if (cstr_eq(cmd, "quit")) {
        if (allow_ui) {
            g_ctl.quit = 1;
            sb_cstr(&sb, "{\"ok\":true,\"cmd\":\"quit\"}");
        } else {
            sb_cstr(&sb, "{\"ok\":false,\"code\":\"no_ui\",\"error\":\"not a serving process\"}");
        }
        return;
    }
    if (ctl_is_ui_command(cmd)) {
        if (!allow_ui) {
            sb_cstr(&sb, "{\"ok\":false,\"code\":\"requires_ui\",\"error\":\"command requires a running UI\"}");
            return;
        }
        ctl_exec_ui(&sb, line);
        return;
    }
    sb_cstr(&sb, "{\"ok\":false,\"code\":\"unknown\",\"error\":");
    j_quote(&sb, cmd);
    sb_char(&sb, '}');
}

static i32 ctl_read_line(OsLocalConn *conn, char *buf, u32 cap) {
    u32 used = 0;
    while (used + 1 < cap) {
        isize n = os_local_read(conn, buf + used, cap - 1 - used);
        if (n <= 0) break;
        usize nl = 0;
        while (nl < (usize)n && buf[used + nl] != '\n') nl++;
        if (nl < (usize)n) {
            used += (u32)nl;
            buf[used] = '\0';
            return (i32)used;
        }
        used += (u32)n;
    }
    buf[used] = '\0';
    return (i32)used;
}

static void ctl_serve_conn(OsLocalConn *conn) {
    char line[CTL_LINE_MAX];
    i32 n = ctl_read_line(conn, line, sizeof(line));
    if (n <= 0) return;
    while (n > 0 && (line[n - 1] == '\r' || line[n - 1] == '\n')) line[--n] = '\0';
    char *reply = (char *)os_mem_alloc(CTL_REPLY_MAX);
    if (!reply) return;
    ctl_execute_line(line, reply, CTL_REPLY_MAX, 1);
    os_local_write_all(conn, reply, (usize)cstr_len(reply));
    os_local_write_all(conn, "\n", 1);
    os_mem_free(reply);
}

static void ctl_server_thread(void *arg) {
    (void)arg;
    while (!g_ctl.stop) {
        OsLocalConn *conn = os_local_server_accept(g_ctl.srv, 150);
        if (!conn) continue;
        ctl_serve_conn(conn);
        os_local_close(conn);
    }
}

static void ctl_stdio_thread(void *arg) {
    (void)arg;
    char line[CTL_LINE_MAX];
    u32 used = 0;
    char *reply = (char *)os_mem_alloc(CTL_REPLY_MAX);
    if (!reply) return;
    while (!g_ctl.stop && !g_ctl.quit) {
        char chunk[512];
        isize got = os_stdin_read(chunk, sizeof(chunk));
        if (got <= 0) break;
        for (isize i = 0; i < got; ++i) {
            char c = chunk[i];
            if (c == '\n') {
                line[used] = '\0';
                used = 0;
                i32 n = (i32)cstr_len(line);
                while (n > 0 && line[n - 1] == '\r') line[--n] = '\0';
                if (line[0]) {
                    ctl_execute_line(line, reply, CTL_REPLY_MAX, 1);
                    os_stdout_write(reply, (usize)cstr_len(reply));
                    os_stdout_write("\n", 1);
                    if (g_ctl.quit) break;
                }
            } else if (used + 1 < sizeof(line)) {
                line[used++] = c;
            }
        }
        if (g_ctl.quit) break;
    }
    os_mem_free(reply);
}

void treemap_ctl_init(const char *app_name, i32 headless, i32 stdio_mode,
                      i32 enabled, const char *socket_override) {
    if (g_ctl.mu) return;
    MemoryZeroStruct(&g_ctl);
    g_ctl.mu = os_mutex_create();
    g_ctl.cond = os_cond_create();
    if (!g_ctl.mu || !g_ctl.cond) return;
    g_ctl.enabled = enabled ? 1 : 0;
    g_ctl.stdio_mode = stdio_mode ? 1 : 0;
    g_ctl.headless = headless ? 1 : 0;
    if (!g_ctl.enabled && !g_ctl.stdio_mode) return;
    if (g_ctl.enabled) {
        if (socket_override && socket_override[0]) {
            cstr_fmt(g_ctl.sock_path, sizeof(g_ctl.sock_path), "%s", socket_override);
        } else {
            char dir[OS_PATH_MAX];
            if (os_app_data_dir(app_name && app_name[0] ? app_name : "treemap", dir, sizeof(dir))) {
                cstr_fmt(g_ctl.sock_path, sizeof(g_ctl.sock_path), "%s/ctl.sock", dir);
            }
        }
        if (g_ctl.sock_path[0]) {
            g_ctl.srv = os_local_server_open(g_ctl.sock_path, NULL);
            if (g_ctl.srv) {
                g_ctl.srv_thread = os_thread_spawn(ctl_server_thread, NULL);
                g_ctl.srv_thread_started = g_ctl.srv_thread != NULL;
            }
        }
    }
    if (g_ctl.stdio_mode) os_thread_spawn_detached(ctl_stdio_thread, NULL);
}

void treemap_ctl_shutdown(void) {
    if (!g_ctl.mu) return;
    g_ctl.stop = 1;
    if (g_ctl.srv) os_local_server_stop(g_ctl.srv);
    ctl_lock();
    if (g_ctl.cond) os_cond_broadcast(g_ctl.cond);
    ctl_unlock();
    if (g_ctl.srv_thread_started) os_thread_join(g_ctl.srv_thread);
    if (g_ctl.srv) os_local_server_close(g_ctl.srv);
    g_ctl.srv = NULL;
    /* The stdio thread may be blocked in os_stdin_read; leave it detached at exit. */
    if (g_ctl.enabled) {
        if (g_ctl.sock_path[0]) os_file_remove(g_ctl.sock_path);
    }
    if (g_ctl.mu) os_mutex_destroy(g_ctl.mu);
    if (g_ctl.cond) os_cond_destroy(g_ctl.cond);
    g_ctl.mu = NULL;
    g_ctl.cond = NULL;
}

i32 treemap_ctl_poll_ui(char *out, u32 cap, u64 *out_seq) {
    i32 got = 0;
    if (!g_ctl.mu || !out || cap == 0) return 0;
    ctl_lock();
    if (g_ctl.ui_has && !g_ctl.ui_delivered && !g_ctl.ui_answered) {
        cstr_fmt(out, cap, "%s", g_ctl.ui_line);
        if (out_seq) *out_seq = g_ctl.ui_seq;
        g_ctl.ui_delivered = 1;
        got = 1;
    }
    ctl_unlock();
    return got;
}

void treemap_ctl_answer(u64 seq, const char *json) {
    if (!g_ctl.mu) return;
    ctl_lock();
    if (g_ctl.ui_has && g_ctl.ui_seq == seq) {
        cstr_fmt(g_ctl.ui_reply, sizeof(g_ctl.ui_reply), "%s", json ? json : "");
        g_ctl.ui_answered = 1;
        g_ctl.ui_has = 0;
        g_ctl.ui_delivered = 0;
        g_ctl.dirty = 1;
        if (g_ctl.cond) os_cond_broadcast(g_ctl.cond);
    }
    ctl_unlock();
}

i32 treemap_ctl_has_pending(void) {
    i32 pending = 0;
    if (!g_ctl.mu) return 0;
    ctl_lock();
    pending = g_ctl.ui_has && !g_ctl.ui_answered;
    ctl_unlock();
    return pending;
}

i32 treemap_ctl_needs_redraw(void) {
    i32 dirty = 0;
    if (!g_ctl.mu) return 0;
    ctl_lock();
    dirty = g_ctl.dirty;
    g_ctl.dirty = 0;
    ctl_unlock();
    return dirty;
}

i32 treemap_ctl_quit_requested(void) {
    return g_ctl.quit;
}

void treemap_ctl_set_ui(const TreemapUiState *ui) {
    if (!ui) return;
    ctl_lock();
    g_ui_state = *ui;
    ctl_unlock();
}

i32 treemap_ctl_get_ui(TreemapUiState *out) {
    if (!out) return 0;
    if (!g_ctl.mu) {
        *out = g_ui_state;
        return g_ui_state.lens >= 0;
    }
    ctl_lock();
    *out = g_ui_state;
    i32 ok = g_ui_state.lens >= 0;
    ctl_unlock();
    return ok;
}

static i32 ctl_client_main(i32 argc, char **argv) {
    char line[CTL_LINE_MAX];
    line[0] = '\0';
    StrBuf sb = sb_from_buf(line, sizeof(line));
    for (i32 i = 0; i < argc; ++i) {
        if (cstr_eq(argv[i], "--json")) continue;
        if (sb.len > 0) sb_char(&sb, ' ');
        sb_cstr(&sb, argv[i]);
    }
    if (sb.len == 0) {
        char chunk[512];
        isize got = os_stdin_read(chunk, sizeof(chunk));
        if (got > 0) {
            usize n = (usize)got;
            if (n >= sizeof(line)) n = sizeof(line) - 1;
            MemoryCopy(line, chunk, n);
            line[n] = '\0';
            while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
        }
    }
    char dir[OS_PATH_MAX];
    char sock[OS_PATH_MAX];
    sock[0] = '\0';
    char env_sock[OS_PATH_MAX];
    if (os_env_get("FASTC_TREEMAP_CTL_SOCK", env_sock, sizeof(env_sock)) && env_sock[0]) {
        cstr_fmt(sock, sizeof(sock), "%s", env_sock);
    } else {
        if (!os_app_data_dir("treemap", dir, sizeof(dir))) {
            const char *msg = "{\"ok\":false,\"code\":\"no_state\",\"error\":\"cannot locate state directory\"}\n";
            os_stdout_write(msg, (usize)cstr_len(msg));
            return 1;
        }
        cstr_fmt(sock, sizeof(sock), "%s/ctl.sock", dir);
    }
    char err[128];
    OsLocalConn *conn = os_local_connect(sock, err, sizeof(err));
    if (!conn) {
        char msg[512];
        StrBuf m = sb_from_buf(msg, sizeof(msg));
        sb_cstr(&m, "{\"ok\":false,\"code\":\"connect\",\"error\":");
        j_quote(&m, "treemap is not running or control socket unavailable");
        sb_char(&m, '}');
        os_stdout_write(msg, (usize)cstr_len(msg));
        os_stdout_write("\n", 1);
        return 1;
    }
    os_local_write_all(conn, line, (usize)cstr_len(line));
    os_local_write_all(conn, "\n", 1);
    os_local_shutdown_write(conn);
    char reply[4096];
    static char acc[CTL_REPLY_MAX];
    u32 used = 0;
    for (u32 spin = 0; spin < 64 && used + 1 < sizeof(acc); ++spin) {
        isize n = os_local_read(conn, reply, sizeof(reply));
        if (n <= 0) break;
        usize take = (usize)n;
        if (used + take + 1 >= sizeof(acc)) take = sizeof(acc) - used - 1;
        MemoryCopy(acc + used, reply, take);
        u32 start = used;
        used += (u32)take;
        i32 saw_nl = 0;
        for (u32 k = start; k < used; ++k) {
            if (acc[k] == '\n') {
                saw_nl = 1;
                break;
            }
        }
        if (saw_nl) break;
    }
    os_local_close(conn);
    acc[used] = '\0';
    while (used > 0 && (acc[used - 1] == '\n' || acc[used - 1] == '\r')) acc[--used] = '\0';
    os_stdout_write(acc, used);
    os_stdout_write("\n", 1);
    return (acc[0] && cstr_find(acc, "\"ok\":true") != NULL) ? 0 : 1;
}

static i32 ctl_query_wait_ready(u32 timeout_ms) {
    const FileIndexAPI *idx = fs_index_api();
    i64 deadline = os_now_ms() + (i64)timeout_ms;
    u64 gen = idx->generation();
    for (u32 spin = 0; spin < 100000; ++spin) {
        const FileIndexSnapshot *snap = idx->acquire();
        if (snap) {
            i32 ready = (snap->flags & TM_INDEX_FLAG_COMPLETE) &&
                        !(snap->flags & TM_INDEX_FLAG_SCANNING) && snap->node_count > 0 &&
                        snap->root[0] != '\0';
            idx->release(snap);
            if (ready) return 1;
        }
        i64 remain = deadline - os_now_ms();
        if (remain <= 0) break;
        u32 wait_ms = (u32)(remain > 100 ? 100 : remain);
        idx->wait_generation(gen, wait_ms);
        gen = idx->generation();
    }
    return 0;
}

static i32 ctl_query_main(i32 argc, char **argv) {
    const char *root = NULL;
    u64 wait_ms = 15000;
    char line[CTL_LINE_MAX];
    line[0] = '\0';
    StrBuf sb = sb_from_buf(line, sizeof(line));
    for (i32 i = 0; i < argc; ++i) {
        if (cstr_eq(argv[i], "--root") && i + 1 < argc) {
            root = argv[++i];
        } else if (cstr_eq(argv[i], "--wait") && i + 1 < argc) {
            const char *end = NULL;
            u64 parsed = cstr_parse_u64_prefix(argv[i + 1], 10, &end);
            if (end && end != argv[i + 1]) wait_ms = parsed > 600000 ? 600000 : parsed;
            i++;
        } else if (cstr_eq(argv[i], "--json")) {
            continue;
        } else {
            if (sb.len > 0) sb_char(&sb, ' ');
            sb_cstr(&sb, argv[i]);
        }
    }
    if (!root || !root[0]) {
        const char *msg = "{\"ok\":false,\"code\":\"invalid\",\"error\":\"query requires --root DIR\"}\n";
        os_stdout_write(msg, (usize)cstr_len(msg));
        return 1;
    }
    fs_index_init("treemap");
    file_ops_init("treemap");
    preview_init();
    if (!fs_index_api()->set_root(root)) {
        const char *msg = "{\"ok\":false,\"code\":\"invalid_root\",\"error\":\"cannot open root directory\"}\n";
        os_stdout_write(msg, (usize)cstr_len(msg));
        preview_shutdown();
        file_ops_shutdown();
        fs_index_shutdown();
        return 1;
    }
    preview_set_root(fs_index_current_root());
    i32 ready = ctl_query_wait_ready((u32)wait_ms);
    file_ops_set_root(fs_index_current_root());
    if (!ready) {
        const FileIndexSnapshot *snap = fs_index_api()->acquire();
        StrBuf out = sb_from_buf(line, sizeof(line));
        sb_cstr(&out, "{\"ok\":false,\"code\":\"scan_timeout\",\"error\":\"index scan did not finish\",");
        sb_cstr(&out, "\"generation\":");
        sb_u64(&out, snap ? snap->generation : 0);
        sb_char(&out, '}');
        if (snap) fs_index_api()->release(snap);
        os_stdout_write(line, (usize)cstr_len(line));
        os_stdout_write("\n", 1);
        preview_shutdown();
        file_ops_shutdown();
        fs_index_shutdown();
        return 1;
    }
    if (sb.len == 0) sb_cstr(&sb, "status");
    if (cstr_starts_with(line, "status")) {
        i64 repo_deadline = os_now_ms() + 5000;
        while (preview_repo_busy() && os_now_ms() < repo_deadline) os_sleep_ms(5);
    }
    char *reply = (char *)os_mem_alloc(CTL_REPLY_MAX);
    if (!reply) {
        preview_shutdown();
        file_ops_shutdown();
        fs_index_shutdown();
        return 1;
    }
    ctl_execute_line(line, reply, CTL_REPLY_MAX, 0);
    os_stdout_write(reply, (usize)cstr_len(reply));
    os_stdout_write("\n", 1);
    i32 rc = cstr_find(reply, "\"ok\":true") ? 0 : 1;
    os_mem_free(reply);
    preview_shutdown();
    file_ops_shutdown();
    fs_index_shutdown();
    return rc;
}

i32 treemap_ctl_cli_main(i32 argc, char **argv) {
    if (argc < 2 || !argv[1]) return -1;
    if (cstr_eq(argv[1], "ctl")) return ctl_client_main(argc - 2, argv + 2);
    if (cstr_eq(argv[1], "query")) return ctl_query_main(argc - 2, argv + 2);
    return -1;
}
