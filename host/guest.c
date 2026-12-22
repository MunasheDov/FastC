/*
 * guest.c - Host/Guest split: Guest process + Host supervisor.
 *
 * Guest (--guest): activates Host-built modules and steps them with
 * no window/transports. Reads framed IPC on a socketpair, replies with frames.
 * On bounds trap or fatal signal it writes CrashReport (shared memfd) and
 * _exit(75) — never recovers in place.
 *
 * Host (--split): spawns Guest, owns backend/MCP, pumps X11, records
 * input history, forwards commands via cmd_core shims, renders wire mu
 * commands, detects Guest death (EOF/timeout), shows crash overlay,
 * respawns + restores AppState + replays history to the crashpoint.
 */

#include "host_internal.h"
#include "os.h"
#include "project_view.h"
#include "recorder.h"
#ifdef USE_LIBTCC_JIT
#include "project.h"
#endif
#include "modules.h"
#include "plugins.h"
#include "media.h"
#include "updater.h"
#include "update_server.h"

enum {
    PROJECT_COMMAND_QUEUE_MAX = 8,
    PROJECT_COMMAND_BUFFER_MAX = 16384,
    MEDIA_CMD_QUEUE_MAX = 96,
};

typedef struct {
    u32  op;
    u32  a0;
    u32  a1;
    f32  f0;
    f32  f1;
    char str[MEDIA_PATH_MAX];
} MediaWireCmd;

/* The Guest writes staging before its IPC acknowledgement and cannot start
   another step until the Host sends it. The committed copy is never shared. */
typedef struct {
    CrashReport crash;
    int clipboard_pending;
    char clipboard[HOST_CLIPBOARD_MAX];
    RecorderStatus recorder_status;
    int recorder_cmd; /* 0=none, 1=start, 2=stop */
    int recorder_fps;
    char recorder_path[256];
    /* Host Control read-only snapshot (Host -> Guest) + queued action (Guest -> Host). */
    HostControlView host_control;
    int host_ctrl_cmd; /* 0=none, 1=switch, 2=window, 3=overlay, 4=refresh, 5=clear_err, 6=prev_load, 7=prev_unload, 8=prev_reload, 9=prev_restart, 10=restart */
    char host_ctrl_path[256];
    /* Auto-Updater + Update Server snapshot (Host -> Guest) + queued command (Guest -> Host). */
    u8               _bcheck_pad_upd0[16];
    UpdaterView      updater_view;
    u8               _bcheck_pad_upd1[16];
    UpdateServerView update_server_view;
    u8               _bcheck_pad_upd2[16];
    int  updater_cmd; /* 1=check,2=dl,3=cancel,4=apply,5=set_url,6=set_auto,7=srv_start,8=srv_stop,9=srv_refresh,10=srv_keygen,11=srv_publish */
    u16  updater_port;
    b32  updater_flag;
    char updater_s0[256];
    char updater_s1[256];
    char updater_s2[64];
    char updater_s3[32];
    char updater_s4[24];
    char updater_s5[256];
    /* MediaAPI FIFO command queue (Guest -> Host, drained after frame step). */
    u32 media_cmd_count;
    MediaWireCmd media_cmds[MEDIA_CMD_QUEUE_MAX];
    /* Sidecar to GMSG_STATE_BLOB / GMSG_RESTORE, never in the disk blob. */
    usize undo_bytes;
    _Alignas(16) unsigned char undo[GMSG_MAX_PAYLOAD];
    unsigned project_command_count;
    unsigned project_command_used;
    unsigned project_command_offsets[PROJECT_COMMAND_QUEUE_MAX];
    char project_command_buffer[PROJECT_COMMAND_BUFFER_MAX];
    u64 tick;
    int gen;
    usize bytes;
    _Alignas(16) unsigned char data[GMSG_MAX_PAYLOAD];
} GuestShared;
extern usize undo_save(App *, void *, usize);
extern int undo_load(App *, const void *, usize);

static struct {
    unsigned char *data;
    usize bytes;
} checkpoint_undo;

static void stage_clipboard(const char *text) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh || !text) return;
    usize n = cstr_nlen(text, sizeof(sh->clipboard));
    if (n == sizeof(sh->clipboard)) return;
    MemoryCopy(sh->clipboard, text, n + 1);
    sh->clipboard_pending = 1;
}

static void stage_recorder_start(const char *path, int fps) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh || !path || !path[0]) return;
    usize n = cstr_nlen(path, sizeof(sh->recorder_path));
    if (n >= sizeof(sh->recorder_path)) return;
    MemoryCopy(sh->recorder_path, path, n + 1);
    sh->recorder_fps = fps > 0 ? fps : 30;
    sh->recorder_cmd = 1;
}

static void stage_recorder_stop(void) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh) return;
    sh->recorder_cmd = 2;
}

static RecorderAPI guest_recorder = {
    .status = NULL,
    .start = stage_recorder_start,
    .stop = stage_recorder_stop,
};

static void stage_host_ctrl(int cmd, const char *path) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh) return;
    sh->host_ctrl_path[0] = '\0';
    if (path && *path) {
        s8_copy_z(s8_from_cstr(path), sh->host_ctrl_path, sizeof(sh->host_ctrl_path));
    }
    sh->host_ctrl_cmd = cmd;
}

static void stage_ctrl_switch_app(const char *path)    { stage_host_ctrl(1, path); }
static void stage_ctrl_launch_window(const char *path) { stage_host_ctrl(2, path); }
static void stage_ctrl_open_overlay(void)              { stage_host_ctrl(3, NULL); }
static void stage_ctrl_refresh_apps(void)              { stage_host_ctrl(4, NULL); }
static void stage_ctrl_clear_error(void)               { stage_host_ctrl(5, NULL); }
static void stage_ctrl_preview_load(const char *path)  { stage_host_ctrl(6, path); }
static void stage_ctrl_preview_unload(void)            { stage_host_ctrl(7, NULL); }
static void stage_ctrl_preview_reload(void)            { stage_host_ctrl(8, NULL); }
static void stage_ctrl_preview_restart(void)           { stage_host_ctrl(9, NULL); }
static void stage_ctrl_restart_app(void)               { stage_host_ctrl(10, NULL); }

static HostControlAPI guest_host_control = {
    .view = NULL,
    .switch_app = stage_ctrl_switch_app,
    .restart_app = stage_ctrl_restart_app,
    .launch_window = stage_ctrl_launch_window,
    .open_overlay = stage_ctrl_open_overlay,
    .refresh_apps = stage_ctrl_refresh_apps,
    .clear_error = stage_ctrl_clear_error,
    .preview_load = stage_ctrl_preview_load,
    .preview_unload = stage_ctrl_preview_unload,
    .preview_reload = stage_ctrl_preview_reload,
    .preview_restart = stage_ctrl_preview_restart,
    .preview_draw = preview_applet_draw,
    .preview_is_focused = preview_applet_is_focused,
};

static void stage_upd_cmd(int cmd) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh) return;
    sh->updater_cmd = cmd;
}
static void stage_upd_check(void)  { stage_upd_cmd(1); }
static void stage_upd_dl(void)     { stage_upd_cmd(2); }
static void stage_upd_cancel(void) { stage_upd_cmd(3); }
static void stage_upd_apply(void)  { stage_upd_cmd(4); }
static void stage_upd_set_url(const char *url) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh) return;
    s8_copy_z(s8_from_cstr(url ? url : ""), sh->updater_s0, sizeof(sh->updater_s0));
    sh->updater_cmd = 5;
}
static void stage_upd_set_auto(b32 enabled) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh) return;
    sh->updater_flag = enabled ? 1 : 0;
    sh->updater_cmd = 6;
}
static void stage_upd_set_token(const char *token) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh) return;
    s8_copy_z(s8_from_cstr(token ? token : ""), sh->updater_s0, sizeof(sh->updater_s0));
    sh->updater_cmd = 12;
}
static void stage_srv_start(u16 port, const char *bind_ip, const char *root_dir) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh) return;
    sh->updater_port = port;
    s8_copy_z(s8_from_cstr(bind_ip ? bind_ip : ""), sh->updater_s2, sizeof(sh->updater_s2));
    s8_copy_z(s8_from_cstr(root_dir ? root_dir : ""), sh->updater_s0, sizeof(sh->updater_s0));
    sh->updater_cmd = 7;
}
static void stage_srv_stop(void)    { stage_upd_cmd(8); }
static void stage_srv_refresh(void) { stage_upd_cmd(9); }
static void stage_srv_keygen(const char *key_path) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh) return;
    s8_copy_z(s8_from_cstr(key_path ? key_path : ""), sh->updater_s0, sizeof(sh->updater_s0));
    sh->updater_cmd = 10;
}
static void stage_srv_publish(const char *app_name, const char *version, const char *target,
                              const char *bin_path, const char *notes, const char *key_path) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh) return;
    s8_copy_z(s8_from_cstr(app_name ? app_name : ""), sh->updater_s2, sizeof(sh->updater_s2));
    s8_copy_z(s8_from_cstr(version ? version : ""), sh->updater_s3, sizeof(sh->updater_s3));
    s8_copy_z(s8_from_cstr(target ? target : ""), sh->updater_s4, sizeof(sh->updater_s4));
    s8_copy_z(s8_from_cstr(bin_path ? bin_path : ""), sh->updater_s0, sizeof(sh->updater_s0));
    s8_copy_z(s8_from_cstr(notes ? notes : ""), sh->updater_s5, sizeof(sh->updater_s5));
    s8_copy_z(s8_from_cstr(key_path ? key_path : ""), sh->updater_s1, sizeof(sh->updater_s1));
    sh->updater_cmd = 11;
}
static void stage_srv_user_add(const char *name) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh) return;
    s8_copy_z(s8_from_cstr(name ? name : ""), sh->updater_s2, sizeof(sh->updater_s2));
    sh->updater_cmd = 13;
}
static void stage_srv_user_set_revoked(const char *name, b32 revoked) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh) return;
    s8_copy_z(s8_from_cstr(name ? name : ""), sh->updater_s2, sizeof(sh->updater_s2));
    sh->updater_flag = revoked ? 1 : 0;
    sh->updater_cmd = 14;
}
static void stage_srv_user_rename(const char *old_name, const char *new_name) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh) return;
    s8_copy_z(s8_from_cstr(old_name ? old_name : ""), sh->updater_s2, sizeof(sh->updater_s2));
    s8_copy_z(s8_from_cstr(new_name ? new_name : ""), sh->updater_s0, sizeof(sh->updater_s0));
    sh->updater_cmd = 15;
}
static void stage_srv_set_require_token(b32 require_token) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh) return;
    sh->updater_flag = require_token ? 1 : 0;
    sh->updater_cmd = 16;
}

static u8 g_bcheck_pad_guest_upd[16];

static UpdaterAPI guest_updater = {
    .view = NULL,
    .check_now = stage_upd_check,
    .download = stage_upd_dl,
    .cancel = stage_upd_cancel,
    .apply_and_restart = stage_upd_apply,
    .set_feed_url = stage_upd_set_url,
    .set_auto_check = stage_upd_set_auto,
    .set_access_token = stage_upd_set_token,
    .server_view = NULL,
    .server_start = stage_srv_start,
    .server_stop = stage_srv_stop,
    .server_refresh = stage_srv_refresh,
    .server_keygen = stage_srv_keygen,
    .server_publish = stage_srv_publish,
    .server_user_add = stage_srv_user_add,
    .server_user_set_revoked = stage_srv_user_set_revoked,
    .server_user_rename = stage_srv_user_rename,
    .server_set_require_token = stage_srv_set_require_token,
};

enum {
    MC_SET_APP_NAME = 1,
    MC_SET_DIR = 2,
    MC_RESCAN = 3,
    MC_SET_SORT = 4,
    MC_SET_FILTER = 5,
    MC_SET_LIB_WIN = 6,
    MC_SET_PL_WIN = 7,
    MC_PLAY_LIB = 8,
    MC_PLAY_PL = 9,
    MC_SET_PAUSED = 10,
    MC_STOP = 11,
    MC_SEEK = 12,
    MC_TO_START = 13,
    MC_TO_END = 14,
    MC_SET_LOOP = 15,
    MC_SET_SHUFFLE = 16,
    MC_SET_VOLUME = 17,
    MC_UNDO_BEGIN = 18,
    MC_UNDO_END = 19,
    MC_PL_ADD_LIB = 20,
    MC_PL_REMOVE = 21,
    MC_PL_MOVE = 22,
    MC_PL_CLEAR = 23,
    MC_SET_CROP = 24,
    MC_CLEAR_CROP = 25,
    MC_SYNC_UNDO = 26,
    MC_BROWSE_DIR = 27,
    MC_AUTO_CROP = 28,
    MC_SET_FONT_PX = 29,
    MC_VERIFY_PRESENCE = 30,
    MC_PRUNE_MISSING = 31,
    MC_SET_PL_RECT = 32,
    MC_SET_THEME_ID = 33,
    MC_SET_NORMALIZE = 34,
    MC_SET_COLUMNS = 35,
    MC_SET_COL_WIDTH = 36,
    MC_SET_AUTOPLAY = 37,
    MC_BROWSE_FILES = 38,
    MC_SF_RESCAN = 39,
    MC_SF_ADD = 40,
    MC_SF_REMOVE = 41,
    MC_SF_SET_DEFAULT = 42,
    MC_SF_SET_TRACK = 43,
    MC_REMOVE_EXT_LIB_ROW = 44,
    MC_OPEN_NATIVE_PICKER = 45,
    MC_SET_LANG = 46,
    MC_SET_SHOW_SEEK_BTNS = 47,
    MC_REVEAL_PATH = 48,
};

static void stage_media_cmd(u32 op, u32 a0, u32 a1, f32 f0, f32 f1, const char *str) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh) return;
    /* Reserve the final queue slot exclusively for MC_UNDO_END so grouped undo
       cannot wedge undo_group_depth > 0 permanently on Host under saturation. */
    u32 limit = (op == MC_UNDO_END) ? (u32)MEDIA_CMD_QUEUE_MAX : (u32)(MEDIA_CMD_QUEUE_MAX - 1);
    if (sh->media_cmd_count >= limit) return;
    MediaWireCmd *c = &sh->media_cmds[sh->media_cmd_count++];
    MemoryZero(c, sizeof(*c));
    c->op = op;
    c->a0 = a0;
    c->a1 = a1;
    c->f0 = f0;
    c->f1 = f1;
    if (str && str[0]) s8_copy_z(s8_from_cstr(str), c->str, sizeof(c->str));
}

static void gmedia_set_app_name(const char *s)          { stage_media_cmd(MC_SET_APP_NAME, 0, 0, 0, 0, s); }
static void gmedia_set_dir(const char *s)               { stage_media_cmd(MC_SET_DIR, 0, 0, 0, 0, s); }
static void gmedia_rescan(void)                         { stage_media_cmd(MC_RESCAN, 0, 0, 0, 0, NULL); }
static void gmedia_set_sort(u32 col, b32 desc)          { stage_media_cmd(MC_SET_SORT, col, (u32)desc, 0, 0, NULL); }
static void gmedia_set_filter(const char *q)            { stage_media_cmd(MC_SET_FILTER, 0, 0, 0, 0, q); }
static void gmedia_set_lib_window(u32 off)              { stage_media_cmd(MC_SET_LIB_WIN, off, 0, 0, 0, NULL); }
static void gmedia_set_pl_window(u32 off)               { stage_media_cmd(MC_SET_PL_WIN, off, 0, 0, 0, NULL); }
static void gmedia_play_lib(u32 idx)                    { stage_media_cmd(MC_PLAY_LIB, idx, 0, 0, 0, NULL); }
static void gmedia_play_pl(u32 idx)                     { stage_media_cmd(MC_PLAY_PL, idx, 0, 0, 0, NULL); }
static void gmedia_set_paused(b32 p)                    { stage_media_cmd(MC_SET_PAUSED, (u32)p, 0, 0, 0, NULL); }
static void gmedia_stop(void)                           { stage_media_cmd(MC_STOP, 0, 0, 0, 0, NULL); }
static void gmedia_seek(f32 sec)                        { stage_media_cmd(MC_SEEK, 0, 0, sec, 0, NULL); }
static void gmedia_to_start(void)                       { stage_media_cmd(MC_TO_START, 0, 0, 0, 0, NULL); }
static void gmedia_to_end(void)                         { stage_media_cmd(MC_TO_END, 0, 0, 0, 0, NULL); }
static void gmedia_set_loop(u32 m)                      { stage_media_cmd(MC_SET_LOOP, m, 0, 0, 0, NULL); }
static void gmedia_set_shuffle(b32 sh)                  { stage_media_cmd(MC_SET_SHUFFLE, (u32)sh, 0, 0, 0, NULL); }
static void gmedia_set_volume(f32 v, b32 m)             { stage_media_cmd(MC_SET_VOLUME, (u32)m, 0, v, 0, NULL); }
static void gmedia_set_font_px(f32 fp)                  { stage_media_cmd(MC_SET_FONT_PX, 0, 0, fp, 0, NULL); }
static void gmedia_undo_begin(void)                     { stage_media_cmd(MC_UNDO_BEGIN, 0, 0, 0, 0, NULL); }
static void gmedia_undo_end(void)                       { stage_media_cmd(MC_UNDO_END, 0, 0, 0, 0, NULL); }
static void gmedia_pl_add_lib(u32 idx)                  { stage_media_cmd(MC_PL_ADD_LIB, idx, 0, 0, 0, NULL); }
static void gmedia_pl_remove(u32 idx)                   { stage_media_cmd(MC_PL_REMOVE, idx, 0, 0, 0, NULL); }
static void gmedia_pl_move(u32 f, u32 t)                { stage_media_cmd(MC_PL_MOVE, f, t, 0, 0, NULL); }
static void gmedia_pl_clear(void)                       { stage_media_cmd(MC_PL_CLEAR, 0, 0, 0, 0, NULL); }
static void gmedia_set_crop(f32 cs, f32 ce, b32 u)      { stage_media_cmd(MC_SET_CROP, (u32)u, 0, cs, ce, NULL); }
static void gmedia_clear_crop(void)                     { stage_media_cmd(MC_CLEAR_CROP, 0, 0, 0, 0, NULL); }
static void gmedia_auto_crop(void)                      { stage_media_cmd(MC_AUTO_CROP, 0, 0, 0, 0, NULL); }
static void gmedia_sync_undo(i32 cur)                   { stage_media_cmd(MC_SYNC_UNDO, (u32)cur, 0, 0, 0, NULL); }
static void gmedia_browse_dir(const char *s)            { stage_media_cmd(MC_BROWSE_DIR, 0, 0, 0, 0, s); }
static void gmedia_verify_presence(void)                { stage_media_cmd(MC_VERIFY_PRESENCE, 0, 0, 0, 0, NULL); }
static void gmedia_prune_missing(void)                  { stage_media_cmd(MC_PRUNE_MISSING, 0, 0, 0, 0, NULL); }
static void gmedia_set_pl_rect(i32 x, i32 y, i32 w, i32 h) {
    stage_media_cmd(MC_SET_PL_RECT, (u32)x, (u32)y, (f32)w, (f32)h, NULL);
}
static void gmedia_set_theme_id(i32 tid)                { stage_media_cmd(MC_SET_THEME_ID, (u32)tid, 0, 0, 0, NULL); }
static void gmedia_set_normalize(b32 en)                { stage_media_cmd(MC_SET_NORMALIZE, (u32)en, 0, 0, 0, NULL); }
static void gmedia_set_autoplay(b32 en)                 { stage_media_cmd(MC_SET_AUTOPLAY, (u32)en, 0, 0, 0, NULL); }
static void gmedia_set_show_seek_btns(b32 en)           { stage_media_cmd(MC_SET_SHOW_SEEK_BTNS, (u32)en, 0, 0, 0, NULL); }
static void gmedia_set_columns(u32 mask, i32 dm, const char *ckey) {
    stage_media_cmd(MC_SET_COLUMNS, mask, (u32)dm, 0, 0, ckey);
}
static void gmedia_set_col_width(u32 idx, f32 w)        { stage_media_cmd(MC_SET_COL_WIDTH, idx, 0, w, 0, NULL); }
static void gmedia_browse_files(const char *s, u32 mode) { stage_media_cmd(MC_BROWSE_FILES, mode, 0, 0, 0, s); }
static void gmedia_sf_rescan(void)                      { stage_media_cmd(MC_SF_RESCAN, 0, 0, 0, 0, NULL); }
static void gmedia_sf_add(const char *p, b32 act, b32 def) {
    stage_media_cmd(MC_SF_ADD, (u32)act, (u32)def, 0, 0, p);
}
static void gmedia_sf_remove(const char *p)             { stage_media_cmd(MC_SF_REMOVE, 0, 0, 0, 0, p); }
static void gmedia_sf_set_default(const char *r)        { stage_media_cmd(MC_SF_SET_DEFAULT, 0, 0, 0, 0, r); }
static void gmedia_sf_set_track(const char *r)          { stage_media_cmd(MC_SF_SET_TRACK, 0, 0, 0, 0, r); }
static void gmedia_remove_ext_lib_row(u32 idx)          { stage_media_cmd(MC_REMOVE_EXT_LIB_ROW, idx, 0, 0, 0, NULL); }
static void gmedia_open_native_picker(u32 mode, const char *start_dir, b32 apply_to_active, b32 set_as_default) {
    u32 flags = (apply_to_active ? 1u : 0u) | (set_as_default ? 2u : 0u);
    stage_media_cmd(MC_OPEN_NATIVE_PICKER, mode, flags, 0, 0, start_dir);
}
static void gmedia_reveal_path(const char *path)            { stage_media_cmd(MC_REVEAL_PATH, 0, 0, 0, 0, path); }
static void gmedia_set_lang(const char *code)           { stage_media_cmd(MC_SET_LANG, 0, 0, 0, 0, code); }

