#ifndef HOST_INTERNAL_H
#define HOST_INTERNAL_H

#define _GNU_SOURCE
#include <stddef.h>
#include <stdint.h>
#include <math.h>

#define DRAW_STREAM_OPS
#include "fastc.h"
#include "os.h"
#include "scratch.h"
#include "schema.h"
#include "guest_ipc.h"
#include "fastc_prof.h"

#define FRAME_ARENA_SIZE   MB(4)
#define HOST_CLIPBOARD_MAX MB(1)
#define MAX_BT_FRAMES      16
#define MAX_SNIPPET_LINES  5

typedef struct {
    int   active;
    int   reported;
    int   is_runtime_crash;
    int   failed_gen;
    int   kept_gen;
    u64   tick;
    char  kind[32];
    char  func[64];
    char  title[128];
    char  raw_msg[256];
    char  summary[384];
    char  analysis[320];
    char  trigger[256];
    char  src_file[256];
    int   src_line;
    char  snippet[MAX_SNIPPET_LINES][256];
    int   snippet_line_no[MAX_SNIPPET_LINES];
    int   snippet_count;
    char  bt_lines[MAX_BT_FRAMES][256];
    int   bt_count;
    float close_btn_x, close_btn_y, close_btn_w, close_btn_h;
} CrashOverlay;

enum {
    HOST_WIN_MIN_W = 320,
    HOST_WIN_MIN_H = 240,
};

typedef struct {
    i32 x;
    i32 y;
    i32 w;
    i32 h;
    i32 has_pos;
    i32 maximized; /* bit 0 = horz, bit 1 = vert */
} WindowGeometry;

/* Per-session staged input shared by backend, cmd_core, and transports. */
typedef struct {
    Vec2       mouse_pos;
    FrameInput prev_input;
    int        has_prev_input;
    u32        held_keys[4];
    u32        pending_keys_down[4];
    u32        pending_keys_up[4];
    u32        pending_mouse_down;
    u32        pending_mouse_up;
    u32        held_mouse;
    u32        pending_keys_repeat[4];
    u32        pending_nav_back;
    u32        pending_nav_forward;
    u32        pending_font_inc;
    u32        pending_font_dec;
    u32        pending_font_reset;
    u32        pending_resized;
    float      pending_wheel_x;
    float      pending_wheel_y;
    float      scroll_lines;
    u8         pending_text[HOST_TEXT_INPUT_MAX];
    u32        pending_text_len;
    u32        pending_modifiers;
} InputStaging;

/* Guest-owned execution, UI, guarded arena, and loaded-module metadata. */
typedef struct {
    App                 app; /* runtime/settings; never part of migrated AppState */
    char                app_title[256];
    AppSettingsSnapshot committed_settings;
    PluginProcs         procs;
    void               *app_state;
    u64                 app_state_sz;
    char               *state_schema;
    const FcSchema     *state_parsed;
    u8                 *frame_arenas[2];
    usize               frame_arena_al;
    usize               frame_arena_tot;
    int                 frame_arena_idx;
    Arena               frame_arena;
    u8                  _bcheck_pad0[16]; /* keep libtcc -b one-past-end regions disjoint */
    uptr                mod_load;
    uptr                mod_lo;
    uptr                mod_hi;
    char                plugin_name[64];
    u32                 plugin_caps;
} GuestRuntime;

