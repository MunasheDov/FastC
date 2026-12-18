/*
 * Plain-text command transport on stdin/stdout (enabled by default) plus a
 * local AF_UNIX control socket for live windowed instances (`fastc ctl`).
 *
 * One command per line; ';' separates commands on one line (except `eval` and
 * `probe set`). Replies terminate with an "END" line. Bare "status" and "ping"
 * answer immediately from the atomic snapshot even if the frame loop stalls.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "host_internal.h"

enum {
    STDIO_QUEUE_MAX = 64,
};

typedef struct {
    char *line;
    int reply_fd;           /* -1 = stdout, >= 0 = live Unix control socket client */
    int *completed_flag;    /* optional sync flag for socket client */
} QueuedCommand;

static int g_direct_ready = 0;
static pthread_mutex_t g_output_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_queue_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_queue_done_condition = PTHREAD_COND_INITIALIZER;
static QueuedCommand g_queue[STDIO_QUEUE_MAX];
static int g_queue_head = 0, g_queue_tail = 0, g_queue_count = 0;
static int g_wake_pipe[2] = { -1, -1 };
static volatile int g_reader_stop = 0;
static pthread_t g_reader_thread;
static int g_reader_started = 0;

static int g_ctl_listen_fd = -1;
static pthread_t g_ctl_thread;
static int g_ctl_started = 0;
static char g_ctl_socket_path[PATH_MAX];
static char g_ctl_latest_link[PATH_MAX];

static void wake_frame_loop(void) {
    if (g_wake_pipe[1] >= 0) {
        char byte = 1;
        ssize_t unused = write(g_wake_pipe[1], &byte, 1);
        (void)unused;
    }
}

