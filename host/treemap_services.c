#include "treemap_services.h"
#include "fs_index.h"
#include "file_ops.h"
#include "line_count.h"
#include "preview.h"
#include "app_store.h"
#include "treemap_ctl.h"
#include "os.h"

static TreemapServices g_services;
static i32 g_services_ready;
static OsThread *g_watch_thread;
static i32 g_watch_stop;
static char g_default_root[OS_PATH_MAX];
static i32 g_default_root_ready;

enum {
    TM_WATCH_TICK_MS = 50,
    TM_WATCH_QUIET_MS = 150,
    TM_WATCH_MAX_DELAY_MS = 1000,
    TM_WATCH_RETRY_MS = 5000,
    TM_WATCH_VERIFY_MS = 30000,
    TM_WATCH_DIR_MAX = 8192,
    TM_WATCH_POLL_MS = 300,
    TM_WATCH_POLL_NODES = 512,
};

static const char *svc_default_root(void);

/* ---- Folder browser and native folder picker ---- */
typedef struct {
    u32 token;
    char path[TM_BROWSE_PATH_MAX];
} TmBrowseReq;

typedef struct {
    char title[128];
    char start_dir[OS_PATH_MAX];
} TmPickReq;

static OsAsyncWorker *g_browse_worker;
static OsAsyncWorker *g_pick_worker;
static OsMutex *g_dialog_mu;
static TmBrowseView g_browse_view;
static u32 g_browse_rev;
static u32 g_browse_consumed_rev;
static u32 g_browse_token;
static i32 g_browse_has_view;
static u32 g_pick_token;
static i32 g_pick_state; /* 0 idle, 1 running, 2 selected, 3 unavailable, 4 cancelled */
static char g_pick_path[OS_PATH_MAX];

static void svc_dialog_lock(void) {
    if (g_dialog_mu) os_mutex_lock(g_dialog_mu);
}

static void svc_dialog_unlock(void) {
    if (g_dialog_mu) os_mutex_unlock(g_dialog_mu);
}

static i32 browse_ci_contains(const char *hay, const char *needle) {
    if (!needle || !needle[0]) return 1;
    usize nl = (usize)cstr_len(needle);
    for (const char *h = hay; h && *h; ++h) {
        usize i = 0;
        while (i < nl && h[i] &&
               ascii_lower((u8)h[i]) == ascii_lower((u8)needle[i])) i++;
        if (i == nl) return 1;
    }
    return 0;
}

static i32 browse_name_cmp(const char *a, const char *b) {
    while (*a && *b) {
        char ca = (char)ascii_lower((u8)*a);
        char cb = (char)ascii_lower((u8)*b);
        if (ca != cb) return ca < cb ? -1 : 1;
        a++;
        b++;
    }
    return *a == *b ? 0 : (*a ? 1 : -1);
}

