#ifndef FASTC_OS_H
#define FASTC_OS_H

#include "base.h"

/*
 * FastC OS Platform Layer (Ryan Fleury / Chris Wellons boundary).
 *
 * Rules:
 * - Zero POSIX or Win32 headers/types leak out of this header.
 * - All paths and environment strings are UTF-8 (os_win32.c converts UTF-8 <-> UTF-16
 *   strictly at the Win32 boundary).
 * - All implementations live in host/os_linux.c (and future host/os_win32.c).
 */

enum {
    OS_PATH_MAX = 4096,
};

typedef struct {
    b32 exists;
    b32 is_dir;
    b32 is_file;
    b32 is_symlink;
    b32 is_executable;
    b32 owned_by_user;
    u64 size;
    u64 dev;
    u64 ino;
    i64 mtime_sec;
    i64 mtime_nsec;
    i64 ctime_sec; /* creation/birth time when available, else mtime_sec */
} OsStat;

typedef struct {
    i64 sec;
    i64 nsec;
} OsFileStamp;

internal inline b32 os_file_stamp_eq(OsFileStamp a, OsFileStamp b) {
    return a.sec == b.sec && a.nsec == b.nsec;
}

typedef struct OsDir         OsDir;
typedef struct OsDirWatch    OsDirWatch;
typedef struct OsMutex       OsMutex;
typedef struct OsCond        OsCond;
typedef struct OsBarrier     OsBarrier;
typedef struct OsThread      OsThread;
typedef struct OsTlsKey      OsTlsKey;
typedef struct OsSubprocess  OsSubprocess;
typedef struct OsWake        OsWake;
typedef struct OsLocalServer OsLocalServer;
typedef struct OsLocalConn   OsLocalConn;

/* --- Virtual Memory & Heap (Linux: mmap/malloc | Win32: VirtualAlloc/HeapAlloc) --- */
enum {
    OS_VM_PROT_NONE = 0,
    OS_VM_PROT_READ = 1,
    OS_VM_PROT_RW   = 2,
};

void *os_vm_reserve(usize size);
b32   os_vm_commit(void *ptr, usize size);
void *os_vm_alloc_guarded(usize usable_bytes, usize *out_aligned_bytes, usize *out_total_bytes);
void  os_vm_protect(void *ptr, usize size, i32 prot);
void  os_vm_release(void *ptr, usize size);

void *os_mem_alloc(usize size);
void *os_mem_calloc(usize count, usize elem_size);
void *os_mem_realloc(void *ptr, usize size);
void  os_mem_free(void *ptr);

internal inline char *os_strdup(const char *s) {
    if (!s) return NULL;
    usize n = cstr_len(s) + 1;
    char *copy = (char *)os_mem_alloc(n);
    if (copy) MemoryCopy(copy, s, n);
    return copy;
}

/* --- Console, Streams & Fatal Exit --- */
isize os_stdin_read(void *dst, usize cap);
void  os_stdout_write(const char *data, usize len);
void  os_stderr_write(const char *data, usize len);
void  os_stdout_fmt(const char *fmt, ...) FASTC_PRINTF(1, 2);
void  os_stderr_fmt(const char *fmt, ...) FASTC_PRINTF(1, 2);
void  os_abort(void);

internal inline void os_fault(const char *file, i32 line, const char *msg) {
    os_stderr_fmt("FastC FAULT %s:%d: %s\n", file ? file : "?", line, msg ? msg : "invariant failed");
    os_abort();
}
#define OS_ASSERT(cond, msg) do { if (!(cond)) os_fault(__FILE__, __LINE__, (msg)); } while (0)

b32   os_file_write_handle(i32 handle, const void *data, usize len);

enum {
    OUTBUF_MAX_CAP = 64u * 1024u * 1024u,
};

/* Growable zero-libc byte output stream (memory buffer or direct stdout/stderr fd). */
typedef struct {
    char *data;
    usize len;
    usize cap;
    i32   fd;  /* -1 = heap buffer, 1 = stdout, 2 = stderr */
    b32   oom;
} OutBuf;

