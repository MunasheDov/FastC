/*
 * FastC Host Entry Point (~250 LOC).
 * Orchestrates modular layers:
 *   - host/jit_host.c       : libtcc JIT, -b bounds, Marshal migration, crash replay, clang check
 *   - host/ctl_server.c     : Localhost UDP RPC server (text + binary Marshal + C eval)
 *   - host/backend_x11_gl.c : Window, OpenGL, multi-size fonts, RGBA textures, X11 input, headless
 *   - ctl/main.c            : `fastc ctl ...` UDP control client (same binary)
 */

#include "host_internal.h"
#include <poll.h>
#include <signal.h>

PlatformRuntime g_rt;

static void handle_sigint(int sig) {
    (void)sig;
    g_rt.running = 0;
}

int ctl_main(int argc, char **argv);

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "ctl") == 0) {
        return ctl_main(argc - 1, argv + 1);
    }
    memset(&g_rt, 0, sizeof(g_rt));
    pthread_mutex_init(&g_rt.clang_mu, NULL);
    snprintf(g_rt.app_dir, sizeof(g_rt.app_dir), "apps/demo");
    g_rt.udp_port    = 9876;
    g_rt.use_bounds  = 1;
    g_rt.win_w       = 1280;
    g_rt.win_h       = 800;
    g_rt.status_path = "/tmp/fastc.log";
    g_rt.running     = 1;

    int jit_bench_only = 0;
    const char *status_out_path = NULL;
    static const char *const CLI_FLAGS[] = {
        "--app", "--udp-port", "--size", "--headless", "--no-watch",
        "--no-bounds", "--status-out", "--jit-bench", "--help", "--usage"
    };

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "--usage") == 0 || strcmp(argv[i], "-h") == 0) {
            ctl_print_cli_usage(stdout);
            return 0;
        } else if (strcmp(argv[i], "--jit-bench") == 0) {
            jit_bench_only = 1;
        } else if (strcmp(argv[i], "--no-bounds") == 0) {
            g_rt.use_bounds = 0;
        } else if (strcmp(argv[i], "--headless") == 0) {
            g_rt.headless = 1;
        } else if (strcmp(argv[i], "--no-watch") == 0) {
            g_rt.no_watch = 1;
        } else if (strcmp(argv[i], "--status-out") == 0 && i + 1 < argc) {
            status_out_path = argv[++i];
        } else if (strcmp(argv[i], "--udp-port") == 0 && i + 1 < argc) {
            g_rt.udp_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc) {
            int w = 0, h = 0;
            if (sscanf(argv[++i], "%dx%d", &w, &h) == 2 && w >= 200 && h >= 200) {
                g_rt.win_w = w;
                g_rt.win_h = h;
            } else {
                fprintf(stderr, "ERR bad_size expected=WxH (e.g. --size 960x720)\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--app") == 0 && i + 1 < argc) {
            snprintf(g_rt.app_dir, sizeof(g_rt.app_dir), "%s", argv[++i]);
        } else {
            const char *sug = platform_suggest(argv[i], CLI_FLAGS, (int)ArrayCount(CLI_FLAGS));
            fprintf(stderr, "ERR unknown_flag got=%s%s%s hint=\"--usage\"\n",
                    argv[i], sug ? " did_you_mean=" : "", sug ? sug : "");
            return 2;
        }
    }

    snprintf(g_rt.app_c_path,     sizeof(g_rt.app_c_path),     "%s/app.c",       g_rt.app_dir);
    snprintf(g_rt.app_state_path, sizeof(g_rt.app_state_path), "%s/app_state.h", g_rt.app_dir);

    g_rt.status_path = status_out_path ? status_out_path : "/tmp/fastc.log";
    g_rt.status_fp   = fopen(g_rt.status_path, "w");

    signal(SIGINT,  handle_sigint);
    signal(SIGTERM, handle_sigint);

#ifdef USE_LIBTCC_JIT
    if (jit_bench_only) {
        for (int i = 0; i < 4; i++) {
            PluginProcs bp;
            double ms = 0.0;
            int ok = jit_compile_app(&bp, &ms);
            printf("libtcc JIT compile #%d: %s in %.2f ms\n", i + 1, ok ? "OK" : "FAIL", ms);
            if (!ok) printf("%s\n", jit_last_error());
        }
        jit_shutdown_all();
        if (g_rt.status_fp) fclose(g_rt.status_fp);
        return 0;
    }
#else
    (void)jit_bench_only;
#endif

    if (!backend_init(g_rt.headless, g_rt.win_w, g_rt.win_h)) {
        if (g_rt.status_fp) fclose(g_rt.status_fp);
        return 1;
    }

    platform_init_app_extensions();
    jit_host_init_arenas();
    jit_host_init_host_api();
    g_rt.start_time_ns = platform_now_ns();

    if (g_rt.udp_port > 0) {
        if (ctl_server_init(g_rt.udp_port) < 0) {
            fprintf(stderr, "WARN udp_bind_failed port=%d\n", g_rt.udp_port);
        }
    }

