/*
 * host/os_win32.c - Win32 OS platform layer implementing host/os.h.
 *
 * Rules:
 * - All external paths & env strings are UTF-8; UTF-8 <-> UTF-16 conversion
 *   happens strictly at Win32 *W API boundaries.
 * - Zero POSIX dependencies; links cleanly against kernel32.dll only.
 */

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdlib.h>
#include <string.h>

#include "os.h"

/* ---- UTF-8 <-> UTF-16 Boundary Helpers ---- */
static wchar_t *win_utf8_to_wide_alloc(const char *utf8) {
    if (!utf8) return NULL;
    int need = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (need <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc((usize)need * sizeof(wchar_t));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, need) <= 0) {
        free(w);
        return NULL;
    }
    return w;
}

static b32 win_wide_to_utf8(const wchar_t *w, char *out, usize cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    if (!w || !w[0]) return 1;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) {
        out[0] = '\0';
        return 0;
    }
    return 1;
}

static void win_norm_slashes(char *path) {
    if (!path) return;
    for (char *p = path; *p; ++p) {
        if (*p == '\\') *p = '/';
    }
}

static i64 win_filetime_to_unix_sec(FILETIME ft) {
    ULARGE_INTEGER ui;
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    /* 100ns ticks between 1601-01-01 and 1970-01-01 */
    const u64 EPOCH_DIFF = 116444736000000000ULL;
    if (ui.QuadPart < EPOCH_DIFF) return 0;
    return (i64)((ui.QuadPart - EPOCH_DIFF) / 10000000ULL);
}

/* ---- Heap & Standalone In-Process Shared Memory Slots ---- */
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

enum { WIN_SHM_SLOTS_MAX = 16, WIN_SHM_FD_BASE = 1000 };
typedef struct {
    void  *ptr;
    usize  size;
    i32    refs;
} WinShmSlot;

static WinShmSlot g_shm_slots[WIN_SHM_SLOTS_MAX];
static SRWLOCK g_shm_lock = SRWLOCK_INIT;