internal inline void out_init(OutBuf *o, usize initial_cap) {
    o->data = NULL;
    o->len = 0;
    o->cap = 0;
    o->fd = -1;
    o->oom = 0;
    if (initial_cap > 0) {
        if (initial_cap > (usize)OUTBUF_MAX_CAP) {
            o->oom = 1;
            return;
        }
        o->data = (char *)os_mem_alloc(initial_cap);
        if (o->data) {
            o->cap = initial_cap;
            o->data[0] = '\0';
        } else {
            o->oom = 1;
        }
    }
}

internal inline void out_init_fd(OutBuf *o, i32 fd) {
    o->data = NULL;
    o->len = 0;
    o->cap = 0;
    o->fd = fd;
    o->oom = 0;
}

internal inline void out_free(OutBuf *o) {
    if (!o) return;
    if (o->data) os_mem_free(o->data);
    o->data = NULL;
    o->len = 0;
    o->cap = 0;
    o->oom = 0;
}

internal inline void out_bytes(OutBuf *o, const void *src, usize n) {
    if (!o || !src || n == 0 || o->oom) return;
    if (o->fd == 1) {
        os_stdout_write((const char *)src, n);
        return;
    }
    if (o->fd == 2) {
        os_stderr_write((const char *)src, n);
        return;
    }
    if (o->fd >= 0) {
        os_file_write_handle(o->fd, src, n);
        return;
    }
    if (n >= (usize)OUTBUF_MAX_CAP || o->len >= (usize)OUTBUF_MAX_CAP - n) {
        o->oom = 1;
        return;
    }
    usize need = o->len + n + 1;
    if (need > o->cap) {
        usize next = o->cap ? o->cap : 1024;
        for (u32 step = 0; step < 64 && next < need; step++) {
            if (next >= (usize)OUTBUF_MAX_CAP / 2) {
                next = (usize)OUTBUF_MAX_CAP;
                break;
            }
            next *= 2;
        }
        if (next < need) {
            o->oom = 1;
            return;
        }
        char *grown = (char *)os_mem_realloc(o->data, next);
        if (!grown) {
            o->oom = 1;
            return;
        }
        o->data = grown;
        o->cap = next;
    }
    MemoryCopy(o->data + o->len, src, n);
    o->len += n;
    o->data[o->len] = '\0';
}

internal inline void out_cstr(OutBuf *o, const char *s) {
    if (!o || o->oom) return;
    if (s && s[0]) out_bytes(o, s, cstr_len(s));
}

internal inline void out_char(OutBuf *o, char c) {
    out_bytes(o, &c, 1);
}

internal inline void out_flush(OutBuf *o) {
    (void)o; /* Direct OS writes and in-memory buffers need no stdio flush. */
}

internal inline void out_fmt(OutBuf *o, const char *fmt, ...) FASTC_PRINTF(2, 3);
internal inline void out_fmt(OutBuf *o, const char *fmt, ...) {
    if (!o || !fmt || o->oom) return;
    char stack_buf[4096];
    va_list ap;
    va_start(ap, fmt);
    usize need = cstr_vfmt(stack_buf, sizeof(stack_buf), fmt, ap);
    va_end(ap);
    if (need < sizeof(stack_buf)) {
        out_bytes(o, stack_buf, need);
        return;
    }
    if (need >= (usize)OUTBUF_MAX_CAP) {
        o->oom = 1;
        return;
    }
    char *heap_buf = (char *)os_mem_alloc(need + 1);
    if (!heap_buf) {
        o->oom = 1;
        return;
    }
    va_start(ap, fmt);
    cstr_vfmt(heap_buf, need + 1, fmt, ap);
    va_end(ap);
    out_bytes(o, heap_buf, need);
    os_mem_free(heap_buf);
}

