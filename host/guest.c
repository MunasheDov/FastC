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
#include "marshal.h"
#include "project_view.h"
#ifdef USE_LIBTCC_JIT
#include "project.h"
#endif
#include "modules.h"
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <fcntl.h>

/* The Guest writes staging before its IPC acknowledgement and cannot start
   another step until the Host sends it. The committed copy is never shared. */
typedef struct {
    CrashReport crash;
    int clipboard_pending;
    char clipboard[HOST_CLIPBOARD_MAX];
    /* Sidecar to GMSG_STATE_BLOB / GMSG_RESTORE, never in the disk blob. */
    size_t undo_bytes;
    _Alignas(16) unsigned char undo[GMSG_MAX_PAYLOAD];
    char project_command[2048]; /* last request staged with the frame */
    U64 tick;
    int gen;
    size_t bytes;
    _Alignas(16) unsigned char data[GMSG_MAX_PAYLOAD];
} GuestShared;
extern usize undo_save(App *, void *, usize);
extern int undo_load(App *, const void *, usize);

static struct {
    unsigned char *data;
    size_t bytes;
} checkpoint_undo;

static void stage_clipboard(const char *text) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh || !text) return;
    size_t n = strnlen(text, sizeof(sh->clipboard));
    if (n == sizeof(sh->clipboard)) return;
    memcpy(sh->clipboard, text, n + 1);
    sh->clipboard_pending = 1;
}

static ProjectView guest_view;
static int accepting_request;

static void defer_project_request(const char *command) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!accepting_request || !sh || !command) return;
    size_t n = strnlen(command, sizeof(sh->project_command));
    if (n && n < sizeof(sh->project_command)) memcpy(sh->project_command, command, n + 1);
}

static const ProjectAPI guest_project = { &guest_view, defer_project_request };

static void install_project(const unsigned char *data, uint32 len) {
    if (len != sizeof(guest_view)) _exit(2);
    memcpy(&guest_view, data, len);
    g_rt.host_api.project = &guest_project;
}

/* Each ring slot owns a reference, so truncating the input ring and writing
   a branch replaces exactly the corresponding versions. Pin the checkpoint
   independently: its own input can age out while the entire tail still fits. */
typedef struct {
    unsigned refs;
    ProjectView view;
} ProjectVersion;
static struct {
    ProjectVersion *initial, *checkpoint, *cursor;
    struct { U64 tick; ProjectVersion *version; } ring[INPUT_HISTORY_MAX];
    int sent;
    U64 revision;
} projects;

static void bind_version(ProjectVersion **slot, ProjectVersion *version) {
    if (version) version->refs++;
    if (*slot && !--(*slot)->refs) free(*slot);
    *slot = version;
}

const ProjectView *host_project_view(void) {
    return projects.cursor ? &projects.cursor->view : NULL;
}

#ifdef USE_LIBTCC_JIT
static ProjectVersion *latest_version(void) {
    const ProjectView *view = project_current();
    if (!view) return NULL;
    if (projects.cursor && projects.cursor->view.revision == view->revision) return projects.cursor;
    ProjectVersion *v = malloc(sizeof(*v));
    if (v) { v->refs = 0; v->view = *view; }
    return v;
}
#endif

static char runner_schema[65537];
static struct {
    char schema[65537];
    U64 tick;
    int gen;
    size_t bytes;
    unsigned char *pair, *data, *previous;
    size_t capacity;
    int adjacent;
} committed;

static void stage_state(U64 tick) {
    GuestShared *sh = (GuestShared *)g_rt.crash_report;
    if (!sh || g_rt.app_state_sz > sizeof(sh->data)) _exit(2);
    memcpy(sh->data, g_rt.app_state, g_rt.app_state_sz);
    sh->bytes = g_rt.app_state_sz;
    sh->gen = g_rt.active_gen;
    sh->tick = tick;
}

static int commit_stage(U64 tick, int new_schema) {
    const GuestShared *sh = (const GuestShared *)g_rt.crash_report;
    if (!sh || sh->tick != tick || sh->gen != g_rt.active_gen || !sh->bytes ||
        sh->bytes > sizeof(sh->data) || (!new_schema && sh->bytes != committed.bytes)) return 0;
    /* Rotate buffers rather than copy a second time. A new activation or
       recovery starts a baseline, not an adjacent simulation step. */
    if (sh->bytes > committed.capacity) {
        unsigned char *pair = malloc(2 * sh->bytes);
        if (!pair) return 0;
        free(committed.pair);
        committed.pair = pair;
        committed.data = pair;
        committed.previous = pair + sh->bytes;
        committed.capacity = sh->bytes;
    }
    committed.adjacent = !new_schema && tick == committed.tick + 1;
    unsigned char *tmp = committed.previous;
    committed.previous = committed.data;
    committed.data = tmp;
    if (new_schema) strcpy(committed.schema, runner_schema);
    committed.tick = tick;
    committed.gen = sh->gen;
    committed.bytes = sh->bytes;
    memcpy(committed.data, sh->data, committed.bytes);
    return 1;
}

const unsigned char *host_previous_state(void) {
    return committed.adjacent ? committed.previous : NULL;
}