/* Host-owned supervision, replay history, window persistence, binary watch, clang, and overlay. */
typedef struct {
    WindowGeometry win_geom;
    int            win_geometry_restored;
    int            win_geom_dirty;
    double         win_geom_dirty_sec;
    i64            guest_pid;
    int            timeline_paused;
    int            guest_dead;
    int            guest_respawn_pending;
#ifndef FASTC_STANDALONE
    FrameInput     history_ring[INPUT_HISTORY_MAX];
#endif
    int            history_len;
    int            history_head;
    u64            history_total;
    char           recovery_error_stage[32];
    u64            recovery_error_tick;
    unsigned char *state_snapshot;
    usize          state_snapshot_len;
    u64            state_snapshot_frame;
    u64            frames_since_snapshot;
    int            host_stop_requested;
    int            host_restart_requested;
    int            host_outdated;
    char           exe_path[1024];
    u64            exe_dev;
    u64            exe_ino;
    u64            exe_size;
    OsFileStamp    exe_mtim;
    u64            exe_pending_ino;
    u64            exe_pending_size;
    OsFileStamp    exe_pending_mtim;
    double         exe_change_seen_sec;
    float          host_pill_x;
    float          host_pill_y;
    float          host_pill_w;
    float          host_pill_h;
    /* Atomic status snapshot (comms-thread readable; frame loop publishes). */
    volatile i32   snap_phase; /* 0 running, 1 stepping, 2 guest_dead, 3 overlay */
    volatile i32   snap_gen;
    volatile i32   snap_overlay;
    volatile i32   snap_guest_alive;
    volatile i32   snap_host_outdated;
    volatile u64   snap_frame;
    volatile u64   snap_committed_tick;
    volatile u64   snap_recovery_error_tick;
    volatile char  snap_recovery_error_stage[32];
    volatile u64   snap_phase_since_ns;
    CrashOverlay   overlay;
    OsMutex       *clang_mu;
    int            clang_done;
    int            clang_warns;
    int            clang_errs;
    int            clang_gen;
    char           clang_sample[2048];
    volatile int   clang_dirty_redraw;
    OsFileStamp    app_mtim;
    OsFileStamp    state_mtim;
    char           last_tooltip[2048];
} HostSupervisor;

typedef struct {
    /* Shared process config & IPC identity */
    char         app_dir[256];
    char         app_c_path[320];
    char         app_state_path[320];
    int          headless;
    int          no_watch;
    int          no_host_watch;
    int          use_bounds;
    int          win_w;
    int          win_h;
    int          active_gen;
    u64          committed_tick;
    volatile i32 running;
    int          force_redraw;
    u64          start_time_ns;
    int          is_guest;
    int          guest_ipc_fd;
    int          guest_memfd;
    CrashReport *crash_report;
    int          mcp_stdio_on;
    i32          status_fd;
    const char  *status_path;

    /* DrawStream & HostAPI (separate bcheck pads keep -b regions disjoint) */
    DrawStream   draw_stream;
    u8           _bcheck_pad1[16];
    HostAPI      host_api;
    u8           _bcheck_pad2[16];

    /* Disjoint lifetime domains */
    InputStaging   in;
    GuestRuntime   guest;
    HostSupervisor sup;
} PlatformRuntime;

extern PlatformRuntime g_rt;

/* ---- Utility ---- */
double platform_now_sec(void);
u64    platform_now_ns(void);
void   platform_emit_status(const char *line);
void   platform_key_mask_set(u32 mask[4], int k);
void   platform_key_mask_clear(u32 mask[4], int k);
int    platform_key_mask_get(const u32 mask[4], int k);
int    platform_keyname_to_keycode(const char *name);
int    platform_levenshtein(const char *a, const char *b);
const char *platform_suggest(const char *got, const char *const *candidates, int count);

/* ---- jit_host.c (OS-agnostic JIT, bounds, FcSchema, clang, VM arenas) ---- */
void  jit_settings_commit(void);
void  jit_settings_restore(const AppSettingsSnapshot *settings);
void  jit_host_init_arenas(void);
void  jit_host_shutdown_arenas(void);
void  jit_host_swap_arena(void);
void  jit_host_init_host_api(void);
/* ---- audio.c ---- */
int   audio_init(void);
void  audio_shutdown(void);
i32   host_audio_push(const f32 *samples, i32 frames, i32 channels);
i32   host_audio_tone(f32 freq_hz, i32 duration_ms, f32 volume);
i32   host_audio_stats(AudioStats *out);
int   audio_dump_wav(const char *path);
char *jit_read_schema(const char *path);
int   jit_migrate_state(const FcSchema *old_schema, const void *old_state,
                        const FcSchema *new_schema, void *new_state, u64 new_size,
                        double *out_ms);
