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
#include <ifaddrs.h>
#include <limits.h>
#include <link.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <linux/falloc.h>
#include <sys/inotify.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <ucontext.h>
#elif defined(__FreeBSD__)
#include <sys/sysctl.h>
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

b32 os_default_lang(char *out, usize cap) {
    if (!out || cap < 3u) return 0;
    s8_copy_z(s8_lit("en"), out, cap);
    static const char *const k_vars[4] = { "LC_ALL", "LC_MESSAGES", "LANG", "LANGUAGE" };
    for (u32 vi = 0u; vi < 4u; ++vi) {
        const char *val = getenv(k_vars[vi]);
        if (!val || !val[0]) continue;
        char tok[16];
        u32 n = 0u;
        for (u32 i = 0u; val[i] && n + 1u < sizeof(tok); ++i) {
            u8 c = (u8)val[i];
            if (c == ':' || c == '_' || c == '-' || c == '.' || c == '@') break;
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
                tok[n++] = (char)ascii_lower(c);
            } else {
                n = 0u;
                break;
            }
        }
        tok[n] = '\0';
        if (n >= 2u && !cstr_eq(tok, "posix")) {
            s8_copy_z(s8_from_cstr(tok), out, cap);
            return 1;
        }
        if (n == 1u && tok[0] == 'c') {
            s8_copy_z(s8_lit("en"), out, cap);
            return 1;
        }
    }
    return 1;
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

b32 os_file_set_time(const char *path, i64 mtime_sec, i64 mtime_nsec) {
    if (!path || !path[0]) return 0;
    struct timespec times[2];
    times[0].tv_sec = 0;
    times[0].tv_nsec = UTIME_OMIT;
    times[1].tv_sec = (i64)mtime_sec;
    times[1].tv_nsec = mtime_nsec;
    return utimensat(AT_FDCWD, path, times, 0) == 0;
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
    out->is_executable = (S_ISREG(st->st_mode) && (st->st_mode & 0111)) ? 1 : 0;
    out->owned_by_user = (st->st_uid == geteuid()) ? 1 : 0;
    out->size = st->st_size > 0 ? (u64)st->st_size : 0;
    out->dev = (u64)st->st_dev;
    out->ino = (u64)st->st_ino;
    out->mtime_sec = (i64)st->st_mtim.tv_sec;
    out->mtime_nsec = (i64)st->st_mtim.tv_nsec;
    out->ctime_sec = (i64)st->st_ctim.tv_sec;
}

#if defined(__linux__) && defined(STATX_BTIME) && defined(SYS_statx)
static int os_raw_statx(int dirfd, const char *path, int flags, unsigned int mask,
                        struct statx *stx) {
    return (int)syscall(SYS_statx, dirfd, path, flags, mask, stx);
}
#endif