int host_committed_view(const char **schema, const void **state, size_t *bytes, U64 *tick, int *gen) {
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
        ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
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
        buf = (unsigned char *)malloc((size_t)hdr[1] + 1);
        if (!buf) return -1;
        if (ipc_read_all(fd, buf, hdr[1]) < 0) { free(buf); return -1; }
    }
    if (buf) buf[hdr[1]] = 0;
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
        case MU_COMMAND_SDF:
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
        case MU_COMMAND_SDF: {
            const mu_SDFRect *r = &cmd->sdf.rect;
            w->u.sdf.x = r->x; w->u.sdf.y = r->y;
            w->u.sdf.w = r->w; w->u.sdf.h = r->h;
            for (int i = 0; i < 4; ++i) {
                mu_Color c = r->colors[i];
                w->u.sdf.rgba[i] = c.r | ((U32)c.g << 8) | ((U32)c.b << 16) | ((U32)c.a << 24);
                w->u.sdf.radii[i] = r->radii[i];
            }
            w->u.sdf.border = r->border;
            w->u.sdf.softness = r->softness;
            break;
        }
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
        void *m = mmap(NULL, sizeof(GuestShared), PROT_READ | PROT_WRITE, MAP_SHARED, crash_fd, 0);
        if (m != MAP_FAILED) g_rt.crash_report = (CrashReport *)m;
    }
    guest_install_crash_handlers();

    pthread_mutex_init(&g_rt.clang_mu, NULL);
    platform_init_app_extensions();
    jit_host_init_arenas();
    jit_host_init_host_api();
    g_rt.host_api.set_clipboard = stage_clipboard;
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
    uint32 first_type, first_len;
    unsigned char *schema = NULL;
    if (ipc_recv(ipc_fd, &first_type, &schema, &first_len) < 0) _exit(2);
    if (first_type == GMSG_PROJECT) {
        install_project(schema, first_len);
        free(schema);
        if (ipc_recv(ipc_fd, &first_type, &schema, &first_len) < 0) _exit(2);
    }
    if (first_type != GMSG_MODULE || !first_len) _exit(2);
    int module_fd = module_receive(ipc_fd);
    char err[1024] = "module receive failed", status[1152];
    if (module_fd < 0 || !jit_activate_module(module_fd, (char *)schema, 1, err, sizeof(err))) {
        snprintf(status, sizeof(status), "ERR guest_activation_failed: %s", err);
        send_status(ipc_fd, status);
        _exit(2);
    }
    free(schema);
    stage_state(0);
    snprintf(status, sizeof(status), "COMPILE_OK gen=%d state_bytes=%lu headless=1 guest=1",
             g_rt.active_gen, (unsigned long)g_rt.app_state_sz);
    send_status(ipc_fd, status);
    platform_emit_status(status);
#else
    send_status(ipc_fd, "ERR modules_disabled");
    return 2;
