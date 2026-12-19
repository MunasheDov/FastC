#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "os.h"

extern void fastc_prof_thread_name(const char *name) __attribute__((weak));
extern void fastc_prof_flush(void) __attribute__((weak));

#include <arpa/inet.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <link.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <linux/falloc.h>
#include <ucontext.h>
#endif

/* --- Virtual Memory & Heap --- */

void *os_vm_reserve(usize size) {
    if (size == 0) return NULL;
    void *p = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return (p == MAP_FAILED) ? NULL : p;
}

b32 os_vm_commit(void *ptr, usize size) {
    if (!ptr || size == 0) return 0;
    return mprotect(ptr, size, PROT_READ | PROT_WRITE) == 0;
}

void *os_vm_alloc_guarded(usize usable_bytes, usize *out_aligned_bytes, usize *out_total_bytes) {
    usize page = 4096;
    isize sc = (isize)sysconf(_SC_PAGESIZE);
    if (sc > 0) page = (usize)sc;
    usize aligned = (usable_bytes + page - 1) & ~(page - 1);
    usize total = aligned + page;
    void *base = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) return NULL;
    mprotect((u8 *)base + aligned, page, PROT_NONE);
    if (out_aligned_bytes) *out_aligned_bytes = aligned;
    if (out_total_bytes) *out_total_bytes = total;
    return base;
}

void os_vm_protect(void *ptr, usize size, i32 prot) {
    if (!ptr || size == 0) return;
    int flags = PROT_NONE;
    if (prot == OS_VM_PROT_READ) flags = PROT_READ;
    else if (prot == OS_VM_PROT_RW) flags = PROT_READ | PROT_WRITE;
    mprotect(ptr, size, flags);
}

void os_vm_release(void *ptr, usize size) {
    if (!ptr || size == 0) return;
    munmap(ptr, size);
}

void *os_mem_alloc(usize size) {
    return malloc(size ? size : 1);
}

void *os_mem_calloc(usize count, usize elem_size) {
    return calloc(count ? count : 1, elem_size ? elem_size : 1);
}

void *os_mem_realloc(void *ptr, usize size) {
    return realloc(ptr, size ? size : 1);
}

void os_mem_free(void *ptr) {
    free(ptr);
}

void os_stdout_write(const char *data, usize len) {
    if (!data || len == 0) return;
    usize written = 0;
    while (written < len) {
        isize n = write(STDOUT_FILENO, data + written, len - written);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        written += (usize)n;
    }
}

void os_stderr_write(const char *data, usize len) {
    if (!data || len == 0) return;
    usize written = 0;
    while (written < len) {
        isize n = write(STDERR_FILENO, data + written, len - written);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        written += (usize)n;
    }
}

void os_stdout_fmt(const char *fmt, ...) {
    if (!fmt) return;
    char stack_buf[4096];
    va_list ap;
    va_start(ap, fmt);
    usize need = cstr_vfmt(stack_buf, sizeof(stack_buf), fmt, ap);
    va_end(ap);
    if (need < sizeof(stack_buf)) {
        os_stdout_write(stack_buf, need);
        return;
    }
    char *heap_buf = (char *)malloc(need + 1);
    if (!heap_buf) {
        os_stdout_write(stack_buf, sizeof(stack_buf) - 1);
        return;
    }
    va_start(ap, fmt);
    cstr_vfmt(heap_buf, need + 1, fmt, ap);
    va_end(ap);
    os_stdout_write(heap_buf, need);
    free(heap_buf);
}

void os_stderr_fmt(const char *fmt, ...) {
    if (!fmt) return;
    char stack_buf[4096];
    va_list ap;
    va_start(ap, fmt);
    usize need = cstr_vfmt(stack_buf, sizeof(stack_buf), fmt, ap);
    va_end(ap);
    if (need < sizeof(stack_buf)) {
        os_stderr_write(stack_buf, need);
        return;
    }
    char *heap_buf = (char *)malloc(need + 1);
    if (!heap_buf) {
        os_stderr_write(stack_buf, sizeof(stack_buf) - 1);
        return;
    }
    va_start(ap, fmt);
    cstr_vfmt(heap_buf, need + 1, fmt, ap);
    va_end(ap);
    os_stderr_write(heap_buf, need);
    free(heap_buf);
}

isize os_stdin_read(void *dst, usize cap) {
    if (!dst || cap == 0) return 0;
    for (;;) {
        isize n = (isize)read(STDIN_FILENO, dst, cap);
        if (n < 0 && errno == EINTR) continue;
        return n;
    }
}

b32 os_capture_file_stream(void (*fn)(void *fp, void *ctx), void *ctx,
                           char **out_buf, usize *out_len) {
    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (!fn || !out_buf) return 0;
    char *buf = NULL;
    usize len = 0;
    FILE *fp = open_memstream(&buf, &len);
    if (!fp) return 0;
    fn((void *)fp, ctx);
    fclose(fp);
    *out_buf = buf;
    if (out_len) *out_len = (usize)len;
    return 1;
}

void os_abort(void) {
    abort();
}

void *os_lib_sym(void *handle, const char *name) {
    if (!handle || !name) return NULL;
    return dlsym(handle, name);
}

void os_lib_close(void *handle) {
    if (handle) dlclose(handle);
}

b32 os_symbol_from_addr(const void *addr, char *name_out, usize name_cap, u64 *out_offset) {
    if (name_out && name_cap > 0) name_out[0] = '\0';
    if (out_offset) *out_offset = 0;
    if (!addr) return 0;
    Dl_info dli;
    if (!dladdr(addr, &dli) || !dli.dli_sname) return 0;
    if (name_out && name_cap > 0) s8_copy_z(s8_from_cstr(dli.dli_sname), name_out, name_cap);
    if (out_offset && dli.dli_saddr) {
        *out_offset = (u64)((const u8 *)addr - (const u8 *)dli.dli_saddr);
    }
    return 1;
}

/* --- Clocks & Process Info --- */

u64 os_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000000ULL + (u64)ts.tv_nsec;
}

i64 os_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (i64)ts.tv_sec * 1000LL + (i64)(ts.tv_nsec / 1000000LL);
}

i64 os_wall_unix_sec(void) {
    return (i64)time(NULL);
}

void os_sleep_ms(u32 ms) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (isize)((ms % 1000u) * 1000000u);
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {}
}

void os_sleep_us(u32 us) {
    struct timespec ts;
    ts.tv_sec = (time_t)(us / 1000000u);
    ts.tv_nsec = (isize)((us % 1000000u) * 1000u);
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {}
}

i32 os_cpu_count(void) {
    i64 cpus = sysconf(_SC_NPROCESSORS_ONLN);
    return cpus > 0 ? (i32)cpus : 1;
}

u64 os_pid(void) {
    return (u64)getpid();
}

u64 os_tid(void) {
#ifdef SYS_gettid
    return (u64)syscall(SYS_gettid);
#else
    return (u64)pthread_self();
#endif
}

u64 os_random_u64(void) {
    u64 seed = 0;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        isize n = read(fd, &seed, sizeof(seed));
        close(fd);
        if (n == (isize)sizeof(seed) && seed != 0) return seed;
    }
    seed = os_now_ns() ^ ((u64)getpid() << 32) ^ 0x9e3779b97f4a7c15ULL;
    return seed ? seed : 1ULL;
}

void os_atexit(void (*fn)(void)) {
    if (fn) atexit(fn);
}

/* --- Environment & Standard User Dirs --- */

b32 os_env_get(const char *name, char *out, usize cap) {
    if (!name || !out || cap == 0) return 0;
    const char *v = getenv(name);
    if (!v || !v[0]) {
        out[0] = '\0';
        return 0;
    }
    s8_copy_z(s8_from_cstr(v), out, cap);
    return 1;
}

b32 os_env_set(const char *name, const char *value) {
    if (!name || !name[0] || !value) return 0;
    return setenv(name, value, 1) == 0;
}

void os_env_unset(const char *name) {
    if (!name || !name[0]) return;
    unsetenv(name);
}

b32 os_config_dir(char *out, usize cap) {
    if (!out || cap == 0) return 0;
    const char *xdg = getenv("XDG_CONFIG_HOME");
    StrBuf sb = sb_from_buf(out, cap);
    if (xdg && xdg[0] == '/') {
        sb_cstr(&sb, xdg);
    } else {
        const char *home = getenv("HOME");
        if (!home || home[0] != '/') return 0;
        sb_cstr(&sb, home);
        sb_cstr(&sb, "/.config");
    }
    return sb.len > 0 && sb.len + 1 < sb.cap;
}

b32 os_state_dir(char *out, usize cap) {
    if (!out || cap == 0) return 0;
    const char *xdg = getenv("XDG_STATE_HOME");
    StrBuf sb = sb_from_buf(out, cap);
    if (xdg && xdg[0] == '/') {
        sb_cstr(&sb, xdg);
    } else {
        const char *home = getenv("HOME");
        if (!home || home[0] != '/') return 0;
        sb_cstr(&sb, home);
        sb_cstr(&sb, "/.local/state");
    }
    return sb.len > 0 && sb.len + 1 < sb.cap;
}

b32 os_app_data_dir(const char *app_name, char *out, usize cap) {
    if (!app_name || !app_name[0] || !out || cap == 0) return 0;
    char base[OS_PATH_MAX];
    if (!os_state_dir(base, sizeof(base))) return 0;
    usize n = cstr_fmt(out, cap, "%s/%s", base, app_name);
    if (n >= cap) return 0;
    return os_dir_ensure(out);
}

b32 os_music_dir(char *out, usize cap) {
    if (!out || cap == 0) return 0;
    const char *xdg = getenv("XDG_MUSIC_DIR");
    if (xdg && xdg[0] == '/') {
        usize n = cstr_fmt(out, cap, "%s", xdg);
        if (n < cap) return 1;
    }
    const char *home = getenv("HOME");
    if (!home || home[0] != '/') return 0;
    usize n = cstr_fmt(out, cap, "%s/Music", home);
    return n < cap;
}

/* --- Filesystem & Directory Iteration --- */

b32 os_cwd(char *out, usize cap) {
    if (!out || cap == 0) return 0;
    return getcwd(out, cap) != NULL;
}

b32 os_file_exists(const char *path) {
    if (!path || !path[0]) return 0;
    return access(path, F_OK) == 0;
}

b32 os_file_readable(const char *path) {
    if (!path || !path[0]) return 0;
    return access(path, R_OK) == 0;
}

b32 os_file_executable(const char *path) {
    if (!path || !path[0]) return 0;
    return access(path, X_OK) == 0;
}

b32 os_file_stamp(const char *path, OsFileStamp *out) {
    if (out) MemoryZero(out, sizeof(*out));
    if (!path || !path[0]) return 0;
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    if (out) {
        out->sec = (i64)st.st_mtim.tv_sec;
        out->nsec = (i64)st.st_mtim.tv_nsec;
    }
    return 1;
}

b32 os_path_realpath(const char *path, char *out, usize cap) {
    if (!path || !out || cap == 0) return 0;
    char *resolved = realpath(path, NULL);
    if (!resolved) return 0;
    isize len = cstr_len(resolved);
    b32 ok = (usize)len < cap;
    if (ok) s8_copy_z(s8_from_parts(resolved, len), out, cap);
    free(resolved);
    return ok;
}

