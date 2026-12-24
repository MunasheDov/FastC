/*
 * export/main.c - Standalone export runtime ("platform_min").
 *
 * Links an app's app.c DIRECTLY (no libtcc, no guest IPC, no MCP/UDP/agent code):
 * guest_adapter.c bridges setup/draw to the runtime entry points in-process.
 * Reuses the X11/GL backend + HostAPI services (measure/clipboard/rng/
 * scoped saves) with a minimal frame loop. Build with:
 *   make export APP=tetris        ->  bin/<app>
 * Windows uses the D3D11 backend. WASM uses export/wasm_main.c.
 */

#include <math.h>

#include "app_meta.h"
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#endif
#include "os.h"
#include "instance.h"
#include "fc_icon.h"

/* Backend + prefill share PlatformRuntime (host/host_internal.h). */
PlatformRuntime g_rt;

extern int   backend_init(int headless, int win_w, int win_h);
extern void  backend_shutdown(void);
extern void  backend_pump_events(void);
extern int   backend_event_fd(void);
extern void  backend_wake(void);
extern void  backend_set_live_repaint(void (*fn)(void *ctx), void *ctx);
extern void  backend_wait_events(int timeout_ms);
extern int   backend_has_vsync(void);
extern void  backend_sync_window(const FrameOutput *out);
extern void  backend_present(const DrawStream *ds, const FrameOutput *out, Vec2 mp, int win_w, int win_h);
extern float backend_measure_text(i32 font_tag, float font_px, const char *text, i32 len);
extern void  backend_set_clipboard(const char *text);
extern void  backend_activate_window(void);

typedef struct {
    b32    active;
    u32    scan_base;
    u32    count;
    char  *paths[INSTANCE_MAX_PATHS];
} ForwardPending;

static void forwarded_pending_clear(ForwardPending *pending) {
    if (!pending) return;
    for (u32 i = 0; i < pending->count; ++i) {
        os_mem_free(pending->paths[i]);
        pending->paths[i] = NULL;
    }
    pending->count = 0;
    pending->active = 0;
}

static b32 forwarded_pending_set(ForwardPending *pending, const InstanceRequest *req, u32 scan_base) {
    if (!pending || !req) return 0;
    forwarded_pending_clear(pending);
    if (req->path_count > (u32)INSTANCE_MAX_PATHS) return 0;
    for (u32 i = 0; i < req->path_count; ++i) {
        usize len = (usize)cstr_len(req->paths[i]);
        char *copy = (char *)os_mem_alloc(len + 1);
        if (!copy) {
            forwarded_pending_clear(pending);
            return 0;
        }
        MemoryCopy(copy, req->paths[i], len + 1);
        pending->paths[pending->count++] = copy;
    }
    pending->scan_base = scan_base;
    pending->active = pending->count > 0;
    return 1;
}

static const void *export_asset_get(const char *name, usize *out_len) {
    if (out_len) *out_len = 0;
    if (!name) return NULL;
    if (cstr_eq(name, "mp_i18n.fcbin") && g_fastc_app_meta.i18n_blob) {
        if (out_len) *out_len = g_fastc_app_meta.i18n_blob_len;
        return g_fastc_app_meta.i18n_blob;
    }
    return NULL;
}

#ifndef _WIN32
static void export_mpris_play_pause(void *ctx) {
    (void)ctx;
    const MediaAPI *m = g_fastc_app_meta.media_api ? g_fastc_app_meta.media_api() : NULL;
    if (m && m->view && m->set_paused) {
        m->set_paused(!m->view->paused);
        g_rt.force_redraw = 1;
    }
}

static void export_mpris_play(void *ctx) {
    (void)ctx;
    const MediaAPI *m = g_fastc_app_meta.media_api ? g_fastc_app_meta.media_api() : NULL;
    if (m && m->set_paused) {
        m->set_paused(0);
        g_rt.force_redraw = 1;
    }
}

static void export_mpris_pause(void *ctx) {
    (void)ctx;
    const MediaAPI *m = g_fastc_app_meta.media_api ? g_fastc_app_meta.media_api() : NULL;
    if (m && m->set_paused) {
        m->set_paused(1);
        g_rt.force_redraw = 1;
    }
}

static void export_mpris_stop(void *ctx) {
    (void)ctx;
    const MediaAPI *m = g_fastc_app_meta.media_api ? g_fastc_app_meta.media_api() : NULL;
    if (m && m->stop) {
        m->stop();
        g_rt.force_redraw = 1;
    }
}

