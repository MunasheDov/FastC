/*
 * Plain-text command transport on stdin/stdout (enabled by default) plus a
 * local control IPC server for live windowed instances (`fastc ctl`).
 *
 * One command per line; ';' separates commands on one line (except `eval` and
 * `probe set`). Replies terminate with an "END" line. Bare "status" and "ping"
 * answer immediately from the atomic snapshot even if the frame loop stalls.
 */
#include "host_internal.h"
#include "os.h"

enum {
    STDIO_QUEUE_MAX = 64,
    STDIO_LINE_MAX  = 256 * 1024,
};

typedef struct {
    char        *line;
    OsLocalConn *reply_conn;     /* NULL = stdout, non-NULL = live control client */
    int         *completed_flag; /* optional sync flag for socket client */
} QueuedCommand;

static int            g_direct_ready = 0;
static OsMutex       *g_output_mutex = NULL;
static OsMutex       *g_queue_mutex = NULL;
static OsCond        *g_queue_done_condition = NULL;
static QueuedCommand  g_queue[STDIO_QUEUE_MAX];
static int            g_queue_head = 0, g_queue_tail = 0, g_queue_count = 0;
static OsWake        *g_wake = NULL;
static volatile i32   g_reader_stop = 0;
static int            g_reader_started = 0;

static OsLocalServer *g_ctl_server = NULL;
static OsThread      *g_ctl_thread = NULL;

static void wake_frame_loop(void) {
    if (g_wake) os_wake_signal(g_wake);
}

static void write_reply(OsLocalConn *reply_conn, const char *data, usize length, int append_end) {
    if (reply_conn) {
        if (data && length > 0) os_local_write_all(reply_conn, data, length);
        if (append_end) os_local_write_all(reply_conn, "END\n", 4);
        return;
    }
    if (g_output_mutex) os_mutex_lock(g_output_mutex);
    if (data && length > 0) fwrite(data, 1, length, stdout);
    if (append_end) fputs("END\n", stdout);
    fflush(stdout);
    if (g_output_mutex) os_mutex_unlock(g_output_mutex);
}

/* Fast-path: status/ping lines answer directly from the atomic snapshot. */
static int try_fast_reply(char *line, OsLocalConn *reply_conn) {
    while (*line == ' ' || *line == '\t') line++;
    int is_status = (cstr_starts_with(line, "status") && (line[6] == '\0' || line[6] == ' '));
    int is_ping = (cstr_starts_with(line, "ping") && (line[4] == '\0' || line[4] == ' '));
    if (!is_status && !is_ping) return 0;

    int phase = __atomic_load_n(&g_rt.snap_phase, __ATOMIC_RELAXED);
    int gen = __atomic_load_n(&g_rt.snap_gen, __ATOMIC_RELAXED);
    int overlay = __atomic_load_n(&g_rt.snap_overlay, __ATOMIC_RELAXED);
    int alive = __atomic_load_n(&g_rt.snap_guest_alive, __ATOMIC_RELAXED);
    int host_outdated = __atomic_load_n(&g_rt.snap_host_outdated, __ATOMIC_RELAXED);
    u64 frame = __atomic_load_n(&g_rt.snap_frame, __ATOMIC_RELAXED);
    u64 committed = __atomic_load_n(&g_rt.snap_committed_tick, __ATOMIC_RELAXED);
    u64 error_tick = __atomic_load_n(&g_rt.snap_recovery_error_tick, __ATOMIC_RELAXED);
    char error_stage[32];
    for (usize index = 0; index < sizeof(error_stage) - 1; index++)
        error_stage[index] = __atomic_load_n(&g_rt.snap_recovery_error_stage[index], __ATOMIC_RELAXED);
    error_stage[sizeof(error_stage) - 1] = 0;
    u64 now = platform_now_ns();
    u64 since = __atomic_load_n(&g_rt.snap_phase_since_ns, __ATOMIC_RELAXED);
    double age_ms = since ? (double)(now - since) / 1e6 : 0.0;
    static const char *const phases[] = { "running", "stepping", "guest_dead", "overlay" };
    char text[1024];
    if (is_status) {
        cstr_fmt(text, sizeof(text),
                 "OK phase=%s app=%s split=%d guest_alive=%d gen=%d overlay=%d frame=%llu history_total=%llu committed_tick=%llu recovery_error_stage=%s recovery_error_tick=%llu phase_age_ms=%.1f headless=%d bounds=%d stopping=%d stdio=1 host_outdated=%d%s\nEND\n",
                 phases[phase & 3], g_rt.app_dir, g_rt.split_mode, alive, gen, overlay,
                 (u64)frame, (u64)frame, (u64)committed,
                 error_stage[0] ? error_stage : "none", (u64)error_tick, age_ms,
                 g_rt.headless, g_rt.use_bounds, g_rt.host_stop_requested, host_outdated,
                 overlay ? " hint=fault" : "");
    } else {
        cstr_fmt(text, sizeof(text),
                 "OK pong app=%s gen=%d bounds=%d headless=%d overlay=%d (comms-thread)\nEND\n",
                 g_rt.app_dir, gen, g_rt.use_bounds, g_rt.headless, overlay);
    }
    write_reply(reply_conn, text, (usize)cstr_len(text), 0);
    return 1;
}