int   jit_schema_pack_alloc(const FcSchema *schema, const void *state, usize state_bytes,
                            usize max_bytes, u8 **out_blob, usize *out_len);
int   jit_schema_unpack(const FcSchema *schema, const void *blob, usize blob_len,
                        void *out_state, usize out_bytes, int require_nonempty_struct);
void  jit_start_bg_clang(int gen);
void  jit_populate_compile_error(int failed_gen, int kept_gen, const char *err_text);
void  jit_load_source_snippet(CrashOverlay *ov, const char *file, int target_line);
typedef void (*ModuleBoundRegFn)(void *p, usize size);

/* Snapshot of every HostAPI and sub-API/view pointer registered with -b bounds checks. */
typedef struct HostApiBoundsSnap {
    const HostAPI *host;
    const void *project;
    const void *project_view;
    const void *recorder;
    const void *recorder_status;
    const void *control;
    const void *control_view;
    const void *media;
    const void *media_view;
    const void *updater;
    const void *updater_view;
    const void *server_view;
} HostApiBoundsSnap;

HostApiBoundsSnap host_api_bounds_snap(const HostAPI *host);
b32   host_api_bounds_snap_eq(const HostApiBoundsSnap *a, const HostApiBoundsSnap *b);
void  host_api_register_bounds(const HostAPI *host, ModuleBoundRegFn reg);

/* Shared dynamic-module lifetime owned by both primary Guest app and aux plugins. */
typedef struct LoadedModule {
    void *handle;
    int   fd;
    int   bounds;
    unsigned capabilities;
    uptr  mod_load;
    uptr  mod_lo;
    uptr  mod_hi;
    ModuleBoundRegFn bound_reg;
    void *state;
    usize state_size;
    char    *schema;
    FcSchema parsed_schema;
    char     desc_name[64];
} LoadedModule;

int   loaded_module_prepare(LoadedModule *out, int fd, const char *schema,
                            const LoadedModule *prev, int require_app_size,
                            int *out_migrated, char *err, usize cap);
void  loaded_module_register_host_bounds(const LoadedModule *mod, const HostAPI *host);
void  loaded_module_release(LoadedModule *mod);

void  jit_register_bounds(void *state, u64 sz, DrawStream *ds, const HostAPI *host, Arena *arena);
int   schema_text_is_valid(const char *path, char *err, usize ecap);
int   jit_activate_module(int fd, const char *schema, int initial, char *err, usize cap);
void  jit_close_module(void);
void  jit_guest_reloaded(void);
FrameOutput jit_guest_step(const FrameInput *in, int *out_crashed);
void  jit_guest_shutdown(void);
int   module_compile_probe(const char *code, char *err, usize cap);
int   probe_install_module(int slot, int max_hits, int fd, char *err, usize cap);
void        input_prefill_frame(FrameInput *in, float dt);
void        input_commit_frame(const FrameInput *in);
void        input_append_text(FrameInput *in, const char *txt, int tlen);
enum { HOST_DROP_MAX = 64 };
void        host_push_dropped_path(const char *path);
void        host_set_drop_pos(f32 x, f32 y);
int         host_take_drop_pos(f32 *out_x, f32 *out_y);
u32         host_take_dropped_paths(char **out_paths, u32 cap);
void        host_clear_dropped_paths(void);
void        host_drag_hover_begin(const char *const *paths, u32 count, f32 x, f32 y);
void        host_drag_hover_move(f32 x, f32 y);
void        host_drag_hover_end(void);
b32         host_poll_drag_hover(b32 *out_active, b32 *out_paths_changed,
                                 f32 *out_x, f32 *out_y,
                                 const char *const **out_paths, u32 *out_count);
