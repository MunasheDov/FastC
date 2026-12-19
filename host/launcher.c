#include "host_internal.h"
#include "os.h"

/* Host Control Registry, Structured Event Log, and App Switcher/Launcher.
 * Zero "Something went wrong" errors: every failure records an exact title + detail
 * and appends a timestamped entry to the Host Event Log visible both in the X11
 * Host Control Panel overlay (Ctrl+Alt+P) and in ManagerC via HostAPI.control. */
typedef char AppPath[sizeof g_rt.app_dir];
enum { RECENT_MAX = 16 };
static AppPath *entries, pending, active;
static int count, capacity, recent_count, visible, skip_resume, pending_fresh;
static char state_dir[OS_PATH_MAX];
static char last_err_title[96];
static char last_err_detail[HOST_ERR_DETAIL_MAX];
static HostEventEntry event_ring[HOST_EVENT_MAX];
static u32 event_head, event_count_live, event_total_seq;
static u32 control_rev = 1;
static char preview_path[HOST_PREVIEW_PATH_MAX];
static char preview_name[64];
static int  preview_is_active;
static int  preview_generation;
static char preview_err[HOST_ERR_DETAIL_MAX];
static double next_save;

static const char *path_basename(const char *path) {
    if (!path || !*path) return "";
    const char *slash = cstr_find_last_char(path, '/');
    return (slash && slash[1]) ? (slash + 1) : path;
}

static void bump_rev(void) {
    control_rev++;
    if (control_rev == 0) control_rev = 1;
    g_rt.force_redraw = 1;
}

void host_log_event(HostLogLevel level, const char *category, const char *fmt, ...) {
    char msg[HOST_EVENT_MSG_MAX];
    msg[0] = '\0';
    if (fmt && *fmt) {
        va_list ap;
        va_start(ap, fmt);
        cstr_vfmt(msg, sizeof(msg), fmt, ap);
        va_end(ap);
    }
    /* Normalize newlines in single-line event messages into " | ". */
    for (usize i = 0; msg[i]; ++i) {
        if (msg[i] == '\r' || msg[i] == '\n') msg[i] = ' ';
    }
    u32 idx = event_head;
    event_head = (event_head + 1u) % (u32)HOST_EVENT_MAX;
    if (event_count_live < (u32)HOST_EVENT_MAX) event_count_live++;
    event_total_seq++;
    HostEventEntry *e = &event_ring[idx];
    MemoryZero(e, sizeof(*e));
    e->seq = (u64)event_total_seq;
    e->time_sec = g_rt.start_time_ns
        ? (f64)(platform_now_ns() - g_rt.start_time_ns) * 1e-9
        : platform_now_sec();
    e->level = (u8)level;
    s8_copy_z(s8_from_cstr(category && *category ? category : "host"), e->category, sizeof(e->category));
    s8_copy_z(s8_from_cstr(msg), e->message, sizeof(e->message));
    bump_rev();
}

void host_set_last_error(const char *title, const char *detail) {
    s8_copy_z(s8_from_cstr(title && *title ? title : "Host Error"), last_err_title, sizeof(last_err_title));
    s8_copy_z(s8_from_cstr(detail && *detail ? detail : "(no diagnostic message provided)"),
              last_err_detail, sizeof(last_err_detail));
    os_stderr_fmt("[host] %s: %s\n", last_err_title, last_err_detail);
    bump_rev();
}

void host_clear_last_error(void) {
    last_err_title[0] = '\0';
    last_err_detail[0] = '\0';
    bump_rev();
}

const char *host_last_error_title(void) { return last_err_title; }
const char *host_last_error_detail(void) { return last_err_detail; }
u32 host_event_count(void) { return event_count_live; }

const HostEventEntry *host_event_at(u32 index) {
    if (index >= event_count_live) return NULL;
    u32 oldest = (event_count_live < (u32)HOST_EVENT_MAX)
        ? 0u
        : event_head;
    u32 slot = (oldest + index) % (u32)HOST_EVENT_MAX;
    return &event_ring[slot];
}

u32 host_control_revision(void) { return control_rev; }

void host_control_set_preview_status(const char *path, int active_flag, int gen, const char *err) {
    s8_copy_z(s8_from_cstr(path ? path : ""), preview_path, sizeof(preview_path));
    s8_copy_z(s8_from_cstr(path && *path ? path_basename(path) : ""), preview_name, sizeof(preview_name));
    preview_is_active = active_flag ? 1 : 0;
    preview_generation = gen;
    s8_copy_z(s8_from_cstr(err ? err : ""), preview_err, sizeof(preview_err));
    bump_rev();
}

