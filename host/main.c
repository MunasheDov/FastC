/*
 * FastC Host Entry Point (~250 LOC).
 * Orchestrates modular layers:
 *   - host/jit_host.c       : libtcc JIT, -b bounds, Marshal migration, crash replay, clang check
 *   - host/cmd_core.c       : transport-agnostic command execution (all verbs)
 *   - host/backend_x11_gl.c : Window, OpenGL, multi-size fonts, RGBA textures, X11 input, headless
 *   - host/guest.c          : Host/Guest split (supervisor + guest entry)
 *   - host/stdio_transport.c            : plain-text stdio transport (--stdio, comms thread)
 */

#include "host_internal.h"
#include "os.h"
#include "plugins.h"
#include "recorder.h"
#include "project_store.h"
#include "media.h"
#include "mpris_linux.h"
#include "updater.h"
#include "update_server.h"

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

/* The JIT and clang checker use project-relative include paths. Resolve
   caller-owned paths before switching to the executable's project root. */
static int dir_is_present(const char *parent, const char *child) {
    char path[OS_PATH_MAX];
    i32 n = cstr_fmt(path, sizeof(path), "%s/%s", parent, child);
    if (n <= 0 || (usize)n >= sizeof(path)) return 0;
    OsStat st;
    return os_stat(path, &st) && st.exists && st.is_dir;
}

static int startup_paths(int argc, char **argv, char *exe_out, usize exe_cap) {
    char exe[OS_PATH_MAX], root[OS_PATH_MAX], cwd[OS_PATH_MAX];
    if (!os_exe_path(exe, sizeof(exe)) || !os_cwd(cwd, sizeof(cwd))) return 0;
    usize n = cstr_len(exe);
    static const char deleted_suffix[] = " (deleted)";
    usize suffix_len = sizeof(deleted_suffix) - 1;
    if (n > suffix_len &&
        cstr_eq(exe + n - suffix_len, deleted_suffix)) {
        exe[n - suffix_len] = '\0';
    }
    if (exe_out && exe_cap > 0) cstr_fmt(exe_out, exe_cap, "%s", exe);
    char *slash = (char *)cstr_find_last_char(exe, '/');
    if (!slash) return 0;
    *slash = '\0';
    cstr_fmt(root, sizeof(root), "%s/..", exe);
    char resolved[OS_PATH_MAX];
    if (!os_path_realpath(root, resolved, sizeof(resolved))) return 0;
    if (!dir_is_present(resolved, "apps") && !dir_is_present(resolved, "include")) {
        /* Installed binary outside a source checkout (e.g. /usr/bin/fastc): stay in cwd. */
        return 1;
    }
    for (int i = 1; i + 1 < argc; ++i) {
        int app = cstr_eq(argv[i], "--app");
        if (!app && cstr_cmp(argv[i], "--status-out") != 0) continue;
        ++i;
        if (argv[i][0] == '/') continue;
        char path[OS_PATH_MAX];
        cstr_fmt(path, sizeof(path), "%s/%s", cwd, argv[i]);
        /* Existing caller-relative apps win; otherwise accept project-relative
           apps/demo from bin/ as well as the default project-relative app. */
        if (app && !os_file_exists(path))
            cstr_fmt(path, sizeof(path), "%s/%s", resolved, argv[i]);
        argv[i] = os_strdup(path);
        if (!argv[i]) return 0;
    }
    return os_chdir(resolved);
}

static void build_default_user_tag(char out[64]) {
    char raw[64];
    if (!os_env_get("USER", raw, sizeof(raw)) && !os_env_get("LOGNAME", raw, sizeof(raw))) {
        cstr_fmt(out, 64, "pid%llu", (u64)os_pid());
        return;
    }
    usize w = 0;
    for (usize i = 0; raw[i] && w + 1 < 64; i++) {
        u8 c = (u8)raw[i];
        out[w++] = (ascii_is_alnum(c) || c == '_' || c == '-') ? (char)c : '_';
    }
    out[w] = '\0';
    if (!out[0]) cstr_fmt(out, 64, "pid%llu", (u64)os_pid());
}

static const char *build_default_status_path(char out_path[OS_PATH_MAX]) {
    char state_dir[OS_PATH_MAX];
    if (os_state_dir(state_dir, sizeof(state_dir))) {
        char directory[OS_PATH_MAX];
        i32 length = cstr_fmt(directory, sizeof(directory), "%s/fastc", state_dir);
        if (length > 0 && length < OS_PATH_MAX - 64 && os_dir_ensure(directory)) {
            if (cstr_fmt(out_path, OS_PATH_MAX, "%s/fastc.log", directory) < OS_PATH_MAX) {
                return out_path;
            }
        }
    }
    char user_tag[64];
    build_default_user_tag(user_tag);
    cstr_fmt(out_path, OS_PATH_MAX, "/tmp/fastc-%s.log", user_tag);
    return out_path;
}

