/*
 * guest.c - Host/Guest split: Guest process + Host supervisor.
 *
 * Guest (--guest): runs the JIT host logic (compile/step/eval/reload) with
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
#include "marshal.h"
#include <poll.h>
#include <signal.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <fcntl.h>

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

static void crash_copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    size_t i = 0;
    if (src) for (; src[i] && i + 1 < cap; i++) dst[i] = src[i];
    dst[i] = '\0';
}

void crash_report_write_bounds(const char *file, int line, const char *func, const char *msg) {
    CrashReport *cr = g_rt.crash_report;
    if (!cr) return;
    crash_begin_write();
    cr->kind = 1;
    cr->line = line;
    crash_copy_str(cr->file, sizeof(cr->file), file);
    crash_copy_str(cr->func, sizeof(cr->func), func);
    crash_copy_str(cr->msg, sizeof(cr->msg), msg);
    cr->gen = (uint32)g_rt.active_gen;
    cr->state_bytes = (uint64)g_rt.app_state_sz;
    cr->magic = CRASH_REPORT_MAGIC;
    /* Backtrace frames are in jit_host globals (g_bt_frames) — snapshot via
       accessor below when available; bounds cb already captured them. */
    extern int guest_bt_snapshot(char out[][128], int max);
    cr->bt_count = guest_bt_snapshot(cr->bt, CRASH_BT_MAX);
    crash_end_write();
}

static void guest_fatal_handler(int sig) {
    CrashReport *cr = g_rt.crash_report;
    if (cr) {
        crash_begin_write();
        cr->kind = (sig == SIGBUS) ? 3 : (sig == SIGABRT) ? 4 : (sig == SIGFPE) ? 5 : 2;
        cr->line = 0;
        crash_copy_str(cr->file, sizeof(cr->file), g_rt.app_c_path);
        crash_copy_str(cr->func, sizeof(cr->func), "signal");
        crash_copy_str(cr->msg, sizeof(cr->msg), strsignal(sig) ? strsignal(sig) : "fatal signal");
        cr->gen = (uint32)g_rt.active_gen;
        cr->state_bytes = (uint64)g_rt.app_state_sz;
        cr->magic = CRASH_REPORT_MAGIC;
        /* Best-effort backtrace: libtcc frames are in g_bt_* globals. */
        extern int guest_bt_snapshot(char out[][128], int max);
        cr->bt_count = guest_bt_snapshot(cr->bt, CRASH_BT_MAX);
        crash_end_write();
    }
    _exit(GUEST_EXIT_CRASH);
}

void crash_report_write_signal(int sig) { guest_fatal_handler(sig); }

void guest_install_crash_handlers(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = guest_fatal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
}

/* ================= IPC framing ================= */
static int ipc_write_all(int fd, const void *buf, size_t len) {
    const unsigned char *p = (const unsigned char *)buf;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) { if (errno == EINTR) continue; return -1; }
        if (n == 0) return -1;
        p += (size_t)n; len -= (size_t)n;
    }
    return 0;
}

static int ipc_read_all(int fd, void *buf, size_t len) {
    unsigned char *p = (unsigned char *)buf;
    while (len > 0) {
        ssize_t n = read(fd, p, len);
        if (n < 0) { if (errno == EINTR) continue; return -1; }
        if (n == 0) return -1; /* EOF */
        p += (size_t)n; len -= (size_t)n;
    }
    return 0;
}

static int ipc_send(int fd, uint32 type, const void *payload, uint32 len) {
    uint32 hdr[2];
    hdr[0] = type; hdr[1] = len;
    if (ipc_write_all(fd, hdr, sizeof(hdr)) < 0) return -1;
    if (len > 0 && ipc_write_all(fd, payload, len) < 0) return -1;
    return 0;
}

static int ipc_recv(int fd, uint32 *type_out, unsigned char **payload_out, uint32 *len_out) {
    uint32 hdr[2];
    if (ipc_read_all(fd, hdr, sizeof(hdr)) < 0) return -1;
    if (hdr[1] > GMSG_MAX_PAYLOAD) return -1;
    unsigned char *buf = NULL;
    if (hdr[1] > 0) {
        buf = (unsigned char *)malloc(hdr[1]);
        if (!buf) return -1;
        if (ipc_read_all(fd, buf, hdr[1]) < 0) { free(buf); return -1; }
    }
    *type_out = hdr[0];
    *payload_out = buf;
    *len_out = hdr[1];
    return 0;
}

/* ================= mu command serialization ================= */
static int wire_cmd_size(const mu_Command *cmd) {
    switch (cmd->type) {
        case MU_COMMAND_CLIP: return (int)sizeof(WireCmd);
        case MU_COMMAND_RECT: return (int)sizeof(WireCmd);
        case MU_COMMAND_TEXT: return (int)(sizeof(WireCmd) + strlen(cmd->text.str) + 1);
        case MU_COMMAND_ICON: return (int)sizeof(WireCmd);
        default: return 0;
    }
}

static void wire_cmd_pack(WireCmd *w, const mu_Command *cmd) {
    memset(w, 0, sizeof(*w));
    w->type = cmd->type;
    switch (cmd->type) {
        case MU_COMMAND_CLIP:
            w->u.rect.x = cmd->clip.rect.x; w->u.rect.y = cmd->clip.rect.y;
            w->u.rect.w = cmd->clip.rect.w; w->u.rect.h = cmd->clip.rect.h;
            w->u.rect.rgba = 0;
            break;
        case MU_COMMAND_RECT:
            w->u.rect.x = cmd->rect.rect.x; w->u.rect.y = cmd->rect.rect.y;
            w->u.rect.w = cmd->rect.rect.w; w->u.rect.h = cmd->rect.rect.h;
            w->u.rect.rgba = ((uint32)cmd->rect.color.r | ((uint32)cmd->rect.color.g << 8) | ((uint32)cmd->rect.color.b << 16) | ((uint32)cmd->rect.color.a << 24));
            break;
        case MU_COMMAND_TEXT:
            w->u.text.font_tag = (S32)(usize)cmd->text.font;
            w->u.text.x = cmd->text.pos.x; w->u.text.y = cmd->text.pos.y;
            w->u.text.rgba = ((uint32)cmd->text.color.r | ((uint32)cmd->text.color.g << 8) | ((uint32)cmd->text.color.b << 16) | ((uint32)cmd->text.color.a << 24));
            w->u.text.str_len = (uint32)strlen(cmd->text.str);
            break;
        case MU_COMMAND_ICON:
            w->u.icon.x = cmd->icon.rect.x; w->u.icon.y = cmd->icon.rect.y;
            w->u.icon.w = cmd->icon.rect.w; w->u.icon.h = cmd->icon.rect.h;
            w->u.icon.icon_id = cmd->icon.id;
            w->u.icon.rgba = ((uint32)cmd->icon.color.r | ((uint32)cmd->icon.color.g << 8) | ((uint32)cmd->icon.color.b << 16) | ((uint32)cmd->icon.color.a << 24));
            break;
        default: break;
    }
}