b32 os_dir_ensure(const char *dir_path) {
    if (!dir_path || !dir_path[0]) return 0;
    char buf[OS_PATH_MAX];
    isize len = cstr_len(dir_path);
    if ((usize)len >= sizeof(buf)) return 0;
    s8_copy_z(s8_from_parts(dir_path, len), buf, sizeof(buf));
    for (char *p = buf + 1; ; ++p) {
        if (*p && *p != '/') continue;
        char saved = *p;
        *p = '\0';
        if (mkdir(buf, 0700) != 0 && errno != EEXIST) return 0;
        *p = saved;
        if (!saved) break;
    }
    return 1;
}

b32 os_dir_ensure_parent(const char *file_path) {
    if (!file_path || !file_path[0]) return 0;
    s8_cut_result split = s8_cut_last(s8_from_cstr(file_path), '/');
    if (!split.ok || split.head.len <= 0) return 1;
    char dir[OS_PATH_MAX];
    if ((usize)split.head.len >= sizeof(dir)) return 0;
    s8_copy_z(split.head, dir, sizeof(dir));
    return os_dir_ensure(dir);
}

static void fill_stat(const struct stat *st, OsStat *out) {
    MemoryZero(out, sizeof(*out));
    out->exists = 1;
    out->is_dir = S_ISDIR(st->st_mode) ? 1 : 0;
    out->is_file = S_ISREG(st->st_mode) ? 1 : 0;
    out->is_symlink = S_ISLNK(st->st_mode) ? 1 : 0;
    out->owned_by_user = (st->st_uid == geteuid()) ? 1 : 0;
    out->size = st->st_size > 0 ? (u64)st->st_size : 0;
    out->dev = (u64)st->st_dev;
    out->ino = (u64)st->st_ino;
    out->mtime_sec = (i64)st->st_mtim.tv_sec;
    out->mtime_nsec = (i64)st->st_mtim.tv_nsec;
    out->ctime_sec = (i64)st->st_ctim.tv_sec;
}

b32 os_stat(const char *path, OsStat *out) {
    if (!out) return 0;
    MemoryZero(out, sizeof(*out));
    if (!path || !path[0]) return 0;
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    fill_stat(&st, out);
#if defined(STATX_BTIME)
    struct statx stx;
    if (statx(AT_FDCWD, path, 0, STATX_BTIME, &stx) == 0 && (stx.stx_mask & STATX_BTIME) &&
        stx.stx_btime.tv_sec > 0) {
        out->ctime_sec = (i64)stx.stx_btime.tv_sec;
    }
#endif
    if (out->ctime_sec <= 0) out->ctime_sec = out->mtime_sec;
    return 1;
}

b32 os_lstat(const char *path, OsStat *out) {
    if (!out) return 0;
    MemoryZero(out, sizeof(*out));
    if (!path || !path[0]) return 0;
    struct stat st;
    if (lstat(path, &st) != 0) return 0;
    fill_stat(&st, out);
    return 1;
}

b32 os_file_read(const char *path, void *dst, usize cap, usize *out_len) {
    if (out_len) *out_len = 0;
    if (!path || !dst || cap == 0) return 0;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        (usize)st.st_size > cap) {
        close(fd);
        return 0;
    }
    u8 *buf = (u8 *)dst;
    usize target = (usize)st.st_size;
    usize used = 0;
    while (used < target) {
        isize n = read(fd, buf + used, target - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += (usize)n;
    }
    close(fd);
    if (out_len) *out_len = used;
    return used == target;
}

b32 os_file_read_prefix(const char *path, void *dst, usize cap, usize *out_len, b32 *out_truncated) {
    if (out_len) *out_len = 0;
    if (out_truncated) *out_truncated = 0;
    if (!path || !dst || cap == 0) return 0;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return 0;
    }
    u8 *buf = (u8 *)dst;
    usize used = 0;
    while (used < cap) {
        isize n = read(fd, buf + used, cap - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += (usize)n;
    }
    if (used == cap && out_truncated) {
        u8 probe = 0;
        if (read(fd, &probe, 1) > 0) *out_truncated = 1;
    }
    close(fd);
    if (out_len) *out_len = used;
    return 1;
}

u8 *os_file_read_alloc(const char *path, usize max_bytes, usize *out_len) {
    if (out_len) *out_len = 0;
    if (!path || !path[0]) return NULL;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        (max_bytes > 0 && (usize)st.st_size > max_bytes)) {
        close(fd);
        return NULL;
    }
    usize cap = (usize)st.st_size;
    u8 *buf = (u8 *)malloc(cap + 1);
    if (!buf) {
        close(fd);
        return NULL;
    }
    usize used = 0;
    while (used < cap) {
        isize n = read(fd, buf + used, cap - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += (usize)n;
    }
    close(fd);
    buf[used] = '\0';
    if (out_len) *out_len = used;
    return buf;
}

b32 os_file_write_atomic_parts(const char *path, const void *head, usize head_len,
                               const void *body, usize body_len) {
    if (!path || !path[0]) return 0;
    if (!os_dir_ensure_parent(path)) return 0;
    char temp[OS_PATH_MAX + 32];
    StrBuf sb = sb_from_buf(temp, sizeof(temp));
    sb_cstr(&sb, path);
    sb_cstr(&sb, ".tmp.XXXXXX");
    if (sb.len + 1 >= sb.cap) return 0;
    int fd = mkstemp(temp);
    if (fd < 0) return 0;
    b32 ok = 1;
    if (head && head_len > 0 && !os_file_write_handle(fd, head, head_len)) ok = 0;
    if (ok && body && body_len > 0 && !os_file_write_handle(fd, body, body_len)) ok = 0;
    if (close(fd) != 0) ok = 0;
    if (!ok || rename(temp, path) != 0) {
        unlink(temp);
        return 0;
    }
    return 1;
}

b32 os_file_write_atomic(const char *path, const void *data, usize len) {
    return os_file_write_atomic_parts(path, data, len, NULL, 0);
}

b32 os_file_write_all(const char *path, const void *data, usize len) {
    if (!path || !path[0]) return 0;
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return 0;
    b32 ok = (len == 0 || os_file_write_handle(fd, data, len));
    if (close(fd) != 0) ok = 0;
    return ok;
}

b32 os_file_remove(const char *path) {
    if (!path || !path[0]) return 0;
    return unlink(path) == 0;
}

b32 os_file_rename(const char *src_path, const char *dst_path) {
    if (!src_path || !dst_path) return 0;
    return rename(src_path, dst_path) == 0;
}

i32 os_file_open_append(const char *path, b32 create_truncate) {
    if (!path || !path[0]) return -1;
    int flags = O_WRONLY | O_APPEND | O_CLOEXEC;
    if (create_truncate) flags |= O_CREAT | O_TRUNC;
    return (i32)open(path, flags, 0644);
}

b32 os_file_write_handle(i32 handle, const void *data, usize len) {
    if (handle < 0) return 0;
    const u8 *p = (const u8 *)data;
    usize rem = len;
    while (rem > 0) {
        isize n = write((int)handle, p, rem);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return 0;
        }
        p += n;
        rem -= (usize)n;
    }
    return 1;
}

void os_file_close_handle(i32 handle) {
    if (handle >= 0) close((int)handle);
}

struct OsDir {
    DIR *handle;
};

OsDir *os_dir_open(const char *path) {
    if (!path || !path[0]) return NULL;
    DIR *d = opendir(path);
    if (!d) return NULL;
    OsDir *out = (OsDir *)malloc(sizeof(*out));
    if (!out) {
        closedir(d);
        return NULL;
    }
    out->handle = d;
    return out;
}

b32 os_dir_next(OsDir *dir, char *name_out, usize name_cap, b32 *out_is_dir) {
    if (!dir || !dir->handle || !name_out || name_cap == 0) return 0;
    struct dirent *ent = readdir(dir->handle);
    if (!ent) return 0;
    s8_copy_z(s8_from_cstr(ent->d_name), name_out, name_cap);
    if (out_is_dir) {
        *out_is_dir = (ent->d_type == DT_DIR) ? 1 : 0;
    }
    return 1;
}

b32 os_dir_next_stat(OsDir *dir, char *name_out, usize name_cap, OsStat *out_stat) {
    if (!dir || !dir->handle || !name_out || name_cap == 0) return 0;
    int dfd = dirfd(dir->handle);
    for (;;) {
        struct dirent *ent = readdir(dir->handle);
        if (!ent) return 0;
        if (ent->d_name[0] == '.' &&
            (ent->d_name[1] == '\0' || (ent->d_name[1] == '.' && ent->d_name[2] == '\0'))) {
            continue;
        }
        s8_copy_z(s8_from_cstr(ent->d_name), name_out, name_cap);
        if (out_stat) {
            MemoryZero(out_stat, sizeof(*out_stat));
            if (dfd >= 0) {
#if defined(STATX_BTIME)
                struct statx stx;
                if (statx(dfd, ent->d_name, 0, STATX_BASIC_STATS | STATX_BTIME, &stx) == 0) {
                    out_stat->exists = 1;
                    out_stat->is_dir = S_ISDIR(stx.stx_mode) ? 1 : 0;
                    out_stat->is_file = S_ISREG(stx.stx_mode) ? 1 : 0;
                    out_stat->is_symlink = (ent->d_type == DT_LNK) ? 1 : 0;
                    out_stat->owned_by_user = (stx.stx_uid == geteuid()) ? 1 : 0;
                    out_stat->size = (u64)stx.stx_size;
                    out_stat->ino = (u64)stx.stx_ino;
                    out_stat->mtime_sec = (i64)stx.stx_mtime.tv_sec;
                    out_stat->mtime_nsec = (i64)stx.stx_mtime.tv_nsec;
                    if ((stx.stx_mask & STATX_BTIME) && stx.stx_btime.tv_sec > 0) {
                        out_stat->ctime_sec = (i64)stx.stx_btime.tv_sec;
                    } else {
                        out_stat->ctime_sec = (i64)stx.stx_ctime.tv_sec;
                    }
                    if (out_stat->ctime_sec <= 0) out_stat->ctime_sec = out_stat->mtime_sec;
                    return 1;
                }
#endif
                struct stat st;
                if (fstatat(dfd, ent->d_name, &st, 0) == 0) {
                    fill_stat(&st, out_stat);
                    if (out_stat->ctime_sec <= 0) out_stat->ctime_sec = out_stat->mtime_sec;
                }
            }
        }
        return 1;
    }
}

void os_dir_close(OsDir *dir) {
    if (!dir) return;
    if (dir->handle) closedir(dir->handle);
    free(dir);
}

/* --- Synchronization & Threads --- */

struct OsMutex {
    pthread_mutex_t mu;
};

struct OsCond {
    pthread_cond_t cv;
};

struct OsBarrier {
    pthread_barrier_t bar;
};

struct OsThread {
    pthread_t handle;
    OsThreadFn fn;
    void *arg;
};

OsMutex *os_mutex_create(void) {
    OsMutex *m = (OsMutex *)calloc(1, sizeof(*m));
    if (!m) return NULL;
    if (pthread_mutex_init(&m->mu, NULL) != 0) {
        free(m);
        return NULL;
    }
    return m;
}