static int build_handoff_path(char out_path[OS_PATH_MAX]) {
    char state_dir[OS_PATH_MAX];
    if (os_state_dir(state_dir, sizeof(state_dir))) {
        char directory[OS_PATH_MAX];
        int length = cstr_fmt(directory, sizeof(directory), "%s/fastc", state_dir);
        if (length > 0 && length < OS_PATH_MAX - 64 && os_dir_ensure(directory)) {
            if (cstr_fmt(out_path, OS_PATH_MAX, "%s/handoff-%llu.bin",
                         directory, (u64)os_pid()) < OS_PATH_MAX) {
                return 1;
            }
        }
    }
    char user_tag[64];
    build_default_user_tag(user_tag);
    return cstr_fmt(out_path, OS_PATH_MAX, "/tmp/fastc-%s-handoff-%llu.bin",
                    user_tag, (u64)os_pid()) < OS_PATH_MAX;
}

PlatformRuntime g_rt;


static int flag_value(int argc, char **argv, const char *name, const char **out) {
    for (int i = 1; i + 1 < argc; i++)
        if (cstr_eq(argv[i], name)) {
            *out = argv[i + 1];
            return 1;
        }
    return 0;
}
static int flag_present(int argc, char **argv, const char *name) {
    for (int i = 1; i < argc; i++) if (cstr_eq(argv[i], name)) return 1;
    return 0;
}

static int fastc_redirects_cli_main(int argc, char **argv) {
    const char *repo_path = ".";
    int strict_check = 0;
    for (int index = 2; index < argc; ++index) {
        if (cstr_eq(argv[index], "--check")) {
            strict_check = 1;
        } else if (cstr_eq(argv[index], "--help") || cstr_eq(argv[index], "-h")) {
            os_stdout_fmt(
                "Usage: fastc redirects [repo_path] [--check]\n"
                "  Prints pending ManagerC redirects, explain questions, and .managerc_contracts.\n"
                "  With --check, exits 1 when unresolved redirects or explain questions exist.\n");
            return 0;
        } else if (argv[index][0] != '-') {
            repo_path = argv[index];
        }
    }

    Scratch sc = scratch_begin(NULL, 0);
    enum { REDIRECTS_CAP = 65536 };
    char *redirects_text = scratch_push_array(sc.arena, char, REDIRECTS_CAP);
    char *contracts_text = scratch_push_array(sc.arena, char, REDIRECTS_CAP);

    usize redirects_len = 0;
    usize contracts_len = 0;
    int has_redirects = project_store_read_redirects(repo_path, redirects_text, REDIRECTS_CAP, &redirects_len);
    int has_contracts = project_store_read_contracts(repo_path, contracts_text, REDIRECTS_CAP, &contracts_len);

    if (has_redirects) {
        os_stdout_write(redirects_text, redirects_len);
        if (redirects_len > 0 && redirects_text[redirects_len - 1] != '\n') os_stdout_write("\n", 1);
    } else {
        os_stdout_fmt("No pending ManagerC redirects or explain questions for %s\n", repo_path);
    }
    if (has_contracts) {
        os_stdout_fmt("\n## Locked Contracts (.managerc_contracts)\n");
        os_stdout_write(contracts_text, contracts_len);
        if (contracts_len > 0 && contracts_text[contracts_len - 1] != '\n') os_stdout_write("\n", 1);
    }

    scratch_end(sc);
    scratch_thread_release();
    return (strict_check && has_redirects) ? 1 : 0;
}

typedef struct {
    int mcp_stdio_on;
    int fresh;
    int explicit_app;
    int explicit_size;
    const char *status_out_path;
} HostCliOpts;

