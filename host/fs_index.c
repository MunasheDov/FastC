#include "fs_index.h"
#include "os.h"

/* Bounded asynchronous directory index. All scanning happens on detached
 * worker threads; UI/control threads only take short-lived references to
 * immutable published snapshots. */

typedef struct {
    FileIndexSnapshot pub;
    FileIndexNode *nodes;
    char *names;
    u32 refs;
    i32 current;
} SnapBuf;

typedef struct {
    OsMutex *mu;
    OsCond *cond;
    SnapBuf *current;
    u64 generation;
    volatile u64 token;
    char root[TM_INDEX_ROOT_MAX];
    i32 root_valid;
    i32 scan_active;
    i32 rescan_pending;
    i32 dirty;
    u64 publish_count;
} IndexState;

typedef struct {
    char name[512];
    u64 bytes;
    u64 mtime_sec;
    u16 flags;
} ScanChild;

typedef struct {
    u64 token;
    char root[TM_INDEX_PATH_MAX];
    u32 node_cap;
    u32 names_cap;
    FileIndexNode *nodes;
    char *names;
    u32 node_count;
    u32 names_used;
    u32 flags;
    volatile i32 cancel;
    u64 start_ns;
} ScanJob;

static IndexState g_idx;
static i32 g_idx_ready;

static void idx_start_scan(const char *root);

static void snap_free(SnapBuf *s) {
    if (!s) return;
    os_mem_free(s->nodes);
    os_mem_free(s->names);
    os_mem_free(s);
}

static void idx_lock(void) {
    if (g_idx.mu) os_mutex_lock(g_idx.mu);
}

static void idx_unlock(void) {
    if (g_idx.mu) os_mutex_unlock(g_idx.mu);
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
    cstr_fmt(s->pub.root, sizeof(s->pub.root), "%s", root ? root : "");
}

