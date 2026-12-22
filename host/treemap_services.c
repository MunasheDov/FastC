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
static char g_watch_root[TM_INDEX_ROOT_MAX];
static OsFileStamp g_watch_stamp;
static i64 g_watch_check_ms;
static i32 g_watch_valid;
static OsDirWatch *g_watch;
static u64 g_watch_built_gen;
static i32 g_watch_attempted;
static char g_watch_attached_root[TM_INDEX_ROOT_MAX];
static u32 g_watch_prev_dirs;
static i32 g_watch_partial;
static u32 g_watch_poll_cursor;
static i64 g_watch_poll_ms;
static char g_default_root[OS_PATH_MAX];
static i32 g_default_root_ready;

enum {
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

static void svc_watch_close(void) {
    if (g_watch) {
        os_dir_watch_close(g_watch);
        g_watch = NULL;
    }
    g_watch_built_gen = 0;
    g_watch_attempted = 0;
    g_watch_attached_root[0] = '\0';
    g_watch_prev_dirs = 0;
    g_watch_partial = 0;
    g_watch_poll_cursor = 0;
    g_watch_poll_ms = 0;
}

/* Keeps the watcher attached to the current root across rescans; only
 * registers directories from the latest snapshot. Returns 1 when the watched
 * directory set changed, so the caller re-verifies with one more scan. */
static i32 svc_watch_ensure(const FileIndexSnapshot *snap) {
    if (!snap) return 0;
    i32 need_verify = 0;
    u32 dirs_total = snap->node_count ? snap->nodes[0].dir_count : 0;
    if (!g_watch_attempted || !cstr_eq(g_watch_attached_root, snap->root)) {
        svc_watch_close();
        g_watch_attempted = 1;
        cstr_fmt(g_watch_attached_root, sizeof(g_watch_attached_root), "%s", snap->root);
        if (snap->root[0]) g_watch = os_dir_watch_open(snap->root);
        g_watch_prev_dirs = dirs_total;
        if (snap->node_count > 1) need_verify = 1;
    } else if (g_watch_built_gen == snap->generation) {
        return 0;
    } else {
        if (dirs_total > g_watch_prev_dirs) need_verify = 1;
        g_watch_prev_dirs = dirs_total;
    }
    g_watch_built_gen = snap->generation;
    if (!snap->root[0] || !g_watch) {
        g_watch_partial = 1;
        return need_verify;
    }
    g_watch_partial = 0;
    u32 dirs = 0;
    for (u32 i = 1; i < snap->node_count; ++i) {
        const FileIndexNode *n = &snap->nodes[i];
        if (!(n->flags & TM_NODE_DIR) || (n->flags & TM_NODE_SYMLINK)) continue;
        if (dirs >= TM_WATCH_DIR_MAX) {
            g_watch_partial = 1;
            break;
        }
        char path[TM_INDEX_PATH_MAX];
        if (!svc_watch_path(snap, i, path, sizeof(path)) || !os_dir_watch_add(g_watch, path)) {
            g_watch_partial = 1;
            break;
        }
        dirs++;
    }
    return need_verify;
}

static i32 svc_watch_fallback_poll(const FileIndexSnapshot *snap, i64 now) {
    if (!snap || snap->node_count <= 1) return 0;
    if (now - g_watch_poll_ms < TM_WATCH_POLL_MS) return 0;
    g_watch_poll_ms = now;
    u32 total = snap->node_count;
    u32 budget = TM_WATCH_POLL_NODES < total ? TM_WATCH_POLL_NODES : total;
    i32 changed = 0;
    for (u32 step = 0; step < budget; ++step) {
        u32 idx = g_watch_poll_cursor + step;
        if (idx >= total) idx -= total;
        if (idx == 0) continue;
        const FileIndexNode *n = &snap->nodes[idx];
        if (n->name_len == 0) continue;
        char path[TM_INDEX_PATH_MAX];
        if (!svc_watch_path(snap, idx, path, sizeof(path))) continue;
        OsStat st;
        if (!os_stat(path, &st) || !st.exists) {
            changed = 1;
            break;
        }
        u64 mt = st.mtime_sec > 0 ? (u64)st.mtime_sec : 0;
        if (mt != n->mtime_sec || (!(n->flags & TM_NODE_DIR) && st.size != n->bytes)) {
            changed = 1;
            break;
        }
    }
    u32 next = g_watch_poll_cursor + budget;
    if (next >= total) next -= total;
    g_watch_poll_cursor = next;
    return changed;
}

static void svc_watch_refresh(void) {
    g_watch_valid = 0;
    svc_watch_close();
    const char *root = fs_index_current_root();
    if (!root || !root[0]) {
        g_watch_root[0] = '\0';
        return;
    }
    cstr_fmt(g_watch_root, sizeof(g_watch_root), "%s", root);
    if (os_file_stamp(root, &g_watch_stamp)) g_watch_valid = 1;
    g_watch_check_ms = os_now_ms();
}

static i32 svc_set_root(const char *root) {
    if (!g_services_ready || !root || !root[0]) return 0;
    if (!fs_index_api()->set_root(root)) return 0;
    const char *resolved = fs_index_current_root();
    file_ops_set_root(resolved);
    preview_set_root(resolved);
    svc_watch_refresh();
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
    i64 now = os_now_ms();
    if (g_watch_valid && now - g_watch_check_ms >= 300) {
        g_watch_check_ms = now;
        OsFileStamp stamp;
        if (os_file_stamp(g_watch_root, &stamp) && !os_file_stamp_eq(stamp, g_watch_stamp)) {
            g_watch_stamp = stamp;
            if (!fs_index_api()->busy()) {
                fs_index_api()->request_rescan();
                dirty = 1;
            }
        }
    }
    const FileIndexAPI *idx = fs_index_api();
    const FileIndexSnapshot *snap = idx->acquire();
    if (snap) {
        i32 changed = 0;
        if (svc_watch_ensure(snap)) changed = 1;
        if (g_watch && os_dir_watch_poll(g_watch) > 0) changed = 1;
        if (g_watch_partial && svc_watch_fallback_poll(snap, now)) changed = 1;
        idx->release(snap);
        if (changed) {
            idx->request_rescan();
            dirty = 1;
        }
    }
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
    g_watch_valid = 0;
    g_watch_root[0] = '\0';
    g_watch = NULL;
    g_watch_built_gen = 0;
    g_watch_attempted = 0;
    g_watch_attached_root[0] = '\0';
    g_watch_prev_dirs = 0;
    g_watch_partial = 0;
    g_watch_poll_cursor = 0;
    g_watch_poll_ms = 0;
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
    svc_watch_close();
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
