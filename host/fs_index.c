#include "fs_index.h"
#include "os.h"

/* One coalescing worker. Only immutable snapshots cross the worker boundary. */
typedef struct {
    FileIndexSnapshot pub;
    FileIndexNode *nodes;
    char *names;
    u32 refs;
    i32 current;
} SnapBuf;

typedef struct {
    OsCond *cond;
    OsAsyncWorker *worker;
    SnapBuf *current;
    u64 generation;
    u64 token;
    u64 epoch;
    char root[TM_INDEX_ROOT_MAX];
    char focus[TM_INDEX_PATH_MAX];
    i32 stopping;
    i32 dirty;
    u64 publish_count;
} IndexState;

typedef struct {
    u64 token;
    char root[TM_INDEX_ROOT_MAX];
    char focus[TM_INDEX_PATH_MAX];
} ScanRequest;

static IndexState g_idx;
/* Process lifetime: a late release or waiter may straddle shutdown/re-init. */
static OsMutex *g_idx_mu;

static OsMutex *idx_mutex(void) {
    return __atomic_load_n(&g_idx_mu, __ATOMIC_ACQUIRE);
}

static void idx_lock(void) {
    os_mutex_lock(idx_mutex());
}

static void idx_unlock(void) {
    os_mutex_unlock(idx_mutex());
}

static void snap_free(SnapBuf *s) {
    if (!s) return;
    os_mem_free(s->nodes);
    os_mem_free(s->names);
    os_mem_free(s);
}

static SnapBuf *idx_alloc_snap(u32 node_cap, u32 names_cap) {
    SnapBuf *s = (SnapBuf *)os_mem_calloc(1, sizeof(SnapBuf));
    if (!s) return NULL;
    s->nodes = (FileIndexNode *)os_mem_calloc(node_cap ? node_cap : 1, sizeof(FileIndexNode));
    s->names = (char *)os_mem_calloc(1, names_cap ? names_cap : 2);
    if (!s->nodes || !s->names) {
        snap_free(s);
        return NULL;
    }
    s->pub.nodes = s->nodes;
    s->pub.names = s->names;
    return s;
}

static void idx_empty_root(SnapBuf *s, const char *root, u32 flags) {
    s->pub.flags = flags;
    s->pub.node_count = 1;
    s->pub.names_used = 1;
    s->pub.total_bytes = 0;
    s->names[0] = '\0';
    s->names[1] = '\0';
    s->nodes[0].parent = 0xffffffffu;
    s->nodes[0].first_child = 0xffffffffu;
    s->nodes[0].next_sibling = 0xffffffffu;
    s->nodes[0].name_off = 0;
    s->nodes[0].name_len = 0;
    s->nodes[0].flags = TM_NODE_DIR;
    if (flags & TM_INDEX_FLAG_ERROR) s->nodes[0].flags |= TM_NODE_ERROR | TM_NODE_TRUNCATED;
    cstr_fmt(s->pub.root, sizeof(s->pub.root), "%s", root ? root : "");
}

static const FileIndexSnapshot *idx_acquire(void) {
    if (!idx_mutex()) return NULL;
    idx_lock();
    SnapBuf *s = g_idx.current;
    if (s) s->refs++;
    const FileIndexSnapshot *pub = s ? &s->pub : NULL;
    idx_unlock();
    return pub;
}

static void idx_release(const FileIndexSnapshot *pub) {
    if (!pub) return;
    SnapBuf *s = (SnapBuf *)pub;
    idx_lock();
    if (s->refs > 0) s->refs--;
    if (s->refs == 0 && !s->current) {
        snap_free(s);
    }
    idx_unlock();
}

static void idx_swap_locked(SnapBuf *s) {
    SnapBuf *old = g_idx.current;
    g_idx.current = s;
    if (old) {
        old->current = 0;
        if (!old->refs) snap_free(old);
    }
    if (s) {
        s->pub.generation = ++g_idx.generation;
        s->current = 1;
        g_idx.publish_count++;
    }
    g_idx.dirty = s != NULL;
    os_cond_broadcast(g_idx.cond);
}