static void browse_job(const void *raw_req, void *user_ctx) {
    (void)user_ctx;
    const TmBrowseReq *req = (const TmBrowseReq *)raw_req;
    if (!req) return;
    TmBrowseView v;
    MemoryZeroStruct(&v);
    char target[TM_BROWSE_PATH_MAX];
    cstr_fmt(target, sizeof(target), "%s", req->path);
    char scan_dir[TM_BROWSE_PATH_MAX];
    char prefix[TM_BROWSE_NAME_MAX];
    prefix[0] = '\0';
    scan_dir[0] = '\0';

    OsStat st;
    if (target[0] && os_stat(target, &st) && st.exists && st.is_dir) {
        char real[OS_PATH_MAX];
        if (os_path_realpath(target, real, sizeof(real)) && real[0]) {
            cstr_fmt(target, sizeof(target), "%s", real);
        }
        v.valid = 1;
        cstr_fmt(v.path, sizeof(v.path), "%s", target);
        cstr_fmt(v.dir, sizeof(v.dir), "%s", target);
        cstr_fmt(scan_dir, sizeof(scan_dir), "%s", target);
    } else {
        const char *slash = cstr_find_last_char(target, '/');
        if (slash) {
            usize dlen = (usize)(slash - target);
            if (dlen == 0) {
                cstr_fmt(scan_dir, sizeof(scan_dir), "/");
            } else if (dlen == 2 && target[1] == ':') {
                cstr_fmt(scan_dir, sizeof(scan_dir), "%c:/", target[0]);
            } else {
                if (dlen >= sizeof(scan_dir)) dlen = sizeof(scan_dir) - 1;
                MemoryCopy(scan_dir, target, dlen);
                scan_dir[dlen] = '\0';
            }
            cstr_fmt(prefix, sizeof(prefix), "%s", slash + 1);
        } else {
            cstr_fmt(scan_dir, sizeof(scan_dir), ".");
            cstr_fmt(prefix, sizeof(prefix), "%s", target);
        }
        cstr_fmt(v.path, sizeof(v.path), "%s", target);
        cstr_fmt(v.dir, sizeof(v.dir), "%s", scan_dir);
    }

    OsDir *d = scan_dir[0] ? os_dir_open(scan_dir) : NULL;
    if (d) {
        char ename[512];
        OsStat cst;
        u32 seen = 0;
        while (seen < 4096u && os_dir_next_stat(d, ename, sizeof(ename), &cst)) {
            seen++;
            if (ename[0] == '.' || !cst.exists) continue;
            if (cst.is_dir) {
                v.dir_count++;
                if (v.count < TM_BROWSE_MAX && (v.valid || browse_ci_contains(ename, prefix))) {
                    cstr_fmt(v.entries[v.count], sizeof(v.entries[0]), "%s", ename);
                    v.is_dir[v.count] = 1;
                    v.count++;
                }
            } else if (cst.is_file) {
                v.file_count++;
            }
        }
        os_dir_close(d);
    }
    for (u32 i = 1; i < v.count; ++i) {
        char key[TM_BROWSE_NAME_MAX];
        cstr_fmt(key, sizeof(key), "%s", v.entries[i]);
        u32 j = i;
        while (j > 0 && browse_name_cmp(v.entries[j - 1], key) > 0) {
            cstr_fmt(v.entries[j], sizeof(v.entries[j]), "%s", v.entries[j - 1]);
            v.is_dir[j] = v.is_dir[j - 1];
            j--;
        }
        cstr_fmt(v.entries[j], sizeof(v.entries[j]), "%s", key);
        v.is_dir[j] = 1;
    }

    svc_dialog_lock();
    if (req->token == g_browse_token) {
        g_browse_rev++;
        if (g_browse_rev == 0) g_browse_rev = 1;
        v.revision = g_browse_rev;
        g_browse_view = v;
        g_browse_has_view = 1;
    }
    svc_dialog_unlock();
}

static void svc_browse_normalize(const char *in, char *out, usize cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!in) in = "";
    while (*in == ' ' || *in == '\t') in++;
    usize len = (usize)cstr_len(in);
    while (len > 0 && (in[len - 1] == ' ' || in[len - 1] == '\t')) len--;
    if (len >= 2 && ((in[0] == '"' && in[len - 1] == '"') || (in[0] == '\'' && in[len - 1] == '\''))) {
        in++;
        len -= 2;
    }
    if (len == 0) {
        const char *root = fs_index_current_root();
        if (!root || !root[0]) root = svc_default_root();
        cstr_fmt(out, cap, "%s", root ? root : "");
        return;
    }
    char buf[TM_BROWSE_PATH_MAX];
    usize n = len < sizeof(buf) - 1 ? len : sizeof(buf) - 1;
    MemoryCopy(buf, in, n);
    buf[n] = '\0';
    for (usize i = 0; buf[i]; ++i) {
        if (buf[i] == '\\') buf[i] = '/';
    }
    if (buf[0] == '~' && (buf[1] == '/' || buf[1] == '\0')) {
        char home[OS_PATH_MAX];
        home[0] = '\0';
        if (!os_env_get("HOME", home, sizeof(home)) || !home[0]) {
            os_env_get("USERPROFILE", home, sizeof(home));
        }
        cstr_fmt(out, cap, "%s%s", home, buf + 1);
        return;
    }
    i32 absolute = buf[0] == '/' || (buf[0] && buf[1] == ':');
    if (absolute) {
        cstr_fmt(out, cap, "%s", buf);
    } else {
        const char *root = fs_index_current_root();
        if (!root || !root[0]) root = svc_default_root();
        cstr_fmt(out, cap, "%s/%s", root ? root : "", buf);
    }
    usize olen = (usize)cstr_len(out);
    while (olen > 1 && out[olen - 1] == '/' && !(olen == 3 && out[1] == ':')) {
        out[olen - 1] = '\0';
        olen--;
    }
}