static void enqueue_command_line(char *line, OsLocalConn *reply_conn, int wait_for_completion) {
    if (try_fast_reply(line, reply_conn)) return;

    const char *trimmed = line;
    while (*trimmed == ' ' || *trimmed == '\t') trimmed++;
    int keep_semicolons = (cstr_starts_with(trimmed, "probe set ") ||
                           cstr_starts_with(trimmed, "eval ") ||
                           cstr_eq(trimmed, "eval"));

    if (keep_semicolons) {
        int completed = 0;
        os_mutex_lock(g_queue_mutex);
        if (g_queue_count < STDIO_QUEUE_MAX) {
            g_queue[g_queue_tail] = (QueuedCommand){
                .line = os_strdup(line),
                .reply_conn = reply_conn,
                .completed_flag = wait_for_completion ? &completed : NULL,
            };
            g_queue_tail = (g_queue_tail + 1) % STDIO_QUEUE_MAX;
            g_queue_count++;
            wake_frame_loop();
            if (wait_for_completion) {
                while (!completed && !g_reader_stop) {
                    os_cond_wait(g_queue_done_condition, g_queue_mutex);
                }
            }
        }
        os_mutex_unlock(g_queue_mutex);
        return;
    }

    char *cursor = line;
    while (*cursor) {
        char *segment = cursor;
        while (*cursor && *cursor != ';') cursor++;
        if (*cursor == ';') *cursor++ = '\0';
        while (*segment == ' ' || *segment == '\t') segment++;
        usize length = (usize)cstr_len(segment);
        while (length > 0 && (segment[length - 1] == ' ' || segment[length - 1] == '\t' || segment[length - 1] == '\r'))
            segment[--length] = '\0';
        if (*segment) {
            int completed = 0;
            os_mutex_lock(g_queue_mutex);
            if (g_queue_count < STDIO_QUEUE_MAX) {
                g_queue[g_queue_tail] = (QueuedCommand){
                    .line = os_strdup(segment),
                    .reply_conn = reply_conn,
                    .completed_flag = wait_for_completion ? &completed : NULL,
                };
                g_queue_tail = (g_queue_tail + 1) % STDIO_QUEUE_MAX;
                g_queue_count++;
                wake_frame_loop();
                if (wait_for_completion) {
                    while (!completed && !g_reader_stop) {
                        os_cond_wait(g_queue_done_condition, g_queue_mutex);
                    }
                }
            }
            os_mutex_unlock(g_queue_mutex);
        }
    }
}

static isize read_stdio_line(FILE *stream, char **buf_ptr, usize *cap_ptr) {
    if (!*buf_ptr || *cap_ptr < 256) {
        usize init_cap = 1024;
        char *nb = (char *)os_mem_realloc(*buf_ptr, init_cap);
        if (!nb) return -1;
        *buf_ptr = nb;
        *cap_ptr = init_cap;
    }
    usize len = 0;
    for (;;) {
        if (!fgets(*buf_ptr + len, (int)(*cap_ptr - len), stream)) {
            return len > 0 ? (isize)len : -1;
        }
        len += cstr_len(*buf_ptr + len);
        if (len > 0 && (*buf_ptr)[len - 1] == '\n') return (isize)len;
        if (len + 1 < *cap_ptr) return (isize)len;
        if (*cap_ptr >= STDIO_LINE_MAX) return (isize)len;
        usize next_cap = *cap_ptr * 2;
        if (next_cap > STDIO_LINE_MAX) next_cap = STDIO_LINE_MAX;
        char *nb = (char *)os_mem_realloc(*buf_ptr, next_cap);
        if (!nb) return (isize)len;
        *buf_ptr = nb;
        *cap_ptr = next_cap;
    }
}

static int line_has_host_exit_cmd(const char *line) {
    const char *cursor = line;
    while (*cursor) {
        while (*cursor == ' ' || *cursor == '\t' || *cursor == ';') cursor++;
        const char *seg = cursor;
        while (*cursor && *cursor != ';') cursor++;
        const char *end = cursor;
        while (end > seg && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) end--;
        s8 tok = s8_from_parts((const u8 *)seg, (isize)(end - seg));
        if (s8_eq(tok, s8_lit("host_restart")) || s8_eq(tok, s8_lit("host_stop")) ||
            s8_eq(tok, s8_lit("host_kill"))) {
            return 1;
        }
    }
    return 0;
}