static i32 job_cancelled(const ScanRequest *req) {
    return __atomic_load_n(&g_idx.token, __ATOMIC_RELAXED) != req->token;
}

static u32 idx_node_path(const FileIndexSnapshot *snap, u32 node, char *out, u32 cap);

/* Scratch storage grows independently of the publication budgets. Keep
 * arithmetic representable, including the invalid index sentinel. */
enum {
    SCAN_NODE_LIMIT = 1u << 24,
    SCAN_NAME_LIMIT = 1u << 30,
};

#define NO_NODE 0xffffffffu

static void scan_error(SnapBuf *s, u32 dir) {
    s->nodes[dir].flags |= TM_NODE_TRUNCATED | TM_NODE_ERROR;
    s->pub.flags |= TM_INDEX_FLAG_TRUNCATED | TM_INDEX_FLAG_ERROR;
}

/* Sort contiguous sibling runs in place before any child is visited. The
 * text kernel sorts only string offsets and isn't linked into service tests. */
static i32 scan_before(const FileIndexNode *a, const FileIndexNode *b, const char *names) {
    if ((a->flags ^ b->flags) & TM_NODE_DIR) return a->flags & TM_NODE_DIR;
    return cstr_cmp(names + a->name_off, names + b->name_off) < 0;
}

static void scan_sort(FileIndexNode *a, u32 count, const char *names, const ScanRequest *req) {
    u32 start = count / 2;
    u32 end = count;
    while (end > 1) {
        if (job_cancelled(req)) return;
        u32 pos = 0;
        FileIndexNode key;
        if (start) {
            pos = --start;
            key = a[pos];
        } else {
            key = a[--end];
            a[end] = a[0];
        }
        while (pos < end / 2) {
            u32 child = pos * 2 + 1;
            if (child + 1 < end && scan_before(a + child, a + child + 1, names)) child++;
            if (!scan_before(&key, a + child, names)) break;
            a[pos] = a[child];
            pos = child;
        }
        a[pos] = key;
    }
}

static i32 scan_grow(SnapBuf *s, u32 *nodes, u32 *names, u32 len) {
    if (s->pub.node_count >= *nodes) {
        if (*nodes >= SCAN_NODE_LIMIT) return 0;
        u32 cap = *nodes * 2;
        FileIndexNode *p = os_mem_realloc(s->nodes, sizeof(*p) * cap);
        if (!p) return 0;
        s->nodes = p;
        s->pub.nodes = p;
        *nodes = cap;
    }
    if (len > *names - s->pub.names_used) {
        if (*names >= SCAN_NAME_LIMIT) return 0;
        u32 cap = *names * 2;
        char *p = os_mem_realloc(s->names, cap);
        if (!p) return 0;
        s->names = p;
        s->pub.names = p;
        *names = cap;
    }
    return 1;
}

static void scan_add_totals(FileIndexNode *p, const FileIndexNode *n) {
    if (p->bytes > 0xffffffffffffffffULL - n->bytes) p->bytes = 0xffffffffffffffffULL;
    else p->bytes += n->bytes;
    p->file_count += n->file_count;
    p->dir_count += n->dir_count + ((n->flags & TM_NODE_DIR) != 0);
}