static void export_mpris_next(void *ctx) {
    (void)ctx;
    const MediaAPI *m = g_fastc_app_meta.media_api ? g_fastc_app_meta.media_api() : NULL;
    if (m && m->to_end) {
        m->to_end();
        g_rt.force_redraw = 1;
    }
}

static void export_mpris_prev(void *ctx) {
    (void)ctx;
    const MediaAPI *m = g_fastc_app_meta.media_api ? g_fastc_app_meta.media_api() : NULL;
    if (m && m->to_start) {
        m->to_start();
        g_rt.force_redraw = 1;
    }
}

static void export_mpris_push_state(void) {
    if (!g_fastc_app_meta.media_api || !g_fastc_app_meta.mpris_update) return;
    const MediaAPI *m = g_fastc_app_meta.media_api();
    if (!m || !m->view) return;
    const MediaView *v = m->view;
    MprisState ms;
    MemoryZero(&ms, sizeof(ms));
    ms.has_track = v->has_track;
    ms.playing = v->playing;
    ms.paused = v->paused;
    ms.can_nav = (v->playlist_count > 1 || v->filtered_tracks > 1) ? 1 : 0;
    ms.track_hash = v->track_hash;
    ms.duration_sec = (f64)v->duration_sec;
    ms.position_sec = (f64)v->position_sec;
    ms.title = v->track_name;
    ms.artist = "";
    g_fastc_app_meta.mpris_update(&ms);
}
#endif

extern u32 app_api_version(void);
extern u64 app_state_size(void);
extern void app_init(void *state, DrawStream *ds, const HostAPI *host);
extern FrameOutput app_step(void *state, Arena *arena, DrawStream *ds, FrameInput in);
extern void app_shutdown(void *state);

static volatile i32 g_running = 1;
static const char *g_app_dir = "apps/demo";
static const char *g_export_app_name = "fastc-app";

static void export_pre_restart(void) {
    if (g_rt.headless) return;
    WindowGeometry geom;
    MemoryZero(&geom, sizeof(geom));
    if (backend_get_window_geometry(&geom)) {
        host_window_state_save_for(g_export_app_name, &geom);
    }
}

typedef struct {
    void       *state;
    Arena      *arena;
    u8         *arena_mem;
    DrawStream *ds;
    double      last_sec;
} ExportLiveRepaintCtx;

static double now_sec(void);

static void export_live_repaint(void *vctx) {
    ExportLiveRepaintCtx *ctx = (ExportLiveRepaintCtx *)vctx;
    if (!g_rt.running || !g_running) return;
    if (!ctx || !ctx->state || !ctx->arena || !ctx->arena_mem || !ctx->ds) return;
    double now = now_sec();
    if (ctx->last_sec > 0.0 && (now - ctx->last_sec) < 0.008) return;
    float dt = (ctx->last_sec > 0.0) ? (float)(now - ctx->last_sec) : 0.016f;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.1f) dt = 0.1f;
    ctx->last_sec = now;
    FrameInput in;
    MemoryZero(&in, sizeof(in));
    input_prefill_frame(&in, dt);
    *ctx->arena = arena_from_buffer(ctx->arena_mem, FRAME_ARENA_SIZE);
    FrameOutput out = app_step(ctx->state, ctx->arena, ctx->ds, in);
    if (out.did_draw) {
        Vec2 mp;
        mp.x = in.mouse_x;
        mp.y = in.mouse_y;
        backend_present(ctx->ds, &out, mp, g_rt.win_w, g_rt.win_h);
    }
    input_commit_frame(&in);
}

static double now_sec(void) {
    return (double)os_now_ns() * 1e-9;
}
static u64 now_ns(void) {
    return os_now_ns();
}
double platform_now_sec(void) { return now_sec(); }
u64 platform_now_ns(void) { return now_ns(); }

