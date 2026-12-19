/*
 * host/prof.c — Spall v3 binary profiler for FastC Host & Guest.
 *
 * - Zero-lock per-thread 256 KiB SpallBuffer.
 * - Monotonic nanosecond timestamps (os_now_ns(), timestamp_unit = 1.0).
 * - Host creates/truncates <state_dir>/fastc/last_run.spall (or FASTC_PROF_PATH)
 *   and writes the SpallHeader; split-mode Guest attaches with append so both
 *   processes share one unified flamegraph timeline.
 * - Mutex is only acquired on 256 KiB buffer flush or shutdown.
 */
#include "fastc_prof.h"
#include "os.h"
#include "prof_wire.h"

#include <stdatomic.h>

#define FASTC_PROF_BUF_BYTES (256 * 1024)

static SpallProfile g_spall;
static i32          g_fd = -1;
static atomic_bool  g_enabled;
static u32          g_pid;
static char         g_path[512];
static OsMutex     *g_flush_mu;
static OsTlsKey    *g_key;

static __thread SpallBuffer *t_slot;
static __thread const char  *t_zone_stack[32];
static __thread int          t_zone_depth = 0;

static SPALL_NOINSTRUMENT bool prof_spall_write(SpallProfile *self, const void *data, usize length) {
    (void)self;
    os_mutex_lock(g_flush_mu);
    if (g_fd < 0) {
        os_mutex_unlock(g_flush_mu);
        return false;
    }
    b32 ok = os_file_write_handle(g_fd, data, length);
    os_mutex_unlock(g_flush_mu);
    return ok ? true : false;
}

static SPALL_NOINSTRUMENT bool prof_spall_flush(SpallProfile *self) {
    (void)self;
    return true;
}

static SPALL_NOINSTRUMENT void prof_spall_close(SpallProfile *self) {
    (void)self;
    os_mutex_lock(g_flush_mu);
    if (g_fd >= 0) {
        os_file_close_handle(g_fd);
        g_fd = -1;
    }
    os_mutex_unlock(g_flush_mu);
}

static void prof_release(void *slot) {
    SpallBuffer *s = (SpallBuffer *)slot;
    t_slot = NULL;
    if (s->head > sizeof(SpallBufferHeader)) spall_buffer_quit(&g_spall, s);
    os_mem_free(s);
}

static SpallBuffer *prof_get_slot(void) {
    if (!g_enabled) return NULL;
    if (t_slot) return t_slot;

    SpallBuffer *s = (SpallBuffer *)os_mem_calloc(1, sizeof(*s) + FASTC_PROF_BUF_BYTES);
    if (!s) return NULL;
    s->data = s + 1;
    s->length = FASTC_PROF_BUF_BYTES;
    s->pid = g_pid;
    s->tid = (u32)os_tid();
    if (!spall_buffer_init(&g_spall, s) || !os_tls_set(g_key, s)) {
        os_mem_free(s);
        return NULL;
    }
    t_slot = s;
    return s;
}

static int prof_ensure_sync(void) {
    if (!g_flush_mu) {
        g_flush_mu = os_mutex_create();
        if (!g_flush_mu) return 0;
    }
    if (!g_key) {
        g_key = os_tls_create(prof_release);
        if (!g_key) return 0;
    }
    return 1;
}