static MediaAPI guest_media = {
    .view = NULL,
    .set_app_name = gmedia_set_app_name,
    .set_dir = gmedia_set_dir,
    .rescan = gmedia_rescan,
    .set_sort = gmedia_set_sort,
    .set_filter = gmedia_set_filter,
    .set_lib_window = gmedia_set_lib_window,
    .set_pl_window = gmedia_set_pl_window,
    .play_library_row = gmedia_play_lib,
    .play_playlist_row = gmedia_play_pl,
    .set_paused = gmedia_set_paused,
    .stop = gmedia_stop,
    .seek = gmedia_seek,
    .to_start = gmedia_to_start,
    .to_end = gmedia_to_end,
    .set_loop = gmedia_set_loop,
    .set_shuffle = gmedia_set_shuffle,
    .set_volume = gmedia_set_volume,
    .set_font_px = gmedia_set_font_px,
    .undo_begin_group = gmedia_undo_begin,
    .undo_end_group = gmedia_undo_end,
    .playlist_add_lib_row = gmedia_pl_add_lib,
    .playlist_remove_row = gmedia_pl_remove,
    .playlist_move_row = gmedia_pl_move,
    .playlist_clear = gmedia_pl_clear,
    .set_crop = gmedia_set_crop,
    .clear_crop = gmedia_clear_crop,
    .auto_crop = gmedia_auto_crop,
    .sync_undo_cursor = gmedia_sync_undo,
    .browse_dir = gmedia_browse_dir,
    .verify_presence = gmedia_verify_presence,
    .prune_missing = gmedia_prune_missing,
    .set_playlist_rect = gmedia_set_pl_rect,
    .set_theme_id = gmedia_set_theme_id,
    .set_normalize = gmedia_set_normalize,
    .set_autoplay = gmedia_set_autoplay,
    .set_show_seek_btns = gmedia_set_show_seek_btns,
    .set_columns = gmedia_set_columns,
    .set_col_width = gmedia_set_col_width,
    .browse_files = gmedia_browse_files,
    .soundfont_rescan = gmedia_sf_rescan,
    .soundfont_add = gmedia_sf_add,
    .soundfont_remove = gmedia_sf_remove,
    .soundfont_set_default = gmedia_sf_set_default,
    .soundfont_set_track = gmedia_sf_set_track,
    .remove_external_lib_row = gmedia_remove_ext_lib_row,
    .open_native_picker = gmedia_open_native_picker,
    .reveal_path = gmedia_reveal_path,
    .lookup_extra_tag = media_lookup_extra_tag,
    .row_has_tags = media_row_has_tags,
    .row_effective_dur = media_row_effective_dur,
    .format_expected_path = media_format_expected_path,
    .rank_soundfonts = media_rank_soundfonts,
    .set_lang = gmedia_set_lang,
};

static MediaView *guest_media_map = NULL;
static void install_media_shm(int ipc_fd) {
    int fd = os_fd_recv(ipc_fd, 'M');
    if (fd < 0) return;
    if (guest_media_map) os_shm_unmap(guest_media_map, MEDIA_VIEW_MAP_BYTES);
    guest_media_map = (MediaView *)os_shm_map(fd, MEDIA_VIEW_MAP_BYTES, 0);
    os_fd_close(fd);
    if (guest_media_map) {
        guest_media.view = guest_media_map;
        g_rt.host_api.media = &guest_media;
    }
}

static void host_drain_media_cmds(const GuestShared *stage) {
    if (!stage) return;
    u32 n = stage->media_cmd_count;
    if (n == 0u) return;
    if (n > MEDIA_CMD_QUEUE_MAX) n = MEDIA_CMD_QUEUE_MAX;
    for (u32 i = 0; i < n; ++i) {
        MediaWireCmd c = stage->media_cmds[i];
        c.str[sizeof(c.str) - 1] = '\0';
        switch (c.op) {
            case MC_SET_APP_NAME: media_set_app_name(c.str); break;
            case MC_SET_DIR:      media_set_dir(c.str); break;
            case MC_RESCAN:       media_rescan(); break;
            case MC_SET_SORT:     media_set_sort(c.a0, (b32)c.a1); break;
            case MC_SET_FILTER:   media_set_filter(c.str); break;
            case MC_SET_LIB_WIN:  media_set_lib_window(c.a0); break;
            case MC_SET_PL_WIN:   media_set_pl_window(c.a0); break;
            case MC_PLAY_LIB:     media_play_library_row(c.a0); break;
            case MC_PLAY_PL:      media_play_playlist_row(c.a0); break;
            case MC_SET_PAUSED:   media_set_paused((b32)c.a0); break;
            case MC_STOP:         media_stop(); break;
            case MC_SEEK:         media_seek(c.f0); break;
            case MC_TO_START:     media_to_start(); break;
            case MC_TO_END:       media_to_end(); break;
            case MC_SET_LOOP:     media_set_loop(c.a0); break;
            case MC_SET_SHUFFLE:  media_set_shuffle((b32)c.a0); break;
            case MC_SET_VOLUME:   media_set_volume(c.f0, (b32)c.a0); break;
            case MC_SET_FONT_PX:  media_set_font_px(c.f0); break;
            case MC_UNDO_BEGIN:   media_undo_begin_group(); break;
            case MC_UNDO_END:     media_undo_end_group(); break;
            case MC_PL_ADD_LIB:   media_playlist_add_lib_row(c.a0); break;
            case MC_PL_REMOVE:    media_playlist_remove_row(c.a0); break;
            case MC_PL_MOVE:      media_playlist_move_row(c.a0, c.a1); break;
            case MC_PL_CLEAR:     media_playlist_clear(); break;
            case MC_SET_CROP:     media_set_crop(c.f0, c.f1, (b32)c.a0); break;
            case MC_CLEAR_CROP:   media_clear_crop(); break;
            case MC_AUTO_CROP:    media_auto_crop(); break;
            case MC_SYNC_UNDO:    media_sync_undo_cursor((i32)c.a0); break;
            case MC_BROWSE_DIR:      media_browse_dir(c.str); break;
            case MC_VERIFY_PRESENCE: media_verify_presence(); break;
            case MC_PRUNE_MISSING:   media_prune_missing(); break;
            case MC_SET_PL_RECT:     media_set_playlist_rect((i32)c.a0, (i32)c.a1, (i32)c.f0, (i32)c.f1); break;
            case MC_SET_THEME_ID:    media_set_theme_id((i32)c.a0); break;
            case MC_SET_NORMALIZE:   media_set_normalize((b32)c.a0); break;
            case MC_SET_AUTOPLAY:    media_set_autoplay((b32)c.a0); break;
            case MC_SET_SHOW_SEEK_BTNS: media_set_show_seek_btns((b32)c.a0); break;
            case MC_SET_COLUMNS:     media_set_columns(c.a0, (i32)c.a1, c.str); break;
            case MC_SET_COL_WIDTH:   media_set_col_width(c.a0, c.f0); break;
            case MC_BROWSE_FILES:    media_browse_files(c.str, c.a0); break;
            case MC_SF_RESCAN:       media_soundfont_rescan(); break;
            case MC_SF_ADD:          media_soundfont_add(c.str, (b32)c.a0, (b32)c.a1); break;
            case MC_SF_REMOVE:       media_soundfont_remove(c.str); break;
            case MC_SF_SET_DEFAULT:  media_soundfont_set_default(c.str); break;
            case MC_SF_SET_TRACK:    media_soundfont_set_track(c.str); break;
            case MC_REMOVE_EXT_LIB_ROW: media_remove_external_lib_row(c.a0); break;
            case MC_OPEN_NATIVE_PICKER:
                media_open_native_picker(c.a0, c.str, (c.a1 & 1u) ? 1 : 0, (c.a1 & 2u) ? 1 : 0);
                break;
            case MC_REVEAL_PATH:
                media_reveal_path(c.str);
                break;
            case MC_SET_LANG:
                media_set_lang(c.str);
                break;
            default: break;
        }
    }
}

_Static_assert(offsetof(ProjectView, tree_count) == PROJECT_META_PAGE_BYTES,
               "ProjectView tree section must begin on a 4096-byte page boundary");
_Static_assert(sizeof(ProjectView) <= PROJECT_VIEW_MAP_BYTES,
               "ProjectView must fit inside PROJECT_VIEW_MAP_BYTES");

enum {
    PROJECT_SWAP_META = 1u,
    PROJECT_SWAP_TREE = 2u,
    PROJECT_META_POOL_SLOTS = 256u,
    PROJECT_TREE_POOL_SLOTS = 128u,
    PROJECT_FD_MARKER = 'P',
};

typedef struct {
    u32 meta_slots;
    u32 tree_slots;
} ProjectPoolsMsg;

typedef struct {
    u32 flags;
    u32 meta_slot;
    u32 tree_slot;
    u32 reserved;
} ProjectSwapMsg;

static int ipc_send_fd(int socket_fd, int file_descriptor) {
    return os_fd_send(socket_fd, file_descriptor, PROJECT_FD_MARKER) ? 0 : -1;
}

static int ipc_recv_fd(int socket_fd) {
    return os_fd_recv(socket_fd, PROJECT_FD_MARKER);
}

static unsigned char *guest_view_map = NULL;
static int guest_meta_ro_fd = -1;
static int guest_tree_ro_fd = -1;
static u32 guest_meta_slots = 0;
static u32 guest_tree_slots = 0;
static int accepting_request;

static void defer_project_request(const char *command) {
    GuestShared *shared = (GuestShared *)g_rt.crash_report;
    if (!accepting_request || !shared || !command || !*command) return;
    OS_ASSERT(shared->project_command_count < PROJECT_COMMAND_QUEUE_MAX,
              "Guest project command queue overflow");
    usize available = PROJECT_COMMAND_BUFFER_MAX - shared->project_command_used;
    usize length = cstr_nlen(command, available);
    OS_ASSERT(available > 1 && length > 0 && length < available,
              "Guest project command buffer overflow");
    unsigned offset = shared->project_command_used;
    MemoryCopy(shared->project_command_buffer + offset, command, length + 1);
    shared->project_command_offsets[shared->project_command_count++] = offset;
    shared->project_command_used = offset + (unsigned)(length + 1);
}

static ProjectAPI guest_project = { NULL, defer_project_request };

static void install_project_pools(int ipc_fd, const unsigned char *data, u32 length) {
    if (length != sizeof(ProjectPoolsMsg)) os_exit_immediate(2);
    ProjectPoolsMsg msg;
    MemoryCopy(&msg, data, sizeof(msg));
    int meta_fd = ipc_recv_fd(ipc_fd);
    int tree_fd = ipc_recv_fd(ipc_fd);
    if (meta_fd < 0 || tree_fd < 0 || msg.meta_slots == 0 || msg.tree_slots == 0) os_exit_immediate(2);
    if (guest_meta_ro_fd >= 0) os_fd_close(guest_meta_ro_fd);
    if (guest_tree_ro_fd >= 0) os_fd_close(guest_tree_ro_fd);
    guest_meta_ro_fd = meta_fd;
    guest_tree_ro_fd = tree_fd;
    guest_meta_slots = msg.meta_slots;
    guest_tree_slots = msg.tree_slots;
    if (!guest_view_map) {
        void *reserved = os_shm_reserve_readonly(PROJECT_VIEW_MAP_BYTES);
        if (!reserved) os_exit_immediate(2);
        guest_view_map = (unsigned char *)reserved;
        guest_project.view = (const ProjectView *)guest_view_map;
    }
    g_rt.host_api.project = &guest_project;
}

static void install_project_swap(const unsigned char *data, u32 length) {
    if (length != sizeof(ProjectSwapMsg) || !guest_view_map ||
        guest_meta_ro_fd < 0 || guest_tree_ro_fd < 0) os_exit_immediate(2);
    ProjectSwapMsg msg;
    MemoryCopy(&msg, data, sizeof(msg));
    if (msg.flags & PROJECT_SWAP_META) {
        if (msg.meta_slot >= guest_meta_slots) os_exit_immediate(2);
        u64 offset = (u64)msg.meta_slot * (u64)PROJECT_META_PAGE_BYTES;
        if (!os_shm_remap_slice(guest_view_map, 0, PROJECT_META_PAGE_BYTES,
                                guest_meta_ro_fd, offset)) os_exit_immediate(2);
    }
    if (msg.flags & PROJECT_SWAP_TREE) {
        if (msg.tree_slot >= guest_tree_slots) os_exit_immediate(2);
        u64 offset = (u64)msg.tree_slot * (u64)PROJECT_TREE_PAGE_BYTES;
        if (!os_shm_remap_slice(guest_view_map, PROJECT_META_PAGE_BYTES, PROJECT_TREE_PAGE_BYTES,
                                guest_tree_ro_fd, offset)) os_exit_immediate(2);
    }
    g_rt.host_api.project = &guest_project;
}

typedef struct {
    int rw_fd;
    int ro_fd;
    unsigned char *rw_map;
    usize slot_bytes;
    unsigned slot_count;
    unsigned *slot_refs;
} PageSlotPool;

#ifdef USE_LIBTCC_JIT
static int page_pool_init(PageSlotPool *pool, const char *name, usize slot_bytes, unsigned slot_count) {
    if (pool->rw_fd >= 0) return 1;
    usize total_bytes = slot_bytes * slot_count;
    int rw_fd = os_shm_create(name, total_bytes, 0);
    if (rw_fd < 0) return 0;
    int ro_fd = os_shm_open_readonly(rw_fd);
    if (ro_fd < 0) {
        os_fd_close(rw_fd);
        return 0;
    }
    void *mapped = os_shm_map(rw_fd, total_bytes, 1);
    unsigned *refs = (unsigned *)os_mem_calloc(slot_count, sizeof(unsigned));
    if (!mapped || !refs) {
        if (mapped) os_shm_unmap(mapped, total_bytes);
        os_mem_free(refs);
        os_fd_close(ro_fd);
        os_fd_close(rw_fd);
        return 0;
    }
    pool->rw_fd = rw_fd;
    pool->ro_fd = ro_fd;
    pool->rw_map = (unsigned char *)mapped;
    pool->slot_bytes = slot_bytes;
    pool->slot_count = slot_count;
    pool->slot_refs = refs;
    return 1;
}

static void page_pool_shutdown(PageSlotPool *pool) {
    if (pool->rw_map) os_shm_unmap(pool->rw_map, pool->slot_bytes * pool->slot_count);
    os_mem_free(pool->slot_refs);
    if (pool->ro_fd >= 0) os_fd_close(pool->ro_fd);
    if (pool->rw_fd >= 0) os_fd_close(pool->rw_fd);
    pool->rw_fd = -1;
    pool->ro_fd = -1;
    pool->rw_map = NULL;
    pool->slot_refs = NULL;
    pool->slot_count = 0;
}
#else
static void page_pool_shutdown(PageSlotPool *pool) { (void)pool; }
#endif

#ifdef USE_LIBTCC_JIT
static int page_pool_alloc(PageSlotPool *pool, const void *source, usize copy_bytes, unsigned *out_slot) {
    if (!pool || pool->rw_fd < 0 || copy_bytes > pool->slot_bytes) return 0;
    for (unsigned slot = 0; slot < pool->slot_count; ++slot) {
        if (pool->slot_refs[slot] == 0) {
            unsigned char *destination = pool->rw_map + (usize)slot * pool->slot_bytes;
            MemoryCopy(destination, source, copy_bytes);
            if (copy_bytes < pool->slot_bytes) {
                MemoryZero(destination + copy_bytes, pool->slot_bytes - copy_bytes);
            }
            pool->slot_refs[slot] = 1;
            *out_slot = slot;
            return 1;
        }
    }
    return 0;
}

static void page_pool_retain(PageSlotPool *pool, unsigned slot) {
    if (pool && pool->slot_refs && slot < pool->slot_count) pool->slot_refs[slot]++;
}
#endif

static void page_pool_release(PageSlotPool *pool, unsigned slot) {
    if (!pool || !pool->slot_refs || slot >= pool->slot_count || pool->slot_refs[slot] == 0) return;
    if (--pool->slot_refs[slot] == 0) {
        os_shm_punch_hole(pool->rw_fd, (u64)slot * (u64)pool->slot_bytes, pool->slot_bytes);
    }
}

/* Each ring slot owns a reference, so truncating the input ring and writing
   a branch replaces exactly the corresponding versions. Pin the checkpoint
   independently: its own input can age out while the entire tail still fits. */
typedef struct {
    unsigned refs;
    u64 revision;
    u64 tree_revision;
    unsigned meta_slot;
    unsigned tree_slot;
} ProjectVersion;

static struct {
    PageSlotPool meta_pool;
    PageSlotPool tree_pool;
    unsigned char *host_view_map;
    unsigned host_mapped_meta_slot;
    unsigned host_mapped_tree_slot;
    int host_view_bound;
    ProjectVersion *initial, *checkpoint, *cursor, *latest;
    struct { u64 tick; ProjectVersion *version; } ring[INPUT_HISTORY_MAX];
    int pools_sent;
    int sent;
    u64 sent_revision;
    u64 sent_tree_revision;
    unsigned sent_meta_slot;
    unsigned sent_tree_slot;
} projects = {
    .meta_pool = { .rw_fd = -1, .ro_fd = -1 },
    .tree_pool = { .rw_fd = -1, .ro_fd = -1 },
};

static void host_sync_view_map(const ProjectVersion *version) {
    if (!version || projects.meta_pool.ro_fd < 0 || projects.tree_pool.ro_fd < 0) return;
    if (!projects.host_view_map) {
        void *reserved = os_shm_reserve_readonly(PROJECT_VIEW_MAP_BYTES);
        if (!reserved) return;
        projects.host_view_map = (unsigned char *)reserved;
        projects.host_view_bound = 0;
    }
    if (!projects.host_view_bound || projects.host_mapped_meta_slot != version->meta_slot) {
        u64 offset = (u64)version->meta_slot * (u64)PROJECT_META_PAGE_BYTES;
        if (os_shm_remap_slice(projects.host_view_map, 0, PROJECT_META_PAGE_BYTES,
                               projects.meta_pool.ro_fd, offset)) {
            projects.host_mapped_meta_slot = version->meta_slot;
        }
    }
    if (!projects.host_view_bound || projects.host_mapped_tree_slot != version->tree_slot) {
        u64 offset = (u64)version->tree_slot * (u64)PROJECT_TREE_PAGE_BYTES;
        if (os_shm_remap_slice(projects.host_view_map, PROJECT_META_PAGE_BYTES, PROJECT_TREE_PAGE_BYTES,
                               projects.tree_pool.ro_fd, offset)) {
            projects.host_mapped_tree_slot = version->tree_slot;
        }
    }
    projects.host_view_bound = 1;
}

static void bind_version(ProjectVersion **slot, ProjectVersion *version) {
    if (version) version->refs++;
    if (*slot && !--(*slot)->refs) {
        page_pool_release(&projects.meta_pool, (*slot)->meta_slot);
        page_pool_release(&projects.tree_pool, (*slot)->tree_slot);
        os_mem_free(*slot);
    }
    *slot = version;
    if (slot == &projects.cursor && version) host_sync_view_map(version);
}

static void project_ring_clear(void) {
    for (int i = 0; i < INPUT_HISTORY_MAX; ++i) {
        bind_version(&projects.ring[i].version, NULL);
        projects.ring[i].tick = 0;
    }
}

static void project_ring_release_through(u64 tick) {
    for (int i = 0; i < INPUT_HISTORY_MAX; ++i) {
        if (projects.ring[i].version && projects.ring[i].tick <= tick) {
            bind_version(&projects.ring[i].version, NULL);
            projects.ring[i].tick = 0;
        }
    }
}

const ProjectView *host_project_view(void) {
    if (!projects.cursor) return NULL;
    host_sync_view_map(projects.cursor);
    return projects.host_view_bound ? (const ProjectView *)projects.host_view_map : NULL;
}

int host_project_needs_redraw(void) {
#ifdef USE_LIBTCC_JIT
    if (!projects.initial) return 0;
    const ProjectView *v = project_current();
    return v && (!projects.cursor || projects.cursor->revision != v->revision);
#else
    return 0;
#endif
}