const char *host_control_preview_path(void) { return preview_path; }
int host_control_preview_active(void) { return preview_is_active; }
int host_control_preview_gen(void) { return preview_generation; }

int launcher_visible(void) { return visible; }
int launcher_count(void) { return count; }
const char *launcher_path(int i) { return i >= 0 && i < count ? entries[i] : NULL; }
int launcher_recent(int i) { return i >= 0 && i < recent_count; }
const char *launcher_error(void) { return last_err_detail; }

static void report(const char *title, const char *message) {
    host_set_last_error(title, message);
    host_log_event(HOST_LOG_ERROR, "launch", "%s: %s", title, message);
}

static int canonical_app_checked(const char *dir, AppPath out, char *err, usize err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!dir || !*dir) {
        if (err && err_cap > 0) cstr_fmt(err, err_cap, "App directory path is empty");
        return 0;
    }
    char path[OS_PATH_MAX];
    if (!os_path_realpath(dir, path, sizeof path)) {
        if (err && err_cap > 0) {
            cstr_fmt(err, err_cap, "Cannot resolve directory '%s' (path does not exist or permission denied)", dir);
        }
        return 0;
    }
    if ((usize)cstr_len(path) >= sizeof(AppPath)) {
        if (err && err_cap > 0) {
            cstr_fmt(err, err_cap, "Resolved app path exceeds %u bytes: %s", (u32)sizeof(AppPath), path);
        }
        return 0;
    }
    s8_copy_z(s8_from_cstr(path), out, sizeof(AppPath));
    OsStat dir_st;
    if (!os_stat(out, &dir_st) || !dir_st.is_dir) {
        if (err && err_cap > 0) cstr_fmt(err, err_cap, "'%s' is not a directory", out);
        return 0;
    }
    static const char *const files[2] = { "app.c", "app_state.h" };
    for (int i = 0; i < 2; ++i) {
        OsStat st;
        cstr_fmt(path, sizeof path, "%s/%s", out, files[i]);
        if (!os_stat(path, &st) || !st.exists) {
            if (err && err_cap > 0) {
                cstr_fmt(err, err_cap, "Missing required file '%s' in '%s'", files[i], out);
            }
            return 0;
        }
        if (!st.is_file) {
            if (err && err_cap > 0) {
                cstr_fmt(err, err_cap, "'%s/%s' is not a regular file", out, files[i]);
            }
            return 0;
        }
        if (!os_file_readable(path)) {
            if (err && err_cap > 0) {
                cstr_fmt(err, err_cap, "Cannot read '%s/%s' (check file permissions)", out, files[i]);
            }
            return 0;
        }
    }
    return 1;
}

static int canonical_app(const char *dir, AppPath out) {
    return canonical_app_checked(dir, out, NULL, 0);
}

static void add_app(const char *dir) {
    AppPath path;
    if (!canonical_app(dir, path)) return;
    for (int i = 0; i < count; ++i) {
        if (cstr_eq(entries[i], path)) return;
    }
    if (count == capacity) {
        int n = capacity ? capacity * 2 : 32;
        AppPath *p = (AppPath *)os_mem_realloc(entries, (usize)n * sizeof *p);
        if (!p) {
            report("Allocation Failed", "Cannot allocate memory for discovered apps list");
            return;
        }
        entries = p;
        capacity = n;
    }
    s8_copy_z(s8_from_cstr(path), entries[count++], sizeof(AppPath));
}

static void sort_paths(AppPath *items, int n) {
    for (int i = 1; i < n; ++i) {
        AppPath key;
        MemoryCopy(key, items[i], sizeof(AppPath));
        int j = i - 1;
        while (j >= 0 && cstr_cmp(items[j], key) > 0) {
            MemoryCopy(items[j + 1], items[j], sizeof(AppPath));
            j--;
        }
        MemoryCopy(items[j + 1], key, sizeof(AppPath));
    }
}

static u64 path_key(const char *path) {
    return fnv1a_cstr(FNV1A_64_OFFSET, path);
}