static const FileIndexSnapshot *idx_acquire(void) {
    if (!g_idx_ready) return NULL;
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

static SnapBuf *idx_swap_locked(SnapBuf *s) {
    s->pub.generation = ++g_idx.generation;
    s->current = 1;
    SnapBuf *old = g_idx.current;
    g_idx.current = s;
    if (old) {
        old->current = 0;
        if (old->refs == 0) {
            snap_free(old);
            old = NULL;
        }
    }
    g_idx.dirty = 1;
    g_idx.publish_count++;
    if (g_idx.cond) os_cond_broadcast(g_idx.cond);
    return old;
}

static void idx_publish(SnapBuf *s) {
    if (!s) return;
    if (!g_idx_ready) {
        snap_free(s);
        return;
    }
    idx_lock();
    idx_swap_locked(s);
    idx_unlock();
}

static void idx_publish_if_token(SnapBuf *s, u64 token, i32 *out_published) {
    if (out_published) *out_published = 0;
    if (!s) return;
    if (!g_idx_ready) {
        snap_free(s);
        return;
    }
    idx_lock();
    if (__atomic_load_n(&g_idx.token, __ATOMIC_RELAXED) != token) {
        idx_unlock();
        snap_free(s);
        return;
    }
    idx_swap_locked(s);
    if (out_published) *out_published = 1;
    idx_unlock();
}

static void idx_publish_empty(const char *root, u32 flags) {
    SnapBuf *s = idx_alloc_snap(1, 2);
    if (!s) return;
    idx_empty_root(s, root, flags);
    idx_publish(s);
}

static i32 job_cancelled(const ScanJob *job) {
    if (__atomic_load_n(&job->cancel, __ATOMIC_RELAXED)) return 1;
    return __atomic_load_n(&g_idx.token, __ATOMIC_RELAXED) != job->token;
}

static u32 scan_path_for(const ScanJob *job, u32 node, char *out, u32 cap) {
    u32 stack_nodes[TM_INDEX_DEPTH_MAX + 2];
    u32 stack_len = 0;
    u32 cur = node;
    while (cur != 0 && cur != 0xffffffffu && stack_len < ArrayCount(stack_nodes)) {
        if (cur >= job->node_count) return 0;
        stack_nodes[stack_len++] = cur;
        cur = job->nodes[cur].parent;
    }
    StrBuf sb = sb_from_buf(out, cap);
    sb_cstr(&sb, job->root);
    for (u32 i = stack_len; i > 0; --i) {
        const FileIndexNode *n = &job->nodes[stack_nodes[i - 1]];
        if (n->name_len == 0) continue;
        if (sb.len + 1 + (u32)n->name_len >= sb.cap) return 0;
        sb_char(&sb, '/');
        sb_s8(&sb, s8_from_parts(job->names + n->name_off, (isize)n->name_len));
    }
    return sb.len;
}

static void scan_add_node(ScanJob *job, u32 parent, const char *name, u32 name_len,
                          u64 bytes, u64 mtime_sec, u16 flags) {
    if (job->node_count >= job->node_cap || job->names_used + name_len + 1 > job->names_cap) {
        job->flags |= TM_INDEX_FLAG_TRUNCATED;
        return;
    }
    u32 node = job->node_count++;
    u32 name_off = job->names_used;
    MemoryCopy(job->names + name_off, name, name_len);
    job->names[name_off + name_len] = '\0';
    job->names_used += name_len + 1;

    FileIndexNode *n = &job->nodes[node];
    n->parent = parent;
    n->first_child = 0xffffffffu;
    n->name_off = name_off;
    n->name_len = (u16)name_len;
    n->flags = flags;
    n->bytes = bytes;
    n->mtime_sec = mtime_sec;
    n->file_count = 0;
    n->dir_count = 0;
    if (!(flags & TM_NODE_DIR) && !(flags & TM_NODE_SYMLINK)) n->file_count = 1;

    FileIndexNode *p = &job->nodes[parent];
    n->next_sibling = p->first_child;
    p->first_child = node;
}

static void scan_job_run(ScanJob *job) {
    job->start_ns = os_now_ns();
    FileIndexNode *root = &job->nodes[0];
    root->parent = 0xffffffffu;
    root->first_child = 0xffffffffu;
    root->next_sibling = 0xffffffffu;
    root->flags = TM_NODE_DIR;
    job->node_count = 1;
    job->names_used = 1;
    job->names[0] = '\0';

    u32 *queue = (u32 *)os_mem_alloc(sizeof(u32) * (job->node_cap ? job->node_cap : 1));
    ScanChild *children = (ScanChild *)os_mem_alloc(sizeof(ScanChild) * TM_INDEX_CHILDREN_MAX);
    if (!queue || !children) {
        os_mem_free(queue);
        os_mem_free(children);
        job->flags |= TM_INDEX_FLAG_TRUNCATED;
        return;
    }

    u32 head = 0;
    u32 tail = 0;
    queue[tail++] = 0;
    char dir_path[TM_INDEX_PATH_MAX];

    while (head < tail) {
        if (job_cancelled(job)) break;
        u32 node = queue[head++];
        if (node >= job->node_count) continue;
        FileIndexNode *dir_node = &job->nodes[node];
        if (dir_node->flags & TM_NODE_SYMLINK) continue;
        u32 depth = 0;
        for (u32 cur = node; cur != 0 && cur != 0xffffffffu; ) {
            if (cur >= job->node_count) break;
            cur = job->nodes[cur].parent;
            depth++;
            if (depth > TM_INDEX_DEPTH_MAX) break;
        }
        if (depth >= TM_INDEX_DEPTH_MAX) {
            dir_node->flags |= TM_NODE_TRUNCATED;
            job->flags |= TM_INDEX_FLAG_TRUNCATED;
            continue;
        }
        if (scan_path_for(job, node, dir_path, sizeof(dir_path)) == 0) {
            dir_node->flags |= TM_NODE_ERROR;
            continue;
        }
        OsDir *dir = os_dir_open(dir_path);
        if (!dir) {
            dir_node->flags |= TM_NODE_ERROR;
            continue;
        }
        u32 child_count = 0;
        b32 enumerate = 1;
        while (enumerate) {
            if ((child_count & 63u) == 0u && job_cancelled(job)) break;
            char name[512];
            OsStat st;
            if (!os_dir_next_stat(dir, name, sizeof(name), &st)) break;
            if (child_count >= TM_INDEX_CHILDREN_MAX) {
                job->flags |= TM_INDEX_FLAG_TRUNCATED;
                dir_node->flags |= TM_NODE_TRUNCATED;
                break;
            }
            usize name_len = cstr_len(name);
            if (name_len == 0 || name_len >= sizeof(children[0].name)) {
                job->flags |= TM_INDEX_FLAG_TRUNCATED;
                continue;
            }
            i32 is_symlink = st.is_symlink != 0;
            i32 is_dir = st.is_dir != 0 && !is_symlink;
            i32 is_file = st.is_file != 0 && !is_symlink;
            if (is_symlink || (!is_dir && !is_file)) continue;
            if (is_dir && name[0] == '.') continue;
            if (node == 0 && cstr_eq(name, ".fastc-repetition.tsv")) continue;
            MemoryCopy(children[child_count].name, name, name_len + 1);
            children[child_count].bytes = is_file ? st.size : 0;
            children[child_count].mtime_sec = st.mtime_sec > 0 ? (u64)st.mtime_sec : 0;
            children[child_count].flags = is_dir ? TM_NODE_DIR
                : (is_symlink ? TM_NODE_SYMLINK
                              : (st.is_executable ? TM_NODE_EXECUTABLE : 0));
            child_count++;
        }
        os_dir_close(dir);
        if (job_cancelled(job)) break;

        for (u32 ci = 1; ci < child_count; ++ci) {
            ScanChild key = children[ci];
            u32 j = ci;
            i32 key_dir = (key.flags & TM_NODE_DIR) != 0;
            while (j > 0) {
                i32 prev_dir = (children[j - 1].flags & TM_NODE_DIR) != 0;
                i32 after = (key_dir != prev_dir) ? (key_dir > prev_dir)
                                                  : (cstr_cmp(key.name, children[j - 1].name) < 0);
                if (!after) break;
                children[j] = children[j - 1];
                j--;
            }
            children[j] = key;
        }

        for (u32 ci = 0; ci < child_count; ++ci) {
            if (job_cancelled(job)) break;
            u32 before = job->node_count;
            scan_add_node(job, node, children[ci].name,
                          (u32)cstr_len(children[ci].name), children[ci].bytes,
                          children[ci].mtime_sec, children[ci].flags);
            if (job->node_count == before) {
                if (job->flags & TM_INDEX_FLAG_TRUNCATED) break;
                continue;
            }
            u32 child = before;
            if (children[ci].flags & TM_NODE_DIR) {
                if (tail < job->node_cap) {
                    queue[tail++] = child;
                } else {
                    job->nodes[child].flags |= TM_NODE_TRUNCATED;
                    job->flags |= TM_INDEX_FLAG_TRUNCATED;
                }
            }
        }
    }

    os_mem_free(queue);
    os_mem_free(children);
    if (job_cancelled(job)) return;

    for (u32 i = job->node_count; i > 1; --i) {
        u32 idx = i - 1;
        FileIndexNode *n = &job->nodes[idx];
        if (n->parent == 0xffffffffu || n->parent >= job->node_count) continue;
        FileIndexNode *p = &job->nodes[n->parent];
        if (p->bytes > 0xffffffffffffffffULL - n->bytes) p->bytes = 0xffffffffffffffffULL;
        else p->bytes += n->bytes;
        u32 nf = n->file_count;
        u32 nd = n->dir_count + ((n->flags & TM_NODE_DIR) ? 1u : 0u);
        if (p->file_count > 0xffffffffu - nf) p->file_count = 0xffffffffu;
        else p->file_count += nf;
        if (p->dir_count > 0xffffffffu - nd) p->dir_count = 0xffffffffu;
        else p->dir_count += nd;
    }
    job->flags |= TM_INDEX_FLAG_COMPLETE;
}

static SnapBuf *scan_job_materialize(const ScanJob *job) {
    SnapBuf *out = (SnapBuf *)os_mem_calloc(1, sizeof(SnapBuf));
    if (!out) return NULL;
    out->nodes = (FileIndexNode *)os_mem_alloc(sizeof(FileIndexNode) * (job->node_count ? job->node_count : 1));
    out->names = (char *)os_mem_alloc(job->names_used ? job->names_used : 1);
    if (!out->nodes || !out->names) {
        snap_free(out);
        return NULL;
    }
    MemoryCopy(out->nodes, job->nodes, sizeof(FileIndexNode) * job->node_count);
    MemoryCopy(out->names, job->names, job->names_used);
    out->pub.nodes = out->nodes;
    out->pub.names = out->names;
    out->pub.flags = job->flags;
    out->pub.node_count = job->node_count;
    out->pub.names_used = job->names_used;
    out->pub.total_bytes = job->nodes[0].bytes;
    out->pub.scan_ms = (os_now_ns() - job->start_ns) / 1000000ULL;
    cstr_fmt(out->pub.root, sizeof(out->pub.root), "%s", job->root);
    return out;
}

static void scan_thread_entry(void *arg) {
    ScanJob *job = (ScanJob *)arg;
    if (!job) return;
    u64 token = job->token;
    scan_job_run(job);
    SnapBuf *out = NULL;
    if (!job_cancelled(job)) out = scan_job_materialize(job);
    os_mem_free(job->nodes);
    os_mem_free(job->names);
    os_mem_free(job);

    i32 published = 0;
    if (out) idx_publish_if_token(out, token, &published);
    if (!published) return;

    char root_copy[TM_INDEX_ROOT_MAX];
    root_copy[0] = '\0';
    i32 rescan = 0;
    idx_lock();
    if (__atomic_load_n(&g_idx.token, __ATOMIC_RELAXED) == token) {
        g_idx.scan_active = 0;
        rescan = g_idx.rescan_pending;
        g_idx.rescan_pending = 0;
        if (rescan) cstr_fmt(root_copy, sizeof(root_copy), "%s", g_idx.root);
    }
    idx_unlock();
    if (rescan && root_copy[0]) idx_start_scan(root_copy);
}

static void idx_start_scan(const char *root) {
    ScanJob *job = (ScanJob *)os_mem_calloc(1, sizeof(ScanJob));
    if (!job) return;
    idx_lock();
    if (!g_idx_ready) {
        idx_unlock();
        os_mem_free(job);
        return;
    }
    u64 token = __atomic_load_n(&g_idx.token, __ATOMIC_RELAXED) + 1u;
    __atomic_store_n(&g_idx.token, token, __ATOMIC_RELAXED);
    job->token = token;
    cstr_fmt(job->root, sizeof(job->root), "%s", root);
    job->node_cap = TM_INDEX_MAX_NODES;
    job->names_cap = TM_INDEX_NAMES_MAX;
    g_idx.scan_active = 1;
    g_idx.dirty = 1;
    idx_unlock();

    job->nodes = (FileIndexNode *)os_mem_calloc(job->node_cap, sizeof(FileIndexNode));
    job->names = (char *)os_mem_calloc(1, job->names_cap);
    if (!job->nodes || !job->names) {
        os_mem_free(job->nodes);
        os_mem_free(job->names);
        os_mem_free(job);
        idx_lock();
        g_idx.scan_active = 0;
        g_idx.dirty = 1;
        idx_unlock();
        return;
    }
    if (!os_thread_spawn_detached(scan_thread_entry, job)) {
        os_mem_free(job->nodes);
        os_mem_free(job->names);
        os_mem_free(job);
        idx_lock();
        g_idx.scan_active = 0;
        g_idx.dirty = 1;
        idx_unlock();
    }
}

static i32 idx_set_root(const char *root) {
    if (!g_idx_ready || !root || !root[0]) return 0;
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

    char old_root[TM_INDEX_ROOT_MAX];
    i32 same = 0;
    i32 active = 0;
    old_root[0] = '\0';
    idx_lock();
    cstr_fmt(old_root, sizeof(old_root), "%s", g_idx.root);
    same = g_idx.root_valid && cstr_eq(old_root, resolved);
    active = g_idx.scan_active;
    if (!same) {
        cstr_fmt(g_idx.root, sizeof(g_idx.root), "%s", resolved);
        g_idx.root_valid = 1;
        g_idx.rescan_pending = 0;
    }
    if (same && active) {
        g_idx.rescan_pending = 1;
        idx_unlock();
        return 1;
    }
    idx_unlock();

    if (!same) idx_publish_empty(resolved, TM_INDEX_FLAG_SCANNING);
    idx_start_scan(resolved);
    return 1;
}

static void idx_request_rescan(void) {
    if (!g_idx_ready) return;
    char root_copy[TM_INDEX_ROOT_MAX];
    i32 active = 0;
    idx_lock();
    if (!g_idx.root_valid) {
        idx_unlock();
        return;
    }
    cstr_fmt(root_copy, sizeof(root_copy), "%s", g_idx.root);
    active = g_idx.scan_active;
    if (active) {
        g_idx.rescan_pending = 1;
        idx_unlock();
        return;
    }
    idx_unlock();
    idx_start_scan(root_copy);
}

static u64 idx_generation(void) {
    u64 gen = 0;
    if (!g_idx_ready) return 0;
    idx_lock();
    gen = g_idx.generation;
    idx_unlock();
    return gen;
}

static i32 idx_busy(void) {
    i32 busy = 0;
    if (!g_idx_ready) return 0;
    idx_lock();
    busy = g_idx.scan_active;
    idx_unlock();
    return busy;
}

static i32 idx_needs_redraw(void) {
    i32 dirty = 0;
    if (!g_idx_ready) return 0;
    idx_lock();
    dirty = g_idx.dirty;
    g_idx.dirty = 0;
    idx_unlock();
    return dirty;
}

static i32 idx_wait_generation(u64 since, u32 timeout_ms) {
    if (!g_idx_ready) return 0;
    i64 deadline = os_now_ms() + (i64)timeout_ms;
    idx_lock();
    while (g_idx.generation <= since) {
        i64 remain = deadline - os_now_ms();
        if (remain <= 0 || !g_idx.cond) break;
        os_cond_wait_ms(g_idx.cond, g_idx.mu, (u32)remain);
    }
    i32 ok = g_idx.generation > since;
    idx_unlock();
    return ok;
}

static u32 idx_node_path(const FileIndexSnapshot *snap, u32 node, char *out, u32 cap) {
    if (!snap || !out || cap == 0 || node >= snap->node_count) return 0;
    u32 stack[TM_INDEX_DEPTH_MAX + 2];
    u32 len = 0;
    u32 cur = node;
    while (cur != 0 && len < ArrayCount(stack)) {
        if (cur >= snap->node_count) return 0;
        stack[len++] = cur;
        cur = snap->nodes[cur].parent;
    }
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
};

const FileIndexAPI *fs_index_api(void) {
    return &g_file_index_api;
}

void fs_index_init(const char *app_name) {
    (void)app_name;
    if (g_idx_ready) return;
    MemoryZeroStruct(&g_idx);
    g_idx.mu = os_mutex_create();
    g_idx.cond = os_cond_create();
    if (!g_idx.mu || !g_idx.cond) {
        if (g_idx.mu) os_mutex_destroy(g_idx.mu);
        if (g_idx.cond) os_cond_destroy(g_idx.cond);
        g_idx.mu = NULL;
        g_idx.cond = NULL;
        return;
    }
    g_idx_ready = 1;
    idx_publish_empty("", TM_INDEX_FLAG_COMPLETE);
}

void fs_index_shutdown(void) {
    if (!g_idx_ready) return;
    idx_lock();
    u64 token = __atomic_load_n(&g_idx.token, __ATOMIC_RELAXED) + 1u;
    __atomic_store_n(&g_idx.token, token, __ATOMIC_RELAXED);
    g_idx.root_valid = 0;
    SnapBuf *cur = g_idx.current;
    g_idx.current = NULL;
    if (cur) {
        cur->current = 0;
        if (cur->refs == 0) {
            snap_free(cur);
            cur = NULL;
        }
    }
    idx_unlock();
    if (g_idx.mu) os_mutex_destroy(g_idx.mu);
    if (g_idx.cond) os_cond_destroy(g_idx.cond);
    g_idx.mu = NULL;
    g_idx.cond = NULL;
    g_idx_ready = 0;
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
                if ((usize)n->name_len == len &&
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
    static char root_copy[TM_INDEX_ROOT_MAX];
    root_copy[0] = '\0';
    if (!g_idx_ready) return root_copy;
    idx_lock();
    cstr_fmt(root_copy, sizeof(root_copy), "%s", g_idx.root);
    idx_unlock();
    return root_copy;
}

i64 fs_index_publish_count(void) {
    i64 count = 0;
    if (!g_idx_ready) return 0;
    idx_lock();
    count = (i64)g_idx.publish_count;
    idx_unlock();
    return count;
}