/* Serialize Guest mu_Context commands + FrameOutput into a FRAME payload.
   Single exact pass: count and pack the same supported commands, growing
   the output as needed. Earlier multi-walk counting could diverge when
   jump/unsupported entries were present, truncating later panels. */
static int build_frame_payload(const FrameOutput *out, unsigned char **out_buf, uint32 *out_len) {
    size_t cap = sizeof(FrameWireHeader) + 64 * 1024;
    unsigned char *buf = (unsigned char *)malloc(cap);
    if (!buf) return -1;

    FrameWireHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    pthread_mutex_lock(&g_rt.clang_mu);
    hdr.clang_done = g_rt.clang_done;
    hdr.clang_gen = g_rt.clang_gen;
    hdr.clang_warns = g_rt.clang_warns;
    hdr.clang_errs = g_rt.clang_errs;
    pthread_mutex_unlock(&g_rt.clang_mu);
    hdr.did_draw = out->did_draw;
    hdr.want_continuous_redraw = out->want_continuous_redraw;
    hdr.want_hand_cursor = out->want_hand_cursor;
    hdr.font_px = out->font_px;
    hdr.window_width = out->window_size.x;
    hdr.window_height = out->window_size.y;
    hdr.copy_toast_timer = out->copy_toast_timer;
    hdr.copy_toast_x = out->copy_toast_pos.x;
    hdr.copy_toast_y = out->copy_toast_pos.y;
    hdr.title_len = out->window_title ? (uint32)strlen(out->window_title) + 1 : 0;
    hdr.tooltip_len = out->tooltip_text ? (uint32)strlen(out->tooltip_text) + 1 : 0;

    size_t initial = sizeof(hdr) + (size_t)hdr.title_len + hdr.tooltip_len;
    if (initial > cap) {
        unsigned char *grown = realloc(buf, initial);
        if (!grown) { free(buf); return -1; }
        buf = grown; cap = initial;
    }
    size_t off = sizeof(hdr);
    if (hdr.title_len) { memcpy(buf + off, out->window_title, hdr.title_len); off += hdr.title_len; }
    if (hdr.tooltip_len) { memcpy(buf + off, out->tooltip_text, hdr.tooltip_len); off += hdr.tooltip_len; }

    mu_Command *cmd = NULL;
    int guard = 0;
    uint32 ncmd = 0;
    while (mu_next_command(&g_rt.mu_ctx, &cmd)) {
        if (++guard > 100000) {
            if (getenv("FASTC_GUEST_DEBUG")) fprintf(stderr, "[guest] walk spin: type=%d size=%d idx=%u\n", cmd->base.type, cmd->base.size, ncmd);
            break;
        }
        int isz = wire_cmd_size(cmd);
        if (isz <= 0) continue;
        size_t text_bytes = (cmd->type == MU_COMMAND_TEXT) ? strlen(cmd->text.str) + 1 : 0;
        size_t needed = off + sizeof(WireCmd) + text_bytes;
        if (needed > cap) {
            size_t ncap = cap * 2;
            while (ncap < needed) ncap *= 2;
            unsigned char *nb = (unsigned char *)realloc(buf, ncap);
            if (!nb) { free(buf); return -1; }
            buf = nb; cap = ncap;
        }
        WireCmd w;
        wire_cmd_pack(&w, cmd);
        memcpy(buf + off, &w, sizeof(w));
        off += sizeof(w);
        if (text_bytes) {
            memcpy(buf + off, cmd->text.str, text_bytes);
            off += text_bytes;
        }
        ncmd++;
    }

    hdr.cmd_count = ncmd;
    memcpy(buf, &hdr, sizeof(hdr));
    *out_buf = buf;
    *out_len = (uint32)off;
    return 0;
}

/* ================= Guest main loop ================= */
static void send_status(int fd, const char *line) {
    ipc_send(fd, GMSG_STATUS, line, (uint32)strlen(line));
}