/* --- Dynamic Libraries & Sealed Module Artifacts --- */
void *os_lib_sym(void *handle, const char *name);
void  os_lib_close(void *handle);
b32   os_symbol_from_addr(const void *addr, char *name_out, usize name_cap, u64 *out_offset);
i32   os_memfile_create(const char *name);
b32   os_memfile_path(i32 fd, char *out, usize cap);
b32   os_memfile_seal(i32 fd);
b32   os_memfile_is_sealed(i32 fd);
void *os_lib_open_fd(i32 fd, char *err, usize cap);
b32   os_lib_bounds(void *handle, uptr *out_load, uptr *out_lo, uptr *out_hi);
b32   os_fd_send(i32 sock_fd, i32 fd_to_send, u8 marker);
i32   os_fd_recv(i32 sock_fd, u8 expected_marker);
b32   os_exec_addr2line_fd(i32 mod_fd, const u64 *offsets, i32 count,
                           u8 **out_buf, usize *out_len);

/* --- Process Control & Event Waiting --- */
b32   os_exe_path(char *out, usize cap);
b32   os_chdir(const char *path);
void  os_exit_immediate(i32 code);
void  os_exec_replace(const char *exe_path, char *const *argv);
void  os_install_quit_signals(volatile i32 *running_flag);
void  os_poll_fds(const i32 *fds, i32 count, i32 timeout_ms);

/* --- Clocks & Process Info (Linux: clock_gettime/sysconf | Win32: QPC/GetSystemInfo) --- */
u64   os_now_ns(void);
i64   os_now_ms(void);
i64   os_wall_unix_sec(void);
void  os_sleep_ms(u32 ms);
void  os_sleep_us(u32 us);
i32   os_cpu_count(void);
u64   os_pid(void);
u64   os_tid(void);
u64   os_random_u64(void);
b32   os_random_bytes(u8 *dst, usize len);
void  os_atexit(void (*fn)(void));

/* --- Environment & Standard User Dirs (UTF-8) --- */
b32   os_env_get(const char *name, char *out, usize cap);
b32   os_env_set(const char *name, const char *value);
void  os_env_unset(const char *name);
b32   os_config_dir(char *out, usize cap); /* Linux: $XDG_CONFIG_HOME or ~/.config | Win32: %APPDATA% */
b32   os_state_dir(char *out, usize cap);  /* Linux: $XDG_STATE_HOME or ~/.local/state | Win32: %LOCALAPPDATA% */
b32   os_app_data_dir(const char *app_name, char *out, usize cap);
b32   os_music_dir(char *out, usize cap);
/* Detects OS UI display language as a lowercase primary BCP-47 tag (e.g. "en", "ja"). */
b32   os_default_lang(char *out, usize cap);

/* --- Filesystem & Directory Iteration (UTF-8) --- */
b32    os_cwd(char *out, usize cap);
b32    os_file_exists(const char *path);
b32    os_file_readable(const char *path);
b32    os_file_executable(const char *path);
b32    os_file_stamp(const char *path, OsFileStamp *out);
b32    os_file_set_time(const char *path, i64 mtime_sec, i64 mtime_nsec);
b32    os_path_realpath(const char *path, char *out, usize cap);
b32    os_dir_ensure(const char *dir_path);
b32    os_dir_ensure_parent(const char *file_path);
b32    os_stat(const char *path, OsStat *out);  /* Follows symlinks (stat) */
b32    os_lstat(const char *path, OsStat *out); /* Does not follow symlinks (lstat) */

/* Bounded read of a regular file (follows symlinks). Returns 1 on success. */
b32    os_file_read(const char *path, void *dst, usize cap, usize *out_len);
/* Read up to cap bytes of a regular file (even if larger), setting *out_truncated if more bytes remain. */
b32    os_file_read_prefix(const char *path, void *dst, usize cap, usize *out_len, b32 *out_truncated);
/* Allocates a NUL-terminated buffer with os_mem_alloc() (caller frees with os_mem_free). */
u8    *os_file_read_alloc(const char *path, usize max_bytes, usize *out_len);
/* Atomic write via sibling temp file + rename (Win32: MoveFileExW REPLACE_EXISTING). */
b32    os_file_write_atomic(const char *path, const void *data, usize len);
b32    os_file_write_atomic_parts(const char *path, const void *head, usize head_len,
                                  const void *body, usize body_len);
