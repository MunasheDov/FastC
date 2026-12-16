/*
 * stdio transport (plain-text, MCP removed 2026-12).
 *
 * Protocol (least surprise): one command per line on stdin; ';' separates
 * several commands on one line. Replies are cmd_core text terminated by a
 * single "END" line. EOF (Ctrl-D / closed pipe) ends input. Bare
 * "status"/"ping" lines are answered by the comms thread from the atomic
 * snapshot (works while the frame loop is wedged). Drive via FIFO:
 *   mkfifo /tmp/fastc-in.fifo
 *   ./bin/fastc --split --app apps/<name> --stdio < /tmp/fastc-in.fifo > /tmp/fastc-out.txt &
 *   echo 'status' > /tmp/fastc-in.fifo   (agent write tool can do this directly)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>

#define MCP_SERVER_NAME "fastc"
#define MCP_SERVER_VERSION "1.0.0"
#define MCP_PROTOCOL_FALLBACK "2024-11-05"


/* ================= Direct (in-process) transport =================
 * Enabled with --mcp-stdio on the host. stdin lines are queued (never
 * executed inline — stdin may be a pipe read by the poll below); the host
 * frame loop drains the queue via mcp_stdio_poll(), executing tool calls
 * through host/cmd_core.c on the step thread. Responses go to stdout. */
#include <poll.h>
#include <fcntl.h>
#include "host_internal.h"

static int g_direct_ready = 0;


/* ---- Comms thread: reads stdin, answers status-class locally from the
   atomic snapshot, queues everything else for the frame loop. The frame
   loop (mcp_stdio_poll) drains the queue and executes via cmd_core, so
   only ONE thread ever touches PlatformRuntime. stdout writes are
   serialized by g_out_mu (reader-thread fast replies vs loop replies). */
#include <pthread.h>
static pthread_mutex_t g_out_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_q_mu = PTHREAD_MUTEX_INITIALIZER;
#define MCP_QUEUE_MAX 64
static char *g_queue[MCP_QUEUE_MAX];
static int g_q_head = 0, g_q_tail = 0, g_q_count = 0;
static volatile int g_reader_stop = 0;
static pthread_t g_reader_thr;
static int g_reader_started = 0;

/* Fast-path: status/ping lines answered from the atomic snapshot without
   waiting for the frame loop (works while app_step is wedged). */
static int stdio_try_fast_reply(char *line) {
    while (*line == ' ' || *line == '\t') line++;
    int is_status = (strncmp(line, "status", 6) == 0 && (line[6] == '\0' || line[6] == ' '));
    int is_ping = (strncmp(line, "ping", 4) == 0 && (line[4] == '\0' || line[4] == ' '));
    if (!is_status && !is_ping) return 0;
    int phase = __atomic_load_n(&g_rt.snap_phase, __ATOMIC_RELAXED);
    int gen = __atomic_load_n(&g_rt.snap_gen, __ATOMIC_RELAXED);
    int ov = __atomic_load_n(&g_rt.snap_overlay, __ATOMIC_RELAXED);
    int alive = __atomic_load_n(&g_rt.snap_guest_alive, __ATOMIC_RELAXED);
    uint64 frame = __atomic_load_n(&g_rt.snap_frame, __ATOMIC_RELAXED);
    uint64 committed = __atomic_load_n(&g_rt.snap_committed_tick, __ATOMIC_RELAXED);
    uint64 error_tick = __atomic_load_n(&g_rt.snap_recovery_error_tick, __ATOMIC_RELAXED);
    char error_stage[32];
    for (size_t i = 0; i < sizeof(error_stage) - 1; i++)
        error_stage[i] = __atomic_load_n(&g_rt.snap_recovery_error_stage[i], __ATOMIC_RELAXED);
    error_stage[sizeof(error_stage) - 1] = 0;
    U64 now = platform_now_ns();
    U64 since = __atomic_load_n(&g_rt.snap_phase_since_ns, __ATOMIC_RELAXED);
    double age_ms = since ? (double)(now - since) / 1e6 : 0.0;
    const char *phases[] = { "running", "stepping", "guest_dead", "overlay" };
    char text[1024];
    if (is_status) {
        snprintf(text, sizeof(text),
                 "OK phase=%s app=%s split=%d guest_alive=%d gen=%d overlay=%d frame=%llu history_total=%llu committed_tick=%llu recovery_error_stage=%s recovery_error_tick=%llu phase_age_ms=%.1f headless=%d bounds=%d stopping=%d stdio=1\nEND\n",
                 phases[phase & 3], g_rt.app_dir, g_rt.split_mode, alive, gen, ov,
                 (unsigned long long)frame, (unsigned long long)frame, (unsigned long long)committed,
                 error_stage[0] ? error_stage : "none", (unsigned long long)error_tick, age_ms, g_rt.headless, g_rt.use_bounds,
                 g_rt.host_stop_requested);
    } else {
        snprintf(text, sizeof(text),
                 "OK pong app=%s gen=%d bounds=%d headless=%d overlay=%d (comms-thread)\nEND\n",
                 g_rt.app_dir, gen, g_rt.use_bounds, g_rt.headless, ov);
    }
    pthread_mutex_lock(&g_out_mu);
    fputs(text, stdout);
    fflush(stdout);
    pthread_mutex_unlock(&g_out_mu);
    return 1;
}