/* Children appended to the tree double as a breadth-first work queue. */
static SnapBuf *scan_tree(const ScanRequest *req) {
    u32 nodes = 256;
    u32 names = 4096;
    SnapBuf *s = idx_alloc_snap(nodes, names);
    if (!s) return NULL;
    idx_empty_root(s, req->root, TM_INDEX_FLAG_COMPLETE);
    char path[TM_INDEX_PATH_MAX];
    u32 prefix = (u32)cstr_len(req->root);
    MemoryCopy(path, req->root, prefix);
    if (prefix && path[prefix - 1] != '/') path[prefix++] = '/';
    u32 depth = 0;
    u32 next_level = 1;
    i32 full = 0;
    for (u32 i = 0; i < s->pub.node_count && !full && !job_cancelled(req); i++) {
        if (i == next_level) {
            next_level = s->pub.node_count;
            depth++;
        }
        if (!(s->nodes[i].flags & TM_NODE_DIR)) continue;
        path[prefix] = 0;
        if (depth >= TM_INDEX_DEPTH_MAX ||
            (i && !idx_node_path(&s->pub, i, path + prefix, sizeof(path) - prefix))) {
            scan_error(s, i);
            continue;
        }
        OsDir *dir = os_dir_open(path);
        if (!dir) {
            scan_error(s, i);
            continue;
        }
        u32 first = s->pub.node_count;
        OsStat st;
        char name[1024];
        u32 seen = 0;
        while (!job_cancelled(req) && os_dir_next_stat(dir, name, sizeof(name), &st)) {
            if (++seen > SCAN_NODE_LIMIT) {
                scan_error(s, i);
                break;
            }
            if (st.is_symlink) continue;
            if (!st.exists || !name[0]) {
                scan_error(s, i);
                continue;
            }
            if (!st.is_file && !st.is_dir) continue;
            if (!i && st.is_file && cstr_eq(name, ".fastc-repetition.tsv")) continue;
            u32 len = (u32)cstr_len(name);
            if (!scan_grow(s, &nodes, &names, len + 1)) {
                scan_error(s, i);
                full = 1;
                break;
            }
            FileIndexNode *n = &s->nodes[s->pub.node_count++];
            MemoryZeroStruct(n);
            n->parent = i;
            n->first_child = NO_NODE;
            n->name_off = s->pub.names_used;
            n->name_len = (u16)len;
            MemoryCopy(s->names + n->name_off, name, len + 1);
            s->pub.names_used += len + 1;
            n->mtime_sec = st.mtime_sec > 0 ? (u64)st.mtime_sec : 0;
            if (st.is_dir) {
                n->flags = TM_NODE_DIR;
            } else {
                n->flags = st.is_executable ? TM_NODE_EXECUTABLE : 0;
                n->bytes = st.size;
                n->file_count = 1;
            }
        }
        os_dir_close(dir);
        if (first == s->pub.node_count) continue;
        scan_sort(s->nodes + first, s->pub.node_count - first, s->names, req);
        if (job_cancelled(req)) break;
        s->nodes[i].first_child = first;
        for (u32 j = first; j < s->pub.node_count; j++) {
            s->nodes[j].next_sibling = j + 1 < s->pub.node_count ? j + 1 : NO_NODE;
        }
    }
    for (u32 i = s->pub.node_count; i > 1 && !job_cancelled(req); i--) {
        FileIndexNode *n = &s->nodes[i - 1];
        scan_add_totals(&s->nodes[n->parent], n);
    }
    s->pub.total_bytes = s->nodes[0].bytes;
    return s;
}

static const char group_name[] = "Other files";

typedef struct {
    SnapBuf *src;
    SnapBuf *dst;
    u32 *source;
} Projection;

static u32 project_node(Projection *p, u32 parent, u32 src) {
    SnapBuf *s = p->dst;
    u32 id = s->pub.node_count++;
    p->source[id] = src;
    FileIndexNode *n = &s->nodes[id];
    if (src == NO_NODE) {
        n->flags = TM_NODE_GROUP;
        n->name_off = 1;
        n->name_len = sizeof(group_name) - 1;
        s->pub.flags |= TM_INDEX_FLAG_SUMMARIZED;
    } else {
        *n = p->src->nodes[src];
        MemoryCopy(s->names + s->pub.names_used, p->src->names + n->name_off, n->name_len + 1);
        n->name_off = s->pub.names_used;
        s->pub.names_used += n->name_len + 1;
    }
    n->parent = parent;
    n->first_child = NO_NODE;
    n->next_sibling = NO_NODE;
    return id;
}

/* Expand a directory only when every immediate directory and at least a
 * group for its files fit. Otherwise retain the real directory and totals.
 * A pre-published focus child is linked once, even for huge ancestor fanout. */
