/*
 * host/prof.c — Spall v3 binary profiler for FastC Host & Guest.
 *
 * - Zero-lock per-thread 256 KiB SpallBuffer.
 * - Monotonic nanosecond timestamps (CLOCK_MONOTONIC, timestamp_unit = 1.0).
 * - Host creates/truncates ~/.local/state/fastc/last_run.spall (or FASTC_PROF_PATH)
 *   and writes the SpallHeader; split-mode Guest attaches with O_APPEND so both
 *   processes share one unified flamegraph timeline.
 * - Mutex is only acquired on 256 KiB buffer flush or shutdown.
 */
#define _GNU_SOURCE
#include "fastc_prof.h"
#include "spall.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define FASTC_PROF_BUF_BYTES (256 * 1024)

static SpallProfile    g_spall;
static int             g_fd = -1;
static atomic_bool     g_enabled;
static uint32_t        g_pid;
static char            g_path[512];
static pthread_mutex_t g_flush_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_key_t   g_key;
static int             g_key_ready;

static __thread SpallBuffer *t_slot;
static __thread const char  *t_zone_stack[32];
static __thread int          t_zone_depth = 0;

static uint32_t prof_get_tid(void) {
#ifdef SYS_gettid
    return (uint32_t)syscall(SYS_gettid);
#else
    return (uint32_t)(uintptr_t)pthread_self();
#endif
}

static uint64_t prof_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static SPALL_NOINSTRUMENT bool prof_spall_write(SpallProfile *self, const void *data, size_t length) {
    (void)self;
    pthread_mutex_lock(&g_flush_mu);
    if (g_fd < 0) {
        pthread_mutex_unlock(&g_flush_mu);
        return false;
    }
    const uint8_t *p = (const uint8_t *)data;
    size_t rem = length;
    while (rem > 0) {
        ssize_t n = write(g_fd, p, rem);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            pthread_mutex_unlock(&g_flush_mu);
            return false;
        }
        p += n;
        rem -= (size_t)n;
    }
    pthread_mutex_unlock(&g_flush_mu);
    return true;
}

static SPALL_NOINSTRUMENT bool prof_spall_flush(SpallProfile *self) {
    (void)self;
    return true;
}

static SPALL_NOINSTRUMENT void prof_spall_close(SpallProfile *self) {
    (void)self;
    pthread_mutex_lock(&g_flush_mu);
    if (g_fd >= 0) {
        close(g_fd);
        g_fd = -1;
    }
    pthread_mutex_unlock(&g_flush_mu);
}

static void mkdir_p_parent(const char *path) {
    char tmp[512];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(tmp)) return;
    memcpy(tmp, path, n + 1);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
}

static void prof_release(void *slot) {
    SpallBuffer *s = (SpallBuffer *)slot;
    t_slot = NULL;
    if (s->head > sizeof(SpallBufferHeader)) spall_buffer_quit(&g_spall, s);
    free(s);
}

static SpallBuffer *prof_get_slot(void) {
    if (!g_enabled) return NULL;
    if (t_slot) return t_slot;

    SpallBuffer *s = (SpallBuffer *)calloc(1, sizeof(*s) + FASTC_PROF_BUF_BYTES);
    if (!s) return NULL;
    s->data = s + 1;
    s->length = FASTC_PROF_BUF_BYTES;
    s->pid = g_pid;
    s->tid = prof_get_tid();
    if (!spall_buffer_init(&g_spall, s) || pthread_setspecific(g_key, s) != 0) {
        free(s);
        return NULL;
    }
    t_slot = s;
    return s;
}

static int prof_ensure_key(void) {
    if (!g_key_ready) {
        if (pthread_key_create(&g_key, prof_release) != 0) return 0;
        g_key_ready = 1;
    }
    return 1;
}

int fastc_prof_init(const char *path) {
    if (g_enabled) return 1;
    if (!prof_ensure_key()) return 0;

    if (path && path[0]) {
        snprintf(g_path, sizeof(g_path), "%s", path);
    } else {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            snprintf(g_path, sizeof(g_path), "%s/.local/state/fastc/last_run.spall", home);
            char prev[512];
            snprintf(prev, sizeof(prev), "%s/.local/state/fastc/prev_run.spall", home);
            mkdir_p_parent(g_path);
            rename(g_path, prev);
        } else {
            snprintf(g_path, sizeof(g_path), "/tmp/fastc_last_run.spall");
        }
    }
    mkdir_p_parent(g_path);

    g_fd = open(g_path, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC, 0644);
    if (g_fd < 0) return 0;

    g_pid = (uint32_t)getpid();
    if (!spall_init_callbacks(1.0, prof_spall_write, prof_spall_flush, prof_spall_close, NULL, &g_spall)) {
        close(g_fd);
        g_fd = -1;
        return 0;
    }
    g_enabled = 1;

    SpallBuffer *s = prof_get_slot();
    if (s) {
        const char *pname = "fastc_host";
        spall_buffer_name_process(&g_spall, s, pname, (int32_t)strlen(pname));
        const char *tname = "Host";
        spall_buffer_name_thread(&g_spall, s, tname, (int32_t)strlen(tname));
    }
    return 1;
}