int guest_run(int ipc_fd, int crash_fd, const char *app_dir) {
    g_rt.is_guest = 1;
    g_rt.guest_ipc_fd = ipc_fd;
    snprintf(g_rt.app_dir, sizeof(g_rt.app_dir), "%s", app_dir);
    snprintf(g_rt.app_c_path, sizeof(g_rt.app_c_path), "%s/app.c", app_dir);
    snprintf(g_rt.app_state_path, sizeof(g_rt.app_state_path), "%s/app_state.h", app_dir);
    g_rt.use_bounds = 1;
    g_rt.win_w = 1280; g_rt.win_h = 800;
    /* Load the same font metrics as the windowed Host, without creating GL.
       Otherwise layout uses the fallback width while Host draws real glyphs. */
    g_rt.headless = 1;
    if (!backend_init(1, g_rt.win_w, g_rt.win_h)) return 1;
    g_rt.status_path = "/tmp/fastc-guest.log";
    g_rt.status_fp = fopen(g_rt.status_path, "w");
    memset(&g_rt.prev_input, 0, sizeof(g_rt.prev_input));
    g_rt.has_prev_input = 0;

    /* CrashReport mapping */
    if (crash_fd >= 0) {
        void *m = mmap(NULL, sizeof(CrashReport), PROT_READ | PROT_WRITE, MAP_SHARED, crash_fd, 0);
        if (m != MAP_FAILED) g_rt.crash_report = (CrashReport *)m;
    }
    guest_install_crash_handlers();

    pthread_mutex_init(&g_rt.clang_mu, NULL);
    platform_init_app_extensions();
    jit_host_init_arenas();
    jit_host_init_host_api();
    /* Guest audio is forwarded to the Host (which owns the device):
       replace local tone/push with IPC-emitting shims. */
    {
        extern S32 guest_audio_tone_fwd(F32 freq, S32 ms, F32 vol);
        extern S32 guest_audio_push_fwd(const F32 *s, S32 frames, S32 ch);
        g_rt.host_api.audio_tone = guest_audio_tone_fwd;
        g_rt.host_api.audio_push = guest_audio_push_fwd;
    }
    /* Guest never trusts HostAPI file paths from Host; saves stay Guest-local
       under app_dir/.save via host_api (same code as in-process mode). */

#ifdef USE_LIBTCC_JIT
    double init_ms = 0.0;
    if (!jit_compile_app(&g_rt.procs, &init_ms)) {
        char line[1024];
        snprintf(line, sizeof(line), "ERR guest_compile_failed: %s", jit_last_error());
        send_status(ipc_fd, line);
        _exit(2);
    }
    g_rt.active_gen = jit_total_gens();
    g_rt.app_state_sz = g_rt.procs.state_size();
    {
        char line[256];
        snprintf(line, sizeof(line), "COMPILE_OK gen=%d compile_ms=%.2f state_bytes=%lu headless=1 guest=1",
                 g_rt.active_gen, init_ms, (unsigned long)g_rt.app_state_sz);
        send_status(ipc_fd, line);
        /* Also mirror to guest log file. */
        platform_emit_status(line);
    }
#else
    send_status(ipc_fd, "ERR guest_jit_disabled");
    _exit(2);
#endif

    g_rt.app_state = calloc(1, (size_t)g_rt.app_state_sz);
    g_rt.state_schema = jit_read_schema_for_marshal(g_rt.app_state_path);
    g_rt.pre_step_state = malloc((size_t)g_rt.app_state_sz);
    g_rt.pre_step_cap = g_rt.app_state_sz;
    jit_register_bounds(g_rt.active_gen, g_rt.app_state, g_rt.app_state_sz,
                        &g_rt.mu_ctx, &g_rt.host_api, &g_rt.frame_arena);
    jit_start_bg_clang(g_rt.active_gen);
    g_rt.procs.init(g_rt.app_state, &g_rt.mu_ctx, &g_rt.host_api);

    FrameInput cur;
    memset(&cur, 0, sizeof(cur));
    int have_cur = 0;

    for (;;) {
        uint32 type = 0, len = 0;
        unsigned char *payload = NULL;
        if (ipc_recv(ipc_fd, &type, &payload, &len) < 0) break; /* Host gone */

        switch (type) {
            case GMSG_PREFILL: {
                if (len >= sizeof(FrameInput)) {
                    memcpy(&cur, payload, sizeof(FrameInput));
                    have_cur = 1;
                    /* Replay mu input events into Guest mu_Context so widgets
                       behave identically to in-process mode. FrameInput carries
                       held/went edges + text; mousemove/scroll/wheel too. */
                    mu_input_mousemove(&g_rt.mu_ctx, (int)cur.mouse_x, (int)cur.mouse_y);
                    if (cur.mouse_went_down & (1u << MOUSE_BUTTON_LEFT)) mu_input_mousedown(&g_rt.mu_ctx, (int)cur.mouse_x, (int)cur.mouse_y, MU_MOUSE_LEFT);
                    if (cur.mouse_went_down & (1u << MOUSE_BUTTON_MIDDLE)) mu_input_mousedown(&g_rt.mu_ctx, (int)cur.mouse_x, (int)cur.mouse_y, MU_MOUSE_MIDDLE);
                    if (cur.mouse_went_down & (1u << MOUSE_BUTTON_RIGHT)) mu_input_mousedown(&g_rt.mu_ctx, (int)cur.mouse_x, (int)cur.mouse_y, MU_MOUSE_RIGHT);
                    if (cur.mouse_went_up & (1u << MOUSE_BUTTON_LEFT)) mu_input_mouseup(&g_rt.mu_ctx, (int)cur.mouse_x, (int)cur.mouse_y, MU_MOUSE_LEFT);
                    if (cur.mouse_went_up & (1u << MOUSE_BUTTON_MIDDLE)) mu_input_mouseup(&g_rt.mu_ctx, (int)cur.mouse_x, (int)cur.mouse_y, MU_MOUSE_MIDDLE);
                    if (cur.mouse_went_up & (1u << MOUSE_BUTTON_RIGHT)) mu_input_mouseup(&g_rt.mu_ctx, (int)cur.mouse_x, (int)cur.mouse_y, MU_MOUSE_RIGHT);
                    if (cur.wheel_x != 0.0f || cur.wheel_y != 0.0f)
                        mu_input_scroll(&g_rt.mu_ctx, (int)cur.wheel_x, (int)cur.wheel_y);
                    if (cur.text_len > 0) {
                        char tb[HOST_TEXT_INPUT_MAX + 1];
                        size_t tn = cur.text_len < HOST_TEXT_INPUT_MAX ? cur.text_len : HOST_TEXT_INPUT_MAX;
                        memcpy(tb, cur.text, tn); tb[tn] = '\0';
                        mu_input_text(&g_rt.mu_ctx, tb);
                    }
                    /* Modifier keys for microui (shift/ctrl/alt from held masks). */
                    if (key_is_held(&cur, KEY_SHIFT)) mu_input_keydown(&g_rt.mu_ctx, MU_KEY_SHIFT);
                    if (key_went_up(&cur, KEY_SHIFT)) mu_input_keyup(&g_rt.mu_ctx, MU_KEY_SHIFT);
                    if (key_is_held(&cur, KEY_CTRL)) mu_input_keydown(&g_rt.mu_ctx, MU_KEY_CTRL);
                    if (key_went_up(&cur, KEY_CTRL)) mu_input_keyup(&g_rt.mu_ctx, MU_KEY_CTRL);
                    if (key_is_held(&cur, KEY_ALT)) mu_input_keydown(&g_rt.mu_ctx, MU_KEY_ALT);
                    if (key_went_up(&cur, KEY_ALT)) mu_input_keyup(&g_rt.mu_ctx, MU_KEY_ALT);
                    if (key_went_down(&cur, KEY_BACKSPACE)) mu_input_keydown(&g_rt.mu_ctx, MU_KEY_BACKSPACE);
                    if (key_went_up(&cur, KEY_BACKSPACE)) mu_input_keyup(&g_rt.mu_ctx, MU_KEY_BACKSPACE);
                    if (key_went_down(&cur, KEY_ENTER)) mu_input_keydown(&g_rt.mu_ctx, MU_KEY_RETURN);
                    if (key_went_up(&cur, KEY_ENTER)) mu_input_keyup(&g_rt.mu_ctx, MU_KEY_RETURN);
                }
                break;
            }
            case GMSG_STEP: {
                if (!have_cur) { FrameInput z; memset(&z, 0, sizeof(z)); cur = z; have_cur = 1; }
                InputPrev prev = g_rt.has_prev_input ? (InputPrev)&g_rt.prev_input : NULL;
                int crashed = 0;
                if (getenv("FASTC_GUEST_DEBUG")) fprintf(stderr, "[guest] step in\n");
                FrameOutput out = jit_safe_step(cur, prev, &crashed);
                if (getenv("FASTC_GUEST_DEBUG")) fprintf(stderr, "[guest] step done crashed=%d did_draw=%d\n", crashed, out.did_draw);
                /* In guest mode jit_safe_step traps exit the process via the
                   bounds callback (see guest bounds hook), so crashed here
                   means rollback already happened in-process. Still reply. */
                unsigned char *fb = NULL; uint32 flen = 0;
                if (getenv("FASTC_GUEST_DEBUG")) fprintf(stderr, "[guest] building frame\n");
                if (build_frame_payload(&out, &fb, &flen) == 0) {
                    if (getenv("FASTC_GUEST_DEBUG")) fprintf(stderr, "[guest] frame built len=%u sending\n", flen);
                    ipc_send(ipc_fd, GMSG_FRAME, fb, flen);
                    if (getenv("FASTC_GUEST_DEBUG")) fprintf(stderr, "[guest] frame sent\n");
                    free(fb);
                } else {
                    ipc_send(ipc_fd, GMSG_FRAME, NULL, 0);
                }
                probe_fire_all(&cur, prev, g_rt.history_total);
                input_commit_frame(&cur);
                break;
            }
            case GMSG_EVAL: {
                char *rbuf = NULL; size_t rlen = 0;
                FILE *mf = open_memstream(&rbuf, &rlen);
                if (mf) {
                    (payload ? (char *)payload : (char *)"")[len < 60000 ? len : 60000] = '\0';
                    FrameInput *ein = &cur;
                    InputPrev prev = g_rt.has_prev_input ? (InputPrev)&g_rt.prev_input : NULL;
                    cmd_execute_eval((const char *)payload, mf, ein, prev);
                    fclose(mf);
                    ipc_send(ipc_fd, GMSG_REPLY, rbuf ? rbuf : "", (uint32)strlen(rbuf ? rbuf : ""));
                    free(rbuf);
                }
                break;
            }
            case GMSG_RELOAD: {
                int force = (len > 0 && payload && payload[0]) ? 1 : 0;
                char *rbuf = NULL; size_t rlen = 0;
                FILE *mf = open_memstream(&rbuf, &rlen);
                if (mf) {
                    char line[1024];
                    /* Reuse cmd line path for identical reply text. */
                    char cmdbuf[64];
                    snprintf(cmdbuf, sizeof(cmdbuf), "%s", force ? "reload force" : "reload");
                    FrameInput *ein = &cur;
                    InputPrev prev = g_rt.has_prev_input ? (InputPrev)&g_rt.prev_input : NULL;
                    cmd_execute_line(cmdbuf, mf, ein, prev);
                    fclose(mf);
                    ipc_send(ipc_fd, GMSG_REPLY, rbuf ? rbuf : "", (uint32)strlen(rbuf ? rbuf : ""));
                    free(rbuf);
                    (void)line;
                }
                break;
            }
            case GMSG_GENERIC: {
                char *rbuf = NULL; size_t rlen = 0;
                FILE *mf = open_memstream(&rbuf, &rlen);
                if (mf) {
                    if (payload) payload[len < 60000 ? len : 60000] = '\0';
                    FrameInput *ein = &cur;
                    InputPrev prev = g_rt.has_prev_input ? (InputPrev)&g_rt.prev_input : NULL;
                    cmd_execute_packet((const char *)payload, len, ein, prev, mf);
                    fclose(mf);
                    ipc_send(ipc_fd, GMSG_REPLY, rbuf ? rbuf : "", (uint32)strlen(rbuf ? rbuf : ""));
                    free(rbuf);
                }
                break;
            }
            case GMSG_RESTORE:
            case GMSG_STATE_PUSH: {
                int restored = 0;
                AppSettingsSnapshot settings;
                unsigned char *state_payload = payload;
                uint32 state_len = len;
                if (type == GMSG_RESTORE) {
                    if (len <= sizeof(settings)) {
                        ipc_send(ipc_fd, GMSG_REPLY, "ERR invalid_snapshot\n", 21);
                        break;
                    }
                    memcpy(&settings, payload, sizeof(settings));
                    state_payload += sizeof(settings);
                    state_len -= sizeof(settings);
                }
                /* Marshal-serialized AppState (mem layout): transform into live buffer. */
                if (payload && len > 0) {
                    char *schema = input_schema_for_marshal();
                    (void)schema;
                    /* Payload IS the serialized handle; migrate serialized->memory. */
                    MarshalHandleHeader mh;
                    if (marshal_handle_create_static(&mh, state_payload, state_len, MARSHAL_VL_VERIFY)) {
                        MarshalHandleHeader *to = marshal_parser_from_c_code(g_rt.state_schema, 0, TRUE);
                        void *cache = to ? marshal_transform_create(&mh, to, FALSE, TRUE) : NULL;
                        if (cache && marshal_transform(cache, &mh, to, NULL, (uint8 *)g_rt.app_state)) {
                            restored = 1;
                        }
                        if (cache) marshal_transform_destroy(cache);
                        if (to) marshal_handle_free(to);
                    }
                    free(schema);
                    /* Rebind text callbacks after restore (bounds-trap exit
                       is fatal in Guest mode by design). */
                    if (restored && type == GMSG_RESTORE) jit_settings_restore(&settings);
                    if (restored && g_rt.procs.reloaded) g_rt.procs.reloaded(g_rt.app_state, &g_rt.mu_ctx, &g_rt.host_api);
                }
                const char *result = restored ? "OK state_pushed\n" : "ERR state_restore_failed\n";
                ipc_send(ipc_fd, GMSG_REPLY, result, (uint32)strlen(result));
                break;
            }
            case GMSG_SNAPSHOT: {
                /* Serialize live AppState (memory layout -> Marshal handle). */
                MarshalHandleHeader *from = marshal_parser_from_c_code(g_rt.state_schema, 0, TRUE);
                MarshalHandleHeader *to = from ? marshal_parser_from_c_code(g_rt.state_schema, 0, FALSE) : NULL;
                int ok = 0;
                if (from && to) {
                    void *cache = marshal_transform_create(from, to, TRUE, FALSE);
                    if (cache && marshal_transform(cache, from, to, (uint8 *)g_rt.app_state, NULL)) {
                        size_t need = marshal_handle_write_buffer_size(to);
                        unsigned char *blob = (unsigned char *)malloc(need + sizeof(AppSettingsSnapshot));
                        if (blob) {
                            memcpy(blob, &g_rt.committed_settings, sizeof(AppSettingsSnapshot));
                            marshal_handle_write_buffer(to, blob + sizeof(AppSettingsSnapshot));
                            ipc_send(ipc_fd, GMSG_STATE_BLOB, blob, (uint32)(need + sizeof(AppSettingsSnapshot)));
                            ok = 1;
                        }
                        free(blob);
                    }
                    if (cache) marshal_transform_destroy(cache);
                }
                if (from) marshal_handle_free(from);
                if (to) marshal_handle_free(to);
                if (!ok) ipc_send(ipc_fd, GMSG_STATE_BLOB, NULL, 0);
                break;
            }
            case GMSG_SHUTDOWN:
                if (g_rt.procs.shutdown) g_rt.procs.shutdown(g_rt.app_state);
                fastc_shutdown(&g_rt.app);
                free(payload);
                _exit(0);
            default:
                break;
        }
        free(payload);
    }
    if (g_rt.procs.shutdown) g_rt.procs.shutdown(g_rt.app_state);
    fastc_shutdown(&g_rt.app);
    _exit(0);
    return 0;
}