#ifdef USE_LIBTCC_JIT
    struct stat init_st;
    if (stat(g_rt.app_c_path, &init_st) == 0)     g_rt.app_mtim   = init_st.st_mtim;
    if (stat(g_rt.app_state_path, &init_st) == 0) g_rt.state_mtim = init_st.st_mtim;

    double init_ms = 0.0;
    if (!jit_compile_app(&g_rt.procs, &init_ms)) {
        fprintf(stderr, "Initial libtcc JIT compile of %s failed:\n%s\n", g_rt.app_c_path, jit_last_error());
        ctl_server_shutdown();
        jit_host_shutdown_arenas();
        platform_shutdown_app_extensions();
        backend_shutdown();
        if (g_rt.status_fp) fclose(g_rt.status_fp);
        return 1;
    }
    g_rt.active_gen = jit_total_gens();
    g_rt.app_state_sz = g_rt.procs.state_size();
    char line[256];
    snprintf(line, sizeof(line), "COMPILE_OK gen=%d compile_ms=%.2f state_bytes=%lu headless=%d",
             g_rt.active_gen, init_ms, (unsigned long)g_rt.app_state_sz, g_rt.headless);
    platform_emit_status(line);
#else
    fprintf(stderr, "ERR jit_disabled\n");
    return 1;
#endif

    g_rt.app_state    = calloc(1, (size_t)g_rt.app_state_sz);
    g_rt.state_schema = jit_read_schema_for_marshal(g_rt.app_state_path);
    g_rt.pre_step_state = malloc((size_t)g_rt.app_state_sz);
    g_rt.pre_step_cap   = g_rt.app_state_sz;

    jit_register_bounds(g_rt.active_gen, g_rt.app_state, g_rt.app_state_sz,
                        &g_rt.mu_ctx, &g_rt.host_api, &g_rt.frame_arena);
    jit_start_bg_clang(g_rt.active_gen);
    g_rt.procs.init(g_rt.app_state, &g_rt.mu_ctx, &g_rt.host_api);

    double prev_t = platform_now_sec();
    double reload_accum = 0.0;

    while (g_rt.running) {
        double frame_t0 = platform_now_sec();
        float dt = (float)(frame_t0 - prev_t);
        if (dt > 0.1f) dt = 0.1f;
        prev_t = frame_t0;

        FrameInput in;
        memset(&in, 0, sizeof(in));
        in.struct_size = (U32)sizeof(FrameInput);
        in.dt          = dt;
        in.time_ns     = platform_now_ns() - g_rt.start_time_ns;
        memcpy(in.keys_down, g_rt.held_keys, sizeof(g_rt.held_keys));
        if (g_rt.pending_keys_pressed[0] | g_rt.pending_keys_pressed[1] |
            g_rt.pending_keys_pressed[2] | g_rt.pending_keys_pressed[3]) {
            memcpy(in.keys_pressed, g_rt.pending_keys_pressed, sizeof(g_rt.pending_keys_pressed));
            memset(g_rt.pending_keys_pressed, 0, sizeof(g_rt.pending_keys_pressed));
            in.has_events = 1;
        }
        if (g_rt.pending_wheel_x != 0.0f || g_rt.pending_wheel_y != 0.0f) {
            in.wheel_x += g_rt.pending_wheel_x;
            in.wheel_y += g_rt.pending_wheel_y;
            g_rt.pending_wheel_x = g_rt.pending_wheel_y = 0.0f;
            in.has_events = 1;
        }

        backend_pump_events(&in);

        if (!g_rt.no_watch) {
            reload_accum += (double)dt;
            if (reload_accum >= 0.10) {
                reload_accum = 0.0;
                int cached = 0, crashed = 0, repro_fixed = 0, migrated = 0;
                double cms = 0.0, mms = 0.0;
                (void)jit_reload_app(0, &cached, &crashed, &repro_fixed, &migrated, &cms, &mms);
            }
        }

        if (g_rt.clang_dirty_redraw) {
            g_rt.clang_dirty_redraw = 0;
            g_rt.force_redraw = 1;
        }

        in.screen_w  = g_rt.win_w;
        in.screen_h  = g_rt.win_h;
        in.mouse_pos = g_rt.mouse_pos;
        if (g_rt.force_redraw) {
            in.has_events = 1;
            g_rt.force_redraw = 0;
        }

        int step_crashed = 0;
        FrameOutput out = jit_safe_step(in, &step_crashed);
        if (out.did_draw) {
            backend_present(&g_rt.mu_ctx, &out, g_rt.mouse_pos, g_rt.win_w, g_rt.win_h);
        }

        ctl_server_poll(&in);

        double elapsed = platform_now_sec() - frame_t0;
        if (elapsed < 0.016) {
            int wait_ms = (int)((0.016 - elapsed) * 1000.0);
            if (wait_ms > 0) {
                struct pollfd pfds[2];
                int nfds = 0;
                int bfd = backend_event_fd();
                if (bfd >= 0) {
                    pfds[nfds].fd = bfd;
                    pfds[nfds].events = POLLIN;
                    nfds++;
                }
                int ufd = ctl_server_fd();
                if (ufd >= 0) {
                    pfds[nfds].fd = ufd;
                    pfds[nfds].events = POLLIN;
                    nfds++;
                }
                if (nfds > 0) poll(pfds, (nfds_t)nfds, wait_ms);
                else usleep((useconds_t)(wait_ms * 1000));
            }
        }
    }

    if (g_rt.procs.shutdown && g_rt.app_state) g_rt.procs.shutdown(g_rt.app_state);
    platform_shutdown_app_extensions();
    free(g_rt.app_state);
    free(g_rt.state_schema);
    free(g_rt.prev_state_backup);
    free(g_rt.prev_state_schema);
    free(g_rt.pre_step_state);
    free(g_rt.repro_state);
    free(g_rt.repro_schema);
    ctl_server_shutdown();
    jit_host_shutdown_arenas();
    jit_shutdown_all();
    backend_shutdown();
    if (g_rt.status_fp) fclose(g_rt.status_fp);
    return 0;
}