void os_mutex_destroy(OsMutex *m) {
    if (!m) return;
    pthread_mutex_destroy(&m->mu);
    free(m);
}

void os_mutex_lock(OsMutex *m) {
    if (m) pthread_mutex_lock(&m->mu);
}

void os_mutex_unlock(OsMutex *m) {
    if (m) pthread_mutex_unlock(&m->mu);
}

OsCond *os_cond_create(void) {
    OsCond *c = (OsCond *)calloc(1, sizeof(*c));
    if (!c) return NULL;
    if (pthread_cond_init(&c->cv, NULL) != 0) {
        free(c);
        return NULL;
    }
    return c;
}

void os_cond_destroy(OsCond *c) {
    if (!c) return;
    pthread_cond_destroy(&c->cv);
    free(c);
}

void os_cond_wait(OsCond *c, OsMutex *m) {
    if (c && m) pthread_cond_wait(&c->cv, &m->mu);
}

void os_cond_signal(OsCond *c) {
    if (c) pthread_cond_signal(&c->cv);
}

void os_cond_broadcast(OsCond *c) {
    if (c) pthread_cond_broadcast(&c->cv);
}

OsBarrier *os_barrier_create(u32 count) {
    if (count == 0) count = 1;
    OsBarrier *b = (OsBarrier *)calloc(1, sizeof(*b));
    if (!b) return NULL;
    if (pthread_barrier_init(&b->bar, NULL, (unsigned)count) != 0) {
        free(b);
        return NULL;
    }
    return b;
}

void os_barrier_destroy(OsBarrier *b) {
    if (!b) return;
    pthread_barrier_destroy(&b->bar);
    free(b);
}

void os_barrier_wait(OsBarrier *b) {
    if (b) pthread_barrier_wait(&b->bar);
}

static void *os_thread_trampoline(void *raw) {
    OsThread *t = (OsThread *)raw;
    if (t && t->fn) t->fn(t->arg);
    return NULL;
}

OsThread *os_thread_spawn(OsThreadFn fn, void *arg) {
    if (!fn) return NULL;
    OsThread *t = (OsThread *)calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->fn = fn;
    t->arg = arg;
    if (pthread_create(&t->handle, NULL, os_thread_trampoline, t) != 0) {
        free(t);
        return NULL;
    }
    return t;
}

void os_thread_join(OsThread *t) {
    if (!t) return;
    pthread_join(t->handle, NULL);
    free(t);
}

typedef struct {
    OsThreadFn fn;
    void *arg;
} OsDetachedStart;

static void *os_detached_trampoline(void *raw) {
    OsDetachedStart s = *(OsDetachedStart *)raw;
    free(raw);
    if (s.fn) s.fn(s.arg);
    return NULL;
}

b32 os_thread_spawn_detached(OsThreadFn fn, void *arg) {
    if (!fn) return 0;
    OsDetachedStart *s = (OsDetachedStart *)malloc(sizeof(*s));
    if (!s) return 0;
    s->fn = fn;
    s->arg = arg;
    pthread_t th;
    if (pthread_create(&th, NULL, os_detached_trampoline, s) != 0) {
        free(s);
        return 0;
    }
    pthread_detach(th);
    return 1;
}

struct OsTlsKey {
    pthread_key_t key;
};

OsTlsKey *os_tls_create(void (*destructor)(void *)) {
    OsTlsKey *k = (OsTlsKey *)calloc(1, sizeof(*k));
    if (!k) return NULL;
    if (pthread_key_create(&k->key, destructor) != 0) {
        free(k);
        return NULL;
    }
    return k;
}

b32 os_tls_set(OsTlsKey *key, void *value) {
    if (!key) return 0;
    return pthread_setspecific(key->key, value) == 0;
}

/* --- Compressed Coalescing Async Worker --- */

struct OsAsyncWorker {
    char thread_name[32];
    usize request_size;
    OsWorkerJobFn job_fn;
    void *user_ctx;

    pthread_mutex_t mu;
    pthread_cond_t req_cv;
    pthread_cond_t done_cv;
    pthread_t thread;

    b32 stopping;
    b32 active;
    u64 requested_gen;
    u64 completed_gen;
    u8 *pending_req;
    u8 *scratch_req;
};

static void *os_worker_main(void *raw) {
    OsAsyncWorker *w = (OsAsyncWorker *)raw;
    if (w->thread_name[0] && fastc_prof_thread_name) fastc_prof_thread_name(w->thread_name);

    for (;;) {
        pthread_mutex_lock(&w->mu);
        while (!w->stopping && w->requested_gen == w->completed_gen) {
            pthread_cond_wait(&w->req_cv, &w->mu);
        }
        if (w->stopping) {
            pthread_mutex_unlock(&w->mu);
            break;
        }
        u64 gen = w->requested_gen;
        if (w->request_size > 0) {
            MemoryCopy(w->scratch_req, w->pending_req, w->request_size);
        }
        w->active = 1;
        pthread_mutex_unlock(&w->mu);

        if (w->job_fn) {
            w->job_fn(w->request_size > 0 ? (const void *)w->scratch_req : NULL, w->user_ctx);
        }

        pthread_mutex_lock(&w->mu);
        w->completed_gen = gen;
        w->active = 0;
        pthread_cond_broadcast(&w->done_cv);
        pthread_mutex_unlock(&w->mu);
    }

    if (fastc_prof_flush) fastc_prof_flush();
    return NULL;
}

OsAsyncWorker *os_worker_create(const char *thread_name, usize request_size,
                                OsWorkerJobFn job_fn, void *user_ctx) {
    if (!job_fn) return NULL;
    OsAsyncWorker *w = (OsAsyncWorker *)calloc(1, sizeof(*w));
    if (!w) return NULL;
    s8_copy_z(s8_from_cstr(thread_name ? thread_name : "Worker"), w->thread_name, sizeof(w->thread_name));
    w->request_size = request_size;
    w->job_fn = job_fn;
    w->user_ctx = user_ctx;
    if (request_size > 0) {
        w->pending_req = (u8 *)calloc(1, request_size);
        w->scratch_req = (u8 *)calloc(1, request_size);
        if (!w->pending_req || !w->scratch_req) {
            free(w->pending_req);
            free(w->scratch_req);
            free(w);
            return NULL;
        }
    }
    pthread_mutex_init(&w->mu, NULL);
    pthread_cond_init(&w->req_cv, NULL);
    pthread_cond_init(&w->done_cv, NULL);
    if (pthread_create(&w->thread, NULL, os_worker_main, w) != 0) {
        pthread_cond_destroy(&w->done_cv);
        pthread_cond_destroy(&w->req_cv);
        pthread_mutex_destroy(&w->mu);
        free(w->pending_req);
        free(w->scratch_req);
        free(w);
        return NULL;
    }
    return w;
}

void os_worker_destroy(OsAsyncWorker *w) {
    if (!w) return;
    pthread_mutex_lock(&w->mu);
    w->stopping = 1;
    pthread_cond_broadcast(&w->req_cv);
    pthread_mutex_unlock(&w->mu);
    pthread_join(w->thread, NULL);
    pthread_cond_destroy(&w->done_cv);
    pthread_cond_destroy(&w->req_cv);
    pthread_mutex_destroy(&w->mu);
    free(w->pending_req);
    free(w->scratch_req);
    free(w);
}

void os_worker_submit(OsAsyncWorker *w, const void *request) {
    if (!w) return;
    pthread_mutex_lock(&w->mu);
    if (w->request_size > 0 && request) {
        MemoryCopy(w->pending_req, request, w->request_size);
    }
    w->requested_gen++;
    pthread_cond_signal(&w->req_cv);
    pthread_mutex_unlock(&w->mu);
}

b32 os_worker_busy(OsAsyncWorker *w) {
    if (!w) return 0;
    pthread_mutex_lock(&w->mu);
    b32 busy = w->active || (w->requested_gen != w->completed_gen);
    pthread_mutex_unlock(&w->mu);
    return busy;
}

void os_worker_wait(OsAsyncWorker *w) {
    if (!w) return;
    pthread_mutex_lock(&w->mu);
    while (!w->stopping && (w->active || w->requested_gen != w->completed_gen)) {
        pthread_cond_wait(&w->done_cv, &w->mu);
    }
    pthread_mutex_unlock(&w->mu);
}

b32 os_worker_wait_timeout(OsAsyncWorker *w, u32 timeout_ms) {
    if (!w) return 1;
    pthread_mutex_lock(&w->mu);
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    i64 add_ns = (i64)timeout_ms * 1000000LL;
    deadline.tv_sec += add_ns / 1000000000LL;
    deadline.tv_nsec += (isize)(add_ns % 1000000000LL);
    if (deadline.tv_nsec >= 1000000000LL) {
        deadline.tv_sec += 1;
        deadline.tv_nsec -= 1000000000LL;
    }
    while (!w->stopping && (w->active || w->requested_gen != w->completed_gen)) {
        int rc = pthread_cond_timedwait(&w->done_cv, &w->mu, &deadline);
        if (rc == ETIMEDOUT) break;
    }
    b32 done = !(w->active || w->requested_gen != w->completed_gen);
    pthread_mutex_unlock(&w->mu);
    return done;
}

/* --- Bounded Subprocess Execution --- */