/* ================= Host supervisor =================
 * Owns: Guest lifecycle, IPC step loop, wire->mu replay for rendering is
 * done by backend_present via Host mu_Context rebuilt from wire commands.
 * (Guest already built commands with its own mu_Context; Host re-emits
 * equivalent draw calls by pushing commands into its command list through
 * the mu_* draw API equivalents — see host_supervisor_step rendering.) */
static char g_self_exe[512];
static unsigned char *g_wire_buf = NULL;
static uint32 g_wire_len = 0;
static int g_step_timeout_ms = 2000; /* generous: first-frame JIT+layout cold start */

static int ipc_send_timeout(int fd, uint32 type, const void *payload, uint32 len, int timeout_ms) {
    struct pollfd pfd; pfd.fd = fd; pfd.events = POLLOUT; pfd.revents = 0;
    if (poll(&pfd, 1, timeout_ms) <= 0) return -1;
    return ipc_send(fd, type, payload, len);
}

static int ipc_recv_timeout(int fd, uint32 *type_out, unsigned char **payload_out, uint32 *len_out, int timeout_ms) {
    struct pollfd pfd; pfd.fd = fd; pfd.events = POLLIN; pfd.revents = 0;
    if (poll(&pfd, 1, timeout_ms) <= 0) return -1;
    return ipc_recv(fd, type_out, payload_out, len_out);
}