static int prepare_storage(void) {
    char base[OS_PATH_MAX];
    if (!os_state_dir(base, sizeof base)) return 0;
    char project[OS_PATH_MAX], dir[OS_PATH_MAX];
    if (!os_cwd(project, sizeof project)) return 0;
    usize n = cstr_fmt(dir, sizeof dir, "%s/fastc/%016llx", base, (u64)path_key(project));
    if (n >= sizeof dir - 64) return 0;
    if (!os_dir_ensure(dir)) return 0;
    s8_copy_z(s8_from_cstr(dir), state_dir, sizeof state_dir);
    return 1;
}

static void atomic_store(const char *path, const void *header, usize size,
                         const void *data, usize len) {
    if (!os_file_write_atomic_parts(path, header, size, data, len)) {
        host_log_event(HOST_LOG_WARN, "state", "Cannot write launcher state file '%s'", path);
    }
}

/* NUL-delimited absolute paths allow whitespace and newlines in app names. */
static void load_recents(void) {
    count = recent_count = 0;
    if (!*state_dir) return;
    char path[OS_PATH_MAX + 32], data[RECENT_MAX * sizeof(AppPath)];
    cstr_fmt(path, sizeof path, "%s/recents", state_dir);
    usize size = 0;
    if (!os_file_read_prefix(path, data, sizeof data, &size, NULL)) return;
    for (char *p = data; p < data + size && count < RECENT_MAX;) {
        const u8 *end_u8 = mem_find_byte(p, 0, (usize)(data + size - p));
        if (!end_u8) break;
        char *end = (char *)end_u8;
        if (*p == '/') add_app(p);
        p = end + 1;
    }
    recent_count = count;
}

static void remember(void) {
    if (!*state_dir) return;
    load_recents();
    char path[OS_PATH_MAX + 32], data[RECENT_MAX * sizeof(AppPath)];
    cstr_fmt(path, sizeof path, "%s/recents", state_dir);
    usize active_len = cstr_len(active) + 1;
    MemoryCopy(data, active, active_len);
    usize size = active_len;
    int n = 1;
    for (int i = 0; i < count && n < RECENT_MAX; ++i) {
        if (cstr_eq(active, entries[i])) continue;
        usize entry_len = cstr_len(entries[i]) + 1;
        if (size + entry_len > sizeof data) break;
        MemoryCopy(data + size, entries[i], entry_len);
        size += entry_len;
        ++n;
    }
    atomic_store(path, data, size, NULL, 0);
}

void launcher_refresh(void) {
    load_recents();
    OsDir *apps = os_dir_open("apps");
    if (apps) {
        char entry_name[512];
        b32 is_dir = 0;
        while (os_dir_next(apps, entry_name, sizeof entry_name, &is_dir)) {
            (void)is_dir;
            if (cstr_eq(entry_name, ".") || cstr_eq(entry_name, "..")) continue;
            char path[OS_PATH_MAX];
            cstr_fmt(path, sizeof path, "apps/%s", entry_name);
            add_app(path);
        }
        os_dir_close(apps);
    }
    if (count > recent_count) {
        sort_paths(entries + recent_count, count - recent_count);
    }
    bump_rev();
}

void launcher_toggle(void) {
    visible = !visible;
    if (visible) launcher_refresh();
    g_rt.force_redraw = 1;
}

void launcher_open_overlay(void) {
    visible = 1;
    launcher_refresh();
    g_rt.force_redraw = 1;
}

void launcher_select(int i) {
    if (launcher_path(i)) {
        pending_fresh = 0;
        s8_copy_z(s8_from_cstr(entries[i]), pending, sizeof pending);
    }
    g_rt.force_redraw = 1;
}

void launcher_queue_switch(const char *path) {
    if (!path || !*path) return;
    pending_fresh = 0;
    s8_copy_z(s8_from_cstr(path), pending, sizeof pending);
    g_rt.force_redraw = 1;
}

void launcher_queue_restart(void) {
    const char *cur = active[0] ? active : g_rt.app_dir;
    if (!cur || !*cur) return;
    pending_fresh = 1;
    s8_copy_z(s8_from_cstr(cur), pending, sizeof pending);
    g_rt.force_redraw = 1;
}