b32 os_stat(const char *path, OsStat *out) {
    if (!out) return 0;
    MemoryZero(out, sizeof(*out));
    if (!path || !path[0]) return 0;
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    fill_stat(&st, out);
#if defined(__linux__) && defined(STATX_BTIME) && defined(SYS_statx)
    struct statx stx;
    if (os_raw_statx(AT_FDCWD, path, 0, STATX_BTIME, &stx) == 0 && (stx.stx_mask & STATX_BTIME) &&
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
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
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
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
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
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    usize limit = max_bytes > 0 ? max_bytes : (256u * 1024u * 1024u);
    if (limit >= (usize)(~(usize)0)) limit = (usize)(~(usize)0) - 1;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        (u64)st.st_size > (u64)limit) {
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
    if (ok && fsync(fd) != 0 && errno != EINVAL && errno != EROFS) ok = 0;
    if (close(fd) != 0) ok = 0;
    if (!ok || rename(temp, path) != 0) {
        unlink(temp);
        return 0;
    }
    char dir_path[OS_PATH_MAX];
    const char *slash = cstr_find_last_char(path, '/');
    if (slash) {
        usize dn = (usize)(slash - path);
        if (dn == 0) dn = 1;
        if (dn < sizeof(dir_path)) {
            MemoryCopy(dir_path, path, dn);
            dir_path[dn] = '\0';
        } else {
            dir_path[0] = '\0';
        }
    } else {
        dir_path[0] = '.';
        dir_path[1] = '\0';
    }
    if (dir_path[0]) {
        int dir_fd = open(dir_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dir_fd >= 0) {
            (void)fsync(dir_fd);
            close(dir_fd);
        }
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

b32 os_file_rename_noreplace(const char *src_path, const char *dst_path) {
    if (!src_path || !dst_path || !src_path[0] || !dst_path[0]) return 0;
#if defined(SYS_renameat2) && defined(RENAME_NOREPLACE)
    if (syscall(SYS_renameat2, AT_FDCWD, src_path, AT_FDCWD, dst_path, RENAME_NOREPLACE) == 0) return 1;
    if (errno != ENOSYS && errno != EINVAL) return 0;
#endif
    if (os_file_exists(dst_path)) return 0;
    return rename(src_path, dst_path) == 0;
}

b32 os_file_mkdir(const char *path) {
    if (!path || !path[0]) return 0;
    if (mkdir(path, 0755) == 0) return 1;
    if (errno == EEXIST) {
        OsStat st;
        return os_stat(path, &st) && st.is_dir;
    }
    return 0;
}

b32 os_symlink_read(const char *path, char *out, usize cap) {
    if (!path || !path[0] || !out || cap < 2) return 0;
    isize n = readlink(path, out, cap - 1);
    if (n <= 0 || (usize)n >= cap) return 0;
    out[n] = '\0';
    return 1;
}

b32 os_symlink_create(const char *target, const char *link_path) {
    if (!target || !target[0] || !link_path || !link_path[0]) return 0;
    return symlink(target, link_path) == 0;
}

i32 os_file_open_append(const char *path, b32 create_truncate) {
    if (!path || !path[0]) return -1;
    int flags = O_WRONLY | O_APPEND | O_CLOEXEC;
    if (create_truncate) flags |= O_CREAT | O_TRUNC;
    if (cstr_starts_with(path, "/tmp/")) flags |= O_NOFOLLOW;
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

static void os_memfile_untrack_unlink(i32 fd);

void os_file_close_handle(i32 handle) {
    if (handle >= 0) {
        os_memfile_untrack_unlink(handle);
        close((int)handle);
    }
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
        if (ent->d_type == DT_UNKNOWN) {
            struct stat st;
            int dfd = dirfd(dir->handle);
            if (dfd >= 0 && fstatat(dfd, ent->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
                *out_is_dir = S_ISDIR(st.st_mode) ? 1 : 0;
            } else {
                *out_is_dir = 0;
            }
        } else {
            *out_is_dir = (ent->d_type == DT_DIR) ? 1 : 0;
        }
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
#if defined(__linux__) && defined(STATX_BTIME) && defined(SYS_statx)
                struct statx stx;
                if (os_raw_statx(dfd, ent->d_name, 0, STATX_BASIC_STATS | STATX_BTIME, &stx) == 0) {
                    out_stat->exists = 1;
                    out_stat->is_dir = S_ISDIR(stx.stx_mode) ? 1 : 0;
                    out_stat->is_file = S_ISREG(stx.stx_mode) ? 1 : 0;
                    out_stat->is_symlink = (ent->d_type == DT_LNK) ? 1 : 0;
                    out_stat->is_executable = (S_ISREG(stx.stx_mode) && (stx.stx_mode & 0111)) ? 1 : 0;
                    out_stat->owned_by_user = (stx.stx_uid == geteuid()) ? 1 : 0;
                    out_stat->size = (u64)stx.stx_size;
                    out_stat->dev = (u64)makedev(stx.stx_dev_major, stx.stx_dev_minor);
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

#if defined(__linux__)
struct OsDirWatch {
    i32 fd;
};

static u32 linux_watch_mask(void) {
    return IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_MODIFY |
           IN_ATTRIB | IN_CLOSE_WRITE | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR;
}
#endif

OsDirWatch *os_dir_watch_open(const char *root) {
#if defined(__linux__)
    if (!root || !root[0]) return NULL;
    int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd < 0) return NULL;
    OsDirWatch *watch = (OsDirWatch *)calloc(1, sizeof(*watch));
    if (!watch) {
        close(fd);
        return NULL;
    }
    watch->fd = fd;
    if (inotify_add_watch(fd, root, linux_watch_mask()) < 0) {
        close(fd);
        free(watch);
        return NULL;
    }
    return watch;
#else
    (void)root;
    return NULL;
#endif
}

b32 os_dir_watch_add(OsDirWatch *watch, const char *dir_path) {
#if defined(__linux__)
    if (!watch || watch->fd < 0 || !dir_path || !dir_path[0]) return 0;
    return inotify_add_watch(watch->fd, dir_path, linux_watch_mask() | IN_DONT_FOLLOW) >= 0 ? 1 : 0;
#else
    (void)watch;
    (void)dir_path;
    return 0;
#endif
}

i32 os_dir_watch_poll(OsDirWatch *watch) {
#if defined(__linux__)
    if (!watch || watch->fd < 0) return 0;
    i32 changed = 0;
    for (u32 spin = 0; spin < 32; ++spin) {
        union {
            struct inotify_event align;
            char data[4096];
        } buf;
        isize n = read(watch->fd, buf.data, sizeof(buf.data));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) break;
        if (n <= 0) return -1;
        changed = 1;
        /* A lost watch or overflow invalidates coverage even when the next
         * snapshot contains exactly the same directory paths. */
        for (usize pos = 0; pos + sizeof(struct inotify_event) <= (usize)n;) {
            const struct inotify_event *event = (const struct inotify_event *)(buf.data + pos);
            if (event->mask & (IN_Q_OVERFLOW | IN_IGNORED | IN_UNMOUNT |
                               IN_DELETE_SELF | IN_MOVE_SELF)) return -1;
            pos += sizeof(*event) + event->len;
        }
    }
    return changed;
#else
    (void)watch;
    return 0;
#endif
}

void os_dir_watch_close(OsDirWatch *watch) {
#if defined(__linux__)
    if (!watch) return;
    if (watch->fd >= 0) close(watch->fd);
    free(watch);
#else
    (void)watch;
#endif
}

b32 os_temp_dir_create(const char *name, char *out, usize cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    char label[48];
    usize label_len = 0;
    const char *source = (name && name[0]) ? name : "fastc";
    for (usize i = 0; source[i] && i < 32 && label_len + 1 < sizeof(label); ++i) {
        u8 c = (u8)source[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_') {
            label[label_len++] = (char)c;
        }
    }
    if (label_len == 0) {
        s8_copy_z(s8_lit("fastc"), label, sizeof(label));
    } else {
        label[label_len] = '\0';
    }
    const char *base = getenv("TMPDIR");
    if (!base || base[0] != '/') base = "/tmp";
    for (i32 attempt = 0; attempt < 32; ++attempt) {
        u64 rnd = os_random_u64();
        usize len = cstr_fmt(out, cap, "%s/%s-%08llx%08llx", base, label,
                             (u64)(u32)(rnd >> 32), (u64)(u32)rnd);
        if (len >= cap) return 0;
        if (mkdir(out, 0700) == 0) return 1;
        if (errno != EEXIST) return 0;
    }
    out[0] = '\0';
    return 0;
}

b32 os_dir_remove_tree(const char *path) {
    if (!path || !path[0]) return 0;
    OsStat st;
    if (!os_lstat(path, &st)) return 1;
    if (!st.is_dir || st.is_symlink) return unlink(path) == 0;
    enum { DEPTH_MAX = 64, ENTRY_MAX = 100000 };
    typedef struct {
        char path[OS_PATH_MAX];
        OsDir *dir;
    } RemoveFrame;
    RemoveFrame *stack = (RemoveFrame *)os_mem_alloc(sizeof(RemoveFrame) * DEPTH_MAX);
    if (!stack) return 0;
    if (cstr_fmt(stack[0].path, sizeof(stack[0].path), "%s", path) >= sizeof(stack[0].path)) {
        os_mem_free(stack);
        return 0;
    }
    stack[0].dir = os_dir_open(path);
    if (!stack[0].dir) {
        os_mem_free(stack);
        return 0;
    }
    usize depth = 1;
    usize entries = 0;
    b32 ok = 1;
    while (depth > 0) {
        RemoveFrame *frame = &stack[depth - 1];
        char name[256];
        OsStat entry;
        b32 descended = 0;
        while (frame->dir && entries < ENTRY_MAX &&
               os_dir_next_stat(frame->dir, name, sizeof(name), &entry)) {
            entries++;
            char child[OS_PATH_MAX];
            usize len = cstr_fmt(child, sizeof(child), "%s/%s", frame->path, name);
            if (len >= sizeof(child)) {
                ok = 0;
                continue;
            }
            if (entry.is_dir && !entry.is_symlink) {
                if (depth >= DEPTH_MAX) {
                    ok = 0;
                    continue;
                }
                OsDir *child_dir = os_dir_open(child);
                if (!child_dir) {
                    ok = 0;
                    continue;
                }
                s8_copy_z(s8_from_cstr(child), stack[depth].path, sizeof(stack[depth].path));
                stack[depth].dir = child_dir;
                depth++;
                descended = 1;
                break;
            }
            if (unlink(child) != 0) ok = 0;
        }
        if (descended) continue;
        if (frame->dir) {
            os_dir_close(frame->dir);
            frame->dir = NULL;
        }
        if (rmdir(frame->path) != 0) ok = 0;
        depth--;
    }
    os_mem_free(stack);
    return ok;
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

b32 os_cond_wait_ms(OsCond *c, OsMutex *m, u32 ms) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts)) return 0;
    u64 ns = (u64)ts.tv_nsec + (u64)ms * 1000000;
    ts.tv_sec += ns / 1000000000;
    ts.tv_nsec = ns % 1000000000;
    return pthread_cond_timedwait(&c->cv, &m->mu, &ts) == 0;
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
#if defined(__FreeBSD__)
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1 };
    usize len = cap;
    if (sysctl(mib, 4, out, &len, NULL, 0) != 0 || len == 0) {
        out[0] = '\0';
        return 0;
    }
    out[len < cap ? len : cap - 1] = '\0';
    return 1;
#else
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
#endif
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

#if defined(F_SEAL_WRITE) && defined(F_SEAL_GROW) && defined(F_SEAL_SHRINK) && defined(F_SEAL_SEAL)
#define OS_MEMFILE_SEALS (F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL)
#endif

#define OS_MEMFILE_TABLE_MAX 64

typedef struct {
    i32  fd;
    char path[OS_PATH_MAX];
} OsMemfileEntry;

static pthread_mutex_t g_memfile_mu = PTHREAD_MUTEX_INITIALIZER;
static OsMemfileEntry  g_memfile_table[OS_MEMFILE_TABLE_MAX];
static volatile i32    g_memfile_tracked_count = 0;

static b32 os_memfile_table_set(i32 fd, const char *path) {
    if (fd < 0 || !path || !path[0]) return 0;
    isize len = cstr_len(path);
    if (len <= 0 || (usize)len >= sizeof(g_memfile_table[0].path)) return 0;
    pthread_mutex_lock(&g_memfile_mu);
    i32 free_idx = -1;
    i32 hit_idx = -1;
    for (i32 i = 0; i < OS_MEMFILE_TABLE_MAX; i++) {
        if (g_memfile_table[i].path[0] && g_memfile_table[i].fd == fd) {
            hit_idx = i;
            break;
        }
        if (free_idx < 0 && !g_memfile_table[i].path[0]) free_idx = i;
    }
    i32 slot = (hit_idx >= 0) ? hit_idx : free_idx;
    b32 ok = 0;
    if (slot >= 0) {
        if (hit_idx < 0) __atomic_add_fetch(&g_memfile_tracked_count, 1, __ATOMIC_RELEASE);
        g_memfile_table[slot].fd = fd;
        s8_copy_z(s8_from_parts(path, len), g_memfile_table[slot].path, sizeof(g_memfile_table[slot].path));
        ok = 1;
    }
    pthread_mutex_unlock(&g_memfile_mu);
    return ok;
}

static b32 os_memfile_table_get(i32 fd, char *out, usize cap, b32 *out_found) {
    if (out_found) *out_found = 0;
    if (fd < 0) return 0;
    if (__atomic_load_n(&g_memfile_tracked_count, __ATOMIC_ACQUIRE) <= 0) return 0;
    b32 fits = 0;
    pthread_mutex_lock(&g_memfile_mu);
    for (i32 i = 0; i < OS_MEMFILE_TABLE_MAX; i++) {
        if (g_memfile_table[i].path[0] && g_memfile_table[i].fd == fd) {
            if (out_found) *out_found = 1;
            isize len = cstr_len(g_memfile_table[i].path);
            if (out && cap > 0 && (usize)len < cap) {
                s8_copy_z(s8_from_parts(g_memfile_table[i].path, len), out, cap);
                fits = 1;
            }
            break;
        }
    }
    pthread_mutex_unlock(&g_memfile_mu);
    return fits;
}

static b32 os_memfile_table_take(i32 fd, char *out, usize cap) {
    if (fd < 0) return 0;
    if (__atomic_load_n(&g_memfile_tracked_count, __ATOMIC_ACQUIRE) <= 0) return 0;
    b32 found = 0;
    pthread_mutex_lock(&g_memfile_mu);
    for (i32 i = 0; i < OS_MEMFILE_TABLE_MAX; i++) {
        if (g_memfile_table[i].path[0] && g_memfile_table[i].fd == fd) {
            if (out && cap > 0) {
                s8_copy_z(s8_from_cstr(g_memfile_table[i].path), out, cap);
            }
            g_memfile_table[i].path[0] = '\0';
            g_memfile_table[i].fd = -1;
            __atomic_sub_fetch(&g_memfile_tracked_count, 1, __ATOMIC_RELEASE);
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_memfile_mu);
    return found;
}

static void os_memfile_untrack_unlink(i32 fd) {
    if (fd < 0) return;
    if (__atomic_load_n(&g_memfile_tracked_count, __ATOMIC_ACQUIRE) <= 0) return;
    char path[OS_PATH_MAX];
    path[0] = '\0';
    if (os_memfile_table_take(fd, path, sizeof(path)) && path[0]) {
        unlink(path);
    }
}

static i32 os_memfile_collect_temp_dirs(const char *dirs[3]) {
    i32 count = 0;
    const char *xdg_rt = getenv("XDG_RUNTIME_DIR");
    if (xdg_rt && xdg_rt[0] == '/' && access(xdg_rt, W_OK | X_OK) == 0) {
        dirs[count++] = xdg_rt;
    }
    const char *xdg_cache = getenv("XDG_CACHE_HOME");
    if (xdg_cache && xdg_cache[0] == '/' && access(xdg_cache, W_OK | X_OK) == 0) {
        dirs[count++] = xdg_cache;
    }
    dirs[count++] = "/tmp";
    return count;
}

static int os_memfile_create_temp_in(const char *dir, const char *prefix, const char *suffix,
                                     mode_t mode, b32 cloexec, char *path_out, usize path_cap) {
    if (!dir || !dir[0] || !path_out || path_cap == 0) return -1;
    usize dir_len = (usize)cstr_len(dir);
    b32 need_slash = (dir_len > 0 && dir[dir_len - 1] != '/') ? 1 : 0;
    int flags = O_RDWR | O_CREAT | O_EXCL | (cloexec ? O_CLOEXEC : 0);
    for (i32 attempt = 0; attempt < 32; attempt++) {
        u32 rnd = (u32)(os_random_u64() & 0xffffffffu);
        usize n = cstr_fmt(path_out, path_cap, "%s%s%s%08x%s",
                           dir, need_slash ? "/" : "", prefix ? prefix : "fc-",
                           rnd, suffix ? suffix : "");
        if (n >= path_cap) return -1;
        int fd = open(path_out, flags, mode);
        if (fd >= 0) return fd;
        if (errno != EEXIST) return -1;
    }
    return -1;
}

static int os_memfile_create_temp(const char *prefix, const char *suffix, mode_t mode,
                                  b32 cloexec, char *path_out, usize path_cap) {
    const char *dirs[3];
    i32 count = os_memfile_collect_temp_dirs(dirs);
    for (i32 i = 0; i < count; i++) {
        int fd = os_memfile_create_temp_in(dirs[i], prefix, suffix, mode, cloexec, path_out, path_cap);
        if (fd >= 0) return fd;
    }
    return -1;
}

static b32 os_fd_copy_to_fd(i32 src_fd, int dst_fd) {
    u8 buf[16384];
    u64 offset = 0;
    for (;;) {
        isize r = pread((int)src_fd, buf, sizeof(buf), (off_t)offset);
        if (r < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (r == 0) return 1;
        usize written = 0;
        while (written < (usize)r) {
            isize w = write(dst_fd, buf + written, (usize)r - written);
            if (w < 0) {
                if (errno == EINTR) continue;
                return 0;
            }
            if (w == 0) return 0;
            written += (usize)w;
        }
        offset += (u64)r;
    }
}

static int os_try_memfd_create(const char *name, unsigned int flags) {
    const char *label = (name && name[0]) ? name : "fastc-module";
#if defined(__linux__) && defined(SYS_memfd_create)
    int fd = (int)syscall(SYS_memfd_create, label, flags);
    return (fd >= 0) ? fd : -1;
#elif defined(__FreeBSD__) && defined(MFD_CLOEXEC)
    return memfd_create(label, flags);
#else
    (void)label;
    (void)flags;
    errno = ENOSYS;
    return -1;
#endif
}

i32 os_memfile_create(const char *name) {
    unsigned int flags = 0;
#ifdef MFD_ALLOW_SEALING
    flags |= MFD_ALLOW_SEALING;
#endif
#ifdef MFD_CLOEXEC
    flags |= MFD_CLOEXEC;
#endif
    int fd = os_try_memfd_create(name, flags);
    if (fd >= 0) return (i32)fd;

    char path[64];
    fd = os_memfile_create_temp("fc-", ".so", 0700, 1, path, sizeof(path));
    if (fd < 0) return -1;
    if (!os_memfile_table_set((i32)fd, path)) {
        unlink(path);
        close(fd);
        return -1;
    }
    return (i32)fd;
}

b32 os_memfile_path(i32 fd, char *out, usize cap) {
    if (fd < 0 || !out || cap == 0) return 0;
    b32 tracked = 0;
    b32 fits = os_memfile_table_get(fd, out, cap, &tracked);
    if (tracked) return fits;
    return cstr_fmt(out, cap, "/proc/self/fd/%d", (int)fd) < cap;
}

b32 os_memfile_seal(i32 fd) {
    if (fd < 0) return 0;
    b32 tracked = 0;
    (void)os_memfile_table_get(fd, NULL, 0, &tracked);
    b32 need_fallback = tracked;
#if defined(F_ADD_SEALS) && defined(OS_MEMFILE_SEALS)
    if (!tracked) {
        if (fcntl((int)fd, F_ADD_SEALS, OS_MEMFILE_SEALS) == 0) return 1;
        need_fallback = (errno == EINVAL || errno == ENOSYS || errno == EPERM) ? 1 : 0;
    }
#else
    need_fallback = 1;
#endif
    if (need_fallback) {
        if (fchmod((int)fd, 0500) != 0) return 0;
        if (tracked) {
            char path[OS_PATH_MAX];
            path[0] = '\0';
            if (os_memfile_table_take(fd, path, sizeof(path)) && path[0]) {
                unlink(path);
            }
        }
        return 1;
    }
    return 0;
}

b32 os_memfile_is_sealed(i32 fd) {
    if (fd < 0) return 0;
#if defined(F_GET_SEALS) && defined(OS_MEMFILE_SEALS)
    int flags = fcntl((int)fd, F_GET_SEALS);
    if (flags >= 0) {
        return (flags & OS_MEMFILE_SEALS) == OS_MEMFILE_SEALS;
    }
    if (errno != EINVAL && errno != ENOSYS) return 0;
#endif
    struct stat st;
    if (fstat((int)fd, &st) != 0) return 0;
    if (!S_ISREG(st.st_mode)) return 0;
    if (st.st_uid != geteuid()) return 0;
    if ((st.st_mode & 0222) != 0) return 0;
    if (st.st_nlink != 0) return 0;
    return 1;
}

void *os_lib_open_fd(i32 fd, char *err, usize cap) {
    if (!os_memfile_is_sealed(fd)) {
        if (err && cap) cstr_fmt(err, cap, "Invalid or unsealed module");
        return NULL;
    }
    char path[OS_PATH_MAX];
    char first_err[256];
    first_err[0] = '\0';
    void *handle = NULL;
    if (os_memfile_path(fd, path, sizeof(path))) {
        handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (handle) {
            os_memfile_untrack_unlink(fd);
            if (err && cap) err[0] = '\0';
            return handle;
        }
        const char *de = dlerror();
        if (de && de[0]) s8_copy_z(s8_from_cstr(de), first_err, sizeof(first_err));
    }

    /* Fallback when /proc/self/fd is absent or memfd is non-executable (vm.memfd_noexec, SELinux). */
    const char *dirs[3];
    i32 dir_count = os_memfile_collect_temp_dirs(dirs);
    char last_err[256];
    last_err[0] = '\0';
    for (i32 i = 0; i < dir_count; i++) {
        char tmp_path[OS_PATH_MAX];
        int tmp_fd = os_memfile_create_temp_in(dirs[i], "fc-dl-", ".so", 0700, 1,
                                               tmp_path, sizeof(tmp_path));
        if (tmp_fd < 0) continue;
        b32 copied = os_fd_copy_to_fd(fd, tmp_fd);
        if (copied && fchmod(tmp_fd, 0700) != 0) copied = 0;
        if (close(tmp_fd) != 0) copied = 0;
        if (!copied) {
            unlink(tmp_path);
            continue;
        }
        handle = dlopen(tmp_path, RTLD_NOW | RTLD_LOCAL);
        unlink(tmp_path);
        if (handle) {
            os_memfile_untrack_unlink(fd);
            if (err && cap) err[0] = '\0';
            return handle;
        }
        const char *de = dlerror();
        if (de && de[0]) s8_copy_z(s8_from_cstr(de), last_err, sizeof(last_err));
    }
    if (err && cap) {
        const char *msg = last_err[0] ? last_err : (first_err[0] ? first_err : "dlopen failed");
        cstr_fmt(err, cap, "%s", msg);
    }
    return NULL;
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

    char tmp_path[OS_PATH_MAX];
    tmp_path[0] = '\0';
    b32 use_tmp = 0;
#if !defined(__linux__)
    if (access("/proc/self/fd", R_OK | X_OK) != 0) use_tmp = 1;
#endif
    if (use_tmp) {
        int tmp_fd = os_memfile_create_temp("fc-sym-", ".so", 0600, 1, tmp_path, sizeof(tmp_path));
        if (tmp_fd < 0) return 0;
        b32 copied = os_fd_copy_to_fd(mod_fd, tmp_fd);
        if (close(tmp_fd) != 0 || !copied) {
            unlink(tmp_path);
            return 0;
        }
    }

    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) < 0) {
        if (use_tmp && tmp_path[0]) unlink(tmp_path);
        return 0;
    }

    char hex_args[32][24];
    for (int i = 0; i < count; i++) {
        cstr_fmt(hex_args[i], sizeof(hex_args[i]), "0x%llx", offsets[i]);
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        if (use_tmp && tmp_path[0]) unlink(tmp_path);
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
        char fd_path[64];
        const char *target_path = tmp_path;
        if (!use_tmp) {
            int sym_fd = dup((int)mod_fd);
            if (sym_fd < 0) _exit(127);
            cstr_fmt(fd_path, sizeof(fd_path), "/proc/self/fd/%d", sym_fd);
            target_path = fd_path;
        }
        char *argv[5 + 32];
        int argc = 0;
        argv[argc++] = "addr2line";
        argv[argc++] = "-f";
        argv[argc++] = "-e";
        argv[argc++] = (char *)target_path;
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
        if (use_tmp && tmp_path[0]) unlink(tmp_path);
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
    if (use_tmp && tmp_path[0]) unlink(tmp_path);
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
    isize raw_len = cstr_len(socket_path);
    if (raw_len <= 0 || (usize)raw_len >= sizeof(address.sun_path)) {
        if ((usize)raw_len >= sizeof(address.sun_path)) {
            os_stderr_fmt("FastC: local socket path too long (%llu >= %llu): %s\n",
                          (u64)raw_len, (u64)sizeof(address.sun_path), socket_path);
        }
        return NULL;
    }
    usize path_len = (usize)raw_len;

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
    isize raw_len = cstr_len(socket_path);
    if (raw_len <= 0 || (usize)raw_len >= sizeof(address.sun_path)) {
        if (err_buf && err_cap > 0) {
            cstr_fmt(err_buf, err_cap, "socket path too long (%llu >= %llu)",
                     (u64)(raw_len > 0 ? raw_len : 0), (u64)sizeof(address.sun_path));
        }
        return NULL;
    }
    usize path_len = (usize)raw_len;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "%s", strerror(errno));
        return NULL;
    }
    struct timeval snd_tv;
    snd_tv.tv_sec = 2;
    snd_tv.tv_usec = 0;
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &snd_tv, sizeof(snd_tv));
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

/* --- Single-Instance Handoff (AF_UNIX + crash-safe flock ownership) --- */

struct OsInstanceServer {
    OsLocalServer *local;
    int            lock_fd;
    OsLocalConn   *client;
    u64            client_since_ns;
    u8             len_hdr[4];
    u32            len_have;
    u32            msg_len;
    u8            *msg;
    u32            msg_got;
};

static b32 instance_slug(const char *app_name, char *out, usize cap) {
    if (!app_name || !app_name[0] || cap < 2) return 0;
    usize w = 0;
    for (usize i = 0; app_name[i] && w + 1 < cap; ++i) {
        char c = app_name[i];
        b32 safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        out[w++] = safe ? c : '_';
    }
    out[w] = '\0';
    return w > 0;
}

static b32 instance_paths(const char *app_name, char *sock_path, usize sock_cap,
                          char *lock_path, usize lock_cap) {
    char slug[64];
    if (!instance_slug(app_name, slug, sizeof(slug))) return 0;
    struct sockaddr_un address;
    usize max_sock = sizeof(address.sun_path);
    if (sock_cap < max_sock) max_sock = sock_cap;

    char dir[OS_PATH_MAX];
    if (os_app_data_dir(slug, dir, sizeof(dir))) {
        usize sn = (usize)cstr_fmt(sock_path, sock_cap, "%s/instance.sock", dir);
        usize ln = (usize)cstr_fmt(lock_path, lock_cap, "%s/instance.lock", dir);
        if (sn > 0 && sn < max_sock && ln > 0 && ln < lock_cap) return 1;
    }

    const char *rt_dir = getenv("XDG_RUNTIME_DIR");
    if (rt_dir && rt_dir[0] == '/') {
        char rt_clean[OS_PATH_MAX];
        s8_copy_z(s8_from_cstr(rt_dir), rt_clean, sizeof(rt_clean));
        usize rn = (usize)cstr_len(rt_clean);
        while (rn > 1 && rt_clean[rn - 1] == '/') rt_clean[--rn] = '\0';
        usize sn = (usize)cstr_fmt(sock_path, sock_cap, "%s/fastc-%s.sock", rt_clean, slug);
        usize ln = (usize)cstr_fmt(lock_path, lock_cap, "%s/fastc-%s.lock", rt_clean, slug);
        if (sn > 0 && sn < max_sock && ln > 0 && ln < lock_cap) return 1;
    }

    u64 uid = (u64)geteuid();
    usize sn = (usize)cstr_fmt(sock_path, sock_cap, "/tmp/fastc-%llu-%s.sock", uid, slug);
    usize ln = (usize)cstr_fmt(lock_path, lock_cap, "/tmp/fastc-%llu-%s.lock", uid, slug);
    return sn > 0 && sn < max_sock && ln > 0 && ln < lock_cap;
}

static void instance_put_len(u8 *dst, u32 len) {
    dst[0] = (u8)(len & 0xFFu);
    dst[1] = (u8)((len >> 8) & 0xFFu);
    dst[2] = (u8)((len >> 16) & 0xFFu);
    dst[3] = (u8)((len >> 24) & 0xFFu);
}

static u32 instance_get_len(const u8 *src) {
    return (u32)src[0] | ((u32)src[1] << 8) | ((u32)src[2] << 16) | ((u32)src[3] << 24);
}

static b32 instance_try_send(const char *sock_path, const void *msg, usize len) {
    char err[128];
    OsLocalConn *conn = os_local_connect(sock_path, err, sizeof(err));
    if (!conn) return 0;
    u8 hdr[4];
    instance_put_len(hdr, (u32)len);
    b32 ok = os_local_write_all(conn, hdr, sizeof(hdr)) &&
             os_local_write_all(conn, msg, len);
    os_local_close(conn);
    return ok;
}

static int instance_lock_open(const char *lock_path, b32 *out_busy) {
    if (out_busy) *out_busy = 0;
    int fd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    for (int tries = 0; tries < 8; ++tries) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) return fd;
        if (errno == EINTR) continue;
        if (errno == EWOULDBLOCK || errno == EAGAIN) {
            if (out_busy) *out_busy = 1;
            close(fd);
            return -1;
        }
        close(fd);
        return -1;
    }
    close(fd);
    return -1;
}