#endif

    FrameInput cur;
    memset(&cur, 0, sizeof(cur));
    int have_cur = 0;

    for (;;) {
        uint32 type = 0, len = 0;
        unsigned char *payload = NULL;
        if (ipc_recv(ipc_fd, &type, &payload, &len) < 0) break; /* Host gone */

        switch (type) {
            case GMSG_PROJECT:
                if (!g_rt.host_api.project) _exit(2);
                install_project(payload, len);
                break;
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
                if (g_rt.host_api.project) {
                    ((GuestShared *)g_rt.crash_report)->project_command[0] = 0;
                    accepting_request = 1;
                }
                ((GuestShared *)g_rt.crash_report)->clipboard_pending = 0;
                FrameOutput out = jit_safe_step(cur, prev, &crashed);
                accepting_request = 0;
                if (getenv("FASTC_GUEST_DEBUG")) fprintf(stderr, "[guest] step done crashed=%d did_draw=%d\n", crashed, out.did_draw);
                /* Never publish a commit for a trapped/rolled-back step. */
                if (crashed) _exit(GUEST_EXIT_CRASH);
                probe_fire_all(&cur, prev, g_rt.committed_tick + 1);
                unsigned char *fb = NULL; uint32 flen = 0;
                if (getenv("FASTC_GUEST_DEBUG")) fprintf(stderr, "[guest] building frame\n");
                if (build_frame_payload(&out, &fb, &flen) == 0) {
                    if (getenv("FASTC_GUEST_DEBUG")) fprintf(stderr, "[guest] frame built len=%u sending\n", flen);
                    stage_state(g_rt.committed_tick + 1);
                    ipc_send(ipc_fd, GMSG_FRAME, fb, flen);
                    if (getenv("FASTC_GUEST_DEBUG")) fprintf(stderr, "[guest] frame sent\n");
                    free(fb);
                } else {
                    ipc_send(ipc_fd, GMSG_FRAME, NULL, 0);
                }
                input_commit_frame(&cur);
                g_rt.committed_tick++;
                break;
            }
#ifdef USE_LIBTCC_JIT
            case GMSG_MODULE:
            case GMSG_PROBE_MODULE: {
                int fd = module_receive(ipc_fd);
                if (fd < 0) _exit(2);
                char line[1200];
                err[0] = 0;
                if (type == GMSG_MODULE) {
                    U64 start = platform_now_ns();
                    if (jit_activate_module(fd, (char *)payload, 0, err, sizeof(err))) {
                        stage_state(g_rt.committed_tick);
                        undo_load(&g_rt.app, NULL, 0);
                        /* Probe code embeds the previous AppState layout. */
                        for (int i = 0; i < PROBE_SLOTS; i++) probe_clear(i);
                        snprintf(line, sizeof(line), "OK gen=%d cached=0 bounds=%d state_migrated=1 migrate_ms=%.2f state_bytes=%lu repro_fixed=0\n",
                                 g_rt.active_gen, g_rt.use_bounds, (platform_now_ns()-start)/1e6,
                                 (unsigned long)g_rt.app_state_sz);
                    } else snprintf(line, sizeof(line), "ERR activation_failed kept_gen=%d %s\n", g_rt.active_gen, err);
                } else {
                    int32 args[2];
                    if (len != sizeof(args)) { close(fd); _exit(2); }
                    memcpy(args, payload, sizeof(args));
                    if (probe_install_module(args[0], args[1], fd, err, sizeof(err)))
                        snprintf(line, sizeof(line), "OK probe_set slot=%d max_hits=%d\n", args[0], args[1]);
                    else snprintf(line, sizeof(line), "ERR probe_install_failed %s\n", err);
                }
                ipc_send(ipc_fd, GMSG_REPLY, line, (uint32)strlen(line));
                break;
            }
#endif
            case GMSG_EVAL:
            case GMSG_RELOAD:
            case GMSG_GENERIC: {
                const char *cmd = payload ? (char *)payload : "";
                cmd += strspn(cmd, " \t");
                if (type != GMSG_GENERIC || !*cmd || strpbrk(cmd, "\r\n") ||
                    !strncmp(cmd, "eval", 4) || !strncmp(cmd, "reload", 6) ||
                    !strncmp(cmd, "probe set", 9)) {
                    const char msg[] = "ERR guest_compile_disabled\n";
                    ipc_send(ipc_fd, GMSG_REPLY, msg, sizeof(msg)-1);
                    break;
                }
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
                GuestSnapshotHeader snapshot;
                unsigned char *state_payload = payload;
                uint32 state_len = len;
                if (type == GMSG_RESTORE) {
                    if (len <= sizeof(snapshot)) {
                        ipc_send(ipc_fd, GMSG_REPLY, "ERR invalid_snapshot\n", 21);
                        break;
                    }
                    memcpy(&snapshot, payload, sizeof(snapshot));
                    if (snapshot.magic != GUEST_SNAPSHOT_MAGIC ||
                        snapshot.version != GUEST_SNAPSHOT_VERSION ||
                        snapshot.has_prev_input > 1 ||
                        snapshot.prev_input.text_len > HOST_TEXT_INPUT_MAX ||
                        !memchr(snapshot.settings.title, 0, sizeof(snapshot.settings.title)) ||
                        !isfinite(snapshot.settings.font_size) ||
                        !isfinite(snapshot.settings.window_size.x) ||
                        !isfinite(snapshot.settings.window_size.y)) {
                        ipc_send(ipc_fd, GMSG_REPLY, "ERR invalid_snapshot\n", 21);
                        break;
                    }
                    state_payload += sizeof(snapshot);
                    state_len -= sizeof(snapshot);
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
                    /* Rebind text callbacks and reset UI caches before restoring
                       the checkpoint undo sidecar (reloaded clears UI/undo). */
                    if (restored && g_rt.procs.reloaded) g_rt.procs.reloaded(g_rt.app_state, &g_rt.mu_ctx, &g_rt.host_api);
                    if (restored && type == GMSG_RESTORE) {
                        GuestShared *sh = (GuestShared *)g_rt.crash_report;
                        size_t n = sh->undo_bytes;
                        restored = n <= sizeof(sh->undo) && undo_load(&g_rt.app, n ? sh->undo : NULL, n);
                    }
                    if (restored && type == GMSG_RESTORE) {
                        jit_settings_restore(&snapshot.settings);
                        g_rt.prev_input = snapshot.prev_input;
                        g_rt.has_prev_input = (int)snapshot.has_prev_input;
                        g_rt.committed_tick = snapshot.committed_tick;
                        have_cur = 0;
                    }
                }
                if (restored) stage_state(g_rt.committed_tick);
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
                        unsigned char *blob = (unsigned char *)malloc(need + sizeof(GuestSnapshotHeader));
                        GuestShared *sh = (GuestShared *)g_rt.crash_report;
                        size_t n = undo_save(&g_rt.app, NULL, 0);
                        if (blob && n <= sizeof(sh->undo) &&
                            (!n || undo_save(&g_rt.app, sh->undo, n) == n)) {
                            sh->undo_bytes = n;
                            GuestSnapshotHeader snapshot;
                            memset(&snapshot, 0, sizeof(snapshot));
                            snapshot.magic = GUEST_SNAPSHOT_MAGIC;
                            snapshot.version = GUEST_SNAPSHOT_VERSION;
                            snapshot.committed_tick = g_rt.committed_tick;
                            snapshot.has_prev_input = g_rt.has_prev_input;
                            snapshot.prev_input = g_rt.prev_input;
                            snapshot.settings = g_rt.committed_settings;
                            memcpy(blob, &snapshot, sizeof(snapshot));
                            marshal_handle_write_buffer(to, blob + sizeof(snapshot));
                            ipc_send(ipc_fd, GMSG_STATE_BLOB, blob, (uint32)(need + sizeof(GuestSnapshotHeader)));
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
                free(payload);
                goto shutdown_guest;
            default:
                break;
        }
        free(payload);
    }
shutdown_guest:
    if (g_rt.procs.shutdown) g_rt.procs.shutdown(g_rt.app_state);
    fastc_shutdown(&g_rt.app);
#ifdef USE_LIBTCC_JIT
    jit_close_module();
#endif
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
    uint32 hdr[2] = {type, len};
    const unsigned char *parts[2] = {(const unsigned char *)hdr, payload};
    size_t sizes[2] = {sizeof(hdr), len};
    U64 deadline = platform_now_ns() + (U64)timeout_ms * 1000000;
    for (int i = 0; i < 2; i++) {
        while (sizes[i]) {
            U64 now = platform_now_ns();
            if (now >= deadline) return -1;
            struct pollfd f = {fd, POLLOUT, 0};
            int r = poll(&f, 1, (int)((deadline-now+999999)/1000000));
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) return -1;
            ssize_t n = send(fd, parts[i], sizes[i], MSG_DONTWAIT | MSG_NOSIGNAL);
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (n <= 0) return -1;
            parts[i] += n; sizes[i] -= (size_t)n;
        }
    }
    return 0;
}

static int send_project(ProjectVersion *version) {
    if (!version || (projects.sent && projects.revision == version->view.revision)) return 0;
    if (ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_PROJECT, &version->view,
                         sizeof(version->view), g_step_timeout_ms) < 0) return -1;
    projects.sent = 1;
    projects.revision = version->view.revision;
    return 0;
}

static int ipc_read_deadline(int fd, void *dst, size_t size, U64 deadline) {
    unsigned char *p = dst;
    while (size) {
        U64 now = platform_now_ns();
        if (now >= deadline) return -1;
        int ms = (int)((deadline - now + 999999) / 1000000);
        struct pollfd f = {fd, POLLIN, 0};
        int r = poll(&f, 1, ms);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        ssize_t n = recv(fd, p, size, MSG_DONTWAIT);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n <= 0) return -1;
        p += n; size -= (size_t)n;
    }
    return 0;
}