static b32 os_exec_capture_impl(const char *cwd, const char *const *argv,
                                const char *const *env_kv,
                                u32 timeout_ms, usize max_bytes,
                                b32 merge_stderr,
                                u8 **out_buf, usize *out_len, i32 *out_exit_code) {
    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (out_exit_code) *out_exit_code = -1;
    if (!argv || !argv[0]) return 0;

    int pipe_fds[2];
    if (pipe2(pipe_fds, O_CLOEXEC | O_NONBLOCK) != 0) return 0;

    pid_t pid = fork();
    if (pid < 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return 0;
    }
    if (pid == 0) {
        if (cwd && cwd[0] && chdir(cwd) != 0) _exit(126);
        if (env_kv) {
            for (usize i = 0; env_kv[i]; ++i) {
                s8_cut_result kv = s8_cut(s8_from_cstr(env_kv[i]), '=');
                if (kv.ok && kv.head.len > 0 && kv.head.len < 128) {
                    char key[128];
                    s8_copy_z(kv.head, key, sizeof(key));
                    setenv(key, (const char *)kv.tail.data, 1);
                }
            }
        }
        int dev_null = open("/dev/null", O_RDWR);
        if (dev_null >= 0) {
            dup2(dev_null, STDIN_FILENO);
            if (!merge_stderr) dup2(dev_null, STDERR_FILENO);
            if (dev_null > STDERR_FILENO) close(dev_null);
        }
        dup2(pipe_fds[1], STDOUT_FILENO);
        if (merge_stderr) dup2(pipe_fds[1], STDERR_FILENO);
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }

    close(pipe_fds[1]);
    usize capacity = 4096;
    if (max_bytes > 0 && capacity > max_bytes) capacity = max_bytes;
    u8 *buffer = (u8 *)malloc(capacity + 1);
    if (!buffer) {
        close(pipe_fds[0]);
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return 0;
    }
    usize used = 0;
    i64 deadline = os_now_ms() + (i64)timeout_ms;
    b32 timed_out = 0;
    b32 truncated = 0;

    for (;;) {
        i64 remaining = deadline - os_now_ms();
        if (remaining <= 0) {
            timed_out = 1;
            break;
        }
        struct pollfd pfd;
        pfd.fd = pipe_fds[0];
        pfd.events = POLLIN | POLLHUP | POLLERR;
        pfd.revents = 0;
        int ready = poll(&pfd, 1, (int)remaining);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ready == 0) {
            timed_out = 1;
            break;
        }
        u8 chunk[8192];
        isize n = read(pipe_fds[0], chunk, sizeof(chunk));
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            break;
        }
        if (n == 0) break;
        if (!truncated) {
            usize to_copy = (usize)n;
            if (max_bytes > 0 && used + to_copy > max_bytes) {
                to_copy = max_bytes - used;
                truncated = 1;
            }
            if (used + to_copy > capacity) {
                usize next_cap = capacity * 2;
                while (next_cap < used + to_copy) next_cap *= 2;
                if (max_bytes > 0 && next_cap > max_bytes) next_cap = max_bytes;
                u8 *grown = (u8 *)realloc(buffer, next_cap + 1);
                if (!grown) {
                    truncated = 1;
                    to_copy = capacity - used;
                } else {
                    buffer = grown;
                    capacity = next_cap;
                }
            }
            if (to_copy > 0) {
                MemoryCopy(buffer + used, chunk, to_copy);
                used += to_copy;
            }
        }
    }
    close(pipe_fds[0]);

    int status = 0;
    if (timed_out) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
        free(buffer);
        return 0;
    }
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    buffer[used] = '\0';
    if (!WIFEXITED(status)) {
        free(buffer);
        return 0;
    }
    if (out_exit_code) *out_exit_code = WEXITSTATUS(status);
    if (out_buf) *out_buf = buffer;
    else free(buffer);
    if (out_len) *out_len = used;
    return 1;
}

b32 os_exec_capture(const char *cwd, const char *const *argv,
                    const char *const *env_kv,
                    u32 timeout_ms, usize max_bytes,
                    u8 **out_buf, usize *out_len, i32 *out_exit_code) {
    return os_exec_capture_impl(cwd, argv, env_kv, timeout_ms, max_bytes, 0,
                                out_buf, out_len, out_exit_code);
}

b32 os_exec_capture_merged(const char *cwd, const char *const *argv,
                           const char *const *env_kv,
                           u32 timeout_ms, usize max_bytes,
                           u8 **out_buf, usize *out_len, i32 *out_exit_code) {
    return os_exec_capture_impl(cwd, argv, env_kv, timeout_ms, max_bytes, 1,
                                out_buf, out_len, out_exit_code);
}

/* --- Process Control & Event Waiting --- */

b32 os_exe_path(char *out, usize cap) {
    if (!out || cap == 0) return 0;
    isize n = readlink("/proc/self/exe", out, cap - 1);
    if (n <= 0) {
        out[0] = '\0';
        return 0;
    }
    out[n] = '\0';
    static const char deleted_suffix[] = " (deleted)";
    usize suffix_len = sizeof(deleted_suffix) - 1;
    if ((usize)n > suffix_len && cstr_eq(out + (usize)n - suffix_len, deleted_suffix)) {
        out[(usize)n - suffix_len] = '\0';
    }
    return 1;
}

b32 os_chdir(const char *path) {
    if (!path || !path[0]) return 0;
    return chdir(path) == 0;
}

void os_exit_immediate(i32 code) {
    _exit(code);
}

void os_exec_replace(const char *exe_path, char *const *argv) {
    if (!exe_path || !argv) return;
    execv(exe_path, argv);
}

static volatile i32 *g_os_quit_flag = NULL;

static void os_on_quit_signal(int sig) {
    (void)sig;
    if (g_os_quit_flag) *g_os_quit_flag = 0;
}

void os_install_quit_signals(volatile i32 *running_flag) {
    g_os_quit_flag = running_flag;
    signal(SIGINT, os_on_quit_signal);
    signal(SIGTERM, os_on_quit_signal);
    signal(SIGPIPE, SIG_IGN);
}

void os_poll_fds(const i32 *fds, i32 count, i32 timeout_ms) {
    if (timeout_ms < 0) timeout_ms = 0;
    struct pollfd pfds[16];
    int nfds = 0;
    if (fds && count > 0) {
        for (int i = 0; i < count && nfds < 16; ++i) {
            if (fds[i] >= 0) {
                pfds[nfds].fd = fds[i];
                pfds[nfds].events = POLLIN;
                pfds[nfds].revents = 0;
                nfds++;
            }
        }
    }
    if (nfds > 0) {
        poll(pfds, (nfds_t)nfds, timeout_ms);
    } else if (timeout_ms > 0) {
        os_sleep_ms((u32)timeout_ms);
    }
}

/* --- Streaming-stdin Subprocess --- */

struct OsSubprocess {
    pid_t pid;
    int stdin_fd;
};

OsSubprocess *os_proc_spawn_stdin(const char *const *argv) {
    if (!argv || !argv[0]) return NULL;
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) != 0) return NULL;
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return NULL;
    }
    if (pid == 0) {
        close(pfd[1]);
        dup2(pfd[0], STDIN_FILENO);
        if (pfd[0] > 2) close(pfd[0]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(pfd[0]);
    OsSubprocess *proc = (OsSubprocess *)calloc(1, sizeof(*proc));
    if (!proc) {
        close(pfd[1]);
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return NULL;
    }
    proc->pid = pid;
    proc->stdin_fd = pfd[1];
    return proc;
}

b32 os_proc_write(OsSubprocess *proc, const void *data, usize len) {
    if (!proc || proc->stdin_fd < 0) return 0;
    if (!data || len == 0) return 1;
    const u8 *p = (const u8 *)data;
    usize rem = len;
    while (rem > 0) {
        isize n = write(proc->stdin_fd, p, rem);
        if (n < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (n == 0) return 0;
        p += n;
        rem -= (usize)n;
    }
    return 1;
}

i32 os_proc_close_wait(OsSubprocess *proc) {
    if (!proc) return -1;
    if (proc->stdin_fd >= 0) {
        close(proc->stdin_fd);
        proc->stdin_fd = -1;
    }
    int status = 0;
    while (waitpid(proc->pid, &status, 0) < 0 && errno == EINTR) {}
    free(proc);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

void os_proc_kill_wait(OsSubprocess *proc) {
    if (!proc) return;
    if (proc->stdin_fd >= 0) {
        close(proc->stdin_fd);
        proc->stdin_fd = -1;
    }
    kill(proc->pid, SIGKILL);
    int status = 0;
    while (waitpid(proc->pid, &status, 0) < 0 && errno == EINTR) {}
    free(proc);
}

/* --- Sealed Memory Files, Dynamic Module Bounds & FD Passing --- */

#define OS_MEMFILE_SEALS (F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL)

i32 os_memfile_create(const char *name) {
    int fd = memfd_create(name ? name : "fastc-module", MFD_ALLOW_SEALING | MFD_CLOEXEC);
    return (i32)fd;
}

b32 os_memfile_path(i32 fd, char *out, usize cap) {
    if (fd < 0 || !out || cap == 0) return 0;
    return cstr_fmt(out, cap, "/proc/self/fd/%d", (int)fd) < cap;
}

b32 os_memfile_seal(i32 fd) {
    if (fd < 0) return 0;
    return fcntl((int)fd, F_ADD_SEALS, OS_MEMFILE_SEALS) == 0;
}

b32 os_memfile_is_sealed(i32 fd) {
    if (fd < 0) return 0;
    int flags = fcntl((int)fd, F_GET_SEALS);
    return flags >= 0 && (flags & OS_MEMFILE_SEALS) == OS_MEMFILE_SEALS;
}

void *os_lib_open_fd(i32 fd, char *err, usize cap) {
    if (!os_memfile_is_sealed(fd)) {
        if (err && cap) cstr_fmt(err, cap, "Invalid or unsealed module");
        return NULL;
    }
    char path[64];
    os_memfile_path(fd, path, sizeof(path));
    void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (err && cap) cstr_fmt(err, cap, "%s", handle ? "" : dlerror());
    return handle;
}

typedef struct {
    uptr load_base;
    uptr lo;
    uptr hi;
    b32  found;
} OsModuleSpan;

static int os_module_phdr_cb(struct dl_phdr_info *info, usize size, void *data) {
    (void)size;
    OsModuleSpan *span = (OsModuleSpan *)data;
    if ((uptr)info->dlpi_addr != span->load_base) return 0;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD || ph->p_memsz == 0) continue;
        uptr seg_lo = (uptr)info->dlpi_addr + (uptr)ph->p_vaddr;
        uptr seg_hi = seg_lo + (uptr)ph->p_memsz;
        if (!span->found || seg_lo < span->lo) span->lo = seg_lo;
        if (!span->found || seg_hi > span->hi) span->hi = seg_hi;
        span->found = 1;
    }
    return span->found ? 1 : 0;
}

b32 os_lib_bounds(void *handle, uptr *out_load, uptr *out_lo, uptr *out_hi) {
    if (out_load) *out_load = 0;
    if (out_lo) *out_lo = 0;
    if (out_hi) *out_hi = 0;
    if (!handle) return 0;
    struct link_map *lm = NULL;
    if (dlinfo(handle, RTLD_DI_LINKMAP, &lm) != 0 || !lm) return 0;
    OsModuleSpan span = { .load_base = (uptr)lm->l_addr };
    dl_iterate_phdr(os_module_phdr_cb, &span);
    if (!span.found) return 0;
    if (out_load) *out_load = span.load_base;
    if (out_lo) *out_lo = span.lo;
    if (out_hi) *out_hi = span.hi;
    return 1;
}

typedef union {
    struct cmsghdr align;
    unsigned char bytes[CMSG_SPACE(sizeof(int))];
} OsFdControl;

b32 os_fd_send(i32 sock_fd, i32 fd_to_send, u8 marker) {
    int fd = (int)fd_to_send;
    OsFdControl control = {0};
    char m = (char)marker;
    struct iovec io = { &m, 1 };
    struct msghdr msg = {
        .msg_iov = &io,
        .msg_iovlen = 1,
        .msg_control = control.bytes,
        .msg_controllen = sizeof(control.bytes),
    };
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(fd));
    MemoryCopy(CMSG_DATA(c), &fd, sizeof(fd));
    isize n;
    do n = sendmsg((int)sock_fd, &msg, MSG_NOSIGNAL);
    while (n < 0 && errno == EINTR);
    return n == 1;
}

i32 os_fd_recv(i32 sock_fd, u8 expected_marker) {
    OsFdControl control = {0};
    char m = 0;
    struct iovec io = { &m, 1 };
    struct msghdr msg = {
        .msg_iov = &io,
        .msg_iovlen = 1,
        .msg_control = control.bytes,
        .msg_controllen = sizeof(control.bytes),
    };
    isize n;
    do n = recvmsg((int)sock_fd, &msg, MSG_CMSG_CLOEXEC);
    while (n < 0 && errno == EINTR);
    if (n != 1) return -1;
    int bad = ((u8)m != expected_marker) || (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC));
    int fd = -1;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) {
            bad = 1;
            continue;
        }
        for (usize i = 0; CMSG_LEN(i + sizeof(int)) <= c->cmsg_len; i += sizeof(int)) {
            int received = -1;
            MemoryCopy(&received, CMSG_DATA(c) + i, sizeof(received));
            if (fd < 0) fd = received;
            else {
                close(received);
                bad = 1;
            }
        }
    }
    if (!bad && fd >= 0) return (i32)fd;
    if (fd >= 0) close(fd);
    errno = EPROTO;
    return -1;
}