static void *mcp_reader_main(void *arg) {
    (void)arg;
    char *line = NULL;
    size_t cap = 0;
    ssize_t nread;
    while (!g_reader_stop && (nread = getline(&line, &cap, stdin)) > 0) {
        while (nread > 0 && (line[nread - 1] == '\n' || line[nread - 1] == '\r')) line[--nread] = '\0';
        if (nread == 0) continue;
        if (stdio_try_fast_reply(line)) continue;
        /* ';' separates commands on one line; each becomes a queued line.
           Exempt `eval ...` lines: C bodies need their semicolons intact.
           (Multi-statement eval: put it all after one `eval ` on one line.) */
        {
            char *save = NULL;
            char *seg = NULL;
            const char *trim = line;
            while (*trim == ' ' || *trim == '\t') trim++;
            if (strncmp(trim, "eval ", 5) == 0 || strcmp(trim, "eval") == 0) {
                pthread_mutex_lock(&g_q_mu);
                if (g_q_count < MCP_QUEUE_MAX) {
                    g_queue[g_q_tail] = strdup(line);
                    g_q_tail = (g_q_tail + 1) % MCP_QUEUE_MAX;
                    g_q_count++;
                }
                pthread_mutex_unlock(&g_q_mu);
                continue;
            }
            seg = strtok_r(line, ";", &save);
            pthread_mutex_lock(&g_q_mu);
            while (seg) {
                while (*seg == ' ' || *seg == '\t') seg++;
                size_t sl = strlen(seg);
                while (sl > 0 && (seg[sl-1] == ' ' || seg[sl-1] == '\t' || seg[sl-1] == '\r')) seg[--sl] = '\0';
                if (*seg && g_q_count < MCP_QUEUE_MAX) {
                    g_queue[g_q_tail] = strdup(seg);
                    g_q_tail = (g_q_tail + 1) % MCP_QUEUE_MAX;
                    g_q_count++;
                }
                seg = strtok_r(NULL, ";", &save);
            }
            pthread_mutex_unlock(&g_q_mu);
            continue;
        }
        pthread_mutex_lock(&g_q_mu);
        if (g_q_count < MCP_QUEUE_MAX) {
            g_queue[g_q_tail] = strdup(line);
            g_q_tail = (g_q_tail + 1) % MCP_QUEUE_MAX;
            g_q_count++;
        }
        pthread_mutex_unlock(&g_q_mu);
    }
    free(line);
    return NULL;
}

/* If stdin is a FIFO, reopen it O_RDWR and dup onto fd 0: the host then
   holds a write end itself, so writers attaching/detaching (agent write
   calls, shell redirections) NEVER deliver EOF to the reader thread.
   Sessions survive arbitrary writer churn; only host_stop ends them. */