static int ipc_recv_timeout(int fd, uint32 *type_out, unsigned char **payload_out, uint32 *len_out, int timeout_ms) {
    U64 deadline = platform_now_ns() + (U64)timeout_ms * 1000000;
    uint32 hdr[2];
    *payload_out = NULL;
    if (ipc_read_deadline(fd, hdr, sizeof(hdr), deadline) < 0 || hdr[1] > GMSG_MAX_PAYLOAD) return -1;
    unsigned char *buf = malloc((size_t)hdr[1] + 1);
    if (!buf) return -1;
    if (ipc_read_deadline(fd, buf, hdr[1], deadline) < 0) { free(buf); return -1; }
    buf[hdr[1]] = 0;
    *type_out = hdr[0]; *len_out = hdr[1]; *payload_out = buf;
    return 0;
}

/* Validate completely before exposing strings or issuing renderer commands. */
static int validate_frame(const unsigned char *p, uint32 len) {
    if (!p || len < sizeof(FrameWireHeader)) return 0;
    FrameWireHeader h;
    memcpy(&h, p, sizeof(h));
    size_t off = sizeof(h), used = 0;
    U32 lengths[2] = {h.title_len, h.tooltip_len};
    for (int i = 0; i < 2; i++) {
        size_t n = lengths[i];
        if (n > len - off || (n && p[off+n-1] != 0)) return 0;
        off += n;
    }
    if (!isfinite(h.font_px) || !isfinite(h.window_width) || !isfinite(h.window_height)) return 0;
    for (U32 i = 0; i < h.cmd_count; i++) {
        WireCmd w;
        if (sizeof(w) > len - off) return 0;
        memcpy(&w, p + off, sizeof(w)); off += sizeof(w);
        size_t n;
        switch (w.type) {
            case MU_COMMAND_CLIP: n = sizeof(mu_ClipCommand); break;
            case MU_COMMAND_RECT: n = sizeof(mu_RectCommand); break;
            case MU_COMMAND_SDF:
                if (!isfinite(w.u.sdf.x) || !isfinite(w.u.sdf.y) ||
                    !isfinite(w.u.sdf.w) || w.u.sdf.w <= 0 ||
                    !isfinite(w.u.sdf.h) || w.u.sdf.h <= 0 ||
                    !isfinite(w.u.sdf.border) || w.u.sdf.border < 0 ||
                    !isfinite(w.u.sdf.softness) || w.u.sdf.softness < 0) return 0;
                for (int j = 0; j < 4; ++j)
                    if (!isfinite(w.u.sdf.radii[j]) || w.u.sdf.radii[j] < 0) return 0;
                n = sizeof(mu_SDFCommand);
                break;
            case MU_COMMAND_ICON: n = sizeof(mu_IconCommand); break;
            case MU_COMMAND_TEXT:
                if (w.u.text.str_len >= len - off || p[off+w.u.text.str_len] != 0) return 0;
                n = sizeof(mu_TextCommand) + (size_t)w.u.text.str_len;
                off += (size_t)w.u.text.str_len + 1;
                break;
            default: return 0;
        }
        /* mu_push_command rounds sizes to pointer alignment. Reserve room
           for mu_begin/end bookkeeping as well as the decoded commands. */
        used += (n + sizeof(void *) - 1) & ~(sizeof(void *) - 1);
        if (used + 256 >= sizeof(g_rt.mu_ctx.command_list.items)) return 0;
    }
    return off == len;
}

/* Inline effects are drained in both paths. Replay suppresses audio only:
   filesystem/network effects are not a deterministic replay guarantee. */
static int wait_frame(unsigned char **payload, uint32 *len, int replay) {
    U64 deadline = platform_now_ns() + (U64)g_step_timeout_ms * 1000000;
    for (;;) {
        U64 now = platform_now_ns();
        if (now >= deadline) return -1;
        uint32 t, l; unsigned char *pl = NULL;
        if (ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l,
                             (int)((deadline-now+999999)/1000000)) < 0) return -1;
        if (t == GMSG_FRAME) {
            if (!validate_frame(pl, l)) { free(pl); return -1; }
            *payload = pl; *len = l; return 0;
        }
        if (t == GMSG_STATUS) platform_emit_status((char *)pl);
        else if (t == GMSG_AUDIO) {
            struct { F32 freq; int32 ms; F32 vol; int32 frames; int32 channels; } ah;
            if (l < sizeof(ah)) { free(pl); return -1; }
            memcpy(&ah, pl, sizeof(ah));
            if (!replay) {
                if (ah.freq < 0 && ah.frames > 0 && ah.channels >= 1 && ah.channels <= 2 &&
                    (size_t)ah.frames <= (l-sizeof(ah))/sizeof(F32)/(size_t)ah.channels)
                    host_audio_push((F32 *)(pl+sizeof(ah)), ah.frames, ah.channels);
                else if (ah.freq > 0) host_audio_tone(ah.freq, ah.ms, ah.vol);
            }
        } else { free(pl); return -1; }
        free(pl);
    }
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

#ifdef USE_LIBTCC_JIT
static int compile_app_module(char **schema, char *err, size_t cap) {
    if (!schema_text_is_valid(g_rt.app_state_path, err, cap)) return -1;
    *schema = jit_read_schema_for_marshal(g_rt.app_state_path);
    if (!*schema || !**schema || strlen(*schema) >= sizeof(runner_schema)) {
        snprintf(err, cap, "missing or invalid AppState schema");
        free(*schema);
        *schema = NULL;
        return -1;
    }
    int fd = module_compile(g_rt.app_dir, NULL, g_rt.use_bounds, err, cap);
    if (fd < 0) { free(*schema); *schema = NULL; }
    return fd;
}

/* The marker is separate from the frame so read() never consumes SCM_RIGHTS. */
static int send_candidate(int sock, uint32 type, const void *data, uint32 len, int fd) {
    int rc = ipc_send_timeout(sock, type, data, len, 2000);
    if (rc == 0) rc = module_send(sock, fd);
    close(fd);
    if (rc < 0) shutdown(sock, SHUT_RDWR);
    return rc;
}