static void project_children(Projection *p, u32 parent, u32 kept) {
    FileIndexNode *nodes = p->src->nodes;
    SnapBuf *s = p->dst;
    u32 first = nodes[p->source[parent]].first_child;
    u32 skip = kept == NO_NODE ? NO_NODE : p->source[kept];
    u32 slots = TM_INDEX_MAX_NODES - s->pub.node_count;
    u32 bytes = TM_INDEX_NAMES_MAX - s->pub.names_used;
    u32 i = first;
    for (; i != NO_NODE; i = nodes[i].next_sibling) {
        if (i == skip) continue;
        u32 need = (u32)nodes[i].name_len + 1;
        i32 dir = nodes[i].flags & TM_NODE_DIR;
        if (!slots || (dir && need > bytes)) {
            s->nodes[parent].flags |= TM_NODE_SUMMARY;
            s->pub.flags |= TM_INDEX_FLAG_SUMMARIZED;
            return;
        }
        if (!dir) break;
        slots--;
        bytes -= need;
    }
    u32 *link = &s->nodes[parent].first_child;
    for (i = first; i != NO_NODE; i = nodes[i].next_sibling) {
        u32 child;
        if (i == skip) {
            child = kept;
        } else if (nodes[i].flags & TM_NODE_DIR) {
            child = project_node(p, parent, i);
        } else {
            u32 need = (u32)nodes[i].name_len + 1;
            if (need > bytes || (slots == 1 && nodes[i].next_sibling != NO_NODE)) {
                child = project_node(p, parent, NO_NODE);
                *link = child;
                for (; i != NO_NODE; i = nodes[i].next_sibling) {
                    scan_add_totals(&s->nodes[child], &nodes[i]);
                }
                return;
            }
            slots--;
            bytes -= need;
            child = project_node(p, parent, i);
        }
        *link = child;
        link = &s->nodes[child].next_sibling;
    }
    *link = NO_NODE;
}

static SnapBuf *scan_project(SnapBuf *src, const ScanRequest *req) {
    SnapBuf *s = idx_alloc_snap(TM_INDEX_MAX_NODES, TM_INDEX_NAMES_MAX);
    if (!s) return NULL;
    Projection p = {src, s, os_mem_alloc(sizeof(u32) * TM_INDEX_MAX_NODES)};
    if (!p.source) {
        snap_free(s);
        return NULL;
    }
    idx_empty_root(s, req->root, src->pub.flags);
    s->nodes[0] = src->nodes[0];
    s->nodes[0].first_child = NO_NODE;
    s->pub.total_bytes = src->pub.total_bytes;
    MemoryCopy(s->names + 1, group_name, sizeof(group_name));
    s->pub.names_used += sizeof(group_name);
    p.source[0] = 0;

    u32 chain[TM_INDEX_DEPTH_MAX + 1];
    u32 depth = 0;
    u32 focus = 0;
    if (fs_index_lookup(&src->pub, req->focus, &focus)) {
        if (!(src->nodes[focus].flags & TM_NODE_DIR)) focus = src->nodes[focus].parent;
        while (focus && depth < ArrayCount(chain)) {
            chain[depth++] = focus;
            focus = src->nodes[focus].parent;
        }
    }
    for (u32 i = 0; i < depth; i++) {
        s->nodes[i].first_child = project_node(&p, i, chain[depth - i - 1]);
    }
    /* Drain the focused subtree first, then backfill surrounding context. */
    u32 head = depth;
    for (u32 level = depth + 1; level && !job_cancelled(req); level--) {
        if (level <= depth) project_children(&p, level - 1, level);
        while (head < s->pub.node_count && !job_cancelled(req)) {
            if (s->nodes[head].flags & TM_NODE_DIR) project_children(&p, head, NO_NODE);
            head++;
        }
    }
    os_mem_free(p.source);
    return s;
}

static SnapBuf *scan_run(const ScanRequest *req) {
    u64 start = os_now_ns();
    SnapBuf *s = scan_tree(req);
    if (s && !job_cancelled(req) && (s->pub.node_count > TM_INDEX_MAX_NODES ||
                                     s->pub.names_used > TM_INDEX_NAMES_MAX)) {
        SnapBuf *out = scan_project(s, req);
        snap_free(s);
        s = out;
    }
    if (s) s->pub.scan_ms = (os_now_ns() - start) / 1000000ULL;
    return s;
}

