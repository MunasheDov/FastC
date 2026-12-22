#include "line_count.h"
#include "fs_index.h"
#include "os.h"

/* Off-thread line counting for the active file-index snapshot. Reads are
 * chunked, per-file and total budgets are bounded, and stale generations are
 * discarded when the index changes during a scan. */

typedef struct {
    u64 generation;
} LcReq;

static OsAsyncWorker *g_lc_worker;
static OsMutex *g_lc_mu;
static volatile i32 g_lc_cancel;
static u32 g_lc_work[TM_INDEX_MAX_NODES];
static u32 g_lc_pub[TM_INDEX_MAX_NODES];
static u64 g_lc_pub_gen;
static u32 g_lc_pub_count;
static u64 g_lc_rev;
static u64 g_lc_seen_rev;
static u64 g_lc_running_gen;
static u64 g_lc_pending_gen;
static i32 g_lc_ready;

static void lc_lock(void) {
    if (g_lc_mu) os_mutex_lock(g_lc_mu);
}

static void lc_unlock(void) {
    if (g_lc_mu) os_mutex_unlock(g_lc_mu);
}

static u32 lc_count_file(const char *path, u64 bytes, u64 budget, u64 *read_out) {
    if (read_out) *read_out = 0;
    if (!path || bytes == 0) return 0;
    if (budget == 0) return TM_LINE_UNKNOWN;
    u64 limit = bytes;
    if (limit > (u64)TM_LINE_MAX_FILE_BYTES) limit = TM_LINE_MAX_FILE_BYTES;
    if (limit > budget) limit = budget;
    if (limit == 0) return TM_LINE_UNKNOWN;
    u8 buf[64 * 1024];
    u64 off = 0;
    u64 total_read = 0;
    u32 lines = 0;
    i32 last_nl = 0;
    i32 saw_any = 0;
    while (off < limit) {
        u64 remain = limit - off;
        usize want = (usize)(remain < (u64)sizeof(buf) ? remain : (u64)sizeof(buf));
        usize got = 0;
        if (!os_file_read_range(path, off, buf, want, &got) || got == 0) break;
        saw_any = 1;
        off += got;
        total_read += got;
        for (usize i = 0; i < got; ++i) {
            u8 ch = buf[i];
            if (ch == 0) {
                if (read_out) *read_out = total_read;
                return 0;
            }
            if (ch == '\n') {
                lines++;
                last_nl = 1;
            } else {
                last_nl = 0;
            }
        }
    }
    if (read_out) *read_out = total_read;
    if (!saw_any) return TM_LINE_UNKNOWN;
    if (!last_nl) lines++;
    return lines;
}

static void lc_job(const void *raw_req, void *user_ctx) {
    (void)user_ctx;
    const LcReq *req = (const LcReq *)raw_req;
    if (!req) return;
    u64 want = req->generation;
    const FileIndexSnapshot *snap = fs_index_api()->acquire();
    if (!snap) return;
    u64 gen = snap->generation;
    lc_lock();
    if (g_lc_pending_gen == want) g_lc_pending_gen = 0;
    g_lc_running_gen = gen;
    lc_unlock();
    if (want != gen) {
        lc_lock();
        if (g_lc_running_gen == gen) g_lc_running_gen = 0;
        lc_unlock();
        fs_index_api()->release(snap);
        return;
    }

    u32 count = snap->node_count;
    if (count > TM_INDEX_MAX_NODES) count = TM_INDEX_MAX_NODES;
    for (u32 i = 0; i < count; ++i) g_lc_work[i] = TM_LINE_UNKNOWN;
    char root[TM_INDEX_ROOT_MAX];
    cstr_fmt(root, sizeof(root), "%s", snap->root);
    u64 budget = TM_LINE_TOTAL_BYTES;
    u32 files = 0;
    i32 aborted = 0;
    for (u32 i = 1; i < count; ++i) {
        if ((i & 31u) == 0u) {
            if (__atomic_load_n(&g_lc_cancel, __ATOMIC_RELAXED)) {
                aborted = 1;
                break;
            }
            if (fs_index_api()->generation() != gen) {
                aborted = 1;
                break;
            }
        }
        u16 flags = snap->nodes[i].flags;
        if (flags & (TM_NODE_DIR | TM_NODE_SYMLINK)) continue;
        if (files >= (u32)TM_LINE_MAX_FILES || budget == 0) continue;
        files++;
        char rel[TM_INDEX_PATH_MAX];
        if (!fs_index_node_path(snap, i, rel, sizeof(rel))) continue;
        char full[OS_PATH_MAX];
        usize rlen = (usize)cstr_len(root);
        if (rlen > 0 && root[rlen - 1] == '/') {
            cstr_fmt(full, sizeof(full), "%s%s", root, rel);
        } else {
            cstr_fmt(full, sizeof(full), "%s/%s", root, rel);
        }
        u64 used = 0;
        u32 lines = lc_count_file(full, snap->nodes[i].bytes, budget, &used);
        if (used >= budget) budget = 0;
        else budget -= used;
        g_lc_work[i] = lines;
    }
    fs_index_api()->release(snap);

    lc_lock();
    if (g_lc_running_gen == gen) g_lc_running_gen = 0;
    if (g_lc_pending_gen == want) g_lc_pending_gen = 0;
    if (!aborted && !__atomic_load_n(&g_lc_cancel, __ATOMIC_RELAXED) &&
        fs_index_api()->generation() == gen) {
        MemoryCopy(g_lc_pub, g_lc_work, (usize)count * sizeof(u32));
        g_lc_pub_gen = gen;
        g_lc_pub_count = count;
        g_lc_rev++;
    }
    lc_unlock();
}