static void fill_overlay_from_report(const CrashReport *cr, int status) {
    CrashOverlay *ov = &g_rt.overlay;
    memset(ov, 0, sizeof(*ov));
    ov->active = 1;
    ov->is_runtime_crash = 1;
    ov->failed_gen = (int)cr->gen;
    ov->kept_gen = g_rt.active_gen;
    snprintf(ov->title, sizeof(ov->title), "GUEST CRASH (exit %d) — host alive", status);
    if (cr->magic == CRASH_REPORT_MAGIC && cr->msg[0]) {
        snprintf(ov->summary, sizeof(ov->summary), "%s in %s() at %s:%d",
                 cr->msg, cr->func, cr->file, cr->line);
        snprintf(ov->src_file, sizeof(ov->src_file), "%s", cr->file);
        ov->src_line = cr->line;
    } else {
        snprintf(ov->summary, sizeof(ov->summary), "Guest exited (status %d) — no crash report", status);
    }
    for (int i = 0; i < cr->bt_count && i < CRASH_BT_MAX && ov->bt_count < MAX_BT_FRAMES; i++) {
        snprintf(ov->bt_lines[ov->bt_count++], sizeof(ov->bt_lines[0]), "%s", cr->bt[i]);
    }
    char line[512];
    snprintf(line, sizeof(line), "GUEST_CRASH gen=%u file=%s:%d func=%s msg=%s",
             cr->gen, cr->file, cr->line, cr->func, cr->msg);
    platform_emit_status(line);
}

static int spawn_guest(void) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) return -1;
    int mfd = memfd_create("fastc-crash", 0);
    if (mfd >= 0) {
        if (ftruncate(mfd, sizeof(CrashReport)) < 0) { /* continue with zeroed mapping below */ }
    }
    pid_t pid = fork();
    if (pid < 0) { close(sv[0]); close(sv[1]); if (mfd >= 0) close(mfd); return -1; }
    if (pid == 0) {
        /* Child: keep sv[1] + mfd, close everything else inherited. */
        char fdarg[32], mfdarg[32];
        snprintf(fdarg, sizeof(fdarg), "%d", sv[1]);
        snprintf(mfdarg, sizeof(mfdarg), "%d", mfd);
        /* Ensure fds survive exec. */
        int fl = fcntl(sv[1], F_GETFD);
        if (fl >= 0) fcntl(sv[1], F_SETFD, fl & ~FD_CLOEXEC);
        if (mfd >= 0) { fl = fcntl(mfd, F_GETFD); if (fl >= 0) fcntl(mfd, F_SETFD, fl & ~FD_CLOEXEC); }
        execl(g_self_exe, g_self_exe, "--guest", "--app", g_rt.app_dir,
              "--ipc-fd", fdarg, "--crash-fd", mfdarg, (char *)NULL);
        _exit(127);
    }
    close(sv[1]);
    g_rt.guest_pid = pid;
    g_rt.guest_ipc_fd = sv[0];
    g_rt.guest_memfd = mfd;
    g_rt.guest_dead = 0;
    if (mfd >= 0) {
        void *m = mmap(NULL, sizeof(CrashReport), PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
        if (m != MAP_FAILED) {
            g_rt.crash_report = (CrashReport *)m;
            memset(g_rt.crash_report, 0, sizeof(CrashReport));
        }
    }
    /* Drain initial STATUS lines (COMPILE_OK / ERR) with a short deadline. */
    struct pollfd pfd; pfd.fd = sv[0]; pfd.events = POLLIN; pfd.revents = 0;
    while (poll(&pfd, 1, 2000) > 0 && (pfd.revents & POLLIN)) {
        uint32 t = 0, l = 0; unsigned char *pl = NULL;
        if (ipc_recv(sv[0], &t, &pl, &l) < 0) break;
        if (t == GMSG_STATUS && pl) {
            pl[l < 60000 ? l : 60000] = 0;
            platform_emit_status((const char *)pl);
            if (strstr((const char *)pl, "COMPILE_OK")) { free(pl); break; }
            if (strstr((const char *)pl, "ERR ")) { free(pl); break; }
        }
        free(pl);
        pfd.revents = 0;
    }
    return 0;
}

/* Host-side mu text callbacks: Host mu_Context is render-only in split
   mode (layout already resolved Guest-side), but mu_begin asserts the
   callbacks exist. Delegate to the backend measurer at the frame font. */
static int host_mu_text_w(mu_Font font, const char *str, int len) {
    if (!str) return 0;
    if (len < 0) len = (int)strlen(str);
    F32 fpx = g_rt.step_out_scratch.font_px > 0.0f ? g_rt.step_out_scratch.font_px : 16.0f;
    return (int)ceilf(backend_measure_text((int32)(usize)font, fpx, str, len));
}
static int host_mu_text_h(mu_Font font) {
    (void)font;
    F32 fpx = g_rt.step_out_scratch.font_px > 0.0f ? g_rt.step_out_scratch.font_px : 16.0f;
    return (int)ceilf(fpx);
}

int host_supervisor_init(const char *self_exe, const char *app_dir) {
    (void)app_dir;
    snprintf(g_self_exe, sizeof(g_self_exe), "%s", self_exe);
    g_rt.split_mode = 1;
    /* Seed Host mu_Context (clip stack seed + callbacks). Apps do this
       Guest-side in app_init; Host needs its own for render replay. */
    mu_init(&g_rt.mu_ctx);
    g_rt.mu_ctx.text_width = host_mu_text_w;
    g_rt.mu_ctx.text_height = host_mu_text_h;
    return spawn_guest();
}

int host_supervisor_alive(void) {
    return !g_rt.guest_dead && g_rt.guest_pid > 0;
}

void host_supervisor_note_frame(const FrameInput *in) {
    if (!in) return;
    g_rt.history_ring[g_rt.history_head] = *in;
    g_rt.history_head = (g_rt.history_head + 1) % INPUT_HISTORY_MAX;
    if (g_rt.history_len < INPUT_HISTORY_MAX) g_rt.history_len++;
    g_rt.history_total++;
}

