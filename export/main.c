/*
 * export/main.c - Standalone export runtime ("platform_min").
 *
 * Links an app's app.c DIRECTLY (no libtcc, no IPC, no MCP/UDP/agent code):
 * guest_adapter.c bridges setup/draw to the runtime entry points in-process.
 * Reuses the X11/GL backend + HostAPI services (measure/clipboard/rng/
 * scoped saves) with a minimal frame loop. Build with:
 *   make export APP=tetris        ->  bin/<app>
 * Windows/WASM: same shape (swap backend_x11_gl.c for a platform backend;
 * the seam is backend_init/present/pump/measure only).
 */

#include <math.h>

#include "host_internal.h"
#include "updater.h"
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#endif
#ifdef FASTC_HAS_APP_ICON
#include "icon_x11.h"
#endif
#include "os.h"

#ifndef FASTC_APP_NAME
#define FASTC_APP_NAME "fastc-app"
#endif
#ifndef FASTC_APP_VERSION
#define FASTC_APP_VERSION "0.1.0"
#endif
#ifndef FASTC_UPDATE_URL
#define FASTC_UPDATE_URL ""
#endif
#ifndef FASTC_UPDATE_FALLBACK_URL
#define FASTC_UPDATE_FALLBACK_URL ""
#endif
#ifndef FASTC_UPDATE_TOKEN
#define FASTC_UPDATE_TOKEN ""
#endif
#ifndef FASTC_UPDATE_PUBKEY
#define FASTC_UPDATE_PUBKEY ""
#endif
#ifndef FASTC_UPDATE_PUBKEY2
#define FASTC_UPDATE_PUBKEY2 ""
#endif

/* Backend + prefill share PlatformRuntime (host/host_internal.h). */
PlatformRuntime g_rt;

extern int   backend_init(int headless, int win_w, int win_h);
extern void  backend_shutdown(void);
extern void  backend_pump_events(void);
extern int   backend_event_fd(void);
extern void  backend_wait_events(int timeout_ms);
extern int   backend_has_vsync(void);
extern void  backend_sync_window(const FrameOutput *out);
extern void  backend_present(const DrawStream *ds, const FrameOutput *out, Vec2 mp, int win_w, int win_h);
extern float backend_measure_text(i32 font_tag, float font_px, const char *text, i32 len);
extern void  backend_set_clipboard(const char *text);

/* Optional MediaAPI service (linked only when exporting media-enabled applets). */
#ifdef _WIN32
#ifdef FASTC_EXPORT_MEDIA
extern int             media_init(int headless);
extern void            media_shutdown(void);
extern const MediaAPI *media_api(void);
extern void            media_set_dir(const char *dir_path);
extern int             media_needs_redraw(void);
extern int             media_needs_minimized_sync(void);
extern int             media_handle_dropped_paths(const char *const *paths, u32 count,
                                                  int has_pos, f32 drop_x, f32 drop_y);
extern void            media_poll_presence(int minimized, int focus_gained);
static int             (*const g_media_init)(int) = media_init;
static void            (*const g_media_shutdown)(void) = media_shutdown;
static const MediaAPI *(*const g_media_api)(void) = media_api;
static void            (*const g_media_set_dir)(const char *) = media_set_dir;
static int             (*const g_media_needs_redraw)(void) = media_needs_redraw;
static int             (*const g_media_needs_min_sync)(void) = media_needs_minimized_sync;
static int             (*const g_media_handle_drop)(const char *const *, u32, int, f32, f32) = media_handle_dropped_paths;
static void            (*const g_media_poll_presence)(int, int) = media_poll_presence;
#else
static int             (*const g_media_init)(int) = NULL;
static void            (*const g_media_shutdown)(void) = NULL;
static const MediaAPI *(*const g_media_api)(void) = NULL;
static void            (*const g_media_set_dir)(const char *) = NULL;
static int             (*const g_media_needs_redraw)(void) = NULL;
static int             (*const g_media_needs_min_sync)(void) = NULL;
static int             (*const g_media_handle_drop)(const char *const *, u32, int, f32, f32) = NULL;
static void            (*const g_media_poll_presence)(int, int) = NULL;
#endif
#define media_init                 g_media_init
#define media_shutdown             g_media_shutdown
#define media_api                  g_media_api
#define media_set_dir              g_media_set_dir
#define media_needs_redraw         g_media_needs_redraw
#define media_needs_minimized_sync g_media_needs_min_sync
#define media_handle_dropped_paths g_media_handle_drop
#define media_poll_presence        g_media_poll_presence
#else
extern int             media_init(int headless) __attribute__((weak));
extern void            media_shutdown(void) __attribute__((weak));
extern const MediaAPI *media_api(void) __attribute__((weak));
extern void            media_set_dir(const char *dir_path) __attribute__((weak));
extern int             media_needs_redraw(void) __attribute__((weak));
extern int             media_needs_minimized_sync(void) __attribute__((weak));
extern int             media_handle_dropped_paths(const char *const *paths, u32 count,
                                                  int has_pos, f32 drop_x, f32 drop_y) __attribute__((weak));