static int spawn_guest(void) {
    projects.sent = 0;
    if (!projects.initial) {
        char manager[PATH_MAX], app[PATH_MAX];
        if (realpath("apps/managerc", manager) && realpath(g_rt.app_dir, app) && !strcmp(manager, app)) {
            bind_version(&projects.initial, latest_version());
            if (!projects.initial) return -1;
        }
    }
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) return -1;
    char err[4096] = "", *schema;
    int fd = compile_app_module(&schema, err, sizeof(err));
    if (fd < 0) {
        platform_emit_status(err);
        close(sv[0]); close(sv[1]);
        return -1;
    }
    int mfd = memfd_create("fastc-crash", 0);
    if (mfd < 0 || ftruncate(mfd, sizeof(GuestShared)) < 0) {
        if (mfd >= 0) close(mfd);
        free(schema); close(fd); close(sv[0]); close(sv[1]); return -1;
    }
    strcpy(runner_schema, schema);
    pid_t pid = fork();
    if (pid < 0) { free(schema); close(fd); close(sv[0]); close(sv[1]); if (mfd >= 0) close(mfd); return -1; }
    if (pid == 0) {
        close(fd); close(sv[0]);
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
        void *m = mmap(NULL, sizeof(GuestShared), PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
        if (m != MAP_FAILED) {
            g_rt.crash_report = (CrashReport *)m;

        }
    }
    if (send_project(projects.initial) < 0) { free(schema); close(fd); return -1; }
    int sent = send_candidate(sv[0], GMSG_MODULE, schema, (uint32)strlen(schema), fd);
    free(schema);
    if (sent < 0) return -1;
    /* Drain initial STATUS lines (COMPILE_OK / ERR) with a short deadline. */
    struct pollfd pfd; pfd.fd = sv[0]; pfd.events = POLLIN; pfd.revents = 0;
    while (poll(&pfd, 1, 2000) > 0 && (pfd.revents & POLLIN)) {
        uint32 t = 0, l = 0; unsigned char *pl = NULL;
        if (ipc_recv_timeout(sv[0], &t, &pl, &l, 2000) < 0) return -1;
        if (t == GMSG_STATUS && pl) {
            pl[l < 60000 ? l : 60000] = 0;
            platform_emit_status((const char *)pl);
            if (sscanf((char *)pl, "COMPILE_OK gen=%d", &g_rt.active_gen) == 1) { free(pl); jit_start_bg_clang(g_rt.active_gen); return 0; }
            if (strstr((const char *)pl, "ERR ")) { free(pl); return -1; }
        }
        free(pl);
        pfd.revents = 0;
    }
    return -1;
}

#else
static int spawn_guest(void) { return -1; }
#endif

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
    if (spawn_guest() < 0) return -1;
    if (!commit_stage(0, 1)) return -1;
    bind_version(&projects.cursor, projects.initial);
    return 0;
}

int host_supervisor_alive(void) {
    return !g_rt.guest_dead && g_rt.guest_pid > 0;
}

void host_supervisor_note_frame(const FrameInput *in) {
    if (!in) return;
#ifdef USE_LIBTCC_JIT
    if (projects.initial) {
        int slot = g_rt.history_head;
        projects.ring[slot].tick = g_rt.history_total + 1;
        bind_version(&projects.ring[slot].version, latest_version());
    }
#endif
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
            case MU_COMMAND_SDF: {
                mu_Command *cmd = mu_push_command(ctx, MU_COMMAND_SDF, sizeof(mu_SDFCommand));
                mu_SDFRect *r = &cmd->sdf.rect;
                r->x = w->u.sdf.x; r->y = w->u.sdf.y;
                r->w = w->u.sdf.w; r->h = w->u.sdf.h;
                for (int j = 0; j < 4; ++j) {
                    U32 c = w->u.sdf.rgba[j];
                    r->colors[j] = mu_color(c & 255, (c >> 8) & 255, (c >> 16) & 255, c >> 24);
                    r->radii[j] = w->u.sdf.radii[j];
                }
                r->border = w->u.sdf.border;
                r->softness = w->u.sdf.softness;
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
    if (l <= sizeof(GuestSnapshotHeader)) { free(pl); return; }
    GuestSnapshotHeader snapshot;
    memcpy(&snapshot, pl, sizeof(snapshot));
    if (snapshot.magic != GUEST_SNAPSHOT_MAGIC || snapshot.version != GUEST_SNAPSHOT_VERSION ||
        snapshot.committed_tick != g_rt.committed_tick) { free(pl); return; }
    const GuestShared *sh = (const GuestShared *)g_rt.crash_report;
    size_t n = sh->undo_bytes;
    if (n > sizeof(sh->undo)) { free(pl); return; }
    unsigned char *history = n ? malloc(n) : NULL;
    if (n && !history) { free(pl); return; }
    if (n) memcpy(history, sh->undo, n);
    free(checkpoint_undo.data);
    checkpoint_undo.data = history;
    checkpoint_undo.bytes = n;
    free(g_rt.state_snapshot);
    g_rt.state_snapshot = pl;
    g_rt.state_snapshot_len = l;
    g_rt.state_snapshot_frame = g_rt.committed_tick;
    bind_version(&projects.checkpoint, projects.cursor);
    g_rt.frames_since_snapshot = 0;
}

int host_supervisor_step(const FrameInput *in, InputPrev prev, FrameOutput *out, int *crashed) {
    (void)prev;
    if (crashed) *crashed = 0;
    memset(out, 0, sizeof(*out));
    if (!host_supervisor_alive()) { if (crashed) *crashed = 1; return -1; }

    int slot = g_rt.history_head;
    host_supervisor_note_frame(in);
    ProjectVersion *version = projects.ring[slot].version;
    if (projects.initial && (!version || send_project(version) < 0)) goto dead;
    /* Snapshot cadence is evaluated AFTER the step below (post-state), so
       snapshot_frame == history_total exactly at capture; tail replay then
       starts strictly after the snapshot frame. */
    if (ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_PREFILL, in, (uint32)sizeof(*in), g_step_timeout_ms) < 0 ||
        ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_STEP, NULL, 0, g_step_timeout_ms) < 0) {
        goto dead;
    }
    {
        uint32 l = 0; unsigned char *pl = NULL;
        if (wait_frame(&pl, &l, 0) < 0) goto dead;
        if (!commit_stage(g_rt.history_total, 0)) { free(pl); goto dead; }
        const GuestShared *stage = (const GuestShared *)g_rt.crash_report;
        if (stage->clipboard_pending && memchr(stage->clipboard, 0, sizeof(stage->clipboard)))
            backend_set_clipboard(stage->clipboard);
        free(g_wire_buf);
        g_wire_buf = pl; g_wire_len = l;
        if (l >= sizeof(FrameWireHeader)) {
            const FrameWireHeader *h = (const FrameWireHeader *)pl;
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
        g_rt.committed_tick = g_rt.history_total;
#ifdef USE_LIBTCC_JIT
        if (version) {
            bind_version(&projects.cursor, version);
            /* Only a successful live commit consumes a deferred command.
               Replay never dispatches, and every step clears the staging slot. */
            const GuestShared *sh = (const GuestShared *)g_rt.crash_report;
            char command[sizeof(sh->project_command)];
            memcpy(command, sh->project_command, sizeof(command));
            if (*command && memchr(command, 0, sizeof(command))) project_request(command);
        }
#endif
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
                int st = read_crash_status();
                if (st >= 0) { reaped = 1; status = st; }
            }
            if (!reaped) {
                kill(g_rt.guest_pid, SIGKILL);
                int st2 = 0;
                if (waitpid(g_rt.guest_pid, &st2, 0) == g_rt.guest_pid) status = st2;
                else status = 9;
            }
        }
        g_rt.guest_pid = 0;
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
    packet += strspn(packet, " \t");
    if (!strncmp(packet, "eval", 4)) {
        snprintf(reply, cap, "ERR eval_disabled_in_split\n");
        return 1;
    }
    int reload = !strcmp(packet, "reload") || !strcmp(packet, "reload force");
    int sent;
    char candidate_schema[sizeof(runner_schema)];