b32    os_file_write_all(const char *path, const void *data, usize len);
b32    os_file_remove(const char *path);
b32    os_file_remove_or_defer(const char *path);
b32    os_file_rename(const char *src_path, const char *dst_path);
b32    os_file_rename_noreplace(const char *src_path, const char *dst_path);
b32    os_file_mkdir(const char *path);
b32    os_symlink_read(const char *path, char *out, usize cap);
b32    os_symlink_create(const char *target, const char *link_path);
b32    os_file_hardlink(const char *existing_path, const char *new_path);
b32    os_file_make_executable(const char *path);
b32    os_file_read_range(const char *path, u64 offset, void *dst, usize len, usize *out_len);
b32    os_wait_pid_exit(u64 pid, u32 timeout_ms);

/* Low-level append handle (used by Spall profiler & emergency signal-safe flush). */
i32    os_file_open_append(const char *path, b32 create_truncate);
b32    os_file_write_handle(i32 handle, const void *data, usize len);
void   os_file_close_handle(i32 handle);

OsDir *os_dir_open(const char *path);
b32    os_dir_next(OsDir *dir, char *name_out, usize name_cap, b32 *out_is_dir);
/* Fast directory iteration with inline metadata (Win32: zero extra syscalls from WIN32_FIND_DATAW;
 * Linux: single dirfd-relative statx/fstatat). Skips "." and "..". */
b32    os_dir_next_stat(OsDir *dir, char *name_out, usize name_cap, OsStat *out_stat);
void   os_dir_close(OsDir *dir);

/* Recursive change notification for a directory tree.
 * open() starts watching `root` (on Windows one recursive handle; on Linux an
 * empty inotify instance). add() registers one directory; callers register
 * every directory in the scanned tree, bounded. poll() returns 1 when any
 * change occurred since the previous call, 0 otherwise. Open returns NULL
 * where recursive watching is unavailable so callers can poll snapshots. */
OsDirWatch *os_dir_watch_open(const char *root);
b32    os_dir_watch_add(OsDirWatch *watch, const char *dir_path);
i32    os_dir_watch_poll(OsDirWatch *watch);
void   os_dir_watch_close(OsDirWatch *watch);
b32    os_temp_dir_create(const char *name, char *out, usize cap);
b32    os_dir_remove_tree(const char *path);

/* --- Synchronization & Threads (Linux: pthreads | Win32: SRWLOCK/CONDITION_VARIABLE/CreateThread) --- */
OsMutex   *os_mutex_create(void);
void       os_mutex_destroy(OsMutex *m);
void       os_mutex_lock(OsMutex *m);
void       os_mutex_unlock(OsMutex *m);

OsCond    *os_cond_create(void);
void       os_cond_destroy(OsCond *c);
void       os_cond_wait(OsCond *c, OsMutex *m);
b32        os_cond_wait_ms(OsCond *c, OsMutex *m, u32 ms);
void       os_cond_signal(OsCond *c);
void       os_cond_broadcast(OsCond *c);

OsBarrier *os_barrier_create(u32 count);
void       os_barrier_destroy(OsBarrier *b);
void       os_barrier_wait(OsBarrier *b);

typedef void (*OsThreadFn)(void *arg);
OsThread  *os_thread_spawn(OsThreadFn fn, void *arg);
void       os_thread_join(OsThread *t);
b32        os_thread_spawn_detached(OsThreadFn fn, void *arg);

OsTlsKey  *os_tls_create(void (*destructor)(void *));
b32        os_tls_set(OsTlsKey *key, void *value);

/* --- Compressed Coalescing Async Worker ---
 * Replaces repeated background thread + mutex + condvar + generation-coalescing loops.
 * Requests overwrite any unstarted pending request; os_worker_wait() blocks until idle. */
typedef struct OsAsyncWorker OsAsyncWorker;
typedef void (*OsWorkerJobFn)(const void *request, void *user_ctx);

OsAsyncWorker *os_worker_create(const char *thread_name, usize request_size,
                                OsWorkerJobFn job_fn, void *user_ctx);