static void instance_client_reset(OsInstanceServer *srv) {
    if (srv->client) {
        os_local_close(srv->client);
        srv->client = NULL;
    }
    srv->client_since_ns = 0;
    srv->len_have = 0;
    srv->msg_len = 0;
    srv->msg_got = 0;
}

int os_instance_try_forward_or_claim(const char *app_name, const void *msg, usize len,
                                     OsInstanceServer **out_server,
                                     char *err_buf, usize err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    if (out_server) *out_server = NULL;
    if (!app_name || !app_name[0] || !msg || len == 0 || len > OS_INSTANCE_MSG_MAX || !out_server) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "invalid_instance_request");
        return OS_INSTANCE_FAILED;
    }
    char sock_path[OS_PATH_MAX];
    char lock_path[OS_PATH_MAX];
    if (!instance_paths(app_name, sock_path, sizeof(sock_path), lock_path, sizeof(lock_path))) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "instance_path_unavailable");
        return OS_INSTANCE_FAILED;
    }
    int lock_fd = -1;
    for (int attempt = 0; attempt < 50; ++attempt) {
        if (attempt > 0) os_sleep_ms(20);
        if (instance_try_send(sock_path, msg, len)) return OS_INSTANCE_FORWARDED;
        b32 busy = 0;
        lock_fd = instance_lock_open(lock_path, &busy);
        if (lock_fd >= 0) break;
        if (!busy) {
            if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "instance_lock_failed");
            return OS_INSTANCE_FAILED;
        }
    }
    if (lock_fd < 0) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "instance_busy_unreachable");
        return OS_INSTANCE_FAILED;
    }

    OsLocalServer *local = os_local_server_open(sock_path, NULL);
    if (!local) {
        (void)flock(lock_fd, LOCK_UN);
        close(lock_fd);
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "instance_listen_failed");
        return OS_INSTANCE_FAILED;
    }
    OsInstanceServer *srv = (OsInstanceServer *)os_mem_calloc(1, sizeof(*srv));
    if (!srv) {
        os_local_server_close(local);
        (void)flock(lock_fd, LOCK_UN);
        close(lock_fd);
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "instance_alloc_failed");
        return OS_INSTANCE_FAILED;
    }
    srv->lock_fd = lock_fd;
    srv->local = local;
    srv->msg = (u8 *)os_mem_alloc(OS_INSTANCE_MSG_MAX);
    if (!srv->msg) {
        os_instance_server_close(srv);
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "instance_alloc_failed");
        return OS_INSTANCE_FAILED;
    }
    *out_server = srv;
    return OS_INSTANCE_OWNER;
}

isize os_instance_server_poll(OsInstanceServer *srv, void *buf, usize cap) {
    if (!srv || !srv->local || !srv->msg) return 0;
    for (u32 pass = 0; pass < 8; ++pass) {
        if (!srv->client) {
            OsLocalConn *conn = os_local_server_accept(srv->local, 0);
            if (!conn) return 0;
            srv->client = conn;
            srv->client_since_ns = os_now_ns();
            srv->len_have = 0;
            srv->msg_len = 0;
            srv->msg_got = 0;
        } else if (srv->client_since_ns != 0 &&
                   (os_now_ns() - srv->client_since_ns) >= 1500000000ull) {
            instance_client_reset(srv);
            continue;
        }
        int fd = srv->client->fd;
        if (srv->len_have < 4) {
            isize n = recv(fd, srv->len_hdr + srv->len_have, 4 - srv->len_have, MSG_DONTWAIT);
            if (n > 0) {
                srv->len_have += (u32)n;
                if (srv->len_have == 4) {
                    u32 len = instance_get_len(srv->len_hdr);
                    if (len == 0 || len > OS_INSTANCE_MSG_MAX) {
                        instance_client_reset(srv);
                        return -1;
                    }
                    srv->msg_len = len;
                }
            } else if (n == 0) {
                instance_client_reset(srv);
                return 0;
            } else if (errno == EINTR) {
                continue;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return 0;
            } else {
                instance_client_reset(srv);
                return 0;
            }
            if (srv->len_have < 4) return 0;
        }
        if (srv->msg_got < srv->msg_len) {
            isize n = recv(fd, srv->msg + srv->msg_got, srv->msg_len - srv->msg_got, MSG_DONTWAIT);
            if (n > 0) {
                srv->msg_got += (u32)n;
            } else if (n == 0) {
                instance_client_reset(srv);
                return 0;
            } else if (errno == EINTR) {
                continue;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return 0;
            } else {
                instance_client_reset(srv);
                return 0;
            }
        }
        if (srv->msg_got == srv->msg_len) {
            isize delivered = (isize)srv->msg_len;
            if (buf && cap >= srv->msg_len) MemoryCopy(buf, srv->msg, srv->msg_len);
            else delivered = -1;
            instance_client_reset(srv);
            return delivered;
        }
    }
    return 0;
}

void os_instance_server_close(OsInstanceServer *srv) {
    if (!srv) return;
    instance_client_reset(srv);
    if (srv->local) {
        os_local_server_close(srv->local);
        srv->local = NULL;
    }
    if (srv->msg) {
        os_mem_free(srv->msg);
        srv->msg = NULL;
    }
    if (srv->lock_fd >= 0) {
        (void)flock(srv->lock_fd, LOCK_UN);
        close(srv->lock_fd);
        srv->lock_fd = -1;
    }
    os_mem_free(srv);
}

/* --- Split-Guest Shared Memory, Framed IPC, Process Supervision & Crash Capture --- */

void os_fd_close(i32 fd) {
    if (fd >= 0) {
        os_memfile_untrack_unlink(fd);
        close(fd);
    }
}