static void svc_browse_dir(const char *path) {
    if (!g_browse_worker) return;
    TmBrowseReq req;
    MemoryZeroStruct(&req);
    svc_browse_normalize(path, req.path, sizeof(req.path));
    svc_dialog_lock();
    g_browse_token++;
    if (g_browse_token == 0) g_browse_token = 1;
    req.token = g_browse_token;
    svc_dialog_unlock();
    os_worker_submit(g_browse_worker, &req);
}

static u32 svc_browse_revision(void) {
    u32 rev = 0;
    svc_dialog_lock();
    rev = g_browse_rev;
    svc_dialog_unlock();
    return rev;
}

static i32 svc_browse_get(TmBrowseView *out) {
    if (!out) return 0;
    i32 ok = 0;
    svc_dialog_lock();
    if (g_browse_has_view) {
        *out = g_browse_view;
        g_browse_consumed_rev = g_browse_rev;
        ok = 1;
    }
    svc_dialog_unlock();
    return ok;
}

static void picker_job(const void *raw_req, void *user_ctx) {
    (void)user_ctx;
    const TmPickReq *req = (const TmPickReq *)raw_req;
    if (!req) return;
    char picked[OS_PATH_MAX];
    picked[0] = '\0';
    OsPickResult r = os_pick_folder_dialog(req->title, req->start_dir,
                                           picked, sizeof(picked));
    svc_dialog_lock();
    if (g_pick_state == 1) {
        if (r == OS_PICK_SELECTED && picked[0]) {
            cstr_fmt(g_pick_path, sizeof(g_pick_path), "%s", picked);
            g_pick_state = 2;
        } else if (r == OS_PICK_CANCELLED) {
            g_pick_state = 4;
        } else {
            g_pick_state = 3;
        }
    }
    svc_dialog_unlock();
}

static i32 svc_pick_folder_start(const char *title, const char *start_dir) {
    if (!g_pick_worker) return 0;
    svc_dialog_lock();
    if (g_pick_state == 1) {
        svc_dialog_unlock();
        return 1;
    }
    g_pick_token++;
    if (g_pick_token == 0) g_pick_token = 1;
    TmPickReq req;
    MemoryZeroStruct(&req);
    cstr_fmt(req.title, sizeof(req.title), "%s", title && title[0] ? title : "Open Folder");
    cstr_fmt(req.start_dir, sizeof(req.start_dir), "%s", start_dir ? start_dir : "");
    g_pick_state = 1;
    g_pick_path[0] = '\0';
    svc_dialog_unlock();
    os_worker_submit(g_pick_worker, &req);
    return 1;
}

static i32 svc_pick_folder_poll(char *out, u32 cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    i32 state = 0;
    svc_dialog_lock();
    state = g_pick_state;
    if (state == 2) {
        cstr_fmt(out, cap, "%s", g_pick_path);
        g_pick_state = 0;
    } else if (state == 3 || state == 4) {
        g_pick_state = 0;
    }
    svc_dialog_unlock();
    return state;
}

static i32 svc_watch_path(const FileIndexSnapshot *snap, u32 node, char *out, u32 cap) {
    if (!snap || !out || cap == 0) return 0;
    char rel[TM_INDEX_PATH_MAX];
    rel[0] = '\0';
    if (node != 0) {
        if (fs_index_node_path(snap, node, rel, sizeof(rel)) == 0 || rel[0] == '\0') return 0;
    }
    const char *root = snap->root;
    usize root_len = (usize)cstr_len(root);
    usize rel_len = (usize)cstr_len(rel);
    if (root_len == 0) return 0;
    usize sep = (root[root_len - 1] == '/' || root[root_len - 1] == '\\') ? 0 : 1;
    if (root_len + sep + rel_len + 1 > cap) return 0;
    MemoryCopy(out, root, root_len);
    if (sep) out[root_len] = '/';
    MemoryCopy(out + root_len + sep, rel, rel_len);
    out[root_len + sep + rel_len] = '\0';
    return 1;
}