i32 os_shm_create(const char *name, usize size, b32 inheritable) {
    (void)name;
    (void)inheritable;
    if (size == 0) size = 4096;
    void *mem = calloc(1, size);
    if (!mem) return -1;
    AcquireSRWLockExclusive(&g_shm_lock);
    i32 fd = -1;
    for (i32 i = 0; i < WIN_SHM_SLOTS_MAX; ++i) {
        if (g_shm_slots[i].refs == 0) {
            g_shm_slots[i].ptr = mem;
            g_shm_slots[i].size = size;
            g_shm_slots[i].refs = 1;
            fd = WIN_SHM_FD_BASE + i;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_shm_lock);
    if (fd < 0) free(mem);
    return fd;
}

i32 os_shm_open_readonly(i32 rw_fd) {
    i32 idx = rw_fd - WIN_SHM_FD_BASE;
    if (idx < 0 || idx >= WIN_SHM_SLOTS_MAX) return -1;
    AcquireSRWLockExclusive(&g_shm_lock);
    i32 out = -1;
    if (g_shm_slots[idx].refs > 0) {
        g_shm_slots[idx].refs++;
        out = rw_fd;
    }
    ReleaseSRWLockExclusive(&g_shm_lock);
    return out;
}

void *os_shm_map(i32 fd, usize size, b32 writable) {
    (void)size;
    (void)writable;
    i32 idx = fd - WIN_SHM_FD_BASE;
    if (idx < 0 || idx >= WIN_SHM_SLOTS_MAX) return NULL;
    AcquireSRWLockExclusive(&g_shm_lock);
    void *p = g_shm_slots[idx].refs > 0 ? g_shm_slots[idx].ptr : NULL;
    ReleaseSRWLockExclusive(&g_shm_lock);
    return p;
}

void os_shm_unmap(void *ptr, usize size) {
    (void)ptr;
    (void)size;
}

void os_fd_close(i32 fd) {
    i32 idx = fd - WIN_SHM_FD_BASE;
    if (idx < 0 || idx >= WIN_SHM_SLOTS_MAX) return;
    AcquireSRWLockExclusive(&g_shm_lock);
    if (g_shm_slots[idx].refs > 0) {
        g_shm_slots[idx].refs--;
        if (g_shm_slots[idx].refs == 0) {
            free(g_shm_slots[idx].ptr);
            g_shm_slots[idx].ptr = NULL;
            g_shm_slots[idx].size = 0;
        }
    }
    ReleaseSRWLockExclusive(&g_shm_lock);
}

/* ---- Console, Streams & Fatal Exit ---- */
static void win_write_std(DWORD std_id, const char *data, usize len) {
    if (!data || len == 0) return;
    HANDLE h = GetStdHandle(std_id);
    if (!h || h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(h, data, (DWORD)len, &written, NULL);
}

void os_stdout_write(const char *data, usize len) {
    win_write_std(STD_OUTPUT_HANDLE, data, len);
}

void os_stderr_write(const char *data, usize len) {
    win_write_std(STD_ERROR_HANDLE, data, len);
}

static void win_vfmt_std(DWORD std_id, const char *fmt, va_list ap) {
    char buf[4096];
    usize n = cstr_vfmt(buf, sizeof(buf), fmt, ap);
    if (n >= sizeof(buf)) n = sizeof(buf) - 1;
    win_write_std(std_id, buf, n);
}

void os_stdout_fmt(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    win_vfmt_std(STD_OUTPUT_HANDLE, fmt, ap);
    va_end(ap);
}

void os_stderr_fmt(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    win_vfmt_std(STD_ERROR_HANDLE, fmt, ap);
    va_end(ap);
}

void os_abort(void) {
    ExitProcess(1);
}

b32 os_file_write_handle(i32 handle, const void *data, usize len) {
    if (handle == 1) {
        os_stdout_write((const char *)data, len);
        return 1;
    }
    if (handle == 2) {
        os_stderr_write((const char *)data, len);
        return 1;
    }
    return 0;
}

/* ---- Quit Signals & Clock ---- */
static volatile i32 *g_quit_flag = NULL;

static BOOL WINAPI win_ctrl_handler(DWORD ctrl_type) {
    if (ctrl_type == CTRL_C_EVENT || ctrl_type == CTRL_BREAK_EVENT ||
        ctrl_type == CTRL_CLOSE_EVENT) {
        if (g_quit_flag) *g_quit_flag = 0;
        return TRUE;
    }
    return FALSE;
}

void os_install_quit_signals(volatile i32 *running_flag) {
    g_quit_flag = running_flag;
    SetConsoleCtrlHandler(win_ctrl_handler, TRUE);
}

u64 os_now_ns(void) {
    static LARGE_INTEGER freq = {0};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    u64 sec = (u64)(now.QuadPart / freq.QuadPart);
    u64 rem = (u64)(now.QuadPart % freq.QuadPart);
    return sec * 1000000000ULL + (rem * 1000000000ULL) / (u64)freq.QuadPart;
}

i64 os_now_ms(void) {
    return (i64)(os_now_ns() / 1000000ULL);
}

void os_sleep_ms(u32 ms) {
    Sleep((DWORD)ms);
}

void os_sleep_us(u32 us) {
    Sleep((DWORD)((us + 999u) / 1000u));
}

void os_poll_fds(const i32 *fds, i32 count, i32 timeout_ms) {
    (void)fds;
    (void)count;
    if (timeout_ms > 0) Sleep((DWORD)timeout_ms);
}

/* ---- Environment & Standard User Dirs ---- */
b32 os_env_get(const char *name, char *out, usize cap) {
    if (!name || !name[0] || !out || cap == 0) return 0;
    out[0] = '\0';
    wchar_t *wname = win_utf8_to_wide_alloc(name);
    if (!wname) return 0;
    DWORD need = GetEnvironmentVariableW(wname, NULL, 0);
    if (need == 0) {
        free(wname);
        return 0;
    }
    wchar_t *wval = (wchar_t *)malloc((usize)(need + 1) * sizeof(wchar_t));
    if (!wval) {
        free(wname);
        return 0;
    }
    DWORD got = GetEnvironmentVariableW(wname, wval, need + 1);
    free(wname);
    b32 ok = (got > 0 && win_wide_to_utf8(wval, out, cap));
    free(wval);
    return ok;
}

b32 os_dir_ensure(const char *dir_path) {
    if (!dir_path || !dir_path[0]) return 0;
    char tmp[OS_PATH_MAX];
    s8_copy_z(s8_from_cstr(dir_path), tmp, sizeof(tmp));
    win_norm_slashes(tmp);
    usize len = cstr_len(tmp);
    while (len > 1 && tmp[len - 1] == '/') {
        if (len == 3 && tmp[1] == ':') break;
        tmp[--len] = '\0';
    }
    for (usize i = 1; i <= len; ++i) {
        if (tmp[i] == '/' || tmp[i] == '\0') {
            if (i == 2 && tmp[1] == ':') continue;
            char saved = tmp[i];
            tmp[i] = '\0';
            wchar_t *w = win_utf8_to_wide_alloc(tmp);
            if (w) {
                CreateDirectoryW(w, NULL);
                free(w);
            }
            tmp[i] = saved;
        }
    }
    OsStat st;
    return os_stat(tmp, &st) && st.is_dir;
}

b32 os_dir_ensure_parent(const char *file_path) {
    if (!file_path || !file_path[0]) return 0;
    char tmp[OS_PATH_MAX];
    s8_copy_z(s8_from_cstr(file_path), tmp, sizeof(tmp));
    win_norm_slashes(tmp);
    const char *sl = cstr_find_last_char(tmp, '/');
    if (!sl || sl == tmp) return 1;
    usize cut = (usize)(sl - tmp);
    if (cut == 2 && tmp[1] == ':') return 1;
    tmp[cut] = '\0';
    return os_dir_ensure(tmp);
}

b32 os_app_data_dir(const char *app_name, char *out, usize cap) {
    if (!app_name || !app_name[0] || !out || cap == 0) return 0;
    char base[OS_PATH_MAX];
    if (!os_env_get("LOCALAPPDATA", base, sizeof(base)) &&
        !os_env_get("APPDATA", base, sizeof(base)) &&
        !os_env_get("USERPROFILE", base, sizeof(base))) {
        return 0;
    }
    win_norm_slashes(base);
    usize n = cstr_len(base);
    while (n > 1 && base[n - 1] == '/') base[--n] = '\0';
    cstr_fmt(out, cap, "%s/%s", base, app_name);
    os_dir_ensure(out);
    return 1;
}

b32 os_music_dir(char *out, usize cap) {
    if (!out || cap == 0) return 0;
    char home[OS_PATH_MAX];
    if (!os_env_get("USERPROFILE", home, sizeof(home))) return 0;
    win_norm_slashes(home);
    usize n = cstr_len(home);
    while (n > 1 && home[n - 1] == '/') home[--n] = '\0';
    cstr_fmt(out, cap, "%s/Music", home);
    return 1;
}

/* ---- Filesystem & Directory Iteration ---- */
b32 os_path_realpath(const char *path, char *out, usize cap) {
    if (!path || !path[0] || !out || cap == 0) return 0;
    wchar_t *wpath = win_utf8_to_wide_alloc(path);
    if (!wpath) return 0;
    wchar_t wfull[OS_PATH_MAX];
    DWORD n = GetFullPathNameW(wpath, OS_PATH_MAX, wfull, NULL);
    free(wpath);
    if (n == 0 || n >= OS_PATH_MAX) return 0;
    if (!win_wide_to_utf8(wfull, out, cap)) return 0;
    win_norm_slashes(out);
    return 1;
}

b32 os_stat(const char *path, OsStat *out) {
    if (!out) return 0;
    MemoryZero(out, sizeof(*out));
    if (!path || !path[0]) return 0;
    wchar_t *wpath = win_utf8_to_wide_alloc(path);
    if (!wpath) return 0;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    BOOL ok = GetFileAttributesExW(wpath, GetFileExInfoStandard, &fad);
    free(wpath);
    if (!ok) return 0;
    out->exists = 1;
    out->is_dir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    out->is_file = !out->is_dir;
    out->is_symlink = (fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    out->owned_by_user = 1;
    out->size = ((u64)fad.nFileSizeHigh << 32) | (u64)fad.nFileSizeLow;
    out->ctime_sec = win_filetime_to_unix_sec(fad.ftCreationTime);
    out->mtime_sec = win_filetime_to_unix_sec(fad.ftLastWriteTime);
    if (out->ctime_sec <= 0) out->ctime_sec = out->mtime_sec;
    return 1;
}

b32 os_file_read_prefix(const char *path, void *dst, usize cap, usize *out_len, b32 *out_truncated) {
    if (out_len) *out_len = 0;
    if (out_truncated) *out_truncated = 0;
    if (!path || !path[0] || !dst || cap == 0) return 0;
    wchar_t *wpath = win_utf8_to_wide_alloc(path);
    if (!wpath) return 0;
    HANDLE h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER fsz = {0};
    GetFileSizeEx(h, &fsz);
    DWORD want = (DWORD)cap;
    DWORD got = 0;
    BOOL ok = ReadFile(h, dst, want, &got, NULL);
    CloseHandle(h);
    if (!ok) return 0;
    if (out_len) *out_len = (usize)got;
    if (out_truncated) *out_truncated = ((u64)fsz.QuadPart > (u64)got) ? 1 : 0;
    return 1;
}

u8 *os_file_read_alloc(const char *path, usize max_bytes, usize *out_len) {
    if (out_len) *out_len = 0;
    if (!path || !path[0]) return NULL;
    wchar_t *wpath = win_utf8_to_wide_alloc(path);
    if (!wpath) return NULL;
    HANDLE h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER fsz = {0};
    if (!GetFileSizeEx(h, &fsz) || fsz.QuadPart < 0) {
        CloseHandle(h);
        return NULL;
    }
    usize sz = (usize)fsz.QuadPart;
    if (max_bytes > 0 && sz > max_bytes) {
        CloseHandle(h);
        return NULL;
    }
    u8 *buf = (u8 *)os_mem_alloc(sz + 1);
    if (!buf) {
        CloseHandle(h);
        return NULL;
    }
    usize total = 0;
    while (total < sz) {
        DWORD chunk = (DWORD)((sz - total) > (1u << 24) ? (1u << 24) : (sz - total));
        DWORD got = 0;
        if (!ReadFile(h, buf + total, chunk, &got, NULL) || got == 0) break;
        total += (usize)got;
    }
    CloseHandle(h);
    buf[total] = '\0';
    if (out_len) *out_len = total;
    return buf;
}

b32 os_file_write_atomic(const char *path, const void *data, usize len) {
    if (!path || !path[0]) return 0;
    os_dir_ensure_parent(path);
    char tmp_path[OS_PATH_MAX];
    cstr_fmt(tmp_path, sizeof(tmp_path), "%s.tmp.%u", path, (u32)GetCurrentProcessId());
    wchar_t *wtmp = win_utf8_to_wide_alloc(tmp_path);
    wchar_t *wdst = win_utf8_to_wide_alloc(path);
    if (!wtmp || !wdst) {
        free(wtmp);
        free(wdst);
        return 0;
    }
    HANDLE h = CreateFileW(wtmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        free(wtmp);
        free(wdst);
        return 0;
    }
    const u8 *src = (const u8 *)data;
    usize written_total = 0;
    b32 ok = 1;
    while (written_total < len) {
        DWORD chunk = (DWORD)((len - written_total) > (1u << 24) ? (1u << 24) : (len - written_total));
        DWORD w = 0;
        if (!WriteFile(h, src + written_total, chunk, &w, NULL) || w == 0) {
            ok = 0;
            break;
        }
        written_total += (usize)w;
    }
    CloseHandle(h);
    if (ok) {
        ok = MoveFileExW(wtmp, wdst, MOVEFILE_REPLACE_EXISTING) ? 1 : 0;
    }
    if (!ok) DeleteFileW(wtmp);
    free(wtmp);
    free(wdst);
    return ok;
}

struct OsDir {
    HANDLE           find;
    WIN32_FIND_DATAW data;
    b32              has_first;
};

#ifndef FIND_FIRST_EX_LARGE_FETCH
#define FIND_FIRST_EX_LARGE_FETCH 0x00000002
#endif

OsDir *os_dir_open(const char *path) {
    if (!path || !path[0]) return NULL;
    char pat[OS_PATH_MAX];
    s8_copy_z(s8_from_cstr(path), pat, sizeof(pat));
    win_norm_slashes(pat);
    usize n = cstr_len(pat);
    while (n > 1 && pat[n - 1] == '/') {
        if (n == 3 && pat[1] == ':') break;
        pat[--n] = '\0';
    }
    char glob[OS_PATH_MAX];
    if (n > 0 && pat[n - 1] == '/') cstr_fmt(glob, sizeof(glob), "%s*", pat);
    else cstr_fmt(glob, sizeof(glob), "%s/*", pat);
    wchar_t *wglob = win_utf8_to_wide_alloc(glob);
    if (!wglob) return NULL;
    OsDir *d = (OsDir *)os_mem_calloc(1, sizeof(*d));
    if (!d) {
        free(wglob);
        return NULL;
    }
    d->find = FindFirstFileExW(wglob, FindExInfoBasic, &d->data, FindExSearchNameMatch, NULL,
                               FIND_FIRST_EX_LARGE_FETCH);
    if (d->find == INVALID_HANDLE_VALUE) {
        d->find = FindFirstFileW(wglob, &d->data);
    }
    free(wglob);
    if (d->find == INVALID_HANDLE_VALUE) {
        os_mem_free(d);
        return NULL;
    }
    d->has_first = 1;
    return d;
}

b32 os_dir_next_stat(OsDir *dir, char *name_out, usize name_cap, OsStat *out_stat) {
    if (!dir || !name_out || name_cap == 0) return 0;
    for (;;) {
        if (dir->has_first) {
            dir->has_first = 0;
        } else {
            if (!FindNextFileW(dir->find, &dir->data)) return 0;
        }
        if (dir->data.cFileName[0] == L'.' &&
            (dir->data.cFileName[1] == L'\0' ||
             (dir->data.cFileName[1] == L'.' && dir->data.cFileName[2] == L'\0'))) {
            continue;
        }
        if (!win_wide_to_utf8(dir->data.cFileName, name_out, name_cap)) continue;
        if (out_stat) {
            MemoryZero(out_stat, sizeof(*out_stat));
            out_stat->exists = 1;
            out_stat->is_dir = (dir->data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            out_stat->is_file = !out_stat->is_dir;
            out_stat->is_symlink = (dir->data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
            out_stat->owned_by_user = 1;
            out_stat->size = ((u64)dir->data.nFileSizeHigh << 32) | (u64)dir->data.nFileSizeLow;
            out_stat->ctime_sec = win_filetime_to_unix_sec(dir->data.ftCreationTime);
            out_stat->mtime_sec = win_filetime_to_unix_sec(dir->data.ftLastWriteTime);
            if (out_stat->ctime_sec <= 0) out_stat->ctime_sec = out_stat->mtime_sec;
        }
        return 1;
    }
}

b32 os_dir_next(OsDir *dir, char *name_out, usize name_cap, b32 *out_is_dir) {
    OsStat st;
    if (!os_dir_next_stat(dir, name_out, name_cap, out_is_dir ? &st : NULL)) return 0;
    if (out_is_dir) *out_is_dir = st.is_dir;
    return 1;
}

void os_dir_close(OsDir *dir) {
    if (!dir) return;
    if (dir->find != INVALID_HANDLE_VALUE) FindClose(dir->find);
    os_mem_free(dir);
}

/* ---- Synchronization & Threads ---- */
struct OsMutex {
    SRWLOCK lock;
};

struct OsCond {
    CONDITION_VARIABLE cv;
};

struct OsThread {
    HANDLE     handle;
    OsThreadFn fn;
    void      *arg;
};

OsMutex *os_mutex_create(void) {
    OsMutex *m = (OsMutex *)os_mem_calloc(1, sizeof(*m));
    if (m) InitializeSRWLock(&m->lock);
    return m;
}

void os_mutex_destroy(OsMutex *m) {
    os_mem_free(m);
}

void os_mutex_lock(OsMutex *m) {
    if (m) AcquireSRWLockExclusive(&m->lock);
}

void os_mutex_unlock(OsMutex *m) {
    if (m) ReleaseSRWLockExclusive(&m->lock);
}

OsCond *os_cond_create(void) {
    OsCond *c = (OsCond *)os_mem_calloc(1, sizeof(*c));
    if (c) InitializeConditionVariable(&c->cv);
    return c;
}

void os_cond_destroy(OsCond *c) {
    os_mem_free(c);
}

void os_cond_wait(OsCond *c, OsMutex *m) {
    if (c && m) SleepConditionVariableSRW(&c->cv, &m->lock, INFINITE, 0);
}

void os_cond_signal(OsCond *c) {
    if (c) WakeConditionVariable(&c->cv);
}

void os_cond_broadcast(OsCond *c) {
    if (c) WakeAllConditionVariable(&c->cv);
}

static DWORD WINAPI win_thread_trampoline(LPVOID raw) {
    OsThread *t = (OsThread *)raw;
    if (t && t->fn) t->fn(t->arg);
    return 0;
}

OsThread *os_thread_spawn(OsThreadFn fn, void *arg) {
    if (!fn) return NULL;
    OsThread *t = (OsThread *)os_mem_calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->fn = fn;
    t->arg = arg;
    t->handle = CreateThread(NULL, 0, win_thread_trampoline, t, 0, NULL);
    if (!t->handle) {
        os_mem_free(t);
        return NULL;
    }
    return t;
}

void os_thread_join(OsThread *t) {
    if (!t) return;
    if (t->handle) {
        WaitForSingleObject(t->handle, INFINITE);
        CloseHandle(t->handle);
    }
    os_mem_free(t);
}

/* ---- Coalescing Async Worker (identical contract to os_linux.c) ---- */
struct OsAsyncWorker {
    OsMutex      *mu;
    OsCond       *cv;
    OsThread     *th;
    OsWorkerJobFn job_fn;
    void         *user_ctx;
    usize         req_size;
    u8           *pending_buf;
    u8           *active_buf;
    b32           has_pending;
    b32           busy;
    b32           stop;
};

static void win_worker_main(void *arg) {
    OsAsyncWorker *w = (OsAsyncWorker *)arg;
    for (;;) {
        os_mutex_lock(w->mu);
        while (!w->stop && !w->has_pending) {
            os_cond_wait(w->cv, w->mu);
        }
        if (w->stop) {
            os_mutex_unlock(w->mu);
            break;
        }
        if (w->req_size > 0) MemoryCopy(w->active_buf, w->pending_buf, w->req_size);
        w->has_pending = 0;
        w->busy = 1;
        os_mutex_unlock(w->mu);

        w->job_fn(w->active_buf, w->user_ctx);

        os_mutex_lock(w->mu);
        w->busy = 0;
        os_cond_broadcast(w->cv);
        os_mutex_unlock(w->mu);
    }
}

OsAsyncWorker *os_worker_create(const char *thread_name, usize request_size,
                                OsWorkerJobFn job_fn, void *user_ctx) {
    (void)thread_name;
    if (!job_fn) return NULL;
    OsAsyncWorker *w = (OsAsyncWorker *)os_mem_calloc(1, sizeof(*w));
    if (!w) return NULL;
    w->mu = os_mutex_create();
    w->cv = os_cond_create();
    w->job_fn = job_fn;
    w->user_ctx = user_ctx;
    w->req_size = request_size;
    if (request_size > 0) {
        w->pending_buf = (u8 *)os_mem_calloc(1, request_size);
        w->active_buf = (u8 *)os_mem_calloc(1, request_size);
    }
    w->th = os_thread_spawn(win_worker_main, w);
    if (!w->mu || !w->cv || !w->th || (request_size > 0 && (!w->pending_buf || !w->active_buf))) {
        os_worker_destroy(w);
        return NULL;
    }
    return w;
}

void os_worker_destroy(OsAsyncWorker *w) {
    if (!w) return;
    if (w->mu && w->cv) {
        os_mutex_lock(w->mu);
        w->stop = 1;
        os_cond_broadcast(w->cv);
        os_mutex_unlock(w->mu);
    }
    if (w->th) os_thread_join(w->th);
    os_cond_destroy(w->cv);
    os_mutex_destroy(w->mu);
    os_mem_free(w->pending_buf);
    os_mem_free(w->active_buf);
    os_mem_free(w);
}

void os_worker_submit(OsAsyncWorker *w, const void *request) {
    if (!w) return;
    os_mutex_lock(w->mu);
    if (w->req_size > 0 && request) MemoryCopy(w->pending_buf, request, w->req_size);
    w->has_pending = 1;
    os_cond_signal(w->cv);
    os_mutex_unlock(w->mu);
}

b32 os_worker_busy(OsAsyncWorker *w) {
    if (!w) return 0;
    os_mutex_lock(w->mu);
    b32 b = w->busy || w->has_pending;
    os_mutex_unlock(w->mu);
    return b;
}

void os_worker_wait(OsAsyncWorker *w) {
    if (!w) return;
    os_mutex_lock(w->mu);
    while (w->busy || w->has_pending) os_cond_wait(w->cv, w->mu);
    os_mutex_unlock(w->mu);
}

b32 os_worker_wait_timeout(OsAsyncWorker *w, u32 timeout_ms) {
    if (!w) return 1;
    i64 deadline = os_now_ms() + (i64)timeout_ms;
    os_mutex_lock(w->mu);
    while (w->busy || w->has_pending) {
        i64 rem = deadline - os_now_ms();
        if (rem <= 0) {
            os_mutex_unlock(w->mu);
            return 0;
        }
        SleepConditionVariableSRW(&w->cv->cv, &w->mu->lock, (DWORD)rem, 0);
    }
    os_mutex_unlock(w->mu);
    return 1;
}

f32 os_system_scroll_lines(void) {
    char env[32];
    if (os_env_get("FASTC_SCROLL_LINES", env, sizeof(env)) && env[0]) {
        if (cstr_eq_nocase(env, "page")) return -1.0f;
        const char *ep = NULL;
        i64 v = cstr_parse_i64_prefix(env, &ep);
        if (ep && ep > env && v >= 1 && v <= 100) return Clamp(1.0f, (f32)v, 30.0f);
    }
    UINT lines = 3;
    if (SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0)) {
        if (lines == WHEEL_PAGESCROLL) return -1.0f;
        if (lines >= 1u) return Clamp(1.0f, (f32)lines, 30.0f);
    }
    return 3.0f;
}

/* ---- Crypto Randomness, Atomic Update File/PID/Process Helpers (Win32) ---- */

b32 os_exe_path(char *out, usize cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    wchar_t buf[1024];
    DWORD n = GetModuleFileNameW(NULL, buf, 1024);
    if (n == 0 || n >= 1024) return 0;
    if (!win_wide_to_utf8(buf, out, cap)) return 0;
    win_norm_slashes(out);
    return 1;
}

u64 os_pid(void) {
    return (u64)GetCurrentProcessId();
}

void os_exit_immediate(i32 code) {
    ExitProcess((UINT)code);
}

i64 os_wall_unix_sec(void) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return win_filetime_to_unix_sec(ft);
}

b32 os_config_dir(char *out, usize cap) {
    if (!out || cap == 0) return 0;
    if (os_env_get("APPDATA", out, cap) && out[0]) {
        win_norm_slashes(out);
        return 1;
    }
    if (os_env_get("LOCALAPPDATA", out, cap) && out[0]) {
        win_norm_slashes(out);
        return 1;
    }
    return 0;
}

b32 os_state_dir(char *out, usize cap) {
    if (!out || cap == 0) return 0;
    if (os_env_get("LOCALAPPDATA", out, cap) && out[0]) {
        win_norm_slashes(out);
        return 1;
    }
    return os_config_dir(out, cap);
}

b32 os_file_exists(const char *path) {
    if (!path || !path[0]) return 0;
    wchar_t *w = win_utf8_to_wide_alloc(path);
    if (!w) return 0;
    DWORD attr = GetFileAttributesW(w);
    free(w);
    return attr != INVALID_FILE_ATTRIBUTES ? 1 : 0;
}

b32 os_file_read(const char *path, void *dst, usize cap, usize *out_len) {
    if (out_len) *out_len = 0;
    if (!path || !path[0] || (!dst && cap > 0)) return 0;
    wchar_t *w = win_utf8_to_wide_alloc(path);
    if (!w) return 0;
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || (u64)sz.QuadPart > (u64)cap) {
        CloseHandle(h);
        return 0;
    }
    usize want = (usize)sz.QuadPart;
    usize got = 0;
    while (got < want) {
        DWORD chunk = (DWORD)((want - got) > 0x40000000u ? 0x40000000u : (want - got));
        DWORD rd = 0;
        if (!ReadFile(h, (u8 *)dst + got, chunk, &rd, NULL)) {
            CloseHandle(h);
            return 0;
        }
        if (rd == 0) break;
        got += (usize)rd;
    }
    CloseHandle(h);
    if (out_len) *out_len = got;
    return got == want ? 1 : 0;
}

b32 os_file_write_all(const char *path, const void *data, usize len) {
    if (!path || !path[0] || (!data && len > 0)) return 0;
    wchar_t *w = win_utf8_to_wide_alloc(path);
    if (!w) return 0;
    HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return 0;
    usize written = 0;
    while (written < len) {
        DWORD chunk = (DWORD)((len - written) > 0x40000000u ? 0x40000000u : (len - written));
        DWORD wr = 0;
        if (!WriteFile(h, (const u8 *)data + written, chunk, &wr, NULL) || wr == 0) {
            CloseHandle(h);
            return 0;
        }
        written += (usize)wr;
    }
    FlushFileBuffers(h);
    CloseHandle(h);
    return 1;
}

b32 os_file_remove(const char *path) {
    if (!path || !path[0]) return 0;
    wchar_t *w = win_utf8_to_wide_alloc(path);
    if (!w) return 0;
    b32 ok = DeleteFileW(w) ? 1 : 0;
    if (!ok) {
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) ok = 1;
    }
    free(w);
    return ok;
}

b32 os_file_rename(const char *src_path, const char *dst_path) {
    if (!src_path || !src_path[0] || !dst_path || !dst_path[0]) return 0;
    wchar_t *sw = win_utf8_to_wide_alloc(src_path);
    wchar_t *dw = win_utf8_to_wide_alloc(dst_path);
    b32 ok = 0;
    if (sw && dw) {
        ok = MoveFileExW(sw, dw, MOVEFILE_REPLACE_EXISTING) ? 1 : 0;
    }
    free(sw);
    free(dw);
    return ok;
}

b32 os_random_bytes(u8 *dst, usize len) {
    if (!dst || len == 0) return 0;
    typedef BOOLEAN (WINAPI *RtlGenRandomFn)(PVOID, ULONG);
    HMODULE adv = LoadLibraryW(L"advapi32.dll");
    if (!adv) return 0;
    RtlGenRandomFn fn = (RtlGenRandomFn)(void *)GetProcAddress(adv, "SystemFunction036");
    b32 ok = (fn && fn(dst, (ULONG)len)) ? 1 : 0;
    FreeLibrary(adv);
    return ok;
}

b32 os_file_remove_or_defer(const char *path) {
    if (!path || !path[0]) return 0;
    wchar_t *w = win_utf8_to_wide_alloc(path);
    if (!w) return 0;
    b32 ok = DeleteFileW(w) ? 1 : 0;
    if (!ok) {
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            ok = 1;
        } else {
            MoveFileExW(w, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
        }
    }
    free(w);
    return ok;
}

b32 os_file_hardlink(const char *existing_path, const char *new_path) {
    if (!existing_path || !existing_path[0] || !new_path || !new_path[0]) return 0;
    wchar_t *ew = win_utf8_to_wide_alloc(existing_path);
    wchar_t *nw = win_utf8_to_wide_alloc(new_path);
    b32 ok = 0;
    if (ew && nw) {
        DeleteFileW(nw);
        ok = CreateHardLinkW(nw, ew, NULL) ? 1 : 0;
    }
    free(ew);
    free(nw);
    return ok;
}

b32 os_file_make_executable(const char *path) {
    (void)path;
    return 1;
}

b32 os_file_read_range(const char *path, u64 offset, void *dst, usize len, usize *out_len) {
    if (out_len) *out_len = 0;
    if (!path || !path[0] || (!dst && len > 0)) return 0;
    wchar_t *w = win_utf8_to_wide_alloc(path);
    if (!w) return 0;
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER pos;
    pos.QuadPart = (LONGLONG)offset;
    if (!SetFilePointerEx(h, pos, NULL, FILE_BEGIN)) {
        CloseHandle(h);
        return 0;
    }
    usize got = 0;
    while (got < len) {
        DWORD chunk = (DWORD)((len - got) > 0x40000000u ? 0x40000000u : (len - got));
        DWORD rd = 0;
        if (!ReadFile(h, (u8 *)dst + got, chunk, &rd, NULL)) {
            CloseHandle(h);
            return 0;
        }
        if (rd == 0) break;
        got += (usize)rd;
    }
    CloseHandle(h);
    if (out_len) *out_len = got;
    return 1;
}

b32 os_wait_pid_exit(u64 pid, u32 timeout_ms) {
    if (pid == 0 || pid == (u64)GetCurrentProcessId()) return 1;
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
    if (!h) return 1; /* already exited or inaccessible */
    DWORD r = WaitForSingleObject(h, (DWORD)timeout_ms);
    CloseHandle(h);
    return r == WAIT_OBJECT_0 ? 1 : 0;
}

static void win_append_quoted_arg(OutBuf *o, const char *arg) {
    if (!arg) arg = "";
    b32 need_quotes = (arg[0] == '\0');
    for (const char *p = arg; *p; ++p) {
        if (*p == ' ' || *p == '\t' || *p == '"' || *p == '\n' || *p == '\v') {
            need_quotes = 1;
            break;
        }
    }
    if (!need_quotes) {
        out_cstr(o, arg);
        return;
    }
    out_char(o, '"');
    usize bs = 0;
    for (const char *p = arg; *p; ++p) {
        if (*p == '\\') {
            bs++;
        } else if (*p == '"') {
            for (usize k = 0; k < bs * 2 + 1; ++k) out_char(o, '\\');
            out_char(o, '"');
            bs = 0;
        } else {
            for (usize k = 0; k < bs; ++k) out_char(o, '\\');
            bs = 0;
            out_char(o, *p);
        }
    }
    for (usize k = 0; k < bs * 2; ++k) out_char(o, '\\');
    out_char(o, '"');
}

i64 os_spawn_detached(const char *exe_path, const char *const *argv,
                      char *err_buf, usize err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    if (!exe_path || !exe_path[0]) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Empty executable path");
        return -1;
    }
    OutBuf cmd;
    out_init(&cmd, 256);
    if (argv && argv[0]) {
        for (i32 i = 0; argv[i]; ++i) {
            if (i > 0) out_char(&cmd, ' ');
            win_append_quoted_arg(&cmd, argv[i]);
        }
    } else {
        win_append_quoted_arg(&cmd, exe_path);
    }
    wchar_t *exe_w = win_utf8_to_wide_alloc(exe_path);
    wchar_t *cmd_w = win_utf8_to_wide_alloc(cmd.data ? cmd.data : exe_path);
    out_free(&cmd);
    if (!exe_w || !cmd_w) {
        free(exe_w);
        free(cmd_w);
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Out of memory encoding command line");
        return -1;
    }
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    MemoryZero(&si, sizeof(si));
    MemoryZero(&pi, sizeof(pi));
    si.cb = sizeof(si);
    BOOL ok = CreateProcessW(exe_w, cmd_w, NULL, NULL, FALSE,
                             CREATE_NEW_PROCESS_GROUP | DETACHED_PROCESS,
                             NULL, NULL, &si, &pi);
    DWORD gle = ok ? 0 : GetLastError();
    free(exe_w);
    free(cmd_w);
    if (!ok) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "CreateProcessW failed (err %u)", (u32)gle);
        return -1;
    }
    i64 pid = (i64)pi.dwProcessId;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return pid;
}

