/*
 * export/main.c - Standalone export runtime ("platform_min").
 *
 * Links an app's app.c DIRECTLY (no libtcc, no IPC, no MCP/UDP/agent code):
 * guest_adapter.c bridges setup/draw to the runtime entry points in-process.
 * Reuses the X11/GL backend + HostAPI services (measure/clipboard/rng/
 * scoped saves) with a minimal frame loop. Build with:
 *   make export APP=tetris        ->  bin/<app>-standalone
 * Windows/WASM: same shape (swap backend_x11_gl.c for a platform backend;
 * the seam is backend_init/present/pump/measure only).
 */

#include <math.h>
#include <poll.h>
#include <signal.h>

#include "host_internal.h"
#include "os.h"

/* Backend + prefill share PlatformRuntime (host/host_internal.h). */
PlatformRuntime g_rt;

extern int   backend_init(int headless, int win_w, int win_h);
extern void  backend_shutdown(void);
extern void  backend_pump_events(void);
extern int   backend_event_fd(void);
extern void  backend_present(const DrawStream *ds, const FrameOutput *out, Vec2 mp, int win_w, int win_h);
extern float backend_measure_text(i32 font_tag, float font_px, const char *text, i32 len);
extern void  backend_set_clipboard(const char *text);
extern i32   backend_upload_texture(i32 tex_id, i32 w, i32 h, const u8 *rgba);

extern u32 app_api_version(void);
extern u64 app_state_size(void);
extern void app_init(void *state, DrawStream *ds, const HostAPI *host);
extern FrameOutput app_step(void *state, Arena *arena, DrawStream *ds, FrameInput in, InputPrev prev);
extern void app_shutdown(void *state);

static volatile int g_running = 1;
static void on_sig(int sig) {
    (void)sig;
    g_running = 0;
}

static float math_powf_(float x, float y) { return powf(x, y); }
static float math_cbrtf_(float x) { return cbrtf(x); }
static float math_expf_(float x) { return expf(x); }

static const char *g_app_dir = "apps/demo";

static u64 rng_seed_fn(void) {
    return os_random_u64();
}

static int save_ok(const char *name) {
    if (!name || !name[0]) return 0;
    for (const char *p = name; *p; p++) {
        u8 c = (u8)*p;
        if (!(ascii_is_alnum(c) || c == '_' || c == '-' || c == '.')) return 0;
    }
    if (cstr_find(name, "..")) return 0;
    return 1;
}

static i32 save_file_fn(const char *name, const void *data, u64 size) {
    if (!save_ok(name) || (!data && size > 0)) return 0;
    char dir[384], path[512];
    cstr_fmt(dir, sizeof(dir), "%s/.save", g_app_dir);
    os_dir_ensure(dir);
    cstr_fmt(path, sizeof(path), "%s/%s", dir, name);
    return os_file_write_all(path, data, (usize)size) ? 1 : 0;
}

static i32 load_file_fn(const char *name, void *buf, u64 cap, u64 *out_size) {
    if (!save_ok(name) || !buf) return 0;
    char path[512];
    cstr_fmt(path, sizeof(path), "%s/.save/%s", g_app_dir, name);
    usize r = 0;
    if (!os_file_read_prefix(path, buf, (usize)cap, &r, NULL)) return 0;
    if (out_size) *out_size = (u64)r;
    return 1;
}

static void *no_extension(const char *name) {
    (void)name;
    return NULL;
}

static double now_sec(void) {
    return (double)os_now_ns() * 1e-9;
}
static u64 now_ns(void) {
    return os_now_ns();
}