#ifdef USE_LIBTCC_JIT
    char err[4096] = "";
    if (reload) {
        char *schema;
        int fd = compile_app_module(&schema, err, sizeof(err));
        if (fd < 0) {
            snprintf(reply, cap, "ERR compile_error kept_gen=%d %s\n", g_rt.active_gen, err);
            return 1;
        }
        strcpy(candidate_schema, schema);
        sent = send_candidate(g_rt.guest_ipc_fd, GMSG_MODULE, schema, (uint32)strlen(schema), fd);
        free(schema);
    } else if (!strncmp(packet, "probe set ", 10)) {
        const char *code = packet + 10;
        int32 args[2];
        for (int i = 0; i < 2; i++) {
            char *end;
            errno = 0;
            long n = strtol(code, &end, 10);
            if (errno || code == end || (*end != ' ' && *end != '\t') ||
                n < INT_MIN || n > INT_MAX || (!i && (n < 0 || n >= PROBE_SLOTS))) {
                snprintf(reply, cap, "ERR bad_args cmd=probe_set\n");
                return 1;
            }
            args[i] = (int32)n;
            code = end + strspn(end, " \t");
        }
        int fd = module_compile_probe(code, err, sizeof(err));
        if (fd < 0) {
            snprintf(reply, cap, "ERR probe_compile_failed %s\n", err);
            return 1;
        }
        sent = send_candidate(g_rt.guest_ipc_fd, GMSG_PROBE_MODULE, args, sizeof(args), fd);
    } else
#endif
    {
        sent = ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_GENERIC, packet, (uint32)strlen(packet), 2000);
    }
    if (sent < 0) {
        snprintf(reply, cap, "ERR guest_unavailable (send failed)\n");
        return 0;
    }
    uint32 t = 0, l = 0; unsigned char *pl = NULL;
    if (ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l, 5000) < 0 || t != GMSG_REPLY) {
        free(pl);
        snprintf(reply, cap, "ERR guest_unavailable (no reply; wedged?)\n");
        return 0;
    }
    if (reload && sscanf((char *)pl, "OK gen=%d", &g_rt.active_gen) == 1) {
        /* Never fall back to the previous module's checkpoint if capture fails. */
        free(g_rt.state_snapshot);
        g_rt.state_snapshot = NULL;
        g_rt.state_snapshot_len = 0;
        free(checkpoint_undo.data);
        memset(&checkpoint_undo, 0, sizeof(checkpoint_undo));
        strcpy(runner_schema, candidate_schema);
        if (!commit_stage(g_rt.committed_tick, 1)) {
            free(pl);
            snprintf(reply, cap, "ERR invalid_state_stage\n");
            shutdown(g_rt.guest_ipc_fd, SHUT_RDWR);
            return 0;
        }
#ifdef USE_LIBTCC_JIT
        jit_start_bg_clang(g_rt.active_gen);
#endif
        host_capture_snapshot();
    }
    size_t n = l < cap - 1 ? l : cap - 1;
    memcpy(reply, pl, n); reply[n] = '\0';
    free(pl);
    return 1;
}