static void write_all_fd(int fd, const char *data, size_t length) {
    size_t sent = 0;
    while (sent < length) {
        ssize_t count = send(fd, data + sent, length - sent, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        sent += (size_t)count;
    }
}

static void write_reply(int reply_fd, const char *data, size_t length, int append_end) {
    if (reply_fd >= 0) {
        if (data && length > 0) write_all_fd(reply_fd, data, length);
        if (append_end) write_all_fd(reply_fd, "END\n", 4);
        return;
    }
    pthread_mutex_lock(&g_output_mutex);
    if (data && length > 0) fwrite(data, 1, length, stdout);
    if (append_end) fputs("END\n", stdout);
    fflush(stdout);
    pthread_mutex_unlock(&g_output_mutex);
}

/* Fast-path: status/ping lines answer directly from the atomic snapshot. */
static int try_fast_reply(char *line, int reply_fd) {
    while (*line == ' ' || *line == '\t') line++;
    int is_status = (strncmp(line, "status", 6) == 0 && (line[6] == '\0' || line[6] == ' '));
    int is_ping = (strncmp(line, "ping", 4) == 0 && (line[4] == '\0' || line[4] == ' '));
    if (!is_status && !is_ping) return 0;

    int phase = __atomic_load_n(&g_rt.snap_phase, __ATOMIC_RELAXED);
    int gen = __atomic_load_n(&g_rt.snap_gen, __ATOMIC_RELAXED);
    int overlay = __atomic_load_n(&g_rt.snap_overlay, __ATOMIC_RELAXED);
    int alive = __atomic_load_n(&g_rt.snap_guest_alive, __ATOMIC_RELAXED);
    int host_outdated = __atomic_load_n(&g_rt.snap_host_outdated, __ATOMIC_RELAXED);
    uint64 frame = __atomic_load_n(&g_rt.snap_frame, __ATOMIC_RELAXED);
    uint64 committed = __atomic_load_n(&g_rt.snap_committed_tick, __ATOMIC_RELAXED);
    uint64 error_tick = __atomic_load_n(&g_rt.snap_recovery_error_tick, __ATOMIC_RELAXED);
    char error_stage[32];
    for (size_t index = 0; index < sizeof(error_stage) - 1; index++)
        error_stage[index] = __atomic_load_n(&g_rt.snap_recovery_error_stage[index], __ATOMIC_RELAXED);
    error_stage[sizeof(error_stage) - 1] = 0;
    U64 now = platform_now_ns();
    U64 since = __atomic_load_n(&g_rt.snap_phase_since_ns, __ATOMIC_RELAXED);
    double age_ms = since ? (double)(now - since) / 1e6 : 0.0;
    static const char *const phases[] = { "running", "stepping", "guest_dead", "overlay" };
    char text[1024];
    if (is_status) {
        snprintf(text, sizeof(text),
                 "OK phase=%s app=%s split=%d guest_alive=%d gen=%d overlay=%d frame=%llu history_total=%llu committed_tick=%llu recovery_error_stage=%s recovery_error_tick=%llu phase_age_ms=%.1f headless=%d bounds=%d stopping=%d stdio=1 host_outdated=%d%s\nEND\n",
                 phases[phase & 3], g_rt.app_dir, g_rt.split_mode, alive, gen, overlay,
                 (unsigned long long)frame, (unsigned long long)frame, (unsigned long long)committed,
                 error_stage[0] ? error_stage : "none", (unsigned long long)error_tick, age_ms,
                 g_rt.headless, g_rt.use_bounds, g_rt.host_stop_requested, host_outdated,
                 overlay ? " hint=fault" : "");
    } else {
        snprintf(text, sizeof(text),
                 "OK pong app=%s gen=%d bounds=%d headless=%d overlay=%d (comms-thread)\nEND\n",
                 g_rt.app_dir, gen, g_rt.use_bounds, g_rt.headless, overlay);
    }
    write_reply(reply_fd, text, strlen(text), 0);
    return 1;
}

static void enqueue_command_line(char *line, int reply_fd, int wait_for_completion) {
    if (try_fast_reply(line, reply_fd)) return;

    const char *trimmed = line;
    while (*trimmed == ' ' || *trimmed == '\t') trimmed++;
    int keep_semicolons = (strncmp(trimmed, "probe set ", 10) == 0 ||
                           strncmp(trimmed, "eval ", 5) == 0 ||
                           strcmp(trimmed, "eval") == 0);

    if (keep_semicolons) {
        int completed = 0;
        pthread_mutex_lock(&g_queue_mutex);
        if (g_queue_count < STDIO_QUEUE_MAX) {
            g_queue[g_queue_tail] = (QueuedCommand){
                .line = strdup(line),
                .reply_fd = reply_fd,
                .completed_flag = wait_for_completion ? &completed : NULL,
            };
            g_queue_tail = (g_queue_tail + 1) % STDIO_QUEUE_MAX;
            g_queue_count++;
            wake_frame_loop();
            if (wait_for_completion) {
                while (!completed && !g_reader_stop) {
                    pthread_cond_wait(&g_queue_done_condition, &g_queue_mutex);
                }
            }
        }
        pthread_mutex_unlock(&g_queue_mutex);
        return;
    }

    char *save_ptr = NULL;
    char *segment = strtok_r(line, ";", &save_ptr);
    while (segment) {
        while (*segment == ' ' || *segment == '\t') segment++;
        size_t length = strlen(segment);
        while (length > 0 && (segment[length - 1] == ' ' || segment[length - 1] == '\t' || segment[length - 1] == '\r'))
            segment[--length] = '\0';
        if (*segment) {
            int completed = 0;
            pthread_mutex_lock(&g_queue_mutex);
            if (g_queue_count < STDIO_QUEUE_MAX) {
                g_queue[g_queue_tail] = (QueuedCommand){
                    .line = strdup(segment),
                    .reply_fd = reply_fd,
                    .completed_flag = wait_for_completion ? &completed : NULL,
                };
                g_queue_tail = (g_queue_tail + 1) % STDIO_QUEUE_MAX;
                g_queue_count++;
                wake_frame_loop();
                if (wait_for_completion) {
                    while (!completed && !g_reader_stop) {
                        pthread_cond_wait(&g_queue_done_condition, &g_queue_mutex);
                    }
                }
            }
            pthread_mutex_unlock(&g_queue_mutex);
        }
        segment = strtok_r(NULL, ";", &save_ptr);
    }
}

static void *stdin_reader_main(void *argument) {
    (void)argument;
    char *line = NULL;
    size_t capacity = 0;
    ssize_t bytes_read;
    while (!g_reader_stop && (bytes_read = getline(&line, &capacity, stdin)) > 0) {
        while (bytes_read > 0 && (line[bytes_read - 1] == '\n' || line[bytes_read - 1] == '\r'))
            line[--bytes_read] = '\0';
        if (bytes_read == 0) continue;
        enqueue_command_line(line, -1, 0);
    }
    free(line);
    return NULL;
}

static int ensure_state_directory(char directory[PATH_MAX], int create) {
    const char *base = getenv("XDG_STATE_HOME");
    int fallback = !base || *base != '/';
    if (fallback) base = getenv("HOME");
    if (!base || *base != '/') return 0;
    int length = snprintf(directory, PATH_MAX, "%s%s/fastc", base, fallback ? "/.local/state" : "");
    if (length < 0 || length >= PATH_MAX) return 0;
    if (create) {
        for (char *cursor = directory + 1;; ++cursor) {
            if (*cursor && *cursor != '/') continue;
            char saved = *cursor;
            *cursor = '\0';
            if (mkdir(directory, 0700) != 0 && errno != EEXIST) return 0;
            *cursor = saved;
            if (!saved) break;
        }
    }
    struct stat entry_stat;
    return lstat(directory, &entry_stat) == 0 && S_ISDIR(entry_stat.st_mode) &&
           entry_stat.st_uid == geteuid();
}

static void *ctl_socket_main(void *argument) {
    (void)argument;
    while (!g_reader_stop && g_ctl_listen_fd >= 0) {
        struct pollfd poll_item = { .fd = g_ctl_listen_fd, .events = POLLIN };
        int ready = poll(&poll_item, 1, 200);
        if (ready <= 0) continue;
        int client_fd = accept4(g_ctl_listen_fd, NULL, NULL, SOCK_CLOEXEC);
        if (client_fd < 0) continue;

        FILE *stream = fdopen(dup(client_fd), "r");
        if (stream) {
            char *line = NULL;
            size_t capacity = 0;
            ssize_t bytes_read;
            while (!g_reader_stop && (bytes_read = getline(&line, &capacity, stream)) > 0) {
                while (bytes_read > 0 && (line[bytes_read - 1] == '\n' || line[bytes_read - 1] == '\r'))
                    line[--bytes_read] = '\0';
                if (bytes_read == 0) continue;
                enqueue_command_line(line, client_fd, 1);
            }
            free(line);
            fclose(stream);
        }
        close(client_fd);
    }
    return NULL;
}

static void ctl_socket_start(void) {
    if (g_rt.headless || g_ctl_listen_fd >= 0) return;
    char state_dir[PATH_MAX];
    if (!ensure_state_directory(state_dir, 1)) return;

    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    int path_len = snprintf(g_ctl_socket_path, sizeof(g_ctl_socket_path),
                            "%s/ctl-%ld.sock", state_dir, (long)getpid());
    int link_len = snprintf(g_ctl_latest_link, sizeof(g_ctl_latest_link),
                            "%s/ctl.sock", state_dir);
    if (path_len < 0 || (size_t)path_len >= sizeof(address.sun_path) ||
        link_len < 0 || link_len >= PATH_MAX) {
        g_ctl_socket_path[0] = '\0';
        g_ctl_latest_link[0] = '\0';
        return;
    }

    int listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listen_fd < 0) return;
    unlink(g_ctl_socket_path);
    memcpy(address.sun_path, g_ctl_socket_path, (size_t)path_len + 1);
    if (bind(listen_fd, (struct sockaddr *)&address, sizeof(address)) != 0 ||
        chmod(g_ctl_socket_path, 0600) != 0 ||
        listen(listen_fd, 8) != 0) {
        close(listen_fd);
        unlink(g_ctl_socket_path);
        g_ctl_socket_path[0] = '\0';
        return;
    }

    char temp_link[PATH_MAX];
    if (snprintf(temp_link, sizeof(temp_link), "%s/.ctl-%ld.tmp", state_dir, (long)getpid()) < PATH_MAX) {
        unlink(temp_link);
        if (symlink(g_ctl_socket_path, temp_link) == 0) {
            if (rename(temp_link, g_ctl_latest_link) != 0) unlink(temp_link);
        }
    }

    g_ctl_listen_fd = listen_fd;
    if (pthread_create(&g_ctl_thread, NULL, ctl_socket_main, NULL) == 0) {
        g_ctl_started = 1;
    } else {
        close(g_ctl_listen_fd);
        g_ctl_listen_fd = -1;
        unlink(g_ctl_socket_path);
        g_ctl_socket_path[0] = '\0';
    }
}