int main(int argc, char **argv) {
    int headless = 0, win_w = 1280, win_h = 800;
    u64 start_ns = now_ns();
    for (int i = 1; i < argc; i++) {
        if (cstr_eq(argv[i], "--app") && i + 1 < argc) g_app_dir = argv[++i];
        else if (cstr_eq(argv[i], "--headless")) headless = 1;
        else if (cstr_eq(argv[i], "--size") && i + 1 < argc) {
            const char *s = argv[++i];
            const char *ex = NULL, *ey = NULL;
            i64 pw = cstr_parse_i64_prefix(s, &ex);
            i64 ph = (ex && ex > s && (*ex == 'x' || *ex == 'X')) ? cstr_parse_i64_prefix(ex + 1, &ey) : 0;
            if (ey && ey > ex + 1 && *ey == '\0') {
                win_w = (int)pw;
                win_h = (int)ph;
            }
        } else if (cstr_eq(argv[i], "--help") || cstr_eq(argv[i], "--usage")) {
            os_stdout_fmt("usage: %s [--app <dir>] [--size WxH] [--headless]\n", argv[0]);
            return 0;
        }
    }

    if (app_api_version() != PLATFORM_PLUGIN_API_VERSION) {
        os_stderr_fmt("ERR standalone api_version mismatch\n");
        return 1;
    }
    if (!backend_init(headless, win_w, win_h)) return 1;

    HostAPI host;
    memset(&host, 0, sizeof(host));
    host.api_version = PLATFORM_PLUGIN_API_VERSION;
    host.struct_size = (u32)sizeof(HostAPI);
    host.measure_text = backend_measure_text;
    host.set_clipboard = backend_set_clipboard;
    host.math_powf = math_powf_;
    host.math_cbrtf = math_cbrtf_;
    host.math_expf = math_expf_;
    host.get_extension = no_extension;
    host.upload_texture = backend_upload_texture;
    host.rng_seed = rng_seed_fn;
    host.save_file = save_file_fn;
    host.load_file = load_file_fn;
    host.audio_push = host_audio_push;
    host.audio_tone = host_audio_tone;
    host.audio_stats = host_audio_stats;
    audio_init();

    u64 state_sz = app_state_size();
    void *state = os_mem_calloc(1, (usize)state_sz);
    if (!state) {
        backend_shutdown();
        return 1;
    }

    /* Host runtime state (backend/prefill write here). */
    memset(&g_rt, 0, sizeof(g_rt));
    g_rt.win_w = win_w;
    g_rt.win_h = win_h;
    g_rt.start_time_ns = start_ns;
    g_rt.running = 1;
    cstr_fmt(g_rt.app_dir, sizeof(g_rt.app_dir), "%s", g_app_dir);
    cstr_fmt(g_rt.app_c_path, sizeof(g_rt.app_c_path), "%s/app.c", g_app_dir);
    cstr_fmt(g_rt.app_state_path, sizeof(g_rt.app_state_path), "%s/app_state.h", g_app_dir);
    pthread_mutex_init(&g_rt.clang_mu, NULL);

    DrawStream *ds = &g_rt.draw_stream;
    draw_stream_init(ds);
    Arena *arena = &g_rt.frame_arena;
    static unsigned char arena_mem[4 * 1024 * 1024];
    *arena = arena_from_buffer(arena_mem, sizeof(arena_mem));

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    app_init(state, ds, &host);

    double prev_t = now_sec();

    while (g_running) {
        double t0 = now_sec();
        float dt = (float)(t0 - prev_t);
        if (dt > 0.1f) dt = 0.1f;
        if (dt < 0.0f) dt = 0.0f;
        prev_t = t0;

        backend_pump_events();
        if (!g_rt.running) break; /* Window manager requested close. */

        FrameInput in;
        memset(&in, 0, sizeof(in));
        input_prefill_frame(&in, dt);
        InputPrev prev = g_rt.has_prev_input ? (InputPrev)&g_rt.prev_input : NULL;

        *arena = arena_from_buffer(arena_mem, sizeof(arena_mem));
        FrameOutput out = app_step(state, arena, ds, in, prev);
        if (out.did_draw) {
            Vec2 mp;
            mp.x = in.mouse_x;
            mp.y = in.mouse_y;
            backend_present(ds, &out, mp, win_w, win_h);
        }
        input_commit_frame(&in);

        double elapsed = now_sec() - t0;
        if (elapsed < 0.016) {
            int wait_ms = (int)((0.016 - elapsed) * 1000.0);
            if (wait_ms > 0) {
                struct pollfd pfd;
                int bfd = backend_event_fd();
                if (bfd >= 0) {
                    pfd.fd = bfd;
                    pfd.events = POLLIN;
                    pfd.revents = 0;
                    poll(&pfd, 1, wait_ms);
                } else {
                    usleep((useconds_t)(wait_ms * 1000));
                }
            }
        }
    }

    app_shutdown(state);
    draw_stream_free(ds);
    os_mem_free(state);
    backend_shutdown();
    (void)argc;
    return 0;
}