static int recovery_failed(const char *stage, U64 tick) {
    snprintf(g_rt.recovery_error_stage, sizeof(g_rt.recovery_error_stage), "%s", stage);
    g_rt.recovery_error_tick = tick;
    int status = 0;
    if (g_rt.guest_pid > 0) {
        if (waitpid(g_rt.guest_pid, &status, WNOHANG) == 0) {
            kill(g_rt.guest_pid, SIGKILL);
            while (waitpid(g_rt.guest_pid, &status, 0) < 0 && errno == EINTR) {}
        }
        g_rt.guest_pid = 0;
    }
    if (g_rt.guest_ipc_fd >= 0) { close(g_rt.guest_ipc_fd); g_rt.guest_ipc_fd = -1; }
    g_rt.guest_dead = 1;
    g_rt.guest_respawn_pending = 1;
    CrashReport empty = {0};
    fill_overlay_from_report(g_rt.crash_report ? g_rt.crash_report : &empty, status);
    char line[256];
    snprintf(line, sizeof(line), "GUEST_RECOVERY_FAILED stage=%s tick=%llu committed=%llu",
             stage, (unsigned long long)tick, (unsigned long long)g_rt.committed_tick);
    platform_emit_status(line);
    snprintf(g_rt.overlay.title, sizeof(g_rt.overlay.title), "GUEST RECOVERY FAILED");
    snprintf(g_rt.overlay.summary, sizeof(g_rt.overlay.summary), "%s", line);
    return -1;
}

static int replay_range(U64 base, U64 target, int restore);

int host_timeline_seek(U64 target) {
    int restore = target < g_rt.committed_tick;
    U64 base = restore ? g_rt.state_snapshot_frame : g_rt.committed_tick;
    if (!host_supervisor_alive() || !g_rt.state_snapshot || target < base ||
        target > g_rt.history_total || g_rt.history_total - base > (U64)g_rt.history_len) return -1;
    g_rt.timeline_paused = 1;
    if (target == g_rt.committed_tick) return 0;
    if (replay_range(base, target, restore) < 0) {
        g_rt.timeline_paused = 0;
        return -1;
    }
    int index = (g_rt.history_head + INPUT_HISTORY_MAX - 1 - (int)(g_rt.history_total-target)) % INPUT_HISTORY_MAX;
    g_rt.prev_input = g_rt.history_ring[index];
    g_rt.has_prev_input = 1;
    return 0;
}

int host_supervisor_respawn_with_replay(void) {
    U64 base = g_rt.state_snapshot ? g_rt.state_snapshot_frame : 0;
    U64 target = projects.initial && g_rt.timeline_paused ? g_rt.committed_tick : g_rt.history_total;
    g_rt.recovery_error_stage[0] = 0;
    g_rt.recovery_error_tick = 0;
    if (base > target || target - base > (U64)g_rt.history_len)
        return recovery_failed("history_gap", base + 1);
    if (g_rt.guest_pid > 0) {
        int st;
        if (waitpid(g_rt.guest_pid, &st, WNOHANG) == 0) {
            kill(g_rt.guest_pid, SIGKILL);
            while (waitpid(g_rt.guest_pid, &st, 0) < 0 && errno == EINTR) {}
        }
        g_rt.guest_pid = 0;
    }
    if (g_rt.guest_ipc_fd >= 0) { close(g_rt.guest_ipc_fd); g_rt.guest_ipc_fd = -1; }
    if (g_rt.crash_report) { munmap(g_rt.crash_report, sizeof(GuestShared)); g_rt.crash_report = NULL; }
    if (g_rt.guest_memfd >= 0) { close(g_rt.guest_memfd); g_rt.guest_memfd = -1; }
    if (spawn_guest() < 0) return recovery_failed("spawn", base);
    return replay_range(base, target, 1);
}

static int replay_range(U64 base, U64 target, int restore) {
    ProjectVersion *version = !restore ? projects.cursor : base ? projects.checkpoint : projects.initial;
    if (projects.initial && !version) return recovery_failed("project_history_gap", base);
    if (send_project(version) < 0) return recovery_failed("project_transfer", base);
    if (restore && g_rt.state_snapshot) {
        GuestSnapshotHeader snapshot;
        if (g_rt.state_snapshot_len <= sizeof(snapshot) || g_rt.state_snapshot_len > GMSG_MAX_PAYLOAD)
            return recovery_failed("restore", base);
        memcpy(&snapshot, g_rt.state_snapshot, sizeof(snapshot));
        GuestShared *sh = (GuestShared *)g_rt.crash_report;
        sh->undo_bytes = checkpoint_undo.bytes;
        if (checkpoint_undo.bytes) memcpy(sh->undo, checkpoint_undo.data, checkpoint_undo.bytes);
        if (snapshot.committed_tick != base ||
            ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_RESTORE, g_rt.state_snapshot,
                             (uint32)g_rt.state_snapshot_len, 2000) < 0)
            return recovery_failed("restore", base);
        uint32 t = 0, l = 0; unsigned char *pl = NULL;
        int ok = ipc_recv_timeout(g_rt.guest_ipc_fd, &t, &pl, &l, 2000) == 0 &&
                 t == GMSG_REPLY && l == strlen("OK state_pushed\n") &&
                 memcmp(pl, "OK state_pushed\n", l) == 0;
        free(pl);
        if (!ok) return recovery_failed("restore", base);
        char line[256];
        snprintf(line, sizeof(line), "GUEST_RESTORED snapshot_frame=%llu tail=%llu",
                 (unsigned long long)base, (unsigned long long)(target-base));
        platform_emit_status(line);
    } else if (restore) platform_emit_status("GUEST_RESTORE none (replaying full history from fresh state)");

    int n = (int)(target - base);
    int start = (g_rt.history_head - (int)(g_rt.history_total - base) + INPUT_HISTORY_MAX) % INPUT_HISTORY_MAX;
    /* Do not publish intermediate replay progress. */
    for (int i = 0; i < n; i++) {
        U64 tick = base + (U64)i + 1;
        int slot = (start+i) % INPUT_HISTORY_MAX;
        FrameInput *hin = &g_rt.history_ring[slot];
        if (projects.initial) {
            version = projects.ring[slot].version;
            if (!version || projects.ring[slot].tick != tick)
                return recovery_failed("project_history_gap", tick);
            if (send_project(version) < 0) return recovery_failed("project_transfer", tick);
        }
        unsigned char *pl = NULL; uint32 l = 0;
        if (ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_PREFILL, hin, sizeof(*hin), g_step_timeout_ms) < 0 ||
            ipc_send_timeout(g_rt.guest_ipc_fd, GMSG_STEP, NULL, 0, g_step_timeout_ms) < 0 ||
            wait_frame(&pl, &l, 1) < 0) {
            free(pl);
            const char *stage = g_rt.crash_report && g_rt.crash_report->magic == CRASH_REPORT_MAGIC
                                  ? "reproduced_crash" : "replay";
            return recovery_failed(stage, tick);
        }
        free(pl);
    }
    if (!commit_stage(target, 1)) return recovery_failed("state_stage", target);
    bind_version(&projects.cursor, version);
    g_rt.committed_tick = target;
    g_rt.guest_respawn_pending = 0;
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
    g_rt.guest_pid = 0;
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
    bind_version(&projects.initial, NULL);
    bind_version(&projects.checkpoint, NULL);
    bind_version(&projects.cursor, NULL);
    for (int i = 0; i < INPUT_HISTORY_MAX; ++i) bind_version(&projects.ring[i].version, NULL);
    free(g_wire_buf); g_wire_buf = NULL;
}