#ifdef USE_LIBTCC_JIT
static ProjectVersion *latest_version(void) {
    const ProjectView *view = project_current();
    if (!view) return NULL;
    if (projects.latest && projects.latest->revision == view->revision) return projects.latest;
    if (projects.cursor && projects.cursor->revision == view->revision) return projects.cursor;
    if (!page_pool_init(&projects.meta_pool, "fastc-project-meta",
                        PROJECT_META_PAGE_BYTES, PROJECT_META_POOL_SLOTS) ||
        !page_pool_init(&projects.tree_pool, "fastc-project-tree",
                        PROJECT_TREE_PAGE_BYTES, PROJECT_TREE_POOL_SLOTS)) {
        return NULL;
    }

    unsigned meta_slot = 0;
    unsigned tree_slot = 0;
    if (!page_pool_alloc(&projects.meta_pool, view, sizeof(ProjectViewMetaLayout), &meta_slot))
        return NULL;

    ProjectVersion *reuse_source = projects.latest ? projects.latest : projects.cursor;
    if (reuse_source && reuse_source->tree_revision == view->tree_revision) {
        tree_slot = reuse_source->tree_slot;
        page_pool_retain(&projects.tree_pool, tree_slot);
    } else {
        const unsigned char *tree_source = (const unsigned char *)view + PROJECT_META_PAGE_BYTES;
        usize tree_copy_bytes = sizeof(ProjectView) - PROJECT_META_PAGE_BYTES;
        if (!page_pool_alloc(&projects.tree_pool, tree_source, tree_copy_bytes, &tree_slot)) {
            page_pool_release(&projects.meta_pool, meta_slot);
            return NULL;
        }
    }

    ProjectVersion *version = (ProjectVersion *)os_mem_alloc(sizeof(*version));
    if (!version) {
        page_pool_release(&projects.meta_pool, meta_slot);
        page_pool_release(&projects.tree_pool, tree_slot);
        return NULL;
    }
    *version = (ProjectVersion){
        .refs = 0,
        .revision = view->revision,
        .tree_revision = view->tree_revision,
        .meta_slot = meta_slot,
        .tree_slot = tree_slot,
    };
    bind_version(&projects.latest, version);
    return version;
}
#endif

static char runner_schema[65537];
static struct {
    char schema[65537];
    u64 tick;
    int gen;
    usize bytes;
    unsigned char *pair, *data, *previous;
    usize capacity;
    int adjacent;
} committed;

static void stage_state(u64 tick) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh || g_rt.guest.app_state_sz > sizeof(sh->data)) os_exit_immediate(2);
    MemoryCopy(sh->data, g_rt.guest.app_state, g_rt.guest.app_state_sz);
    sh->bytes = g_rt.guest.app_state_sz;
    sh->gen = g_rt.active_gen;
    sh->tick = tick;
}

static int commit_stage(u64 tick, int new_schema) {
    const GuestShared *sh = (const GuestShared *)g_rt.crash_report;
    if (!sh || sh->tick != tick || sh->gen != g_rt.active_gen || !sh->bytes ||
        sh->bytes > sizeof(sh->data) || (!new_schema && sh->bytes != committed.bytes)) return 0;
    /* Rotate buffers rather than copy a second time. A new activation or
       recovery starts a baseline, not an adjacent simulation step. */
    if (sh->bytes > committed.capacity) {
        unsigned char *pair = os_mem_alloc(2 * sh->bytes);
        if (!pair) return 0;
        os_mem_free(committed.pair);
        committed.pair = pair;
        committed.data = pair;
        committed.previous = pair + sh->bytes;
        committed.capacity = sh->bytes;
    }
    committed.adjacent = !new_schema && tick == committed.tick + 1;
    unsigned char *tmp = committed.previous;
    committed.previous = committed.data;
    committed.data = tmp;
    if (new_schema) s8_copy_z(s8_from_cstr(runner_schema), committed.schema, sizeof committed.schema);
    committed.tick = tick;
    committed.gen = sh->gen;
    committed.bytes = sh->bytes;
    MemoryCopy(committed.data, sh->data, committed.bytes);
    return 1;
}

const unsigned char *host_previous_state(void) {
    return committed.adjacent ? committed.previous : NULL;
}

int host_committed_view(const char **schema, const void **state, usize *bytes, u64 *tick, int *gen) {
    if (!committed.bytes) return 0;
    *schema = committed.schema;
    *state = committed.data;
    *bytes = committed.bytes;
    *tick = committed.tick;
    *gen = committed.gen;
    return 1;
}