/* Returns: 0 = continue startup, 1 = exit 0 (--help), 2 = exit 2 (error). */
static int parse_cli_args(int argc, char **argv, HostCliOpts *opts) {
    static const char *const CLI_FLAGS[] = {
        "--app", "--fresh", "--size", "--headless", "--no-watch", "--no-host-watch",
        "--no-bounds", "--status-out", "--stdio", "--no-stdio",
        "--mcp-stdio", "--split", "--help", "--usage"
    };
    *opts = (HostCliOpts){ .mcp_stdio_on = 1 };

    for (int i = 1; i < argc; i++) {
        if (cstr_eq(argv[i], "--help") || cstr_eq(argv[i], "--usage") || cstr_eq(argv[i], "-h")) {
            OutBuf out;
            out_init_fd(&out, 1);
            ctl_print_cli_usage(&out);
            return 1;
        } else if (cstr_eq(argv[i], "--fresh")) {
            opts->fresh = 1;
        } else if (cstr_eq(argv[i], "--stdio") || cstr_eq(argv[i], "--mcp-stdio")) {
            opts->mcp_stdio_on = 1;
        } else if (cstr_eq(argv[i], "--no-stdio")) {
            opts->mcp_stdio_on = 0;
        } else if (cstr_eq(argv[i], "--split")) {
            /* Split supervision is always enabled; accept flag as a no-op. */
        } else if (cstr_eq(argv[i], "--no-bounds")) {
            g_rt.use_bounds = 0;
        } else if (cstr_eq(argv[i], "--headless")) {
            g_rt.headless = 1;
        } else if (cstr_eq(argv[i], "--no-watch")) {
            g_rt.no_watch = 1;
        } else if (cstr_eq(argv[i], "--no-host-watch")) {
            g_rt.no_host_watch = 1;
        } else if (cstr_eq(argv[i], "--status-out") && i + 1 < argc) {
            opts->status_out_path = argv[++i];
        } else if (cstr_eq(argv[i], "--size") && i + 1 < argc) {
            int w = 0, h = 0;
            const char *size_arg = argv[++i];
            const char *ex = NULL, *ey = NULL;
            i64 pw = cstr_parse_i64_prefix(size_arg, &ex);
            i64 ph = (ex && ex > size_arg && (*ex == 'x' || *ex == 'X'))
                   ? cstr_parse_i64_prefix(ex + 1, &ey) : 0;
            if (ey && ey > ex + 1 && *ey == '\0') {
                w = (int)pw;
                h = (int)ph;
            }
            if (w < HOST_WIN_MIN_W || h < HOST_WIN_MIN_H) {
                os_stderr_fmt("ERR bad_size expected=WxH (min %dx%d, e.g. --size 960x720)\n",
                              HOST_WIN_MIN_W, HOST_WIN_MIN_H);
                return 2;
            }
            g_rt.win_w = w;
            g_rt.win_h = h;
            opts->explicit_size = 1;
        } else if (cstr_eq(argv[i], "--app") && i + 1 < argc) {
            opts->explicit_app = 1;
            cstr_fmt(g_rt.app_dir, sizeof(g_rt.app_dir), "%s", argv[++i]);
        } else {
            const char *sug = platform_suggest(argv[i], CLI_FLAGS, (int)ArrayCount(CLI_FLAGS));
            os_stderr_fmt("ERR unknown_flag got=%s%s%s hint=\"--usage\"\n",
                          argv[i], sug ? " did_you_mean=" : "", sug ? sug : "");
            return 2;
        }
    }
    return 0;
}

static void restore_initial_window_geometry(const HostCliOpts *opts,
                                            char handoff_path[OS_PATH_MAX],
                                            int *out_have_handoff,
                                            int *io_explicit_app) {
    handoff_path[0] = '\0';
    *out_have_handoff = 0;
    g_rt.sup.win_geom.w = g_rt.win_w;
    g_rt.sup.win_geom.h = g_rt.win_h;
    if (opts->explicit_size) g_rt.sup.win_geometry_restored = 1;

    if (os_env_get("FASTC_HANDOFF_PATH", handoff_path, OS_PATH_MAX)) {
        os_env_unset("FASTC_HANDOFF_PATH");
        WindowGeometry handoff_geom;
        MemoryZero(&handoff_geom, sizeof(handoff_geom));
        char handoff_app[sizeof(g_rt.app_dir)];
        handoff_app[0] = '\0';
        if (host_handoff_peek(handoff_path, &handoff_geom, handoff_app, sizeof(handoff_app))) {
            *out_have_handoff = 1;
            g_rt.sup.win_geom = handoff_geom;
            g_rt.win_w = handoff_geom.w;
            g_rt.win_h = handoff_geom.h;
            g_rt.sup.win_geometry_restored = 1;
            if (handoff_app[0]) {
                cstr_fmt(g_rt.app_dir, sizeof(g_rt.app_dir), "%s", handoff_app);
                *io_explicit_app = 1;
            }
        }
    }
    if (!*out_have_handoff && !g_rt.headless && !opts->fresh) {
        WindowGeometry saved_geom;
        if (host_window_state_load(&saved_geom)) {
            if (opts->explicit_size) {
                saved_geom.w = g_rt.win_w;
                saved_geom.h = g_rt.win_h;
                saved_geom.maximized = 0;
            }
            g_rt.sup.win_geom = saved_geom;
            g_rt.win_w = saved_geom.w;
            g_rt.win_h = saved_geom.h;
            g_rt.sup.win_geometry_restored = 1;
        }
    }
}

static u64 watch_dir_source_hash(const char *dir_path) {
    if (!dir_path || !dir_path[0]) return 0;
    OsDir *dir = os_dir_open(dir_path);
    if (!dir) return 0;
    u64 hash = FNV1A_64_OFFSET;
    char name[256];
    b32 is_dir = 0;
    while (os_dir_next(dir, name, sizeof name, &is_dir)) {
        if (is_dir) continue;
        usize len = cstr_len(name);
        if (len < 3) continue;
        if (!(name[len - 2] == '.' && (name[len - 1] == 'c' || name[len - 1] == 'h'))) continue;
        char full[1024];
        if (cstr_fmt(full, sizeof full, "%s/%s", dir_path, name) >= sizeof full) continue;
        OsFileStamp st;
        if (!os_file_stamp(full, &st)) continue;
        u64 fh = fnv1a_cstr(FNV1A_64_OFFSET, name);
        fh = fnv1a_bytes(fh, &st.sec, sizeof st.sec);
        fh = fnv1a_bytes(fh, &st.nsec, sizeof st.nsec);
        hash ^= fh;
    }
    os_dir_close(dir);
    return hash ? hash : 1ULL;
}