static void reset_session_input(void) {
    /* Clear the contiguous input fields, including pending backend events. */
    memset((unsigned char *)&g_rt + offsetof(PlatformRuntime, mouse_pos), 0,
           offsetof(PlatformRuntime, start_time_ns) - offsetof(PlatformRuntime, mouse_pos));
    g_rt.start_time_ns = platform_now_ns();
    memset(&g_rt.step_in_scratch, 0, sizeof(g_rt.step_in_scratch));
    memset(&g_rt.step_out_scratch, 0, sizeof(g_rt.step_out_scratch));
    g_rt.history_head = g_rt.history_len = 0;
    g_rt.history_total = g_rt.committed_tick = 0;
    g_rt.timeline_paused = 0;
    g_rt.force_redraw = 1;
}

int host_switch_app(const char *canonical_path) {
    if (!canonical_path || !*canonical_path || strlen(canonical_path) >= sizeof(g_rt.app_dir) ||
        !g_self_exe[0] || g_rt.is_guest) return 0;
    char dir[sizeof(g_rt.app_dir)];
    strcpy(dir, canonical_path);
    host_supervisor_shutdown();
    g_wire_len = 0;
    probes_shutdown_all();
    reset_session_input();
    free(committed.pair);
    memset(&committed, 0, sizeof(committed));
    runner_schema[0] = 0;
    free(checkpoint_undo.data);
    memset(&checkpoint_undo, 0, sizeof(checkpoint_undo));
    free(g_rt.state_snapshot);
    g_rt.state_snapshot = NULL;
    g_rt.state_snapshot_len = 0;
    g_rt.state_snapshot_frame = g_rt.frames_since_snapshot = 0;
    g_rt.active_gen = 0;
    g_rt.has_crash_repro = g_rt.has_repro_prev_input = 0;
    memset(&g_rt.overlay, 0, sizeof(g_rt.overlay));
    mu_init(&g_rt.mu_ctx);
    g_rt.mu_ctx.text_width = host_mu_text_w;
    g_rt.mu_ctx.text_height = host_mu_text_h;
    strcpy(g_rt.app_dir, dir);
    snprintf(g_rt.app_c_path, sizeof(g_rt.app_c_path), "%s/app.c", dir);
    snprintf(g_rt.app_state_path, sizeof(g_rt.app_state_path), "%s/app_state.h", dir);
    g_rt.app_mtim = g_rt.state_mtim = (struct timespec){0};
    return host_supervisor_respawn_with_replay() == 0;
}

int host_resume_blob(const void *data, size_t len) {
    GuestSnapshotHeader header;
    if (!data || len <= sizeof(header) || len > GMSG_MAX_PAYLOAD ||
        !host_supervisor_alive() || g_rt.history_total || g_rt.committed_tick) return 0;
    memcpy(&header, data, sizeof(header));
    if (header.magic != GUEST_SNAPSHOT_MAGIC || header.version != GUEST_SNAPSHOT_VERSION) return 0;
    unsigned char *copy = malloc(len);
    if (!copy) return 0;
    header.committed_tick = header.has_prev_input = 0;
    memset(&header.prev_input, 0, sizeof(header.prev_input));
    memcpy(copy, &header, sizeof(header));
    memcpy(copy + sizeof(header), (const unsigned char *)data + sizeof(header), len - sizeof(header));

    /* Keep the original baseline available for recovery if restore fails. */
    unsigned char *old = g_rt.state_snapshot;
    size_t old_len = g_rt.state_snapshot_len;
    size_t old_undo_bytes = checkpoint_undo.bytes;
    checkpoint_undo.bytes = 0;
    g_rt.state_snapshot = copy;
    g_rt.state_snapshot_len = len;
    if (replay_range(0, 0, 1) < 0) {
        checkpoint_undo.bytes = old_undo_bytes;
        g_rt.state_snapshot = old;
        g_rt.state_snapshot_len = old_len;
        free(copy);
        /* A rejected disk save must not strand an otherwise usable app. */
        if (host_supervisor_respawn_with_replay() == 0)
            memset(&g_rt.overlay, 0, sizeof(g_rt.overlay));
        return 0;
    }
    free(old);
    reset_session_input();
    g_rt.state_snapshot_frame = g_rt.frames_since_snapshot = 0;
    /* Capture the current schema and any changes made by reloaded(). */
    host_capture_snapshot();
    return 1;
}

int host_save_blob(void) {
    if (!committed.bytes || committed.tick != g_rt.committed_tick) return 0;
    if ((!g_rt.state_snapshot || g_rt.state_snapshot_frame != committed.tick) && host_supervisor_alive())
        host_capture_snapshot();
    return g_rt.state_snapshot && g_rt.state_snapshot_len > sizeof(GuestSnapshotHeader) &&
           g_rt.state_snapshot_frame == committed.tick;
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