/* ================= CrashReport writer (Guest side, async-signal-safe-ish) ================= */
static void crash_begin_write(void) {
    CrashReport *cr = g_rt.crash_report;
    if (!cr) return;
    __atomic_fetch_add(&cr->seq, 1, __ATOMIC_SEQ_CST);
}
static void crash_end_write(void) {
    CrashReport *cr = g_rt.crash_report;
    if (!cr) return;
    __atomic_fetch_add(&cr->seq, 1, __ATOMIC_SEQ_CST);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

static void crash_copy_str(char *dst, usize cap, const char *src) {
    if (!dst || cap == 0) return;
    usize i = 0;
    if (src) for (; src[i] && i + 1 < cap; i++) dst[i] = src[i];
    dst[i] = '\0';
}

static void crash_populate_regions(CrashReport *cr) {
    cr->gen         = (u32)g_rt.active_gen;
    cr->tick        = g_rt.committed_tick + 1;
    cr->state_addr  = (u64)(uptr)g_rt.guest.app_state;
    cr->state_bytes = (u64)g_rt.guest.app_state_sz;
    cr->app_addr    = (u64)(uptr)&g_rt.guest.app;
    cr->app_bytes   = (u64)sizeof(g_rt.guest.app);
    cr->arena_addr  = (u64)(uptr)g_rt.guest.frame_arena.base;
    cr->arena_bytes = (u64)g_rt.guest.frame_arena.cap;
}

void crash_report_write_bounds_ex(const char *file, int line, const char *func, const char *msg,
                                  u64 fault_addr, u64 access_size,
                                  u64 region_lo, u64 region_hi,
                                  const CrashFrame *frames, int frame_count) {
    CrashReport *cr = g_rt.crash_report;
    if (!cr) return;
    crash_begin_write();
    cr->kind = 1;
    cr->sig = 0;
    cr->si_code = 0;
    cr->line = line;
    crash_copy_str(cr->file, sizeof(cr->file), file);
    crash_copy_str(cr->func, sizeof(cr->func), func);
    crash_copy_str(cr->msg, sizeof(cr->msg), msg);
    cr->fault_addr  = fault_addr;
    cr->access_size = access_size;
    cr->region_lo   = region_lo;
    cr->region_hi   = region_hi;
    crash_populate_regions(cr);
    cr->frame_count = 0;
    if (frames && frame_count > 0) {
        int n = frame_count < CRASH_BT_MAX ? frame_count : CRASH_BT_MAX;
        MemoryCopy(cr->frames, frames, (usize)n * sizeof(CrashFrame));
        cr->frame_count = n;
    }
    cr->bt_count = 0;
    cr->magic = CRASH_REPORT_MAGIC;
    crash_end_write();
}

static void record_signal_frame(CrashFrame *cf, uptr pc, uptr mod_load,
                                uptr mod_lo, uptr mod_hi) {
    cf->raw_pc = (u64)pc;
    cf->func[0] = '\0';
    cf->file[0] = '\0';
    cf->line = 0;
    if (mod_hi > mod_lo && pc >= mod_lo && pc < mod_hi) {
        cf->is_module = 1;
        cf->module_offset = (u64)(pc - mod_load);
    } else {
        cf->is_module = 0;
        cf->module_offset = 0;
    }
}

static void guest_fatal_crash_handler(const OsCrashSignal *info) {
    CrashReport *cr = g_rt.crash_report;
    if (cr && info) {
        uptr mod_load = g_rt.guest.mod_load;
        uptr mod_lo   = g_rt.guest.mod_lo;
        uptr mod_hi   = g_rt.guest.mod_hi;
        uptr rip = info->pc;
        uptr rbp = info->fp;
        crash_begin_write();
        cr->kind = info->kind;
        cr->sig = info->sig;
        cr->si_code = info->si_code;
        cr->line = 0;
        crash_copy_str(cr->file, sizeof(cr->file), g_rt.app_c_path);
        crash_copy_str(cr->func, sizeof(cr->func), "signal");
        crash_copy_str(cr->msg, sizeof(cr->msg), os_crash_signal_name(info->sig));
        cr->fault_addr = info->fault_addr;
        cr->access_size = 0;
        cr->region_lo = 0;
        cr->region_hi = 0;
        crash_populate_regions(cr);
        cr->frame_count = 0;
        cr->bt_count = 0;
        if (rip) {
            record_signal_frame(&cr->frames[0], rip, mod_load, mod_lo, mod_hi);
            cr->frame_count = 1;
        }
        cr->magic = CRASH_REPORT_MAGIC;
        /* Commit frame 0 BEFORE walking callers in case RBP is corrupt. */
        crash_end_write();

        void **frame = (void **)rbp;
        for (int i = 0; frame && i < CRASH_BT_MAX - 1 && cr->frame_count < CRASH_BT_MAX; i++) {
            uptr faddr = (uptr)frame;
            if (faddr < 4096 || (faddr & (sizeof(void *) - 1)) != 0) break;
            uptr next = (uptr)frame[0];
            uptr ret  = (uptr)frame[1];
            if (ret > 1) {
                crash_begin_write();
                record_signal_frame(&cr->frames[cr->frame_count], ret - 1, mod_load, mod_lo, mod_hi);
                cr->frame_count++;
                crash_end_write();
            }
            if (!next || (next & (sizeof(void *) - 1)) != 0) break;
            uptr step = next - faddr;
            if (step < 2 * sizeof(void *) || step > 65536) break;
            frame = (void **)next;
        }
    }
    fastc_prof_emergency_flush();
    os_exit_immediate(GUEST_EXIT_CRASH);
}

void guest_install_crash_handlers(void) {
    os_install_crash_signals(guest_fatal_crash_handler);
}

/* ================= IPC framing ================= */
static int ipc_write_all(int fd, const void *buf, usize len) {
    return os_ipc_write_all(fd, buf, len) ? 0 : -1;
}

static int ipc_read_all(int fd, void *buf, usize len) {
    return os_ipc_read_all(fd, buf, len) ? 0 : -1;
}

static int ipc_send(int fd, u32 type, const void *payload, u32 len) {
    u32 hdr[2];
    hdr[0] = type;
    hdr[1] = len;
    if (ipc_write_all(fd, hdr, sizeof(hdr)) < 0) return -1;
    if (len > 0 && ipc_write_all(fd, payload, len) < 0) return -1;
    return 0;
}

static int ipc_recv(int fd, u32 *type_out, unsigned char **payload_out, u32 *len_out) {
    u32 hdr[2];
    if (ipc_read_all(fd, hdr, sizeof(hdr)) < 0) return -1;
    if (hdr[1] > GMSG_MAX_PAYLOAD) return -1;
    unsigned char *buf = NULL;
    if (hdr[1] > 0) {
        buf = (unsigned char *)os_mem_alloc((usize)hdr[1] + 1);
        if (!buf) return -1;
        if (ipc_read_all(fd, buf, hdr[1]) < 0) {
            os_mem_free(buf);
            return -1;
        }
    }
    if (buf) buf[hdr[1]] = 0;
    *type_out = hdr[0];
    *payload_out = buf;
    *len_out = hdr[1];
    return 0;
}

/* ================= DrawStream command serialization ================= */
static int wire_cmd_pack(WireCmd *w, const DrawCmd *cmd, const DrawStream *ds) {
    MemoryZero(w, sizeof(*w));
    w->type = cmd->type;
    switch (cmd->type) {
        case DRAW_CMD_CLIP:
            w->u.rect.x = cmd->u.clip.rect.x;
            w->u.rect.y = cmd->u.clip.rect.y;
            w->u.rect.w = cmd->u.clip.rect.w;
            w->u.rect.h = cmd->u.clip.rect.h;
            w->u.rect.rgba = 0;
            return 1;
        case DRAW_CMD_RECT:
            w->u.rect.x = cmd->u.rect.rect.x;
            w->u.rect.y = cmd->u.rect.rect.y;
            w->u.rect.w = cmd->u.rect.rect.w;
            w->u.rect.h = cmd->u.rect.rect.h;
            w->u.rect.rgba = ((u32)cmd->u.rect.color.r | ((u32)cmd->u.rect.color.g << 8) |
                              ((u32)cmd->u.rect.color.b << 16) | ((u32)cmd->u.rect.color.a << 24));
            return 1;
        case DRAW_CMD_TEXT:
            (void)ds;
            w->u.text.font_tag = cmd->u.text.font_tag;
            w->u.text.font_px = cmd->u.text.font_px;
            w->u.text.x = cmd->u.text.pos.x;
            w->u.text.y = cmd->u.text.pos.y;
            w->u.text.rgba = ((u32)cmd->u.text.color.r | ((u32)cmd->u.text.color.g << 8) |
                              ((u32)cmd->u.text.color.b << 16) | ((u32)cmd->u.text.color.a << 24));
            w->u.text.str_len = cmd->u.text.text_len;
            return 1;
        case DRAW_CMD_SDF: {
            const DrawSDFRect *r = &cmd->u.sdf.rect;
            w->u.sdf.x = r->x;
            w->u.sdf.y = r->y;
            w->u.sdf.w = r->w;
            w->u.sdf.h = r->h;
            for (int i = 0; i < 4; ++i) {
                DrawColor c = r->colors[i];
                w->u.sdf.rgba[i] = c.r | ((u32)c.g << 8) | ((u32)c.b << 16) | ((u32)c.a << 24);
                w->u.sdf.radii[i] = r->radii[i];
            }
            w->u.sdf.border = r->border;
            w->u.sdf.softness = r->softness;
            return 1;
        }
        case DRAW_CMD_ICON:
            w->u.icon.x = cmd->u.icon.rect.x;
            w->u.icon.y = cmd->u.icon.rect.y;
            w->u.icon.w = cmd->u.icon.rect.w;
            w->u.icon.h = cmd->u.icon.rect.h;
            w->u.icon.icon_id = cmd->u.icon.id;
            w->u.icon.rgba = ((u32)cmd->u.icon.color.r | ((u32)cmd->u.icon.color.g << 8) |
                              ((u32)cmd->u.icon.color.b << 16) | ((u32)cmd->u.icon.color.a << 24));
            return 1;
        default: return 0;
    }
}

/* Serialize Guest DrawStream commands + FrameOutput into a FRAME payload. */
static int build_frame_payload(const FrameOutput *out, unsigned char **out_buf, u32 *out_len) {
    usize cap = sizeof(FrameWireHeader) + 64 * 1024;
    unsigned char *buf = (unsigned char *)os_mem_alloc(cap);
    if (!buf) return -1;

    FrameWireHeader hdr;
    MemoryZero(&hdr, sizeof(hdr));
    if (g_rt.sup.clang_mu) os_mutex_lock(g_rt.sup.clang_mu);
    hdr.clang_done = g_rt.sup.clang_done;
    hdr.clang_gen = g_rt.sup.clang_gen;
    hdr.clang_warns = g_rt.sup.clang_warns;
    hdr.clang_errs = g_rt.sup.clang_errs;
    if (g_rt.sup.clang_mu) os_mutex_unlock(g_rt.sup.clang_mu);
    hdr.did_draw = out->did_draw;
    hdr.want_continuous_redraw = out->want_continuous_redraw;
    hdr.want_hand_cursor = out->want_hand_cursor;
    hdr.cursor_kind = out->cursor_kind;
    hdr.ime_active = out->ime_active;
    hdr.ime_x = out->ime_x;
    hdr.ime_y = out->ime_y;
    hdr.ime_h = out->ime_h;
    hdr.theme_id = out->theme_id;
    hdr.tooltip_theme_id = out->tooltip_theme_id;
    hdr.media_flags = out->media_flags;
    hdr.font_px = out->font_px;
    hdr.window_width = out->window_size.x;
    hdr.window_height = out->window_size.y;
    hdr.title_len = out->window_title ? (u32)(usize)cstr_len(out->window_title) + 1 : 0;
    hdr.tooltip_len = out->tooltip_text ? (u32)(usize)cstr_len(out->tooltip_text) + 1 : 0;

    usize initial = sizeof(hdr) + (usize)hdr.title_len + hdr.tooltip_len;
    if (initial > cap) {
        unsigned char *grown = os_mem_realloc(buf, initial);
        if (!grown) {
            os_mem_free(buf);
            return -1;
        }
        buf = grown;
        cap = initial;
    }
    usize off = sizeof(hdr);
    if (hdr.title_len) {
        MemoryCopy(buf + off, out->window_title, hdr.title_len);
        off += hdr.title_len;
    }
    if (hdr.tooltip_len) {
        MemoryCopy(buf + off, out->tooltip_text, hdr.tooltip_len);
        off += hdr.tooltip_len;
    }

    const DrawStream *ds = &g_rt.draw_stream;
    u32 ncmd = 0;
    for (u32 i = 0; i < ds->cmd_count; ++i) {
        const DrawCmd *cmd = &ds->cmds[i];
        WireCmd w;
        if (!wire_cmd_pack(&w, cmd, ds)) continue;
        const char *str = (cmd->type == DRAW_CMD_TEXT) ? draw_stream_text_str(ds, cmd) : NULL;
        usize text_bytes = (cmd->type == DRAW_CMD_TEXT) ? ((usize)cmd->u.text.text_len + 1u) : 0u;
        usize needed = off + sizeof(WireCmd) + text_bytes;
        if (needed > cap) {
            usize ncap = cap * 2;
            while (ncap < needed) ncap *= 2;
            unsigned char *nb = (unsigned char *)os_mem_realloc(buf, ncap);
            if (!nb) {
                os_mem_free(buf);
                return -1;
            }
            buf = nb;
            cap = ncap;
        }
        MemoryCopy(buf + off, &w, sizeof(w));
        off += sizeof(w);
        if (text_bytes) {
            if (cmd->u.text.text_len > 0) MemoryCopy(buf + off, str, cmd->u.text.text_len);
            buf[off + cmd->u.text.text_len] = '\0';
            off += text_bytes;
        }
        ncmd++;
    }

    hdr.cmd_count = ncmd;
    MemoryCopy(buf, &hdr, sizeof(hdr));
    *out_buf = buf;
    *out_len = (u32)off;
    return 0;
}

/* ================= Guest main loop ================= */
static void send_status(int fd, const char *line) {
    ipc_send(fd, GMSG_STATUS, line, (u32)(usize)cstr_len(line));
}

static void guest_handle_step(int ipc_fd, FrameInput *cur, int *have_cur, b32 guest_debug) {
    if (!*have_cur) {
        MemoryZero(cur, sizeof(*cur));
        *have_cur = 1;
    }
    int crashed = 0;
    if (guest_debug) os_stderr_fmt("[guest] step in\n");
    GuestShared *shared = (GuestShared *)g_rt.crash_report;
    if (g_rt.host_api.project && shared) {
        shared->project_command_count = 0;
        shared->project_command_used = 0;
        accepting_request = 1;
    }
    if (shared) {
        shared->clipboard_pending = 0;
        shared->recorder_cmd = 0;
        shared->host_ctrl_cmd = 0;
        shared->updater_cmd = 0;
        shared->media_cmd_count = 0;
    }
    fastc_prof_begin("guest_step");
#ifdef USE_LIBTCC_JIT
    plugins_tick_all(&g_rt.host_api);
#endif
    FrameOutput out = jit_guest_step(cur, &crashed);
    fastc_prof_end();
    accepting_request = 0;
    if (guest_debug) os_stderr_fmt("[guest] step done crashed=%d did_draw=%d\n", crashed, out.did_draw);
    /* Never publish a commit for a trapped/rolled-back step. */
    if (crashed) {
        fastc_prof_emergency_flush();
        os_exit_immediate(GUEST_EXIT_CRASH);
    }
    probe_fire_all(cur, g_rt.committed_tick + 1);
    unsigned char *fb = NULL;
    u32 flen = 0;
    if (guest_debug) os_stderr_fmt("[guest] building frame\n");
    fastc_prof_begin("build_frame_payload");
    int build_rc = build_frame_payload(&out, &fb, &flen);
    fastc_prof_end();
    if (build_rc == 0) {
        if (guest_debug) os_stderr_fmt("[guest] frame built len=%u sending\n", flen);
        stage_state(g_rt.committed_tick + 1);
        ipc_send(ipc_fd, GMSG_FRAME, fb, flen);
        if (guest_debug) os_stderr_fmt("[guest] frame sent\n");
        os_mem_free(fb);
    } else {
        ipc_send(ipc_fd, GMSG_FRAME, NULL, 0);
    }
    input_commit_frame(cur);
    g_rt.committed_tick++;
}

#ifdef USE_LIBTCC_JIT
static void guest_handle_aux_plugin(int ipc_fd, const unsigned char *payload, u32 len) {
    int fd = module_receive(ipc_fd);
    if (fd < 0) os_exit_immediate(2);
    char line[1200], err[1024] = "";
    if (!payload || len <= sizeof(AuxPluginMsgHeader)) {
        os_fd_close(fd);
        cstr_fmt(line, sizeof(line), "ERR invalid_aux_plugin_msg\n");
    } else {
        AuxPluginMsgHeader hdr;
        MemoryCopy(&hdr, payload, sizeof(hdr));
        hdr.name[sizeof(hdr.name) - 1] = '\0';
        hdr.dir[sizeof(hdr.dir) - 1] = '\0';
        const char *schema_text = (const char *)(payload + sizeof(hdr));
        int gen = 0, migrated = 0;
        usize bytes = 0;
        if (plugins_activate_slot(hdr.slot, hdr.name, hdr.dir, fd, schema_text,
                                  hdr.is_reload, &g_rt.host_api,
                                  &gen, &bytes, &migrated, err, sizeof(err))) {
            if (hdr.is_reload) fastc_invalidate_ui_cache(&g_rt.guest.app);
            cstr_fmt(line, sizeof(line), "OK plugin=%s slot=%d gen=%d state_migrated=%d state_bytes=%zu\n",
                     hdr.name, hdr.slot, gen, migrated, bytes);
        } else {
            cstr_fmt(line, sizeof(line), "ERR aux_activation_failed plugin=%s %s\n", hdr.name, err);
        }
    }
    ipc_send(ipc_fd, GMSG_REPLY, line, (u32)(usize)cstr_len(line));
}

static void guest_handle_aux_unload(int ipc_fd, const unsigned char *payload, u32 len) {
    char line[128];
    if (!payload || len != sizeof(i32)) {
        cstr_fmt(line, sizeof(line), "ERR invalid_aux_unload_msg\n");
    } else {
        i32 slot = 0;
        MemoryCopy(&slot, payload, sizeof(slot));
        if (plugins_unload_slot((int)slot)) {
            fastc_invalidate_ui_cache(&g_rt.guest.app);
            cstr_fmt(line, sizeof(line), "OK unloaded slot=%d\n", (int)slot);
        } else {
            cstr_fmt(line, sizeof(line), "ERR aux_slot_not_active slot=%d\n", (int)slot);
        }
    }
    ipc_send(ipc_fd, GMSG_REPLY, line, (u32)(usize)cstr_len(line));
}

static void guest_handle_preview_module(int ipc_fd, const unsigned char *payload, u32 len) {
    int fd = module_receive(ipc_fd);
    if (fd < 0) os_exit_immediate(2);
    char line[1200], err[1024] = "";
    if (!payload || len <= sizeof(PreviewModuleMsgHeader)) {
        os_fd_close(fd);
        cstr_fmt(line, sizeof(line), "ERR invalid_preview_module_msg\n");
    } else {
        PreviewModuleMsgHeader hdr;
        MemoryCopy(&hdr, payload, sizeof(hdr));
        hdr.dir[sizeof(hdr.dir) - 1] = '\0';
        const char *schema = (const char *)(payload + sizeof(hdr));
        int gen = 0;
        if (preview_applet_activate(hdr.dir, fd, schema, hdr.is_reload,
                                    &g_rt.host_api, &gen, err, sizeof(err))) {
            cstr_fmt(line, sizeof(line), "OK preview gen=%d\n", gen);
        } else {
            cstr_fmt(line, sizeof(line), "ERR %s\n", err[0] ? err : "preview activation failed");
        }
    }
    ipc_send(ipc_fd, GMSG_REPLY, line, (u32)(usize)cstr_len(line));
}

static void guest_handle_preview_unload(int ipc_fd) {
    preview_applet_unload();
    const char msg[] = "OK preview_unloaded\n";
    ipc_send(ipc_fd, GMSG_REPLY, msg, (u32)(sizeof(msg) - 1));
}

static void guest_handle_module_msg(int ipc_fd, u32 type, const unsigned char *payload, u32 len) {
    int fd = module_receive(ipc_fd);
    if (fd < 0) os_exit_immediate(2);
    char line[1200], err[1024] = "";
    if (type == GMSG_MODULE) {
        u64 start = platform_now_ns();
        if (jit_activate_module(fd, (const char *)payload, 0, err, sizeof(err))) {
            stage_state(g_rt.committed_tick);
            undo_load(&g_rt.guest.app, NULL, 0);
            for (int i = 0; i < PROBE_SLOTS; i++) probe_clear(i);
            cstr_fmt(line, sizeof(line),
                     "OK gen=%d cached=0 bounds=%d state_migrated=1 migrate_ms=%.2f state_bytes=%llu repro_fixed=0\n",
                     g_rt.active_gen, g_rt.use_bounds, (platform_now_ns() - start) / 1e6, (u64)g_rt.guest.app_state_sz);
        } else {
            cstr_fmt(line, sizeof(line), "ERR activation_failed kept_gen=%d %s\n", g_rt.active_gen, err);
        }
    } else {
        i32 args[2];
        if (len != sizeof(args)) {
            os_fd_close(fd);
            os_exit_immediate(2);
        }
        MemoryCopy(args, payload, sizeof(args));
        if (probe_install_module(args[0], args[1], fd, err, sizeof(err))) {
            cstr_fmt(line, sizeof(line), "OK probe_set slot=%d max_hits=%d\n", args[0], args[1]);
        } else {
            cstr_fmt(line, sizeof(line), "ERR probe_install_failed %s\n", err);
        }
    }
    ipc_send(ipc_fd, GMSG_REPLY, line, (u32)(usize)cstr_len(line));
}
#endif

static void guest_handle_generic_cmd(int ipc_fd, u32 type, unsigned char *payload, u32 len, FrameInput *cur) {
    const char *cmd = payload ? (char *)payload : "";
    while (*cmd == ' ' || *cmd == '\t') cmd++;
    if (type != GMSG_GENERIC || !*cmd ||
        cstr_find_char(cmd, '\r') || cstr_find_char(cmd, '\n') ||
        cstr_starts_with(cmd, "reload") || cstr_starts_with(cmd, "probe set")) {
        const char msg[] = "ERR guest_compile_disabled\n";
        ipc_send(ipc_fd, GMSG_REPLY, msg, sizeof(msg) - 1);
        return;
    }
    OutBuf mf;
    out_init(&mf, 1024);
    if (payload) payload[len < 60000 ? len : 60000] = '\0';
    cmd_execute_packet((const char *)payload, len, cur, &mf);
    ipc_send(ipc_fd, GMSG_REPLY, mf.data ? mf.data : "", (u32)mf.len);
    out_free(&mf);
}

static void guest_handle_restore(int ipc_fd, u32 type, const unsigned char *payload, u32 len, int *have_cur) {
    int restored = 0;
    GuestSnapshotHeader snapshot;
    const unsigned char *state_payload = payload;
    u32 state_len = len;
    const u8 *aux_payload = NULL;
    u32 aux_len = 0, aux_count = 0;
    if (type == GMSG_RESTORE) {
        if (len <= sizeof(snapshot)) {
            ipc_send(ipc_fd, GMSG_REPLY, "ERR invalid_snapshot\n", 21);
            return;
        }
        MemoryCopy(&snapshot, payload, sizeof(snapshot));
        u32 body_len = len - (u32)sizeof(snapshot);
        if (snapshot.magic != GUEST_SNAPSHOT_MAGIC ||
            snapshot.version != GUEST_SNAPSHOT_VERSION ||
            snapshot.has_prev_input > 1 ||
            snapshot.prev_input.text_len > HOST_TEXT_INPUT_MAX ||
            !mem_find_byte(snapshot.settings.title, 0, sizeof(snapshot.settings.title)) ||
            !isfinite(snapshot.settings.font_size) ||
            !isfinite(snapshot.settings.window_size.x) ||
            !isfinite(snapshot.settings.window_size.y) ||
            !mem_find_byte(snapshot.ui.dropdown_path, 0, sizeof(snapshot.ui.dropdown_path)) ||
            !mem_find_byte(snapshot.ui.focus_path, 0, sizeof(snapshot.ui.focus_path)) ||
            snapshot.app_state_len == 0 ||
            snapshot.app_state_len > body_len ||
            snapshot.aux_plugin_count > FASTC_AUX_PLUGINS_LIMIT ||
            snapshot.aux_section_len != body_len - snapshot.app_state_len ||
            (snapshot.aux_plugin_count == 0 && snapshot.aux_section_len != 0) ||
            (snapshot.aux_plugin_count > 0 && snapshot.aux_section_len == 0)) {
            ipc_send(ipc_fd, GMSG_REPLY, "ERR invalid_snapshot\n", 21);
            return;
        }
        state_payload = payload + sizeof(snapshot);
        state_len = snapshot.app_state_len;
        aux_payload = state_payload + snapshot.app_state_len;
        aux_len = snapshot.aux_section_len;
        aux_count = snapshot.aux_plugin_count;
    }

    if (payload && state_len > 0) {
        Scratch sc = scratch_begin(NULL, 0);
        void *staged_primary = scratch_push_zero(sc.arena, (usize)g_rt.guest.app_state_sz, 16);
        int primary_ok = staged_primary &&
                         jit_schema_unpack(g_rt.guest.state_parsed, state_payload, state_len,
                                           staged_primary, (usize)g_rt.guest.app_state_sz, 0) == 1;
        int aux_ok = 1;
#ifdef USE_LIBTCC_JIT
        AuxPluginStagedRestore staged_aux;
        MemoryZero(&staged_aux, sizeof(staged_aux));
        if (primary_ok && type == GMSG_RESTORE) {
            aux_ok = plugins_stage_restore_states(aux_payload, aux_len, aux_count, &staged_aux);
        }
#else
        (void)aux_payload;
        if (type == GMSG_RESTORE && (aux_count != 0 || aux_len != 0)) aux_ok = 0;
#endif
        if (primary_ok && aux_ok) {
            MemoryCopy(g_rt.guest.app_state, staged_primary, (usize)g_rt.guest.app_state_sz);
#ifdef USE_LIBTCC_JIT
            if (type == GMSG_RESTORE) plugins_commit_restore_states(&staged_aux, &g_rt.host_api);
#endif
            restored = 1;
        } else {
#ifdef USE_LIBTCC_JIT
            plugins_discard_restore_states(&staged_aux);
#endif
        }
        scratch_end(sc);
        if (restored) {
            jit_guest_reloaded();
        }
        if (restored && type == GMSG_RESTORE) {
            GuestShared *sh = (GuestShared *)g_rt.crash_report;
            usize n = sh->undo_bytes;
            restored = n <= sizeof(sh->undo) && undo_load(&g_rt.guest.app, n ? sh->undo : NULL, n);
        }
        if (restored && type == GMSG_RESTORE) {
            jit_settings_restore(&snapshot.settings);
            fastc_ui_state_restore(&g_rt.guest.app, &snapshot.ui);
            g_rt.in.prev_input = snapshot.prev_input;
            g_rt.in.has_prev_input = (int)snapshot.has_prev_input;
            g_rt.committed_tick = snapshot.committed_tick;
            *have_cur = 0;
        }
    }
    if (restored) stage_state(g_rt.committed_tick);
    const char *result = restored ? "OK state_pushed\n" : "ERR state_restore_failed\n";
    ipc_send(ipc_fd, GMSG_REPLY, result, (u32)(usize)cstr_len(result));
}

static void guest_handle_snapshot(int ipc_fd) {
    u8 *primary_buf = NULL;
    usize need = 0;
    int ok = 0;
    if (jit_schema_pack_alloc(g_rt.guest.state_parsed, g_rt.guest.app_state,
                              (usize)g_rt.guest.app_state_sz, GMSG_MAX_PAYLOAD, &primary_buf, &need)) {
        u8 *aux_buf = NULL;
        u32 aux_len = 0, aux_count = 0;
        int aux_ok = 1;
#ifdef USE_LIBTCC_JIT
        aux_ok = plugins_serialize_states(&aux_buf, &aux_len, &aux_count);
#endif
        Scratch sc = scratch_begin(NULL, 0);
        usize total = sizeof(GuestSnapshotHeader) + need + (usize)aux_len;
        unsigned char *blob = (aux_ok && total <= GMSG_MAX_PAYLOAD)
                              ? scratch_push_array(sc.arena, unsigned char, total) : NULL;
        GuestShared *sh = (GuestShared *)g_rt.crash_report;
        usize n = undo_save(&g_rt.guest.app, NULL, 0);
        if (blob && n <= sizeof(sh->undo) &&
            (!n || undo_save(&g_rt.guest.app, sh->undo, n) == n)) {
            sh->undo_bytes = n;
            GuestSnapshotHeader snapshot;
            MemoryZero(&snapshot, sizeof(snapshot));
            snapshot.magic = GUEST_SNAPSHOT_MAGIC;
            snapshot.version = GUEST_SNAPSHOT_VERSION;
            snapshot.committed_tick = g_rt.committed_tick;
            snapshot.has_prev_input = g_rt.in.has_prev_input;
            snapshot.app_state_len = (u32)need;
            snapshot.aux_plugin_count = aux_count;
            snapshot.aux_section_len = aux_len;
            snapshot.prev_input = g_rt.in.prev_input;
            snapshot.settings = g_rt.guest.committed_settings;
            fastc_ui_state_save(&g_rt.guest.app, &snapshot.ui);
            MemoryCopy(blob, &snapshot, sizeof(snapshot));
            MemoryCopy(blob + sizeof(snapshot), primary_buf, need);
            if (aux_len > 0 && aux_buf) {
                MemoryCopy(blob + sizeof(snapshot) + need, aux_buf, aux_len);
            }
            ipc_send(ipc_fd, GMSG_STATE_BLOB, blob, (u32)total);
            ok = 1;
        }
        os_mem_free(aux_buf);
        scratch_end(sc);
        os_mem_free(primary_buf);
    }
    if (!ok) ipc_send(ipc_fd, GMSG_STATE_BLOB, NULL, 0);
}

int guest_run(int ipc_fd, int crash_fd, const char *app_dir) {
    g_rt.is_guest = 1;
    g_rt.guest_ipc_fd = ipc_fd;
    char prof_env[OS_PATH_MAX];
    if (os_env_get("FASTC_PROF_PATH", prof_env, sizeof(prof_env))) {
        fastc_prof_attach(prof_env, "fastc_guest", "Guest");
    }
    cstr_fmt(g_rt.app_dir, sizeof(g_rt.app_dir), "%s", app_dir);
    cstr_fmt(g_rt.app_c_path, sizeof(g_rt.app_c_path), "%s/app.c", app_dir);
    cstr_fmt(g_rt.app_state_path, sizeof(g_rt.app_state_path), "%s/app_state.h", app_dir);
    g_rt.use_bounds = 1;
    g_rt.win_w = 1280;
    g_rt.win_h = 800;
    g_rt.headless = 1;
    if (!backend_init(1, g_rt.win_w, g_rt.win_h)) return 1;
    static char guest_status_path[OS_PATH_MAX];
    {
        char state_dir[OS_PATH_MAX];
        int placed = 0;
        if (os_state_dir(state_dir, sizeof(state_dir))) {
            char directory[OS_PATH_MAX];
            i32 dlen = cstr_fmt(directory, sizeof(directory), "%s/fastc", state_dir);
            if (dlen > 0 && dlen < OS_PATH_MAX - 64 && os_dir_ensure(directory) &&
                cstr_fmt(guest_status_path, sizeof(guest_status_path), "%s/fastc-guest.log", directory) < OS_PATH_MAX) {
                placed = 1;
            }
        }
        if (!placed) {
            char raw[64], tag[64];
            if (!os_env_get("USER", raw, sizeof(raw)) && !os_env_get("LOGNAME", raw, sizeof(raw))) {
                cstr_fmt(tag, sizeof(tag), "pid%llu", (u64)os_pid());
            } else {
                usize w = 0;
                for (usize i = 0; raw[i] && w + 1 < sizeof(tag); i++) {
                    u8 c = (u8)raw[i];
                    tag[w++] = (ascii_is_alnum(c) || c == '_' || c == '-') ? (char)c : '_';
                }
                tag[w] = '\0';
                if (!tag[0]) cstr_fmt(tag, sizeof(tag), "pid%llu", (u64)os_pid());
            }
            cstr_fmt(guest_status_path, sizeof(guest_status_path), "/tmp/fastc-%s-guest.log", tag);
        }
    }
    g_rt.status_path = guest_status_path;
    g_rt.status_fd = os_file_open_append(g_rt.status_path, 1);
    MemoryZero(&g_rt.in.prev_input, sizeof(g_rt.in.prev_input));
    g_rt.in.has_prev_input = 0;

    if (crash_fd >= 0) {
        void *m = os_shm_map(crash_fd, sizeof(GuestShared), 1);
        if (m) g_rt.crash_report = (CrashReport *)m;
    }
    guest_install_crash_handlers();

    g_rt.sup.clang_mu = os_mutex_create();
    jit_host_init_arenas();
    jit_host_init_host_api();
    g_rt.host_api.set_clipboard = stage_clipboard;
    if (g_rt.crash_report) {
        guest_recorder.status = &((GuestShared *)g_rt.crash_report)->recorder_status;
        g_rt.host_api.recorder = &guest_recorder;
        guest_host_control.view = &((GuestShared *)g_rt.crash_report)->host_control;
        g_rt.host_api.control = &guest_host_control;
        guest_updater.view = &((GuestShared *)g_rt.crash_report)->updater_view;
        guest_updater.server_view = &((GuestShared *)g_rt.crash_report)->update_server_view;
        g_rt.host_api.updater = &guest_updater;
    }
    {
        extern i32 guest_audio_tone_fwd(f32 freq, i32 ms, f32 vol);
        extern i32 guest_audio_push_fwd(const f32 *s, i32 frames, i32 ch);
        g_rt.host_api.audio_tone = guest_audio_tone_fwd;
        g_rt.host_api.audio_push = guest_audio_push_fwd;
    }

#ifdef USE_LIBTCC_JIT
    u32 first_type, first_len;
    unsigned char *schema = NULL;
    if (ipc_recv(ipc_fd, &first_type, &schema, &first_len) < 0) os_exit_immediate(2);
    if (first_type == GMSG_PROJECT_POOLS) {
        install_project_pools(ipc_fd, schema, first_len);
        os_mem_free(schema);
        if (ipc_recv(ipc_fd, &first_type, &schema, &first_len) < 0) os_exit_immediate(2);
    }
    if (first_type == GMSG_PROJECT) {
        install_project_swap(schema, first_len);
        os_mem_free(schema);
        if (ipc_recv(ipc_fd, &first_type, &schema, &first_len) < 0) os_exit_immediate(2);
    }
    if (first_type == GMSG_MEDIA_SHM) {
        install_media_shm(ipc_fd);
        os_mem_free(schema);
        if (ipc_recv(ipc_fd, &first_type, &schema, &first_len) < 0) os_exit_immediate(2);
    }
    if (first_type != GMSG_MODULE || !first_len) os_exit_immediate(2);
    int module_fd = module_receive(ipc_fd);
    char err[1024] = "module receive failed", status[1152];
    if (module_fd < 0 || !jit_activate_module(module_fd, (char *)schema, 1, err, sizeof(err))) {
        cstr_fmt(status, sizeof(status), "ERR guest_activation_failed: %s", err);
        send_status(ipc_fd, status);
        os_exit_immediate(2);
    }
    os_mem_free(schema);
    stage_state(0);
    cstr_fmt(status, sizeof(status), "COMPILE_OK gen=%d state_bytes=%llu headless=1 guest=1",
             g_rt.active_gen, (u64)g_rt.guest.app_state_sz);
    send_status(ipc_fd, status);
    platform_emit_status(status);
#else
    send_status(ipc_fd, "ERR modules_disabled");
    return 2;
#endif

    FrameInput cur;
    MemoryZero(&cur, sizeof(cur));
    int have_cur = 0;
    char dbg_probe[16];
    b32 guest_debug = os_env_get("FASTC_GUEST_DEBUG", dbg_probe, sizeof(dbg_probe));

    for (;;) {
        u32 type = 0, len = 0;
        unsigned char *payload = NULL;
        if (ipc_recv(ipc_fd, &type, &payload, &len) < 0) break;

        switch (type) {
            case GMSG_PROJECT_POOLS: install_project_pools(ipc_fd, payload, len); break;
            case GMSG_PROJECT:
                if (!g_rt.host_api.project) os_exit_immediate(2);
                install_project_swap(payload, len);
                break;
            case GMSG_PREFILL:
                if (len == sizeof(FrameInput)) {
                    FrameInput tmp;
                    MemoryCopy(&tmp, payload, sizeof(FrameInput));
                    if (tmp.struct_size == 0u || tmp.struct_size == (u32)sizeof(FrameInput)) {
                        tmp.struct_size = (u32)sizeof(FrameInput);
                        cur = tmp;
                        have_cur = 1;
                    }
                }
                break;
            case GMSG_STEP: guest_handle_step(ipc_fd, &cur, &have_cur, guest_debug); break;
#ifdef USE_LIBTCC_JIT
            case GMSG_AUX_PLUGIN: guest_handle_aux_plugin(ipc_fd, payload, len); break;
            case GMSG_AUX_UNLOAD: guest_handle_aux_unload(ipc_fd, payload, len); break;
            case GMSG_PREVIEW_MODULE: guest_handle_preview_module(ipc_fd, payload, len); break;
            case GMSG_PREVIEW_UNLOAD: guest_handle_preview_unload(ipc_fd); break;
            case GMSG_MODULE:
            case GMSG_PROBE_MODULE: guest_handle_module_msg(ipc_fd, type, payload, len); break;
#endif
            case GMSG_GENERIC: guest_handle_generic_cmd(ipc_fd, type, payload, len, &cur); break;
            case GMSG_RESTORE: guest_handle_restore(ipc_fd, type, payload, len, &have_cur); break;
            case GMSG_SNAPSHOT: guest_handle_snapshot(ipc_fd); break;
            case GMSG_SHUTDOWN:
                os_mem_free(payload);
                goto shutdown_guest;
            default: break;
        }
        os_mem_free(payload);
    }

shutdown_guest:
    jit_guest_shutdown();
#ifdef USE_LIBTCC_JIT
    plugins_shutdown_all();
    jit_close_module();
#endif
    fastc_prof_shutdown();
    os_exit_immediate(0);
    return 0;
}

/* ================= Host supervisor =================
 * Owns Guest lifecycle, framed IPC stepping, and DrawStream wire replay into
 * Host's DrawStream for rendering via backend_present. */
static char g_self_exe[512];
static unsigned char *g_wire_buf = NULL;
static u32 g_wire_len = 0;
static int g_step_timeout_ms = 2000; /* generous: first-frame JIT+layout cold start */

static int ipc_send_timeout(int fd, u32 type, const void *payload, u32 len, int timeout_ms) {
    u32 hdr[2] = {type, len};
    u64 deadline = platform_now_ns() + (u64)timeout_ms * 1000000ULL;
    if (!os_ipc_write_deadline(fd, hdr, sizeof(hdr), deadline)) return -1;
    if (len > 0 && !os_ipc_write_deadline(fd, payload, len, deadline)) return -1;
    return 0;
}

static int send_project(ProjectVersion *version) {
    if (!version) return 0;
    if (!projects.pools_sent) {
        ProjectPoolsMsg pools_msg = {
            .meta_slots = projects.meta_pool.slot_count,
            .tree_slots = projects.tree_pool.slot_count,
        };
        if (ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_PROJECT_POOLS,
                             &pools_msg, sizeof(pools_msg), g_step_timeout_ms) < 0 ||
            ipc_send_fd(g_rt.guest_ipc_fd, projects.meta_pool.ro_fd) < 0 ||
            ipc_send_fd(g_rt.guest_ipc_fd, projects.tree_pool.ro_fd) < 0) {
            return -1;
        }
        projects.pools_sent = 1;
    }

    u32 flags = 0;
    if (!projects.sent || projects.sent_revision != version->revision ||
        projects.sent_meta_slot != version->meta_slot) {
        flags |= PROJECT_SWAP_META;
    }
    if (!projects.sent || projects.sent_tree_revision != version->tree_revision ||
        projects.sent_tree_slot != version->tree_slot) {
        flags |= PROJECT_SWAP_TREE;
    }
    if (flags == 0) return 0;

    fastc_prof_begin("send_project");
    ProjectSwapMsg swap_msg = {
        .flags = flags,
        .meta_slot = version->meta_slot,
        .tree_slot = version->tree_slot,
        .reserved = 0,
    };
    int rc = ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_PROJECT, &swap_msg,
                              sizeof(swap_msg), g_step_timeout_ms);
    fastc_prof_end();
    if (rc < 0) return -1;
    projects.sent = 1;
    projects.sent_revision = version->revision;
    projects.sent_tree_revision = version->tree_revision;
    projects.sent_meta_slot = version->meta_slot;
    projects.sent_tree_slot = version->tree_slot;
    return 0;
}