b32 os_exec_addr2line_fd(i32 mod_fd, const u64 *offsets, i32 count,
                         u8 **out_buf, usize *out_len) {
    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (mod_fd < 0 || !offsets || count <= 0 || count > 32) return 0;

    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) < 0) return 0;

    char hex_args[32][24];
    for (int i = 0; i < count; i++) {
        cstr_fmt(hex_args[i], sizeof(hex_args[i]), "0x%llx", offsets[i]);
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return 0;
    }
    if (pid == 0) {
        close(pipefd[0]);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        dup2(pipefd[1], STDOUT_FILENO);
        if (pipefd[1] > 2) close(pipefd[1]);
        int sym_fd = dup((int)mod_fd);
        if (sym_fd < 0) _exit(127);
        char fd_path[64];
        cstr_fmt(fd_path, sizeof(fd_path), "/proc/self/fd/%d", sym_fd);
        char *argv[5 + 32];
        int argc = 0;
        argv[argc++] = "addr2line";
        argv[argc++] = "-f";
        argv[argc++] = "-e";
        argv[argc++] = fd_path;
        for (int i = 0; i < count; i++) argv[argc++] = hex_args[i];
        argv[argc] = NULL;
        execvp("addr2line", argv);
        _exit(127);
    }

    close(pipefd[1]);
    usize cap = 16384;
    u8 *buf = (u8 *)malloc(cap);
    if (!buf) {
        close(pipefd[0]);
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return 0;
    }
    usize used = 0;
    i64 deadline = os_now_ms() + 500;
    while (used + 1 < cap) {
        i64 rem = deadline - os_now_ms();
        if (rem <= 0) break;
        struct pollfd pfd = { .fd = pipefd[0], .events = POLLIN };
        int ready = poll(&pfd, 1, (int)rem);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ready == 0) break;
        isize n = read(pipefd[0], buf + used, cap - 1 - used);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        used += (usize)n;
    }
    close(pipefd[0]);
    buf[used] = '\0';

    int status = 0;
    pid_t waited = waitpid(pid, &status, WNOHANG);
    if (waited == 0) {
        kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    } else if (waited < 0) {
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    }
    if (used == 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        free(buf);
        return 0;
    }
    if (out_buf) *out_buf = buf;
    else free(buf);
    if (out_len) *out_len = used;
    return 1;
}

/* --- Wake Pipe & Local Control IPC --- */

struct OsWake {
    i32 fds[2];
};

OsWake *os_wake_create(void) {
    OsWake *w = (OsWake *)calloc(1, sizeof(*w));
    if (!w) return NULL;
    w->fds[0] = -1;
    w->fds[1] = -1;
    if (pipe2(w->fds, O_CLOEXEC | O_NONBLOCK) < 0) {
        free(w);
        return NULL;
    }
    return w;
}

void os_wake_destroy(OsWake *w) {
    if (!w) return;
    if (w->fds[0] >= 0) close(w->fds[0]);
    if (w->fds[1] >= 0) close(w->fds[1]);
    free(w);
}

void os_wake_signal(OsWake *w) {
    if (!w || w->fds[1] < 0) return;
    u8 byte = 1;
    isize unused = write(w->fds[1], &byte, 1);
    (void)unused;
}

void os_wake_drain(OsWake *w) {
    if (!w || w->fds[0] < 0) return;
    u8 drain[64];
    while (read(w->fds[0], drain, sizeof(drain)) > 0) {}
}

i32 os_wake_fd(OsWake *w) {
    return w ? w->fds[0] : -1;
}

struct OsLocalServer {
    volatile i32 listen_fd;
    char         socket_path[OS_PATH_MAX];
    char         latest_link[OS_PATH_MAX];
};

struct OsLocalConn {
    i32 fd;
};

OsLocalServer *os_local_server_open(const char *socket_path, const char *latest_link_path) {
    if (!socket_path || !socket_path[0]) return NULL;
    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    usize path_len = cstr_len(socket_path);
    if (path_len == 0 || path_len >= sizeof(address.sun_path)) return NULL;

    int listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listen_fd < 0) return NULL;
    unlink(socket_path);
    memcpy(address.sun_path, socket_path, path_len + 1);
    if (bind(listen_fd, (struct sockaddr *)&address, sizeof(address)) != 0 ||
        chmod(socket_path, 0600) != 0 ||
        listen(listen_fd, 8) != 0) {
        close(listen_fd);
        unlink(socket_path);
        return NULL;
    }

    OsLocalServer *srv = (OsLocalServer *)calloc(1, sizeof(*srv));
    if (!srv) {
        close(listen_fd);
        unlink(socket_path);
        return NULL;
    }
    srv->listen_fd = listen_fd;
    s8_copy_z(s8_from_cstr(socket_path), srv->socket_path, sizeof(srv->socket_path));
    if (latest_link_path && latest_link_path[0]) {
        s8_copy_z(s8_from_cstr(latest_link_path), srv->latest_link, sizeof(srv->latest_link));
        char temp_link[OS_PATH_MAX];
        const char *slash = cstr_find_last_char(latest_link_path, '/');
        if (slash && (usize)(slash - latest_link_path) < sizeof(temp_link) - 48) {
            usize dir_len = (usize)(slash - latest_link_path);
            char dir_buf[OS_PATH_MAX];
            memcpy(dir_buf, latest_link_path, dir_len);
            dir_buf[dir_len] = '\0';
            if (cstr_fmt(temp_link, sizeof(temp_link), "%s/.ctl-%llu.tmp",
                         dir_buf, (u64)getpid()) < (i32)sizeof(temp_link)) {
                unlink(temp_link);
                if (symlink(socket_path, temp_link) == 0) {
                    if (rename(temp_link, latest_link_path) != 0) unlink(temp_link);
                }
            }
        }
    }
    return srv;
}

OsLocalConn *os_local_server_accept(OsLocalServer *srv, i32 timeout_ms) {
    if (!srv) return NULL;
    i32 lfd = __atomic_load_n(&srv->listen_fd, __ATOMIC_ACQUIRE);
    if (lfd < 0) return NULL;
    struct pollfd pfd = { .fd = lfd, .events = POLLIN };
    int ready = poll(&pfd, 1, timeout_ms);
    if (ready <= 0) return NULL;
    if (__atomic_load_n(&srv->listen_fd, __ATOMIC_ACQUIRE) < 0) return NULL;
    int client_fd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
    if (client_fd < 0) return NULL;
    OsLocalConn *conn = (OsLocalConn *)calloc(1, sizeof(*conn));
    if (!conn) {
        close(client_fd);
        return NULL;
    }
    conn->fd = client_fd;
    return conn;
}

void os_local_server_stop(OsLocalServer *srv) {
    if (!srv) return;
    i32 lfd = __atomic_exchange_n(&srv->listen_fd, -1, __ATOMIC_ACQ_REL);
    if (lfd >= 0) {
        shutdown(lfd, SHUT_RDWR);
        close(lfd);
    }
}

void os_local_server_close(OsLocalServer *srv) {
    if (!srv) return;
    os_local_server_stop(srv);
    if (srv->socket_path[0]) {
        if (srv->latest_link[0]) {
            char link_target[OS_PATH_MAX];
            isize n = readlink(srv->latest_link, link_target, sizeof(link_target) - 1);
            if (n > 0) {
                link_target[n] = '\0';
                if (cstr_eq(link_target, srv->socket_path)) unlink(srv->latest_link);
            }
        }
        unlink(srv->socket_path);
        srv->socket_path[0] = '\0';
    }
    free(srv);
}

OsLocalConn *os_local_connect(const char *socket_path, char *err_buf, usize err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    if (!socket_path || !socket_path[0]) return NULL;
    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    usize path_len = cstr_len(socket_path);
    if (path_len == 0 || path_len >= sizeof(address.sun_path)) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "path too long");
        return NULL;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "%s", strerror(errno));
        return NULL;
    }
    memcpy(address.sun_path, socket_path, path_len + 1);
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "%s", strerror(errno));
        close(fd);
        return NULL;
    }
    OsLocalConn *conn = (OsLocalConn *)calloc(1, sizeof(*conn));
    if (!conn) {
        close(fd);
        return NULL;
    }
    conn->fd = fd;
    return conn;
}

isize os_local_read(OsLocalConn *conn, void *buf, usize cap) {
    if (!conn || conn->fd < 0 || !buf || cap == 0) return -1;
    for (;;) {
        isize n = read(conn->fd, buf, cap);
        if (n < 0 && errno == EINTR) continue;
        return n;
    }
}

b32 os_local_write_all(OsLocalConn *conn, const void *data, usize len) {
    if (!conn || conn->fd < 0) return 0;
    const u8 *p = (const u8 *)data;
    usize sent = 0;
    while (sent < len) {
        isize count = send(conn->fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return 0;
        sent += (usize)count;
    }
    return 1;
}

void os_local_shutdown_write(OsLocalConn *conn) {
    if (conn && conn->fd >= 0) shutdown(conn->fd, SHUT_WR);
}

void os_local_close(OsLocalConn *conn) {
    if (!conn) return;
    if (conn->fd >= 0) close(conn->fd);
    free(conn);
}

/* --- Split-Guest Shared Memory, Framed IPC, Process Supervision & Crash Capture --- */

void os_fd_close(i32 fd) {
    if (fd >= 0) close(fd);
}

i32 os_shm_create(const char *name, usize size, b32 inheritable) {
    if (!name || !name[0] || size == 0) return -1;
    int fd = memfd_create(name, inheritable ? 0u : MFD_CLOEXEC);
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)size) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

i32 os_shm_open_readonly(i32 rw_fd) {
    if (rw_fd < 0) return -1;
    char proc_path[64];
    cstr_fmt(proc_path, sizeof(proc_path), "/proc/self/fd/%d", rw_fd);
    return open(proc_path, O_RDONLY | O_CLOEXEC);
}

void *os_shm_map(i32 fd, usize size, b32 writable) {
    if (fd < 0 || size == 0) return NULL;
    int prot = writable ? (PROT_READ | PROT_WRITE) : PROT_READ;
    void *p = mmap(NULL, size, prot, MAP_SHARED, fd, 0);
    return (p == MAP_FAILED) ? NULL : p;
}

void os_shm_unmap(void *ptr, usize size) {
    if (ptr && size > 0) munmap(ptr, size);
}