i32 os_shm_create(const char *name, usize size, b32 inheritable) {
    if (!name || !name[0] || size == 0) return -1;
    unsigned int flags = 0;
#ifdef MFD_CLOEXEC
    if (!inheritable) flags |= MFD_CLOEXEC;
#endif
    int fd = os_try_memfd_create(name, flags);
    if (fd < 0) {
        char path[OS_PATH_MAX];
        fd = os_memfile_create_temp("fc-shm-", ".bin", 0600, inheritable ? 0 : 1,
                                    path, sizeof(path));
        if (fd < 0) return -1;
        if (!os_memfile_table_set((i32)fd, path)) {
            unlink(path);
            close(fd);
            return -1;
        }
    }
    if (ftruncate(fd, (off_t)size) != 0) {
        os_memfile_untrack_unlink((i32)fd);
        close(fd);
        return -1;
    }
    return fd;
}

i32 os_shm_open_readonly(i32 rw_fd) {
    if (rw_fd < 0) return -1;
    char proc_path[64];
    cstr_fmt(proc_path, sizeof(proc_path), "/proc/self/fd/%d", rw_fd);
    int fd = open(proc_path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) return fd;
    char path[OS_PATH_MAX];
    b32 tracked = 0;
    if (os_memfile_table_get(rw_fd, path, sizeof(path), &tracked) && tracked) {
        return open(path, O_RDONLY | O_CLOEXEC);
    }
    return -1;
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

static b32 os_poll_deadline_fd(i32 fd, short events, u64 deadline_ns) {
    for (;;) {
        u64 now = os_now_ns();
        if (now >= deadline_ns) return 0;
        struct pollfd f = { .fd = fd, .events = events, .revents = 0 };
        int ms = (int)((deadline_ns - now + 999999ULL) / 1000000ULL);
        int r = poll(&f, 1, ms);
        if (r < 0 && errno == EINTR) continue;
        return r > 0 && (f.revents & events) != 0;
    }
}

b32 os_ipc_write_deadline(i32 fd, const void *buf, usize len, u64 deadline_ns) {
    if (fd < 0) return 0;
    const u8 *p = (const u8 *)buf;
    while (len > 0) {
        if (!os_poll_deadline_fd(fd, POLLOUT, deadline_ns)) return 0;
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
        if (!os_poll_deadline_fd(fd, POLLIN, deadline_ns)) return 0;
        isize n = recv(fd, p, len, MSG_DONTWAIT);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n <= 0) return 0;
        p += (usize)n;
        len -= (usize)n;
    }
    return 1;
}

isize os_ipc_read_some_deadline(i32 fd, void *buf, usize cap, u64 deadline_ns) {
    if (fd < 0 || !buf || cap == 0) return 0;
    for (;;) {
        if (!os_poll_deadline_fd(fd, POLLIN, deadline_ns)) return 0;
        isize n = recv(fd, buf, cap, MSG_DONTWAIT);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        return n;
    }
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

static i64 os_spawn_detached_impl(const char *exe_path, const char *cwd,
                                  const char *const *argv,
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
        if (cwd && cwd[0] && chdir(cwd) != 0) {
            int e = errno;
            isize ignored = write(err_pipe[1], &e, sizeof(e));
            (void)ignored;
            _exit(127);
        }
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

i64 os_spawn_detached(const char *exe_path, const char *const *argv,
                      char *err_buf, usize err_cap) {
    return os_spawn_detached_impl(exe_path, NULL, argv, err_buf, err_cap);
}

i64 os_spawn_detached_cwd(const char *exe_path, const char *cwd,
                          const char *const *argv,
                          char *err_buf, usize err_cap) {
    return os_spawn_detached_impl(exe_path, cwd, argv, err_buf, err_cap);
}

static void os_close_fd_pair_safe(int pair[2]) {
    if (pair[0] >= 0) close(pair[0]);
    if (pair[1] >= 0) close(pair[1]);
    pair[0] = -1;
    pair[1] = -1;
}

static void os_child_report_failure(i32 err_fd, i32 code) {
    isize ignored = write(err_fd, &code, sizeof(code));
    (void)ignored;
    _exit(127);
}

i64 os_child_spawn(const char *const *argv, const char *const *env_kv,
                   i32 *out_stdin_fd, i32 *out_stdout_fd,
                   char *err_buf, usize err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    if (out_stdin_fd) *out_stdin_fd = -1;
    if (out_stdout_fd) *out_stdout_fd = -1;
    if (!argv || !argv[0] || !argv[0][0]) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "missing child argv");
        return -1;
    }
    int stdin_pair[2] = { -1, -1 };
    int stdout_pair[2] = { -1, -1 };
    int err_pipe[2] = { -1, -1 };
    if (out_stdin_fd && socketpair(AF_UNIX, SOCK_STREAM, 0, stdin_pair) != 0) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "socketpair failed: %s", strerror(errno));
        return -1;
    }
    if (out_stdout_fd && socketpair(AF_UNIX, SOCK_STREAM, 0, stdout_pair) != 0) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "socketpair failed: %s", strerror(errno));
        os_close_fd_pair_safe(stdin_pair);
        return -1;
    }
    if (pipe2(err_pipe, O_CLOEXEC) != 0) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "pipe2 failed: %s", strerror(errno));
        os_close_fd_pair_safe(stdin_pair);
        os_close_fd_pair_safe(stdout_pair);
        return -1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        int saved = errno;
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "fork failed: %s", strerror(saved));
        os_close_fd_pair_safe(stdin_pair);
        os_close_fd_pair_safe(stdout_pair);
        os_close_fd_pair_safe(err_pipe);
        return -1;
    }
    if (pid == 0) {
        close(err_pipe[0]);
        (void)setpgid(0, 0);
        if (out_stdin_fd) {
            dup2(stdin_pair[1], STDIN_FILENO);
            close(stdin_pair[0]);
            if (stdin_pair[1] > STDERR_FILENO) close(stdin_pair[1]);
        }
        if (out_stdout_fd) {
            dup2(stdout_pair[1], STDOUT_FILENO);
            close(stdout_pair[0]);
            if (stdout_pair[1] > STDERR_FILENO) close(stdout_pair[1]);
        }
        if (env_kv) {
            for (i32 i = 0; env_kv[i]; ++i) {
                const char *kv = env_kv[i];
                const char *eq = cstr_find_char(kv, '=');
                char key[128];
                if (!eq || eq == kv) os_child_report_failure(err_pipe[1], EINVAL);
                usize key_len = (usize)(eq - kv);
                if (key_len >= sizeof(key)) os_child_report_failure(err_pipe[1], ENAMETOOLONG);
                MemoryCopy(key, kv, key_len);
                key[key_len] = '\0';
                if (setenv(key, eq + 1, 1) != 0) os_child_report_failure(err_pipe[1], errno);
            }
        }
        execvp(argv[0], (char *const *)argv);
        os_child_report_failure(err_pipe[1], errno);
    }
    if (out_stdin_fd) {
        close(stdin_pair[1]);
        *out_stdin_fd = stdin_pair[0];
    }
    if (out_stdout_fd) {
        close(stdout_pair[1]);
        *out_stdout_fd = stdout_pair[0];
    }
    (void)setpgid(pid, pid);
    close(err_pipe[1]);
    int child_errno = 0;
    isize n = 0;
    do {
        n = read(err_pipe[0], &child_errno, sizeof(child_errno));
    } while (n < 0 && errno == EINTR);
    close(err_pipe[0]);
    if (n == (isize)sizeof(child_errno)) {
        if (err_buf && err_cap > 0) {
            cstr_fmt(err_buf, err_cap, "spawn('%s') failed: %s", argv[0], strerror(child_errno));
        }
        if (out_stdin_fd && *out_stdin_fd >= 0) {
            close(*out_stdin_fd);
            *out_stdin_fd = -1;
        }
        if (out_stdout_fd && *out_stdout_fd >= 0) {
            close(*out_stdout_fd);
            *out_stdout_fd = -1;
        }
        kill(pid, SIGKILL);
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        return -1;
    }
    return (i64)pid;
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

void os_child_terminate_group(i64 pid, b32 force_kill) {
    if (pid <= 0) return;
    int signal_number = force_kill ? SIGKILL : SIGTERM;
    kill(-(pid_t)pid, signal_number);
    kill((pid_t)pid, signal_number);
}