int mcp_stdio_init(int direct) {
    (void)direct;
    if (g_wake_pipe[0] < 0) {
        if (pipe2(g_wake_pipe, O_CLOEXEC | O_NONBLOCK) < 0) {
            g_wake_pipe[0] = g_wake_pipe[1] = -1;
        }
    }
    g_direct_ready = 1;
    g_reader_stop = 0;
    if (pthread_create(&g_reader_thread, NULL, stdin_reader_main, NULL) == 0) {
        pthread_detach(g_reader_thread);
        g_reader_started = 1;
    }
    ctl_socket_start();
    return 0;
}

int mcp_stdio_fd(void) { return g_wake_pipe[0]; }

void mcp_stdio_poll(FrameInput *in_template, InputPrev prev) {
    (void)in_template; (void)prev;
    if (!g_direct_ready) return;
    if (g_wake_pipe[0] >= 0) {
        char drain[64];
        while (read(g_wake_pipe[0], drain, sizeof(drain)) > 0) {}
    }
    for (;;) {
        QueuedCommand item = {0};
        int remaining = 0;
        pthread_mutex_lock(&g_queue_mutex);
        if (g_queue_count > 0) {
            item = g_queue[g_queue_head];
            memset(&g_queue[g_queue_head], 0, sizeof(item));
            g_queue_head = (g_queue_head + 1) % STDIO_QUEUE_MAX;
            g_queue_count--;
            remaining = g_queue_count;
        }
        pthread_mutex_unlock(&g_queue_mutex);
        if (!item.line) break;

        char *reply_buffer = NULL;
        size_t reply_length = 0;
        FILE *mem_stream = open_memstream(&reply_buffer, &reply_length);
        if (mem_stream) {
            FrameInput *in = &g_rt.step_in_scratch;
            InputPrev previous = g_rt.has_prev_input ? (InputPrev)&g_rt.prev_input : NULL;
            char *copy = strdup(item.line);
            if (copy) {
                cmd_execute_packet(copy, strlen(copy), in, previous, mem_stream);
                free(copy);
            }
            host_publish_status_snapshot();
            fclose(mem_stream);
            int need_end = !(reply_length >= 4 && memcmp(reply_buffer + reply_length - 4, "END\n", 4) == 0);
            write_reply(item.reply_fd, reply_buffer, reply_length, need_end);
            free(reply_buffer);
        }
        free(item.line);
        if (item.completed_flag) {
            pthread_mutex_lock(&g_queue_mutex);
            *item.completed_flag = 1;
            pthread_cond_broadcast(&g_queue_done_condition);
            pthread_mutex_unlock(&g_queue_mutex);
        }
        if (remaining > 0) wake_frame_loop();
        break;
    }
}