/* Render wire commands by re-emitting into Host mu_Context command list.
   backend_present() then renders Host mu_Context as usual. */
static void replay_wire_commands(const unsigned char *payload, uint32 payload_len) {
    if (!payload || payload_len < sizeof(FrameWireHeader)) return;
    const FrameWireHeader *hdr = (const FrameWireHeader *)payload;
    size_t strings_len = (size_t)hdr->title_len + hdr->tooltip_len;
    if (strings_len > payload_len - sizeof(FrameWireHeader)) return;
    const unsigned char *p = payload + sizeof(FrameWireHeader) + strings_len;
    const unsigned char *end = payload + payload_len;
    mu_Context *ctx = &g_rt.mu_ctx;
    for (uint32 i = 0; i < hdr->cmd_count && (size_t)(end - p) >= sizeof(WireCmd); i++) {
        /* Inline strings need not leave the next record aligned. */
        WireCmd record;
        memcpy(&record, p, sizeof(record));
        const WireCmd *w = &record;
        p += sizeof(WireCmd);
        switch (w->type) {
            case MU_COMMAND_CLIP: {
                /* Wire CLIP entries are absolute renderer scissor states
                   (microui mu_set_clip: rect clips around partially-clipped
                   text/icon, unclipped reset after). Emit them verbatim so
                   backend_present() sets glScissor exactly as non-split
                   rendering would. Never push/intersect onto the Host clip
                   stack: the old push-replay left a stale panel clip as
                   the top, and mu_draw_rect then re-clipped (shrunk or
                   dropped) every later sibling panel — the missing
                   Sequencer. Rect/text/icon below are likewise verbatim:
                   the Guest already clipped them against its own stack. */
                mu_set_clip(ctx, mu_rect(w->u.rect.x, w->u.rect.y, w->u.rect.w, w->u.rect.h));
                break;
            }
            case MU_COMMAND_RECT: {
                mu_Color c;
                c.r = (unsigned char)(w->u.rect.rgba & 0xFF);
                c.g = (unsigned char)((w->u.rect.rgba >> 8) & 0xFF);
                c.b = (unsigned char)((w->u.rect.rgba >> 16) & 0xFF);
                c.a = (unsigned char)((w->u.rect.rgba >> 24) & 0xFF);
                /* Verbatim: Guest already clipped this rect. Calling
                   mu_draw_rect here would re-intersect against the Host
                   replay clip and can erase sibling panels. */
                mu_Command *cmd = mu_push_command(ctx, MU_COMMAND_RECT, sizeof(mu_RectCommand));
                cmd->rect.rect = mu_rect(w->u.rect.x, w->u.rect.y, w->u.rect.w, w->u.rect.h);
                cmd->rect.color = c;
                break;
            }
            case MU_COMMAND_TEXT: {
                uint32 sl = w->u.text.str_len;
                /* Every text record includes a NUL, even for empty text.
                   Reject truncated records rather than desynchronizing replay. */
                if (sl >= (uint32)(end - p) || p[sl] != '\0') return;
                mu_Color c;
                c.r = (unsigned char)(w->u.text.rgba & 0xFF);
                c.g = (unsigned char)((w->u.text.rgba >> 8) & 0xFF);
                c.b = (unsigned char)((w->u.text.rgba >> 16) & 0xFF);
                c.a = (unsigned char)((w->u.text.rgba >> 24) & 0xFF);
                mu_Command *cmd = mu_push_command(ctx, MU_COMMAND_TEXT, sizeof(mu_TextCommand) + (int)sl);
                memcpy(cmd->text.str, p, sl);
                cmd->text.str[sl] = '\0';
                cmd->text.pos = mu_vec2(w->u.text.x, w->u.text.y);
                cmd->text.color = c;
                cmd->text.font = (mu_Font)(usize)w->u.text.font_tag;
                p += (size_t)sl + 1; /* guest packed NUL too */
                break;
            }
            case MU_COMMAND_ICON: {
                mu_Color c;
                c.r = (unsigned char)(w->u.icon.rgba & 0xFF);
                c.g = (unsigned char)((w->u.icon.rgba >> 8) & 0xFF);
                c.b = (unsigned char)((w->u.icon.rgba >> 16) & 0xFF);
                c.a = (unsigned char)((w->u.icon.rgba >> 24) & 0xFF);
                mu_Command *cmd = mu_push_command(ctx, MU_COMMAND_ICON, sizeof(mu_IconCommand));
                cmd->icon.id = w->u.icon.icon_id;
                cmd->icon.rect = mu_rect(w->u.icon.x, w->u.icon.y, w->u.icon.w, w->u.icon.h);
                cmd->icon.color = c;
                break;
            }
            default: break;
        }
    }
}

static int read_crash_status(void) {
    int status = 0;
    pid_t r = waitpid(g_rt.guest_pid, &status, WNOHANG);
    if (r == g_rt.guest_pid) return status;
    return -1;
}

static void host_capture_snapshot(void) {
    if (ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_SNAPSHOT, NULL, 0, 1000) < 0) return;
    uint32 t = 0, l = 0; unsigned char *pl = NULL;
    if (ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l, 2000) < 0 || t != GMSG_STATE_BLOB) { free(pl); return; }
    if (l <= sizeof(AppSettingsSnapshot)) { free(pl); return; }
    free(g_rt.state_snapshot);
    g_rt.state_snapshot = pl;
    g_rt.state_snapshot_len = l;
    g_rt.state_snapshot_frame = g_rt.history_total;
    g_rt.frames_since_snapshot = 0;
}