static int ipc_read_deadline(int fd, void *dst, usize size, u64 deadline) {
    return os_ipc_read_deadline(fd, dst, size, deadline) ? 0 : -1;
}

static int ipc_recv_timeout(int fd, u32 *type_out, unsigned char **payload_out, u32 *len_out, int timeout_ms) {
    u64 deadline = platform_now_ns() + (u64)timeout_ms * 1000000;
    u32 hdr[2];
    *payload_out = NULL;
    if (ipc_read_deadline(fd, hdr, sizeof(hdr), deadline) < 0 || hdr[1] > GMSG_MAX_PAYLOAD) return -1;
    unsigned char *buf = os_mem_alloc((usize)hdr[1] + 1);
    if (!buf) return -1;
    if (ipc_read_deadline(fd, buf, hdr[1], deadline) < 0) {
        os_mem_free(buf);
        return -1;
    }
    buf[hdr[1]] = 0;
    *type_out = hdr[0];
    *len_out = hdr[1];
    *payload_out = buf;
    return 0;
}

/* Validate completely before exposing strings or issuing renderer commands. */
static int validate_frame(const unsigned char *p, u32 len) {
    if (!p || len < sizeof(FrameWireHeader)) return 0;
    FrameWireHeader h;
    MemoryCopy(&h, p, sizeof(h));
    if (h.cmd_count > DRAW_STREAM_MAX_CMDS) return 0;
    usize off = sizeof(h), text_used = 0;
    u32 lengths[2] = {h.title_len, h.tooltip_len};
    for (int i = 0; i < 2; i++) {
        usize n = lengths[i];
        if (n > len - off || (n && p[off+n-1] != 0)) return 0;
        off += n;
    }
    if (!isfinite(h.font_px) || !isfinite(h.window_width) || !isfinite(h.window_height)) return 0;
    for (u32 i = 0; i < h.cmd_count; i++) {
        WireCmd w;
        if (sizeof(w) > len - off) return 0;
        MemoryCopy(&w, p + off, sizeof(w));
        off += sizeof(w);
        switch (w.type) {
            case DRAW_CMD_CLIP:
            case DRAW_CMD_RECT:
            case DRAW_CMD_ICON:
                break;
            case DRAW_CMD_SDF:
                if (!isfinite(w.u.sdf.x) || !isfinite(w.u.sdf.y) ||
                    !isfinite(w.u.sdf.w) || w.u.sdf.w <= 0 ||
                    !isfinite(w.u.sdf.h) || w.u.sdf.h <= 0 ||
                    !isfinite(w.u.sdf.border) || w.u.sdf.border < 0 ||
                    !isfinite(w.u.sdf.softness) || w.u.sdf.softness < 0) return 0;
                for (int j = 0; j < 4; ++j)
                    if (!isfinite(w.u.sdf.radii[j]) || w.u.sdf.radii[j] < 0) return 0;
                break;
            case DRAW_CMD_TEXT:
                if (!isfinite(w.u.text.font_px) || w.u.text.font_px < 0.0f || w.u.text.font_px > 128.0f) return 0;
                if (w.u.text.str_len >= len - off || p[off+w.u.text.str_len] != 0) return 0;
                text_used += (usize)w.u.text.str_len + 1u;
                if (text_used > DRAW_STREAM_MAX_TEXT) return 0;
                off += (usize)w.u.text.str_len + 1;
                break;
            default: return 0;
        }
    }
    return off == len;
}

/* Inline effects are drained in both paths. Replay suppresses audio only:
   filesystem/network effects are not a deterministic replay guarantee. */
static int wait_frame(unsigned char **payload, u32 *len, int replay) {
    u64 deadline = platform_now_ns() + (u64)g_step_timeout_ms * 1000000;
    for (;;) {
        u64 now = platform_now_ns();
        if (now >= deadline) return -1;
        u32 t, l;
        unsigned char *pl = NULL;
        if (ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l,
                             (int)((deadline-now+999999)/1000000)) < 0) return -1;
        if (t == GMSG_FRAME) {
            if (!validate_frame(pl, l)) {
                os_mem_free(pl);
                return -1;
            }
            *payload = pl;
            *len = l;
            return 0;
        }
        if (t == GMSG_STATUS) platform_emit_status((char *)pl);
        else if (t == GMSG_AUDIO) {
            struct { f32 freq; i32 ms; f32 vol; i32 frames; i32 channels; } ah;
            if (l < sizeof(ah)) {
                os_mem_free(pl);
                return -1;
            }
            MemoryCopy(&ah, pl, sizeof(ah));
            if (!replay) {
                if (ah.freq < 0 && ah.frames > 0 && ah.channels >= 1 && ah.channels <= 2 &&
                    (usize)ah.frames <= (l-sizeof(ah))/sizeof(f32)/(usize)ah.channels)
                    host_audio_push((f32 *)(pl+sizeof(ah)), ah.frames, ah.channels);
                else if (ah.freq > 0) host_audio_tone(ah.freq, ah.ms, ah.vol);
            }
        } else {
            os_mem_free(pl);
            return -1;
        }
        os_mem_free(pl);
    }
}

#ifdef USE_LIBTCC_JIT
static PluginManifestEntry *host_manifest = NULL;
static int host_manifest_count = 0;
static int host_manifest_cap = 0;

static int host_manifest_ensure(int needed) {
    if (needed <= 0) return 1;
    if (needed > FASTC_AUX_PLUGINS_LIMIT) return 0;
    if (needed <= host_manifest_cap) return 1;
    int next_cap = host_manifest_cap ? host_manifest_cap * 2 : 16;
    while (next_cap < needed) next_cap *= 2;
    if (next_cap > FASTC_AUX_PLUGINS_LIMIT) next_cap = FASTC_AUX_PLUGINS_LIMIT;
    PluginManifestEntry *grown = (PluginManifestEntry *)os_mem_realloc(
        host_manifest, (usize)next_cap * sizeof(*grown));
    if (!grown) return 0;
    MemoryZero(grown + host_manifest_cap, (usize)(next_cap - host_manifest_cap) * sizeof(*grown));
    host_manifest = grown;
    host_manifest_cap = next_cap;
    return 1;
}

static int compile_plugin_dir(const char *plugin_dir, char **schema, char *err, usize cap) {
    char state_path[1024];
    if (cstr_fmt(state_path, sizeof state_path, "%s/app_state.h", plugin_dir) >= (int)sizeof state_path) {
        cstr_fmt(err, cap, "plugin path too long");
        return -1;
    }
    if (!schema_text_is_valid(state_path, err, cap)) return -1;
    *schema = jit_read_schema(state_path);
    if (!*schema || !**schema || (usize)cstr_len(*schema) >= sizeof(runner_schema)) {
        cstr_fmt(err, cap, "missing or invalid AppState schema in %s", state_path);
        os_mem_free(*schema);
        *schema = NULL;
        return -1;
    }
    int fd = module_compile(plugin_dir, NULL, g_rt.use_bounds, err, cap);
    if (fd < 0) {
        os_mem_free(*schema);
        *schema = NULL;
    }
    return fd;
}

static int send_candidate(int sock, u32 type, const void *data, u32 len, int fd);

static int send_aux_plugin_slot(int sock, int slot, const PluginManifestEntry *entry,
                                int is_reload, char *reply_buf, usize reply_cap,
                                char *err, usize err_cap) {
    char *schema = NULL;
    int fd = compile_plugin_dir(entry->dir, &schema, err, err_cap);
    if (fd < 0) return -1;

    Scratch sc = scratch_begin(NULL, 0);
    usize schema_len = (usize)cstr_len(schema) + 1;
    usize total = sizeof(AuxPluginMsgHeader) + schema_len;
    unsigned char *packet = scratch_push_array(sc.arena, unsigned char, total);
    if (!packet) {
        scratch_end(sc);
        os_mem_free(schema);
        os_fd_close(fd);
        cstr_fmt(err, err_cap, "out of memory sending aux plugin");
        return -1;
    }
    AuxPluginMsgHeader hdr;
    MemoryZero(&hdr, sizeof hdr);
    hdr.slot = slot;
    hdr.is_reload = is_reload;
    cstr_fmt(hdr.name, sizeof hdr.name, "%s", entry->name);
    cstr_fmt(hdr.dir, sizeof hdr.dir, "%s", entry->dir);
    MemoryCopy(packet, &hdr, sizeof hdr);
    MemoryCopy(packet + sizeof hdr, schema, schema_len);
    os_mem_free(schema);

    int sent = send_candidate(sock, GMSG_AUX_PLUGIN, packet, (u32)total, fd);
    scratch_end(sc);
    os_fd_close(fd);
    if (sent < 0) {
        cstr_fmt(err, err_cap, "failed sending aux plugin %s", entry->name);
        return -1;
    }

    u32 t = 0, l = 0;
    unsigned char *pl = NULL;
    if (ipc_recv_timeout(sock, &t, &pl, &l, 5000) < 0 || t != GMSG_REPLY || !pl) {
        os_mem_free(pl);
        cstr_fmt(err, err_cap, "no reply loading aux plugin %s", entry->name);
        return -1;
    }
    if (reply_buf && reply_cap > 0) {
        usize copy = l < reply_cap - 1 ? l : reply_cap - 1;
        MemoryCopy(reply_buf, pl, copy);
        reply_buf[copy] = '\0';
    }
    int ok = (!cstr_starts_with((const char *)pl, "OK ")) == 0;
    if (!ok) cstr_fmt(err, err_cap, "%.*s", (int)(l < 512 ? l : 512), (const char *)pl);
    os_mem_free(pl);
    return ok ? 0 : -1;
}

static int load_manifest_plugins(int sock) {
    os_mem_free(host_manifest);
    host_manifest = NULL;
    host_manifest_count = 0;
    host_manifest_cap = 0;
    host_manifest_count = plugins_parse_manifest_alloc(g_rt.app_dir, &host_manifest);
    host_manifest_cap = host_manifest_count;
    for (int index = 0; index < host_manifest_count; ++index) {
        if (!host_manifest[index].name[0]) continue;
        char err[1024] = "";
        char reply[512] = "";
        if (send_aux_plugin_slot(sock, index + 1, &host_manifest[index], 0,
                                 reply, sizeof reply, err, sizeof err) < 0) {
            char title[96];
            cstr_fmt(title, sizeof(title), "Plugin Load Failed: %s", host_manifest[index].name);
            host_set_last_error(title, err[0] ? err : "plugin compile/activation failed");
            host_log_event(HOST_LOG_ERROR, "plugin", "%s (%s): %s",
                           host_manifest[index].name, host_manifest[index].dir,
                           err[0] ? err : "failed");
            platform_emit_status(err);
            return -1;
        }
        host_log_event(HOST_LOG_INFO, "plugin", "Loaded plugin '%s' (%s)",
                       host_manifest[index].name, host_manifest[index].dir);
    }
    return 0;
}

static int valid_session_name(const char *name) {
    if (!name || !*name) return 0;
    for (usize i = 0; i < 32; i++) {
        u8 c = (u8)name[i];
        if (!c) return 1;
        if (!ascii_is_alnum(c) && c != '_' && c != '-') return 0;
    }
    return 0;
}

static int valid_dynamic_plugin_name(const char *name) {
    return valid_session_name(name) && !cstr_eq(name, "app");
}

static int compile_app_module(char **schema, char *err, usize cap) {
    if (!schema_text_is_valid(g_rt.app_state_path, err, cap)) return -1;
    *schema = jit_read_schema(g_rt.app_state_path);
    if (!*schema || !**schema || (usize)cstr_len(*schema) >= sizeof(runner_schema)) {
        cstr_fmt(err, cap, "missing or invalid AppState schema");
        os_mem_free(*schema);
        *schema = NULL;
        return -1;
    }
    int fd = module_compile(g_rt.app_dir, NULL, g_rt.use_bounds, err, cap);
    if (fd < 0) {
        os_mem_free(*schema);
        *schema = NULL;
    }
    return fd;
}

/* The marker is separate from the frame so read() never consumes SCM_RIGHTS.
   Caller owns fd and either retains it for symbolization or closes it. */
static int send_candidate(int sock, u32 type, const void *data, u32 len, int fd) {
    int rc = ipc_send_timeout(sock, type, data, len, 2000);
    if (rc == 0) rc = module_send(sock, fd);
    if (rc < 0) os_ipc_shutdown(sock);
    return rc;
}

static int spawn_guest(void) {
    projects.pools_sent = 0;
    projects.sent = 0;
    if (!projects.initial) {
        char manager[OS_PATH_MAX], app[OS_PATH_MAX];
        if (os_path_realpath("apps/managerc", manager, sizeof(manager)) &&
            os_path_realpath(g_rt.app_dir, app, sizeof(app)) &&
            cstr_eq(manager, app)) {
            bind_version(&projects.initial, latest_version());
            if (!projects.initial) {
                host_set_last_error("Project Service Failed",
                                    "Could not initialize ProjectView shared memory pools for ManagerC");
                host_log_event(HOST_LOG_ERROR, "launch", "ProjectView init failed for %s", g_rt.app_dir);
                return -1;
            }
        }
    }
    i32 sv[2] = { -1, -1 };
    if (!os_ipc_pair(sv)) {
        host_set_last_error("IPC Socket Failed", "os_ipc_pair() could not create Host/Guest socketpair");
        host_log_event(HOST_LOG_ERROR, "launch", "os_ipc_pair failed");
        return -1;
    }
    char err[4096] = "", *schema;
    int fd = compile_app_module(&schema, err, sizeof(err));
    if (fd < 0) {
        char title[96];
        const char *slash = cstr_find_last_char(g_rt.app_dir, '/');
        cstr_fmt(title, sizeof(title), "Compile Failed: %s", (slash && slash[1]) ? slash + 1 : g_rt.app_dir);
        host_set_last_error(title, err[0] ? err : "libtcc compilation returned error with no output");
        host_log_event(HOST_LOG_ERROR, "compile", "%s: %s", g_rt.app_dir, err[0] ? err : "compile failed");
        platform_emit_status(err);
        os_fd_close(sv[0]);
        os_fd_close(sv[1]);
        return -1;
    }
    int mfd = os_shm_create("fastc-crash", sizeof(GuestShared), 1);
    if (mfd < 0) {
        host_set_last_error("Shared Memory Failed", "os_shm_create('fastc-crash') failed for Guest IPC");
        host_log_event(HOST_LOG_ERROR, "launch", "os_shm_create failed");
        os_mem_free(schema);
        os_fd_close(fd);
        os_fd_close(sv[0]);
        os_fd_close(sv[1]);
        return -1;
    }
    s8_copy_z(s8_from_cstr(schema), runner_schema, sizeof runner_schema);
    i64 pid = os_spawn_guest(g_self_exe, g_rt.app_dir, sv[1], mfd, fd, sv[0]);
    if (pid < 0) {
        char detail[512];
        cstr_fmt(detail, sizeof(detail), "os_spawn_guest('%s', '%s') failed", g_self_exe, g_rt.app_dir);
        host_set_last_error("Guest Spawn Failed", detail);
        host_log_event(HOST_LOG_ERROR, "launch", "%s", detail);
        os_mem_free(schema);
        os_fd_close(fd);
        os_fd_close(sv[0]);
        os_fd_close(sv[1]);
        os_fd_close(mfd);
        return -1;
    }
    os_fd_close(sv[1]);
    g_rt.sup.guest_pid = pid;
    g_rt.guest_ipc_fd = sv[0];
    g_rt.guest_memfd = mfd;
    g_rt.sup.guest_dead = 0;
    if (mfd >= 0) {
        void *m = os_shm_map(mfd, sizeof(GuestShared), 1);
        if (m) g_rt.crash_report = (CrashReport *)m;
    }
    if (send_project(projects.initial) < 0) {
        host_set_last_error("Project Transfer Failed", "Could not send ProjectView memory pools to Guest");
        host_log_event(HOST_LOG_ERROR, "launch", "send_project failed for %s", g_rt.app_dir);
        os_mem_free(schema);
        os_fd_close(fd);
        return -1;
    }
    if (media_shm_ro_fd() >= 0) {
        if (ipc_send_timeout(sv[0], GMSG_MEDIA_SHM, NULL, 0, 2000) == 0) {
            os_fd_send(sv[0], media_shm_ro_fd(), 'M');
        }
    }
    int sent = send_candidate(sv[0], GMSG_MODULE, schema, (u32)(usize)cstr_len(schema), fd);
    os_mem_free(schema);
    if (sent < 0) {
        host_set_last_error("Module Transfer Failed", "Could not send compiled module fd to Guest process");
        host_log_event(HOST_LOG_ERROR, "launch", "send_candidate failed for %s", g_rt.app_dir);
        os_fd_close(fd);
        return -1;
    }
    /* Drain initial STATUS lines (COMPILE_OK / ERR) with a short deadline. */
    while (os_ipc_poll_readable(sv[0], 2000)) {
        u32 t = 0, l = 0;
        unsigned char *pl = NULL;
        if (ipc_recv_timeout(sv[0], &t, &pl, &l, 2000) < 0) {
            host_set_last_error("Guest Startup Disconnected",
                                "Guest closed IPC before sending COMPILE_OK (possible crash inside setup())");
            host_log_event(HOST_LOG_ERROR, "launch", "Guest closed IPC during startup for %s", g_rt.app_dir);
            os_fd_close(fd);
            return -1;
        }
        if (t == GMSG_STATUS && pl) {
            pl[l < 60000 ? l : 60000] = 0;
            platform_emit_status((const char *)pl);
            if (cstr_starts_with((const char *)pl, "COMPILE_OK gen=")) {
                const char *eg = NULL;
                i64 parsed_gen = cstr_parse_i64_prefix((const char *)pl + 15, &eg);
                if (eg && eg != (const char *)pl + 15) {
                    g_rt.active_gen = (int)parsed_gen;
                    module_artifact_retain(g_rt.active_gen, fd);
                    os_mem_free(pl);
                    if (load_manifest_plugins(sv[0]) < 0) return -1;
                    jit_start_bg_clang(g_rt.active_gen);
                    return 0;
                }
            }
            if ((char *)cstr_find((const char *)pl, "ERR ")) {
                char title[96];
                const char *slash = cstr_find_last_char(g_rt.app_dir, '/');
                cstr_fmt(title, sizeof(title), "Activation Failed: %s",
                         (slash && slash[1]) ? slash + 1 : g_rt.app_dir);
                host_set_last_error(title, (const char *)pl);
                host_log_event(HOST_LOG_ERROR, "launch", "%s: %s", g_rt.app_dir, (const char *)pl);
                os_mem_free(pl);
                os_fd_close(fd);
                return -1;
            }
        }
        os_mem_free(pl);
    }
    host_set_last_error("Guest Startup Timeout",
                        "Timed out (2000ms) waiting for Guest activation (check for infinite loop or hang in setup())");
    host_log_event(HOST_LOG_ERROR, "launch", "Guest startup timed out for %s", g_rt.app_dir);
    os_fd_close(fd);
    return -1;
}