extern void            media_poll_presence(int minimized, int focus_gained) __attribute__((weak));
#endif

#if defined(FASTC_EXPORT_MEDIA) && !defined(_WIN32)
#include "mpris_linux.h"

static void export_mpris_play_pause(void *ctx) {
    (void)ctx;
    const MediaAPI *m = media_api ? media_api() : NULL;
    if (m && m->view && m->set_paused) {
        m->set_paused(!m->view->paused);
        g_rt.force_redraw = 1;
    }
}

static void export_mpris_play(void *ctx) {
    (void)ctx;
    const MediaAPI *m = media_api ? media_api() : NULL;
    if (m && m->set_paused) {
        m->set_paused(0);
        g_rt.force_redraw = 1;
    }
}

static void export_mpris_pause(void *ctx) {
    (void)ctx;
    const MediaAPI *m = media_api ? media_api() : NULL;
    if (m && m->set_paused) {
        m->set_paused(1);
        g_rt.force_redraw = 1;
    }
}

static void export_mpris_stop(void *ctx) {
    (void)ctx;
    const MediaAPI *m = media_api ? media_api() : NULL;
    if (m && m->stop) {
        m->stop();
        g_rt.force_redraw = 1;
    }
}

static void export_mpris_next(void *ctx) {
    (void)ctx;
    const MediaAPI *m = media_api ? media_api() : NULL;
    if (m && m->to_end) {
        m->to_end();
        g_rt.force_redraw = 1;
    }
}

static void export_mpris_prev(void *ctx) {
    (void)ctx;
    const MediaAPI *m = media_api ? media_api() : NULL;
    if (m && m->to_start) {
        m->to_start();
        g_rt.force_redraw = 1;
    }
}

static void export_mpris_push_state(void) {
    const MediaAPI *m = media_api ? media_api() : NULL;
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
    mpris_update(&ms);
}
#endif

/* Optional Auto-Updater service (linked when exporting updater-enabled apps). */
#ifdef _WIN32
#ifdef FASTC_EXPORT_UPDATER
static void              (*const g_upd_boot_begin)(const char *, const char *, int, char **) = updater_boot_begin;
static void              (*const g_upd_boot_confirm)(void) = updater_boot_confirm;
static b32               (*const g_upd_init)(const UpdaterConfig *) = updater_init;
static void              (*const g_upd_shutdown)(void) = updater_shutdown;
static const UpdaterAPI *(*const g_upd_api)(void) = updater_api;
static b32               (*const g_upd_needs_redraw)(void) = updater_needs_redraw;
#else
static void              (*const g_upd_boot_begin)(const char *, const char *, int, char **) = NULL;
static void              (*const g_upd_boot_confirm)(void) = NULL;
static b32               (*const g_upd_init)(const UpdaterConfig *) = NULL;
static void              (*const g_upd_shutdown)(void) = NULL;
static const UpdaterAPI *(*const g_upd_api)(void) = NULL;
static b32               (*const g_upd_needs_redraw)(void) = NULL;
#endif
#define fc_upd_boot_begin   g_upd_boot_begin
#define fc_upd_boot_confirm g_upd_boot_confirm
#define fc_upd_init         g_upd_init
#define fc_upd_shutdown     g_upd_shutdown
#define fc_upd_api          g_upd_api
#define fc_upd_needs_redraw g_upd_needs_redraw
#else
extern void              updater_boot_begin(const char *, const char *, int, char **) __attribute__((weak));
extern void              updater_boot_confirm(void) __attribute__((weak));
extern b32               updater_init(const UpdaterConfig *) __attribute__((weak));
extern void              updater_shutdown(void) __attribute__((weak));
extern const UpdaterAPI *updater_api(void) __attribute__((weak));
extern b32               updater_needs_redraw(void) __attribute__((weak));
#define fc_upd_boot_begin   updater_boot_begin
#define fc_upd_boot_confirm updater_boot_confirm
#define fc_upd_init         updater_init
#define fc_upd_shutdown     updater_shutdown
#define fc_upd_api          updater_api
#define fc_upd_needs_redraw updater_needs_redraw
#endif

