#include "host_internal.h"
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>

/* The selector only queues a path. Guest IPC runs at frame boundaries. */
typedef char AppPath[sizeof g_rt.app_dir];
enum { RECENT_MAX = 16 };
static AppPath *entries, pending, active;
static int count, capacity, recent_count, visible, skip_resume;
static char state_dir[PATH_MAX], error_text[160];
static double next_save;

int launcher_visible(void) { return visible; }
int launcher_count(void) { return count; }
const char *launcher_path(int i) { return i >= 0 && i < count ? entries[i] : NULL; }
int launcher_recent(int i) { return i >= 0 && i < recent_count; }
const char *launcher_error(void) { return error_text; }

static void report(const char *message) {
    snprintf(error_text, sizeof error_text, "%s", message);
    fprintf(stderr, "launcher: %s\n", message);
}

static int canonical_app(const char *dir, AppPath out) {
    char path[PATH_MAX];
    if (!realpath(dir, path) || strlen(path) >= sizeof(AppPath)) return 0;
    strcpy(out, path);
    const char *files[] = { "app.c", "app_state.h" };
    for (int i = 0; i < 2; ++i) {
        struct stat st;
        snprintf(path, sizeof path, "%s/%s", out, files[i]);
        if (stat(path, &st) || !S_ISREG(st.st_mode) || access(path, R_OK)) return 0;
    }
    return 1;
}

static void add_app(const char *dir) {
    AppPath path;
    if (!canonical_app(dir, path)) return;
    for (int i = 0; i < count; ++i) if (!strcmp(entries[i], path)) return;
    if (count == capacity) {
        int n = capacity ? capacity * 2 : 32;
        AppPath *p = realloc(entries, n * sizeof *p);
        if (!p) { report("Cannot allocate launcher list"); return; }
        entries = p;
        capacity = n;
    }
    strcpy(entries[count++], path);
}

static int compare_paths(const void *a, const void *b) { return strcmp(a, b); }

static uint64_t hash_bytes(uint64_t h, const void *data, size_t len) {
    const unsigned char *bytes = data;
    for (size_t i = 0; i < len; ++i) h = (h ^ bytes[i]) * UINT64_C(1099511628211);
    return h;
}

static uint64_t path_key(const char *path) {
    return hash_bytes(UINT64_C(14695981039346656037), path, strlen(path));
}

static int prepare_storage(void) {
    const char *base = getenv("XDG_STATE_HOME"), *suffix = "";
    if (!base || *base != '/') {
        base = getenv("HOME");
        if (!base || *base != '/') return 0;
        suffix = "/.local/state";
    }
    char project[PATH_MAX], dir[PATH_MAX];
    if (!getcwd(project, sizeof project)) return 0;
    int n = snprintf(dir, sizeof dir, "%s%s/fastc/%016llx", base, suffix,
                     (unsigned long long)path_key(project));
    if (n < 0 || n >= PATH_MAX - 64) return 0;
    for (char *p = dir + 1; ; ++p) {
        if (*p && *p != '/') continue;
        int end = !*p;
        *p = 0;
        if (mkdir(dir, 0700) && errno != EEXIST) return 0;
        if (end) break;
        *p = '/';
    }
    strcpy(state_dir, dir);
    return 1;
}

static void atomic_store(const char *path, const void *header, size_t size,
                         const void *data, size_t len) {
    char temp[PATH_MAX + 16];
    snprintf(temp, sizeof temp, "%s.tmp.XXXXXX", path);
    int fd = mkstemp(temp);
    if (fd >= 0) {
        FILE *f = fdopen(fd, "wb");
        if (f) {
            int ok = fwrite(header, 1, size, f) == size &&
                     (!len || fwrite(data, 1, len, f) == len) &&
                     !fflush(f) && !fsync(fd);
            if (!fclose(f) && ok && !rename(temp, path)) return;
        } else close(fd);
        unlink(temp);
    }
    report("Cannot write launcher state");
}

/* NUL-delimited absolute paths allow whitespace and newlines in app names. */
static void load_recents(void) {
    count = recent_count = 0;
    if (!*state_dir) return;
    char path[PATH_MAX + 32], data[RECENT_MAX * sizeof(AppPath)];
    snprintf(path, sizeof path, "%s/recents", state_dir);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    size_t size = fread(data, 1, sizeof data, f);
    fclose(f);
    for (char *p = data; p < data + size && count < RECENT_MAX;) {
        char *end = memchr(p, 0, data + size - p);
        if (!end) break;
        if (*p == '/') add_app(p);
        p = end + 1;
    }
    recent_count = count;
}