void           os_worker_destroy(OsAsyncWorker *w);
void           os_worker_submit(OsAsyncWorker *w, const void *request);
b32            os_worker_busy(OsAsyncWorker *w);
void           os_worker_wait(OsAsyncWorker *w);
b32            os_worker_wait_timeout(OsAsyncWorker *w, u32 timeout_ms);

/* --- Bounded Subprocess Execution (Linux: pipe2+fork+execvp+poll | Win32: CreateProcessW) ---
 * Captures stdout into an os_mem_alloc()'d NUL-terminated buffer up to max_bytes,
 * enforcing timeout_ms. Optional env_kv is NULL-terminated {"KEY=VAL", ..., NULL}.
 * Returns 1 if the child exited normally (check *out_exit_code). */
b32 os_exec_capture(const char *cwd, const char *const *argv,
                    const char *const *env_kv,
                    u32 timeout_ms, usize max_bytes,
                    u8 **out_buf, usize *out_len, i32 *out_exit_code);
b32 os_exec_capture_merged(const char *cwd, const char *const *argv,
                           const char *const *env_kv,
                           u32 timeout_ms, usize max_bytes,
                           u8 **out_buf, usize *out_len, i32 *out_exit_code);

/* Run a non-interactive git command; returns 0 on exit_code == 0 (caller frees *out_buf),
 * otherwise frees partial output, clears outputs, and returns non-zero. */
static inline i32 os_exec_git(const char *cwd, const char *const *argv,
                              char **out_buf, usize *out_len,
                              usize max_bytes, i32 timeout_ms) {
    static const char *const git_env[] = {
        "GIT_TERMINAL_PROMPT=0",
        "GIT_OPTIONAL_LOCKS=0",
        "GIT_ASKPASS=/bin/false",
        NULL
    };
    u8 *buf = NULL;
    usize len = 0;
    i32 exit_code = -1;
    if (!os_exec_capture(cwd, argv, git_env,
                         (u32)(timeout_ms > 0 ? timeout_ms : 1000),
                         max_bytes, &buf, &len, &exit_code) || exit_code != 0) {
        os_mem_free(buf);
        if (out_buf) *out_buf = NULL;
        if (out_len) *out_len = 0;
        return exit_code > 0 ? exit_code : -1;
    }
    if (out_buf) *out_buf = (char *)buf;
    else os_mem_free(buf);
    if (out_len) *out_len = len;
    return 0;
}

/* Streaming-stdin subprocess (e.g. ffmpeg video pipe). */
OsSubprocess *os_proc_spawn_stdin(const char *const *argv);
b32           os_proc_write(OsSubprocess *proc, const void *data, usize len);
i32           os_proc_close_wait(OsSubprocess *proc);
void          os_proc_kill_wait(OsSubprocess *proc);

/* --- Wake Pipe & Local Control IPC (Linux: pipe2/AF_UNIX | Win32: Event/Named Pipe) --- */
OsWake        *os_wake_create(void);
void           os_wake_destroy(OsWake *w);
void           os_wake_signal(OsWake *w);
void           os_wake_drain(OsWake *w);
i32            os_wake_fd(OsWake *w);

OsLocalServer *os_local_server_open(const char *socket_path, const char *latest_link_path);
OsLocalConn   *os_local_server_accept(OsLocalServer *srv, i32 timeout_ms);
void           os_local_server_stop(OsLocalServer *srv);
void           os_local_server_close(OsLocalServer *srv);
OsLocalConn   *os_local_connect(const char *socket_path, char *err_buf, usize err_cap);
isize          os_local_read(OsLocalConn *conn, void *buf, usize cap);
b32            os_local_write_all(OsLocalConn *conn, const void *data, usize len);
void           os_local_shutdown_write(OsLocalConn *conn);
void           os_local_close(OsLocalConn *conn);

/* --- Single-Instance Handoff (Linux: AF_UNIX | Win32: hidden window) ---
 * Forward one complete opaque message to a live per-user owner, or claim
 * ownership and return a pollable server. Messages are bounded by
 * OS_INSTANCE_MSG_MAX. Ownership is crash-safe; stale endpoints are reclaimed. */