int fastc_prof_init(const char *path) {
    if (g_enabled) return 1;
    if (!prof_ensure_sync()) return 0;

    if (path && path[0]) {
        s8_copy_z(s8_from_cstr(path), g_path, sizeof(g_path));
    } else {
        char state_dir[OS_PATH_MAX];
        if (os_state_dir(state_dir, sizeof(state_dir))) {
            cstr_fmt(g_path, sizeof(g_path), "%s/fastc/last_run.spall", state_dir);
            char prev[512];
            cstr_fmt(prev, sizeof(prev), "%s/fastc/prev_run.spall", state_dir);
            os_dir_ensure_parent(g_path);
            os_file_rename(g_path, prev);
        } else {
            char env_spall[OS_PATH_MAX];
            if (os_env_get("FASTC_SPALL_PATH", env_spall, sizeof(env_spall)) && env_spall[0]) {
                s8_copy_z(s8_from_cstr(env_spall), g_path, sizeof(g_path));
            } else {
                char raw[64], tag[64];
                if (!os_env_get("USER", raw, sizeof(raw)) && !os_env_get("LOGNAME", raw, sizeof(raw))) {
                    cstr_fmt(tag, sizeof(tag), "pid%llu", (u64)os_pid());
                } else {
                    usize w = 0;
                    for (usize i = 0; raw[i] && w + 1 < sizeof(tag); i++) {
                        u8 c = (u8)raw[i];
                        tag[w++] = (ascii_is_alnum(c) || c == '_' || c == '-') ? (char)c : '_';
                    }
                    tag[w] = '\0';
                    if (!tag[0]) cstr_fmt(tag, sizeof(tag), "pid%llu", (u64)os_pid());
                }
                cstr_fmt(g_path, sizeof(g_path), "/tmp/fastc-%s-last_run.spall", tag);
            }
        }
    }
    os_dir_ensure_parent(g_path);

    g_fd = os_file_open_append(g_path, 1);
    if (g_fd < 0) return 0;

    g_pid = (u32)os_pid();
    if (!spall_init_callbacks(1.0, prof_spall_write, prof_spall_flush, prof_spall_close, NULL, &g_spall)) {
        os_file_close_handle(g_fd);
        g_fd = -1;
        return 0;
    }
    g_enabled = 1;

    SpallBuffer *s = prof_get_slot();
    if (s) {
        const char *pname = "fastc_host";
        spall_buffer_name_process(&g_spall, s, pname, (i32)cstr_len(pname));
        const char *tname = "Host";
        spall_buffer_name_thread(&g_spall, s, tname, (i32)cstr_len(tname));
    }
    return 1;
}

int fastc_prof_attach(const char *path, const char *proc_name, const char *thread_name) {
    if (g_enabled) return 1;
    if (!path || !path[0]) return 0;
    if (!prof_ensure_sync()) return 0;

    s8_copy_z(s8_from_cstr(path), g_path, sizeof(g_path));
    g_fd = os_file_open_append(g_path, 0);
    if (g_fd < 0) return 0;

    g_pid = (u32)os_pid();
    MemoryZero(&g_spall, sizeof(g_spall));
    g_spall.timestamp_unit = 1.0;
    g_spall.write = prof_spall_write;
    g_spall.flush = prof_spall_flush;
    g_spall.close = prof_spall_close;
    g_enabled = 1;

    SpallBuffer *s = prof_get_slot();
    if (s) {
        const char *pname = (proc_name && proc_name[0]) ? proc_name : "fastc_guest";
        const char *tname = (thread_name && thread_name[0]) ? thread_name : "Guest";
        spall_buffer_name_process(&g_spall, s, pname, (i32)cstr_len(pname));
        spall_buffer_name_thread(&g_spall, s, tname, (i32)cstr_len(tname));
    }
    return 1;
}

void fastc_prof_thread_name(const char *name) {
    if (!name) return;
    SpallBuffer *s = prof_get_slot();
    if (!s) return;
    if (s->head + sizeof(SpallNameContainerEventMax) > s->length &&
        !spall_buffer_flush(&g_spall, s)) return;
    spall_buffer_name_thread(&g_spall, s, name, (i32)cstr_len(name));
}

void fastc_prof_begin(const char *name) {
    if (t_zone_depth < 32) t_zone_stack[t_zone_depth++] = name;
    if (!name || !g_enabled) return;
    SpallBuffer *s = prof_get_slot();
    if (!s) return;
    spall_buffer_begin(&g_spall, s, name, (i32)cstr_len(name), os_now_ns());
}

void fastc_prof_begin_args(const char *name, const char *args) {
    if (t_zone_depth < 32) t_zone_stack[t_zone_depth++] = name;
    if (!name || !g_enabled) return;
    SpallBuffer *s = prof_get_slot();
    if (!s) return;
    if (!args) args = "";
    spall_buffer_begin_args(&g_spall, s, name, (i32)cstr_len(name),
                            args, (i32)cstr_len(args), os_now_ns());
}

void fastc_prof_end(void) {
    if (t_zone_depth > 0) t_zone_depth--;
    if (!g_enabled) return;
    SpallBuffer *s = t_slot;
    if (!s) return;
    spall_buffer_end(&g_spall, s, os_now_ns());
}

void fastc_prof_emergency_flush(void) {
    if (!g_enabled || g_fd < 0) return;
    SpallBuffer *s = t_slot;
    if (!s || s->head <= sizeof(SpallBufferHeader)) return;
    SpallBufferHeader hdr;
    hdr.size     = (u32)(s->head - sizeof(SpallBufferHeader));
    hdr.pid      = s->pid;
    hdr.tid      = s->tid;
    hdr.first_ts = s->first_ts;
    MemoryCopy(s->data, &hdr, sizeof(hdr));
    (void)os_file_write_handle(g_fd, s->data, s->head);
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
        os_tls_set(g_key, NULL);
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