static void lc_request(void) {
    if (!g_lc_ready || !g_lc_worker) return;
    u64 gen = fs_index_api()->generation();
    if (gen == 0) return;
    LcReq req;
    req.generation = gen;
    i32 submit = 0;
    lc_lock();
    if (gen != g_lc_running_gen && gen != g_lc_pub_gen && gen != g_lc_pending_gen) {
        g_lc_pending_gen = gen;
        submit = 1;
    }
    lc_unlock();
    if (submit) os_worker_submit(g_lc_worker, &req);
}

static u64 lc_revision(void) {
    u64 rev = 0;
    lc_lock();
    rev = g_lc_rev;
    lc_unlock();
    return rev;
}

static i32 lc_running(void) {
    i32 run = 0;
    lc_lock();
    run = (g_lc_running_gen != 0 || g_lc_pending_gen != 0) ? 1 : 0;
    lc_unlock();
    return run;
}

static i32 lc_copy(u32 *out, u32 cap, u64 *out_generation, u32 *out_count, i32 *out_running) {
    i32 ok = 0;
    u64 gen = 0;
    u32 count = 0;
    i32 run = 0;
    lc_lock();
    run = (g_lc_running_gen != 0 || g_lc_pending_gen != 0) ? 1 : 0;
    if (g_lc_pub_gen != 0) {
        gen = g_lc_pub_gen;
        count = g_lc_pub_count;
        if (out && cap > 0) {
            u32 n = count < cap ? count : cap;
            MemoryCopy(out, g_lc_pub, (usize)n * sizeof(u32));
        }
        g_lc_seen_rev = g_lc_rev;
        ok = 1;
    }
    lc_unlock();
    if (out_generation) *out_generation = gen;
    if (out_count) *out_count = count;
    if (out_running) *out_running = run;
    return ok;
}

static i32 lc_needs_redraw(void) {
    i32 dirty = 0;
    lc_lock();
    if (g_lc_rev != g_lc_seen_rev || g_lc_running_gen != 0 || g_lc_pending_gen != 0) dirty = 1;
    lc_unlock();
    return dirty;
}

static LineCountAPI g_line_count_api = {
    .api_version = 1u,
    .struct_size = (u32)sizeof(LineCountAPI),
    .request = lc_request,
    .revision = lc_revision,
    .copy = lc_copy,
    .running = lc_running,
};

const LineCountAPI *line_count_api(void) {
    return &g_line_count_api;
}

i32 line_count_needs_redraw(void) {
    return g_lc_ready ? lc_needs_redraw() : 0;
}

void line_count_init(void) {
    if (g_lc_ready) return;
    MemoryZero(g_lc_work, sizeof(g_lc_work));
    MemoryZero(g_lc_pub, sizeof(g_lc_pub));
    g_lc_mu = os_mutex_create();
    g_lc_pub_gen = 0;
    g_lc_pub_count = 0;
    g_lc_rev = 0;
    g_lc_seen_rev = 0;
    g_lc_running_gen = 0;
    g_lc_pending_gen = 0;
    __atomic_store_n(&g_lc_cancel, 0, __ATOMIC_RELAXED);
    g_lc_worker = os_worker_create("TreemapLines", sizeof(LcReq), lc_job, NULL);
    g_lc_ready = 1;
}

void line_count_shutdown(void) {
    if (!g_lc_ready) return;
    g_lc_ready = 0;
    __atomic_store_n(&g_lc_cancel, 1, __ATOMIC_RELAXED);
    if (g_lc_worker) {
        os_worker_destroy(g_lc_worker);
        g_lc_worker = NULL;
    }
    if (g_lc_mu) {
        os_mutex_destroy(g_lc_mu);
        g_lc_mu = NULL;
    }
    g_lc_pub_gen = 0;
    g_lc_pub_count = 0;
    g_lc_running_gen = 0;
    g_lc_pending_gen = 0;
}