b32 os_child_status_ok(i32 status) {
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

void os_reap_orphan_children(void) {
    int st = 0;
    while (waitpid(-1, &st, WNOHANG) > 0) {}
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
#elif defined(__linux__) && defined(__aarch64__)
        if (uctx) {
            const ucontext_t *uc = (const ucontext_t *)uctx;
            info.pc = (uptr)uc->uc_mcontext.pc;
            info.fp = (uptr)uc->uc_mcontext.regs[29];
        }
#elif defined(__linux__) && defined(__riscv)
        if (uctx) {
            const ucontext_t *uc = (const ucontext_t *)uctx;
            info.pc = (uptr)uc->uc_mcontext.__gregs[REG_PC];
            info.fp = (uptr)uc->uc_mcontext.__gregs[REG_S0];
        }
#elif defined(__FreeBSD__) && defined(__x86_64__)
        if (uctx) {
            const ucontext_t *uc = (const ucontext_t *)uctx;
            info.pc = (uptr)uc->uc_mcontext.mc_rip;
            info.fp = (uptr)uc->uc_mcontext.mc_rbp;
        }
#elif defined(__FreeBSD__) && defined(__aarch64__)
        if (uctx) {
            const ucontext_t *uc = (const ucontext_t *)uctx;
            info.pc = (uptr)uc->uc_mcontext.mc_gpregs.gp_elr;
            info.fp = (uptr)uc->uc_mcontext.mc_gpregs.gp_x[29];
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
    char cfg_dir[OS_PATH_MAX];
    if (os_config_dir(cfg_dir, sizeof(cfg_dir))) {
        char cfg[OS_PATH_MAX];
        f32 val = 3.0f;
        if (cstr_fmt(cfg, sizeof(cfg), "%s/kcminputrc", cfg_dir) < sizeof(cfg) &&
            parse_scroll_lines_key(cfg, &val)) {
            return val;
        }
        if (cstr_fmt(cfg, sizeof(cfg), "%s/kdeglobals", cfg_dir) < sizeof(cfg) &&
            parse_scroll_lines_key(cfg, &val)) {
            return val;
        }
    }
    return 3.0f;
}

b32 os_prefers_light_theme(void) {
    const char *env = getenv("FASTC_OS_THEME");
    if (env && env[0]) {
        if (cstr_eq_nocase(env, "light")) return 1;
        if (cstr_eq_nocase(env, "dark")) return 0;
    }
    const char *gtk = getenv("GTK_THEME");
    if (gtk && gtk[0]) {
        s8 g = s8_from_cstr(gtk);
        if (g.len >= 6) {
            s8 tail6 = s8_from_parts(g.data + (g.len - 6), 6);
            if (s8_eq_nocase(tail6, s8_lit(":light")) || s8_eq_nocase(tail6, s8_lit("-light"))) return 1;
        }
        if (g.len >= 5) {
            s8 tail5 = s8_from_parts(g.data + (g.len - 5), 5);
            if (s8_eq_nocase(tail5, s8_lit(":dark")) || s8_eq_nocase(tail5, s8_lit("-dark"))) return 0;
        }
    }
    return 0;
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
    int fd = open(path, O_RDONLY | O_CLOEXEC);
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

/* --- HTTP/HTTPS Client (dlopen libcurl.so.4 with curl CLI fallback) --- */

void os_http_response_free(OsHttpResponse *resp) {
    if (!resp) return;
    if (resp->body) os_mem_free(resp->body);
    resp->body = NULL;
    resp->body_len = 0;
}

typedef struct {
    char scheme[8];
    char host[256];
    u16  port;
    b32  is_https;
} LinuxUrlOrigin;

static b32 linux_url_is_http(const char *url) {
    if (!url) return 0;
    s8 s = s8_from_cstr(url);
    return s8_starts_with_nocase(s, s8("http://")) || s8_starts_with_nocase(s, s8("https://"));
}

static b32 linux_parse_url_origin(const char *url, LinuxUrlOrigin *out) {
    if (!url || !out) return 0;
    MemoryZero(out, sizeof(*out));
    s8 s = s8_from_cstr(url);
    const char *p = url;
    if (s8_starts_with_nocase(s, s8("https://"))) {
        s8_copy_z(s8("https"), out->scheme, sizeof(out->scheme));
        out->port = 443;
        out->is_https = 1;
        p += 8;
    } else if (s8_starts_with_nocase(s, s8("http://"))) {
        s8_copy_z(s8("http"), out->scheme, sizeof(out->scheme));
        out->port = 80;
        out->is_https = 0;
        p += 7;
    } else {
        return 0;
    }
    const char *auth_start = p;
    const char *auth_end = p;
    while (*auth_end && *auth_end != '/' && *auth_end != '?' && *auth_end != '#') {
        if ((u8)*auth_end <= ' ' || (u8)*auth_end == 0x7f) return 0;
        auth_end++;
    }
    if (auth_end == auth_start) return 0;
    const char *at = NULL;
    for (const char *q = auth_start; q < auth_end; q++) {
        if (*q == '@') at = q;
    }
    const char *host_start = at ? (at + 1) : auth_start;
    if (host_start >= auth_end) return 0;
    const char *host_end = host_start;
    const char *port_start = NULL;
    if (*host_start == '[') {
        host_end = host_start + 1;
        while (host_end < auth_end && *host_end != ']') host_end++;
        if (host_end >= auth_end || host_end == host_start + 1) return 0;
        host_end++;
        if (host_end < auth_end) {
            if (*host_end != ':') return 0;
            port_start = host_end + 1;
        }
    } else {
        while (host_end < auth_end && *host_end != ':') host_end++;
        if (host_end < auth_end && *host_end == ':') port_start = host_end + 1;
    }
    usize host_len = (usize)(host_end - host_start);
    if (host_len == 0 || host_len >= sizeof(out->host)) return 0;
    for (usize i = 0; i < host_len; i++) {
        out->host[i] = (char)ascii_lower((u8)host_start[i]);
    }
    out->host[host_len] = '\0';
    if (port_start && port_start < auth_end) {
        u32 port_val = 0;
        for (const char *q = port_start; q < auth_end; q++) {
            if (!ascii_is_digit((u8)*q)) return 0;
            port_val = port_val * 10u + (u32)(*q - '0');
            if (port_val > 65535u) return 0;
        }
        if (port_val == 0) return 0;
        out->port = (u16)port_val;
    }
    return 1;
}

static b32 linux_url_same_origin(const LinuxUrlOrigin *a, const LinuxUrlOrigin *b) {
    if (!a || !b) return 0;
    return a->is_https == b->is_https && a->port == b->port && cstr_eq_nocase(a->host, b->host);
}

static b32 linux_resolve_redirect_url(const char *base_url, const char *location,
                                      char *out, usize cap) {
    if (!base_url || !location || !out || cap == 0) return 0;
    s8 loc = s8_trim(s8_from_cstr(location));
    if (loc.len <= 0) return 0;
    for (isize i = 0; i < loc.len; i++) {
        if (loc.data[i] < ' ' || loc.data[i] == 0x7f) return 0;
    }
    if (s8_starts_with_nocase(loc, s8("http://")) || s8_starts_with_nocase(loc, s8("https://"))) {
        if ((usize)loc.len >= cap) return 0;
        s8_copy_z(loc, out, cap);
        return 1;
    }
    LinuxUrlOrigin base_org;
    if (!linux_parse_url_origin(base_url, &base_org)) return 0;
    const char *scheme_sep = base_org.is_https ? "https://" : "http://";
    isize scheme_len = base_org.is_https ? 8 : 7;
    if (s8_starts_with(loc, s8("//"))) {
        s8 rest = s8_slice(loc, 2, loc.len);
        usize n = cstr_fmt(out, cap, "%s%.*s", scheme_sep, (int)rest.len, (const char *)rest.data);
        return n < cap && linux_url_is_http(out);
    }
    const char *base_auth = base_url + scheme_len;
    const char *path_start = base_auth;
    while (*path_start && *path_start != '/' && *path_start != '?' && *path_start != '#') {
        path_start++;
    }
    isize origin_len = (isize)(path_start - base_url);
    if (loc.data[0] == '/') {
        usize n = cstr_fmt(out, cap, "%.*s%.*s", (int)origin_len, base_url,
                           (int)loc.len, (const char *)loc.data);
        return n < cap && linux_url_is_http(out);
    }
    if (loc.data[0] == '?' || loc.data[0] == '#') {
        const char *q = path_start;
        while (*q && *q != '?' && *q != '#') q++;
        isize prefix_len = (isize)(q - base_url);
        usize n = cstr_fmt(out, cap, "%.*s%.*s", (int)prefix_len, base_url,
                           (int)loc.len, (const char *)loc.data);
        return n < cap && linux_url_is_http(out);
    }
    const char *path_end = path_start;
    while (*path_end && *path_end != '?' && *path_end != '#') path_end++;
    const char *last_slash = path_end;
    while (last_slash > path_start && last_slash[-1] != '/') last_slash--;
    if (last_slash > path_start) {
        isize prefix_len = (isize)(last_slash - base_url);
        usize n = cstr_fmt(out, cap, "%.*s%.*s", (int)prefix_len, base_url,
                           (int)loc.len, (const char *)loc.data);
        return n < cap && linux_url_is_http(out);
    }
    usize n = cstr_fmt(out, cap, "%.*s/%.*s", (int)origin_len, base_url,
                       (int)loc.len, (const char *)loc.data);
    return n < cap && linux_url_is_http(out);
}

static i64 linux_days_from_civil(i64 y, i32 m, i32 d) {
    y -= (m <= 2) ? 1 : 0;
    i64 era = (y >= 0 ? y : y - 399) / 400;
    i64 yoe = y - era * 400;
    i64 mp = (m > 2) ? (m - 3) : (m + 9);
    i64 doy = (153 * mp + 2) / 5 + (d - 1);
    i64 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static i32 linux_parse_http_month(s8 mon) {
    static const char *const names[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    if (mon.len != 3) return 0;
    for (i32 i = 0; i < 12; i++) {
        if (s8_eq_nocase(mon, s8_from_cstr(names[i]))) return i + 1;
    }
    return 0;
}

static i64 linux_parse_http_date(s8 val) {
    /* Parse RFC 7231 IMF-fixdate: "Sun, 06 Nov 1994 08:49:37 GMT" */
    s8 s = s8_trim(val);
    s8_cut_result after_comma = s8_cut(s, ',');
    if (after_comma.ok) s = s8_trim(after_comma.tail);
    isize i = 0;
    if (i >= s.len || !ascii_is_digit(s.data[i])) return 0;
    i32 day = 0;
    while (i < s.len && ascii_is_digit(s.data[i])) {
        day = day * 10 + (i32)(s.data[i] - '0');
        i++;
    }
    while (i < s.len && s.data[i] == ' ') i++;
    if (i + 3 > s.len) return 0;
    i32 month = linux_parse_http_month(s8_slice(s, i, i + 3));
    if (month <= 0) return 0;
    i += 3;
    while (i < s.len && s.data[i] == ' ') i++;
    if (i + 4 > s.len) return 0;
    i32 year = 0;
    for (i32 k = 0; k < 4; k++) {
        if (!ascii_is_digit(s.data[i + k])) return 0;
        year = year * 10 + (i32)(s.data[i + k] - '0');
    }
    i += 4;
    while (i < s.len && s.data[i] == ' ') i++;
    if (i + 8 > s.len) return 0;
    if (!ascii_is_digit(s.data[i]) || !ascii_is_digit(s.data[i + 1]) || s.data[i + 2] != ':' ||
        !ascii_is_digit(s.data[i + 3]) || !ascii_is_digit(s.data[i + 4]) || s.data[i + 5] != ':' ||
        !ascii_is_digit(s.data[i + 6]) || !ascii_is_digit(s.data[i + 7])) {
        return 0;
    }
    i32 hh = (s.data[i] - '0') * 10 + (s.data[i + 1] - '0');
    i32 mm = (s.data[i + 3] - '0') * 10 + (s.data[i + 4] - '0');
    i32 ss = (s.data[i + 6] - '0') * 10 + (s.data[i + 7] - '0');
    if (year < 1970 || year > 9999 || day < 1 || day > 31) return 0;
    static const i32 mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    i32 max_day = mdays[month - 1];
    b32 leap = ((year % 4 == 0) && (year % 100 != 0)) || (year % 400 == 0);
    if (month == 2 && leap) max_day = 29;
    if (day > max_day) return 0;
    if (hh < 0 || hh > 23 || mm < 0 || mm > 59 || ss < 0 || ss > 60) return 0;
    if (ss == 60) ss = 59;
    i64 days = linux_days_from_civil((i64)year, month, day);
    return days * 86400LL + (i64)hh * 3600LL + (i64)mm * 60LL + (i64)ss;
}

static b32 linux_header_is_fc_token(s8 line) {
    s8_cut_result kv = s8_cut(line, ':');
    if (!kv.ok) return 0;
    return s8_eq_nocase(s8_trim(kv.head), s8("X-FC-Token"));
}

static void linux_parse_http_header_line(s8 raw_line, char *location_out, usize loc_cap,
                                         i64 *server_unix_sec) {
    s8 line = s8_trim(raw_line);
    if (line.len <= 0) return;
    if (s8_starts_with_nocase(line, s8("HTTP/"))) {
        if (location_out && loc_cap > 0) location_out[0] = '\0';
        if (server_unix_sec) *server_unix_sec = 0;
        return;
    }
    s8_cut_result kv = s8_cut(line, ':');
    if (!kv.ok) return;
    s8 name = s8_trim(kv.head);
    s8 val = s8_trim(kv.tail);
    if (location_out && loc_cap > 0 && s8_eq_nocase(name, s8("Location"))) {
        if ((usize)val.len >= loc_cap) {
            location_out[0] = '\0';
        } else {
            s8_copy_z(val, location_out, loc_cap);
        }
    } else if (server_unix_sec && s8_eq_nocase(name, s8("Date"))) {
        i64 parsed = linux_parse_http_date(val);
        if (parsed > 0) *server_unix_sec = parsed;
    }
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
    char          location[4096];
    i64           server_unix_sec;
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
        usize need = b->len + n + 1;
        usize next = b->cap ? b->cap * 2 : 16384;
        for (u32 step = 0; step < 64 && next < need; ++step) {
            if (next > (~(usize)0) / 2) {
                next = need;
                break;
            }
            next *= 2;
        }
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

static usize linux_curl_header_cb(char *ptr, usize size, usize nmemb, void *userdata) {
    LinuxHttpBuf *b = (LinuxHttpBuf *)userdata;
    usize n = size * nmemb;
    if (!b || !ptr || n == 0) return n;
    linux_parse_http_header_line(s8_from_parts(ptr, (isize)n),
                                 b->location, sizeof(b->location), &b->server_unix_sec);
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

static void *linux_curl_build_slist(const char *extra_headers, b32 strip_token) {
    if (!extra_headers || !extra_headers[0] ||
        !g_curl_api.slist_append || !g_curl_api.slist_free_all) {
        return NULL;
    }
    void *hdr_list = NULL;
    s8 rem = s8_from_cstr(extra_headers);
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        s8 line = s8_trim(ln.ok ? ln.head : rem);
        rem = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
        if (line.len <= 0) continue;
        if (strip_token && linux_header_is_fc_token(line)) continue;
        char stack_buf[512];
        char *hbuf = stack_buf;
        if ((usize)line.len + 1 > sizeof(stack_buf)) {
            hbuf = (char *)malloc((usize)line.len + 1);
            if (!hbuf) continue;
        }
        s8_copy_z(line, hbuf, (usize)line.len + 1);
        hdr_list = g_curl_api.slist_append(hdr_list, hbuf);
        if (hbuf != stack_buf) free(hbuf);
    }
    return hdr_list;
}

static void linux_curl_config_append_header(OutBuf *cfg, s8 line) {
    out_cstr(cfg, "header = \"");
    for (isize i = 0; i < line.len; i++) {
        u8 ch = line.data[i];
        if (ch == '\r' || ch == '\n') continue;
        if (ch == '\\' || ch == '"') out_char(cfg, '\\');
        out_char(cfg, (char)ch);
    }
    out_cstr(cfg, "\"\n");
}

static b32 linux_curl_cli_exec(const char *const *argv, const char *stdin_cfg, usize stdin_len,
                               u32 timeout_ms, usize max_bytes, volatile i32 *cancel_flag,
                               u8 **out_buf, usize *out_len, i32 *out_exit_code, b32 *out_cancelled) {
    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (out_exit_code) *out_exit_code = -1;
    if (out_cancelled) *out_cancelled = 0;
    if (!argv || !argv[0]) return 0;

    int in_sv[2] = { -1, -1 };
    int out_pipe[2] = { -1, -1 };
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, in_sv) != 0) return 0;
    if (pipe2(out_pipe, O_CLOEXEC | O_NONBLOCK) != 0) {
        close(in_sv[0]);
        close(in_sv[1]);
        return 0;
    }
    fcntl(in_sv[0], F_SETFD, FD_CLOEXEC);
    fcntl(in_sv[1], F_SETFD, FD_CLOEXEC);
    int fl = fcntl(in_sv[1], F_GETFL);
    if (fl >= 0) fcntl(in_sv[1], F_SETFL, fl | O_NONBLOCK);

    pid_t pid = fork();
    if (pid < 0) {
        close(in_sv[0]);
        close(in_sv[1]);
        close(out_pipe[0]);
        close(out_pipe[1]);
        return 0;
    }
    if (pid == 0) {
        close(in_sv[1]);
        close(out_pipe[0]);
        dup2(in_sv[0], STDIN_FILENO);
        if (in_sv[0] > STDERR_FILENO) close(in_sv[0]);
        int dev_null = open("/dev/null", O_WRONLY);
        if (dev_null >= 0) {
            dup2(dev_null, STDERR_FILENO);
            if (dev_null > STDERR_FILENO) close(dev_null);
        }
        dup2(out_pipe[1], STDOUT_FILENO);
        if (out_pipe[1] > STDERR_FILENO) close(out_pipe[1]);
        execvp("curl", (char *const *)argv);
        execv("/usr/local/bin/curl", (char *const *)argv);
        execv("/usr/bin/curl", (char *const *)argv);
        _exit(127);
    }

    close(in_sv[0]);
    close(out_pipe[1]);
    int in_fd = in_sv[1];
    usize in_sent = 0;
    if (!stdin_cfg || stdin_len == 0) {
        close(in_fd);
        in_fd = -1;
    }

    usize capacity = 4096;
    if (max_bytes > 0 && capacity > max_bytes) capacity = max_bytes;
    u8 *buffer = (u8 *)malloc(capacity + 1);
    if (!buffer) {
        if (in_fd >= 0) close(in_fd);
        close(out_pipe[0]);
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return 0;
    }
    usize used = 0;
    i64 deadline = os_now_ms() + (i64)timeout_ms;
    b32 timed_out = 0;
    b32 cancelled = 0;
    b32 truncated = 0;
    b32 stdout_open = 1;

    while (stdout_open || in_fd >= 0) {
        if (cancel_flag && __atomic_load_n(cancel_flag, __ATOMIC_ACQUIRE)) {
            cancelled = 1;
            break;
        }
        i64 remaining = deadline - os_now_ms();
        if (remaining <= 0) {
            timed_out = 1;
            break;
        }
        int wait_ms = (remaining > 50) ? 50 : (int)remaining;
        struct pollfd pfds[2];
        nfds_t nfds = 0;
        int out_idx = -1;
        int in_idx = -1;
        if (stdout_open) {
            out_idx = (int)nfds;
            pfds[nfds].fd = out_pipe[0];
            pfds[nfds].events = POLLIN | POLLHUP | POLLERR;
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (in_fd >= 0) {
            in_idx = (int)nfds;
            pfds[nfds].fd = in_fd;
            pfds[nfds].events = POLLOUT | POLLERR;
            pfds[nfds].revents = 0;
            nfds++;
        }
        int ready = poll(pfds, nfds, wait_ms);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ready == 0) continue;

        if (in_idx >= 0 && (pfds[in_idx].revents & (POLLOUT | POLLERR | POLLHUP))) {
            isize w = send(in_fd, stdin_cfg + in_sent, stdin_len - in_sent, MSG_NOSIGNAL);
            if (w > 0) {
                in_sent += (usize)w;
                if (in_sent >= stdin_len) {
                    close(in_fd);
                    in_fd = -1;
                }
            } else if (w == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) {
                close(in_fd);
                in_fd = -1;
            }
        }
        if (out_idx >= 0 && (pfds[out_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
            u8 chunk[8192];
            isize n = read(out_pipe[0], chunk, sizeof(chunk));
            if (n < 0) {
                if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
                stdout_open = 0;
            } else if (n == 0) {
                stdout_open = 0;
            } else if (!truncated) {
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
    }
    if (in_fd >= 0) close(in_fd);
    close(out_pipe[0]);

    int status = 0;
    if (timed_out || cancelled) {
        kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        free(buffer);
        if (out_cancelled) *out_cancelled = cancelled;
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

static b32 linux_is_redirect_status(i32 code) {
    return code == 301 || code == 302 || code == 303 || code == 307 || code == 308;
}

static usize linux_parse_http_response_headers(const u8 *raw, usize msg_len,
                                               char *location_out, usize loc_cap,
                                               i64 *server_unix_sec) {
    if (location_out && loc_cap > 0) location_out[0] = '\0';
    if (server_unix_sec) *server_unix_sec = 0;
    usize pos = 0;
    while (pos < msg_len) {
        s8 rem = s8_from_parts(raw + pos, (isize)(msg_len - pos));
        if (!s8_starts_with_nocase(rem, s8("HTTP/"))) break;
        usize hdr_end = msg_len;
        usize sep_len = 0;
        for (usize i = pos; i + 1 < msg_len; i++) {
            if (raw[i] == '\n' && raw[i + 1] == '\n') {
                hdr_end = i;
                sep_len = 2;
                break;
            }
            if (i + 3 < msg_len && raw[i] == '\r' && raw[i + 1] == '\n' &&
                raw[i + 2] == '\r' && raw[i + 3] == '\n') {
                hdr_end = i;
                sep_len = 4;
                break;
            }
        }
        if (sep_len == 0) break;
        i32 block_status = 0;
        s8 block = s8_from_parts(raw + pos, (isize)(hdr_end - pos));
        s8_cut_result first = s8_cut(block, '\n');
        s8 status_line = s8_trim(first.ok ? first.head : block);
        s8_cut_result after_ver = s8_cut(status_line, ' ');
        if (after_ver.ok) {
            block_status = (i32)cstr_parse_i64_prefix((const char *)s8_trim(after_ver.tail).data, NULL);
        }
        s8 cur = block;
        while (cur.len > 0) {
            s8_cut_result ln = s8_cut(cur, '\n');
            s8 line = ln.ok ? ln.head : cur;
            cur = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
            linux_parse_http_header_line(line, location_out, loc_cap, server_unix_sec);
        }
        pos = hdr_end + sep_len;
        if (block_status >= 100 && block_status < 200) continue;
        break;
    }
    return pos;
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
    char current_url[4096];
    if ((usize)cstr_len(req->url) >= sizeof(current_url)) {
        cstr_fmt(resp->err, sizeof(resp->err), "URL too long");
        return 0;
    }
    s8_copy_z(s8_from_cstr(req->url), current_url, sizeof(current_url));
    LinuxUrlOrigin orig_origin;
    if (!linux_parse_url_origin(current_url, &orig_origin)) {
        cstr_fmt(resp->err, sizeof(resp->err), "Invalid HTTP/HTTPS URL");
        return 0;
    }
    b32 strip_token = 0;
    i64 deadline_ms = os_now_ms() + (i64)timeout_ms;

    if (linux_curl_load()) {
        void *c = g_curl_api.easy_init();
        if (!c) {
            cstr_fmt(resp->err, sizeof(resp->err), "libcurl init failed");
            return 0;
        }
        /* libcurl option constants (stable ABI across libcurl 7.32+/8.x). */
        enum {
            FC_CURLOPT_WRITEDATA        = 10001,
            FC_CURLOPT_URL              = 10002,
            FC_CURLOPT_RANGE            = 10007,
            FC_CURLOPT_USERAGENT        = 10018,
            FC_CURLOPT_HTTPHEADER       = 10023,
            FC_CURLOPT_HEADERDATA       = 10029,
            FC_CURLOPT_NOPROGRESS       = 43,
            FC_CURLOPT_FOLLOWLOCATION   = 52,
            FC_CURLOPT_NOSIGNAL         = 99,
            FC_CURLOPT_TIMEOUT_MS       = 155,
            FC_CURLOPT_CONNECTTIMEOUT   = 156,
            FC_CURLOPT_PROTOCOLS        = 181,
            FC_CURLOPT_REDIR_PROTOCOLS  = 182,
            FC_CURLOPT_WRITEFUNCTION    = 20011,
            FC_CURLOPT_HEADERFUNCTION   = 20079,
            FC_CURLOPT_XFERINFOFUNCTION = 20219,
            FC_CURLOPT_XFERINFODATA     = 10057,
            FC_CURLINFO_EFFECTIVE_URL   = 0x100001,
            FC_CURLINFO_RESPONSE_CODE   = 0x200002,
        };
        isize protos = 3; /* HTTP (1) | HTTPS (2) */
        for (i32 hop = 0; hop <= 8; hop++) {
            if (req->cancel_flag && __atomic_load_n(req->cancel_flag, __ATOMIC_ACQUIRE)) {
                g_curl_api.easy_cleanup(c);
                resp->cancelled = 1;
                cstr_fmt(resp->err, sizeof(resp->err), "Download cancelled");
                return 0;
            }
            i64 rem_ms = deadline_ms - os_now_ms();
            if (rem_ms <= 0) {
                g_curl_api.easy_cleanup(c);
                cstr_fmt(resp->err, sizeof(resp->err), "HTTP request timed out");
                return 0;
            }
            LinuxHttpBuf hb;
            MemoryZero(&hb, sizeof(hb));
            hb.max_bytes = max_bytes;
            hb.cancel_flag = req->cancel_flag;
            hb.on_progress = req->on_progress;
            hb.progress_ctx = req->progress_ctx;

            g_curl_api.easy_setopt(c, FC_CURLOPT_URL, current_url);
            g_curl_api.easy_setopt(c, FC_CURLOPT_USERAGENT, "FastC-Updater/1.0");
            g_curl_api.easy_setopt(c, FC_CURLOPT_FOLLOWLOCATION, (isize)0);
            g_curl_api.easy_setopt(c, FC_CURLOPT_NOSIGNAL, (isize)1);
            g_curl_api.easy_setopt(c, FC_CURLOPT_TIMEOUT_MS, (isize)rem_ms);
            g_curl_api.easy_setopt(c, FC_CURLOPT_CONNECTTIMEOUT, (isize)(rem_ms < 8000 ? rem_ms : 8000));
            g_curl_api.easy_setopt(c, FC_CURLOPT_PROTOCOLS, protos);
            g_curl_api.easy_setopt(c, FC_CURLOPT_REDIR_PROTOCOLS, protos);
            g_curl_api.easy_setopt(c, FC_CURLOPT_WRITEFUNCTION, linux_curl_write_cb);
            g_curl_api.easy_setopt(c, FC_CURLOPT_WRITEDATA, &hb);
            g_curl_api.easy_setopt(c, FC_CURLOPT_HEADERFUNCTION, linux_curl_header_cb);
            g_curl_api.easy_setopt(c, FC_CURLOPT_HEADERDATA, &hb);
            g_curl_api.easy_setopt(c, FC_CURLOPT_NOPROGRESS, (isize)0);
            g_curl_api.easy_setopt(c, FC_CURLOPT_XFERINFOFUNCTION, linux_curl_xferinfo_cb);
            g_curl_api.easy_setopt(c, FC_CURLOPT_XFERINFODATA, &hb);
            if (req->range_header && req->range_header[0]) {
                const char *r = req->range_header;
                if (cstr_starts_with(r, "bytes=")) r += 6;
                g_curl_api.easy_setopt(c, FC_CURLOPT_RANGE, r);
            }
            void *hdr_list = linux_curl_build_slist(req->extra_headers, strip_token);
            g_curl_api.easy_setopt(c, FC_CURLOPT_HTTPHEADER, hdr_list);

            i32 rc = g_curl_api.easy_perform(c);
            isize http_code = 0;
            g_curl_api.easy_getinfo(c, FC_CURLINFO_RESPONSE_CODE, &http_code);
            const char *eff_url = NULL;
            g_curl_api.easy_getinfo(c, FC_CURLINFO_EFFECTIVE_URL, &eff_url);
            if (eff_url && eff_url[0]) {
                s8_copy_z(s8_from_cstr(eff_url), resp->effective_url, sizeof(resp->effective_url));
            } else {
                s8_copy_z(s8_from_cstr(current_url), resp->effective_url, sizeof(resp->effective_url));
            }
            resp->server_unix_sec = hb.server_unix_sec;
            resp->status_code = (i32)http_code;
            resp->cancelled = hb.cancelled;
            if (hdr_list && g_curl_api.slist_free_all) g_curl_api.slist_free_all(hdr_list);

            if (rc != 0) {
                g_curl_api.easy_cleanup(c);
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

            if (linux_is_redirect_status(resp->status_code)) {
                if (hb.buf) os_mem_free(hb.buf);
                if (!hb.location[0]) {
                    g_curl_api.easy_cleanup(c);
                    cstr_fmt(resp->err, sizeof(resp->err), "Redirect Location missing or too long");
                    return 0;
                }
                if (hop >= 8) {
                    g_curl_api.easy_cleanup(c);
                    cstr_fmt(resp->err, sizeof(resp->err), "Too many HTTP redirects");
                    return 0;
                }
                char next_url[4096];
                if (!linux_resolve_redirect_url(current_url, hb.location, next_url, sizeof(next_url))) {
                    g_curl_api.easy_cleanup(c);
                    cstr_fmt(resp->err, sizeof(resp->err), "Invalid redirect URL");
                    return 0;
                }
                LinuxUrlOrigin cur_org;
                LinuxUrlOrigin next_org;
                if (!linux_parse_url_origin(current_url, &cur_org) ||
                    !linux_parse_url_origin(next_url, &next_org)) {
                    g_curl_api.easy_cleanup(c);
                    cstr_fmt(resp->err, sizeof(resp->err), "Invalid redirect URL");
                    return 0;
                }
                if (cur_org.is_https && !next_org.is_https) {
                    g_curl_api.easy_cleanup(c);
                    cstr_fmt(resp->err, sizeof(resp->err), "Blocked HTTPS to HTTP redirect downgrade");
                    return 0;
                }
                if (!linux_url_same_origin(&orig_origin, &next_org)) {
                    strip_token = 1;
                }
                s8_copy_z(s8_from_cstr(next_url), current_url, sizeof(current_url));
                continue;
            }

            g_curl_api.easy_cleanup(c);
            if (!hb.buf) hb.buf = (u8 *)os_mem_calloc(1, 1);
            resp->body = hb.buf;
            resp->body_len = hb.len;
            return 1;
        }
        g_curl_api.easy_cleanup(c);
        cstr_fmt(resp->err, sizeof(resp->err), "Too many HTTP redirects");
        return 0;
    }

    /* Fallback: curl CLI via PATH (with /usr/local/bin/curl and /usr/bin/curl fallbacks).
     * Headers are passed on stdin via `-K -` so tokens never appear in /proc/<pid>/cmdline. */
    for (i32 hop = 0; hop <= 8; hop++) {
        if (req->cancel_flag && __atomic_load_n(req->cancel_flag, __ATOMIC_ACQUIRE)) {
            resp->cancelled = 1;
            cstr_fmt(resp->err, sizeof(resp->err), "Download cancelled");
            return 0;
        }
        i64 rem_ms = deadline_ms - os_now_ms();
        if (rem_ms <= 0) {
            cstr_fmt(resp->err, sizeof(resp->err), "HTTP request timed out");
            return 0;
        }
        char max_time_s[32];
        cstr_fmt(max_time_s, sizeof(max_time_s), "%u", (u32)((rem_ms + 999) / 1000));
        OutBuf cfg;
        out_init(&cfg, 256);
        if (req->extra_headers && req->extra_headers[0]) {
            s8 rem = s8_from_cstr(req->extra_headers);
            while (rem.len > 0) {
                s8_cut_result ln = s8_cut(rem, '\n');
                s8 line = s8_trim(ln.ok ? ln.head : rem);
                rem = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
                if (line.len <= 0) continue;
                if (strip_token && linux_header_is_fc_token(line)) continue;
                linux_curl_config_append_header(&cfg, line);
            }
        }
        const char *argv[20];
        int n = 0;
        argv[n++] = "curl";
        argv[n++] = "-sS";
        argv[n++] = "-i";
        argv[n++] = "--no-location";
        argv[n++] = "--max-time";
        argv[n++] = max_time_s;
        argv[n++] = "--proto";
        argv[n++] = "=http,https";
        argv[n++] = "-K";
        argv[n++] = "-";
        char range_arg[64];
        if (req->range_header && req->range_header[0]) {
            const char *r = req->range_header;
            if (cstr_starts_with(r, "bytes=")) r += 6;
            cstr_fmt(range_arg, sizeof(range_arg), "%s", r);
            argv[n++] = "-r";
            argv[n++] = range_arg;
        }
        argv[n++] = "-w";
        argv[n++] = "\n%{http_code}";
        argv[n++] = current_url;
        argv[n++] = NULL;

        u8 *raw = NULL;
        usize raw_len = 0;
        i32 ec = -1;
        b32 cancelled = 0;
        usize cap_with_hdrs = (max_bytes > 0 && max_bytes < (usize)(~(usize)0) - 65536u)
            ? (max_bytes + 65536u) : max_bytes;
        b32 ok = linux_curl_cli_exec(argv, cfg.data, cfg.len, (u32)rem_ms + 2000u,
                                     cap_with_hdrs, req->cancel_flag,
                                     &raw, &raw_len, &ec, &cancelled);
        out_free(&cfg);
        if (!ok || ec != 0) {
            os_mem_free(raw);
            resp->cancelled = cancelled;
            if (cancelled) {
                cstr_fmt(resp->err, sizeof(resp->err), "Download cancelled");
            } else {
                cstr_fmt(resp->err, sizeof(resp->err), "curl fallback failed (exit %d)", ec);
            }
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
        usize msg_len = sep - 1;
        char location[4096];
        i64 server_unix_sec = 0;
        usize body_off = linux_parse_http_response_headers(raw, msg_len,
                                                           location, sizeof(location),
                                                           &server_unix_sec);
        s8_copy_z(s8_from_cstr(current_url), resp->effective_url, sizeof(resp->effective_url));
        resp->status_code = (i32)code;
        resp->server_unix_sec = server_unix_sec;

        if (linux_is_redirect_status(resp->status_code)) {
            os_mem_free(raw);
            if (!location[0]) {
                cstr_fmt(resp->err, sizeof(resp->err), "Redirect Location missing or too long");
                return 0;
            }
            if (hop >= 8) {
                cstr_fmt(resp->err, sizeof(resp->err), "Too many HTTP redirects");
                return 0;
            }
            char next_url[4096];
            if (!linux_resolve_redirect_url(current_url, location, next_url, sizeof(next_url))) {
                cstr_fmt(resp->err, sizeof(resp->err), "Invalid redirect URL");
                return 0;
            }
            LinuxUrlOrigin cur_org;
            LinuxUrlOrigin next_org;
            if (!linux_parse_url_origin(current_url, &cur_org) ||
                !linux_parse_url_origin(next_url, &next_org)) {
                cstr_fmt(resp->err, sizeof(resp->err), "Invalid redirect URL");
                return 0;
            }
            if (cur_org.is_https && !next_org.is_https) {
                cstr_fmt(resp->err, sizeof(resp->err), "Blocked HTTPS to HTTP redirect downgrade");
                return 0;
            }
            if (!linux_url_same_origin(&orig_origin, &next_org)) {
                strip_token = 1;
            }
            s8_copy_z(s8_from_cstr(next_url), current_url, sizeof(current_url));
            continue;
        }

        usize body_len = (body_off <= msg_len) ? (msg_len - body_off) : 0;
        if (body_len > max_bytes) {
            os_mem_free(raw);
            cstr_fmt(resp->err, sizeof(resp->err), "Response exceeded size limit");
            return 0;
        }
        if (body_off > 0 && body_len > 0) memmove(raw, raw + body_off, body_len);
        raw[body_len] = '\0';
        resp->body = raw;
        resp->body_len = body_len;
        return 1;
    }
    cstr_fmt(resp->err, sizeof(resp->err), "Too many HTTP redirects");
    return 0;
}

/* --- TCP Server Sockets (Linux / FreeBSD, IPv4 + IPv6 Dual-Stack) --- */

struct OsTcpServer {
    volatile i32 listen_fd;
    u16          bound_port;
};

struct OsTcpConn {
    i32 fd;
};

static int linux_tcp_try_bind(const char *host, u16 port, int family, b32 dual_stack,
                              u16 *out_port, char *err_buf, usize err_cap) {
    char port_s[16];
    cstr_fmt(port_s, sizeof(port_s), "%u", (u32)port);
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = family;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    struct addrinfo *res = NULL;
    int gai_rc = getaddrinfo(host, port_s, &hints, &res);
    if (gai_rc != 0 || !res) {
        if (err_buf && err_cap > 0) {
            cstr_fmt(err_buf, err_cap, "Invalid bind IP '%s': %s",
                     host ? host : "*", gai_strerror(gai_rc));
        }
        return -1;
    }
    int bound_fd = -1;
    int last_errno = 0;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        int fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) {
            last_errno = errno;
            continue;
        }
        int opt = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
        if (ai->ai_family == AF_INET6 && dual_stack) {
            int v6only = 0;
            setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only));
        }
        if (bind(fd, ai->ai_addr, ai->ai_addrlen) != 0) {
            last_errno = errno;
            close(fd);
            continue;
        }
        if (listen(fd, 32) != 0) {
            last_errno = errno;
            close(fd);
            continue;
        }
        struct sockaddr_storage actual;
        socklen_t alen = sizeof(actual);
        u16 actual_port = port;
        if (getsockname(fd, (struct sockaddr *)&actual, &alen) == 0) {
            if (actual.ss_family == AF_INET) {
                actual_port = ntohs(((const struct sockaddr_in *)&actual)->sin_port);
            } else if (actual.ss_family == AF_INET6) {
                actual_port = ntohs(((const struct sockaddr_in6 *)&actual)->sin6_port);
            }
        }
        if (out_port) *out_port = actual_port;
        bound_fd = fd;
        break;
    }
    freeaddrinfo(res);
    if (bound_fd < 0 && err_buf && err_cap > 0) {
        cstr_fmt(err_buf, err_cap, "bind :%u failed: %s", (u32)port, strerror(last_errno));
    }
    return bound_fd;
}

OsTcpServer *os_tcp_listen(const char *bind_ip, u16 port, char *err_buf, usize err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    int fd = -1;
    u16 actual_port = port;
    if (!bind_ip || !bind_ip[0]) {
        fd = linux_tcp_try_bind("::", port, AF_INET6, 1, &actual_port, err_buf, err_cap);
        if (fd < 0) {
            if (err_buf && err_cap > 0) err_buf[0] = '\0';
            fd = linux_tcp_try_bind("0.0.0.0", port, AF_INET, 0, &actual_port, err_buf, err_cap);
        }
    } else {
        char host_buf[128];
        s8 raw = s8_trim(s8_from_cstr(bind_ip));
        if (raw.len >= 2 && raw.data[0] == '[' && raw.data[raw.len - 1] == ']') {
            raw = s8_slice(raw, 1, raw.len - 1);
        }
        if (raw.len <= 0 || (usize)raw.len >= sizeof(host_buf)) {
            if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Invalid bind IP: %s", bind_ip);
            return NULL;
        }
        s8_copy_z(raw, host_buf, sizeof(host_buf));
        b32 is_any_v6 = cstr_eq(host_buf, "::");
        fd = linux_tcp_try_bind(host_buf, port, AF_UNSPEC, is_any_v6, &actual_port, err_buf, err_cap);
    }
    if (fd < 0) return NULL;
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
    struct sockaddr_storage peer;
    socklen_t plen = sizeof(peer);
    int cfd = accept4(lfd, (struct sockaddr *)&peer, &plen, SOCK_CLOEXEC);
    if (cfd < 0) return NULL;
    if (peer_ip_out && peer_cap > 0) {
        if (peer.ss_family == AF_INET) {
            const struct sockaddr_in *s4 = (const struct sockaddr_in *)&peer;
            inet_ntop(AF_INET, &s4->sin_addr, peer_ip_out, (socklen_t)peer_cap);
        } else if (peer.ss_family == AF_INET6) {
            const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)&peer;
            if (IN6_IS_ADDR_V4MAPPED(&s6->sin6_addr)) {
                struct in_addr v4;
                memcpy(&v4, &s6->sin6_addr.s6_addr[12], 4);
                inet_ntop(AF_INET, &v4, peer_ip_out, (socklen_t)peer_cap);
            } else {
                inet_ntop(AF_INET6, &s6->sin6_addr, peer_ip_out, (socklen_t)peer_cap);
            }
        }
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
    b32 ok = 0;
    if (fd >= 0) {
        struct sockaddr_in dst;
        memset(&dst, 0, sizeof(dst));
        dst.sin_family = AF_INET;
        dst.sin_port = htons(53);
        inet_pton(AF_INET, "8.8.8.8", &dst.sin_addr);
        if (connect(fd, (struct sockaddr *)&dst, sizeof(dst)) == 0) {
            struct sockaddr_in local;
            socklen_t llen = sizeof(local);
            if (getsockname(fd, (struct sockaddr *)&local, &llen) == 0) {
                if (inet_ntop(AF_INET, &local.sin_addr, out, (socklen_t)cap) != NULL &&
                    out[0] && !cstr_eq(out, "0.0.0.0") && !cstr_eq(out, "127.0.0.1")) {
                    ok = 1;
                }
            }
        }
        close(fd);
    }
    if (ok) return 1;

    /* Offline fallback: enumerate active non-loopback interfaces via getifaddrs(). */
    struct ifaddrs *ifas = NULL;
    if (getifaddrs(&ifas) != 0 || !ifas) return 0;
    char link_local_v4[INET_ADDRSTRLEN];
    link_local_v4[0] = '\0';
    char global_v6[INET6_ADDRSTRLEN];
    global_v6[0] = '\0';
    for (struct ifaddrs *ifa = ifas; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr) continue;
        if ((ifa->ifa_flags & IFF_UP) == 0 || (ifa->ifa_flags & IFF_LOOPBACK) != 0) continue;
        if (ifa->ifa_addr->sa_family == AF_INET) {
            const struct sockaddr_in *s4 = (const struct sockaddr_in *)ifa->ifa_addr;
            u32 addr_h = ntohl(s4->sin_addr.s_addr);
            if (addr_h == 0 || (addr_h >> 24) == 127u) continue;
            if ((addr_h >> 16) == 0xa9feu) {
                if (!link_local_v4[0]) {
                    inet_ntop(AF_INET, &s4->sin_addr, link_local_v4, sizeof(link_local_v4));
                }
                continue;
            }
            if (inet_ntop(AF_INET, &s4->sin_addr, out, (socklen_t)cap) != NULL) {
                ok = 1;
                break;
            }
        } else if (ifa->ifa_addr->sa_family == AF_INET6 && !global_v6[0]) {
            const struct sockaddr_in6 *s6 = (const struct sockaddr_in6 *)ifa->ifa_addr;
            if (IN6_IS_ADDR_UNSPECIFIED(&s6->sin6_addr) ||
                IN6_IS_ADDR_LOOPBACK(&s6->sin6_addr) ||
                IN6_IS_ADDR_LINKLOCAL(&s6->sin6_addr) ||
                IN6_IS_ADDR_MULTICAST(&s6->sin6_addr)) {
                continue;
            }
            inet_ntop(AF_INET6, &s6->sin6_addr, global_v6, sizeof(global_v6));
        }
    }
    freeifaddrs(ifas);
    if (!ok && link_local_v4[0] && (usize)cstr_len(link_local_v4) < cap) {
        s8_copy_z(s8_from_cstr(link_local_v4), out, cap);
        ok = 1;
    }
    if (!ok && global_v6[0] && (usize)cstr_len(global_v6) < cap) {
        s8_copy_z(s8_from_cstr(global_v6), out, cap);
        ok = 1;
    }
    return ok;
}

/* ---- Native OS File / Folder Picker Dialogs (Linux: zenity / kdialog / yad, fallback to built-in) ---- */

static b32 linux_find_exe_in_path(const char *name, char *out, usize cap) {
    if (!name || !name[0] || !out || cap == 0) return 0;
    const char *path_env = getenv("PATH");
    if (!path_env || !path_env[0]) path_env = "/usr/local/bin:/usr/bin:/bin";
    s8 rem = s8_from_cstr(path_env);
    for (u32 iter = 0u; iter < 128u && rem.len > 0; ++iter) {
        s8_cut_result c = s8_cut(rem, ':');
        s8 dir = c.ok ? c.head : rem;
        rem = c.ok ? c.tail : s8_from_parts(NULL, 0);
        if (dir.len <= 0) continue;
        char dir_z[OS_PATH_MAX];
        if ((usize)dir.len >= sizeof(dir_z)) continue;
        s8_copy_z(dir, dir_z, sizeof(dir_z));
        if (cstr_fmt(out, cap, "%s/%s", dir_z, name) < cap && access(out, X_OK) == 0) {
            return 1;
        }
    }
    return 0;
}

static OsPickResult linux_run_picker_cmd(const char *exe, const char *const *argv,
                                         char *out_path, usize out_cap) {
    int pfd[2];
    if (pipe(pfd) != 0) return OS_PICK_UNAVAILABLE;
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return OS_PICK_UNAVAILABLE;
    }
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        execv(exe, (char *const *)argv);
        _exit(127);
    }
    close(pfd[1]);
    char buf[OS_PATH_MAX];
    usize got = 0u;
    for (u32 iter = 0u; iter < 4096u && got + 1u < sizeof(buf); ++iter) {
        isize n = read(pfd[0], buf + got, sizeof(buf) - 1u - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        got += (usize)n;
    }
    close(pfd[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(status)) return OS_PICK_CANCELLED;
    int code = WEXITSTATUS(status);
    if (code == 127) return OS_PICK_UNAVAILABLE;
    if (code != 0) return OS_PICK_CANCELLED;
    while (got > 0u && (buf[got - 1u] == '\n' || buf[got - 1u] == '\r')) got--;
    buf[got] = '\0';
    if (got == 0u || got >= out_cap) return OS_PICK_CANCELLED;
    s8_copy_z(s8_from_parts(buf, (isize)got), out_path, out_cap);
    return OS_PICK_SELECTED;
}

static b32 linux_native_picker_allowed(void) {
    char env[16];
    if (os_env_get("FASTC_NATIVE_PICKER", env, sizeof(env)) && env[0] == '0') return 0;
    const char *disp = getenv("DISPLAY");
    const char *way  = getenv("WAYLAND_DISPLAY");
    if ((!disp || !disp[0]) && (!way || !way[0])) return 0;
    return 1;
}

static void linux_build_space_patterns(const char *semicolon_exts, char *out, usize cap) {
    if (!out || cap == 0u) return;
    out[0] = '\0';
    if (!semicolon_exts || !semicolon_exts[0]) return;
    usize pos = 0u;
    for (const char *p = semicolon_exts; *p && pos + 2u < cap; ++p) {
        char c = (*p == ';') ? ' ' : *p;
        out[pos++] = c;
    }
    out[pos] = '\0';
}

OsPickResult os_pick_folder_dialog(const char *title, const char *start_dir,
                                   char *out_path, usize out_cap) {
    if (!out_path || out_cap == 0u) return OS_PICK_UNAVAILABLE;
    out_path[0] = '\0';
    if (!linux_native_picker_allowed()) return OS_PICK_UNAVAILABLE;

    const char *ttl = (title && title[0]) ? title : "Select Folder";
    char start_slash[OS_PATH_MAX];
    start_slash[0] = '\0';
    if (start_dir && start_dir[0]) {
        usize slen = cstr_len(start_dir);
        if (slen > 0u && start_dir[slen - 1u] == '/') {
            s8_copy_z(s8_from_cstr(start_dir), start_slash, sizeof(start_slash));
        } else {
            cstr_fmt(start_slash, sizeof(start_slash), "%s/", start_dir);
        }
    }

    char exe[OS_PATH_MAX];
    if (linux_find_exe_in_path("zenity", exe, sizeof(exe))) {
        char arg_title[256];
        char arg_file[OS_PATH_MAX + 16];
        cstr_fmt(arg_title, sizeof(arg_title), "--title=%s", ttl);
        const char *argv[8];
        i32 n = 0;
        argv[n++] = exe;
        argv[n++] = "--file-selection";
        argv[n++] = "--directory";
        argv[n++] = arg_title;
        if (start_slash[0]) {
            cstr_fmt(arg_file, sizeof(arg_file), "--filename=%s", start_slash);
            argv[n++] = arg_file;
        }
        argv[n] = NULL;
        return linux_run_picker_cmd(exe, argv, out_path, out_cap);
    }
    if (linux_find_exe_in_path("kdialog", exe, sizeof(exe))) {
        const char *argv[8];
        i32 n = 0;
        argv[n++] = exe;
        argv[n++] = "--title";
        argv[n++] = ttl;
        argv[n++] = "--getexistingdirectory";
        argv[n++] = (start_dir && start_dir[0]) ? start_dir : ".";
        argv[n] = NULL;
        return linux_run_picker_cmd(exe, argv, out_path, out_cap);
    }
    if (linux_find_exe_in_path("yad", exe, sizeof(exe))) {
        char arg_title[256];
        char arg_file[OS_PATH_MAX + 16];
        cstr_fmt(arg_title, sizeof(arg_title), "--title=%s", ttl);
        const char *argv[8];
        i32 n = 0;
        argv[n++] = exe;
        argv[n++] = "--file";
        argv[n++] = "--directory";
        argv[n++] = arg_title;
        if (start_slash[0]) {
            cstr_fmt(arg_file, sizeof(arg_file), "--filename=%s", start_slash);
            argv[n++] = arg_file;
        }
        argv[n] = NULL;
        return linux_run_picker_cmd(exe, argv, out_path, out_cap);
    }
    return OS_PICK_UNAVAILABLE;
}

OsPickResult os_pick_file_dialog(const char *title, const char *start_dir,
                                 const char *filter_name, const char *filter_exts,
                                 char *out_path, usize out_cap) {
    if (!out_path || out_cap == 0u) return OS_PICK_UNAVAILABLE;
    out_path[0] = '\0';
    if (!linux_native_picker_allowed()) return OS_PICK_UNAVAILABLE;

    const char *ttl = (title && title[0]) ? title : "Select File";
    char start_slash[OS_PATH_MAX];
    start_slash[0] = '\0';
    if (start_dir && start_dir[0]) {
        usize slen = cstr_len(start_dir);
        if (slen > 0u && start_dir[slen - 1u] == '/') {
            s8_copy_z(s8_from_cstr(start_dir), start_slash, sizeof(start_slash));
        } else {
            cstr_fmt(start_slash, sizeof(start_slash), "%s/", start_dir);
        }
    }

    char pats[128];
    linux_build_space_patterns(filter_exts, pats, sizeof(pats));
    char exe[OS_PATH_MAX];
    if (linux_find_exe_in_path("zenity", exe, sizeof(exe))) {
        char arg_title[256];
        char arg_file[OS_PATH_MAX + 16];
        char arg_flt[256];
        cstr_fmt(arg_title, sizeof(arg_title), "--title=%s", ttl);
        const char *argv[10];
        i32 n = 0;
        argv[n++] = exe;
        argv[n++] = "--file-selection";
        argv[n++] = arg_title;
        if (start_slash[0]) {
            cstr_fmt(arg_file, sizeof(arg_file), "--filename=%s", start_slash);
            argv[n++] = arg_file;
        }
        if (filter_name && filter_name[0] && pats[0]) {
            cstr_fmt(arg_flt, sizeof(arg_flt), "--file-filter=%s | %s", filter_name, pats);
            argv[n++] = arg_flt;
            argv[n++] = "--file-filter=All Files | *";
        }
        argv[n] = NULL;
        return linux_run_picker_cmd(exe, argv, out_path, out_cap);
    }
    if (linux_find_exe_in_path("kdialog", exe, sizeof(exe))) {
        char arg_flt[256];
        const char *argv[8];
        i32 n = 0;
        argv[n++] = exe;
        argv[n++] = "--title";
        argv[n++] = ttl;
        argv[n++] = "--getopenfilename";
        argv[n++] = (start_dir && start_dir[0]) ? start_dir : ".";
        if (filter_name && filter_name[0] && pats[0]) {
            cstr_fmt(arg_flt, sizeof(arg_flt), "%s (%s)", filter_name, pats);
            argv[n++] = arg_flt;
        }
        argv[n] = NULL;
        return linux_run_picker_cmd(exe, argv, out_path, out_cap);
    }
    if (linux_find_exe_in_path("yad", exe, sizeof(exe))) {
        char arg_title[256];
        char arg_file[OS_PATH_MAX + 16];
        char arg_flt[256];
        cstr_fmt(arg_title, sizeof(arg_title), "--title=%s", ttl);
        const char *argv[10];
        i32 n = 0;
        argv[n++] = exe;
        argv[n++] = "--file";
        argv[n++] = arg_title;
        if (start_slash[0]) {
            cstr_fmt(arg_file, sizeof(arg_file), "--filename=%s", start_slash);
            argv[n++] = arg_file;
        }
        if (filter_name && filter_name[0] && pats[0]) {
            cstr_fmt(arg_flt, sizeof(arg_flt), "--file-filter=%s | %s", filter_name, pats);
            argv[n++] = arg_flt;
        }
        argv[n] = NULL;
        return linux_run_picker_cmd(exe, argv, out_path, out_cap);
    }
    return OS_PICK_UNAVAILABLE;
}

/* ---- Reveal a File in the Desktop File Manager ---- */

static void linux_append_uri_encoded(char *out, usize cap, usize *pos, const char *path) {
    static const char hex[] = "0123456789ABCDEF";
    for (usize i = 0u; i < OS_PATH_MAX && path[i] && *pos + 4u < cap; ++i) {
        u8 c = (u8)path[i];
        b32 keep = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                   (c >= '0' && c <= '9') || c == '-' || c == '.' ||
                   c == '_' || c == '~' || c == '/';
        if (keep) {
            out[(*pos)++] = (char)c;
        } else {
            out[(*pos)++] = '%';
            out[(*pos)++] = hex[c >> 4];
            out[(*pos)++] = hex[c & 15u];
        }
    }
    out[*pos] = '\0';
}

b32 os_reveal_file(const char *path) {
    if (!path || !path[0]) return 0;
    char env[16];
    if (os_env_get("FASTC_NATIVE_PICKER", env, sizeof(env)) && env[0] == '0') return 0;
    const char *disp = getenv("DISPLAY");
    const char *way  = getenv("WAYLAND_DISPLAY");
    if ((!disp || !disp[0]) && (!way || !way[0])) return 0;

    char parent[OS_PATH_MAX];
    const char *slash = cstr_find_last_char(path, '/');
    if (!slash) {
        s8_copy_z(s8_lit("."), parent, sizeof(parent));
    } else if (slash == path) {
        s8_copy_z(s8_lit("/"), parent, sizeof(parent));
    } else {
        usize plen = (usize)(slash - path);
        if (plen >= sizeof(parent)) plen = sizeof(parent) - 1u;
        MemoryCopy(parent, path, plen);
        parent[plen] = '\0';
    }

    char exe[OS_PATH_MAX];
    if (linux_find_exe_in_path("dbus-send", exe, sizeof(exe))) {
        char uri[OS_PATH_MAX * 3u + 16u];
        uri[0] = 'f';
        uri[1] = 'i';
        uri[2] = 'l';
        uri[3] = 'e';
        uri[4] = ':';
        uri[5] = '/';
        uri[6] = '/';
        uri[7] = '\0';
        usize upos = 7u;
        linux_append_uri_encoded(uri, sizeof(uri), &upos, path);
        char arg_uri[OS_PATH_MAX * 3u + 32u];
        cstr_fmt(arg_uri, sizeof(arg_uri), "array:string:%s", uri);
        const char *argv[] = {
            exe, "--session", "--dest=org.freedesktop.FileManager1",
            "--type=method_call", "/org/freedesktop/FileManager1",
            "org.freedesktop.FileManager1.ShowItems", arg_uri, "string:", NULL
        };
        u8 *out = NULL;
        usize out_len = 0u;
        i32 code = -1;
        b32 ran = os_exec_capture(NULL, argv, NULL, 1500u, 512u, &out, &out_len, &code);
        os_mem_free(out);
        if (ran && code == 0) return 1;
    }
    if (linux_find_exe_in_path("xdg-open", exe, sizeof(exe))) {
        const char *argv[] = { exe, parent, NULL };
        char err[128];
        i64 pid = os_spawn_detached(exe, argv, err, sizeof(err));
        return pid > 0 ? 1 : 0;
    }
    return 0;
}

void os_notify_file_changed(const char *path) {
    (void)path;
}