static void remember(void) {
    if (!*state_dir) return;
    load_recents();
    char path[PATH_MAX + 32], data[RECENT_MAX * sizeof(AppPath)];
    snprintf(path, sizeof path, "%s/recents", state_dir);
    strcpy(data, active);
    size_t size = strlen(active) + 1;
    int n = 1;
    for (int i = 0; i < count && n < RECENT_MAX; ++i) {
        if (!strcmp(active, entries[i])) continue;
        strcpy(data + size, entries[i]);
        size += strlen(entries[i]) + 1;
        ++n;
    }
    atomic_store(path, data, size, NULL, 0);
}

void launcher_refresh(void) {
    load_recents();
    DIR *apps = opendir("apps");
    if (apps) {
        struct dirent *entry;
        while ((entry = readdir(apps))) {
            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
            char path[PATH_MAX];
            snprintf(path, sizeof path, "apps/%s", entry->d_name);
            add_app(path);
        }
        closedir(apps);
    }
    if (count > recent_count)
        qsort(entries + recent_count, count - recent_count, sizeof *entries, compare_paths);
    g_rt.force_redraw = 1;
}

void launcher_toggle(void) {
    visible = !visible;
    if (visible) launcher_refresh();
    g_rt.force_redraw = 1;
}

void launcher_select(int i) {
    if (launcher_path(i)) strcpy(pending, entries[i]);
    g_rt.force_redraw = 1;
}

/* Local native-endian guest blobs. Bind each checksum to the app path. */
typedef struct {
    char magic[8];
    uint32_t version, length;
    uint64_t checksum;
} SnapshotHeader;

static void snapshot_path(char *path) {
    snprintf(path, PATH_MAX + 32, "%s/%016llx.snapshot", state_dir,
             (unsigned long long)path_key(active));
}

static void resume(void) {
    char path[PATH_MAX + 32];
    snapshot_path(path);
    FILE *f = fopen(path, "rb");
    if (!f) {
        if (errno != ENOENT) report("Cannot open saved state");
        return;
    }
    SnapshotHeader h;
    unsigned char *data = NULL;
    int valid = fread(&h, sizeof h, 1, f) == 1 && !memcmp(h.magic, "FASTCSAV", 8) &&
                h.version == 1 && h.length && h.length <= GMSG_MAX_PAYLOAD &&
                (data = malloc(h.length)) && fread(data, 1, h.length, f) == h.length &&
                fgetc(f) == EOF && !ferror(f) &&
                hash_bytes(path_key(active), data, h.length) == h.checksum;
    fclose(f);
    if (!valid) report("Ignoring invalid or incompatible saved state");
    else if (!host_resume_blob(data, h.length)) report("Guest could not restore saved state");
    free(data);
}

void launcher_save(void) {
    if (!*state_dir || !*active || g_rt.timeline_paused || g_rt.guest_dead ||
        strcmp(g_rt.app_dir, active)) return;
    if (!host_save_blob()) return;
    size_t len = g_rt.state_snapshot_len;
    if (!g_rt.state_snapshot || !len || len > GMSG_MAX_PAYLOAD) return;
    SnapshotHeader h = { "FASTCSAV", 1, (uint32_t)len,
                         hash_bytes(path_key(active), g_rt.state_snapshot, len) };
    char path[PATH_MAX + 32];
    snapshot_path(path);
    atomic_store(path, &h, sizeof h, g_rt.state_snapshot, len);
}

void launcher_init(int explicit_app, int fresh) {
    *state_dir = *pending = *active = *error_text = visible = 0;
    skip_resume = fresh;
    if (!prepare_storage()) report("Launcher persistence unavailable");
    launcher_refresh();
    AppPath path;
    if (!explicit_app && recent_count) strcpy(g_rt.app_dir, entries[0]);
    else if (canonical_app(g_rt.app_dir, path)) strcpy(g_rt.app_dir, path);
}

void launcher_started(int success) {
    *active = 0;
    visible = !success;
    if (success) {
        strcpy(active, g_rt.app_dir);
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
        int valid = canonical_app(pending, path) && !strcmp(path, pending);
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