static void scan_worker(const void *request, void *ctx) {
    (void)ctx;
    const ScanRequest *req = request;
    if (job_cancelled(req)) return;
    SnapBuf *out = scan_run(req);
    idx_lock();
    if (job_cancelled(req)) {
        snap_free(out);
    } else {
        if (!out) {
            out = idx_alloc_snap(1, 2);
            if (out) idx_empty_root(out, req->root, TM_INDEX_FLAG_COMPLETE |
                                    TM_INDEX_FLAG_ERROR | TM_INDEX_FLAG_TRUNCATED);
        }
        idx_swap_locked(out);
    }
    idx_unlock();
}

/* Rescans queue one follow-up without invalidating work in progress. Only
 * root/focus changes supersede a running scan, avoiding watcher starvation. */
static void idx_submit_locked(i32 supersede) {
    if (!g_idx.worker || !g_idx.root[0]) return;
    if (supersede) __atomic_add_fetch(&g_idx.token, 1, __ATOMIC_RELAXED);
    ScanRequest req = {0};
    req.token = __atomic_load_n(&g_idx.token, __ATOMIC_RELAXED);
    cstr_fmt(req.root, sizeof(req.root), "%s", g_idx.root);
    cstr_fmt(req.focus, sizeof(req.focus), "%s", g_idx.focus);
    os_worker_submit(g_idx.worker, &req);
    g_idx.dirty = 1;
}

static i32 idx_set_root(const char *root) {
    if (!idx_mutex() || !root || !root[0] || cstr_len(root) >= TM_INDEX_PATH_MAX) return 0;
    idx_lock();
    u64 epoch = g_idx.epoch;
    i32 ready = g_idx.worker != NULL;
    idx_unlock();
    if (!ready) return 0;
    char resolved[TM_INDEX_PATH_MAX];
    char cwd[TM_INDEX_PATH_MAX];
    char combined[TM_INDEX_PATH_MAX];
    const char *candidate = root;
    i32 absolute = root[0] == '/' || root[0] == '\\' || (root[0] && root[1] == ':');
    if (!absolute) {
        if (!os_cwd(cwd, sizeof(cwd))) return 0;
        if (cstr_fmt(combined, sizeof(combined), "%s/%s", cwd, root) >= sizeof(combined)) return 0;
        candidate = combined;
    }
    if (!os_path_realpath(candidate, resolved, sizeof(resolved))) {
        cstr_fmt(resolved, sizeof(resolved), "%s", candidate);
    }
    OsStat st;
    if (!os_stat(resolved, &st) || !st.is_dir) return 0;
    if (cstr_len(resolved) >= TM_INDEX_ROOT_MAX) return 0;

    idx_lock();
    if (!g_idx.worker || epoch != g_idx.epoch) {
        idx_unlock();
        return 0;
    }
    i32 changed = !cstr_eq(g_idx.root, resolved);
    if (changed) {
        SnapBuf *s = idx_alloc_snap(1, 2);
        if (!s) {
            idx_unlock();
            return 0;
        }
        idx_empty_root(s, resolved, TM_INDEX_FLAG_SCANNING);
        cstr_fmt(g_idx.root, sizeof(g_idx.root), "%s", resolved);
        g_idx.focus[0] = 0;
        idx_swap_locked(s);
    }
    idx_submit_locked(changed);
    idx_unlock();
    return 1;
}

static void idx_request_rescan(void) {
    if (!idx_mutex()) return;
    idx_lock();
    idx_submit_locked(0);
    idx_unlock();
}

static void idx_focus(const char *relpath) {
    if (!idx_mutex()) return;
    if (!relpath) relpath = "";
    if (cstr_len(relpath) >= TM_INDEX_PATH_MAX) return;
    idx_lock();
    if (g_idx.worker && g_idx.root[0] && !cstr_eq(relpath, g_idx.focus)) {
        cstr_fmt(g_idx.focus, sizeof(g_idx.focus), "%s", relpath);
        if (!g_idx.current || (g_idx.current->pub.flags & TM_INDEX_FLAG_SUMMARIZED) ||
            os_worker_busy(g_idx.worker)) idx_submit_locked(1);
    }
    idx_unlock();
}