void *os_shm_reserve_readonly(usize total_bytes) {
    if (total_bytes == 0) return NULL;
    void *p = mmap(NULL, total_bytes, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return (p == MAP_FAILED) ? NULL : p;
}

b32 os_shm_remap_slice(void *base, usize offset_in_base, usize slice_bytes,
                       i32 ro_fd, u64 file_offset) {
    if (!base || slice_bytes == 0 || ro_fd < 0) return 0;
    void *target = (u8 *)base + offset_in_base;
    return mmap(target, slice_bytes, PROT_READ, MAP_SHARED | MAP_FIXED,
                ro_fd, (off_t)file_offset) != MAP_FAILED;
}

void os_shm_punch_hole(i32 rw_fd, u64 offset, usize size) {
    if (rw_fd < 0 || size == 0) return;
#if defined(__linux__) && defined(FALLOC_FL_PUNCH_HOLE)
    (void)fallocate(rw_fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE,
                    (off_t)offset, (off_t)size);
#else
    (void)offset;
#endif
}

b32 os_ipc_pair(i32 out_fds[2]) {
    if (!out_fds) return 0;
    int sv[2] = { -1, -1 };
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) return 0;
    out_fds[0] = sv[0];
    out_fds[1] = sv[1];
    return 1;
}

b32 os_ipc_write_all(i32 fd, const void *buf, usize len) {
    if (fd < 0) return 0;
    const u8 *p = (const u8 *)buf;
    while (len > 0) {
        isize n = send(fd, p, len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (n == 0) return 0;
        p += (usize)n;
        len -= (usize)n;
    }
    return 1;
}

b32 os_ipc_read_all(i32 fd, void *buf, usize len) {
    if (fd < 0) return 0;
    u8 *p = (u8 *)buf;
    while (len > 0) {
        isize n = read(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (n == 0) return 0;
        p += (usize)n;
        len -= (usize)n;
    }
    return 1;
}

b32 os_ipc_write_deadline(i32 fd, const void *buf, usize len, u64 deadline_ns) {
    if (fd < 0) return 0;
    const u8 *p = (const u8 *)buf;
    while (len > 0) {
        u64 now = os_now_ns();
        if (now >= deadline_ns) return 0;
        struct pollfd f = { .fd = fd, .events = POLLOUT, .revents = 0 };
        int ms = (int)((deadline_ns - now + 999999ULL) / 1000000ULL);
        int r = poll(&f, 1, ms);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return 0;
        isize n = send(fd, p, len, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n <= 0) return 0;
        p += (usize)n;
        len -= (usize)n;
    }
    return 1;
}

b32 os_ipc_read_deadline(i32 fd, void *buf, usize len, u64 deadline_ns) {
    if (fd < 0) return 0;
    u8 *p = (u8 *)buf;
    while (len > 0) {
        u64 now = os_now_ns();
        if (now >= deadline_ns) return 0;
        struct pollfd f = { .fd = fd, .events = POLLIN, .revents = 0 };
        int ms = (int)((deadline_ns - now + 999999ULL) / 1000000ULL);
        int r = poll(&f, 1, ms);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return 0;
        isize n = recv(fd, p, len, MSG_DONTWAIT);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n <= 0) return 0;
        p += (usize)n;
        len -= (usize)n;
    }
    return 1;
}

b32 os_ipc_poll_readable(i32 fd, i32 timeout_ms) {
    if (fd < 0) return 0;
    for (;;) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN, .revents = 0 };
        int r = poll(&pfd, 1, timeout_ms);
        if (r < 0 && errno == EINTR) continue;
        return r > 0 && (pfd.revents & POLLIN) != 0;
    }
}

void os_ipc_shutdown(i32 fd) {
    if (fd >= 0) shutdown(fd, SHUT_RDWR);
}

i64 os_spawn_guest(const char *exe_path, const char *app_dir,
                   i32 ipc_child_fd, i32 crash_fd,
                   i32 close_parent_fd0, i32 close_parent_fd1) {
    if (!exe_path || !exe_path[0] || !app_dir || !app_dir[0] || ipc_child_fd < 0) return -1;
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        if (close_parent_fd0 >= 0) close(close_parent_fd0);
        if (close_parent_fd1 >= 0) close(close_parent_fd1);
        char fdarg[32], mfdarg[32];
        cstr_fmt(fdarg, sizeof(fdarg), "%d", ipc_child_fd);
        cstr_fmt(mfdarg, sizeof(mfdarg), "%d", crash_fd);
        int fl = fcntl(ipc_child_fd, F_GETFD);
        if (fl >= 0) fcntl(ipc_child_fd, F_SETFD, fl & ~FD_CLOEXEC);
        if (crash_fd >= 0) {
            fl = fcntl(crash_fd, F_GETFD);
            if (fl >= 0) fcntl(crash_fd, F_SETFD, fl & ~FD_CLOEXEC);
        }
        execl(exe_path, exe_path, "--guest", "--app", app_dir,
              "--ipc-fd", fdarg, "--crash-fd", mfdarg, (char *)NULL);
        _exit(127);
    }
    return (i64)pid;
}

i64 os_spawn_detached(const char *exe_path, const char *const *argv,
                      char *err_buf, usize err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    if (!exe_path || !exe_path[0] || !argv || !argv[0]) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "missing executable path or argv");
        return -1;
    }
    int err_pipe[2] = { -1, -1 };
    if (pipe2(err_pipe, O_CLOEXEC) != 0) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "pipe2 failed: %s", strerror(errno));
        return -1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        int e = errno;
        close(err_pipe[0]);
        close(err_pipe[1]);
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "fork failed: %s", strerror(e));
        return -1;
    }
    if (pid == 0) {
        close(err_pipe[0]);
        setsid();
        /* Double-fork so detached windows are reparented to init and never leave zombies. */
        pid_t grand = fork();
        if (grand < 0) {
            int e = errno;
            isize ignored = write(err_pipe[1], &e, sizeof(e));
            (void)ignored;
            _exit(127);
        }
        if (grand > 0) _exit(0);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }
        execv(exe_path, (char *const *)argv);
        int e = errno;
        isize ignored = write(err_pipe[1], &e, sizeof(e));
        (void)ignored;
        _exit(127);
    }
    close(err_pipe[1]);
    int mid_st = 0;
    while (waitpid(pid, &mid_st, 0) < 0 && errno == EINTR) {}
    int child_errno = 0;
    isize n = 0;
    do {
        n = read(err_pipe[0], &child_errno, sizeof(child_errno));
    } while (n < 0 && errno == EINTR);
    close(err_pipe[0]);
    if (n == (isize)sizeof(child_errno)) {
        if (err_buf && err_cap > 0) {
            cstr_fmt(err_buf, err_cap, "execv('%s') failed: %s", exe_path, strerror(child_errno));
        }
        return -1;
    }
    return 1;
}

b32 os_child_try_reap(i64 pid, i32 *out_status) {
    if (pid <= 0) return 0;
    int status = 0;
    pid_t r = waitpid((pid_t)pid, &status, WNOHANG);
    if (r == (pid_t)pid) {
        if (out_status) *out_status = status;
        return 1;
    }
    return 0;
}

b32 os_child_wait(i64 pid, i32 *out_status) {
    if (pid <= 0) return 0;
    int status = 0;
    pid_t r;
    do {
        r = waitpid((pid_t)pid, &status, 0);
    } while (r < 0 && errno == EINTR);
    if (r == (pid_t)pid) {
        if (out_status) *out_status = status;
        return 1;
    }
    return 0;
}

void os_child_terminate(i64 pid, b32 force_kill) {
    if (pid <= 0) return;
    kill((pid_t)pid, force_kill ? SIGKILL : SIGTERM);
}

static OsCrashHandlerFn g_os_crash_handler = NULL;
static u8 g_os_crash_altstack[32768];

static void os_crash_sigaction(int sig, siginfo_t *si, void *uctx) {
    if (g_os_crash_handler) {
        OsCrashSignal info;
        memset(&info, 0, sizeof(info));
        info.kind = (sig == SIGBUS) ? 3 : (sig == SIGABRT) ? 4 :
                    (sig == SIGFPE) ? 5 : (sig == SIGILL) ? 6 : 2;
        info.sig = sig;
        info.si_code = si ? si->si_code : 0;
        info.fault_addr = si ? (u64)(uptr)si->si_addr : 0;
#if defined(__linux__) && defined(__x86_64__)
        if (uctx) {
            const ucontext_t *uc = (const ucontext_t *)uctx;
            info.pc = (uptr)uc->uc_mcontext.gregs[REG_RIP];
            info.fp = (uptr)uc->uc_mcontext.gregs[REG_RBP];
        }
#else
        (void)uctx;
#endif
        g_os_crash_handler(&info);
    }
    _exit(75);
}

void os_install_crash_signals(OsCrashHandlerFn handler) {
    g_os_crash_handler = handler;
    stack_t ss;
    ss.ss_sp = g_os_crash_altstack;
    ss.ss_size = sizeof(g_os_crash_altstack);
    ss.ss_flags = 0;
    sigaltstack(&ss, NULL);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = os_crash_sigaction;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
}

const char *os_crash_signal_name(i32 sig) {
    switch (sig) {
        case SIGSEGV: return "SIGSEGV (segmentation fault)";
        case SIGBUS:  return "SIGBUS (bus error)";
        case SIGABRT: return "SIGABRT (aborted)";
        case SIGFPE:  return "SIGFPE (arithmetic exception)";
        case SIGILL:  return "SIGILL (illegal instruction or bounds trap)";
        default:      return "fatal signal";
    }
}

const char *os_crash_si_code_desc(i32 sig, i32 code) {
    if (sig == SIGSEGV) {
        if (code == SEGV_MAPERR) return "unmapped address (SEGV_MAPERR)";
        if (code == SEGV_ACCERR) return "permission denied (SEGV_ACCERR)";
    } else if (sig == SIGFPE) {
        if (code == FPE_INTDIV) return "integer divide by zero (FPE_INTDIV)";
        if (code == FPE_INTOVF) return "integer overflow (FPE_INTOVF)";
        if (code == FPE_FLTDIV) return "floating-point divide by zero (FPE_FLTDIV)";
    } else if (sig == SIGBUS) {
        if (code == BUS_ADRALN) return "misaligned access (BUS_ADRALN)";
        if (code == BUS_ADRERR) return "invalid physical address (BUS_ADRERR)";
    } else if (sig == SIGILL) {
        if (code == ILL_ILLOPN) return "illegal operand or sanitizer trap (ILL_ILLOPN)";
        if (code == ILL_ILLOPC) return "illegal opcode or sanitizer trap (ILL_ILLOPC)";
    }
    return NULL;
}

static b32 parse_scroll_lines_key(const char *path, f32 *out) {
    usize len = 0;
    u8 *buf = os_file_read_alloc(path, 65536u, &len);
    if (!buf || len == 0) {
        os_mem_free(buf);
        return 0;
    }
    const char *p = (const char *)buf;
    const char *end = p + len;
    b32 found = 0;
    while (p < end) {
        const char *nl = p;
        while (nl < end && *nl != '\n') nl++;
        while (p < nl && (*p == ' ' || *p == '\t')) p++;
        static const char k[] = "WheelScrollLines=";
        usize klen = sizeof(k) - 1;
        if ((usize)(nl - p) > klen && memcmp(p, k, klen) == 0) {
            const char *vp = p + klen;
            const char *ep = NULL;
            i64 v = cstr_parse_i64_prefix(vp, &ep);
            if (ep && ep > vp && v >= 1 && v <= 100) {
                *out = Clamp(1.0f, (f32)v, 30.0f);
                found = 1;
                break;
            }
        }
        p = (nl < end) ? nl + 1 : end;
    }
    os_mem_free(buf);
    return found;
}