/* ---- HTTP/HTTPS Client (Dynamic WinHTTP — zero static deps, Schannel TLS + system proxy) ---- */

void os_http_response_free(OsHttpResponse *resp) {
    if (!resp) return;
    if (resp->body) os_mem_free(resp->body);
    resp->body = NULL;
    resp->body_len = 0;
}

typedef void *FcHInternet;

typedef struct {
    DWORD  dwStructSize;
    LPWSTR lpszScheme;
    DWORD  dwSchemeLength;
    int    nScheme;
    LPWSTR lpszHostName;
    DWORD  dwHostNameLength;
    WORD   nPort;
    LPWSTR lpszUserName;
    DWORD  dwUserNameLength;
    LPWSTR lpszPassword;
    DWORD  dwPasswordLength;
    LPWSTR lpszUrlPath;
    DWORD  dwUrlPathLength;
    LPWSTR lpszExtraInfo;
    DWORD  dwExtraInfoLength;
} FcUrlComponentsW;

enum {
    FC_WINHTTP_ACCESS_TYPE_DEFAULT_PROXY   = 0,
    FC_WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY = 4,
    FC_INTERNET_SCHEME_HTTP                = 1,
    FC_INTERNET_SCHEME_HTTPS               = 2,
    FC_WINHTTP_FLAG_SECURE                 = 0x00800000,
    FC_WINHTTP_ADDREQ_FLAG_ADD             = 0x20000000,
    FC_WINHTTP_ADDREQ_FLAG_REPLACE         = 0x80000000,
    FC_WINHTTP_QUERY_CONTENT_LENGTH        = 5,
    FC_WINHTTP_QUERY_STATUS_CODE           = 19,
    FC_WINHTTP_QUERY_FLAG_NUMBER           = 0x20000000,
};