static u64 idx_generation(void) {
    u64 gen = 0;
    if (!idx_mutex()) return 0;
    idx_lock();
    if (g_idx.worker) gen = g_idx.generation;
    idx_unlock();
    return gen;
}

static i32 idx_busy(void) {
    i32 busy = 0;
    if (!idx_mutex()) return 0;
    idx_lock();
    busy = g_idx.worker && os_worker_busy(g_idx.worker);
    idx_unlock();
    return busy;
}

static i32 idx_needs_redraw(void) {
    i32 dirty = 0;
    if (!idx_mutex()) return 0;
    idx_lock();
    dirty = g_idx.dirty;
    g_idx.dirty = 0;
    idx_unlock();
    return dirty;
}

static i32 idx_wait_generation(u64 since, u32 timeout_ms) {
    if (!idx_mutex()) return 0;
    i64 deadline = os_now_ms() + (i64)timeout_ms;
    idx_lock();
    u64 epoch = g_idx.epoch;
    while (g_idx.worker && epoch == g_idx.epoch && g_idx.generation <= since) {
        i64 remain = deadline - os_now_ms();
        if (remain <= 0 || !g_idx.cond) break;
        os_cond_wait_ms(g_idx.cond, idx_mutex(), (u32)remain);
    }
    i32 ok = g_idx.worker && epoch == g_idx.epoch && g_idx.generation > since;
    idx_unlock();
    return ok;
}

static u32 idx_node_path(const FileIndexSnapshot *snap, u32 node, char *out, u32 cap) {
    if (!snap || !out || cap == 0 || node >= snap->node_count) return 0;
    out[0] = 0;
    if (snap->nodes[node].flags & TM_NODE_GROUP) return 0;
    u32 stack[TM_INDEX_DEPTH_MAX + 2];
    u32 len = 0;
    u32 cur = node;
    while (cur != 0 && len < ArrayCount(stack)) {
        if (cur >= snap->node_count) return 0;
        stack[len++] = cur;
        cur = snap->nodes[cur].parent;
    }
    if (cur != 0) return 0;
    StrBuf sb = sb_from_buf(out, cap);
    for (u32 i = len; i > 0; --i) {
        const FileIndexNode *n = &snap->nodes[stack[i - 1]];
        if (n->name_len == 0) continue;
        if (sb.len > 0) {
            if (sb.len + 1 >= sb.cap) return 0;
            sb_char(&sb, '/');
        }
        if (sb.len + (u32)n->name_len >= sb.cap) return 0;
        sb_s8(&sb, s8_from_parts(snap->names + n->name_off, (isize)n->name_len));
    }
    return sb.len;
}

i32 fs_index_lookup(const FileIndexSnapshot *snap, const char *relpath, u32 *out_node);

static i32 idx_lookup_api(const FileIndexSnapshot *snap, const char *relpath, u32 *out_node) {
    return fs_index_lookup(snap, relpath, out_node);
}

static FileIndexAPI g_file_index_api = {
    .api_version = 1u,
    .struct_size = (u32)sizeof(FileIndexAPI),
    .acquire = idx_acquire,
    .release = idx_release,
    .set_root = idx_set_root,
    .request_rescan = idx_request_rescan,
    .generation = idx_generation,
    .busy = idx_busy,
    .needs_redraw = idx_needs_redraw,
    .wait_generation = idx_wait_generation,
    .node_path = idx_node_path,
    .lookup = idx_lookup_api,
    .focus = idx_focus,
};

const FileIndexAPI *fs_index_api(void) {
    return &g_file_index_api;
}