f32 os_system_scroll_lines(void) {
    const char *env = getenv("FASTC_SCROLL_LINES");
    if (env && env[0]) {
        if (cstr_eq_nocase(env, "page")) return -1.0f;
        const char *ep = NULL;
        i64 v = cstr_parse_i64_prefix(env, &ep);
        if (ep && ep > env && v >= 1 && v <= 100) return Clamp(1.0f, (f32)v, 30.0f);
    }
    const char *home = getenv("HOME");
    if (home && home[0]) {
        char cfg[OS_PATH_MAX];
        f32 val = 3.0f;
        cstr_fmt(cfg, sizeof(cfg), "%s/.config/kcminputrc", home);
        if (parse_scroll_lines_key(cfg, &val)) return val;
        cstr_fmt(cfg, sizeof(cfg), "%s/.config/kdeglobals", home);
        if (parse_scroll_lines_key(cfg, &val)) return val;
    }
    return 3.0f;
}

/* --- Crypto Randomness, Atomic Update File/PID Helpers --- */

b32 os_random_bytes(u8 *dst, usize len) {
    if (!dst || len == 0) return 0;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    usize got = 0;
    while (got < len) {
        isize r = read(fd, dst + got, len - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return 0;
        }
        if (r == 0) {
            close(fd);
            return 0;
        }
        got += (usize)r;
    }
    close(fd);
    return 1;
}

b32 os_file_remove_or_defer(const char *path) {
    return os_file_remove(path);
}

b32 os_file_hardlink(const char *existing_path, const char *new_path) {
    if (!existing_path || !existing_path[0] || !new_path || !new_path[0]) return 0;
    unlink(new_path);
    return link(existing_path, new_path) == 0 ? 1 : 0;
}

b32 os_file_make_executable(const char *path) {
    if (!path || !path[0]) return 0;
    return chmod(path, 0755) == 0 ? 1 : 0;
}

b32 os_file_read_range(const char *path, u64 offset, void *dst, usize len, usize *out_len) {
    if (out_len) *out_len = 0;
    if (!path || !path[0] || (!dst && len > 0)) return 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return 0;
    }
    usize got = 0;
    while (got < len) {
        isize r = pread(fd, (u8 *)dst + got, len - got, (off_t)(offset + (u64)got));
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return 0;
        }
        if (r == 0) break;
        got += (usize)r;
    }
    close(fd);
    if (out_len) *out_len = got;
    return 1;
}

b32 os_wait_pid_exit(u64 pid, u32 timeout_ms) {
    if (pid == 0 || pid == (u64)getpid()) return 1;
    i64 deadline = os_now_ms() + (i64)timeout_ms;
    for (;;) {
        if (kill((pid_t)pid, 0) != 0 && errno == ESRCH) return 1;
        if (os_now_ms() >= deadline) return 0;
        os_sleep_ms(20);
    }
}

/* --- HTTP/HTTPS Client (dlopen libcurl.so.4 with /usr/bin/curl fallback) --- */

void os_http_response_free(OsHttpResponse *resp) {
    if (!resp) return;
    if (resp->body) os_mem_free(resp->body);
    resp->body = NULL;
    resp->body_len = 0;
}

typedef struct {
    u8           *buf;
    usize         len;
    usize         cap;
    usize         max_bytes;
    b32           overflow;
    b32           cancelled;
    volatile i32 *cancel_flag;
    void        (*on_progress)(u64 received, u64 total, void *ctx);
    void         *progress_ctx;
} LinuxHttpBuf;

static usize linux_curl_write_cb(char *ptr, usize size, usize nmemb, void *userdata) {
    LinuxHttpBuf *b = (LinuxHttpBuf *)userdata;
    if (!b) return 0;
    if (b->cancel_flag && __atomic_load_n(b->cancel_flag, __ATOMIC_ACQUIRE)) {
        b->cancelled = 1;
        return 0;
    }
    usize n = size * nmemb;
    if (n == 0) return 0;
    if (b->max_bytes > 0 && (n > b->max_bytes || b->len > b->max_bytes - n)) {
        b->overflow = 1;
        return 0;
    }
    if (b->len + n + 1 > b->cap) {
        usize next = b->cap ? b->cap * 2 : 16384;
        while (next < b->len + n + 1) next *= 2;
        if (b->max_bytes > 0 && next > b->max_bytes + 1) next = b->max_bytes + 1;
        u8 *grown = (u8 *)os_mem_realloc(b->buf, next);
        if (!grown) {
            b->overflow = 1;
            return 0;
        }
        b->buf = grown;
        b->cap = next;
    }
    memcpy(b->buf + b->len, ptr, n);
    b->len += n;
    b->buf[b->len] = '\0';
    return n;
}

static i32 linux_curl_xferinfo_cb(void *userdata, i64 dltotal, i64 dlnow, i64 ultotal, i64 ulnow) {
    (void)ultotal;
    (void)ulnow;
    LinuxHttpBuf *b = (LinuxHttpBuf *)userdata;
    if (!b) return 0;
    if (b->cancel_flag && __atomic_load_n(b->cancel_flag, __ATOMIC_ACQUIRE)) {
        b->cancelled = 1;
        return 1;
    }
    if (b->on_progress) {
        u64 recv_b = dlnow > 0 ? (u64)dlnow : (u64)b->len;
        u64 tot_b = dltotal > 0 ? (u64)dltotal : 0;
        b->on_progress(recv_b, tot_b, b->progress_ctx);
    }
    return 0;
}

typedef struct {
    void *lib;
    void *(*easy_init)(void);
    void  (*easy_cleanup)(void *);
    i32   (*easy_setopt)(void *, i32, ...);
    i32   (*easy_perform)(void *);
    i32   (*easy_getinfo)(void *, i32, ...);
    const char *(*easy_strerror)(i32);
    void *(*slist_append)(void *, const char *);
    void  (*slist_free_all)(void *);
    b32   tried;
    b32   ok;
} LinuxCurlApi;

static LinuxCurlApi g_curl_api;
static pthread_mutex_t g_curl_mu = PTHREAD_MUTEX_INITIALIZER;

static b32 linux_curl_load(void) {
    pthread_mutex_lock(&g_curl_mu);
    if (!g_curl_api.tried) {
        g_curl_api.tried = 1;
        void *h = dlopen("libcurl.so.4", RTLD_LAZY);
        if (!h) h = dlopen("libcurl.so", RTLD_LAZY);
        if (h) {
            g_curl_api.lib = h;
            g_curl_api.easy_init = (void *(*)(void))dlsym(h, "curl_easy_init");
            g_curl_api.easy_cleanup = (void (*)(void *))dlsym(h, "curl_easy_cleanup");
            g_curl_api.easy_setopt = (i32 (*)(void *, i32, ...))dlsym(h, "curl_easy_setopt");
            g_curl_api.easy_perform = (i32 (*)(void *))dlsym(h, "curl_easy_perform");
            g_curl_api.easy_getinfo = (i32 (*)(void *, i32, ...))dlsym(h, "curl_easy_getinfo");
            g_curl_api.easy_strerror = (const char *(*)(i32))dlsym(h, "curl_easy_strerror");
            g_curl_api.slist_append = (void *(*)(void *, const char *))dlsym(h, "curl_slist_append");
            g_curl_api.slist_free_all = (void (*)(void *))dlsym(h, "curl_slist_free_all");
            g_curl_api.ok = (g_curl_api.easy_init && g_curl_api.easy_cleanup &&
                             g_curl_api.easy_setopt && g_curl_api.easy_perform &&
                             g_curl_api.easy_getinfo) ? 1 : 0;
        }
    }
    b32 ok = g_curl_api.ok;
    pthread_mutex_unlock(&g_curl_mu);
    return ok;
}

static b32 linux_url_is_http(const char *url) {
    if (!url) return 0;
    return cstr_starts_with(url, "http://") || cstr_starts_with(url, "https://");
}