typedef struct OsInstanceServer OsInstanceServer;
enum {
    OS_INSTANCE_MSG_MAX  = 64 * 1024,
    OS_INSTANCE_FAILED    = -1,
    OS_INSTANCE_OWNER     = 0,
    OS_INSTANCE_FORWARDED = 1,
};
int   os_instance_try_forward_or_claim(const char *app_name, const void *msg, usize len,
                                       OsInstanceServer **out_server,
                                       char *err_buf, usize err_cap);
isize os_instance_server_poll(OsInstanceServer *srv, void *buf, usize cap);
void  os_instance_server_close(OsInstanceServer *srv);

/* --- Split-Guest Shared Memory, Framed IPC, Process Supervision & Crash Capture --- */
void  os_fd_close(i32 fd);

i32   os_shm_create(const char *name, usize size, b32 inheritable);
i32   os_shm_open_readonly(i32 rw_fd);
void *os_shm_map(i32 fd, usize size, b32 writable);
void  os_shm_unmap(void *ptr, usize size);
void *os_shm_reserve_readonly(usize total_bytes);
b32   os_shm_remap_slice(void *base, usize offset_in_base, usize slice_bytes,
                         i32 ro_fd, u64 file_offset);
void  os_shm_punch_hole(i32 rw_fd, u64 offset, usize size);

b32   os_ipc_pair(i32 out_fds[2]);
b32   os_ipc_write_all(i32 fd, const void *buf, usize len);
b32   os_ipc_read_all(i32 fd, void *buf, usize len);
b32   os_ipc_write_deadline(i32 fd, const void *buf, usize len, u64 deadline_ns);
b32   os_ipc_read_deadline(i32 fd, void *buf, usize len, u64 deadline_ns);
isize os_ipc_read_some_deadline(i32 fd, void *buf, usize cap, u64 deadline_ns);
b32   os_ipc_poll_readable(i32 fd, i32 timeout_ms);
void  os_ipc_shutdown(i32 fd);

i64   os_spawn_guest(const char *exe_path, const char *app_dir,
                     i32 ipc_child_fd, i32 crash_fd,
                     i32 close_parent_fd0, i32 close_parent_fd1);
/* Spawn a detached child process (new session). Uses a CLOEXEC error pipe so exec
 * failure returns -1 with an exact human-readable error message in err_buf. */
i64   os_spawn_detached(const char *exe_path, const char *const *argv,
                        char *err_buf, usize err_cap);
i64   os_spawn_detached_cwd(const char *exe_path, const char *cwd,
                            const char *const *argv,
                            char *err_buf, usize err_cap);
/* Spawn a direct child (new process group). Optional socket-pair stdio: when
 * out_stdin_fd/out_stdout_fd are non-NULL, writes to *out_stdin_fd reach the
 * child's stdin and *out_stdout_fd reads its stdout; otherwise stdio is inherited.
 * env_kv is NULL or a NULL-terminated {"KEY=VAL", ...} list overriding the env. */
i64   os_child_spawn(const char *const *argv, const char *const *env_kv,
                     i32 *out_stdin_fd, i32 *out_stdout_fd,
                     char *err_buf, usize err_cap);
b32   os_child_try_reap(i64 pid, i32 *out_status);
b32   os_child_wait(i64 pid, i32 *out_status);
void  os_child_terminate(i64 pid, b32 force_kill);
void  os_child_terminate_group(i64 pid, b32 force_kill);
b32   os_child_status_ok(i32 status);
void  os_reap_orphan_children(void);

typedef struct {
    i32  kind; /* 2=SEGV, 3=BUS, 4=ABRT, 5=FPE, 6=ILL */
    i32  sig;
    i32  si_code;
    u64  fault_addr;
    uptr pc;
    uptr fp;
} OsCrashSignal;

typedef void (*OsCrashHandlerFn)(const OsCrashSignal *info);
void        os_install_crash_signals(OsCrashHandlerFn handler);
const char *os_crash_signal_name(i32 sig);
const char *os_crash_si_code_desc(i32 sig, i32 code);

