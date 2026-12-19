/*
 * Window geometry persistence, state-preserving host_restart handoff blobs,
 * and on-disk host binary update detection.
 */
#include "host_internal.h"
#include <stddef.h>

enum {
    HOST_HANDOFF_MAGIC   = 0x4643484Fu, /* "FCHO" */
    HOST_HANDOFF_VERSION = 3u,
};

typedef struct {
    u32  magic;
    u32  version;
    i32  win_x;
    i32  win_y;
    i32  win_w;
    i32  win_h;
    i32  win_has_pos;
    i32  win_maximized;
    u32  snapshot_len;
    u32  undo_len;
    char app_dir[256];
    char preview_dir[256];
} HostHandoffHeader;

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

static int window_state_path(char out_path[OS_PATH_MAX], int create_dir) {
    char state_dir[OS_PATH_MAX];
    if (!os_state_dir(state_dir, sizeof(state_dir))) return 0;
    char dir[OS_PATH_MAX];
    int len = cstr_fmt(dir, sizeof(dir), "%s/fastc", state_dir);
    if (len <= 0 || len >= OS_PATH_MAX - 32) return 0;
    if (create_dir && !os_dir_ensure(dir)) return 0;
    return cstr_fmt(out_path, OS_PATH_MAX, "%s/window.conf", dir) < OS_PATH_MAX;
}