b32 os_http_get(const OsHttpRequest *req, OsHttpResponse *resp) {
    if (!resp) return 0;
    MemoryZero(resp, sizeof(*resp));
    if (!req || !linux_url_is_http(req->url)) {
        cstr_fmt(resp->err, sizeof(resp->err), "Invalid HTTP/HTTPS URL");
        return 0;
    }
    u32 timeout_ms = req->timeout_ms > 0 ? req->timeout_ms : 15000u;
    usize max_bytes = req->max_bytes > 0 ? req->max_bytes : (64u * 1024u * 1024u);

    if (linux_curl_load()) {
        void *c = g_curl_api.easy_init();
        if (!c) {
            cstr_fmt(resp->err, sizeof(resp->err), "libcurl init failed");
            return 0;
        }
        LinuxHttpBuf hb;
        MemoryZero(&hb, sizeof(hb));
        hb.max_bytes = max_bytes;
        hb.cancel_flag = req->cancel_flag;
        hb.on_progress = req->on_progress;
        hb.progress_ctx = req->progress_ctx;

        /* libcurl option constants (stable ABI across libcurl 7.32+/8.x). */
        enum {
            FC_CURLOPT_WRITEDATA        = 10001,
            FC_CURLOPT_URL              = 10002,
            FC_CURLOPT_RANGE            = 10007,
            FC_CURLOPT_USERAGENT        = 10018,
            FC_CURLOPT_HTTPHEADER       = 10023,
            FC_CURLOPT_NOPROGRESS       = 43,
            FC_CURLOPT_FOLLOWLOCATION   = 52,
            FC_CURLOPT_MAXREDIRS        = 68,
            FC_CURLOPT_NOSIGNAL         = 99,
            FC_CURLOPT_TIMEOUT_MS       = 155,
            FC_CURLOPT_CONNECTTIMEOUT   = 156,
            FC_CURLOPT_PROTOCOLS        = 181,
            FC_CURLOPT_REDIR_PROTOCOLS  = 182,
            FC_CURLOPT_WRITEFUNCTION    = 20011,
            FC_CURLOPT_XFERINFOFUNCTION = 20219,
            FC_CURLOPT_XFERINFODATA     = 10057,
            FC_CURLINFO_RESPONSE_CODE   = 0x200002,
        };
        isize protos = 3; /* HTTP (1) | HTTPS (2) */
        g_curl_api.easy_setopt(c, FC_CURLOPT_URL, req->url);
        g_curl_api.easy_setopt(c, FC_CURLOPT_USERAGENT, "FastC-Updater/1.0");
        g_curl_api.easy_setopt(c, FC_CURLOPT_FOLLOWLOCATION, (isize)1);
        g_curl_api.easy_setopt(c, FC_CURLOPT_MAXREDIRS, (isize)5);
        g_curl_api.easy_setopt(c, FC_CURLOPT_NOSIGNAL, (isize)1);
        g_curl_api.easy_setopt(c, FC_CURLOPT_TIMEOUT_MS, (isize)timeout_ms);
        g_curl_api.easy_setopt(c, FC_CURLOPT_CONNECTTIMEOUT, (isize)(timeout_ms < 8000u ? timeout_ms : 8000u));
        g_curl_api.easy_setopt(c, FC_CURLOPT_PROTOCOLS, protos);
        g_curl_api.easy_setopt(c, FC_CURLOPT_REDIR_PROTOCOLS, protos);
        g_curl_api.easy_setopt(c, FC_CURLOPT_WRITEFUNCTION, linux_curl_write_cb);
        g_curl_api.easy_setopt(c, FC_CURLOPT_WRITEDATA, &hb);
        g_curl_api.easy_setopt(c, FC_CURLOPT_NOPROGRESS, (isize)0);
        g_curl_api.easy_setopt(c, FC_CURLOPT_XFERINFOFUNCTION, linux_curl_xferinfo_cb);
        g_curl_api.easy_setopt(c, FC_CURLOPT_XFERINFODATA, &hb);
        if (req->range_header && req->range_header[0]) {
            const char *r = req->range_header;
            if (cstr_starts_with(r, "bytes=")) r += 6;
            g_curl_api.easy_setopt(c, FC_CURLOPT_RANGE, r);
        }
        void *hdr_list = NULL;
        if (req->extra_headers && req->extra_headers[0] &&
            g_curl_api.slist_append && g_curl_api.slist_free_all) {
            s8 rem = s8_from_cstr(req->extra_headers);
            while (rem.len > 0) {
                s8_cut_result ln = s8_cut(rem, '\n');
                s8 line = s8_trim(ln.ok ? ln.head : rem);
                rem = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
                if (line.len <= 0) continue;
                char hbuf[256];
                s8_copy_z(line, hbuf, sizeof(hbuf));
                hdr_list = g_curl_api.slist_append(hdr_list, hbuf);
            }
            if (hdr_list) g_curl_api.easy_setopt(c, FC_CURLOPT_HTTPHEADER, hdr_list);
        }

        i32 rc = g_curl_api.easy_perform(c);
        isize http_code = 0;
        g_curl_api.easy_getinfo(c, FC_CURLINFO_RESPONSE_CODE, &http_code);
        if (hdr_list && g_curl_api.slist_free_all) g_curl_api.slist_free_all(hdr_list);
        g_curl_api.easy_cleanup(c);

        resp->status_code = (i32)http_code;
        resp->cancelled = hb.cancelled;
        if (rc != 0) {
            if (hb.buf) os_mem_free(hb.buf);
            if (hb.cancelled) {
                cstr_fmt(resp->err, sizeof(resp->err), "Download cancelled");
            } else if (hb.overflow) {
                cstr_fmt(resp->err, sizeof(resp->err), "Response exceeded size limit");
            } else {
                const char *msg = g_curl_api.easy_strerror ? g_curl_api.easy_strerror(rc) : "HTTP error";
                cstr_fmt(resp->err, sizeof(resp->err), "%s", msg ? msg : "HTTP error");
            }
            return 0;
        }
        if (!hb.buf) {
            hb.buf = (u8 *)os_mem_calloc(1, 1);
        }
        resp->body = hb.buf;
        resp->body_len = hb.len;
        return 1;
    }

    /* Fallback: absolute-path /usr/bin/curl (immune to PATH hijack). */
    char max_time_s[32];
    cstr_fmt(max_time_s, sizeof(max_time_s), "%u", (u32)((timeout_ms + 999u) / 1000u));
    const char *argv[28];
    int n = 0;
    argv[n++] = "/usr/bin/curl";
    argv[n++] = "-sS";
    argv[n++] = "-L";
    argv[n++] = "--max-redirs";
    argv[n++] = "5";
    argv[n++] = "--max-time";
    argv[n++] = max_time_s;
    argv[n++] = "--proto";
    argv[n++] = "=http,https";
    char range_arg[64];
    if (req->range_header && req->range_header[0]) {
        const char *r = req->range_header;
        if (cstr_starts_with(r, "bytes=")) r += 6;
        cstr_fmt(range_arg, sizeof(range_arg), "%s", r);
        argv[n++] = "-r";
        argv[n++] = range_arg;
    }
    char hdr_args[4][256];
    i32 hdr_cnt = 0;
    if (req->extra_headers && req->extra_headers[0]) {
        s8 rem = s8_from_cstr(req->extra_headers);
        while (rem.len > 0 && hdr_cnt < 4) {
            s8_cut_result ln = s8_cut(rem, '\n');
            s8 line = s8_trim(ln.ok ? ln.head : rem);
            rem = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
            if (line.len <= 0) continue;
            s8_copy_z(line, hdr_args[hdr_cnt], sizeof(hdr_args[0]));
            argv[n++] = "-H";
            argv[n++] = hdr_args[hdr_cnt++];
        }
    }
    argv[n++] = "-w";
    argv[n++] = "\n%{http_code}";
    argv[n++] = req->url;
    argv[n++] = NULL;

    u8 *raw = NULL;
    usize raw_len = 0;
    i32 ec = -1;
    if (!os_exec_capture(NULL, argv, NULL, timeout_ms + 2000u, max_bytes + 32u,
                         &raw, &raw_len, &ec) || ec != 0) {
        os_mem_free(raw);
        cstr_fmt(resp->err, sizeof(resp->err), "curl fallback failed (exit %d)", ec);
        return 0;
    }
    /* Strip trailing "\n<code>". */
    usize sep = raw_len;
    while (sep > 0 && raw[sep - 1] != '\n') sep--;
    if (sep == 0) {
        os_mem_free(raw);
        cstr_fmt(resp->err, sizeof(resp->err), "Malformed curl output");
        return 0;
    }
    i64 code = cstr_parse_i64_prefix((const char *)(raw + sep), NULL);
    usize body_len = sep - 1;
    if (body_len > max_bytes) {
        os_mem_free(raw);
        cstr_fmt(resp->err, sizeof(resp->err), "Response exceeded size limit");
        return 0;
    }
    raw[body_len] = '\0';
    resp->status_code = (i32)code;
    resp->body = raw;
    resp->body_len = body_len;
    return 1;
}

/* --- TCP Server Sockets (Linux) --- */

struct OsTcpServer {
    volatile i32 listen_fd;
    u16          bound_port;
};

struct OsTcpConn {
    i32 fd;
};

OsTcpServer *os_tcp_listen(const char *bind_ip, u16 port, char *err_buf, usize err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "socket failed: %s", strerror(errno));
        return NULL;
    }
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (!bind_ip || !bind_ip[0] || cstr_eq(bind_ip, "0.0.0.0")) {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (inet_pton(AF_INET, bind_ip, &addr.sin_addr) != 1) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Invalid bind IP: %s", bind_ip);
        close(fd);
        return NULL;
    }

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "bind :%u failed: %s", (u32)port, strerror(errno));
        close(fd);
        return NULL;
    }
    if (listen(fd, 32) != 0) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "listen failed: %s", strerror(errno));
        close(fd);
        return NULL;
    }
    socklen_t alen = sizeof(addr);
    u16 actual_port = port;
    if (getsockname(fd, (struct sockaddr *)&addr, &alen) == 0) {
        actual_port = ntohs(addr.sin_port);
    }
    OsTcpServer *srv = (OsTcpServer *)calloc(1, sizeof(*srv));
    if (!srv) {
        close(fd);
        return NULL;
    }
    srv->listen_fd = fd;
    srv->bound_port = actual_port;
    return srv;
}

u16 os_tcp_server_port(OsTcpServer *srv) {
    return srv ? srv->bound_port : 0;
}

OsTcpConn *os_tcp_accept(OsTcpServer *srv, i32 timeout_ms, char *peer_ip_out, usize peer_cap) {
    if (peer_ip_out && peer_cap > 0) peer_ip_out[0] = '\0';
    if (!srv) return NULL;
    i32 lfd = __atomic_load_n(&srv->listen_fd, __ATOMIC_ACQUIRE);
    if (lfd < 0) return NULL;
    struct pollfd pfd = { .fd = lfd, .events = POLLIN };
    int ready = poll(&pfd, 1, timeout_ms);
    if (ready <= 0) return NULL;
    if (__atomic_load_n(&srv->listen_fd, __ATOMIC_ACQUIRE) < 0) return NULL;
    struct sockaddr_in peer;
    socklen_t plen = sizeof(peer);
    int cfd = accept4(lfd, (struct sockaddr *)&peer, &plen, SOCK_CLOEXEC);
    if (cfd < 0) return NULL;
    if (peer_ip_out && peer_cap > 0) {
        inet_ntop(AF_INET, &peer.sin_addr, peer_ip_out, (socklen_t)peer_cap);
    }
    OsTcpConn *conn = (OsTcpConn *)calloc(1, sizeof(*conn));
    if (!conn) {
        close(cfd);
        return NULL;
    }
    conn->fd = cfd;
    return conn;
}

void os_tcp_server_stop(OsTcpServer *srv) {
    if (!srv) return;
    i32 lfd = __atomic_exchange_n(&srv->listen_fd, -1, __ATOMIC_ACQ_REL);
    if (lfd >= 0) {
        shutdown(lfd, SHUT_RDWR);
        close(lfd);
    }
}

void os_tcp_server_close(OsTcpServer *srv) {
    if (!srv) return;
    os_tcp_server_stop(srv);
    free(srv);
}

isize os_tcp_read(OsTcpConn *conn, void *buf, usize cap, i32 timeout_ms) {
    if (!conn || conn->fd < 0 || !buf || cap == 0) return -1;
    if (timeout_ms >= 0) {
        struct pollfd pfd = { .fd = conn->fd, .events = POLLIN };
        int r = poll(&pfd, 1, timeout_ms);
        if (r <= 0) return r == 0 ? 0 : -1;
    }
    for (;;) {
        isize n = read(conn->fd, buf, cap);
        if (n < 0 && errno == EINTR) continue;
        return n;
    }
}

b32 os_tcp_write_all(OsTcpConn *conn, const void *data, usize len, i32 timeout_ms) {
    if (!conn || conn->fd < 0) return 0;
    const u8 *p = (const u8 *)data;
    usize left = len;
    while (left > 0) {
        if (timeout_ms >= 0) {
            struct pollfd pfd = { .fd = conn->fd, .events = POLLOUT };
            int r = poll(&pfd, 1, timeout_ms);
            if (r <= 0) return 0;
        }
        isize n = send(conn->fd, p, left, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (n == 0) return 0;
        p += n;
        left -= (usize)n;
    }
    return 1;
}

void os_tcp_close(OsTcpConn *conn) {
    if (!conn) return;
    if (conn->fd >= 0) close(conn->fd);
    free(conn);
}

b32 os_local_lan_ip(char *out, usize cap) {
    if (!out || cap < 16) return 0;
    out[0] = '\0';
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0;
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(53);
    inet_pton(AF_INET, "8.8.8.8", &dst.sin_addr);
    b32 ok = 0;
    if (connect(fd, (struct sockaddr *)&dst, sizeof(dst)) == 0) {
        struct sockaddr_in local;
        socklen_t llen = sizeof(local);
        if (getsockname(fd, (struct sockaddr *)&local, &llen) == 0) {
            if (inet_ntop(AF_INET, &local.sin_addr, out, (socklen_t)cap) != NULL) {
                ok = 1;
            }
        }
    }
    close(fd);
    return ok;
}