typedef FcHInternet (WINAPI *FnWinHttpOpen)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
typedef FcHInternet (WINAPI *FnWinHttpConnect)(FcHInternet, LPCWSTR, WORD, DWORD);
typedef FcHInternet (WINAPI *FnWinHttpOpenRequest)(FcHInternet, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR *, DWORD);
typedef BOOL (WINAPI *FnWinHttpSetTimeouts)(FcHInternet, int, int, int, int);
typedef BOOL (WINAPI *FnWinHttpAddRequestHeaders)(FcHInternet, LPCWSTR, DWORD, DWORD);
typedef BOOL (WINAPI *FnWinHttpSendRequest)(FcHInternet, LPCWSTR, DWORD, LPVOID, DWORD, DWORD, DWORD_PTR);
typedef BOOL (WINAPI *FnWinHttpReceiveResponse)(FcHInternet, LPVOID);
typedef BOOL (WINAPI *FnWinHttpQueryHeaders)(FcHInternet, DWORD, LPCWSTR, LPVOID, LPDWORD, LPDWORD);
typedef BOOL (WINAPI *FnWinHttpReadData)(FcHInternet, LPVOID, DWORD, LPDWORD);
typedef BOOL (WINAPI *FnWinHttpCloseHandle)(FcHInternet);
typedef BOOL (WINAPI *FnWinHttpCrackUrl)(LPCWSTR, DWORD, DWORD, FcUrlComponentsW *);