#else
static int spawn_guest(void) { return -1; }
#endif

int host_supervisor_init(const char *self_exe, const char *app_dir) {
    (void)app_dir;
    cstr_fmt(g_self_exe, sizeof(g_self_exe), "%s", self_exe);
    draw_stream_init(&g_rt.draw_stream);
    if (spawn_guest() < 0) return -1;
    if (!commit_stage(0, 1)) return -1;
    bind_version(&projects.cursor, projects.initial);
    return 0;
}

int host_supervisor_alive(void) {
    return !g_rt.sup.guest_dead && g_rt.sup.guest_pid > 0;
}

void host_supervisor_note_frame(const FrameInput *in) {
    if (!in) return;
#ifdef USE_LIBTCC_JIT
    if (projects.initial) {
        int slot = g_rt.sup.history_head;
        projects.ring[slot].tick = g_rt.sup.history_total + 1;
        ProjectVersion *version = latest_version();
        if (!version) version = projects.latest ? projects.latest : projects.cursor;
        bind_version(&projects.ring[slot].version, version);
    }
#endif
    g_rt.sup.history_ring[g_rt.sup.history_head] = *in;
    g_rt.sup.history_head = (g_rt.sup.history_head + 1) % INPUT_HISTORY_MAX;
    if (g_rt.sup.history_len < INPUT_HISTORY_MAX) g_rt.sup.history_len++;
    g_rt.sup.history_total++;
}

/* Replay wire commands verbatim into Host DrawStream.
   backend_present() then renders Host DrawStream directly. */
static void replay_wire_commands(const unsigned char *payload, u32 payload_len) {
    if (!payload || payload_len < sizeof(FrameWireHeader)) return;
    const FrameWireHeader *hdr = (const FrameWireHeader *)payload;
    usize strings_len = (usize)hdr->title_len + hdr->tooltip_len;
    if (strings_len > payload_len - sizeof(FrameWireHeader)) return;
    const unsigned char *p = payload + sizeof(FrameWireHeader) + strings_len;
    const unsigned char *end = payload + payload_len;
    DrawStream *ds = &g_rt.draw_stream;
    draw_stream_reset(ds);
    for (u32 i = 0; i < hdr->cmd_count && (usize)(end - p) >= sizeof(WireCmd); i++) {
        /* Inline strings need not leave the next record aligned. */
        WireCmd record;
        MemoryCopy(&record, p, sizeof(record));
        const WireCmd *w = &record;
        p += sizeof(WireCmd);
        switch (w->type) {
            case DRAW_CMD_CLIP:
                draw_stream_clip_raw(ds, draw_rect(w->u.rect.x, w->u.rect.y, w->u.rect.w, w->u.rect.h));
                break;
            case DRAW_CMD_SDF: {
                DrawSDFRect r;
                r.x = w->u.sdf.x;
                r.y = w->u.sdf.y;
                r.w = w->u.sdf.w;
                r.h = w->u.sdf.h;
                for (int j = 0; j < 4; ++j) {
                    u32 c = w->u.sdf.rgba[j];
                    r.colors[j] = draw_color(c & 255, (c >> 8) & 255, (c >> 16) & 255, c >> 24);
                    r.radii[j] = w->u.sdf.radii[j];
                }
                r.border = w->u.sdf.border;
                r.softness = w->u.sdf.softness;
                draw_stream_sdf_raw(ds, r);
                break;
            }
            case DRAW_CMD_RECT: {
                DrawColor c = draw_color(w->u.rect.rgba & 0xFF, (w->u.rect.rgba >> 8) & 0xFF,
                                      (w->u.rect.rgba >> 16) & 0xFF, (w->u.rect.rgba >> 24) & 0xFF);
                draw_stream_rect_raw(ds, draw_rect(w->u.rect.x, w->u.rect.y, w->u.rect.w, w->u.rect.h), c);
                break;
            }
            case DRAW_CMD_TEXT: {
                u32 sl = w->u.text.str_len;
                if (sl >= (u32)(end - p) || p[sl] != '\0') return;
                DrawColor c = draw_color(w->u.text.rgba & 0xFF, (w->u.text.rgba >> 8) & 0xFF,
                                      (w->u.text.rgba >> 16) & 0xFF, (w->u.text.rgba >> 24) & 0xFF);
                draw_stream_text_sized_raw(ds, w->u.text.font_tag, w->u.text.font_px,
                                           draw_vec2(w->u.text.x, w->u.text.y),
                                           c, (const char *)p, (i32)sl);
                p += (usize)sl + 1;
                break;
            }
            case DRAW_CMD_ICON: {
                DrawColor c = draw_color(w->u.icon.rgba & 0xFF, (w->u.icon.rgba >> 8) & 0xFF,
                                      (w->u.icon.rgba >> 16) & 0xFF, (w->u.icon.rgba >> 24) & 0xFF);
                draw_stream_icon_raw(ds, w->u.icon.icon_id,
                                     draw_rect(w->u.icon.x, w->u.icon.y, w->u.icon.w, w->u.icon.h), c);
                break;
            }
            default: break;
        }
    }
}

static int read_crash_status(void) {
    i32 status = 0;
    if (os_child_try_reap(g_rt.sup.guest_pid, &status)) return (int)status;
    return -1;
}

/* Tick alone cannot distinguish checkpoint replacement at the same cursor. */
static u64 checkpoint_serial;
static struct {
    char name[32];
    int gen;
    u64 serial;
    u64 tick;
} fixture;

static void host_capture_snapshot(void) {
    fastc_prof_begin("host_capture_snapshot");
    if (ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_SNAPSHOT, NULL, 0, 1000) < 0) {
        fastc_prof_end();
        return;
    }
    u32 t = 0, l = 0;
    unsigned char *pl = NULL;
    if (ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l, 2000) < 0 || t != GMSG_STATE_BLOB) {
        os_mem_free(pl);
        fastc_prof_end();
        return;
    }
    if (l <= sizeof(GuestSnapshotHeader)) {
        os_mem_free(pl);
        fastc_prof_end();
        return;
    }
    GuestSnapshotHeader snapshot;
    MemoryCopy(&snapshot, pl, sizeof(snapshot));
    if (snapshot.magic != GUEST_SNAPSHOT_MAGIC || snapshot.version != GUEST_SNAPSHOT_VERSION ||
        snapshot.committed_tick != g_rt.committed_tick) {
        os_mem_free(pl);
        fastc_prof_end();
        return;
    }
    const GuestShared *sh = (const GuestShared *)g_rt.crash_report;
    usize n = sh->undo_bytes;
    if (n > sizeof(sh->undo)) {
        os_mem_free(pl);
        fastc_prof_end();
        return;
    }
    unsigned char *history = n ? os_mem_alloc(n) : NULL;
    if (n && !history) {
        os_mem_free(pl);
        fastc_prof_end();
        return;
    }
    if (n) MemoryCopy(history, sh->undo, n);
    os_mem_free(checkpoint_undo.data);
    checkpoint_undo.data = history;
    checkpoint_undo.bytes = n;
    os_mem_free(g_rt.sup.state_snapshot);
    checkpoint_serial++;
    g_rt.sup.state_snapshot = pl;
    g_rt.sup.state_snapshot_len = l;
    g_rt.sup.state_snapshot_frame = g_rt.committed_tick;
    bind_version(&projects.checkpoint, projects.cursor);
    project_ring_release_through(g_rt.sup.state_snapshot_frame);
    g_rt.sup.frames_since_snapshot = 0;
    fastc_prof_end();
}

int host_supervisor_step(const FrameInput *in, FrameOutput *out, int *crashed) {
    if (crashed) *crashed = 0;
    MemoryZero(out, sizeof(*out));
    if (!host_supervisor_alive()) {
        if (crashed) *crashed = 1;
        return -1;
    }

    int slot = g_rt.sup.history_head;
    host_supervisor_note_frame(in);
    ProjectVersion *version = projects.ring[slot].version;
    if (projects.initial && (!version || send_project(version) < 0)) goto dead;
    if (g_rt.crash_report) {
        GuestShared *sh = (GuestShared *)g_rt.crash_report;
        recorder_get_status(&sh->recorder_status);
        if (sh->host_control.revision != host_control_revision() ||
            sh->host_control.active_gen != g_rt.active_gen ||
            sh->host_control.host_outdated != (g_rt.sup.host_outdated ? 1 : 0)) {
            host_control_fill_view(&sh->host_control);
        }
        if (sh->updater_view.revision != updater_revision()) {
            updater_fill_view(&sh->updater_view);
        }
        if (sh->update_server_view.revision != update_server_revision()) {
            update_server_fill_view(&sh->update_server_view);
        }
    }
    /* Snapshot cadence is evaluated AFTER the step below (post-state), so
       snapshot_frame == history_total exactly at capture; tail replay then
       starts strictly after the snapshot frame. */
    if (ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_PREFILL, in, (u32)sizeof(*in), g_step_timeout_ms) < 0 ||
        ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_STEP, NULL, 0, g_step_timeout_ms) < 0) {
        goto dead;
    }
    {
        u32 l = 0;
        unsigned char *pl = NULL;
        fastc_prof_begin("ipc_wait_frame");
        int wrc = wait_frame(&pl, &l, 0);
        fastc_prof_end();
        if (wrc < 0) goto dead;
        if (!commit_stage(g_rt.sup.history_total, 0)) {
            os_mem_free(pl);
            goto dead;
        }
        const GuestShared *stage = (const GuestShared *)g_rt.crash_report;
        if (stage->clipboard_pending && mem_find_byte(stage->clipboard, 0, sizeof(stage->clipboard)))
            backend_set_clipboard(stage->clipboard);
        if (stage->recorder_cmd == 1 && mem_find_byte(stage->recorder_path, 0, sizeof(stage->recorder_path))) {
            recorder_start(stage->recorder_path, stage->recorder_fps, g_rt.win_w, g_rt.win_h);
            g_rt.force_redraw = 1;
        } else if (stage->recorder_cmd == 2) {
            recorder_stop();
            g_rt.force_redraw = 1;
        }
        host_drain_media_cmds(stage);
        int pending_ctrl_cmd = stage->host_ctrl_cmd;
        char pending_ctrl_path[256];
        pending_ctrl_path[0] = '\0';
        if (pending_ctrl_cmd && mem_find_byte(stage->host_ctrl_path, 0, sizeof(stage->host_ctrl_path))) {
            s8_copy_z(s8_from_cstr(stage->host_ctrl_path), pending_ctrl_path, sizeof(pending_ctrl_path));
        }
        os_mem_free(g_wire_buf);
        g_wire_buf = pl;
        g_wire_len = l;
        if (l >= sizeof(FrameWireHeader)) {
            const FrameWireHeader *h = (const FrameWireHeader *)pl;
            out->did_draw = h->did_draw;
            out->want_continuous_redraw = h->want_continuous_redraw;
            out->want_hand_cursor = h->want_hand_cursor;
            out->cursor_kind = h->cursor_kind;
            out->ime_active = h->ime_active;
            out->ime_x = h->ime_x;
            out->ime_y = h->ime_y;
            out->ime_h = h->ime_h;
            out->theme_id = h->theme_id;
            out->tooltip_theme_id = h->tooltip_theme_id;
            ui_set_theme_preset((UIThemeId)Clamp(0, h->theme_id, UI_THEME_COUNT - 1));
            out->media_flags = h->media_flags;
            out->font_px = h->font_px;
            out->window_size.x = h->window_width;
            out->window_size.y = h->window_height;
            /* Strings: point into wire buffer (valid until next step/recv). */
            const char *sp = (const char *)pl + sizeof(FrameWireHeader);
            out->window_title = h->title_len ? sp : "";
            sp += h->title_len;
            out->tooltip_text = h->tooltip_len ? sp : "";
            cstr_fmt(g_rt.sup.last_tooltip, sizeof(g_rt.sup.last_tooltip), "%s", out->tooltip_text);
            fastc_prof_begin("replay_wire_commands");
            replay_wire_commands(pl, l);
            fastc_prof_end();
        }
        g_rt.committed_tick = g_rt.sup.history_total;
#ifdef USE_LIBTCC_JIT
        if (version) {
            bind_version(&projects.cursor, version);
            /* Only a successful live commit consumes queued commands.
               Replay never dispatches, and every step resets the queue. */
            const GuestShared *shared = (const GuestShared *)g_rt.crash_report;
            unsigned command_count = shared->project_command_count;
            unsigned command_used = shared->project_command_used;
            if (command_count > PROJECT_COMMAND_QUEUE_MAX) command_count = PROJECT_COMMAND_QUEUE_MAX;
            if (command_used > PROJECT_COMMAND_BUFFER_MAX) command_used = PROJECT_COMMAND_BUFFER_MAX;
            if (command_count > 0 && command_used > 0) {
                Scratch sc = scratch_begin(NULL, 0);
                unsigned offsets[PROJECT_COMMAND_QUEUE_MAX];
                char *buffer = scratch_push_array(sc.arena, char, command_used);
                MemoryCopy(offsets, shared->project_command_offsets, command_count * sizeof(offsets[0]));
                MemoryCopy(buffer, shared->project_command_buffer, command_used);
                for (unsigned index = 0; index < command_count; ++index) {
                    unsigned offset = offsets[index];
                    if (offset >= command_used) continue;
                    usize limit = command_used - offset;
                    const char *command = buffer + offset;
                    if (*command && mem_find_byte(command, 0, limit)) {
                        fastc_prof_begin("project_request");
                        project_request(command);
                        fastc_prof_end();
                    }
                }
                scratch_end(sc);
            }
        }
#endif
        /* Post-step snapshot cadence: state now includes frame `in`. */
        u64 snap_every = 60;
        char env_snap[32];
        if (os_env_get("FASTC_SNAPSHOT_INTERVAL", env_snap, sizeof(env_snap))) {
            i64 parsed = cstr_parse_i64_prefix(env_snap, NULL);
            if (parsed > 0) snap_every = (u64)parsed;
        }
        if (g_rt.sup.frames_since_snapshot++ >= snap_every || !g_rt.sup.state_snapshot) host_capture_snapshot();
        if (pending_ctrl_cmd == 1 && pending_ctrl_path[0]) {
            launcher_queue_switch(pending_ctrl_path);
        } else if (pending_ctrl_cmd == 2 && pending_ctrl_path[0]) {
            host_launch_new_window(pending_ctrl_path);
        } else if (pending_ctrl_cmd == 3) {
            launcher_open_overlay();
        } else if (pending_ctrl_cmd == 4) {
            launcher_refresh();
        } else if (pending_ctrl_cmd == 5) {
            host_clear_last_error();
        } else if (pending_ctrl_cmd == 6 && pending_ctrl_path[0]) {
            host_preview_load(pending_ctrl_path, 0);
        } else if (pending_ctrl_cmd == 7) {
            host_preview_unload();
        } else if (pending_ctrl_cmd == 8) {
            const char *pp = host_control_preview_path();
            if (pp && pp[0]) host_preview_load(pp, 1);
        } else if (pending_ctrl_cmd == 9) {
            const char *pp = host_control_preview_path();
            if (pp && pp[0]) host_preview_load(pp, 0);
        } else if (pending_ctrl_cmd == 10) {
            launcher_queue_restart();
        }
        {
            const GuestShared *ust = (const GuestShared *)g_rt.crash_report;
            int ucmd = ust ? ust->updater_cmd : 0;
            if (ucmd == 1) {
                updater_check_now();
            } else if (ucmd == 2) {
                updater_download();
            } else if (ucmd == 3) {
                updater_cancel();
            } else if (ucmd == 4) {
                updater_apply_and_restart();
            } else if (ucmd == 5 && mem_find_byte(ust->updater_s0, 0, sizeof(ust->updater_s0))) {
                updater_set_feed_url(ust->updater_s0);
            } else if (ucmd == 6) {
                updater_set_auto_check(ust->updater_flag);
            } else if (ucmd == 7) {
                char err[192];
                const char *bip = mem_find_byte(ust->updater_s2, 0, sizeof(ust->updater_s2)) ? ust->updater_s2 : "";
                const char *rdir = mem_find_byte(ust->updater_s0, 0, sizeof(ust->updater_s0)) ? ust->updater_s0 : "";
                update_server_start(ust->updater_port, bip, rdir, err, sizeof(err));
                g_rt.force_redraw = 1;
            } else if (ucmd == 8) {
                update_server_stop();
                g_rt.force_redraw = 1;
            } else if (ucmd == 9) {
                update_server_refresh();
                g_rt.force_redraw = 1;
            } else if (ucmd == 10) {
                char pub[65];
                char err[192];
                const char *kp = mem_find_byte(ust->updater_s0, 0, sizeof(ust->updater_s0)) ? ust->updater_s0 : "";
                if (kp[0]) update_server_keygen(kp, pub, err, sizeof(err));
                update_server_refresh();
                g_rt.force_redraw = 1;
            } else if (ucmd == 11) {
                char st_buf[192];
                char err[192];
                UpdateServerView sv;
                update_server_fill_view(&sv);
                const char *an = mem_find_byte(ust->updater_s2, 0, sizeof(ust->updater_s2)) ? ust->updater_s2 : "";
                const char *vr = mem_find_byte(ust->updater_s3, 0, sizeof(ust->updater_s3)) ? ust->updater_s3 : "";
                const char *tg = mem_find_byte(ust->updater_s4, 0, sizeof(ust->updater_s4)) ? ust->updater_s4 : "";
                const char *bp = mem_find_byte(ust->updater_s0, 0, sizeof(ust->updater_s0)) ? ust->updater_s0 : "";
                const char *nt = mem_find_byte(ust->updater_s5, 0, sizeof(ust->updater_s5)) ? ust->updater_s5 : "";
                const char *kp = mem_find_byte(ust->updater_s1, 0, sizeof(ust->updater_s1)) ? ust->updater_s1 : "";
                update_server_publish(sv.root_dir, an, vr, tg, bp, nt, kp[0] ? kp : sv.key_path, 90,
                                      st_buf, sizeof(st_buf), err, sizeof(err));
                g_rt.force_redraw = 1;
            } else if (ucmd == 12 && mem_find_byte(ust->updater_s0, 0, sizeof(ust->updater_s0))) {
                updater_set_access_token(ust->updater_s0);
            } else if (ucmd == 13 && mem_find_byte(ust->updater_s2, 0, sizeof(ust->updater_s2))) {
                UpdateServerView sv;
                update_server_fill_view(&sv);
                char tok[40];
                char err[192];
                update_server_user_add(sv.root_dir, ust->updater_s2, tok, err, sizeof(err));
                g_rt.force_redraw = 1;
            } else if (ucmd == 14 && mem_find_byte(ust->updater_s2, 0, sizeof(ust->updater_s2))) {
                UpdateServerView sv;
                update_server_fill_view(&sv);
                char err[192];
                update_server_user_set_revoked(sv.root_dir, ust->updater_s2, ust->updater_flag, err, sizeof(err));
                g_rt.force_redraw = 1;
            } else if (ucmd == 15 &&
                       mem_find_byte(ust->updater_s2, 0, sizeof(ust->updater_s2)) &&
                       mem_find_byte(ust->updater_s0, 0, sizeof(ust->updater_s0))) {
                UpdateServerView sv;
                update_server_fill_view(&sv);
                char err[192];
                update_server_user_rename(sv.root_dir, ust->updater_s2, ust->updater_s0, err, sizeof(err));
                g_rt.force_redraw = 1;
            } else if (ucmd == 16) {
                update_server_set_require_token(ust->updater_flag);
                g_rt.force_redraw = 1;
            }
        }
        return 0;
    }
