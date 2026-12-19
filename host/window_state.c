/*
 * Shared window geometry clamping and per-app window.conf persistence
 * (used by both bin/fastc and standalone exported binaries on Linux/FreeBSD/Windows).
 */
#include "host_internal.h"

void host_window_clamp(WindowGeometry *geom, int work_x, int work_y, int work_w, int work_h) {
    if (!geom) return;
    if (work_w < HOST_WIN_MIN_W) work_w = HOST_WIN_MIN_W;
    if (work_h < HOST_WIN_MIN_H) work_h = HOST_WIN_MIN_H;
    int max_w = work_w;
    int max_h = work_h;
    if (geom->w < HOST_WIN_MIN_W) geom->w = HOST_WIN_MIN_W;
    if (geom->h < HOST_WIN_MIN_H) geom->h = HOST_WIN_MIN_H;
    if (geom->w > max_w) geom->w = max_w;
    if (geom->h > max_h) geom->h = max_h;
    if (geom->has_pos) {
        int min_x = work_x;
        int min_y = work_y;
        int max_x = work_x + work_w - geom->w;
        int max_y = work_y + work_h - geom->h;
        if (max_x < min_x) max_x = min_x;
        if (max_y < min_y) max_y = min_y;
        if (geom->x < min_x) geom->x = min_x;
        if (geom->x > max_x) geom->x = max_x;
        if (geom->y < min_y) geom->y = min_y;
        if (geom->y > max_y) geom->y = max_y;
    }
    geom->maximized &= 3;
}

static int window_state_path_for(const char *app_name, char out_path[OS_PATH_MAX], int create_dir) {
    const char *name = (app_name && app_name[0]) ? app_name : "fastc";
    char state_dir[OS_PATH_MAX];
    if (!os_state_dir(state_dir, sizeof(state_dir))) return 0;
    char dir[OS_PATH_MAX];
    int len = cstr_fmt(dir, sizeof(dir), "%s/%s", state_dir, name);
    if (len <= 0 || len >= OS_PATH_MAX - 32) return 0;
    if (create_dir && !os_dir_ensure(dir)) return 0;
    return cstr_fmt(out_path, OS_PATH_MAX, "%s/window.conf", dir) < OS_PATH_MAX;
}

int host_window_state_load_for(const char *app_name, WindowGeometry *out) {
    if (!out) return 0;
    char path[OS_PATH_MAX];
    if (!window_state_path_for(app_name, path, 0)) return 0;
    char text[4096];
    usize len = 0;
    if (!os_file_read(path, text, sizeof(text) - 1, &len)) return 0;
    text[len] = '\0';
    WindowGeometry parsed;
    MemoryZero(&parsed, sizeof(parsed));
    int have_w = 0, have_h = 0;
    s8 rem = s8_from_parts((const u8 *)text, (isize)len);
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        s8 line = ln.ok ? ln.head : rem;
        rem = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
        if (line.len > 0 && line.data[line.len - 1] == '\r') line.len--;
        s8_cut_result kv = s8_cut(line, '=');
        if (!kv.ok) continue;
        s8 k = s8_trim(kv.head);
        i64 val64 = 0;
        if (k.len <= 0 || !s8_parse_i64(s8_trim(kv.tail), &val64)) continue;
        char key[32];
        s8_copy_z(k, key, sizeof key);
        int val = (int)val64;
        if (cstr_eq(key, "x")) parsed.x = val;
        else if (cstr_eq(key, "y")) parsed.y = val;
        else if (cstr_eq(key, "w")) {
            parsed.w = val;
            have_w = 1;
        }
        else if (cstr_eq(key, "h")) {
            parsed.h = val;
            have_h = 1;
        }
        else if (cstr_eq(key, "has_pos")) parsed.has_pos = val ? 1 : 0;
        else if (cstr_eq(key, "maximized")) parsed.maximized = val & 3;
    }
    if (!have_w || !have_h || parsed.w < 100 || parsed.h < 100 ||
        parsed.w > 65535 || parsed.h > 65535) return 0;
    *out = parsed;
    return 1;
}

int host_window_state_save_for(const char *app_name, const WindowGeometry *geom) {
    if (!geom || geom->w < HOST_WIN_MIN_W || geom->h < HOST_WIN_MIN_H) return 0;
    char path[OS_PATH_MAX];
    if (!window_state_path_for(app_name, path, 1)) return 0;
    char text[256];
    i32 len = cstr_fmt(text, sizeof(text),
                       "x=%d\ny=%d\nw=%d\nh=%d\nhas_pos=%d\nmaximized=%d\n",
                       (int)geom->x, (int)geom->y, (int)geom->w, (int)geom->h,
                       geom->has_pos ? 1 : 0, (int)(geom->maximized & 3));
    if (len <= 0 || (usize)len >= sizeof(text)) return 0;
    return os_file_write_atomic(path, text, (usize)len) ? 1 : 0;
}

int host_window_state_load(WindowGeometry *out) {
    return host_window_state_load_for("fastc", out);
}

int host_window_state_save(const WindowGeometry *geom) {
    return host_window_state_save_for("fastc", geom);
}