/* Owned entirely by the watcher thread. No snapshot survives a tick. */
typedef struct {
    char root[TM_INDEX_ROOT_MAX];
    OsStat stat;
    OsDirWatch *handle;
    u64 generation;
    u64 coverage;
    u32 cursor;
    b32 partial;
    b32 retry_registration;
    i64 retry_ms;
    i64 poll_ms;
    i64 verify_ms;
    i64 quiet_ms;
    i64 deadline_ms;
} TmWatch;

static void svc_watch_close(TmWatch *w) {
    if (w->handle) os_dir_watch_close(w->handle);
    w->handle = NULL;
    w->generation = 0;
    w->coverage = 0;
    w->retry_ms = 0;
}

#ifndef _WIN32
/* Hash registered paths, not counts or node indices: a rename, replacement
 * or a different subset fitting the budget also needs a post-attach scan. */
static b32 svc_watch_register(TmWatch *w, const FileIndexSnapshot *snap, i64 now) {
    u64 coverage = FNV1A_64_OFFSET;
    u32 dirs = 0;
    w->retry_registration = 0;
    b32 partial = (snap->flags & (TM_INDEX_FLAG_TRUNCATED | TM_INDEX_FLAG_SUMMARIZED)) != 0;
    for (u32 i = 1; i < snap->node_count; ++i) {
        const FileIndexNode *n = &snap->nodes[i];
        if (!(n->flags & TM_NODE_DIR) || (n->flags & (TM_NODE_SYMLINK | TM_NODE_GROUP))) continue;
        if (__atomic_load_n(&g_watch_stop, __ATOMIC_RELAXED)) return 0;
        if (dirs++ >= TM_WATCH_DIR_MAX) {
            partial = 1;
            break;
        }
        char path[TM_INDEX_PATH_MAX];
        if (!svc_watch_path(snap, i, path, sizeof(path)) || !os_dir_watch_add(w->handle, path)) {
            partial = 1;
            w->retry_registration = 1;
            continue;
        }
        coverage = fnv1a_bytes(coverage, path, cstr_len(path) + 1);
    }
    b32 changed = w->coverage != coverage;
    w->coverage = coverage;
    w->generation = snap->generation;
    w->partial = partial;
    w->retry_ms = now + TM_WATCH_RETRY_MS;
    return changed;
}
#endif

static b32 svc_watch_fallback_poll(TmWatch *w, const FileIndexSnapshot *snap) {
    u32 total = snap->node_count;
    if (total <= 1) return 0;
    u32 budget = TM_WATCH_POLL_NODES < total ? TM_WATCH_POLL_NODES : total;
    for (u32 step = 0; step < budget; ++step) {
        if (__atomic_load_n(&g_watch_stop, __ATOMIC_RELAXED)) break;
        if (w->cursor >= total) w->cursor = 0;
        u32 idx = w->cursor++;
        const FileIndexNode *n = &snap->nodes[idx];
        if (!idx || !n->name_len || (n->flags & (TM_NODE_GROUP | TM_NODE_SYMLINK))) continue;
        char path[TM_INDEX_PATH_MAX];
        if (!svc_watch_path(snap, idx, path, sizeof(path))) continue;
        OsStat st;
        if (!os_lstat(path, &st) || !st.exists || st.is_symlink) return 1;
        u64 mt = st.mtime_sec > 0 ? (u64)st.mtime_sec : 0;
        if (mt != n->mtime_sec || st.is_dir != !!(n->flags & TM_NODE_DIR) ||
            (!st.is_dir && st.size != n->bytes)) return 1;
    }
    return 0;
}