/* --- System UI Preferences --- */
/* Returns OS-configured vertical scroll lines per wheel notch (>0), or -1.0f for page-scroll mode. */
f32         os_system_scroll_lines(void);
/* Returns 1 if the OS prefers a light app theme (Windows AppsUseLightTheme / FASTC_OS_THEME). */
b32         os_prefers_light_theme(void);

/* --- HTTP/HTTPS Client (Win32: dynamic WinHTTP | Linux: dlopen libcurl w/ /usr/bin/curl fallback) --- */
typedef struct {
    const char   *url;
    const char   *range_header;  /* optional e.g. "bytes=0-4095", NULL for full GET */
    const char   *extra_headers; /* optional "\n"-separated "Key: Value" lines */
    u32           timeout_ms;    /* 0 -> default 15000 ms */
    usize         max_bytes;     /* hard cap on response body size */
    volatile i32 *cancel_flag;   /* optional; non-zero aborts immediately */
    void        (*on_progress)(u64 received, u64 total, void *ctx);
    void         *progress_ctx;
} OsHttpRequest;

typedef struct {
    i32   status_code;        /* HTTP status (200, 206, 404, ...), or 0 on transport error */
    u8   *body;               /* os_mem_alloc'd NUL-terminated buffer (caller frees via os_http_response_free) */
    usize body_len;
    b32   cancelled;
    char  err[160];
    char  effective_url[4096]; /* final URL after HTTP redirects (empty if unchanged/unknown) */
    i64   server_unix_sec;    /* parsed HTTP Date header (0 if absent/unparsed) */
} OsHttpResponse;

b32  os_http_get(const OsHttpRequest *req, OsHttpResponse *resp);
void os_http_response_free(OsHttpResponse *resp);

/* --- TCP Server Sockets (used by self-hosted update server) --- */
typedef struct OsTcpServer OsTcpServer;
typedef struct OsTcpConn   OsTcpConn;

OsTcpServer *os_tcp_listen(const char *bind_ip, u16 port, char *err_buf, usize err_cap);
u16          os_tcp_server_port(OsTcpServer *srv);
OsTcpConn   *os_tcp_accept(OsTcpServer *srv, i32 timeout_ms, char *peer_ip_out, usize peer_cap);
void         os_tcp_server_stop(OsTcpServer *srv);
void         os_tcp_server_close(OsTcpServer *srv);
isize        os_tcp_read(OsTcpConn *conn, void *buf, usize cap, i32 timeout_ms);
b32          os_tcp_write_all(OsTcpConn *conn, const void *data, usize len, i32 timeout_ms);
void         os_tcp_close(OsTcpConn *conn);
b32          os_local_lan_ip(char *out, usize cap);

/* --- Native OS File / Folder Picker Dialogs (blocking — call from worker thread) --- */
typedef enum {
    OS_PICK_UNAVAILABLE = 0, /* headless or no native dialog available -> use built-in fallback */
    OS_PICK_SELECTED    = 1, /* user picked a path (written as normalized UTF-8 to out_path) */
    OS_PICK_CANCELLED   = 2, /* user explicitly cancelled the native dialog */
} OsPickResult;

OsPickResult os_pick_folder_dialog(const char *title, const char *start_dir,
                                   char *out_path, usize out_cap);
OsPickResult os_pick_file_dialog(const char *title, const char *start_dir,
                                 const char *filter_name, const char *filter_exts,
                                 char *out_path, usize out_cap);

/* --- Reveal a File in the OS File Manager ---
 * Opens the containing folder and selects the file where the platform supports it
 * (Windows: explorer /select; Linux: freedesktop FileManager1 ShowItems, falling back
 * to xdg-open on the parent folder). Returns nonzero when a launch was started. */
b32 os_reveal_file(const char *path);
/* Notify the OS shell that a file (such as an in-place updated executable/icon) changed on disk. */
void os_notify_file_changed(const char *path);

#endif /* FASTC_OS_H */