void        host_note_window_focus(void);
int         host_take_window_focus(void);
void        host_note_os_theme_changed(void);
b32         host_take_os_theme_changed(void);
void  jit_shutdown_all(void);
void  jit_asset_cache_clear(void);

/* ---- ui.c widget inspection (live layout queries for agents/tests) ---- */
int   fastc_ui_duplicate_count(const App *a);
void  fastc_invalidate_ui_cache(App *a);
void  fastc_ui_state_save(const App *a, UIStateSnapshot *out);
void  fastc_ui_state_restore(App *a, const UIStateSnapshot *in);
int   fastc_widget_count(const App *a);
int   fastc_widget_at(const App *a, int idx, const char **name, const char **label,
                      DrawRect *rect, DrawRect *clip, u32 *flags);
int   fastc_find_widget_center(const App *a, const char *query, int *out_x, int *out_y);

/* ---- cmd_core.c help/usage (transport-neutral) ---- */
void  ctl_write_help(OutBuf *out, const char *topic);
void  ctl_print_cli_usage(OutBuf *fp);

/* ---- cmd_core.c (transport-agnostic command execution) ---- */
int   cmd_execute_packet(const char *packet, usize len, FrameInput *in_template, OutBuf *reply);
int   cmd_execute_line(char *cmd_line, OutBuf *reply, FrameInput *in_template);

/* ---- probes (host/probes.c): read-only module probes, fired per step ---- */
#define PROBE_SLOTS 8
#define PROBE_OUT_MAX 4096
typedef struct {
    int   active;
    int   slot;
    int   max_hits;      /* 0 = unlimited */
    int   hits;
    void *entry;         /* ProbeEntryFn */
    char  last_hit[PROBE_OUT_MAX];
    u64   last_frame;
} ProbeSlot;
extern ProbeSlot g_probes[PROBE_SLOTS];
int   probe_clear(int slot);
void  probe_fire_all(const FrameInput *in, u64 frame_no);
void  probes_shutdown_all(void);

/* ---- guest.c (Host supervisor + Guest entry) ---- */
int   guest_run(int ipc_fd, int crash_fd, const char *app_dir);
int   host_supervisor_init(const char *self_exe, const char *app_dir);
int   host_supervisor_step(const FrameInput *in, FrameOutput *out, int *crashed);
int   host_supervisor_rpc(const char *packet, char *reply, usize cap);
int   host_supervisor_alive(void);
const ProjectView *host_project_view(void);
int   host_project_needs_redraw(void);
int host_timeline_seek(u64 target);
void host_timeline_resume(void);
const char *host_fixture(const char *name, int save);
int host_switch_app(const char *canonical_path);
int host_save_blob(void);
int host_resume_blob(const void *data, usize len);
int host_handoff_peek(const char *path, WindowGeometry *out_geom,
                      char *out_app_dir, usize app_dir_cap);
int host_handoff_save(const char *path, const WindowGeometry *geom);
int host_handoff_restore(const char *path);
void host_supervisor_handoff_export(const u8 **out_snap, usize *out_snap_len,
                                    const u8 **out_undo, usize *out_undo_len);