int host_launch_new_window(const char *path) {
    AppPath canon;
    char err[512] = "";
    if (!canonical_app_checked(path, canon, err, sizeof(err))) {
        report("New Window Launch Failed", err);
        return 0;
    }
    if (!g_rt.sup.exe_path[0]) {
        report("New Window Launch Failed", "Host executable path is unknown (os_exe_path unavailable)");
        return 0;
    }
    const char *argv[6];
    argv[0] = g_rt.sup.exe_path;
    argv[1] = "--app";
    argv[2] = canon;
    argv[3] = "--no-stdio";
    argv[4] = NULL;
    i64 pid = os_spawn_detached(g_rt.sup.exe_path, argv, err, sizeof(err));
    if (pid < 0) {
        char detail[640];
        cstr_fmt(detail, sizeof(detail), "Could not launch '%s' in new OS window: %s",
                 path_basename(canon), err[0] ? err : "unknown spawn error");
        report("New Window Launch Failed", detail);
        return 0;
    }
    host_log_event(HOST_LOG_INFO, "window", "Launched '%s' in new OS window (pid=%lld)",
                   path_basename(canon), (i64)pid);
    return 1;
}

int launcher_launch_window_idx(int index) {
    const char *p = launcher_path(index);
    if (!p) {
        report("New Window Launch Failed", "Selected app index is out of range");
        return 0;
    }
    return host_launch_new_window(p);
}

/* Local native-endian guest blobs. Bind each checksum to the app path. */
typedef struct {
    char magic[8];
    u32 version, length;
    u64 checksum;
} SnapshotHeader;

static void snapshot_path(char *path, usize cap) {
    cstr_fmt(path, cap, "%s/%016llx.snapshot", state_dir, (u64)path_key(active));
}

static void resume(void) {
    char path[OS_PATH_MAX + 32];
    snapshot_path(path, sizeof path);
    OsStat st;
    if (!os_stat(path, &st) || !st.exists) return;
    usize total_len = 0;
    u8 *blob = os_file_read_alloc(path, sizeof(SnapshotHeader) + GMSG_MAX_PAYLOAD, &total_len);
    if (!blob) {
        host_log_event(HOST_LOG_WARN, "state", "Cannot open saved snapshot '%s'", path);
        return;
    }
    int valid = 0;
    SnapshotHeader h;
    if (total_len >= sizeof h) {
        MemoryCopy(&h, blob, sizeof h);
        valid = MemoryMatch(h.magic, "FASTCSAV", 8) &&
                h.version == 1 && h.length && h.length <= GMSG_MAX_PAYLOAD &&
                total_len == sizeof h + (usize)h.length &&
                fnv1a_bytes(path_key(active), blob + sizeof h, h.length) == h.checksum;
    }
    if (!valid) {
        host_log_event(HOST_LOG_WARN, "state", "Ignoring invalid or incompatible saved snapshot for '%s'",
                       path_basename(active));
    } else if (!host_resume_blob(blob + sizeof h, h.length)) {
        host_log_event(HOST_LOG_WARN, "state", "Guest rejected saved snapshot for '%s' (schema changed; starting fresh)",
                       path_basename(active));
    }
    os_mem_free(blob);
}

void launcher_save(void) {
    if (!*state_dir || !*active || g_rt.sup.timeline_paused || g_rt.sup.guest_dead ||
        !cstr_eq(g_rt.app_dir, active)) return;
    if (!host_save_blob()) return;
    usize len = g_rt.sup.state_snapshot_len;
    if (!g_rt.sup.state_snapshot || !len || len > GMSG_MAX_PAYLOAD) return;
    SnapshotHeader h = { "FASTCSAV", 1, (u32)len,
                         fnv1a_bytes(path_key(active), g_rt.sup.state_snapshot, len) };
    char path[OS_PATH_MAX + 32];
    snapshot_path(path, sizeof path);
    atomic_store(path, &h, sizeof h, g_rt.sup.state_snapshot, len);
}

void launcher_init(int explicit_app, int fresh) {
    *state_dir = *pending = *active = visible = 0;
    last_err_title[0] = '\0';
    last_err_detail[0] = '\0';
    skip_resume = fresh;
    if (!prepare_storage()) {
        host_log_event(HOST_LOG_WARN, "state", "Launcher persistence unavailable (state directory could not be prepared)");
    }
    launcher_refresh();
    AppPath path;
    if (!explicit_app && recent_count) {
        s8_copy_z(s8_from_cstr(entries[0]), g_rt.app_dir, sizeof g_rt.app_dir);
    } else if (canonical_app(g_rt.app_dir, path)) {
        s8_copy_z(s8_from_cstr(path), g_rt.app_dir, sizeof g_rt.app_dir);
    }
}