void fs_index_init(const char *app_name) {
    (void)app_name;
    if (!idx_mutex()) {
        OsMutex *mu = os_mutex_create();
        if (!mu) return;
        OsMutex *expected = NULL;
        if (!__atomic_compare_exchange_n(&g_idx_mu, &expected, mu, 0,
                                         __ATOMIC_RELEASE, __ATOMIC_RELAXED)) os_mutex_destroy(mu);
    }
    idx_lock();
    if (!g_idx.cond) g_idx.cond = os_cond_create();
    while (g_idx.stopping) os_cond_wait(g_idx.cond, idx_mutex());
    if (g_idx.cond && !g_idx.worker) {
        g_idx.worker = os_worker_create("File Index", sizeof(ScanRequest), scan_worker, NULL);
        if (g_idx.worker) {
            SnapBuf *s = idx_alloc_snap(1, 2);
            if (s) idx_empty_root(s, "", TM_INDEX_FLAG_COMPLETE);
            idx_swap_locked(s);
        }
    }
    idx_unlock();
}

void fs_index_shutdown(void) {
    if (!idx_mutex()) return;
    idx_lock();
    while (g_idx.stopping) os_cond_wait(g_idx.cond, idx_mutex());
    OsAsyncWorker *worker = g_idx.worker;
    if (worker) {
        g_idx.stopping = 1;
        g_idx.worker = NULL;
        g_idx.epoch++;
        __atomic_add_fetch(&g_idx.token, 1, __ATOMIC_RELAXED);
        g_idx.root[0] = 0;
        g_idx.focus[0] = 0;
        g_idx.publish_count = 0;
        idx_swap_locked(NULL);
        idx_unlock();
        os_worker_destroy(worker);
        idx_lock();
        g_idx.stopping = 0;
        os_cond_broadcast(g_idx.cond);
    }
    idx_unlock();
}

i32 fs_index_lookup(const FileIndexSnapshot *snap, const char *relpath, u32 *out_node) {
    if (!snap || !snap->node_count) return 0;
    u32 cur = 0;
    const char *p = relpath ? relpath : "";
    while (*p == '/') p++;
    while (*p) {
        const char *end = p;
        while (*end && *end != '/') end++;
        usize len = (usize)(end - p);
        if (len > 0) {
            if (len == 1 && p[0] == '.') {
                p = end;
                while (*p == '/') p++;
                continue;
            }
            if (len == 2 && p[0] == '.' && p[1] == '.') return 0;
            i32 found = 0;
            u32 child = snap->nodes[cur].first_child;
            u32 guard = 0;
            while (child != 0xffffffffu && child < snap->node_count && guard++ < snap->node_count) {
                const FileIndexNode *n = &snap->nodes[child];
                if (!(n->flags & TM_NODE_GROUP) && (usize)n->name_len == len &&
                    MemoryMatch(snap->names + n->name_off, p, len)) {
                    cur = child;
                    found = 1;
                    break;
                }
                child = n->next_sibling;
            }
            if (!found) return 0;
        }
        p = end;
        while (*p == '/') p++;
    }
    if (out_node) *out_node = cur;
    return 1;
}

u32 fs_index_node_path(const FileIndexSnapshot *snap, u32 node, char *out, u32 cap) {
    return idx_node_path(snap, node, out, cap);
}

u32 fs_index_node_name(const FileIndexSnapshot *snap, u32 node, char *out, u32 cap) {
    if (!snap || !out || cap == 0 || node >= snap->node_count) return 0;
    const FileIndexNode *n = &snap->nodes[node];
    u32 len = n->name_len < cap - 1 ? (u32)n->name_len : cap - 1;
    if (len > 0 && n->name_off + len <= snap->names_used) {
        MemoryCopy(out, snap->names + n->name_off, len);
    }
    out[len] = '\0';
    return len;
}

const char *fs_index_current_root(void) {
    static __thread char root_copy[TM_INDEX_ROOT_MAX];
    root_copy[0] = '\0';
    if (!idx_mutex()) return root_copy;
    idx_lock();
    cstr_fmt(root_copy, sizeof(root_copy), "%s", g_idx.root);
    idx_unlock();
    return root_copy;
}

i64 fs_index_publish_count(void) {
    i64 count = 0;
    if (!idx_mutex()) return 0;
    idx_lock();
    count = (i64)g_idx.publish_count;
    idx_unlock();
    return count;
}