static void stdin_reader_main(void *argument) {
    (void)argument;
    /* Keep stdin unbuffered so host_restart execv() never discards pre-buffered
     * commands that were piped immediately after "host_restart\n". */
    setvbuf(stdin, NULL, _IONBF, 0);
    char *line = NULL;
    usize capacity = 0;
    isize bytes_read;
    while (!g_reader_stop && (bytes_read = read_stdio_line(stdin, &line, &capacity)) > 0) {
        while (bytes_read > 0 && (line[bytes_read - 1] == '\n' || line[bytes_read - 1] == '\r'))
            line[--bytes_read] = '\0';
        if (bytes_read == 0) continue;
        int stop_reading = line_has_host_exit_cmd(line);
        enqueue_command_line(line, NULL, 0);
        if (stop_reading) break;
    }
    os_mem_free(line);
}

static int ensure_state_directory(char directory[OS_PATH_MAX], int create) {
    char state_dir[OS_PATH_MAX];
    if (!os_state_dir(state_dir, sizeof(state_dir))) return 0;
    int length = cstr_fmt(directory, OS_PATH_MAX, "%s/fastc", state_dir);
    if (length <= 0 || length >= OS_PATH_MAX) return 0;
    if (create && !os_dir_ensure(directory)) return 0;
    OsStat st;
    return os_lstat(directory, &st) && st.is_dir && st.owned_by_user;
}

static void ctl_socket_main(void *argument) {
    (void)argument;
    while (!g_reader_stop && g_ctl_server) {
        OsLocalConn *client = os_local_server_accept(g_ctl_server, 200);
        if (!client) continue;

        usize line_cap = 1024;
        usize line_len = 0;
        char *line = (char *)os_mem_alloc(line_cap);
        char chunk[1024];
        while (line && !g_reader_stop) {
            isize n = os_local_read(client, chunk, sizeof(chunk));
            if (n <= 0) break;
            for (isize i = 0; i < n && !g_reader_stop; ++i) {
                char c = chunk[i];
                if (c == '\n') {
                    while (line_len > 0 && line[line_len - 1] == '\r') line_len--;
                    line[line_len] = '\0';
                    if (line_len > 0) enqueue_command_line(line, client, 1);
                    line_len = 0;
                } else {
                    if (line_len + 2 >= line_cap && line_cap < STDIO_LINE_MAX) {
                        usize next_cap = line_cap * 2;
                        if (next_cap > STDIO_LINE_MAX) next_cap = STDIO_LINE_MAX;
                        char *nb = (char *)os_mem_realloc(line, next_cap);
                        if (nb) {
                            line = nb;
                            line_cap = next_cap;
                        }
                    }
                    if (line_len + 1 < line_cap) line[line_len++] = c;
                }
            }
        }
        if (line && !g_reader_stop && line_len > 0) {
            while (line_len > 0 && line[line_len - 1] == '\r') line_len--;
            line[line_len] = '\0';
            if (line_len > 0) enqueue_command_line(line, client, 1);
        }
        os_mem_free(line);
        os_local_close(client);
    }
}

static void ctl_socket_start(void) {
    if (g_rt.headless || g_ctl_server) return;
    char state_dir[OS_PATH_MAX];
    if (!ensure_state_directory(state_dir, 1)) return;

    char socket_path[OS_PATH_MAX];
    char latest_link[OS_PATH_MAX];
    int path_len = cstr_fmt(socket_path, sizeof(socket_path), "%s/ctl-%llu.sock", state_dir, (u64)os_pid());
    int link_len = cstr_fmt(latest_link, sizeof(latest_link), "%s/ctl.sock", state_dir);
    if (path_len <= 0 || path_len >= OS_PATH_MAX || link_len <= 0 || link_len >= OS_PATH_MAX) return;

    g_ctl_server = os_local_server_open(socket_path, latest_link);
    if (!g_ctl_server) return;

    g_ctl_thread = os_thread_spawn(ctl_socket_main, NULL);
    if (!g_ctl_thread) {
        os_local_server_close(g_ctl_server);
        g_ctl_server = NULL;
    }
}

int mcp_stdio_init(int direct) {
    (void)direct;
    if (!g_output_mutex) g_output_mutex = os_mutex_create();
    if (!g_queue_mutex) g_queue_mutex = os_mutex_create();
    if (!g_queue_done_condition) g_queue_done_condition = os_cond_create();
    if (!g_wake) g_wake = os_wake_create();
    g_direct_ready = 1;
    g_reader_stop = 0;
    if (!g_reader_started && os_thread_spawn_detached(stdin_reader_main, NULL)) {
        g_reader_started = 1;
    }
    ctl_socket_start();
    return 0;
}

int mcp_stdio_fd(void) { return os_wake_fd(g_wake); }