b32 os_http_get(const OsHttpRequest *req, OsHttpResponse *resp) {
    if (!resp) return 0;
    MemoryZero(resp, sizeof(*resp));
    if (!req || !req->url || (!cstr_starts_with(req->url, "http://") && !cstr_starts_with(req->url, "https://"))) {
        cstr_fmt(resp->err, sizeof(resp->err), "Invalid HTTP/HTTPS URL");
        return 0;
    }

    HMODULE lib = LoadLibraryW(L"winhttp.dll");
    if (!lib) {
        cstr_fmt(resp->err, sizeof(resp->err), "winhttp.dll unavailable");
        return 0;
    }
    FnWinHttpOpen              pOpen       = (FnWinHttpOpen)(void *)GetProcAddress(lib, "WinHttpOpen");
    FnWinHttpConnect           pConnect    = (FnWinHttpConnect)(void *)GetProcAddress(lib, "WinHttpConnect");
    FnWinHttpOpenRequest       pOpenReq    = (FnWinHttpOpenRequest)(void *)GetProcAddress(lib, "WinHttpOpenRequest");
    FnWinHttpSetTimeouts       pTimeouts   = (FnWinHttpSetTimeouts)(void *)GetProcAddress(lib, "WinHttpSetTimeouts");
    FnWinHttpAddRequestHeaders pAddHdr     = (FnWinHttpAddRequestHeaders)(void *)GetProcAddress(lib, "WinHttpAddRequestHeaders");
    FnWinHttpSendRequest       pSend       = (FnWinHttpSendRequest)(void *)GetProcAddress(lib, "WinHttpSendRequest");
    FnWinHttpReceiveResponse   pRecvResp   = (FnWinHttpReceiveResponse)(void *)GetProcAddress(lib, "WinHttpReceiveResponse");
    FnWinHttpQueryHeaders      pQueryHdr   = (FnWinHttpQueryHeaders)(void *)GetProcAddress(lib, "WinHttpQueryHeaders");
    FnWinHttpReadData          pReadData   = (FnWinHttpReadData)(void *)GetProcAddress(lib, "WinHttpReadData");
    FnWinHttpCloseHandle       pClose      = (FnWinHttpCloseHandle)(void *)GetProcAddress(lib, "WinHttpCloseHandle");
    FnWinHttpCrackUrl          pCrackUrl   = (FnWinHttpCrackUrl)(void *)GetProcAddress(lib, "WinHttpCrackUrl");

    if (!pOpen || !pConnect || !pOpenReq || !pSend || !pRecvResp || !pQueryHdr || !pReadData || !pClose || !pCrackUrl) {
        FreeLibrary(lib);
        cstr_fmt(resp->err, sizeof(resp->err), "winhttp.dll missing exports");
        return 0;
    }

    wchar_t *url_w = win_utf8_to_wide_alloc(req->url);
    if (!url_w) {
        FreeLibrary(lib);
        cstr_fmt(resp->err, sizeof(resp->err), "URL UTF-16 encode failed");
        return 0;
    }

    wchar_t host_w[256];
    wchar_t path_w[2048];
    FcUrlComponentsW uc;
    MemoryZero(&uc, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = host_w;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path_w;
    uc.dwUrlPathLength = 2048;

    b32 ok = 0;
    FcHInternet hSession = NULL;
    FcHInternet hConnect = NULL;
    FcHInternet hReq = NULL;
    u8 *buf = NULL;

    if (!pCrackUrl(url_w, 0, 0, &uc) || (uc.nScheme != FC_INTERNET_SCHEME_HTTP && uc.nScheme != FC_INTERNET_SCHEME_HTTPS)) {
        cstr_fmt(resp->err, sizeof(resp->err), "WinHttpCrackUrl failed");
        goto cleanup;
    }
    if (uc.dwUrlPathLength == 0) {
        path_w[0] = L'/';
        path_w[1] = L'\0';
    }

    hSession = pOpen(L"FastC-Updater/1.0", FC_WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, NULL, NULL, 0);
    if (!hSession) {
        hSession = pOpen(L"FastC-Updater/1.0", FC_WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    }
    if (!hSession) {
        cstr_fmt(resp->err, sizeof(resp->err), "WinHttpOpen failed (%u)", (u32)GetLastError());
        goto cleanup;
    }
    if (pTimeouts) {
        int tms = (int)(req->timeout_ms > 0 ? req->timeout_ms : 15000u);
        pTimeouts(hSession, tms < 8000 ? tms : 8000, tms < 8000 ? tms : 8000, tms, tms);
    }
    hConnect = pConnect(hSession, host_w, uc.nPort, 0);
    if (!hConnect) {
        cstr_fmt(resp->err, sizeof(resp->err), "WinHttpConnect failed (%u)", (u32)GetLastError());
        goto cleanup;
    }
    DWORD req_flags = (uc.nScheme == FC_INTERNET_SCHEME_HTTPS) ? (DWORD)FC_WINHTTP_FLAG_SECURE : 0u;
    hReq = pOpenReq(hConnect, L"GET", path_w, NULL, NULL, NULL, req_flags);
    if (!hReq) {
        cstr_fmt(resp->err, sizeof(resp->err), "WinHttpOpenRequest failed (%u)", (u32)GetLastError());
        goto cleanup;
    }
    if (req->range_header && req->range_header[0] && pAddHdr) {
        char rh[96];
        cstr_fmt(rh, sizeof(rh), "Range: %s\r\n", req->range_header);
        wchar_t *rh_w = win_utf8_to_wide_alloc(rh);
        if (rh_w) {
            pAddHdr(hReq, rh_w, (DWORD)-1, FC_WINHTTP_ADDREQ_FLAG_ADD | FC_WINHTTP_ADDREQ_FLAG_REPLACE);
            free(rh_w);
        }
    }
    if (req->extra_headers && req->extra_headers[0] && pAddHdr) {
        s8 rem = s8_from_cstr(req->extra_headers);
        while (rem.len > 0) {
            s8_cut_result ln = s8_cut(rem, '\n');
            s8 line = s8_trim(ln.ok ? ln.head : rem);
            rem = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
            if (line.len <= 0) continue;
            char hb[280];
            char hline[256];
            s8_copy_z(line, hline, sizeof(hline));
            cstr_fmt(hb, sizeof(hb), "%s\r\n", hline);
            wchar_t *hw = win_utf8_to_wide_alloc(hb);
            if (hw) {
                pAddHdr(hReq, hw, (DWORD)-1, FC_WINHTTP_ADDREQ_FLAG_ADD | FC_WINHTTP_ADDREQ_FLAG_REPLACE);
                free(hw);
            }
        }
    }
    if (!pSend(hReq, NULL, 0, NULL, 0, 0, 0) || !pRecvResp(hReq, NULL)) {
        cstr_fmt(resp->err, sizeof(resp->err), "HTTP request failed (err %u)", (u32)GetLastError());
        goto cleanup;
    }

    DWORD status = 0;
    DWORD status_sz = sizeof(status);
    pQueryHdr(hReq, FC_WINHTTP_QUERY_STATUS_CODE | FC_WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &status_sz, NULL);
    resp->status_code = (i32)status;

    u64 content_len = 0;
    wchar_t cl_w[32];
    DWORD cl_sz = sizeof(cl_w);
    if (pQueryHdr(hReq, FC_WINHTTP_QUERY_CONTENT_LENGTH, NULL, cl_w, &cl_sz, NULL)) {
        char cl_u8[32];
        if (win_wide_to_utf8(cl_w, cl_u8, sizeof(cl_u8))) {
            i64 v = cstr_parse_i64_prefix(cl_u8, NULL);
            if (v > 0) content_len = (u64)v;
        }
    }

    usize max_bytes = req->max_bytes > 0 ? req->max_bytes : (64u * 1024u * 1024u);
    if (content_len > (u64)max_bytes) {
        cstr_fmt(resp->err, sizeof(resp->err), "Response Content-Length exceeds limit");
        goto cleanup;
    }

    usize cap = content_len > 0 ? (usize)content_len + 1u : 16384u;
    buf = (u8 *)os_mem_alloc(cap);
    if (!buf) {
        cstr_fmt(resp->err, sizeof(resp->err), "Out of memory");
        goto cleanup;
    }
    usize len = 0;
    u8 chunk[16384];
    for (;;) {
        if (req->cancel_flag && __atomic_load_n(req->cancel_flag, __ATOMIC_ACQUIRE)) {
            resp->cancelled = 1;
            cstr_fmt(resp->err, sizeof(resp->err), "Download cancelled");
            goto cleanup;
        }
        DWORD rd = 0;
        if (!pReadData(hReq, chunk, sizeof(chunk), &rd)) {
            cstr_fmt(resp->err, sizeof(resp->err), "WinHttpReadData failed (%u)", (u32)GetLastError());
            goto cleanup;
        }
        if (rd == 0) break;
        if ((usize)rd > max_bytes || len > max_bytes - (usize)rd) {
            cstr_fmt(resp->err, sizeof(resp->err), "Response exceeded size limit");
            goto cleanup;
        }
        if (len + (usize)rd + 1u > cap) {
            usize next = cap * 2u;
            while (next < len + (usize)rd + 1u) next *= 2u;
            if (next > max_bytes + 1u) next = max_bytes + 1u;
            u8 *grown = (u8 *)os_mem_realloc(buf, next);
            if (!grown) {
                cstr_fmt(resp->err, sizeof(resp->err), "Out of memory");
                goto cleanup;
            }
            buf = grown;
            cap = next;
        }
        MemoryCopy(buf + len, chunk, (usize)rd);
        len += (usize)rd;
        if (req->on_progress) req->on_progress((u64)len, content_len, req->progress_ctx);
    }
    buf[len] = '\0';
    resp->body = buf;
    resp->body_len = len;
    buf = NULL;
    ok = 1;

cleanup:
    if (buf) os_mem_free(buf);
    if (hReq) pClose(hReq);
    if (hConnect) pClose(hConnect);
    if (hSession) pClose(hSession);
    free(url_w);
    FreeLibrary(lib);
    return ok;
}

/* ---- TCP Server Stubs (Windows standalone apps run updater client only; server runs on Linux Host/CLI) ---- */
OsTcpServer *os_tcp_listen(const char *bind_ip, u16 port, char *err_buf, usize err_cap) {
    (void)bind_ip;
    (void)port;
    if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "TCP server not enabled in Win32 standalone");
    return NULL;
}
u16 os_tcp_server_port(OsTcpServer *srv) {
    (void)srv;
    return 0;
}
OsTcpConn *os_tcp_accept(OsTcpServer *srv, i32 timeout_ms, char *peer_ip_out, usize peer_cap) {
    (void)srv;
    (void)timeout_ms;
    if (peer_ip_out && peer_cap > 0) peer_ip_out[0] = '\0';
    return NULL;
}
void os_tcp_server_stop(OsTcpServer *srv) {
    (void)srv;
}
void os_tcp_server_close(OsTcpServer *srv) {
    (void)srv;
}
isize os_tcp_read(OsTcpConn *conn, void *buf, usize cap, i32 timeout_ms) {
    (void)conn;
    (void)buf;
    (void)cap;
    (void)timeout_ms;
    return -1;
}
b32 os_tcp_write_all(OsTcpConn *conn, const void *data, usize len, i32 timeout_ms) {
    (void)conn;
    (void)data;
    (void)len;
    (void)timeout_ms;
    return 0;
}
void os_tcp_close(OsTcpConn *conn) {
    (void)conn;
}
b32 os_local_lan_ip(char *out, usize cap) {
    if (out && cap > 0) out[0] = '\0';
    return 0;
}