int fastc_prof_attach(const char *path, const char *proc_name, const char *thread_name) {
    if (g_enabled) return 1;
    if (!path || !path[0]) return 0;
    if (!prof_ensure_key()) return 0;

    snprintf(g_path, sizeof(g_path), "%s", path);
    g_fd = open(g_path, O_WRONLY | O_APPEND | O_CLOEXEC, 0644);
    if (g_fd < 0) return 0;

    g_pid = (uint32_t)getpid();
    memset(&g_spall, 0, sizeof(g_spall));
    g_spall.timestamp_unit = 1.0;
    g_spall.write = prof_spall_write;
    g_spall.flush = prof_spall_flush;
    g_spall.close = prof_spall_close;
    g_enabled = 1;

    SpallBuffer *s = prof_get_slot();
    if (s) {
        const char *pname = (proc_name && proc_name[0]) ? proc_name : "fastc_guest";
        const char *tname = (thread_name && thread_name[0]) ? thread_name : "Guest";
        spall_buffer_name_process(&g_spall, s, pname, (int32_t)strlen(pname));
        spall_buffer_name_thread(&g_spall, s, tname, (int32_t)strlen(tname));
    }
    return 1;
}

void fastc_prof_thread_name(const char *name) {
    if (!name) return;
    SpallBuffer *s = prof_get_slot();
    if (!s) return;
    if (s->head + sizeof(SpallNameContainerEventMax) > s->length &&
        !spall_buffer_flush(&g_spall, s)) return;
    spall_buffer_name_thread(&g_spall, s, name, (int32_t)strlen(name));
}

void fastc_prof_begin(const char *name) {
    if (t_zone_depth < 32) t_zone_stack[t_zone_depth++] = name;
    if (!name || !g_enabled) return;
    SpallBuffer *s = prof_get_slot();
    if (!s) return;
    spall_buffer_begin(&g_spall, s, name, (int32_t)strlen(name), prof_now_ns());
}

void fastc_prof_begin_args(const char *name, const char *args) {
    if (t_zone_depth < 32) t_zone_stack[t_zone_depth++] = name;
    if (!name || !g_enabled) return;
    SpallBuffer *s = prof_get_slot();
    if (!s) return;
    if (!args) args = "";
    spall_buffer_begin_args(&g_spall, s, name, (int32_t)strlen(name),
                            args, (int32_t)strlen(args), prof_now_ns());
}

void fastc_prof_end(void) {
    if (t_zone_depth > 0) t_zone_depth--;
    if (!g_enabled) return;
    SpallBuffer *s = t_slot;
    if (!s) return;
    spall_buffer_end(&g_spall, s, prof_now_ns());
}

void fastc_prof_emergency_flush(void) {
    if (!g_enabled || g_fd < 0) return;
    SpallBuffer *s = t_slot;
    if (!s || s->head <= sizeof(SpallBufferHeader)) return;
    SpallBufferHeader hdr;
    hdr.size     = (uint32_t)(s->head - sizeof(SpallBufferHeader));
    hdr.pid      = s->pid;
    hdr.tid      = s->tid;
    hdr.first_ts = s->first_ts;
    memcpy(s->data, &hdr, sizeof(hdr));
    ssize_t unused = write(g_fd, s->data, s->head);
    (void)unused;
    s->head = sizeof(SpallBufferHeader);
}

void fastc_prof_flush(void) {
    if (!g_enabled) return;
    SpallBuffer *s = t_slot;
    if (!s || s->head <= sizeof(SpallBufferHeader)) return;
    spall_buffer_flush(&g_spall, s);
}

void fastc_prof_shutdown(void) {
    if (!g_enabled) return;
    g_enabled = 0;

    if (t_slot) {
        pthread_setspecific(g_key, NULL);
        prof_release(t_slot);
    }
    t_zone_depth = 0;
    prof_spall_close(&g_spall);
}

const char *fastc_prof_path(void) {
    return g_path;
}

int fastc_prof_enabled(void) {
    return g_enabled ? 1 : 0;
}

/* Public app-facing short aliases (bound into TCC guest modules). */
void prof_begin(const char *name) { fastc_prof_begin(name); }
void prof_end(void)               { fastc_prof_end(); }