void mcp_stdio_poll(FrameInput *in_template, InputPrev prev) {
    (void)in_template;
    (void)prev;
    if (!g_direct_ready) return;
    if (g_wake) os_wake_drain(g_wake);
    for (;;) {
        QueuedCommand item = {0};
        int remaining = 0;
        os_mutex_lock(g_queue_mutex);
        if (g_queue_count > 0) {
            item = g_queue[g_queue_head];
            MemoryZero(&g_queue[g_queue_head], sizeof(item));
            g_queue_head = (g_queue_head + 1) % STDIO_QUEUE_MAX;
            g_queue_count--;
            remaining = g_queue_count;
        }
        os_mutex_unlock(g_queue_mutex);
        if (!item.line) break;

        char *reply_buffer = NULL;
        usize reply_length = 0;
        FILE *mem_stream = open_memstream(&reply_buffer, &reply_length);
        if (mem_stream) {
            FrameInput *in = &g_rt.step_in_scratch;
            InputPrev previous = g_rt.has_prev_input ? (InputPrev)&g_rt.prev_input : NULL;
            char *copy = os_strdup(item.line);
            if (copy) {
                cmd_execute_packet(copy, (usize)cstr_len(copy), in, previous, mem_stream);
                os_mem_free(copy);
            }
            host_publish_status_snapshot();
            fclose(mem_stream);
            int need_end = !(reply_length >= 4 && memcmp(reply_buffer + reply_length - 4, "END\n", 4) == 0);
            write_reply(item.reply_conn, reply_buffer, reply_length, need_end);
            os_mem_free(reply_buffer);
        }
        os_mem_free(item.line);
        if (item.completed_flag) {
            os_mutex_lock(g_queue_mutex);
            *item.completed_flag = 1;
            os_cond_broadcast(g_queue_done_condition);
            os_mutex_unlock(g_queue_mutex);
        }
        if (remaining > 0) wake_frame_loop();
        break;
    }
}

void mcp_stdio_shutdown(void) {
    g_direct_ready = 0;
    if (g_queue_mutex) {
        os_mutex_lock(g_queue_mutex);
        g_reader_stop = 1;
        if (g_queue_done_condition) os_cond_broadcast(g_queue_done_condition);
        os_mutex_unlock(g_queue_mutex);
    } else {
        g_reader_stop = 1;
    }

    if (g_ctl_server) os_local_server_stop(g_ctl_server);
    if (g_ctl_thread) {
        os_thread_join(g_ctl_thread);
        g_ctl_thread = NULL;
    }
    if (g_ctl_server) {
        os_local_server_close(g_ctl_server);
        g_ctl_server = NULL;
    }
    if (g_wake) {
        os_wake_destroy(g_wake);
        g_wake = NULL;
    }
}

/* Client subcommand: `fastc ctl [--pid <pid>] [command...]` */
int fastc_ctl_client_main(int argc, char **argv) {
    char state_dir[OS_PATH_MAX];
    if (!ensure_state_directory(state_dir, 0)) {
        fprintf(stderr, "ERR no_fastc_state_dir\n");
        return 1;
    }

    const char *pid_arg = NULL;
    int first_command = 2;
    if (argc >= 4 && cstr_eq(argv[2], "--pid")) {
        pid_arg = argv[3];
        first_command = 4;
    }

    char socket_path[OS_PATH_MAX];
    int path_len = pid_arg
                   ? cstr_fmt(socket_path, sizeof(socket_path), "%s/ctl-%s.sock", state_dir, pid_arg)
                   : cstr_fmt(socket_path, sizeof(socket_path), "%s/ctl.sock", state_dir);
    if (path_len <= 0 || path_len >= OS_PATH_MAX) {
        fprintf(stderr, "ERR ctl_socket_path_too_long\n");
        return 1;
    }

    char err_buf[256];
    OsLocalConn *conn = os_local_connect(socket_path, err_buf, sizeof(err_buf));
    if (!conn) {
        fprintf(stderr, "ERR no_live_instance path=%s (%s)\n", socket_path, err_buf[0] ? err_buf : "connect failed");
        return 1;
    }

    if (first_command < argc) {
        for (int index = first_command; index < argc; ++index) {
            os_local_write_all(conn, argv[index], (usize)cstr_len(argv[index]));
            os_local_write_all(conn, "\n", 1);
        }
    } else {
        char buffer[4096];
        usize count;
        while ((count = fread(buffer, 1, sizeof(buffer), stdin)) > 0) {
            os_local_write_all(conn, buffer, count);
        }
    }
    os_local_shutdown_write(conn);

    char reply[4096];
    for (;;) {
        isize count = os_local_read(conn, reply, sizeof(reply));
        if (count <= 0) break;
        fwrite(reply, 1, (usize)count, stdout);
    }
    fflush(stdout);
    os_local_close(conn);
    return 0;
}