void mcp_stdio_shutdown(void) {
    g_direct_ready = 0;
    pthread_mutex_lock(&g_queue_mutex);
    g_reader_stop = 1;
    pthread_cond_broadcast(&g_queue_done_condition);
    pthread_mutex_unlock(&g_queue_mutex);

    if (g_ctl_listen_fd >= 0) {
        shutdown(g_ctl_listen_fd, SHUT_RDWR);
        close(g_ctl_listen_fd);
        g_ctl_listen_fd = -1;
    }
    if (g_ctl_started) {
        pthread_join(g_ctl_thread, NULL);
        g_ctl_started = 0;
    }
    if (g_ctl_socket_path[0]) {
        char link_target[PATH_MAX];
        ssize_t n = readlink(g_ctl_latest_link, link_target, sizeof(link_target) - 1);
        if (n > 0) {
            link_target[n] = '\0';
            if (strcmp(link_target, g_ctl_socket_path) == 0) unlink(g_ctl_latest_link);
        }
        unlink(g_ctl_socket_path);
        g_ctl_socket_path[0] = '\0';
    }
    if (g_wake_pipe[0] >= 0) { close(g_wake_pipe[0]); g_wake_pipe[0] = -1; }
    if (g_wake_pipe[1] >= 0) { close(g_wake_pipe[1]); g_wake_pipe[1] = -1; }
}

/* Client subcommand: `fastc ctl [--pid <pid>] [command...]` */
int fastc_ctl_client_main(int argc, char **argv) {
    char state_dir[PATH_MAX];
    if (!ensure_state_directory(state_dir, 0)) {
        fprintf(stderr, "ERR no_fastc_state_dir\n");
        return 1;
    }

    const char *pid_arg = NULL;
    int first_command = 2;
    if (argc >= 4 && strcmp(argv[2], "--pid") == 0) {
        pid_arg = argv[3];
        first_command = 4;
    }

    char socket_path[PATH_MAX];
    int path_len = pid_arg
                   ? snprintf(socket_path, sizeof(socket_path), "%s/ctl-%s.sock", state_dir, pid_arg)
                   : snprintf(socket_path, sizeof(socket_path), "%s/ctl.sock", state_dir);
    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    if (path_len < 0 || (size_t)path_len >= sizeof(address.sun_path)) {
        fprintf(stderr, "ERR ctl_socket_path_too_long\n");
        return 1;
    }

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        fprintf(stderr, "ERR ctl_socket_failed\n");
        return 1;
    }
    memcpy(address.sun_path, socket_path, (size_t)path_len + 1);
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        fprintf(stderr, "ERR no_live_instance path=%s (%s)\n", socket_path, strerror(errno));
        close(fd);
        return 1;
    }

    if (first_command < argc) {
        for (int index = first_command; index < argc; ++index) {
            write_all_fd(fd, argv[index], strlen(argv[index]));
            write_all_fd(fd, "\n", 1);
        }
    } else {
        char buffer[4096];
        size_t count;
        while ((count = fread(buffer, 1, sizeof(buffer), stdin)) > 0) {
            write_all_fd(fd, buffer, count);
        }
    }
    shutdown(fd, SHUT_WR);

    char reply[4096];
    for (;;) {
        ssize_t count = read(fd, reply, sizeof(reply));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        fwrite(reply, 1, (size_t)count, stdout);
    }
    fflush(stdout);
    close(fd);
    return 0;
}