int host_window_state_load(WindowGeometry *out) {
    if (!out) return 0;
    char path[OS_PATH_MAX];
    if (!window_state_path(path, 0)) return 0;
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
        s8_cut_result kv = s8_cut(line, '=');
        if (!kv.ok) continue;
        s8 k = s8_trim(kv.head);
        i64 val64 = 0;
        if (k.len <= 0 || !s8_parse_i64(kv.tail, &val64)) continue;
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

int host_window_state_save(const WindowGeometry *geom) {
    if (!geom || geom->w < HOST_WIN_MIN_W || geom->h < HOST_WIN_MIN_H) return 0;
    char path[OS_PATH_MAX];
    if (!window_state_path(path, 1)) return 0;
    char text[256];
    i32 len = cstr_fmt(text, sizeof(text),
                       "x=%d\ny=%d\nw=%d\nh=%d\nhas_pos=%d\nmaximized=%d\n",
                       (int)geom->x, (int)geom->y, (int)geom->w, (int)geom->h,
                       geom->has_pos ? 1 : 0, (int)(geom->maximized & 3));
    if (len <= 0 || (usize)len >= sizeof(text)) return 0;
    return os_file_write_atomic(path, text, (usize)len) ? 1 : 0;
}

static usize handoff_parse_header(const u8 *buf, usize len, HostHandoffHeader *out) {
    if (!buf || !out) return 0;
    const usize v2_size = offsetof(HostHandoffHeader, preview_dir);
    if (len < v2_size) return 0;
    MemoryZero(out, sizeof(*out));
    u32 magic = 0, version = 0;
    MemoryCopy(&magic, buf, sizeof(magic));
    MemoryCopy(&version, buf + sizeof(magic), sizeof(version));
    if (magic != HOST_HANDOFF_MAGIC) return 0;
    usize hdr_size = 0;
    if (version == 2u) {
        hdr_size = v2_size;
    } else if (version == HOST_HANDOFF_VERSION && len >= sizeof(HostHandoffHeader)) {
        hdr_size = sizeof(HostHandoffHeader);
    } else {
        return 0;
    }
    MemoryCopy(out, buf, hdr_size);
    if (!mem_find_byte(out->app_dir, 0, sizeof(out->app_dir))) return 0;
    if (!mem_find_byte(out->preview_dir, 0, sizeof(out->preview_dir))) return 0;
    if (out->win_w < HOST_WIN_MIN_W || out->win_w > 65535 ||
        out->win_h < HOST_WIN_MIN_H || out->win_h > 65535) return 0;
    if (out->snapshot_len > GMSG_MAX_PAYLOAD) return 0;
    if (out->undo_len > GMSG_MAX_PAYLOAD) return 0;
    if (out->snapshot_len > 0 && out->snapshot_len <= sizeof(GuestSnapshotHeader)) return 0;
    return hdr_size;
}

int host_handoff_peek(const char *path, WindowGeometry *out_geom,
                      char *out_app_dir, usize app_dir_cap) {
    if (!path || !path[0]) return 0;
    u8 raw[sizeof(HostHandoffHeader)];
    HostHandoffHeader header;
    usize got = 0;
    int valid = os_file_read_prefix(path, raw, sizeof(raw), &got, NULL) &&
                handoff_parse_header(raw, got, &header) > 0;
    if (!valid) {
        os_file_remove(path);
        return 0;
    }
    if (out_geom) {
        out_geom->x = header.win_x;
        out_geom->y = header.win_y;
        out_geom->w = header.win_w;
        out_geom->h = header.win_h;
        out_geom->has_pos = header.win_has_pos ? 1 : 0;
        out_geom->maximized = header.win_maximized & 3;
    }
    if (out_app_dir && app_dir_cap > 0 && header.app_dir[0])
        cstr_fmt(out_app_dir, app_dir_cap, "%s", header.app_dir);
    return 1;
}

int host_handoff_save(const char *path, const WindowGeometry *geom) {
    if (!path || !path[0]) return 0;

    HostHandoffHeader header;
    MemoryZero(&header, sizeof(header));
    header.magic = HOST_HANDOFF_MAGIC;
    header.version = HOST_HANDOFF_VERSION;
    header.win_x = geom ? geom->x : 0;
    header.win_y = geom ? geom->y : 0;
    header.win_w = (geom && geom->w >= HOST_WIN_MIN_W) ? geom->w : 1280;
    header.win_h = (geom && geom->h >= HOST_WIN_MIN_H) ? geom->h : 800;
    header.win_has_pos = (geom && geom->has_pos) ? 1 : 0;
    header.win_maximized = geom ? (geom->maximized & 3) : 0;
    cstr_fmt(header.app_dir, sizeof(header.app_dir), "%s", g_rt.app_dir);
    if (host_control_preview_active()) {
        const char *pv = host_control_preview_path();
        if (pv && pv[0]) cstr_fmt(header.preview_dir, sizeof(header.preview_dir), "%s", pv);
    }

    const u8 *snapshot_data = NULL;
    usize snapshot_len = 0;
    const u8 *undo_data = NULL;
    usize undo_len = 0;
    host_supervisor_handoff_export(&snapshot_data, &snapshot_len, &undo_data, &undo_len);
    if (snapshot_data && snapshot_len > sizeof(GuestSnapshotHeader) && snapshot_len <= GMSG_MAX_PAYLOAD) {
        header.snapshot_len = (u32)snapshot_len;
        if (undo_data && undo_len > 0 && undo_len <= GMSG_MAX_PAYLOAD) {
            header.undo_len = (u32)undo_len;
        }
    }

    Scratch sc = scratch_begin(NULL, 0);
    usize total_bytes = sizeof(header) + (usize)header.snapshot_len + (usize)header.undo_len;
    u8 *blob = scratch_push_array(sc.arena, u8, total_bytes);
    MemoryCopy(blob, &header, sizeof(header));
    if (header.snapshot_len) MemoryCopy(blob + sizeof(header), snapshot_data, header.snapshot_len);
    if (header.undo_len) MemoryCopy(blob + sizeof(header) + header.snapshot_len, undo_data, header.undo_len);
    b32 ok = os_file_write_atomic(path, blob, total_bytes);
    scratch_end(sc);
    return ok ? 1 : 0;
}

int host_handoff_restore(const char *path) {
    if (!path || !path[0]) return 0;
    usize max_blob = sizeof(HostHandoffHeader) + (usize)GMSG_MAX_PAYLOAD + (usize)GMSG_MAX_PAYLOAD;
    usize blob_len = 0;
    u8 *blob = os_file_read_alloc(path, max_blob, &blob_len);
    os_file_remove(path);
    if (!blob) {
        return 0;
    }

    HostHandoffHeader header;
    usize hdr_size = handoff_parse_header(blob, blob_len, &header);
    if (!hdr_size) {
        os_mem_free(blob);
        return 0;
    }
    if (header.snapshot_len == 0) {
        os_mem_free(blob);
        if (header.preview_dir[0]) host_preview_load(header.preview_dir, 0);
        return 1;
    }
    usize expected_len = hdr_size + (usize)header.snapshot_len + (usize)header.undo_len;
    if (blob_len != expected_len) {
        os_mem_free(blob);
        return 0;
    }

    u8 *snapshot_bytes = (u8 *)os_mem_alloc(header.snapshot_len);
    u8 *undo_bytes = header.undo_len ? (u8 *)os_mem_alloc(header.undo_len) : NULL;
    if (!snapshot_bytes || (header.undo_len && !undo_bytes)) {
        os_mem_free(snapshot_bytes);
        os_mem_free(undo_bytes);
        os_mem_free(blob);
        return 0;
    }
    MemoryCopy(snapshot_bytes, blob + hdr_size, header.snapshot_len);
    if (header.undo_len) {
        MemoryCopy(undo_bytes, blob + hdr_size + header.snapshot_len, header.undo_len);
    }
    os_mem_free(blob);

    GuestSnapshotHeader guest_header;
    MemoryCopy(&guest_header, snapshot_bytes, sizeof(guest_header));
    if (guest_header.magic != GUEST_SNAPSHOT_MAGIC || guest_header.version != GUEST_SNAPSHOT_VERSION) {
        os_mem_free(snapshot_bytes);
        os_mem_free(undo_bytes);
        return 0;
    }
    guest_header.committed_tick = 0;
    guest_header.has_prev_input = 0;
    MemoryZero(&guest_header.prev_input, sizeof(guest_header.prev_input));
    MemoryCopy(snapshot_bytes, &guest_header, sizeof(guest_header));

    int restored = host_supervisor_handoff_apply(snapshot_bytes, header.snapshot_len,
                                                 undo_bytes, header.undo_len);
    if (restored && header.preview_dir[0]) {
        host_preview_load(header.preview_dir, 0);
    }
    return restored;
}

void host_poll_binary_update(double now_sec) {
    if (!g_rt.sup.exe_path[0] || g_rt.sup.exe_ino == 0) return;
    OsStat current;
    if (!os_stat(g_rt.sup.exe_path, &current)) {
        g_rt.sup.exe_change_seen_sec = 0.0;
        return;
    }
    OsFileStamp cur_mtim = { current.mtime_sec, current.mtime_nsec };
    int changed = (current.dev != g_rt.sup.exe_dev ||
                   current.ino != g_rt.sup.exe_ino ||
                   current.size != g_rt.sup.exe_size ||
                   !os_file_stamp_eq(cur_mtim, g_rt.sup.exe_mtim));
    if (!changed) {
        g_rt.sup.exe_change_seen_sec = 0.0;
        return;
    }
    if (g_rt.sup.host_outdated) return;

    int pending_matches = g_rt.sup.exe_change_seen_sec > 0.0 &&
                          current.ino == g_rt.sup.exe_pending_ino &&
                          current.size == g_rt.sup.exe_pending_size &&
                          os_file_stamp_eq(cur_mtim, g_rt.sup.exe_pending_mtim);
    if (!pending_matches) {
        g_rt.sup.exe_pending_ino = current.ino;
        g_rt.sup.exe_pending_size = current.size;
        g_rt.sup.exe_pending_mtim = cur_mtim;
        g_rt.sup.exe_change_seen_sec = now_sec;
        return;
    }
    if (now_sec - g_rt.sup.exe_change_seen_sec >= 0.25 &&
        current.size > 0 && os_file_executable(g_rt.sup.exe_path)) {
        g_rt.sup.host_outdated = 1;
        __atomic_store_n(&g_rt.sup.snap_host_outdated, 1, __ATOMIC_RELAXED);
        g_rt.force_redraw = 1;
        char status_line[1100];
        cstr_fmt(status_line, sizeof(status_line), "HOST_OUTDATED path=%s", g_rt.sup.exe_path);
        platform_emit_status(status_line);
        os_stderr_fmt("[host] binary updated on disk: %s\n", g_rt.sup.exe_path);
    }
}