typedef struct {
    char app_dir[512];
    u64 app_dir_hash;
    OsFileStamp conf_stamp;
    int have_conf_stamp;
    int plugin_count;
    PluginManifestEntry *plugins;
    u64 *plugin_hashes;
    char preview_dir[HOST_PREVIEW_PATH_MAX];
    u64 preview_dir_hash;
} WatchState;

static WatchState g_watch_state;
static b32 g_host_mpris_ready = 0;
static b32 g_host_mpris_tried = 0;

static void host_mpris_play_pause(void *ctx) {
    (void)ctx;
    const MediaAPI *m = media_api();
    if (!m || !m->view) return;
    media_set_paused(!m->view->paused);
    g_rt.force_redraw = 1;
}

static void host_mpris_play(void *ctx) {
    (void)ctx;
    media_set_paused(0);
    g_rt.force_redraw = 1;
}

static void host_mpris_pause(void *ctx) {
    (void)ctx;
    media_set_paused(1);
    g_rt.force_redraw = 1;
}

static void host_mpris_stop(void *ctx) {
    (void)ctx;
    media_stop();
    g_rt.force_redraw = 1;
}

static void host_mpris_next(void *ctx) {
    (void)ctx;
    media_to_end();
    g_rt.force_redraw = 1;
}

static void host_mpris_prev(void *ctx) {
    (void)ctx;
    media_to_start();
    g_rt.force_redraw = 1;
}