#ifdef _WIN32
static int win32_utf8_argv(int *out_argc, char ***out_argv) {
    int wargc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (!wargv || wargc <= 0) {
        if (wargv) LocalFree(wargv);
        return 0;
    }
    char **uargv = (char **)os_mem_calloc((usize)wargc + 1, sizeof(char *));
    if (!uargv) {
        LocalFree(wargv);
        return 0;
    }
    for (int i = 0; i < wargc; i++) {
        int need = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, NULL, 0, NULL, NULL);
        if (need <= 0) {
            for (int j = 0; j < i; j++) os_mem_free(uargv[j]);
            os_mem_free(uargv);
            LocalFree(wargv);
            return 0;
        }
        char *arg = (char *)os_mem_alloc((usize)need);
        if (!arg || WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, arg, need, NULL, NULL) <= 0) {
            os_mem_free(arg);
            for (int j = 0; j < i; j++) os_mem_free(uargv[j]);
            os_mem_free(uargv);
            LocalFree(wargv);
            return 0;
        }
        uargv[i] = arg;
    }
    LocalFree(wargv);
    *out_argc = wargc;
    *out_argv = uargv;
    return 1;
}

static void win32_free_utf8_argv(int argc, char **argv) {
    if (!argv) return;
    for (int i = 0; i < argc; i++) os_mem_free(argv[i]);
    os_mem_free(argv);
}
#endif