static b32 svc_watch_tick(TmWatch *w, const FileIndexSnapshot *snap, i64 now) {
    b32 changed = 0;
    if (!cstr_eq(w->root, snap->root)) {
        svc_watch_close(w);
        MemoryZeroStruct(w);
        cstr_fmt(w->root, sizeof(w->root), "%s", snap->root);
        changed = 1;
    }
    if (!w->root[0]) return 0;
    b32 poll = now >= w->poll_ms;
    if (poll) {
        w->poll_ms = now + TM_WATCH_POLL_MS;
        OsStat st = {0};
        if (!os_stat(w->root, &st) || !st.is_dir) st.exists = 0;
        if (st.exists != w->stat.exists || (st.exists &&
            (st.dev != w->stat.dev || st.ino != w->stat.ino))) {
            svc_watch_close(w);
            changed = 1;
        } else if (st.exists && (st.mtime_sec != w->stat.mtime_sec ||
                                 st.mtime_nsec != w->stat.mtime_nsec)) {
            changed = 1;
        }
        w->stat = st;
    }
    if (!w->stat.exists) return changed;
    if (w->handle) {
        /* Negative means the attachment itself can no longer be trusted. */
        i32 event = os_dir_watch_poll(w->handle);
        if (event) changed = 1;
        if (event < 0) svc_watch_close(w);
    }
    if (!w->handle && now >= w->retry_ms) {
        w->handle = os_dir_watch_open(w->root);
        w->retry_ms = now + TM_WATCH_RETRY_MS;
        w->partial = !w->handle;
        if (w->handle) changed = 1;
    }
#ifndef _WIN32
    if (w->handle && (w->generation != snap->generation || (w->retry_registration && now >= w->retry_ms))) {
        if (svc_watch_register(w, snap, now)) changed = 1;
    }
#endif
    /* A bounded stat sweep cannot see every same-second edit or descendants
     * folded into summaries. Verify periodically only for incomplete watches. */
    if (!w->partial || changed) w->verify_ms = now + TM_WATCH_VERIFY_MS;
    if (w->partial && poll && !(snap->flags & TM_INDEX_FLAG_SCANNING) && !fs_index_api()->busy()) {
        if (now >= w->verify_ms || svc_watch_fallback_poll(w, snap)) {
            w->verify_ms = now + TM_WATCH_VERIFY_MS;
            changed = 1;
        }
    }
    return changed;
}

static void svc_watch_thread(void *arg) {
    (void)arg;
    TmWatch w = {0};
    const FileIndexAPI *idx = fs_index_api();
    while (!__atomic_load_n(&g_watch_stop, __ATOMIC_RELAXED)) {
        const FileIndexSnapshot *snap = idx->acquire();
        if (snap) {
            b32 changed = svc_watch_tick(&w, snap, os_now_ms());
            u64 generation = snap->generation;
            idx->release(snap);
            if (__atomic_load_n(&g_watch_stop, __ATOMIC_RELAXED)) break;
            i64 now = os_now_ms();
            if (changed) {
                if (!w.deadline_ms) w.deadline_ms = now + TM_WATCH_MAX_DELAY_MS;
                w.quiet_ms = now + TM_WATCH_QUIET_MS;
            }
            /* Never discard a change because a scan is active. Bound the
             * debounce delay during sustained writes and keep the last edge. */
            if (w.deadline_ms && (now >= w.quiet_ms || now >= w.deadline_ms) &&
                !idx->busy() && idx->generation() == generation) {
                idx->request_rescan();
                w.deadline_ms = 0;
            }
        }
        os_sleep_ms(TM_WATCH_TICK_MS);
    }
    svc_watch_close(&w);
}

static i32 svc_set_root(const char *root) {
    if (!g_services_ready || !root || !root[0]) return 0;
    if (!fs_index_api()->set_root(root)) return 0;
    const char *resolved = fs_index_current_root();
    file_ops_set_root(resolved);
    preview_set_root(resolved);
    return 1;
}

static const char *svc_current_root(void) {
    return fs_index_current_root();
}

static const char *svc_default_root(void) {
    if (!g_default_root_ready) {
        g_default_root[0] = '\0';
        if (!os_cwd(g_default_root, sizeof(g_default_root)) || !g_default_root[0]) {
            if (!os_env_get("HOME", g_default_root, sizeof(g_default_root)) || !g_default_root[0]) {
                if (!os_env_get("USERPROFILE", g_default_root, sizeof(g_default_root))) g_default_root[0] = '\0';
            }
        }
        g_default_root_ready = 1;
    }
    return g_default_root;
}

static i32 svc_can_launch(const char *relpath) {
    return file_ops_can_launch(relpath);
}

static void svc_publish_ui(const TreemapUiState *ui) {
    treemap_ctl_set_ui(ui);
}

static i32 svc_get_ui(TreemapUiState *out) {
    return treemap_ctl_get_ui(out);
}