int  host_supervisor_handoff_apply(u8 *snap, usize snap_len, u8 *undo, usize undo_len);
void host_poll_binary_update(double now_sec);
void host_window_clamp(WindowGeometry *geom, int work_x, int work_y, int work_w, int work_h);
int  host_window_state_load_for(const char *app_name, WindowGeometry *out);
int  host_window_state_save_for(const char *app_name, const WindowGeometry *geom);
int  host_window_state_load(WindowGeometry *out);
int  host_window_state_save(const WindowGeometry *geom);
void launcher_init(int explicit_app, int fresh);
void launcher_started(int success);
void launcher_poll(void);
void launcher_save(void);
void launcher_refresh(void);
int launcher_visible(void);
void launcher_toggle(void);
void launcher_open_overlay(void);
int launcher_count(void);
const char *launcher_path(int index);
int launcher_recent(int index);
void launcher_select(int index);
void launcher_queue_switch(const char *path);
void launcher_queue_restart(void);
int  launcher_launch_window_idx(int index);
int  host_launch_new_window(const char *path);
const char *launcher_error(void);
const char *host_last_error_title(void);
const char *host_last_error_detail(void);
void host_set_last_error(const char *title, const char *detail);
void host_clear_last_error(void);
void host_log_event(HostLogLevel level, const char *category, const char *fmt, ...) FASTC_PRINTF(3, 4);
u32  host_event_count(void);
const HostEventEntry *host_event_at(u32 index);
u32  host_control_revision(void);
void host_control_set_preview_status(const char *path, int active, int gen, const char *err);
const char *host_control_preview_path(void);
int  host_control_preview_active(void);
int  host_control_preview_gen(void);
void host_control_fill_view(HostControlView *out);
int  host_preview_load(const char *path, int is_reload);
void host_preview_unload(void);
const unsigned char *host_previous_state(void);
int host_committed_view(const char **schema, const void **state, usize *bytes, u64 *tick, int *gen);
int   host_supervisor_kill_guest(int grace_ms);
void  host_supervisor_shutdown(void);
void  host_supervisor_note_frame(const FrameInput *in);
int   host_supervisor_respawn_with_replay(void);
void  crash_report_write_bounds_ex(const char *file, int line, const char *func, const char *msg,
                                   u64 fault_addr, u64 access_size,
                                   u64 region_lo, u64 region_hi,
                                   const CrashFrame *frames, int frame_count);
void  host_format_fault_report(OutBuf *out, const char *header_line);
void  host_fill_overlay_from_report(const CrashReport *cr, int status, const char *runner_schema);
void  guest_install_crash_handlers(void);

/* ---- host/stdio_transport.c (default stdio + live Unix control socket) ---- */
int   mcp_stdio_init(int direct);
int   mcp_stdio_fd(void);
void  mcp_stdio_poll(FrameInput *in_template);
void  mcp_stdio_shutdown(void);
int   fastc_ctl_client_main(int argc, char **argv);
void  host_publish_status_snapshot(void);

/* ---- host/ui.c (Internal host-only helpers) ---- */
void  ui_forward_tooltip(App *a, const char *text);
void  ui_forward_tooltip_themed(App *a, const char *text, i32 theme_id);

/* ---- backend_x11_gl.c (Window, GL, Fonts, Textures, Input, Screenshots, Headless) ---- */
int   backend_init(int headless, int win_w, int win_h);
void  backend_shutdown(void);
int   backend_get_window_geometry(WindowGeometry *out);
int   backend_event_fd(void);
i32   backend_wake_fd(void);
void  backend_wake(void);
void  backend_set_live_repaint(void (*fn)(void *ctx), void *ctx);
int   backend_has_vsync(void);
int   backend_is_minimized(void);
void  backend_pump_events(void);
void  backend_set_cursor(i32 cursor);
void  backend_set_window_title(const char *title);
void  backend_set_window_icon(const u32 *argb, i32 w, i32 h);
void  backend_present(const DrawStream *ds, const FrameOutput *out, Vec2 mp, int win_w, int win_h);
int   backend_save_screenshot(const char *path, int win_w, int win_h);
float backend_measure_text(i32 font_tag, float font_px, const char *text, i32 len);
void  backend_set_clipboard(const char *text);
typedef const u8 *(*BackendImageFn)(u32 image_id, i32 *out_w, i32 *out_h, i32 *out_stride);
void  backend_set_image_provider(BackendImageFn fn);

#endif /* HOST_INTERNAL_H */