int host_supervisor_step(const FrameInput *in, InputPrev prev, FrameOutput *out, int *crashed) {
    (void)prev;
    if (crashed) *crashed = 0;
    memset(out, 0, sizeof(*out));
    if (!host_supervisor_alive()) { if (crashed) *crashed = 1; return -1; }

    host_supervisor_note_frame(in);
    /* Snapshot cadence is evaluated AFTER the step below (post-state), so
       snapshot_frame == history_total exactly at capture; tail replay then
       starts strictly after the snapshot frame. */
    if (ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_PREFILL, in, (uint32)sizeof(*in), g_step_timeout_ms) < 0 ||
        ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_STEP, NULL, 0, g_step_timeout_ms) < 0) {
        goto dead;
    }
    {
        uint32 t = 0, l = 0; unsigned char *pl = NULL;
        /* Guest emits AUDIO (and STATUS) inline during app_step, before
           FRAME. Accept+dispatch those while awaiting the frame. */
        for (;;) {
            if (ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l, g_step_timeout_ms) < 0) {
                free(pl);
                goto dead;
            }
            if (t == GMSG_FRAME) break;
            if (t == GMSG_AUDIO && pl && l >= 20) {
                struct { F32 freq; int32 ms; F32 vol; int32 frames; int32 channels; } ah;
                memcpy(&ah, pl, sizeof(ah));
                if (ah.freq < 0.0f && ah.frames > 0 && ah.channels >= 1 && ah.channels <= 2 &&
                    l >= sizeof(ah) + (size_t)ah.frames * (size_t)ah.channels * sizeof(F32)) {
                    host_audio_push((const F32 *)(pl + sizeof(ah)), ah.frames, ah.channels);
                } else if (ah.freq > 0.0f) {
                    host_audio_tone(ah.freq, ah.ms, ah.vol);
                }
            } else if (t == GMSG_STATUS && pl) {
                pl[l < 60000 ? l : 60000] = 0;
                platform_emit_status((const char *)pl);
            }
            free(pl); pl = NULL;
        }
        free(g_wire_buf);
        g_wire_buf = pl; g_wire_len = l;
        if (l >= sizeof(FrameWireHeader)) {
            const FrameWireHeader *h = (const FrameWireHeader *)pl;
            pthread_mutex_lock(&g_rt.clang_mu);
            g_rt.clang_done = h->clang_done;
            g_rt.clang_gen = h->clang_gen;
            g_rt.clang_warns = h->clang_warns;
            g_rt.clang_errs = h->clang_errs;
            pthread_mutex_unlock(&g_rt.clang_mu);
            out->did_draw = h->did_draw;
            out->want_continuous_redraw = h->want_continuous_redraw;
            out->want_hand_cursor = h->want_hand_cursor;
            out->font_px = h->font_px;
            out->window_size.x = h->window_width;
            out->window_size.y = h->window_height;
            out->copy_toast_timer = h->copy_toast_timer;
            out->copy_toast_pos.x = h->copy_toast_x;
            out->copy_toast_pos.y = h->copy_toast_y;
            /* Strings: point into wire buffer (valid until next step/recv). */
            const char *sp = (const char *)pl + sizeof(FrameWireHeader);
            out->window_title = h->title_len ? sp : "";
            sp += h->title_len;
            out->tooltip_text = h->tooltip_len ? sp : "";
            /* Guest built commands against its own mu_Context (which it
               mu_begin/mu_end'ed around app_step). Host wraps replay in its
               own frame. Guest rect/text commands are already clipped by
               the Guest; wire CLIP entries are absolute scissor resets. */
            mu_begin(&g_rt.mu_ctx);
            /* Replay emits renderer commands, never layout clip-stack ops. */
            replay_wire_commands(pl, l);
            mu_end(&g_rt.mu_ctx);
        }
        /* Drain any Guest audio events queued during the step. */
        for (;;) {
            struct pollfd apfd; apfd.fd = g_rt.guest_ipc_fd; apfd.events = POLLIN; apfd.revents = 0;
            if (poll(&apfd, 1, 0) <= 0 || !(apfd.revents & POLLIN)) break;
            uint32 at = 0, al = 0; unsigned char *apl = NULL;
            if (ipc_recv(g_rt.guest_ipc_fd, &at, &apl, &al) < 0) { free(apl); break; }
            if (at == GMSG_AUDIO && apl && al >= 20) {
                struct { F32 freq; int32 ms; F32 vol; int32 frames; int32 channels; } ah;
                memcpy(&ah, apl, sizeof(ah));
                if (ah.freq < 0.0f && ah.frames > 0 && ah.channels >= 1 && ah.channels <= 2 &&
                    al >= sizeof(ah) + (size_t)ah.frames * (size_t)ah.channels * sizeof(F32)) {
                    host_audio_push((const F32 *)(apl + sizeof(ah)), ah.frames, ah.channels);
                } else if (ah.freq > 0.0f) {
                    host_audio_tone(ah.freq, ah.ms, ah.vol);
                }
            } else if (at == GMSG_FRAME) {
                /* Late frame (should not happen in sync step): stash as wire. */
                free(g_wire_buf); g_wire_buf = apl; apl = NULL; g_wire_len = al;
            }
            free(apl);
        }
        /* Post-step snapshot cadence: state now includes frame `in`. */
        if (g_rt.frames_since_snapshot++ >= 60 || !g_rt.state_snapshot) host_capture_snapshot();
        return 0;
    }
dead: {
        int status = read_crash_status();
        if (status < 0) {
            /* Could be wedged (alive, no reply) or just slow to be reaped.
               Give it a grace window, then SIGKILL so the report path runs. */
            int reaped = 0;
            for (int i = 0; i < 20 && !reaped; i++) {
                usleep(10000);
                if (read_crash_status() >= 0) { reaped = 1; status = read_crash_status(); }
            }
            if (!reaped) {
                kill(g_rt.guest_pid, SIGKILL);
                int st2 = 0;
                if (waitpid(g_rt.guest_pid, &st2, 0) == g_rt.guest_pid) status = st2;
                else status = 9;
            }
        }
        g_rt.guest_dead = 1;
        CrashReport empty; memset(&empty, 0, sizeof(empty));
        const CrashReport *cr = g_rt.crash_report ? g_rt.crash_report : &empty;
        /* Wait briefly for seq to settle even. */
        for (int i = 0; i < 50 && g_rt.crash_report && (g_rt.crash_report->seq & 1u); i++) usleep(200);
        fill_overlay_from_report(cr, status);
        if (crashed) *crashed = 1;
        g_rt.guest_respawn_pending = 1;
        if (g_rt.guest_ipc_fd >= 0) { close(g_rt.guest_ipc_fd); g_rt.guest_ipc_fd = -1; }
        return -1;
    }
}

int host_supervisor_rpc(const char *packet, char *reply, size_t cap) {
    if (!host_supervisor_alive()) {
        snprintf(reply, cap, "ERR guest_unavailable (dead or wedged; see overlay/log)\n");
        return 0;
    }
    /* eval packets go as GMSG_EVAL; everything else as GMSG_GENERIC. */
    uint32 type = GMSG_GENERIC;
    const char *payload = packet;
    uint32 plen = (uint32)strlen(packet);
    if (strncmp(packet, "eval ", 5) == 0) { type = GMSG_EVAL; payload = packet + 5; plen -= 5; }
    if (ipc_send_timeout(g_rt.guest_ipc_fd, type, payload, plen, 2000) < 0) {
        snprintf(reply, cap, "ERR guest_unavailable (send failed)\n");
        return 0;
    }
    uint32 t = 0, l = 0; unsigned char *pl = NULL;
    if (ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l, 5000) < 0 || t != GMSG_REPLY) {
        free(pl);
        snprintf(reply, cap, "ERR guest_unavailable (no reply; wedged?)\n");
        return 0;
    }
    size_t n = l < cap - 1 ? l : cap - 1;
    memcpy(reply, pl, n); reply[n] = '\0';
    free(pl);
    return 1;
}