static i32 svc_needs_redraw(void) {
    i32 dirty = 0;
    if (fs_index_api()->needs_redraw()) dirty = 1;
    if (file_ops_needs_redraw()) dirty = 1;
    if (line_count_needs_redraw()) dirty = 1;
    preview_poll();
    if (preview_needs_redraw()) dirty = 1;
    if (treemap_ctl_needs_redraw()) dirty = 1;
    if (g_browse_worker && os_worker_busy(g_browse_worker)) dirty = 1;
    if (g_pick_worker && os_worker_busy(g_pick_worker)) dirty = 1;
    svc_dialog_lock();
    if (g_browse_has_view && g_browse_rev != g_browse_consumed_rev) dirty = 1;
    if (g_pick_state != 0) dirty = 1;
    svc_dialog_unlock();
    return dirty;
}

static i32 svc_quit_requested(void) {
    return treemap_ctl_quit_requested();
}

const TreemapServices *treemap_services_api(void) {
    return g_services_ready ? &g_services : NULL;
}

void treemap_services_init(const char *app_name, i32 headless, i32 stdio_mode,
                           i32 ctl_enabled, const char *socket_override) {
    if (g_services_ready) return;
    if (!app_name || !app_name[0]) app_name = "treemap";
    MemoryZeroStruct(&g_services);
    app_store_init(app_name);
    fs_index_init(app_name);
    __atomic_store_n(&g_watch_stop, 0, __ATOMIC_RELAXED);
    g_watch_thread = os_thread_spawn(svc_watch_thread, NULL);
    file_ops_init(app_name);
    line_count_init();
    preview_init();
    treemap_ctl_init(app_name, headless, stdio_mode, ctl_enabled, socket_override);

    g_dialog_mu = os_mutex_create();
    g_browse_worker = os_worker_create("TreemapBrowse", sizeof(TmBrowseReq), browse_job, NULL);
    if (!headless) {
        g_pick_worker = os_worker_create("TreemapPicker", sizeof(TmPickReq), picker_job, NULL);
    }
    g_browse_rev = 0;
    g_browse_consumed_rev = 0;
    g_browse_token = 0;
    g_browse_has_view = 0;
    g_pick_token = 0;
    g_pick_state = 0;
    g_pick_path[0] = '\0';

    g_services.api_version = TM_SERVICES_API_VERSION;
    g_services.struct_size = (u32)sizeof(TreemapServices);
    g_services.files = fs_index_api();
    g_services.ops = file_ops_api();
    g_services.lines = line_count_api();
    g_services.preview = preview_api();
    g_services.store = app_store_api();
    g_services.set_root = svc_set_root;
    g_services.current_root = svc_current_root;
    g_services.default_root = svc_default_root;
    g_services.can_launch = svc_can_launch;
    g_services.poll_control = treemap_ctl_poll_ui;
    g_services.answer_control = treemap_ctl_answer;
    g_services.control_pending = treemap_ctl_has_pending;
    g_services.needs_redraw = svc_needs_redraw;
    g_services.quit_requested = svc_quit_requested;
    g_services.publish_ui = svc_publish_ui;
    g_services.get_ui = svc_get_ui;
    g_services.browse_dir = svc_browse_dir;
    g_services.browse_revision = svc_browse_revision;
    g_services.browse_get = svc_browse_get;
    g_services.pick_folder_start = svc_pick_folder_start;
    g_services.pick_folder_poll = svc_pick_folder_poll;
    g_services_ready = 1;
}

void treemap_services_shutdown(void) {
    if (!g_services_ready) return;
    g_services_ready = 0;
    if (g_browse_worker) {
        os_worker_destroy(g_browse_worker);
        g_browse_worker = NULL;
    }
    if (g_pick_worker) {
        os_worker_destroy(g_pick_worker);
        g_pick_worker = NULL;
    }
    if (g_dialog_mu) {
        os_mutex_destroy(g_dialog_mu);
        g_dialog_mu = NULL;
    }
    treemap_ctl_shutdown();
    preview_shutdown();
    file_ops_shutdown();
    line_count_shutdown();
    __atomic_store_n(&g_watch_stop, 1, __ATOMIC_RELAXED);
    if (g_watch_thread) os_thread_join(g_watch_thread);
    g_watch_thread = NULL;
    fs_index_shutdown();
    app_store_shutdown();
    MemoryZeroStruct(&g_services);
}

i32 treemap_services_needs_redraw(void) {
    return svc_needs_redraw();
}

i32 treemap_services_quit_requested(void) {
    return svc_quit_requested();
}

i32 treemap_services_cli(i32 argc, char **argv) {
    return treemap_ctl_cli_main(argc, argv);
}