extern u32 app_api_version(void);
extern u64 app_state_size(void);
extern void app_init(void *state, DrawStream *ds, const HostAPI *host);
extern FrameOutput app_step(void *state, Arena *arena, DrawStream *ds, FrameInput in);
extern void app_shutdown(void *state);

static volatile i32 g_running = 1;
static const char *g_app_dir = "apps/demo";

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
    int media_ready = 0;
#if defined(FASTC_EXPORT_MEDIA) && !defined(_WIN32)
    int mpris_ready = 0;
#endif
    int updater_ready = 0;
    int app_ready = 0;

    if (fc_upd_boot_begin) {
        fc_upd_boot_begin(FASTC_APP_NAME, FASTC_APP_VERSION, argc, argv);
    }
    int headless = 0, win_w = 1280, win_h = 800, max_frames = 0, explicit_size = 0;
    const char *media_dir_arg = NULL;
    u64 start_ns = now_ns();
    for (int i = 1; i < argc; i++) {
        if (cstr_eq(argv[i], "--app") && i + 1 < argc) g_app_dir = argv[++i];
        else if (cstr_eq(argv[i], "--dir") && i + 1 < argc) media_dir_arg = argv[++i];
        else if (cstr_eq(argv[i], "--frames") && i + 1 < argc) max_frames = (int)cstr_parse_i64_prefix(argv[++i], NULL);
        else if (cstr_eq(argv[i], "--headless")) headless = 1;
        else if (cstr_eq(argv[i], "--size") && i + 1 < argc) {
            const char *s = argv[++i];
            const char *ex = NULL, *ey = NULL;
            i64 pw = cstr_parse_i64_prefix(s, &ex);
            i64 ph = (ex && ex > s && (*ex == 'x' || *ex == 'X')) ? cstr_parse_i64_prefix(ex + 1, &ey) : 0;
            if (ey && ey > ex + 1 && *ey == '\0') {
                win_w = (int)pw;
                win_h = (int)ph;
                explicit_size = 1;
            }
        } else if (cstr_eq(argv[i], "--help") || cstr_eq(argv[i], "--usage")) {
            os_stdout_fmt("usage: %s [--dir <music_dir>] [--size WxH] [--headless] [--frames N]\n", argv[0]);
            goto cleanup;
        }
    }

    if (app_api_version() != PLATFORM_PLUGIN_API_VERSION) {
        os_stderr_fmt("ERR standalone api_version mismatch\n");
        exit_code = 1;
        goto cleanup;
    }

    /* Initialize Host runtime state BEFORE backend_init (backend updates g_rt.win_w/h & win_geom). */
    MemoryZero(&g_rt, sizeof(g_rt));
    g_rt.headless = headless;
    g_rt.win_w = win_w;
    g_rt.win_h = win_h;
    g_rt.start_time_ns = start_ns;
    g_rt.running = 1;
    cstr_fmt(g_rt.app_dir, sizeof(g_rt.app_dir), "%s", g_app_dir);
    cstr_fmt(g_rt.app_c_path, sizeof(g_rt.app_c_path), "%s/app.c", g_app_dir);
    cstr_fmt(g_rt.app_state_path, sizeof(g_rt.app_state_path), "%s/app_state.h", g_app_dir);

    g_rt.sup.win_geom.w = win_w;
    g_rt.sup.win_geom.h = win_h;
    if (explicit_size) g_rt.sup.win_geometry_restored = 1;
    if (!headless) {
        WindowGeometry saved_geom;
        if (host_window_state_load_for(FASTC_APP_NAME, &saved_geom)) {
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
#ifdef FASTC_HAS_APP_ICON
    backend_set_window_icon(FASTC_APP_ICON_ARGB, FASTC_APP_ICON_W, FASTC_APP_ICON_H);
#endif

    HostAPI host;
    MemoryZero(&host, sizeof(host));
    host.api_version = PLATFORM_PLUGIN_API_VERSION;
    host.struct_size = (u32)sizeof(HostAPI);
    host.measure_text = backend_measure_text;
    host.set_clipboard = backend_set_clipboard;
    host.audio_push = host_audio_push;
    host.audio_tone = host_audio_tone;
    host.audio_stats = host_audio_stats;
    if (media_init && media_api) {
        media_init(headless);
        media_ready = 1;
        host.media = media_api();
#if defined(FASTC_EXPORT_MEDIA) && !defined(_WIN32)
        if (!headless) {
            MprisCallbacks mcb;
            MemoryZero(&mcb, sizeof(mcb));
            mcb.on_play_pause = export_mpris_play_pause;
            mcb.on_play = export_mpris_play;
            mcb.on_pause = export_mpris_pause;
            mcb.on_stop = export_mpris_stop;
            mcb.on_next = export_mpris_next;
            mcb.on_prev = export_mpris_prev;
            mpris_ready = mpris_init("Music Player", &mcb) ? 1 : 0;
        }
#endif
    }
    if (fc_upd_init && fc_upd_api) {
        UpdaterConfig ucfg;
        MemoryZero(&ucfg, sizeof(ucfg));
        ucfg.app_name = FASTC_APP_NAME;
        ucfg.current_version = FASTC_APP_VERSION;
        ucfg.default_feed_url = FASTC_UPDATE_URL;
        ucfg.fallback_feed_url = FASTC_UPDATE_FALLBACK_URL;
        ucfg.access_token = FASTC_UPDATE_TOKEN;
        ucfg.pubkey1_hex = FASTC_UPDATE_PUBKEY;
        ucfg.pubkey2_hex = FASTC_UPDATE_PUBKEY2;
        ucfg.argc = argc;
        ucfg.argv = argv;
        if (fc_upd_init(&ucfg)) {
            updater_ready = 1;
            host.updater = fc_upd_api();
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

    app_init(state, ds, &host);
    app_ready = 1;
    if (media_dir_arg && media_set_dir) media_set_dir(media_dir_arg);

    double prev_t = now_sec();
    int frames_run = 0;
    int want_redraw = 1;
    int settle_frames = 0;
    int was_minimized = 0;

    while (g_running) {
        double t0 = now_sec();
        float dt = (float)(t0 - prev_t);
        if (dt > 0.1f) dt = 0.1f;
        if (dt < 0.0f) dt = 0.0f;
        prev_t = t0;

        backend_pump_events();
        if (!g_rt.running) break; /* Window manager requested close. */
        {
            char *drops[HOST_DROP_MAX];
            u32 ndrops = host_take_dropped_paths(drops, HOST_DROP_MAX);
            if (ndrops > 0) {
                f32 dx = 0.0f, dy = 0.0f;
                int has_pos = host_take_drop_pos(&dx, &dy);
                if (media_handle_dropped_paths) {
                    media_handle_dropped_paths((const char *const *)drops, ndrops, has_pos, dx, dy);
                }
                for (u32 di = 0; di < ndrops; ++di) os_mem_free(drops[di]);
            }
        }

        FrameInput in;
        MemoryZero(&in, sizeof(in));
        input_prefill_frame(&in, dt);
        int minimized = (!headless && backend_is_minimized()) ? 1 : 0;
        if (was_minimized && !minimized) g_rt.force_redraw = 1;
        was_minimized = minimized;
        if (media_poll_presence) {
            media_poll_presence(minimized, host_take_window_focus());
        }
#if defined(FASTC_EXPORT_MEDIA) && !defined(_WIN32)
        if (mpris_ready) {
            mpris_poll();
            export_mpris_push_state();
        }
#endif
        int media_dirty = minimized
            ? ((media_needs_minimized_sync && media_needs_minimized_sync()) ? 1 : 0)
            : (((media_needs_redraw && media_needs_redraw()) ||
                (fc_upd_needs_redraw && fc_upd_needs_redraw())) ? 1 : 0);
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
            }
            input_commit_frame(&in);
            frames_run++;
            if (frames_run == 1 && fc_upd_boot_confirm) fc_upd_boot_confirm();
            if (max_frames > 0 && frames_run >= max_frames) break;
        }

        if (!headless && g_rt.sup.win_geom_dirty &&
            (t0 - g_rt.sup.win_geom_dirty_sec) >= 1.5) {
            host_window_state_save_for(FASTC_APP_NAME, &g_rt.sup.win_geom);
            g_rt.sup.win_geom_dirty = 0;
        }

        if (!minimized && ((media_needs_redraw && media_needs_redraw()) ||
                           (fc_upd_needs_redraw && fc_upd_needs_redraw()))) g_rt.force_redraw = 1;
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
    if (!headless && backend_ready) {
        WindowGeometry final_geom;
        MemoryZero(&final_geom, sizeof(final_geom));
        if (backend_get_window_geometry(&final_geom)) {
            host_window_state_save_for(FASTC_APP_NAME, &final_geom);
        }
    }
    if (app_ready) app_shutdown(state);
    if (backend_ready) audio_shutdown();
    if (updater_ready && fc_upd_shutdown) fc_upd_shutdown();
#if defined(FASTC_EXPORT_MEDIA) && !defined(_WIN32)
    if (mpris_ready) mpris_shutdown();
#endif
    if (media_ready && media_shutdown) media_shutdown();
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