int host_supervisor_respawn_with_replay(void) {
    if (g_rt.guest_ipc_fd >= 0) { close(g_rt.guest_ipc_fd); g_rt.guest_ipc_fd = -1; }
    if (g_rt.crash_report) { munmap(g_rt.crash_report, sizeof(CrashReport)); g_rt.crash_report = NULL; }
    if (g_rt.guest_memfd >= 0) { close(g_rt.guest_memfd); g_rt.guest_memfd = -1; }
    if (spawn_guest() < 0) return -1;
    g_rt.guest_respawn_pending = 0;

    /* Restore exact AppState from the last periodic snapshot, then replay
       only the tail since that snapshot (usually <60 frames). Falls back to
       full-history replay from fresh state when no snapshot exists. */
    int replay_from = 0;
    if (g_rt.state_snapshot && g_rt.state_snapshot_len > 0) {
        ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_RESTORE, g_rt.state_snapshot,
                         (uint32)g_rt.state_snapshot_len, 2000);
        uint32 t = 0, l = 0; unsigned char *pl = NULL;
        if (ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l, 2000) == 0 && t == GMSG_REPLY && l >= 3 && memcmp(pl, "OK ", 3) == 0) {
            /* Guest applied serialized->memory + reloaded(). */
            U64 tail = g_rt.history_total > g_rt.state_snapshot_frame
                           ? g_rt.history_total - g_rt.state_snapshot_frame : 0;
            replay_from = tail < (U64)g_rt.history_len ? g_rt.history_len - (int)tail : 0;
            char line[256];
            snprintf(line, sizeof(line), "GUEST_RESTORED snapshot_frame=%llu tail=%llu",
                     (unsigned long long)g_rt.state_snapshot_frame, (unsigned long long)tail);
            platform_emit_status(line);
        }
        free(pl);
    } else {
        platform_emit_status("GUEST_RESTORE none (replaying full history from fresh state)");
    }

    /* Replay tail (or full history when unrestored) to the crashpoint. */
    int n = g_rt.history_len;
    int skip = replay_from;
    if (skip > n) skip = n;
    int start = (g_rt.history_head - n + INPUT_HISTORY_MAX) % INPUT_HISTORY_MAX;
    start = (start + skip) % INPUT_HISTORY_MAX;
    n -= skip;
    for (int i = 0; i < n; i++) {
        FrameInput *hin = &g_rt.history_ring[(start + i) % INPUT_HISTORY_MAX];
        FrameOutput tmp; int crashed = 0;
        /* Direct IPC without re-recording history. */
        if (ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_PREFILL, hin, (uint32)sizeof(*hin), 250) < 0) break;
        if (ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_STEP, NULL, 0, 250) < 0) break;
        uint32 t = 0, l = 0; unsigned char *pl = NULL;
        if (ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l, 250) < 0) { free(pl); break; }
        free(pl);
        (void)tmp; (void)crashed;
        if (t != GMSG_FRAME) break;
    }
    platform_emit_status("GUEST_REPLAY_DONE");
    return 0;
}

/* Emergency Guest termination from the frame loop: SIGTERM, grace, SIGKILL.
   Marks the Guest dead and raises the crash overlay WITHOUT a CrashReport
   (operator-initiated). Returns 1 if a guest was killed. */
int host_supervisor_kill_guest(int grace_ms) {
    if (g_rt.guest_pid <= 0) return 0;
    kill(g_rt.guest_pid, SIGTERM);
    int st = 0;
    int reaped = 0;
    for (int waited = 0; waited < grace_ms && !reaped; waited += 10) {
        usleep(10000);
        if (waitpid(g_rt.guest_pid, &st, WNOHANG) == g_rt.guest_pid) reaped = 1;
    }
    if (!reaped) {
        kill(g_rt.guest_pid, SIGKILL);
        waitpid(g_rt.guest_pid, &st, 0);
    }
    if (g_rt.guest_ipc_fd >= 0) { close(g_rt.guest_ipc_fd); g_rt.guest_ipc_fd = -1; }
    CrashOverlay *ov = &g_rt.overlay;
    memset(ov, 0, sizeof(*ov));
    ov->active = 1;
    ov->is_runtime_crash = 1;
    ov->failed_gen = g_rt.active_gen;
    ov->kept_gen = g_rt.active_gen;
    snprintf(ov->title, sizeof(ov->title), "GUEST KILLED (operator)");
    snprintf(ov->summary, sizeof(ov->summary), "Guest terminated via guest_kill; use reload to respawn");
    g_rt.guest_dead = 1;
    g_rt.guest_respawn_pending = 1;
    platform_emit_status("GUEST_KILLED");
    return 1;
}

void host_supervisor_shutdown(void) {
    if (g_rt.guest_ipc_fd >= 0) {
        ipc_send(g_rt.guest_ipc_fd, GMSG_SHUTDOWN, NULL, 0);
        close(g_rt.guest_ipc_fd);
        g_rt.guest_ipc_fd = -1;
    }
    if (g_rt.guest_pid > 0) {
        int st = 0;
        pid_t r = waitpid(g_rt.guest_pid, &st, WNOHANG);
        if (r == 0) { kill(g_rt.guest_pid, SIGTERM); waitpid(g_rt.guest_pid, &st, 0); }
        g_rt.guest_pid = 0;
    }
    free(g_wire_buf); g_wire_buf = NULL;
}


/* ================= Guest audio forwarding (IPC to Host) ================= */
/* Wire payload: {float freq; int32 ms; float vol; int32 frames; int32 channels;
   float samples[frames*channels]} — freq<0 means raw push (no tone gen). */
int guest_audio_tone_fwd(F32 freq, S32 ms, F32 vol) {
    struct { F32 freq; int32 ms; F32 vol; int32 frames; int32 channels; } hdr;
    hdr.freq = freq; hdr.ms = ms; hdr.vol = vol; hdr.frames = 0; hdr.channels = 0;
    if (ipc_send(g_rt.guest_ipc_fd, GMSG_AUDIO, &hdr, (uint32)sizeof(hdr)) < 0) return 0;
    return ms > 0 ? (S32)((double)ms * 0.001 * HOST_AUDIO_SAMPLE_RATE) : 0;
}

int guest_audio_push_fwd(const F32 *s, S32 frames, S32 ch) {
    if (!s || frames <= 0) return 0;
    struct { F32 freq; int32 ms; F32 vol; int32 frames; int32 channels; } hdr;
    hdr.freq = -1.0f; hdr.ms = 0; hdr.vol = 0.0f; hdr.frames = frames; hdr.channels = ch;
    size_t bytes = (size_t)frames * (size_t)ch * sizeof(F32);
    unsigned char *buf = (unsigned char *)malloc(sizeof(hdr) + bytes);
    if (!buf) return 0;
    memcpy(buf, &hdr, sizeof(hdr));
    memcpy(buf + sizeof(hdr), s, bytes);
    int ok = ipc_send(g_rt.guest_ipc_fd, GMSG_AUDIO, buf, (uint32)(sizeof(hdr) + bytes)) == 0;
    free(buf);
    return ok ? frames : 0;
}