dead: {
        int status = read_crash_status();
        if (status < 0) {
            /* Could be wedged (alive, no reply) or just slow to be reaped.
               Give it a grace window, then SIGKILL so the report path runs. */
            int reaped = 0;
            for (int i = 0; i < 20 && !reaped; i++) {
                os_sleep_ms(10);
                int st = read_crash_status();
                if (st >= 0) {
                    reaped = 1;
                    status = st;
                }
            }
            if (!reaped) {
                os_child_terminate(g_rt.sup.guest_pid, 1);
                i32 st2 = 0;
                if (os_child_wait(g_rt.sup.guest_pid, &st2)) status = (int)st2;
                else status = 9;
            }
        }
        g_rt.sup.guest_pid = 0;
        g_rt.sup.guest_dead = 1;
        CrashReport empty;
        MemoryZero(&empty, sizeof(empty));
        const CrashReport *cr = g_rt.crash_report ? g_rt.crash_report : &empty;
        /* Wait briefly for seq to settle even. */
        for (int i = 0; i < 50 && g_rt.crash_report && (g_rt.crash_report->seq & 1u); i++) os_sleep_us(200);
        host_fill_overlay_from_report(cr, status, runner_schema);
        host_set_last_error(g_rt.sup.overlay.title[0] ? g_rt.sup.overlay.title : "Guest Runtime Crash",
                            g_rt.sup.overlay.summary[0] ? g_rt.sup.overlay.summary : "Guest process exited abnormally");
        host_log_event(HOST_LOG_ERROR, "crash", "%s: %s",
                       g_rt.sup.overlay.title[0] ? g_rt.sup.overlay.title : "Guest crash",
                       g_rt.sup.overlay.summary);
        if (crashed) *crashed = 1;
        g_rt.sup.guest_respawn_pending = 1;
        if (g_rt.guest_ipc_fd >= 0) {
            os_fd_close(g_rt.guest_ipc_fd);
            g_rt.guest_ipc_fd = -1;
        }
        return -1;
    }
}

#ifdef USE_LIBTCC_JIT
static int host_find_manifest_slot(const char *name) {
    if (!name || !*name) return -1;
    for (int index = 0; index < host_manifest_count; ++index) {
        if (host_manifest[index].name[0] && cstr_eq(host_manifest[index].name, name)) {
            return index;
        }
    }
    return -1;
}

static void supervisor_rpc_reload_plugin(const char *args, char *reply, usize cap) {
    char pname[64] = "", err[4096] = "";
    s8 cur = s8_from_cstr(args);
    s8 w = s8_next_word(&cur);
    if (w.len <= 0) {
        cstr_fmt(reply, cap, "ERR bad_args cmd=reload_plugin\n");
        return;
    }
    s8_copy_z(w, pname, sizeof pname);
    int found = host_find_manifest_slot(pname);
    if (found < 0) {
        cstr_fmt(reply, cap, "ERR unknown_plugin name=%s\n", pname);
        return;
    }
    if (send_aux_plugin_slot(g_rt.guest_ipc_fd, found + 1, &host_manifest[found], 1,
                             reply, cap, err, sizeof err) < 0) {
        cstr_fmt(reply, cap, "ERR plugin_reload_failed plugin=%s %s\n", pname, err);
        host_log_event(HOST_LOG_ERROR, "plugin", "Reload failed for '%s': %s", pname, err);
    } else {
        host_log_event(HOST_LOG_INFO, "plugin", "Reloaded plugin '%s'", pname);
        host_capture_snapshot();
    }
}

static void supervisor_rpc_load_plugin(const char *args, char *reply, usize cap) {
    char pname[64] = "", raw_dir[512] = "", err[4096] = "";
    s8 cur = s8_from_cstr(args);
    s8 w_name = s8_next_word(&cur);
    s8 w_dir = s8_next_word(&cur);
    s8_copy_z(w_name, pname, sizeof pname);
    s8_copy_z(w_dir, raw_dir, sizeof raw_dir);
    if (w_name.len <= 0 || w_dir.len <= 0 || !valid_dynamic_plugin_name(pname)) {
        cstr_fmt(reply, cap, "ERR bad_args cmd=plugin_load usage=\"plugin load <name> <dir>\"\n");
        return;
    }
    char resolved_dir[512];
    if (raw_dir[0] == '/') {
        cstr_fmt(resolved_dir, sizeof resolved_dir, "%s", raw_dir);
    } else {
        char probe[1024];
        cstr_fmt(probe, sizeof probe, "%s/%s/app.c", g_rt.app_dir, raw_dir);
        if (os_file_readable(probe)) cstr_fmt(resolved_dir, sizeof resolved_dir, "%s/%s", g_rt.app_dir, raw_dir);
        else cstr_fmt(resolved_dir, sizeof resolved_dir, "%s", raw_dir);
    }
    int slot_index = host_find_manifest_slot(pname);
    int is_reload = (slot_index >= 0);
    if (slot_index < 0) {
        for (int index = 0; index < host_manifest_count; ++index) {
            if (!host_manifest[index].name[0]) {
                slot_index = index;
                break;
            }
        }
    }
    if (slot_index < 0) {
        if (!host_manifest_ensure(host_manifest_count + 1)) {
            cstr_fmt(reply, cap, "ERR no_free_plugin_slots max=%d\n", FASTC_AUX_PLUGINS_LIMIT);
            return;
        }
        slot_index = host_manifest_count;
    }
    PluginManifestEntry candidate;
    MemoryZero(&candidate, sizeof candidate);
    cstr_fmt(candidate.name, sizeof candidate.name, "%s", pname);
    cstr_fmt(candidate.dir, sizeof candidate.dir, "%s", resolved_dir);
    if (send_aux_plugin_slot(g_rt.guest_ipc_fd, slot_index + 1, &candidate, is_reload,
                             reply, cap, err, sizeof err) < 0) {
        cstr_fmt(reply, cap, "ERR plugin_load_failed plugin=%s %s\n", pname, err);
        host_log_event(HOST_LOG_ERROR, "plugin", "Load failed for '%s': %s", pname, err);
        return;
    }
    host_manifest[slot_index] = candidate;
    if (slot_index + 1 > host_manifest_count) host_manifest_count = slot_index + 1;
    host_log_event(HOST_LOG_INFO, "plugin", "Loaded plugin '%s' from %s", pname, resolved_dir);
    host_capture_snapshot();
}

static void supervisor_rpc_unload_plugin(const char *args, char *reply, usize cap) {
    char pname[64] = "";
    s8 cur = s8_from_cstr(args);
    s8 w = s8_next_word(&cur);
    if (w.len <= 0) {
        cstr_fmt(reply, cap, "ERR bad_args cmd=plugin_unload\n");
        return;
    }
    s8_copy_z(w, pname, sizeof pname);
    int found = host_find_manifest_slot(pname);
    if (found < 0) {
        cstr_fmt(reply, cap, "ERR unknown_plugin name=%s\n", pname);
        return;
    }
    i32 slot_id = (i32)(found + 1);
    u32 t = 0, l = 0;
    unsigned char *pl = NULL;
    if (ipc_send(g_rt.guest_ipc_fd, GMSG_AUX_UNLOAD, &slot_id, sizeof(slot_id)) < 0 ||
        ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l, 3000) < 0 || t != GMSG_REPLY || !pl) {
        os_mem_free(pl);
        cstr_fmt(reply, cap, "ERR guest_unavailable\n");
        return;
    }
    usize copy = l < cap - 1 ? l : cap - 1;
    MemoryCopy(reply, pl, copy);
    reply[copy] = '\0';
    int ok = cstr_starts_with((const char *)pl, "OK ");
    os_mem_free(pl);
    if (ok) {
        MemoryZero(&host_manifest[found], sizeof host_manifest[found]);
        host_capture_snapshot();
    }
}

/* Returns: 1 = sent cleanly, 0 = bad args/compile error (reply filled), -1 = IPC send failed. */
static int supervisor_rpc_send_probe(const char *code, char *reply, usize cap) {
    i32 args[2];
    for (int i = 0; i < 2; i++) {
        const char *end = NULL;
        i64 n = cstr_parse_i64_prefix(code, &end);
        if (!end || code == end || (*end != ' ' && *end != '\t') ||
            n < -2147483647LL - 1LL || n > 2147483647LL || (!i && (n < 0 || n >= PROBE_SLOTS))) {
            cstr_fmt(reply, cap, "ERR bad_args cmd=probe_set\n");
            return 0;
        }
        args[i] = (i32)n;
        while (*end == ' ' || *end == '\t') end++;
        code = end;
    }
    char err[4096] = "";
    int fd = module_compile_probe(code, err, sizeof(err));
    if (fd < 0) {
        cstr_fmt(reply, cap, "ERR probe_compile_failed %s\n", err);
        return 0;
    }
    int sent = send_candidate(g_rt.guest_ipc_fd, GMSG_PROBE_MODULE, args, sizeof(args), fd);
    os_fd_close(fd);
    return sent == 0 ? 1 : -1;
}
#endif

static int supervisor_commit_app_reload(const char *candidate_schema, int *pending_fd,
                                        char *reply, usize cap) {
#ifdef USE_LIBTCC_JIT
    if (*pending_fd >= 0) {
        module_artifact_retain(g_rt.active_gen, *pending_fd);
        *pending_fd = -1;
    }
#else
    (void)pending_fd;
#endif
    /* Never fall back to the previous module's checkpoint if capture fails. */
    os_mem_free(g_rt.sup.state_snapshot);
    g_rt.sup.state_snapshot = NULL;
    g_rt.sup.state_snapshot_len = 0;
    os_mem_free(checkpoint_undo.data);
    MemoryZero(&checkpoint_undo, sizeof(checkpoint_undo));
    s8_copy_z(s8_from_cstr(candidate_schema), runner_schema, sizeof runner_schema);
    if (!commit_stage(g_rt.committed_tick, 1)) {
        cstr_fmt(reply, cap, "ERR invalid_state_stage\n");
        os_ipc_shutdown(g_rt.guest_ipc_fd);
        return 0;
    }
#ifdef USE_LIBTCC_JIT
    jit_start_bg_clang(g_rt.active_gen);
#endif
    host_capture_snapshot();
    host_log_event(HOST_LOG_INFO, "reload", "Hot-reloaded app (gen=%d)", g_rt.active_gen);
    return 1;
}

int host_supervisor_rpc(const char *packet, char *reply, usize cap) {
    if (!host_supervisor_alive()) {
        cstr_fmt(reply, cap, "ERR guest_unavailable (dead or wedged; see overlay/log)\n");
        return 0;
    }
    while (*packet == ' ' || *packet == '\t') packet++;
#ifdef USE_LIBTCC_JIT
    if (cstr_starts_with(packet, "reload plugin ")) {
        supervisor_rpc_reload_plugin(packet + 14, reply, cap);
        return 1;
    }
    if (cstr_starts_with(packet, "plugin load ")) {
        supervisor_rpc_load_plugin(packet + 12, reply, cap);
        return 1;
    }
    if (cstr_starts_with(packet, "plugin unload ")) {
        supervisor_rpc_unload_plugin(packet + 14, reply, cap);
        return 1;
    }
#endif

    int reload = cstr_eq(packet, "reload") || cstr_eq(packet, "reload force");
    int sent = -1;
    int pending_fd = -1;
    char candidate_schema[sizeof(runner_schema)];
#ifdef USE_LIBTCC_JIT
    if (reload) {
        char *schema = NULL, err[4096] = "";
        int fd = compile_app_module(&schema, err, sizeof(err));
        if (fd < 0) {
            cstr_fmt(reply, cap, "ERR compile_error kept_gen=%d %s\n", g_rt.active_gen, err);
            host_set_last_error("Hot-Reload Compile Error", err[0] ? err : "libtcc compilation failed");
            host_log_event(HOST_LOG_ERROR, "reload", "Compile error (kept gen=%d): %s", g_rt.active_gen, err);
            return 1;
        }
        s8_copy_z(s8_from_cstr(schema), candidate_schema, sizeof candidate_schema);
        sent = send_candidate(g_rt.guest_ipc_fd, GMSG_MODULE, schema, (u32)(usize)cstr_len(schema), fd);
        os_mem_free(schema);
        if (sent == 0) pending_fd = fd;
        else os_fd_close(fd);
    } else if (cstr_starts_with(packet, "probe set ")) {
        int prc = supervisor_rpc_send_probe(packet + 10, reply, cap);
        if (prc == 0) return 1;
        sent = prc > 0 ? 0 : -1;
    } else
#endif
    {
        sent = ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_GENERIC, packet, (u32)(usize)cstr_len(packet), 2000);
    }

    if (sent < 0) {
        if (pending_fd >= 0) os_fd_close(pending_fd);
        cstr_fmt(reply, cap, "ERR guest_unavailable (send failed)\n");
        return 0;
    }
    u32 t = 0, l = 0;
    unsigned char *pl = NULL;
    if (ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l, 5000) < 0 || t != GMSG_REPLY) {
        if (pending_fd >= 0) os_fd_close(pending_fd);
        os_mem_free(pl);
        cstr_fmt(reply, cap, "ERR guest_unavailable (no reply; wedged?)\n");
        return 0;
    }
    if (reload && cstr_starts_with((const char *)pl, "OK gen=")) {
        const char *eg = NULL;
        i64 parsed_gen = cstr_parse_i64_prefix((const char *)pl + 7, &eg);
        if (eg && eg != (const char *)pl + 7) {
            g_rt.active_gen = (int)parsed_gen;
            if (!supervisor_commit_app_reload(candidate_schema, &pending_fd, reply, cap)) {
                os_mem_free(pl);
                return 0;
            }
        }
    }
    if (pending_fd >= 0) os_fd_close(pending_fd);
    usize n = l < cap - 1 ? l : cap - 1;
    MemoryCopy(reply, pl, n);
    reply[n] = '\0';
    os_mem_free(pl);
    return 1;
}

static int recovery_failed(const char *stage, u64 tick) {
    cstr_fmt(g_rt.sup.recovery_error_stage, sizeof(g_rt.sup.recovery_error_stage), "%s", stage);
    g_rt.sup.recovery_error_tick = tick;
    i32 status = 0;
    if (g_rt.sup.guest_pid > 0) {
        if (!os_child_try_reap(g_rt.sup.guest_pid, &status)) {
            os_child_terminate(g_rt.sup.guest_pid, 1);
            os_child_wait(g_rt.sup.guest_pid, &status);
        }
        g_rt.sup.guest_pid = 0;
    }
    if (g_rt.guest_ipc_fd >= 0) {
        os_fd_close(g_rt.guest_ipc_fd);
        g_rt.guest_ipc_fd = -1;
    }
    g_rt.sup.guest_dead = 1;
    g_rt.sup.guest_respawn_pending = 1;
    CrashReport empty = {0};
    host_fill_overlay_from_report(g_rt.crash_report ? g_rt.crash_report : &empty, status, runner_schema);
    char line[256];
    cstr_fmt(line, sizeof(line), "GUEST_RECOVERY_FAILED stage=%s tick=%llu committed=%llu", stage, (u64)tick, (u64)g_rt.committed_tick);
    platform_emit_status(line);
    cstr_fmt(g_rt.sup.overlay.title, sizeof(g_rt.sup.overlay.title), "GUEST RECOVERY FAILED");
    if (cstr_cmp(stage, "reproduced_crash") != 0 || !g_rt.sup.overlay.src_line)
        cstr_fmt(g_rt.sup.overlay.summary, sizeof(g_rt.sup.overlay.summary), "%s", line);
    return -1;
}

static int replay_range(u64 base, u64 target, int restore);

int host_timeline_seek(u64 target) {
    int restore = target < g_rt.committed_tick;
    u64 base = restore ? g_rt.sup.state_snapshot_frame : g_rt.committed_tick;
    if (!host_supervisor_alive() || !g_rt.sup.state_snapshot || target < base ||
        target > g_rt.sup.history_total || g_rt.sup.history_total - base > (u64)g_rt.sup.history_len) return -1;
    g_rt.sup.timeline_paused = 1;
    if (target == g_rt.committed_tick) return 0;
    if (replay_range(base, target, restore) < 0) {
        g_rt.sup.timeline_paused = 0;
        return -1;
    }
    int index = (g_rt.sup.history_head + INPUT_HISTORY_MAX - 1 - (int)(g_rt.sup.history_total-target)) % INPUT_HISTORY_MAX;
    g_rt.in.prev_input = g_rt.sup.history_ring[index];
    g_rt.in.has_prev_input = 1;
    return 0;
}

void host_timeline_resume(void) {
    u64 cursor = g_rt.committed_tick, tip = g_rt.sup.history_total;
    int discard = (int)(tip - cursor);
    int start = (g_rt.sup.history_head + INPUT_HISTORY_MAX - discard) % INPUT_HISTORY_MAX;
    for (int i = 0; i < discard; ++i) {
        int slot = (start + i) % INPUT_HISTORY_MAX;
        bind_version(&projects.ring[slot].version, NULL);
        projects.ring[slot].tick = 0;
    }
    g_rt.sup.history_head = start;
    g_rt.sup.history_len -= discard;
    g_rt.sup.history_total = cursor;
    g_rt.sup.timeline_paused = 0;
}

const char *host_fixture(const char *name, int save) {
    if (!valid_session_name(name)) return "invalid_name";
    char demo[OS_PATH_MAX], app[OS_PATH_MAX];
    if (!g_rt.headless || !os_path_realpath("apps/demo", demo, sizeof demo) ||
        !os_path_realpath(g_rt.app_dir, app, sizeof app) || !cstr_eq(demo, app) ||
        !host_supervisor_alive() || g_rt.sup.overlay.active || g_rt.sup.timeline_paused)
        return "unsupported";
    if (save) {
        if (committed.gen != g_rt.active_gen || !host_save_blob()) return "snapshot_failed";
        s8_copy_z(s8_from_cstr(name), fixture.name, sizeof fixture.name);
        fixture.gen = committed.gen;
        fixture.serial = checkpoint_serial;
        fixture.tick = committed.tick;
        return NULL;
    }
    if (!cstr_eq(name, fixture.name)) return "not_found";
    if (fixture.gen != g_rt.active_gen || fixture.gen != committed.gen) return "stale_generation";
    u64 tick = fixture.tick;
    if (!g_rt.sup.state_snapshot || fixture.serial != checkpoint_serial ||
        tick != g_rt.sup.state_snapshot_frame || tick > g_rt.committed_tick ||
        tick > g_rt.sup.history_total || g_rt.sup.history_total - tick > (u64)g_rt.sup.history_len)
        return "expired";

    /* Unlike an ordinary seek, restore undo and Guest input even at the same tick. */
    if (replay_range(tick, tick, 1) < 0) return "restore_failed";
    host_timeline_resume();
    g_rt.sup.frames_since_snapshot = 0;
    MemoryZero(&g_rt.in, sizeof g_rt.in);
    host_clear_dropped_paths();
    GuestSnapshotHeader snapshot;
    MemoryCopy(&snapshot, g_rt.sup.state_snapshot, sizeof snapshot);
    if (snapshot.has_prev_input) {
        input_commit_frame(&snapshot.prev_input);
        g_rt.in.mouse_pos.x = snapshot.prev_input.mouse_x;
        g_rt.in.mouse_pos.y = snapshot.prev_input.mouse_y;
    }
    return NULL;
}

int host_supervisor_respawn_with_replay(void) {
    u64 base = g_rt.sup.state_snapshot ? g_rt.sup.state_snapshot_frame : 0;
    u64 target = projects.initial && g_rt.sup.timeline_paused ? g_rt.committed_tick : g_rt.sup.history_total;
    g_rt.sup.recovery_error_stage[0] = 0;
    g_rt.sup.recovery_error_tick = 0;
    if (base > target || target - base > (u64)g_rt.sup.history_len)
        return recovery_failed("history_gap", base + 1);
    if (g_rt.sup.guest_pid > 0) {
        i32 st = 0;
        if (!os_child_try_reap(g_rt.sup.guest_pid, &st)) {
            os_child_terminate(g_rt.sup.guest_pid, 1);
            os_child_wait(g_rt.sup.guest_pid, &st);
        }
        g_rt.sup.guest_pid = 0;
    }
    if (g_rt.guest_ipc_fd >= 0) {
        os_fd_close(g_rt.guest_ipc_fd);
        g_rt.guest_ipc_fd = -1;
    }
    if (g_rt.crash_report) {
        os_shm_unmap(g_rt.crash_report, sizeof(GuestShared));
        g_rt.crash_report = NULL;
    }
    if (g_rt.guest_memfd >= 0) {
        os_fd_close(g_rt.guest_memfd);
        g_rt.guest_memfd = -1;
    }
    if (spawn_guest() < 0) return recovery_failed("spawn", base);
    return replay_range(base, target, 1);
}