static void stdio_open_fifo_rdwr(void) {
    struct stat st;
    if (fstat(STDIN_FILENO, &st) < 0) return;
    if (!S_ISFIFO(st.st_mode)) return;
    int fd = open("/tmp/fastc-in.fifo", O_RDWR);
    if (fd >= 0 && fd != STDIN_FILENO) {
        dup2(fd, STDIN_FILENO);
        close(fd);
    }
    /* Also try the conventional path when stdin came from a redirected
       anonymous pipe/FIFO with a different name: /proc/self/fd/0 link. */
    char target[512];
    ssize_t n = readlink("/proc/self/fd/0", target, sizeof(target) - 1);
    if (n > 0) {
        target[n] = '\0';
        int fd2 = open(target, O_RDWR);
        if (fd2 >= 0 && fd2 != STDIN_FILENO) {
            dup2(fd2, STDIN_FILENO);
            close(fd2);
        }
    }
}

/* Explicit FIFO ownership (--stdio-fifo <path>): open RDWR in the host
   itself and dup onto stdin, so launch never blocks waiting for a writer
   and writer churn never EOFs the session. */
static int g_fifo_fd = -1;
int stdio_open_fifo_path(const char *path) {
    if (!path || !path[0]) return 0;
    int fd = open(path, O_RDWR);
    if (fd < 0) return -1;
    if (fd != STDIN_FILENO) {
        dup2(fd, STDIN_FILENO);
        close(fd);
    }
    g_fifo_fd = STDIN_FILENO;
    return 0;
}

int mcp_stdio_init(int direct) {
    (void)direct;
    if (g_fifo_fd < 0) stdio_open_fifo_rdwr();
    /* NOTE: stdin stays BLOCKING now (reader thread owns it). */
    g_direct_ready = 1;
    g_reader_stop = 0;
    if (pthread_create(&g_reader_thr, NULL, mcp_reader_main, NULL) == 0) {
        pthread_detach(g_reader_thr);
        g_reader_started = 1;
    }
    fprintf(stderr, "fastc mcp: direct stdio transport active (comms thread + frame-loop queue)\n");
    return 0;
}

int mcp_stdio_fd(void) { return STDIN_FILENO; }

void mcp_stdio_poll(FrameInput *in_template, InputPrev prev) {
    (void)in_template; (void)prev;
    if (!g_direct_ready) return;
    for (;;) {
        char *line = NULL;
        pthread_mutex_lock(&g_q_mu);
        if (g_q_count > 0) {
            line = g_queue[g_q_head];
            g_queue[g_q_head] = NULL;
            g_q_head = (g_q_head + 1) % MCP_QUEUE_MAX;
            g_q_count--;
        }
        pthread_mutex_unlock(&g_q_mu);
        if (!line) break;
        /* Execute on the frame-loop thread (single-writer). Reply text is
           written verbatim; each drained batch ends with an END line so
           stream readers know the response is complete. */
        char *rbuf = NULL; size_t rlen = 0;
        FILE *mf = open_memstream(&rbuf, &rlen);
        if (mf) {
            FrameInput *in = &g_rt.step_in_scratch;
            InputPrev pv = g_rt.has_prev_input ? (InputPrev)&g_rt.prev_input : NULL;
            char *copy = strdup(line);
            if (copy) {
                cmd_execute_packet(copy, strlen(copy), in, pv, mf);
                free(copy);
            }
            fclose(mf);
            pthread_mutex_lock(&g_out_mu);
            if (rbuf && rlen > 0) fwrite(rbuf, 1, rlen, stdout);
            /* Some verbs already END-terminate (dumps); ensure exactly one. */
            int need_end = !(rlen >= 4 && memcmp(rbuf + rlen - 4, "END\n", 4) == 0);
            if (need_end) fputs("END\n", stdout);
            fflush(stdout);
            pthread_mutex_unlock(&g_out_mu);
            free(rbuf);
        }
        free(line);
        /* One batch per frame keeps input latency bounded and replies
           grouped; remaining queue drains next frame. */
        break;
    }
}

void mcp_stdio_shutdown(void) {
    g_direct_ready = 0;
    g_reader_stop = 1;
}