static void host_mpris_tick(void) {
    if (g_rt.headless) return;
    const MediaAPI *m = media_api();
    if (!m || !m->view) return;
    const MediaView *v = m->view;
    if (!g_host_mpris_ready && !g_host_mpris_tried && (v->total_tracks > 0 || v->has_track)) {
        g_host_mpris_tried = 1;
        MprisCallbacks cb;
        MemoryZero(&cb, sizeof(cb));
        cb.on_play_pause = host_mpris_play_pause;
        cb.on_play = host_mpris_play;
        cb.on_pause = host_mpris_pause;
        cb.on_stop = host_mpris_stop;
        cb.on_next = host_mpris_next;
        cb.on_prev = host_mpris_prev;
        g_host_mpris_ready = mpris_init("FastC Music Player", &cb) ? 1 : 0;
    }
    if (!g_host_mpris_ready) return;
    mpris_poll();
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

static void watch_refresh_manifest(void) {
    char conf_path[1024];
    OsFileStamp st = {0};
    int have = (cstr_fmt(conf_path, sizeof conf_path, "%s/plugins.conf", g_rt.app_dir) < sizeof conf_path) &&
               os_file_stamp(conf_path, &st);
    int app_changed = !cstr_eq(g_watch_state.app_dir, g_rt.app_dir);
    int conf_changed = (have != g_watch_state.have_conf_stamp) ||
                       (have && !os_file_stamp_eq(st, g_watch_state.conf_stamp));
    if (!app_changed && !conf_changed) return;

    cstr_fmt(g_watch_state.app_dir, sizeof g_watch_state.app_dir, "%s", g_rt.app_dir);
    g_watch_state.app_dir_hash = watch_dir_source_hash(g_rt.app_dir);
    g_watch_state.have_conf_stamp = have;
    g_watch_state.conf_stamp = st;
    os_mem_free(g_watch_state.plugins);
    os_mem_free(g_watch_state.plugin_hashes);
    g_watch_state.plugins = NULL;
    g_watch_state.plugin_hashes = NULL;
    g_watch_state.plugin_count = plugins_parse_manifest_alloc(g_rt.app_dir, &g_watch_state.plugins);
    if (g_watch_state.plugin_count > 0) {
        g_watch_state.plugin_hashes = (u64 *)os_mem_calloc((usize)g_watch_state.plugin_count, sizeof(u64));
        if (g_watch_state.plugin_hashes) {
            for (int i = 0; i < g_watch_state.plugin_count; ++i) {
                g_watch_state.plugin_hashes[i] = watch_dir_source_hash(g_watch_state.plugins[i].dir);
            }
        } else {
            os_mem_free(g_watch_state.plugins);
            g_watch_state.plugins = NULL;
            g_watch_state.plugin_count = 0;
        }
    }
}

static void poll_watch_reload(double dt, double *reload_accum) {
    if (g_rt.no_watch) return;
    *reload_accum += dt;
    if (*reload_accum < 0.10) return;
    *reload_accum = 0.0;

    watch_refresh_manifest();
    if (!host_supervisor_alive()) return;

    OsFileStamp st_app, st_state;
    int have_app = os_file_stamp(g_rt.app_c_path, &st_app);
    int have_state = os_file_stamp(g_rt.app_state_path, &st_state);
    u64 cur_app_hash = watch_dir_source_hash(g_rt.app_dir);
    int changed = (have_app && !os_file_stamp_eq(st_app, g_rt.sup.app_mtim)) ||
                  (have_state && !os_file_stamp_eq(st_state, g_rt.sup.state_mtim)) ||
                  (cur_app_hash != 0 && g_watch_state.app_dir_hash != 0 && cur_app_hash != g_watch_state.app_dir_hash);
    if (changed) {
        Scratch sc = scratch_begin(NULL, 0);
        enum { WATCH_REPLY_CAP = 65536 };
        char *rbuf = scratch_push_array(sc.arena, char, WATCH_REPLY_CAP);
        if (host_supervisor_rpc("reload", rbuf, WATCH_REPLY_CAP)) {
            os_stderr_fmt("[watch] guest reload: %s", rbuf);
            if (have_app) g_rt.sup.app_mtim = st_app;
            if (have_state) g_rt.sup.state_mtim = st_state;
            g_watch_state.app_dir_hash = cur_app_hash;
        }
        scratch_end(sc);
    }

    for (int i = 0; i < g_watch_state.plugin_count; ++i) {
        u64 ph = watch_dir_source_hash(g_watch_state.plugins[i].dir);
        if (ph != 0 && g_watch_state.plugin_hashes[i] != 0 && ph != g_watch_state.plugin_hashes[i]) {
            Scratch sc = scratch_begin(NULL, 0);
            enum { WATCH_REPLY_CAP = 16384 };
            char *rbuf = scratch_push_array(sc.arena, char, WATCH_REPLY_CAP);
            char rpc[128];
            cstr_fmt(rpc, sizeof rpc, "reload_plugin %s", g_watch_state.plugins[i].name);
            if (host_supervisor_rpc(rpc, rbuf, WATCH_REPLY_CAP)) {
                os_stderr_fmt("[watch] plugin reload (%s): %s", g_watch_state.plugins[i].name, rbuf);
                g_watch_state.plugin_hashes[i] = ph;
            }
            scratch_end(sc);
        }
    }

    const char *pv_dir = host_control_preview_path();
    if (pv_dir && pv_dir[0]) {
        if (!cstr_eq(g_watch_state.preview_dir, pv_dir)) {
            s8_copy_z(s8_from_cstr(pv_dir), g_watch_state.preview_dir, sizeof(g_watch_state.preview_dir));
            g_watch_state.preview_dir_hash = watch_dir_source_hash(pv_dir);
        } else {
            u64 pvh = watch_dir_source_hash(pv_dir);
            if (pvh != 0 && g_watch_state.preview_dir_hash != 0 && pvh != g_watch_state.preview_dir_hash) {
                g_watch_state.preview_dir_hash = pvh;
                host_preview_load(pv_dir, 1);
            }
        }
    } else if (g_watch_state.preview_dir[0]) {
        g_watch_state.preview_dir[0] = '\0';
        g_watch_state.preview_dir_hash = 0;
    }
}

static void host_run_event_loop(int launch, int mcp_stdio_on) {
    double prev_t = platform_now_sec();
    double reload_accum = 0.0;
    double next_host_watch = prev_t + 0.15;
    int want_redraw = 1;
    int settle_frames = 0;
    int project_fast_pass = 0;
    u32 last_srv_rev = update_server_revision();
    b32 boot_confirmed = 0;

    while (g_rt.running) {
        double frame_t0 = platform_now_sec();
        float dt = (float)(frame_t0 - prev_t);
        if (dt > 0.1f) dt = 0.1f;
        prev_t = frame_t0;

        if (frame_t0 >= next_host_watch) {
            next_host_watch = frame_t0 + 0.15;
            host_poll_binary_update(frame_t0);
        }

        fastc_prof_begin("backend_pump_events");
        backend_pump_events();
        fastc_prof_end();
        if (launch) launcher_poll();

        if (g_rt.sup.host_outdated && !g_rt.sup.host_restart_requested &&
            !g_rt.headless && !g_rt.no_watch && !g_rt.no_host_watch &&
            !g_rt.sup.timeline_paused &&
            !recorder_is_active() && (!launcher_visible() || !host_supervisor_alive()) &&
            g_rt.in.held_mouse == 0) {
            os_stderr_fmt("[host] auto-restarting with updated binary...\n");
            platform_emit_status("HOST_AUTO_RESTART");
            g_rt.sup.host_restart_requested = 1;
            g_rt.running = 0;
            break;
        }
        if (!g_rt.running) break;
        {
            b32 dh_active = 0, dh_paths_changed = 0;
            f32 dh_x = 0.0f, dh_y = 0.0f;
            const char *const *dh_paths = NULL;
            u32 dh_count = 0u;
            if (host_poll_drag_hover(&dh_active, &dh_paths_changed, &dh_x, &dh_y, &dh_paths, &dh_count)) {
                if (dh_active) {
                    media_drag_hover_update(dh_paths_changed ? dh_paths : NULL,
                                            dh_paths_changed ? dh_count : 0u,
                                            dh_paths_changed, dh_x, dh_y);
                } else {
                    media_drag_hover_clear();
                }
            }
        }
        {
            char *drops[HOST_DROP_MAX];
            u32 ndrops = host_take_dropped_paths(drops, HOST_DROP_MAX);
            if (ndrops > 0) {
                f32 dx = 0.0f, dy = 0.0f;
                int has_pos = host_take_drop_pos(&dx, &dy);
                media_drag_hover_clear();
                media_handle_dropped_paths((const char *const *)drops, ndrops, has_pos, dx, dy);
                for (u32 di = 0; di < ndrops; ++di) os_mem_free(drops[di]);
            }
        }

        FrameInput in;
        MemoryZero(&in, sizeof(in));
        input_prefill_frame(&in, dt);

        if (g_rt.sup.timeline_paused || launcher_visible()) {
            if (launcher_visible()) {
                FrameOutput blank = {0};
                backend_present(&g_rt.draw_stream, &blank, g_rt.in.mouse_pos, g_rt.win_w, g_rt.win_h);
            }
            host_publish_status_snapshot();
            if (mcp_stdio_on) mcp_stdio_poll(&in);
            os_sleep_ms(10);
            continue;
        }

        poll_watch_reload((double)dt, &reload_accum);

        if (g_rt.sup.clang_dirty_redraw) {
            g_rt.sup.clang_dirty_redraw = 0;
            if (!g_rt.headless) g_rt.force_redraw = 1;
        }
        if (host_supervisor_alive()) {
            media_poll_presence(0, host_take_window_focus());
            host_mpris_tick();
            u32 cur_srv_rev = update_server_revision();
            if (host_project_needs_redraw() || media_needs_redraw() ||
                updater_needs_redraw() || cur_srv_rev != last_srv_rev) {
                last_srv_rev = cur_srv_rev;
                g_rt.force_redraw = 1;
            }
        }
        if (!g_rt.headless && recorder_is_active()) want_redraw = 1;

        int had_input_events = in.has_events;
        if (g_rt.force_redraw) {
            in.has_events = 1;
            want_redraw = 1;
            g_rt.force_redraw = 0;
        }

        int presented = 0;
        if (want_redraw || settle_frames > 0 || in.has_events || g_rt.sup.overlay.active) {
            fastc_prof_begin("host_frame");
            int step_crashed = 0;
            FrameOutput out;
            MemoryZero(&out, sizeof(out));
            fastc_prof_begin("host_supervisor_step");
            host_supervisor_step(&in, &out, &step_crashed);
            fastc_prof_end();
            int immediate_project_update = 0;
            if (!step_crashed) {
                want_redraw = out.want_continuous_redraw ? 1 : 0;
                if (want_redraw) settle_frames = 0;
                else if (had_input_events && !g_rt.headless) settle_frames = 1;
                else if (settle_frames > 0) settle_frames--;

                if (host_project_needs_redraw()) {
                    g_rt.force_redraw = 1;
                    if (!g_rt.headless && !project_fast_pass) {
                        immediate_project_update = 1;
                        project_fast_pass = 1;
                    } else {
                        project_fast_pass = 0;
                    }
                } else {
                    project_fast_pass = 0;
                }
            } else {
                settle_frames = 0;
                project_fast_pass = 0;
            }
            if (out.did_draw && !immediate_project_update) {
                fastc_prof_begin("backend_present");
                backend_present(&g_rt.draw_stream, &out, g_rt.in.mouse_pos, g_rt.win_w, g_rt.win_h);
                fastc_prof_end();
                presented = 1;
            }
            if (!boot_confirmed && !step_crashed) {
                boot_confirmed = 1;
                updater_boot_confirm();
            }
            input_commit_frame(&in);
            fastc_prof_end();
            if (immediate_project_update) {
                host_publish_status_snapshot();
                if (mcp_stdio_on) mcp_stdio_poll(&in);
                continue;
            }
        }
        host_publish_status_snapshot();
        if (mcp_stdio_on) mcp_stdio_poll(&in);

        if (!g_rt.headless && g_rt.sup.win_geom_dirty &&
            (frame_t0 - g_rt.sup.win_geom_dirty_sec) >= 1.5) {
            host_window_state_save(&g_rt.sup.win_geom);
            g_rt.sup.win_geom_dirty = 0;
        }

        int active_loop = want_redraw || settle_frames > 0 || g_rt.force_redraw || g_rt.sup.overlay.active;
        int vsync_paced = presented && active_loop && backend_has_vsync();
        double elapsed = platform_now_sec() - frame_t0;
        int wait_ms = 0;
        if (!active_loop) {
            wait_ms = !g_rt.no_watch ? 100 : 150;
        } else if (!vsync_paced && elapsed < 0.016) {
            wait_ms = (int)((0.016 - elapsed) * 1000.0);
        }
        if (wait_ms > 0) {
            i32 wait_fds[3];
            i32 nfds = 0;
            i32 bfd = backend_event_fd();
            if (bfd >= 0) wait_fds[nfds++] = bfd;
            i32 wfd = backend_wake_fd();
            if (wfd >= 0) wait_fds[nfds++] = wfd;
            if (mcp_stdio_on) wait_fds[nfds++] = mcp_stdio_fd();
            if (nfds > 0) os_poll_fds(wait_fds, nfds, wait_ms);
            else os_sleep_ms((u32)wait_ms);
        }
    }
}

static int host_shutdown_and_restart(int launch, int mcp_stdio_on,
                                     int caller_prof_env, char **saved_argv) {
    WindowGeometry final_geom;
    MemoryZero(&final_geom, sizeof(final_geom));
    backend_get_window_geometry(&final_geom);
    if (!g_rt.headless) host_window_state_save(&final_geom);

    char next_handoff_path[OS_PATH_MAX];
    next_handoff_path[0] = '\0';
    int saved_handoff = 0;
    int do_restart = g_rt.sup.host_restart_requested && g_rt.sup.exe_path[0] && saved_argv != NULL;
    if (do_restart && build_handoff_path(next_handoff_path)) {
        saved_handoff = host_handoff_save(next_handoff_path, &final_geom);
    }

    if (launch) launcher_save();
    host_supervisor_shutdown();
    probes_shutdown_all();
    fastc_shutdown(&g_rt.guest.app);
    draw_stream_free(&g_rt.draw_stream);
    os_mem_free(g_rt.guest.app_state);
    os_mem_free(g_rt.guest.state_schema);
    if (mcp_stdio_on) mcp_stdio_shutdown();
    host_clear_dropped_paths();
    update_server_shutdown();
    updater_set_wake_fn(NULL);
    updater_shutdown();
    if (g_host_mpris_ready) {
        mpris_shutdown();
        g_host_mpris_ready = 0;
    }
    media_set_wake_fn(NULL);
    media_shutdown();
    recorder_shutdown();
    audio_shutdown();
    jit_host_shutdown_arenas();
    jit_shutdown_all();
    backend_shutdown();
    fastc_prof_shutdown();
    if (g_rt.sup.clang_mu) {
        os_mutex_destroy(g_rt.sup.clang_mu);
        g_rt.sup.clang_mu = NULL;
    }
    if (g_rt.status_fd >= 0) {
        os_file_close_handle(g_rt.status_fd);
        g_rt.status_fd = -1;
    }

    if (do_restart) {
        if (saved_handoff) os_env_set("FASTC_HANDOFF_PATH", next_handoff_path);
        if (!caller_prof_env) os_env_unset("FASTC_PROF_PATH");
        os_exec_replace(g_rt.sup.exe_path, saved_argv);
        os_stderr_fmt("host: exec restart failed path=%s\n", g_rt.sup.exe_path);
        if (saved_handoff) os_file_remove(next_handoff_path);
        os_mem_free(saved_argv);
        return 1;
    }
    os_mem_free(saved_argv);
    scratch_thread_release();
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 2 && cstr_eq(argv[1], "ctl")) return fastc_ctl_client_main(argc, argv);
    if (argc >= 2 && cstr_eq(argv[1], "redirects")) return fastc_redirects_cli_main(argc, argv);

    char resolved_exe[1024] = "";
    if (!startup_paths(argc, argv, resolved_exe, sizeof(resolved_exe))) {
        os_stderr_fmt("ERR project_root_unavailable (expected fastc in project/bin)\n");
        return 2;
    }
    if (flag_present(argc, argv, "--guest")) {
        const char *app_dir = "apps/demo";
        const char *ipc_s = NULL, *crash_s = NULL;
        flag_value(argc, argv, "--app", &app_dir);
        flag_value(argc, argv, "--ipc-fd", &ipc_s);
        flag_value(argc, argv, "--crash-fd", &crash_s);
        if (!ipc_s) {
            os_stderr_fmt("guest: --ipc-fd required\n");
            return 2;
        }
        return guest_run((int)cstr_parse_i64_prefix(ipc_s, NULL),
                         crash_s ? (int)cstr_parse_i64_prefix(crash_s, NULL) : -1,
                         app_dir);
    }

    updater_boot_begin("fastc", FASTC_APP_VERSION, argc, argv);

    char **saved_argv = (char **)os_mem_calloc((usize)argc + 1, sizeof(char *));
    if (saved_argv) {
        for (int i = 0; i < argc; ++i) saved_argv[i] = argv[i];
        saved_argv[argc] = NULL;
    }
    char prof_env_probe[16];
    int caller_prof_env = os_env_get("FASTC_PROF_PATH", prof_env_probe, sizeof(prof_env_probe));

    MemoryZero(&g_rt, sizeof(g_rt));
    g_rt.sup.clang_mu = os_mutex_create();
    cstr_fmt(g_rt.app_dir, sizeof(g_rt.app_dir), "apps/demo");
    cstr_fmt(g_rt.sup.exe_path, sizeof(g_rt.sup.exe_path), "%s", resolved_exe);
    OsStat exe_stat;
    if (g_rt.sup.exe_path[0] && os_stat(g_rt.sup.exe_path, &exe_stat)) {
        g_rt.sup.exe_dev = exe_stat.dev;
        g_rt.sup.exe_ino = exe_stat.ino;
        g_rt.sup.exe_size = exe_stat.size;
        g_rt.sup.exe_mtim.sec = exe_stat.mtime_sec;
        g_rt.sup.exe_mtim.nsec = exe_stat.mtime_nsec;
    }
    static char default_status_path[OS_PATH_MAX];
    build_default_status_path(default_status_path);
    g_rt.use_bounds  = 1;
    g_rt.win_w       = 1280;
    g_rt.win_h       = 800;
    g_rt.status_fd   = -1;
    g_rt.status_path = default_status_path;
    g_rt.running     = 1;

    HostCliOpts opts;
    int cli_rc = parse_cli_args(argc, argv, &opts);
    if (cli_rc != 0) return cli_rc == 1 ? 0 : 2;

    char handoff_path[OS_PATH_MAX];
    int have_handoff = 0;
    restore_initial_window_geometry(&opts, handoff_path, &have_handoff, &opts.explicit_app);

    int launch = !g_rt.headless;
    if (launch) launcher_init(opts.explicit_app, opts.fresh || have_handoff);
    cstr_fmt(g_rt.app_c_path, sizeof(g_rt.app_c_path), "%s/app.c", g_rt.app_dir);
    cstr_fmt(g_rt.app_state_path, sizeof(g_rt.app_state_path), "%s/app_state.h", g_rt.app_dir);
    if (!os_file_readable(g_rt.app_c_path) || !os_file_readable(g_rt.app_state_path)) {
        os_stderr_fmt("ERR app_not_found path=%s (requires readable app.c and app_state.h)\n", g_rt.app_dir);
        return 2;
    }

    g_rt.status_path = opts.status_out_path ? opts.status_out_path : default_status_path;
    g_rt.status_fd   = os_file_open_append(g_rt.status_path, 1);
    os_reap_orphan_children();
    os_install_quit_signals(&g_rt.running);

    if (!backend_init(g_rt.headless, g_rt.win_w, g_rt.win_h)) {
        if (g_rt.status_fd >= 0) os_file_close_handle(g_rt.status_fd);
        return 1;
    }
    jit_host_init_arenas();
    jit_host_init_host_api();
    media_init(g_rt.headless);
    if (!g_rt.headless) media_set_wake_fn(backend_wake);
    {
        UpdaterConfig ucfg;
        MemoryZero(&ucfg, sizeof(ucfg));
        ucfg.app_name = "fastc";
        ucfg.current_version = FASTC_APP_VERSION;
        ucfg.default_feed_url = FASTC_UPDATE_URL;
        ucfg.fallback_feed_url = FASTC_UPDATE_FALLBACK_URL;
        ucfg.access_token = FASTC_UPDATE_TOKEN;
        ucfg.pubkey1_hex = FASTC_UPDATE_PUBKEY;
        ucfg.argc = argc;
        ucfg.argv = argv;
        updater_init(&ucfg);
        if (!g_rt.headless) updater_set_wake_fn(backend_wake);
        update_server_init(NULL, NULL);
    }
    g_rt.start_time_ns = platform_now_ns();

    {
        char no_prof[32], prof_env[OS_PATH_MAX];
        b32 have_no_prof = os_env_get("FASTC_NO_PROF", no_prof, sizeof(no_prof));
        b32 have_prof = os_env_get("FASTC_PROF_PATH", prof_env, sizeof(prof_env));
        if ((!have_no_prof || no_prof[0] == '0') && (!g_rt.headless || have_prof)) {
            if (fastc_prof_init(have_prof ? prof_env : NULL)) {
                os_env_set("FASTC_PROF_PATH", fastc_prof_path());
            }
        }
    }

    if (opts.mcp_stdio_on) {
        g_rt.mcp_stdio_on = 1;
        mcp_stdio_init(1);
    }

    {
        char self_exe[OS_PATH_MAX];
        if (!os_exe_path(self_exe, sizeof(self_exe))) {
            if (have_handoff) os_file_remove(handoff_path);
            os_stderr_fmt("ERR split_self_exe_unavailable\n");
            return 1;
        }
        int started = host_supervisor_init(self_exe, g_rt.app_dir) == 0;
        if (launch) {
            launcher_started(started);
        } else if (started) {
            launcher_refresh();
            host_log_event(HOST_LOG_INFO, "launch", "Active app: %s (gen=%d, headless)",
                           g_rt.app_dir, g_rt.active_gen);
        }
        if (have_handoff) {
            if (started) host_handoff_restore(handoff_path);
            else os_file_remove(handoff_path);
        }
        if (!started && !launch) {
            os_stderr_fmt("ERR split_spawn_failed\n");
            return 1;
        }
    }

    host_run_event_loop(launch, opts.mcp_stdio_on);
    return host_shutdown_and_restart(launch, opts.mcp_stdio_on, caller_prof_env, saved_argv);
}
