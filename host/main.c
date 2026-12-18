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
#include "recorder.h"
#include "project_store.h"

/* The JIT and clang checker use project-relative include paths. Resolve
   caller-owned paths before switching to the executable's project root. */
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
    return cstr_fmt(out_path, OS_PATH_MAX, "/tmp/fastc-handoff-%llu.bin",
                    (u64)os_pid()) < OS_PATH_MAX;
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

int main(int argc, char **argv) {
    if (argc >= 2 && cstr_eq(argv[1], "ctl")) {
        return fastc_ctl_client_main(argc, argv);
    }
    if (argc >= 2 && cstr_eq(argv[1], "redirects")) {
        return fastc_redirects_cli_main(argc, argv);
    }
    char resolved_exe[1024];
    resolved_exe[0] = '\0';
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
    char **saved_argv = (char **)os_mem_calloc((usize)argc + 1, sizeof(char *));
    if (saved_argv) {
        for (int i = 0; i < argc; ++i) saved_argv[i] = argv[i];
        saved_argv[argc] = NULL;
    }
    char prof_env_probe[16];
    int caller_prof_env = os_env_get("FASTC_PROF_PATH", prof_env_probe, sizeof(prof_env_probe));

    MemoryZero(&g_rt, sizeof(g_rt));
    g_rt.clang_mu = os_mutex_create();
    cstr_fmt(g_rt.app_dir, sizeof(g_rt.app_dir), "apps/demo");
    cstr_fmt(g_rt.exe_path, sizeof(g_rt.exe_path), "%s", resolved_exe);
    {
        OsStat exe_stat;
        if (g_rt.exe_path[0] && os_stat(g_rt.exe_path, &exe_stat)) {
            g_rt.exe_dev = exe_stat.dev;
            g_rt.exe_ino = exe_stat.ino;
            g_rt.exe_size = exe_stat.size;
            g_rt.exe_mtim.sec = exe_stat.mtime_sec;
            g_rt.exe_mtim.nsec = exe_stat.mtime_nsec;
        }
    }
    g_rt.use_bounds  = 1;
    g_rt.win_w       = 1280;
    g_rt.win_h       = 800;
    g_rt.status_fd   = -1;
    g_rt.status_path = "/tmp/fastc.log";
    g_rt.running     = 1;

    int jit_bench_only = 0;
    int mcp_stdio_on = 1;
    int split_on = 1; /* default: supervised Guest (see docs/HOST_GUEST.md) */
    int split_off = 0, fresh = 0, explicit_app = 0, explicit_size = 0;
    const char *status_out_path = NULL;
    static const char *const CLI_FLAGS[] = {
        "--app", "--fresh", "--size", "--headless", "--no-watch", "--no-host-watch",
        "--no-bounds", "--status-out", "--jit-bench", "--stdio", "--no-stdio", "--mcp-stdio", "--split", "--no-split", "--help", "--usage"
    };

    for (int i = 1; i < argc; i++) {
        if (cstr_eq(argv[i], "--help") || cstr_eq(argv[i], "--usage") || cstr_eq(argv[i], "-h")) {
            OutBuf out;
            out_init_fd(&out, 1);
            ctl_print_cli_usage(&out);
            return 0;
        } else if (cstr_eq(argv[i], "--jit-bench")) {
            jit_bench_only = 1;
        } else if (cstr_eq(argv[i], "--fresh")) {
            fresh = 1;
        } else if (cstr_eq(argv[i], "--stdio") || cstr_eq(argv[i], "--mcp-stdio")) {
            mcp_stdio_on = 1;
        } else if (cstr_eq(argv[i], "--no-stdio")) {
            mcp_stdio_on = 0;

        } else if (cstr_eq(argv[i], "--split")) {
            split_on = 1;
        } else if (cstr_eq(argv[i], "--no-split")) {
            split_off = 1;
            split_on = 0;
        } else if (cstr_eq(argv[i], "--no-bounds")) {
            g_rt.use_bounds = 0;
        } else if (cstr_eq(argv[i], "--headless")) {
            g_rt.headless = 1;
        } else if (cstr_eq(argv[i], "--no-watch")) {
            g_rt.no_watch = 1;
        } else if (cstr_eq(argv[i], "--no-host-watch")) {
            g_rt.no_host_watch = 1;
        } else if (cstr_eq(argv[i], "--status-out") && i + 1 < argc) {
            status_out_path = argv[++i];
        } else if (cstr_eq(argv[i], "--size") && i + 1 < argc) {
            int w = 0, h = 0;
            const char *size_arg = argv[++i];
            const char *ex = NULL, *ey = NULL;
            i64 pw = cstr_parse_i64_prefix(size_arg, &ex);
            i64 ph = (ex && ex > size_arg && (*ex == 'x' || *ex == 'X')) ? cstr_parse_i64_prefix(ex + 1, &ey) : 0;
            if (ey && ey > ex + 1 && *ey == '\0') {
                w = (int)pw;
                h = (int)ph;
            }
            if (w >= HOST_WIN_MIN_W && h >= HOST_WIN_MIN_H) {
                g_rt.win_w = w;
                g_rt.win_h = h;
                explicit_size = 1;
            } else {
                os_stderr_fmt("ERR bad_size expected=WxH (min %dx%d, e.g. --size 960x720)\n",
                              HOST_WIN_MIN_W, HOST_WIN_MIN_H);
                return 2;
            }
        } else if (cstr_eq(argv[i], "--app") && i + 1 < argc) {
            explicit_app = 1;
            cstr_fmt(g_rt.app_dir, sizeof(g_rt.app_dir), "%s", argv[++i]);
        } else {
            const char *sug = platform_suggest(argv[i], CLI_FLAGS, (int)ArrayCount(CLI_FLAGS));
            os_stderr_fmt("ERR unknown_flag got=%s%s%s hint=\"--usage\"\n",
                          argv[i], sug ? " did_you_mean=" : "", sug ? sug : "");
            return 2;
        }
    }

    g_rt.win_geom.w = g_rt.win_w;
    g_rt.win_geom.h = g_rt.win_h;
    if (explicit_size) g_rt.win_geometry_restored = 1;

    char handoff_path[OS_PATH_MAX];
    handoff_path[0] = '\0';
    int have_handoff = 0;
    {
        if (os_env_get("FASTC_HANDOFF_PATH", handoff_path, sizeof(handoff_path))) {
            os_env_unset("FASTC_HANDOFF_PATH");
            WindowGeometry handoff_geom;
            MemoryZero(&handoff_geom, sizeof(handoff_geom));
            char handoff_app[sizeof(g_rt.app_dir)];
            handoff_app[0] = '\0';
            if (host_handoff_peek(handoff_path, &handoff_geom,
                                  handoff_app, sizeof(handoff_app))) {
                have_handoff = 1;
                g_rt.win_geom = handoff_geom;
                g_rt.win_w = handoff_geom.w;
                g_rt.win_h = handoff_geom.h;
                g_rt.win_geometry_restored = 1;
                if (handoff_app[0]) {
                    cstr_fmt(g_rt.app_dir, sizeof(g_rt.app_dir), "%s", handoff_app);
                    explicit_app = 1;
                }
            }
        }
    }
    if (!have_handoff && !g_rt.headless && !fresh) {
        WindowGeometry saved_geom;
        if (host_window_state_load(&saved_geom)) {
            if (explicit_size) {
                saved_geom.w = g_rt.win_w;
                saved_geom.h = g_rt.win_h;
                saved_geom.maximized = 0;
            }
            g_rt.win_geom = saved_geom;
            g_rt.win_w = saved_geom.w;
            g_rt.win_h = saved_geom.h;
            g_rt.win_geometry_restored = 1;
        }
    }

    int launch = split_on && !split_off && !g_rt.headless && !jit_bench_only;
    if (launch) launcher_init(explicit_app, fresh || have_handoff);
    cstr_fmt(g_rt.app_c_path, sizeof(g_rt.app_c_path), "%s/app.c", g_rt.app_dir);
    cstr_fmt(g_rt.app_state_path, sizeof(g_rt.app_state_path), "%s/app_state.h", g_rt.app_dir);

    if (!os_file_readable(g_rt.app_c_path) || !os_file_readable(g_rt.app_state_path)) {
        os_stderr_fmt("ERR app_not_found path=%s (requires readable app.c and app_state.h)\n", g_rt.app_dir);
        return 2;
    }

    g_rt.status_path = status_out_path ? status_out_path : "/tmp/fastc.log";
    g_rt.status_fd   = os_file_open_append(g_rt.status_path, 1);

    os_install_quit_signals(&g_rt.running);

#ifdef USE_LIBTCC_JIT
    if (jit_bench_only) {
        for (int i = 0; i < 4; i++) {
            PluginProcs bp;
            double ms = 0.0;
            int ok = jit_compile_app(&bp, &ms);
            os_stdout_fmt("libtcc JIT compile #%d: %s in %.2f ms\n", i + 1, ok ? "OK" : "FAIL", ms);
            if (!ok) os_stdout_fmt("%s\n", jit_last_error());
        }
        jit_shutdown_all();
        if (g_rt.status_fd >= 0) os_file_close_handle(g_rt.status_fd);
        return 0;
    }
#else
    (void)jit_bench_only;
#endif

    if (!backend_init(g_rt.headless, g_rt.win_w, g_rt.win_h)) {
        if (g_rt.status_fd >= 0) os_file_close_handle(g_rt.status_fd);
        return 1;
    }

    platform_init_app_extensions();
    jit_host_init_arenas();
    jit_host_init_host_api();
    g_rt.start_time_ns = platform_now_ns();

    /* Always-on Spall tracing for windowed sessions (and headless runs when
       FASTC_PROF_PATH is explicitly set); FASTC_NO_PROF=1 disables. */
    {
        char no_prof[32];
        char prof_env[OS_PATH_MAX];
        b32 have_no_prof = os_env_get("FASTC_NO_PROF", no_prof, sizeof(no_prof));
        b32 have_prof = os_env_get("FASTC_PROF_PATH", prof_env, sizeof(prof_env));
        if ((!have_no_prof || no_prof[0] == '0') &&
            (!g_rt.headless || have_prof)) {
            if (fastc_prof_init(have_prof ? prof_env : NULL)) {
                os_env_set("FASTC_PROF_PATH", fastc_prof_path());
            }
        }
    }

    if (mcp_stdio_on) {
        g_rt.mcp_stdio_on = 1; /* before any status emission below */
        mcp_stdio_init(1);
    }

    if (split_on && !split_off) {
        /* Host/Guest split: spawn + supervise Guest (see docs/HOST_GUEST.md).
           Runs AFTER mcp init so Host transports stay live even if the
           Guest dies. Skips in-process JIT init below. */
        char self_exe[OS_PATH_MAX];
        if (os_exe_path(self_exe, sizeof(self_exe))) {
            int started = host_supervisor_init(self_exe, g_rt.app_dir) == 0;
            if (launch) launcher_started(started);
            if (have_handoff) {
                if (started) host_handoff_restore(handoff_path);
                else os_file_remove(handoff_path);
                have_handoff = 0;
            }
            if (!started && !launch) {
                os_stderr_fmt("ERR split_spawn_failed\n");
                return 1;
            }
        } else {
            if (have_handoff) {
                os_file_remove(handoff_path);
                have_handoff = 0;
            }
            os_stderr_fmt("ERR split_self_exe_unavailable\n");
            return 1;
        }
        goto split_ready;
    }
    if (have_handoff) {
        os_file_remove(handoff_path);
        have_handoff = 0;
    }

#ifdef USE_LIBTCC_JIT
    os_file_stamp(g_rt.app_c_path, &g_rt.app_mtim);
    os_file_stamp(g_rt.app_state_path, &g_rt.state_mtim);

    double init_ms = 0.0;
    if (!jit_compile_app(&g_rt.procs, &init_ms)) {
        os_stderr_fmt("Initial libtcc JIT compile of %s failed:\n%s\n", g_rt.app_c_path, jit_last_error());
        jit_host_shutdown_arenas();
        platform_shutdown_app_extensions();
        backend_shutdown();
        if (g_rt.status_fd >= 0) os_file_close_handle(g_rt.status_fd);
        return 1;
    }
    g_rt.active_gen = jit_total_gens();
    g_rt.app_state_sz = g_rt.procs.state_size();
    char line[256];
    cstr_fmt(line, sizeof(line), "COMPILE_OK gen=%d compile_ms=%.2f state_bytes=%llu headless=%d", g_rt.active_gen, init_ms, (u64)g_rt.app_state_sz, g_rt.headless);
    platform_emit_status(line);
#else
    os_stderr_fmt("ERR jit_disabled\n");
    return 1;
#endif

    g_rt.app_state    = os_mem_calloc(1, (usize)g_rt.app_state_sz);
    g_rt.state_schema = jit_read_schema_for_marshal(g_rt.app_state_path);
    g_rt.pre_step_state = os_mem_alloc((usize)g_rt.app_state_sz);
    g_rt.pre_step_cap   = g_rt.app_state_sz;

    jit_register_bounds(g_rt.active_gen, g_rt.app_state, g_rt.app_state_sz,
                        &g_rt.draw_stream, &g_rt.host_api, &g_rt.frame_arena);
    jit_start_bg_clang(g_rt.active_gen);
    g_rt.procs.init(g_rt.app_state, &g_rt.draw_stream, &g_rt.host_api);

split_ready:
    ;

    double prev_t = platform_now_sec();
    double reload_accum = 0.0;
    double next_host_watch = prev_t + 0.15;
    int want_redraw = 1;
    int settle_frames = 0;
    int project_fast_pass = 0;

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

        if (g_rt.host_outdated && !g_rt.host_restart_requested &&
            !g_rt.headless && !g_rt.no_watch && !g_rt.no_host_watch &&
            !g_rt.timeline_paused && !g_rt.overlay.active &&
            !recorder_is_active() && !launcher_visible() &&
            g_rt.held_mouse == 0) {
            os_stderr_fmt("[host] auto-restarting with updated binary...\n");
            platform_emit_status("HOST_AUTO_RESTART");
            g_rt.host_restart_requested = 1;
            g_rt.running = 0;
            break;
        }
        if (!g_rt.running) break;

        FrameInput in;
        MemoryZero(&in, sizeof(in));
        input_prefill_frame(&in, dt);
        InputPrev prev = g_rt.has_prev_input ? (InputPrev)&g_rt.prev_input : NULL;

        if (g_rt.timeline_paused || launcher_visible()) {
            if (launcher_visible()) {
                FrameOutput blank = {0};
                backend_present(&g_rt.draw_stream, &blank, g_rt.mouse_pos, g_rt.win_w, g_rt.win_h);
            }
            host_publish_status_snapshot();
            if (mcp_stdio_on) mcp_stdio_poll(&in, prev);
            os_sleep_ms(10);
            continue;
        }
        if (!g_rt.no_watch && !g_rt.split_mode) {
            reload_accum += (double)dt;
            if (reload_accum >= 0.10) {
                reload_accum = 0.0;
                int cached = 0, crashed = 0, repro_fixed = 0, migrated = 0;
                double cms = 0.0, mms = 0.0;
                (void)jit_reload_app(0, &cached, &crashed, &repro_fixed, &migrated, &cms, &mms);
            }
        } else if (!g_rt.no_watch && g_rt.split_mode) {
            /* Split mode: Host watches mtimes and forwards reloads to the
               Guest (which owns the JIT). Same 100ms cadence/dedup as the
               in-process path; Guest replies are logged, not shown. */
            reload_accum += (double)dt;
            if (reload_accum >= 0.10) {
                reload_accum = 0.0;
                OsFileStamp st_app, st_state;
                int have_app = os_file_stamp(g_rt.app_c_path, &st_app);
                int have_state = os_file_stamp(g_rt.app_state_path, &st_state);
                int changed = 0;
                if (have_app && !os_file_stamp_eq(st_app, g_rt.app_mtim)) changed = 1;
                if (have_state && !os_file_stamp_eq(st_state, g_rt.state_mtim)) changed = 1;
                if (changed && host_supervisor_alive()) {
                    Scratch sc = scratch_begin(NULL, 0);
                    enum { WATCH_REPLY_CAP = 65536 };
                    char *rbuf = scratch_push_array(sc.arena, char, WATCH_REPLY_CAP);
                    if (host_supervisor_rpc("reload", rbuf, WATCH_REPLY_CAP)) {
                        os_stderr_fmt("[watch] guest reload: %s", rbuf);
                        if (have_app) g_rt.app_mtim = st_app;
                        if (have_state) g_rt.state_mtim = st_state;
                    }
                    scratch_end(sc);
                }
            }
        }

        if (g_rt.clang_dirty_redraw) {
            g_rt.clang_dirty_redraw = 0;
            if (!g_rt.headless) g_rt.force_redraw = 1;
        }
        if (g_rt.split_mode && host_supervisor_alive() && host_project_needs_redraw()) {
            g_rt.force_redraw = 1;
        }
        if (!g_rt.headless && recorder_is_active()) {
            want_redraw = 1;
        }

        int had_input_events = in.has_events;
        if (g_rt.force_redraw) {
            in.has_events = 1;
            want_redraw = 1;
            g_rt.force_redraw = 0;
        }

        int presented = 0;
        if (want_redraw || settle_frames > 0 || in.has_events || g_rt.overlay.active) {
            fastc_prof_begin("host_frame");
            int step_crashed = 0;
            FrameOutput out;
            MemoryZero(&out, sizeof(out));
            if (g_rt.split_mode) {
                fastc_prof_begin("host_supervisor_step");
                host_supervisor_step(&in, prev, &out, &step_crashed);
                fastc_prof_end();
                if (g_rt.guest_respawn_pending && !g_rt.overlay.active) {
                    /* respawn requested via overlay close / reload verb path */
                }
            } else {
                out = jit_safe_step(in, prev, &step_crashed);
            }
            int immediate_project_update = 0;
            if (!step_crashed) {
                want_redraw = out.want_continuous_redraw ? 1 : 0;
                if (want_redraw) {
                    settle_frames = 0;
                } else if (had_input_events && !g_rt.headless) {
                    /* Immediate-mode settle pass after interactive input so
                       post-click state transitions repaint before sleeping. */
                    settle_frames = 1;
                } else if (settle_frames > 0) {
                    settle_frames--;
                }
                if (g_rt.split_mode && host_project_needs_redraw()) {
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
                backend_present(&g_rt.draw_stream, &out, g_rt.mouse_pos, g_rt.win_w, g_rt.win_h);
                fastc_prof_end();
                presented = 1;
            }
            input_commit_frame(&in);
            fastc_prof_end();
            if (immediate_project_update) {
                host_publish_status_snapshot();
                if (mcp_stdio_on) mcp_stdio_poll(&in, prev);
                continue;
            }
        }
        host_publish_status_snapshot();

        if (mcp_stdio_on) mcp_stdio_poll(&in, prev);

        if (!g_rt.headless && g_rt.win_geom_dirty &&
            (frame_t0 - g_rt.win_geom_dirty_sec) >= 1.5) {
            host_window_state_save(&g_rt.win_geom);
            g_rt.win_geom_dirty = 0;
        }

        /* When VSync paced a presented frame and continuous redraw is active,
         * glXSwapBuffers already synced to vblank (no extra poll sleep).
         * When an event-driven app is idle, sleep in poll() up to the watch /
         * project-refresh cadence and wake immediately on X11 or stdio input. */
        int active_loop = want_redraw || settle_frames > 0 || g_rt.force_redraw || g_rt.overlay.active;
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
            if (mcp_stdio_on) wait_fds[nfds++] = mcp_stdio_fd();
            if (nfds > 0) os_poll_fds(wait_fds, nfds, wait_ms);
            else os_sleep_ms((u32)wait_ms);
        }
    }

    WindowGeometry final_geom;
    MemoryZero(&final_geom, sizeof(final_geom));
    backend_get_window_geometry(&final_geom);
    if (!g_rt.headless) host_window_state_save(&final_geom);

    char next_handoff_path[OS_PATH_MAX];
    next_handoff_path[0] = '\0';
    int saved_handoff = 0;
    int do_restart = g_rt.host_restart_requested && g_rt.exe_path[0] && saved_argv != NULL;
    if (do_restart && build_handoff_path(next_handoff_path)) {
        saved_handoff = host_handoff_save(next_handoff_path, &final_geom);
    }

    if (launch) launcher_save();
    if (g_rt.split_mode) host_supervisor_shutdown();
    probes_shutdown_all();
    if (g_rt.procs.shutdown && g_rt.app_state) g_rt.procs.shutdown(g_rt.app_state);
    fastc_shutdown(&g_rt.app);
    draw_stream_free(&g_rt.draw_stream);
    platform_shutdown_app_extensions();
    os_mem_free(g_rt.app_state);
    os_mem_free(g_rt.state_schema);
    os_mem_free(g_rt.prev_state_backup);
    os_mem_free(g_rt.prev_state_schema);
    os_mem_free(g_rt.pre_step_state);
    os_mem_free(g_rt.repro_state);
    os_mem_free(g_rt.repro_schema);
    if (mcp_stdio_on) mcp_stdio_shutdown();
    recorder_shutdown();
    jit_host_shutdown_arenas();
    jit_shutdown_all();
    backend_shutdown();
    fastc_prof_shutdown();
    if (g_rt.clang_mu) {
        os_mutex_destroy(g_rt.clang_mu);
        g_rt.clang_mu = NULL;
    }
    if (g_rt.status_fd >= 0) {
        os_file_close_handle(g_rt.status_fd);
        g_rt.status_fd = -1;
    }

    if (do_restart) {
        if (saved_handoff) os_env_set("FASTC_HANDOFF_PATH", next_handoff_path);
        if (!caller_prof_env) os_env_unset("FASTC_PROF_PATH");
        os_exec_replace(g_rt.exe_path, saved_argv);
        os_stderr_fmt("host: exec restart failed path=%s\n", g_rt.exe_path);
        if (saved_handoff) os_file_remove(next_handoff_path);
        os_mem_free(saved_argv);
        return 1;
    }
    os_mem_free(saved_argv);
    scratch_thread_release();
    return 0;
}