int main(int argc, char **argv) {
#ifdef _WIN32
    int utf8_argc = 0;
    char **utf8_argv = NULL;
    int owns_argv = win32_utf8_argv(&utf8_argc, &utf8_argv);
    if (owns_argv) {
        argc = utf8_argc;
        argv = utf8_argv;
    }
#endif
    int exit_code = 0;
    u8 *arena_mem = NULL;
#ifndef _WIN32
    usize arena_total = 0;
#endif
    void *state = NULL;
    DrawStream *ds = NULL;
    int backend_ready = 0;
    const FastCAppMeta *meta = &g_fastc_app_meta;
    const char *app_name = (meta->app_name && meta->app_name[0]) ? meta->app_name : "fastc-app";
    g_export_app_name = app_name;
    const char *app_version = (meta->app_version && meta->app_version[0]) ? meta->app_version : "0.1.0";
    int media_ready = 0;
#ifndef _WIN32
    int mpris_ready = 0;
#endif
    int updater_ready = 0;
    int app_ready = 0;
    OsInstanceServer *instance_srv = NULL;
    u8 *instance_buf = NULL;
    ForwardPending forwarded_pending;
    MemoryZero(&forwarded_pending, sizeof(forwarded_pending));

    int headless = 0, win_w = 1280, win_h = 800, max_frames = 0, explicit_size = 0;
    int opt_new_instance = 0, opt_force_instance = 0;
    int stdio_mode = 0, no_ctl = 0;
    int treemap_ready = 0;
    const TreemapServices *tms = NULL;
    i64 updated_from_pid = -1;
    const char *media_dir_arg = NULL;
    const char *root_arg = NULL;
    const char *ctl_socket_arg = NULL;
    char **startup_paths = (char **)os_mem_calloc((usize)(argc > 0 ? argc : 1), sizeof(char *));
    u32 startup_path_count = 0u;
    int end_opts = 0;
    u64 start_ns = now_ns();
    for (int i = 1; i < argc; i++) {
        if (!end_opts && cstr_eq(argv[i], "--")) {
            end_opts = 1;
        } else if (!end_opts && cstr_eq(argv[i], "--app") && i + 1 < argc) {
            g_app_dir = argv[++i];
        } else if (!end_opts && cstr_eq(argv[i], "--dir") && i + 1 < argc) {
            media_dir_arg = argv[++i];
        } else if (!end_opts && cstr_eq(argv[i], "--root") && i + 1 < argc) {
            root_arg = argv[++i];
        } else if (!end_opts && cstr_eq(argv[i], "--ctl-socket") && i + 1 < argc) {
            ctl_socket_arg = argv[++i];
        } else if (!end_opts && cstr_eq(argv[i], "--no-ctl")) {
            no_ctl = 1;
        } else if (!end_opts && cstr_eq(argv[i], "--stdio")) {
            stdio_mode = 1;
        } else if (!end_opts && cstr_eq(argv[i], "--frames") && i + 1 < argc) {
            max_frames = (int)cstr_parse_i64_prefix(argv[++i], NULL);
        } else if (!end_opts && cstr_eq(argv[i], "--headless")) {
            headless = 1;
        } else if (!end_opts && cstr_eq(argv[i], "--new-instance")) {
            opt_new_instance = 1;
        } else if (!end_opts && cstr_eq(argv[i], "--single-instance")) {
            opt_force_instance = 1;
        } else if (!end_opts && cstr_eq(argv[i], "--updated-from-pid") && i + 1 < argc) {
            updated_from_pid = cstr_parse_i64_prefix(argv[++i], NULL);
        } else if (!end_opts && cstr_eq(argv[i], "--size") && i + 1 < argc) {
            const char *s = argv[++i];
            const char *ex = NULL, *ey = NULL;
            i64 pw = cstr_parse_i64_prefix(s, &ex);
            i64 ph = (ex && ex > s && (*ex == 'x' || *ex == 'X')) ? cstr_parse_i64_prefix(ex + 1, &ey) : 0;
            if (ey && ey > ex + 1 && *ey == '\0') {
                win_w = (int)pw;
                win_h = (int)ph;
                explicit_size = 1;
            }
        } else if (!end_opts && (cstr_eq(argv[i], "--version") || cstr_eq(argv[i], "-V"))) {
            os_stdout_fmt("%s %s\n", app_name, app_version);
            goto cleanup;
        } else if (!end_opts && (cstr_eq(argv[i], "--help") || cstr_eq(argv[i], "--usage"))) {
            os_stdout_fmt("usage: %s [--dir <dir>] [--root <dir>] [--size WxH] [--headless] [--stdio] [--frames N] [--new-instance] [--no-ctl] [--ctl-socket <path>] [--version] [--] [path ...]\n"
                          "       %s ctl [--json] <command...>\n"
                          "       %s query --root <dir> [--wait ms] [--json] <command...>\n",
                          argv[0], argv[0], argv[0]);
            goto cleanup;
        } else if (startup_paths && (end_opts || argv[i][0] != '-') &&
                   argv[i][0] != '\0' && startup_path_count < (u32)argc) {
            startup_paths[startup_path_count++] = argv[i];
        }
    }

    if (meta->has_treemap && meta->treemap_cli) {
        int cli_rc = meta->treemap_cli(argc, argv);
        if (cli_rc >= 0) {
            exit_code = cli_rc;
            goto cleanup;
        }
    }

    if (app_api_version() != PLATFORM_PLUGIN_API_VERSION) {
        os_stderr_fmt("ERR standalone api_version mismatch\n");
        exit_code = 1;
        goto cleanup;
    }

    if (updated_from_pid > 0 && meta->updater_boot_begin) {
        meta->updater_boot_begin(app_name, app_version, argc, argv);
    }

    if ((!headless || opt_force_instance) && !opt_new_instance && app_name[0]) {
        u32 forward_count = startup_path_count;
        if (forward_count > (u32)INSTANCE_MAX_PATHS) forward_count = (u32)INSTANCE_MAX_PATHS;
        const char *forward_dir = media_dir_arg;
        usize inst_len = 0;
        for (;;) {
            inst_len = instance_encode(NULL, 0, forward_dir,
                                       (const char *const *)startup_paths, forward_count);
            if (inst_len > 0) break;
            if (forward_count == 0u) break;
            forward_count--;
        }
        if (inst_len == 0 && forward_dir) {
            forward_dir = NULL;
            inst_len = instance_encode(NULL, 0, NULL,
                                       (const char *const *)startup_paths, 0u);
        }
        if (inst_len > 0 && inst_len <= (usize)OS_INSTANCE_MSG_MAX) {
            instance_buf = (u8 *)os_mem_alloc(inst_len);
            if (instance_buf &&
                instance_encode(instance_buf, inst_len, forward_dir,
                                (const char *const *)startup_paths, forward_count) == inst_len) {
                char inst_err[128];
                int inst_res = os_instance_try_forward_or_claim(app_name, instance_buf, inst_len,
                                                                &instance_srv, inst_err, sizeof(inst_err));
                os_mem_free(instance_buf);
                instance_buf = NULL;
                if (inst_res == OS_INSTANCE_FORWARDED) {
                    exit_code = 0;
                    goto cleanup;
                }
                if (inst_res != OS_INSTANCE_OWNER) instance_srv = NULL;
            }
        }
    }

    if (updated_from_pid <= 0 && meta->updater_boot_begin) {
        meta->updater_boot_begin(app_name, app_version, argc, argv);
    }

    /* Initialize Host runtime state BEFORE backend_init (backend updates g_rt.win_w/h & win_geom). */
    MemoryZero(&g_rt, sizeof(g_rt));
    g_rt.headless = headless;
    g_rt.win_w = win_w;
    g_rt.win_h = win_h;
    g_rt.start_time_ns = start_ns;
    g_rt.running = 1;
    {
        const char *display_title = (meta->mpris_identity && meta->mpris_identity[0])
            ? meta->mpris_identity : app_name;
        s8_copy_z(s8_from_cstr(display_title), g_rt.guest.app_title, sizeof(g_rt.guest.app_title));
    }
    cstr_fmt(g_rt.app_dir, sizeof(g_rt.app_dir), "%s", g_app_dir);
    cstr_fmt(g_rt.app_c_path, sizeof(g_rt.app_c_path), "%s/app.c", g_app_dir);
    cstr_fmt(g_rt.app_state_path, sizeof(g_rt.app_state_path), "%s/app_state.h", g_app_dir);

    g_rt.sup.win_geom.w = win_w;
    g_rt.sup.win_geom.h = win_h;
    if (explicit_size) g_rt.sup.win_geometry_restored = 1;
    if (!headless) {
        WindowGeometry saved_geom;
        if (host_window_state_load_for(app_name, &saved_geom)) {
            if (explicit_size) {
                saved_geom.w = win_w;
                saved_geom.h = win_h;
                saved_geom.maximized = 0;
            }
            g_rt.sup.win_geom = saved_geom;
            win_w = saved_geom.w;
            win_h = saved_geom.h;
            g_rt.win_w = saved_geom.w;
            g_rt.win_h = saved_geom.h;
            g_rt.sup.win_geometry_restored = 1;
        }
    }

    if (!backend_init(headless, win_w, win_h)) {
        exit_code = 1;
        goto cleanup;
    }
    backend_ready = 1;
    FcIcon export_icon;
    if (fc_icon_decode(meta->icon_blob, meta->icon_blob_len, &export_icon)) {
        backend_set_window_icon(export_icon.argb, export_icon.w, export_icon.h);
    }

    HostAPI host;
    MemoryZero(&host, sizeof(host));
    host.api_version = PLATFORM_PLUGIN_API_VERSION;
    host.struct_size = (u32)sizeof(HostAPI);
    host.measure_text = backend_measure_text;
    host.set_clipboard = backend_set_clipboard;
    host.audio_push = host_audio_push;
    host.audio_tone = host_audio_tone;
    host.audio_stats = host_audio_stats;
    host.asset_get = export_asset_get;
    if (meta->has_treemap && meta->treemap_init) {
        meta->treemap_init(app_name, headless, stdio_mode, no_ctl ? 0 : 1, ctl_socket_arg);
        treemap_ready = 1;
        tms = meta->treemap_api ? meta->treemap_api() : NULL;
        host.treemap = tms;
        if (tms) {
            const char *root = root_arg ? root_arg : (startup_path_count > 0u ? startup_paths[0] : NULL);
            if (root && tms->set_root) tms->set_root(root);
            if (tms->preview) backend_set_image_provider(tms->preview->image_pixels);
        }
    }
    if (meta->media_init && meta->media_api) {
        meta->media_init(headless);
        media_ready = 1;
        if (!headless && meta->media_set_wake_fn) meta->media_set_wake_fn(backend_wake);
        host.media = meta->media_api();
#ifndef _WIN32
        if (!headless && meta->mpris_init) {
            MprisCallbacks mcb;
            MemoryZero(&mcb, sizeof(mcb));
            mcb.on_play_pause = export_mpris_play_pause;
            mcb.on_play = export_mpris_play;
            mcb.on_pause = export_mpris_pause;
            mcb.on_stop = export_mpris_stop;
            mcb.on_next = export_mpris_next;
            mcb.on_prev = export_mpris_prev;
            const char *mpris_name = (meta->mpris_identity && meta->mpris_identity[0]) ? meta->mpris_identity : app_name;
            mpris_ready = meta->mpris_init(mpris_name, &mcb) ? 1 : 0;
        }
#endif
    }
    if (meta->updater_init && meta->updater_api) {
        UpdaterConfig ucfg;
        MemoryZero(&ucfg, sizeof(ucfg));
        ucfg.app_name = app_name;
        ucfg.current_version = app_version;
        ucfg.default_feed_url = meta->update_url ? meta->update_url : "";
        ucfg.fallback_feed_url = meta->update_fallback_url ? meta->update_fallback_url : "";
        ucfg.access_token = meta->update_token ? meta->update_token : "";
        ucfg.pubkey1_hex = meta->update_pubkey ? meta->update_pubkey : "";
        ucfg.pubkey2_hex = meta->update_pubkey2 ? meta->update_pubkey2 : "";
        ucfg.argc = argc;
        ucfg.argv = argv;
        if (meta->updater_init(&ucfg)) {
            updater_ready = 1;
            if (!headless && meta->updater_set_wake_fn) meta->updater_set_wake_fn(backend_wake);
            if (!headless && meta->updater_set_pre_restart_fn) meta->updater_set_pre_restart_fn(export_pre_restart);
            host.updater = meta->updater_api();
        }
    }

    u64 state_sz = app_state_size();
    state = os_mem_calloc(1, (usize)state_sz);
    if (!state) {
        exit_code = 1;
        goto cleanup;
    }

    ds = &g_rt.draw_stream;
    draw_stream_init(ds);
    Arena *arena = &g_rt.guest.frame_arena;
#ifdef _WIN32
    arena_mem = (u8 *)os_mem_alloc(FRAME_ARENA_SIZE);
#else
    usize arena_aligned = 0;
    arena_mem = (u8 *)os_vm_alloc_guarded(FRAME_ARENA_SIZE, &arena_aligned, &arena_total);
#endif
    if (!arena_mem) {
        os_stderr_fmt("ERR standalone frame arena allocation failed\n");
        exit_code = 1;
        goto cleanup;
    }
    *arena = arena_from_buffer(arena_mem, FRAME_ARENA_SIZE);

    os_install_quit_signals(&g_running);

    const MediaAPI *startup_media_api = (media_ready && meta->media_api) ? meta->media_api() : NULL;
    const MediaView *startup_media_view = (startup_media_api && startup_media_api->view) ? startup_media_api->view : NULL;
    u32 startup_scan_base = startup_media_view ? startup_media_view->scan_revision : 0u;
    int startup_paths_pending = (startup_path_count > 0u && meta->media_handle_file_args) ? 1 : 0;

    app_init(state, ds, &host);
    app_ready = 1;
    ExportLiveRepaintCtx live_ctx;
    live_ctx.state = state;
    live_ctx.arena = arena;
    live_ctx.arena_mem = arena_mem;
    live_ctx.ds = ds;
    live_ctx.last_sec = 0.0;
    if (!headless) backend_set_live_repaint(export_live_repaint, &live_ctx);
    if (media_dir_arg && meta->media_set_dir) {
        if (startup_media_view) startup_scan_base = startup_media_view->scan_revision;
        meta->media_set_dir(media_dir_arg);
    }
    if (instance_srv) {
        instance_buf = (u8 *)os_mem_alloc(OS_INSTANCE_MSG_MAX);
        if (!instance_buf) {
            os_instance_server_close(instance_srv);
            instance_srv = NULL;
        }
    }

    double prev_t = now_sec();
    int frames_run = 0;
    int want_redraw = 1;
    int settle_frames = 0;
    int was_minimized = 0;

    while (g_running && !(meta->has_treemap && meta->treemap_quit_requested && meta->treemap_quit_requested())) {
        double t0 = now_sec();
        float dt = (float)(t0 - prev_t);
        if (dt > 0.1f) dt = 0.1f;
        if (dt < 0.0f) dt = 0.0f;
        prev_t = t0;

        backend_pump_events();
        if (!g_rt.running) break; /* Window manager requested close. */
        if (host_take_os_theme_changed()) {
            if (meta->media_sync_os_theme) meta->media_sync_os_theme();
            g_rt.force_redraw = 1;
        }
        {
            b32 dh_active = 0, dh_paths_changed = 0;
            f32 dh_x = 0.0f, dh_y = 0.0f;
            const char *const *dh_paths = NULL;
            u32 dh_count = 0u;
            if (host_poll_drag_hover(&dh_active, &dh_paths_changed, &dh_x, &dh_y, &dh_paths, &dh_count)) {
                if (dh_active) {
                    if (meta->media_drag_hover_update) {
                        meta->media_drag_hover_update(dh_paths_changed ? dh_paths : NULL,
                                                      dh_paths_changed ? dh_count : 0u,
                                                      dh_paths_changed, dh_x, dh_y);
                    }
                } else {
                    if (meta->media_drag_hover_clear) meta->media_drag_hover_clear();
                }
            }
        }
        {
            char *drops[HOST_DROP_MAX];
            u32 ndrops = host_take_dropped_paths(drops, HOST_DROP_MAX);
            if (ndrops > 0) {
                f32 dx = 0.0f, dy = 0.0f;
                int has_pos = host_take_drop_pos(&dx, &dy);
                if (meta->media_drag_hover_clear) meta->media_drag_hover_clear();
                if (meta->media_handle_dropped_paths) {
                    meta->media_handle_dropped_paths((const char *const *)drops, ndrops, has_pos, dx, dy);
                }
                if (tms && tms->set_root && ndrops > 0) {
                    tms->set_root(drops[0]);
                    g_rt.force_redraw = 1;
                }
                for (u32 di = 0; di < ndrops; ++di) os_mem_free(drops[di]);
            }
        }
        if (instance_srv && instance_buf) {
            for (u32 ipoll = 0; ipoll < 4u; ++ipoll) {
                isize got = os_instance_server_poll(instance_srv, instance_buf, OS_INSTANCE_MSG_MAX);
                if (got <= 0) break;
                InstanceRequest req;
                if (!instance_decode((const char *)instance_buf, (usize)got, &req)) continue;
                if (!headless) backend_activate_window();
                g_rt.force_redraw = 1;
                b32 dir_changed = 0;
                if (req.dir[0] && meta->media_set_dir && startup_media_view &&
                    !cstr_eq(startup_media_view->music_dir, req.dir)) {
                    u32 scan_base = startup_media_view->scan_revision;
                    forwarded_pending_clear(&forwarded_pending);
                    meta->media_set_dir(req.dir);
                    dir_changed = 1;
                    if (req.path_count > 0u) forwarded_pending_set(&forwarded_pending, &req, scan_base);
                }
                if (!dir_changed && req.path_count > 0u && meta->media_handle_file_args) {
                    if (meta->media_handle_file_args((const char *const *)req.paths, req.path_count)) {
                        g_rt.force_redraw = 1;
                    }
                }
                if (req.path_count > 0u && tms && tms->set_root) {
                    if (tms->set_root(req.paths[0])) g_rt.force_redraw = 1;
                }
            }
        }
        if (forwarded_pending.active && meta->media_handle_file_args) {
            const MediaView *mv = startup_media_view;
            if (!mv || mv->scan_revision != forwarded_pending.scan_base || mv->music_dir[0] == '\0') {
                if (meta->media_handle_file_args((const char *const *)forwarded_pending.paths,
                                                 forwarded_pending.count)) {
                    g_rt.force_redraw = 1;
                }
                forwarded_pending_clear(&forwarded_pending);
            }
        }
        if (startup_paths_pending && meta->media_handle_file_args) {
            const MediaView *mv = startup_media_view;
            if (!mv || mv->scan_revision != startup_scan_base || mv->music_dir[0] == '\0') {
                if (meta->media_handle_file_args((const char *const *)startup_paths, startup_path_count)) {
                    g_rt.force_redraw = 1;
                }
                startup_paths_pending = 0;
            }
        }

        FrameInput in;
        MemoryZero(&in, sizeof(in));
        input_prefill_frame(&in, dt);
        int minimized = (!headless && backend_is_minimized()) ? 1 : 0;
        if (was_minimized && !minimized) g_rt.force_redraw = 1;
        was_minimized = minimized;
        if (meta->media_poll_presence) {
            meta->media_poll_presence(minimized, host_take_window_focus());
        }
#ifndef _WIN32
        if (mpris_ready && meta->mpris_poll) {
            meta->mpris_poll();
            export_mpris_push_state();
        }
#endif
        int media_dirty = minimized
            ? ((meta->media_needs_minimized_sync && meta->media_needs_minimized_sync()) ? 1 : 0)
            : (((meta->media_needs_redraw && meta->media_needs_redraw()) ||
                (meta->updater_needs_redraw && meta->updater_needs_redraw())) ? 1 : 0);
        if (meta->has_treemap && meta->treemap_needs_redraw && meta->treemap_needs_redraw()) {
            g_rt.force_redraw = 1;
        }
        if (tms && tms->control_pending && tms->control_pending()) {
            g_rt.force_redraw = 1;
        }
        int should_step = (!minimized && (frames_run == 0 || max_frames > 0 || want_redraw ||
                                          settle_frames > 0 || in.has_events || g_rt.force_redraw || media_dirty))
                       || (minimized && (in.has_events || media_dirty));
        g_rt.force_redraw = 0;

        int did_present = 0;
        if (should_step) {
            *arena = arena_from_buffer(arena_mem, FRAME_ARENA_SIZE);
            FrameOutput out = app_step(state, arena, ds, in);
            want_redraw = (!minimized && out.want_continuous_redraw) ? 1 : 0;
            if (want_redraw) settle_frames = 0;
            else if (in.has_events && !headless && !minimized) settle_frames = 1;
            else if (settle_frames > 0) settle_frames--;

            if (minimized) {
                backend_sync_window(&out);
            } else if (out.did_draw) {
                Vec2 mp;
                mp.x = in.mouse_x;
                mp.y = in.mouse_y;
                backend_present(ds, &out, mp, g_rt.win_w, g_rt.win_h);
                did_present = 1;
            } else if (frames_run == 0 && !headless) {
                backend_activate_window();
            }
            input_commit_frame(&in);
            frames_run++;
            if (frames_run == 1 && meta->updater_boot_confirm) meta->updater_boot_confirm();
            if (max_frames > 0 && frames_run >= max_frames) break;
        }

        if (!headless && g_rt.sup.win_geom_dirty &&
            (t0 - g_rt.sup.win_geom_dirty_sec) >= 1.5) {
            host_window_state_save_for(app_name, &g_rt.sup.win_geom);
            g_rt.sup.win_geom_dirty = 0;
        }

        if (!minimized && ((meta->media_needs_redraw && meta->media_needs_redraw()) ||
                           (meta->updater_needs_redraw && meta->updater_needs_redraw()))) g_rt.force_redraw = 1;
        int active_loop = !minimized && (want_redraw || settle_frames > 0 || g_rt.force_redraw || max_frames > 0);
        int vsync_paced = did_present && backend_has_vsync();
        double elapsed = now_sec() - t0;
        if (!active_loop) {
            /* Sleep cleanly at ~0% CPU (120ms poll cap so ~6Hz scrubber updates wake promptly). */
            backend_wait_events(minimized ? 250 : 120);
        } else if (!vsync_paced && elapsed < 0.016) {
            int wait_ms = (int)((0.016 - elapsed) * 1000.0);
            if (wait_ms > 0) backend_wait_events(wait_ms);
        }
    }

    host_clear_dropped_paths();
cleanup:
    backend_set_live_repaint(NULL, NULL);
    if (updater_ready && meta->updater_set_wake_fn) meta->updater_set_wake_fn(NULL);
    if (updater_ready && meta->updater_set_pre_restart_fn) meta->updater_set_pre_restart_fn(NULL);
    if (media_ready && meta->media_set_wake_fn) meta->media_set_wake_fn(NULL);
    forwarded_pending_clear(&forwarded_pending);
    if (instance_srv) {
        os_instance_server_close(instance_srv);
        instance_srv = NULL;
    }
    if (instance_buf) {
        os_mem_free(instance_buf);
        instance_buf = NULL;
    }
    os_mem_free(startup_paths);
    if (!headless && backend_ready) {
        WindowGeometry final_geom;
        MemoryZero(&final_geom, sizeof(final_geom));
        if (backend_get_window_geometry(&final_geom)) {
            host_window_state_save_for(app_name, &final_geom);
        }
    }
    if (app_ready) app_shutdown(state);
    if (treemap_ready && meta->treemap_shutdown) meta->treemap_shutdown();
    treemap_ready = 0;
    if (updater_ready && meta->updater_shutdown) meta->updater_shutdown();
#ifndef _WIN32
    if (mpris_ready && meta->mpris_shutdown) meta->mpris_shutdown();
#endif
    if (media_ready && meta->media_shutdown) meta->media_shutdown();
    if (backend_ready) audio_shutdown();
    if (ds) draw_stream_free(ds);
    if (arena_mem) {
#ifdef _WIN32
        os_mem_free(arena_mem);
#else
        os_vm_release(arena_mem, arena_total);
#endif
    }
    os_mem_free(state);
    if (backend_ready) backend_shutdown();
#ifdef _WIN32
    if (owns_argv) win32_free_utf8_argv(utf8_argc, utf8_argv);
#endif
    return exit_code;
}