void launcher_started(int success) {
    *active = 0;
    visible = !success;
    if (success) {
        s8_copy_z(s8_from_cstr(g_rt.app_dir), active, sizeof active);
        if (!skip_resume && *state_dir) resume();
        remember();
        next_save = platform_now_sec() + 5.0;
        host_clear_last_error();
        host_log_event(HOST_LOG_INFO, "launch", "Active app: %s (gen=%d)",
                       path_basename(g_rt.app_dir), g_rt.active_gen);
    } else {
        /* Preserve exact compile/activation diagnostic set by spawn_guest(); never overwrite with generic text. */
        if (!last_err_detail[0]) {
            char fallback[320];
            cstr_fmt(fallback, sizeof(fallback),
                     "App '%s' failed to start (gen=%d, stage=%s); check Host Event Log",
                     path_basename(g_rt.app_dir), g_rt.active_gen,
                     g_rt.sup.recovery_error_stage[0] ? g_rt.sup.recovery_error_stage : "unknown");
            report("App Startup Failed", fallback);
        }
    }
    skip_resume = 0;
    launcher_refresh();
}

void launcher_poll(void) {
    if (*pending) {
        AppPath path;
        char err[512] = "";
        int valid = canonical_app_checked(pending, path, err, sizeof(err));
        int fresh = pending_fresh;
        *pending = 0;
        pending_fresh = 0;
        if (!valid) {
            report(fresh ? "Cannot Restart App" : "Cannot Switch App", err);
            visible = 1;
            launcher_refresh();
            return;
        }
        host_clear_last_error();
        if (fresh) {
            skip_resume = 1;
            host_log_event(HOST_LOG_INFO, "launch", "Restarting app '%s' (fresh state)...", path_basename(path));
        } else {
            launcher_save();
            host_log_event(HOST_LOG_INFO, "launch", "Switching app to '%s'...", path_basename(path));
        }
        launcher_started(host_switch_app(path));
    } else if (*active && platform_now_sec() >= next_save) {
        launcher_save();
        next_save = platform_now_sec() + 5.0;
    }
}

void host_control_fill_view(HostControlView *out) {
    if (!out) return;
    if (count == 0) launcher_refresh();
    MemoryZero(out, sizeof(*out));
    out->revision = control_rev;
    AppPath cur_canon;
    int have_canon = canonical_app(g_rt.app_dir, cur_canon);
    const char *active_cmp = have_canon ? cur_canon : g_rt.app_dir;
    s8_copy_z(s8_from_cstr(active_cmp), out->active_app_dir, sizeof(out->active_app_dir));
    s8_copy_z(s8_from_cstr(path_basename(active_cmp)), out->active_app_name, sizeof(out->active_app_name));
    out->active_gen = g_rt.active_gen;
    out->guest_alive = host_supervisor_alive() ? 1 : 0;
    out->bounds_enabled = g_rt.use_bounds ? 1 : 0;
    out->host_outdated = g_rt.sup.host_outdated ? 1 : 0;
    s8_copy_z(s8_from_cstr(last_err_title), out->last_error_title, sizeof(out->last_error_title));
    s8_copy_z(s8_from_cstr(last_err_detail), out->last_error_detail, sizeof(out->last_error_detail));

    u32 n_apps = (u32)Min(count, (int)HOST_APP_MAX);
    out->app_count = n_apps;
    for (u32 i = 0; i < n_apps; ++i) {
        HostAppEntry *a = &out->apps[i];
        s8_copy_z(s8_from_cstr(path_basename(entries[i])), a->name, sizeof(a->name));
        s8_copy_z(s8_from_cstr(entries[i]), a->path, sizeof(a->path));
        a->is_recent = (u8)((int)i < recent_count ? 1 : 0);
        a->is_active = (u8)(cstr_eq(entries[i], active_cmp) ? 1 : 0);
    }

    out->event_count = event_count_live;
    out->event_total = event_total_seq;
    for (u32 i = 0; i < event_count_live; ++i) {
        const HostEventEntry *e = host_event_at(i);
        if (e) out->events[i] = *e;
    }

    s8_copy_z(s8_from_cstr(preview_path), out->preview_app_path, sizeof(out->preview_app_path));
    s8_copy_z(s8_from_cstr(preview_name), out->preview_app_name, sizeof(out->preview_app_name));
    out->preview_active = preview_is_active;
    out->preview_gen = preview_generation;
    s8_copy_z(s8_from_cstr(preview_err), out->preview_error, sizeof(out->preview_error));
}