static int replay_range(u64 base, u64 target, int restore) {
    ProjectVersion *version = !restore ? projects.cursor : base ? projects.checkpoint : projects.initial;
    if (projects.initial && !version) return recovery_failed("project_history_gap", base);
    if (send_project(version) < 0) return recovery_failed("project_transfer", base);
    if (restore && g_rt.sup.state_snapshot) {
        GuestSnapshotHeader snapshot;
        if (g_rt.sup.state_snapshot_len <= sizeof(snapshot) || g_rt.sup.state_snapshot_len > GMSG_MAX_PAYLOAD)
            return recovery_failed("restore", base);
        MemoryCopy(&snapshot, g_rt.sup.state_snapshot, sizeof(snapshot));
        GuestShared *sh = (GuestShared *)g_rt.crash_report;
        sh->undo_bytes = checkpoint_undo.bytes;
        if (checkpoint_undo.bytes) MemoryCopy(sh->undo, checkpoint_undo.data, checkpoint_undo.bytes);
        if (snapshot.committed_tick != base ||
            ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_RESTORE, g_rt.sup.state_snapshot,
                             (u32)g_rt.sup.state_snapshot_len, 2000) < 0)
            return recovery_failed("restore", base);
        u32 t = 0, l = 0;
        unsigned char *pl = NULL;
        int ok = ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l, 2000) == 0 &&
                 t == GMSG_REPLY && l == (usize)cstr_len("OK state_pushed\n") &&
                 MemoryMatch(pl, "OK state_pushed\n", l);
        os_mem_free(pl);
        if (!ok) return recovery_failed("restore", base);
        char line[256];
        cstr_fmt(line, sizeof(line), "GUEST_RESTORED snapshot_frame=%llu tail=%llu", (u64)base, (u64)(target-base));
        platform_emit_status(line);
    } else if (restore) platform_emit_status("GUEST_RESTORE none (replaying full history from fresh state)");

    int n = (int)(target - base);
    int start = (g_rt.sup.history_head - (int)(g_rt.sup.history_total - base) + INPUT_HISTORY_MAX) % INPUT_HISTORY_MAX;
    /* Do not publish intermediate replay progress. */
    for (int i = 0; i < n; i++) {
        u64 tick = base + (u64)i + 1;
        int slot = (start+i) % INPUT_HISTORY_MAX;
        FrameInput *hin = &g_rt.sup.history_ring[slot];
        if (projects.initial) {
            version = projects.ring[slot].version;
            if (!version || projects.ring[slot].tick != tick)
                return recovery_failed("project_history_gap", tick);
            if (send_project(version) < 0) return recovery_failed("project_transfer", tick);
        }
        unsigned char *pl = NULL;
        u32 l = 0;
        if (ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_PREFILL, hin, sizeof(*hin), g_step_timeout_ms) < 0 ||
            ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_STEP, NULL, 0, g_step_timeout_ms) < 0 ||
            wait_frame(&pl, &l, 1) < 0) {
            os_mem_free(pl);
            const char *stage = g_rt.crash_report && g_rt.crash_report->magic == CRASH_REPORT_MAGIC
                                  ? "reproduced_crash" : "replay";
            return recovery_failed(stage, tick);
        }
        os_mem_free(pl);
    }
    if (!commit_stage(target, 1)) return recovery_failed("state_stage", target);
    bind_version(&projects.cursor, version);
    g_rt.committed_tick = target;
    g_rt.sup.guest_respawn_pending = 0;
    platform_emit_status("GUEST_REPLAY_DONE");
    return 0;
}

/* Emergency Guest termination from the frame loop: SIGTERM, grace, SIGKILL.
   Marks the Guest dead and raises the crash overlay WITHOUT a CrashReport
   (operator-initiated). Returns 1 if a guest was killed. */
int host_supervisor_kill_guest(int grace_ms) {
    if (g_rt.sup.guest_pid <= 0) return 0;
    os_child_terminate(g_rt.sup.guest_pid, 0);
    i32 st = 0;
    int reaped = 0;
    for (int waited = 0; waited < grace_ms && !reaped; waited += 10) {
        os_sleep_ms(10);
        if (os_child_try_reap(g_rt.sup.guest_pid, &st)) reaped = 1;
    }
    if (!reaped) {
        os_child_terminate(g_rt.sup.guest_pid, 1);
        os_child_wait(g_rt.sup.guest_pid, &st);
    }
    if (g_rt.guest_ipc_fd >= 0) {
        os_fd_close(g_rt.guest_ipc_fd);
        g_rt.guest_ipc_fd = -1;
    }
    CrashOverlay *ov = &g_rt.sup.overlay;
    MemoryZero(ov, sizeof(*ov));
    ov->active = 1;
    ov->is_runtime_crash = 1;
    ov->failed_gen = g_rt.active_gen;
    ov->kept_gen = g_rt.active_gen;
    cstr_fmt(ov->title, sizeof(ov->title), "GUEST KILLED (operator)");
    cstr_fmt(ov->summary, sizeof(ov->summary), "Guest terminated via guest_kill; use reload to respawn");
    g_rt.sup.guest_pid = 0;
    g_rt.sup.guest_dead = 1;
    g_rt.sup.guest_respawn_pending = 1;
    platform_emit_status("GUEST_KILLED");
    return 1;
}

void host_supervisor_shutdown(void) {
    if (g_rt.guest_ipc_fd >= 0) {
        ipc_send(g_rt.guest_ipc_fd, GMSG_SHUTDOWN, NULL, 0);
        os_fd_close(g_rt.guest_ipc_fd);
        g_rt.guest_ipc_fd = -1;
    }
    if (g_rt.sup.guest_pid > 0) {
        i32 st = 0;
        b32 reaped = 0;
        for (int i = 0; i < 50; ++i) {
            if (os_child_try_reap(g_rt.sup.guest_pid, &st)) {
                reaped = 1;
                break;
            }
            os_sleep_ms(1);
        }
        if (!reaped) {
            os_child_terminate(g_rt.sup.guest_pid, 0);
            os_child_wait(g_rt.sup.guest_pid, &st);
        }
        g_rt.sup.guest_pid = 0;
    }
    bind_version(&projects.initial, NULL);
    bind_version(&projects.checkpoint, NULL);
    bind_version(&projects.cursor, NULL);
    bind_version(&projects.latest, NULL);
    project_ring_clear();
    if (projects.host_view_map) {
        os_shm_unmap(projects.host_view_map, PROJECT_VIEW_MAP_BYTES);
        projects.host_view_map = NULL;
        projects.host_view_bound = 0;
    }
    page_pool_shutdown(&projects.meta_pool);
    page_pool_shutdown(&projects.tree_pool);
    projects.pools_sent = 0;
    projects.sent = 0;
    os_mem_free(g_wire_buf);
    g_wire_buf = NULL;
#ifdef USE_LIBTCC_JIT
    module_artifact_clear();
#endif
}


static void reset_session_input(void) {
    MemoryZero(&g_rt.in, sizeof(g_rt.in));
    g_rt.start_time_ns = platform_now_ns();
    g_rt.sup.history_head = g_rt.sup.history_len = 0;
    g_rt.sup.history_total = g_rt.committed_tick = 0;
    g_rt.sup.timeline_paused = 0;
    project_ring_clear();
    g_rt.force_redraw = 1;
}

int host_switch_app(const char *canonical_path) {
    if (!canonical_path || !*canonical_path || (usize)cstr_len(canonical_path) >= sizeof(g_rt.app_dir) ||
        !g_self_exe[0] || g_rt.is_guest) return 0;
    char dir[sizeof(g_rt.app_dir)];
    s8_copy_z(s8_from_cstr(canonical_path), dir, sizeof dir);
    host_supervisor_shutdown();
    g_wire_len = 0;
    probes_shutdown_all();
    reset_session_input();
    MemoryZero(&fixture, sizeof fixture);
    os_mem_free(committed.pair);
    MemoryZero(&committed, sizeof(committed));
    runner_schema[0] = 0;
    os_mem_free(checkpoint_undo.data);
    MemoryZero(&checkpoint_undo, sizeof(checkpoint_undo));
    os_mem_free(g_rt.sup.state_snapshot);
    g_rt.sup.state_snapshot = NULL;
    g_rt.sup.state_snapshot_len = 0;
    g_rt.sup.state_snapshot_frame = g_rt.sup.frames_since_snapshot = 0;
    g_rt.active_gen = 0;
    MemoryZero(&g_rt.sup.overlay, sizeof(g_rt.sup.overlay));
    draw_stream_reset(&g_rt.draw_stream);
    s8_copy_z(s8_from_cstr(dir), g_rt.app_dir, sizeof g_rt.app_dir);
    cstr_fmt(g_rt.app_c_path, sizeof(g_rt.app_c_path), "%s/app.c", dir);
    cstr_fmt(g_rt.app_state_path, sizeof(g_rt.app_state_path), "%s/app_state.h", dir);
    g_rt.sup.app_mtim = g_rt.sup.state_mtim = (OsFileStamp){0};
    host_control_set_preview_status("", 0, 0, "");
    return host_supervisor_respawn_with_replay() == 0;
}

static void preview_report_error(const char *canon, const char *err) {
    /* Keep the previously working generation alive in the Guest if the same applet fails to recompile. */
    if (canon && canon[0] && host_control_preview_active() && cstr_eq(host_control_preview_path(), canon)) {
        host_control_set_preview_status(canon, 1, host_control_preview_gen(), err);
    } else {
        host_control_set_preview_status(canon ? canon : "", 0, 0, err);
    }
}

int host_preview_load(const char *path, int is_reload) {
#ifdef USE_LIBTCC_JIT
    if (!host_supervisor_alive()) {
        host_control_set_preview_status(path ? path : "", 0, 0, "Cannot preview applet while Guest is not running");
        host_log_event(HOST_LOG_ERROR, "preview", "Guest unavailable when loading preview '%s'", path ? path : "");
        return 0;
    }
    if (!path || !*path) {
        host_control_set_preview_status("", 0, 0, "Preview app path is empty");
        return 0;
    }
    char canon[OS_PATH_MAX], active_canon[OS_PATH_MAX];
    if (!os_path_realpath(path, canon, sizeof(canon))) {
        char err[512];
        cstr_fmt(err, sizeof(err), "Cannot resolve preview directory '%s' (path does not exist or permission denied)", path);
        preview_report_error(path, err);
        host_log_event(HOST_LOG_ERROR, "preview", "%s", err);
        return 0;
    }
    if (os_path_realpath(g_rt.app_dir, active_canon, sizeof(active_canon)) && cstr_eq(canon, active_canon)) {
        const char *msg = "Cannot embed the currently running Host app inside itself — use 'New Window' instead.";
        preview_report_error(canon, msg);
        host_log_event(HOST_LOG_WARN, "preview", "%s", msg);
        return 0;
    }
    char app_c[OS_PATH_MAX], state_h[OS_PATH_MAX];
    cstr_fmt(app_c, sizeof(app_c), "%s/app.c", canon);
    cstr_fmt(state_h, sizeof(state_h), "%s/app_state.h", canon);
    if (!os_file_readable(app_c)) {
        char err[512];
        cstr_fmt(err, sizeof(err), "Missing or unreadable '%s/app.c'", canon);
        preview_report_error(canon, err);
        host_log_event(HOST_LOG_ERROR, "preview", "%s", err);
        return 0;
    }
    if (!os_file_readable(state_h)) {
        char err[512];
        cstr_fmt(err, sizeof(err), "Missing or unreadable '%s/app_state.h'", canon);
        preview_report_error(canon, err);
        host_log_event(HOST_LOG_ERROR, "preview", "%s", err);
        return 0;
    }
    char err[4096] = "";
    if (!schema_text_is_valid(state_h, err, sizeof(err))) {
        preview_report_error(canon, err[0] ? err : "Invalid AppState schema");
        host_log_event(HOST_LOG_ERROR, "preview", "Schema error in '%s': %s", canon, err);
        return 0;
    }
    char *schema = jit_read_schema(state_h);
    if (!schema || !*schema) {
        os_mem_free(schema);
        const char *msg = "Could not parse AppState struct from app_state.h";
        preview_report_error(canon, msg);
        host_log_event(HOST_LOG_ERROR, "preview", "%s (%s)", msg, state_h);
        return 0;
    }
    int fd = module_compile(canon, NULL, g_rt.use_bounds, err, sizeof(err));
    if (fd < 0) {
        os_mem_free(schema);
        preview_report_error(canon, err[0] ? err : "TCC compilation failed");
        host_log_event(HOST_LOG_ERROR, "preview", "Compile failed for '%s': %s", canon, err);
        return 0;
    }
    usize slen = cstr_len(schema) + 1;
    usize payload_len = sizeof(PreviewModuleMsgHeader) + slen;
    u8 *payload = (u8 *)os_mem_alloc(payload_len);
    if (!payload) {
        os_mem_free(schema);
        os_fd_close(fd);
        preview_report_error(canon, "Out of memory staging preview module IPC");
        return 0;
    }
    PreviewModuleMsgHeader hdr;
    MemoryZero(&hdr, sizeof(hdr));
    hdr.is_reload = is_reload ? 1 : 0;
    s8_copy_z(s8_from_cstr(canon), hdr.dir, sizeof(hdr.dir));
    MemoryCopy(payload, &hdr, sizeof(hdr));
    MemoryCopy(payload + sizeof(hdr), schema, slen);
    os_mem_free(schema);

    int sent = send_candidate(g_rt.guest_ipc_fd, GMSG_PREVIEW_MODULE, payload, (u32)payload_len, fd);
    os_mem_free(payload);
    os_fd_close(fd);
    if (sent < 0) {
        preview_report_error(canon, "IPC transfer of preview module to Guest failed");
        host_log_event(HOST_LOG_ERROR, "preview", "IPC send failed for preview '%s'", canon);
        return 0;
    }
    u32 t = 0, l = 0;
    unsigned char *pl = NULL;
    if (ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l, 3000) < 0 || t != GMSG_REPLY || !pl) {
        os_mem_free(pl);
        preview_report_error(canon, "Timed out waiting for Guest to activate preview applet");
        host_log_event(HOST_LOG_ERROR, "preview", "Guest activation timeout for '%s'", canon);
        return 0;
    }
    char reply[1024];
    usize copy = l < sizeof(reply) - 1 ? l : sizeof(reply) - 1;
    MemoryCopy(reply, pl, copy);
    reply[copy] = '\0';
    os_mem_free(pl);
    if (!cstr_starts_with(reply, "OK ")) {
        const char *msg = cstr_starts_with(reply, "ERR ") ? reply + 4 : reply;
        preview_report_error(canon, msg);
        host_log_event(HOST_LOG_ERROR, "preview", "Preview activation failed for '%s': %s", canon, msg);
        return 0;
    }
    int gen = 1;
    const char *gp = cstr_find(reply, "gen=");
    if (gp) gen = (int)cstr_parse_i64_prefix(gp + 4, NULL);
    int was_same = host_control_preview_active() && cstr_eq(host_control_preview_path(), canon);
    host_control_set_preview_status(canon, 1, gen, "");
    const char *slash = cstr_find_last_char(canon, '/');
    const char *verb = is_reload ? "Reloaded" : (was_same ? "Restarted" : "Started");
    host_log_event(HOST_LOG_INFO, "preview", "%s live preview '%s' (gen=%d%s)",
                   verb, (slash && slash[1]) ? slash + 1 : canon, gen,
                   (!is_reload && was_same) ? ", fresh state" : "");
    return 1;
#else
    (void)path;
    (void)is_reload;
    return 0;
#endif
}

void host_preview_unload(void) {
#ifdef USE_LIBTCC_JIT
    if (host_supervisor_alive()) {
        u32 t = 0, l = 0;
        unsigned char *pl = NULL;
        if (ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_PREVIEW_UNLOAD, NULL, 0, 2000) == 0) {
            ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l, 2000);
            os_mem_free(pl);
        }
    }
    host_control_set_preview_status("", 0, 0, "");
    host_log_event(HOST_LOG_INFO, "preview", "Stopped live applet preview");
#endif
}

int host_resume_blob(const void *data, usize len) {
    GuestSnapshotHeader header;
    if (!data || len <= sizeof(header) || len > GMSG_MAX_PAYLOAD ||
        !host_supervisor_alive() || g_rt.sup.history_total || g_rt.committed_tick) return 0;
    MemoryCopy(&header, data, sizeof(header));
    if (header.magic != GUEST_SNAPSHOT_MAGIC || header.version != GUEST_SNAPSHOT_VERSION) return 0;
    unsigned char *copy = os_mem_alloc(len);
    if (!copy) return 0;
    header.committed_tick = header.has_prev_input = 0;
    MemoryZero(&header.prev_input, sizeof(header.prev_input));
    MemoryCopy(copy, &header, sizeof(header));
    MemoryCopy(copy + sizeof(header), (const unsigned char *)data + sizeof(header), len - sizeof(header));

    /* Keep the original baseline available for recovery if restore fails. */
    unsigned char *old = g_rt.sup.state_snapshot;
    usize old_len = g_rt.sup.state_snapshot_len;
    usize old_undo_bytes = checkpoint_undo.bytes;
    checkpoint_undo.bytes = 0;
    g_rt.sup.state_snapshot = copy;
    g_rt.sup.state_snapshot_len = len;
    if (replay_range(0, 0, 1) < 0) {
        checkpoint_undo.bytes = old_undo_bytes;
        g_rt.sup.state_snapshot = old;
        g_rt.sup.state_snapshot_len = old_len;
        os_mem_free(copy);
        /* A rejected disk save must not strand an otherwise usable app. */
        if (host_supervisor_respawn_with_replay() == 0)
            MemoryZero(&g_rt.sup.overlay, sizeof(g_rt.sup.overlay));
        return 0;
    }
    os_mem_free(old);
    reset_session_input();
    g_rt.sup.state_snapshot_frame = g_rt.sup.frames_since_snapshot = 0;
    /* Capture the current schema and any changes made by reloaded(). */
    host_capture_snapshot();
    return 1;
}

int host_save_blob(void) {
    if (!committed.bytes || committed.tick != g_rt.committed_tick) return 0;
    if ((!g_rt.sup.state_snapshot || g_rt.sup.state_snapshot_frame != committed.tick) && host_supervisor_alive())
        host_capture_snapshot();
    return g_rt.sup.state_snapshot && g_rt.sup.state_snapshot_len > sizeof(GuestSnapshotHeader) &&
           g_rt.sup.state_snapshot_frame == committed.tick;
}

void host_supervisor_handoff_export(const u8 **out_snap, usize *out_snap_len,
                                    const u8 **out_undo, usize *out_undo_len) {
    if (host_supervisor_alive()) host_capture_snapshot();
    if (out_snap) *out_snap = g_rt.sup.state_snapshot;
    if (out_snap_len) *out_snap_len = g_rt.sup.state_snapshot_len;
    if (out_undo) *out_undo = checkpoint_undo.data;
    if (out_undo_len) *out_undo_len = checkpoint_undo.bytes;
}

int host_supervisor_handoff_apply(u8 *snapshot_bytes, usize snapshot_len,
                                  u8 *undo_bytes, usize undo_len) {
    if (!host_supervisor_alive() || g_rt.sup.history_total || g_rt.committed_tick) {
        os_mem_free(snapshot_bytes);
        os_mem_free(undo_bytes);
        return 0;
    }

    unsigned char *old_snapshot = g_rt.sup.state_snapshot;
    usize old_snapshot_len = g_rt.sup.state_snapshot_len;
    unsigned char *old_undo = checkpoint_undo.data;
    usize old_undo_bytes = checkpoint_undo.bytes;

    g_rt.sup.state_snapshot = snapshot_bytes;
    g_rt.sup.state_snapshot_len = snapshot_len;
    checkpoint_undo.data = undo_bytes;
    checkpoint_undo.bytes = undo_len;

    if (replay_range(0, 0, 1) < 0) {
        g_rt.sup.state_snapshot = old_snapshot;
        g_rt.sup.state_snapshot_len = old_snapshot_len;
        checkpoint_undo.data = old_undo;
        checkpoint_undo.bytes = old_undo_bytes;
        os_mem_free(snapshot_bytes);
        os_mem_free(undo_bytes);
        if (host_supervisor_respawn_with_replay() == 0)
            MemoryZero(&g_rt.sup.overlay, sizeof(g_rt.sup.overlay));
        return 0;
    }

    os_mem_free(old_snapshot);
    os_mem_free(old_undo);
    reset_session_input();
    g_rt.sup.state_snapshot_frame = g_rt.sup.frames_since_snapshot = 0;
    host_capture_snapshot();
    platform_emit_status("HOST_HANDOFF_RESTORED");
    return 1;
}

/* ================= Guest audio forwarding (IPC to Host) ================= */
/* Wire payload: {float freq; int32 ms; float vol; int32 frames; int32 channels;
   float samples[frames*channels]} — freq<0 means raw push (no tone gen). */
int guest_audio_tone_fwd(f32 freq, i32 ms, f32 vol) {
    struct { f32 freq; i32 ms; f32 vol; i32 frames; i32 channels; } hdr;
    hdr.freq = freq;
    hdr.ms = ms;
    hdr.vol = vol;
    hdr.frames = 0;
    hdr.channels = 0;
    if (ipc_send(g_rt.guest_ipc_fd, GMSG_AUDIO, &hdr, (u32)sizeof(hdr)) < 0) return 0;
    return ms > 0 ? (i32)((double)ms * 0.001 * HOST_AUDIO_SAMPLE_RATE) : 0;
}

int guest_audio_push_fwd(const f32 *s, i32 frames, i32 ch) {
    if (!s || frames <= 0) return 0;
    struct { f32 freq; i32 ms; f32 vol; i32 frames; i32 channels; } hdr;
    hdr.freq = -1.0f;
    hdr.ms = 0;
    hdr.vol = 0.0f;
    hdr.frames = frames;
    hdr.channels = ch;
    Scratch sc = scratch_begin(NULL, 0);
    usize bytes = (usize)frames * (usize)ch * sizeof(f32);
    unsigned char *buf = scratch_push_array(sc.arena, unsigned char, sizeof(hdr) + bytes);
    if (!buf) {
        scratch_end(sc);
        return 0;
    }
    MemoryCopy(buf, &hdr, sizeof(hdr));
    MemoryCopy(buf + sizeof(hdr), s, bytes);
    int ok = ipc_send(g_rt.guest_ipc_fd, GMSG_AUDIO, buf, (u32)(sizeof(hdr) + bytes)) == 0;
    scratch_end(sc);
    return ok ? frames : 0;
}
