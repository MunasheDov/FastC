#include "host_internal.h"
#include "os.h"

/* The selector only queues a path. Guest IPC runs at frame boundaries. */
typedef char AppPath[sizeof g_rt.app_dir];
enum { RECENT_MAX = 16 };
static AppPath *entries, pending, active;
static int count, capacity, recent_count, visible, skip_resume;
static char state_dir[OS_PATH_MAX], error_text[160];
static double next_save;

int launcher_visible(void) { return visible; }
int launcher_count(void) { return count; }
const char *launcher_path(int i) { return i >= 0 && i < count ? entries[i] : NULL; }
int launcher_recent(int i) { return i >= 0 && i < recent_count; }
const char *launcher_error(void) { return error_text; }

static void report(const char *message) {
    cstr_fmt(error_text, sizeof error_text, "%s", message);
    os_stderr_fmt("launcher: %s\n", message);
}

static int canonical_app(const char *dir, AppPath out) {
    char path[OS_PATH_MAX];
    if (!os_path_realpath(dir, path, sizeof path) || (usize)cstr_len(path) >= sizeof(AppPath)) return 0;
    s8_copy_z(s8_from_cstr(path), out, sizeof(AppPath));
    const char *files[] = { "app.c", "app_state.h" };
    for (int i = 0; i < 2; ++i) {
        OsStat st;
        cstr_fmt(path, sizeof path, "%s/%s", out, files[i]);
        if (!os_stat(path, &st) || !st.is_file || !os_file_readable(path)) return 0;
    }
    return 1;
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
            report("Cannot allocate launcher list");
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

static u64 hash_bytes(u64 h, const void *data, usize len) {
    const u8 *bytes = (const u8 *)data;
    for (usize i = 0; i < len; ++i) h = (h ^ bytes[i]) * 1099511628211ULL;
    return h;
}

static u64 path_key(const char *path) {
    return hash_bytes(14695981039346656037ULL, path, cstr_len(path));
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
        report("Cannot write launcher state");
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
    g_rt.force_redraw = 1;
}

void launcher_toggle(void) {
    visible = !visible;
    if (visible) launcher_refresh();
    g_rt.force_redraw = 1;
}

void launcher_select(int i) {
    if (launcher_path(i)) s8_copy_z(s8_from_cstr(entries[i]), pending, sizeof pending);
    g_rt.force_redraw = 1;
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
        report("Cannot open saved state");
        return;
    }
    int valid = 0;
    SnapshotHeader h;
    if (total_len >= sizeof h) {
        MemoryCopy(&h, blob, sizeof h);
        valid = MemoryMatch(h.magic, "FASTCSAV", 8) &&
                h.version == 1 && h.length && h.length <= GMSG_MAX_PAYLOAD &&
                total_len == sizeof h + (usize)h.length &&
                hash_bytes(path_key(active), blob + sizeof h, h.length) == h.checksum;
    }
    if (!valid) report("Ignoring invalid or incompatible saved state");
    else if (!host_resume_blob(blob + sizeof h, h.length)) report("Guest could not restore saved state");
    os_mem_free(blob);
}

void launcher_save(void) {
    if (!*state_dir || !*active || g_rt.timeline_paused || g_rt.guest_dead ||
        !cstr_eq(g_rt.app_dir, active)) return;
    if (!host_save_blob()) return;
    usize len = g_rt.state_snapshot_len;
    if (!g_rt.state_snapshot || !len || len > GMSG_MAX_PAYLOAD) return;
    SnapshotHeader h = { "FASTCSAV", 1, (u32)len,
                         hash_bytes(path_key(active), g_rt.state_snapshot, len) };
    char path[OS_PATH_MAX + 32];
    snapshot_path(path, sizeof path);
    atomic_store(path, &h, sizeof h, g_rt.state_snapshot, len);
}

void launcher_init(int explicit_app, int fresh) {
    *state_dir = *pending = *active = *error_text = visible = 0;
    skip_resume = fresh;
    if (!prepare_storage()) report("Launcher persistence unavailable");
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
    } else report("App failed to start. Select an app to retry.");
    skip_resume = 0;
    launcher_refresh();
}

void launcher_poll(void) {
    if (*pending) {
        AppPath path;
        int valid = canonical_app(pending, path) && cstr_eq(path, pending);
        *pending = 0;
        if (!valid) {
            report("Selected app is no longer available");
            visible = 1;
            launcher_refresh();
            return;
        }
        *error_text = 0;
        launcher_save();
        launcher_started(host_switch_app(path));
    } else if (*active && platform_now_sec() >= next_save) {
        launcher_save();
        next_save = platform_now_sec() + 5.0;
    }
}
