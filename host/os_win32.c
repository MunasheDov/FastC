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
