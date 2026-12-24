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

static b32 win_has_win32_device_prefix(const wchar_t *w) {
    return w && w[0] == L'\\' && w[1] == L'\\' &&
           (w[2] == L'?' || w[2] == L'.') && w[3] == L'\\';
}

static b32 win_is_drive_abs_w(const wchar_t *w) {
    if (!w) return 0;
    wchar_t c = w[0];
    b32 alpha = (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
    return alpha && w[1] == L':' && (w[2] == L'\\' || w[2] == L'/');
}

static void win_norm_wide_slashes(wchar_t *w) {
    if (!w) return;
    for (wchar_t *p = w; *p; ++p) {
        if (*p == L'/') *p = L'\\';
    }
}

static usize win_wlen(const wchar_t *w) {
    if (!w) return 0;
    usize n = 0;
    while (w[n]) n++;
    return n;
}

static b32 utf8_to_wide_long(const char *utf8, wchar_t *out, i32 cap) {
    if (!utf8 || !utf8[0] || !out || cap <= 0) return 0;
    out[0] = L'\0';
    int need = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (need <= 0) return 0;

    wchar_t raw_stack[512];
    wchar_t *raw = raw_stack;
    b32 raw_heap = 0;
    if (need > 512) {
        raw = (wchar_t *)malloc((usize)need * sizeof(wchar_t));
        if (!raw) return 0;
        raw_heap = 1;
    }
    int conv = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, raw, need);
    if (conv <= 0) {
        if (raw_heap) free(raw);
        return 0;
    }
    usize len = (usize)(conv - 1);

    if (win_has_win32_device_prefix(raw) || len < 240) {
        b32 ok = (len + 1 <= (usize)cap);
        if (ok) MemoryCopy(out, raw, (len + 1) * sizeof(wchar_t));
        if (raw_heap) free(raw);
        return ok;
    }

    win_norm_wide_slashes(raw);
    b32 is_unc = (raw[0] == L'\\' && raw[1] == L'\\');
    b32 is_abs = win_is_drive_abs_w(raw) || is_unc;

    wchar_t *src = raw;
    usize src_len = len;
    wchar_t *full = NULL;
    if (!is_abs) {
        DWORD full_cap = (DWORD)(cap > 1024 ? cap : 1024);
        full = (wchar_t *)malloc((usize)full_cap * sizeof(wchar_t));
        if (!full) {
            if (raw_heap) free(raw);
            return 0;
        }
        DWORD fn = GetFullPathNameW(raw, full_cap, full, NULL);
        if (fn > 0 && fn < full_cap) {
            src = full;
            src_len = (usize)fn;
            is_unc = (src[0] == L'\\' && src[1] == L'\\');
            if (win_has_win32_device_prefix(src)) {
                b32 ok = (src_len + 1 <= (usize)cap);
                if (ok) MemoryCopy(out, src, (src_len + 1) * sizeof(wchar_t));
                free(full);
                if (raw_heap) free(raw);
                return ok;
            }
        }
    }

    b32 ok = 0;
    if (src_len >= 240) {
        if (is_unc) {
            /* \\server\share -> \\?\UNC\server\share */
            const wchar_t prefix[] = L"\\\\?\\UNC\\";
            usize plen = 8;
            usize tail_len = src_len >= 2 ? src_len - 2 : 0;
            if (plen + tail_len + 1 <= (usize)cap) {
                MemoryCopy(out, prefix, plen * sizeof(wchar_t));
                MemoryCopy(out + plen, src + 2, (tail_len + 1) * sizeof(wchar_t));
                ok = 1;
            }
        } else {
            const wchar_t prefix[] = L"\\\\?\\";
            usize plen = 4;
            if (plen + src_len + 1 <= (usize)cap) {
                MemoryCopy(out, prefix, plen * sizeof(wchar_t));
                MemoryCopy(out + plen, src, (src_len + 1) * sizeof(wchar_t));
                ok = 1;
            }
        }
    } else if (src_len + 1 <= (usize)cap) {
        MemoryCopy(out, src, (src_len + 1) * sizeof(wchar_t));
        ok = 1;
    }

    if (full) free(full);
    if (raw_heap) free(raw);
    return ok;
}

static void win_strip_long_prefix_w(const wchar_t *in, wchar_t *out, usize out_cap) {
    if (!out || out_cap == 0) return;
    out[0] = L'\0';
    if (!in) return;
    if (in[0] == L'\\' && in[1] == L'\\' && in[2] == L'?' && in[3] == L'\\') {
        if ((in[4] == L'U' || in[4] == L'u') &&
            (in[5] == L'N' || in[5] == L'n') &&
            (in[6] == L'C' || in[6] == L'c') &&
            in[7] == L'\\') {
            usize tail_len = win_wlen(in + 8);
            if (tail_len + 3 <= out_cap) {
                out[0] = L'\\';
                out[1] = L'\\';
                MemoryCopy(out + 2, in + 8, (tail_len + 1) * sizeof(wchar_t));
                return;
            }
        } else if (((in[4] >= L'A' && in[4] <= L'Z') ||
                    (in[4] >= L'a' && in[4] <= L'z')) &&
                   in[5] == L':' && in[6] == L'\\') {
            usize tail_len = win_wlen(in + 4);
            if (tail_len + 1 <= out_cap) {
                MemoryCopy(out, in + 4, (tail_len + 1) * sizeof(wchar_t));
                return;
            }
        }
    }
    usize len = win_wlen(in);
    if (len >= out_cap) len = out_cap - 1;
    MemoryCopy(out, in, len * sizeof(wchar_t));
    out[len] = L'\0';
}

static b32 win32_is_transient_lock_err(DWORD err) {
    return err == ERROR_SHARING_VIOLATION ||
           err == ERROR_ACCESS_DENIED ||
           err == ERROR_LOCK_VIOLATION;
}

static BOOL win32_move_file_retry(const wchar_t *src, const wchar_t *dst, DWORD flags) {
    static const DWORD delays[5] = { 10, 20, 40, 80, 120 };
    for (i32 attempt = 0; attempt < 6; ++attempt) {
        if (MoveFileExW(src, dst, flags)) return TRUE;
        DWORD err = GetLastError();
        if (attempt == 5 || !win32_is_transient_lock_err(err)) {
            SetLastError(err);
            return FALSE;
        }
        Sleep(delays[attempt]);
    }
    return FALSE;
}

static BOOL win32_delete_file_retry(const wchar_t *path) {
    static const DWORD delays[5] = { 10, 20, 40, 80, 120 };
    for (i32 attempt = 0; attempt < 6; ++attempt) {
        if (DeleteFileW(path)) return TRUE;
        DWORD err = GetLastError();
        if (attempt == 5 || !win32_is_transient_lock_err(err)) {
            SetLastError(err);
            return FALSE;
        }
        Sleep(delays[attempt]);
    }
    return FALSE;
}

#ifndef IO_REPARSE_TAG_MOUNT_POINT
#define IO_REPARSE_TAG_MOUNT_POINT (0xA0000003u)
#endif
#ifndef IO_REPARSE_TAG_SYMLINK
#define IO_REPARSE_TAG_SYMLINK (0xA000000Cu)
#endif

static b32 win32_is_symlink_reparse(DWORD attrs, DWORD reparse_tag) {
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0) return 0;
    return (reparse_tag == IO_REPARSE_TAG_SYMLINK ||
            reparse_tag == IO_REPARSE_TAG_MOUNT_POINT) ? 1 : 0;
}

static DWORD win32_query_reparse_tag(const wchar_t *wpath) {
    WIN32_FIND_DATAW wfd;
    HANDLE h = FindFirstFileW(wpath, &wfd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD tag = wfd.dwReserved0;
    FindClose(h);
    return tag;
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

#define WIN_HANDLE_SLOTS 64
static HANDLE g_win_handle_slots[WIN_HANDLE_SLOTS];

b32 os_file_write_handle(i32 handle, const void *data, usize len) {
    if (handle == 1) {
        os_stdout_write((const char *)data, len);
        return 1;
    }
    if (handle == 2) {
        os_stderr_write((const char *)data, len);
        return 1;
    }
    if (handle < 3 || handle >= 3 + WIN_HANDLE_SLOTS) return 0;
    HANDLE h = g_win_handle_slots[handle - 3];
    if (!h || h == INVALID_HANDLE_VALUE) return 0;
    const u8 *p = (const u8 *)data;
    usize left = len;
    while (left > 0) {
        DWORD chunk = (DWORD)(left > 0x40000000u ? 0x40000000u : left);
        DWORD wrote = 0;
        if (!WriteFile(h, p, chunk, &wrote, NULL) || wrote == 0) return 0;
        p += wrote;
        left -= (usize)wrote;
    }
    return 1;
}

i32 os_file_open_append(const char *path, b32 create_truncate) {
    if (!path || !path[0]) return -1;
    wchar_t w[OS_PATH_MAX];
    if (!utf8_to_wide_long(path, w, OS_PATH_MAX)) return -1;
    HANDLE h = CreateFileW(w, FILE_APPEND_DATA, FILE_SHARE_READ, NULL,
                           create_truncate ? CREATE_ALWAYS : OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    for (i32 i = 0; i < WIN_HANDLE_SLOTS; ++i) {
        if (!g_win_handle_slots[i]) {
            g_win_handle_slots[i] = h;
            return i + 3;
        }
    }
    CloseHandle(h);
    return -1;
}

void os_file_close_handle(i32 handle) {
    if (handle < 3 || handle >= 3 + WIN_HANDLE_SLOTS) return;
    HANDLE h = g_win_handle_slots[handle - 3];
    if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
    g_win_handle_slots[handle - 3] = NULL;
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
    usize start = 1;
    if (len >= 2 && tmp[0] == '/' && tmp[1] == '/') {
        /* Skip //server/share prefix on UNC paths */
        usize slashes = 0;
        start = len;
        for (usize j = 2; j < len; ++j) {
            if (tmp[j] == '/') {
                slashes++;
                if (slashes == 2) {
                    start = j + 1;
                    break;
                }
            }
        }
    }
    wchar_t w[OS_PATH_MAX];
    for (usize i = start; i <= len; ++i) {
        if (tmp[i] == '/' || tmp[i] == '\0') {
            if (i == 2 && tmp[1] == ':') continue;
            char saved = tmp[i];
            tmp[i] = '\0';
            if (utf8_to_wide_long(tmp, w, OS_PATH_MAX)) {
                CreateDirectoryW(w, NULL);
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

typedef int (WINAPI *PFN_LCIDToLocaleName)(LCID, LPWSTR, int, DWORD);
typedef int (WINAPI *PFN_GetUserDefaultLocaleName)(LPWSTR, int);

b32 os_default_lang(char *out, usize cap) {
    if (!out || cap < 3u) return 0;
    s8_copy_z(s8_lit("en"), out, cap);

    WCHAR wbuf[85];
    wbuf[0] = 0;
    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    LANGID ui_lang = GetUserDefaultUILanguage();

    if (k32) {
        PFN_LCIDToLocaleName p_lcid =
            (PFN_LCIDToLocaleName)(void *)GetProcAddress(k32, "LCIDToLocaleName");
        if (p_lcid) {
            p_lcid(MAKELCID(ui_lang, SORT_DEFAULT), wbuf, 85, 0);
        }
        if (!wbuf[0]) {
            PFN_GetUserDefaultLocaleName p_loc =
                (PFN_GetUserDefaultLocaleName)(void *)GetProcAddress(k32, "GetUserDefaultLocaleName");
            if (p_loc) p_loc(wbuf, 85);
        }
    }

    if (wbuf[0]) {
        char tok[16];
        u32 n = 0u;
        for (u32 i = 0u; i < 84u && wbuf[i] && n + 1u < sizeof(tok); ++i) {
            WCHAR wc = wbuf[i];
            if (wc == L'-' || wc == L'_' || wc == L'.' || wc == L'@') break;
            if ((wc >= L'a' && wc <= L'z') || (wc >= L'A' && wc <= L'Z')) {
                tok[n++] = (char)ascii_lower((u8)wc);
            } else {
                n = 0u;
                break;
            }
        }
        tok[n] = '\0';
        if (n >= 2u) {
            s8_copy_z(s8_from_cstr(tok), out, cap);
            return 1;
        }
    }

    /* Windows XP fallback via PRIMARYLANGID(GetUserDefaultUILanguage()). */
    if (PRIMARYLANGID(ui_lang) == LANG_JAPANESE) {
        s8_copy_z(s8_lit("ja"), out, cap);
    }
    return 1;
}

typedef struct {
    DWORD Data1;
    WORD  Data2;
    WORD  Data3;
    BYTE  Data4[8];
} FcGuid;

b32 os_music_dir(char *out, usize cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';

    /* FOLDERID_Music = {4BD8D571-6D19-48D3-BE97-422220080E43} */
    static const FcGuid k_folder_music = {
        0x4BD8D571u, 0x6D19u, 0x48D3u,
        { 0xBE, 0x97, 0x42, 0x22, 0x20, 0x08, 0x0E, 0x43 }
    };
    typedef LONG (WINAPI *FnSHGetKnownFolderPath)(const FcGuid *, DWORD, HANDLE, LPWSTR *);
    typedef void (WINAPI *FnCoTaskMemFree)(LPVOID);

    HMODULE shell = LoadLibraryW(L"shell32.dll");
    HMODULE ole = LoadLibraryW(L"ole32.dll");
    if (shell && ole) {
        FnSHGetKnownFolderPath pKnown =
            (FnSHGetKnownFolderPath)(void *)GetProcAddress(shell, "SHGetKnownFolderPath");
        FnCoTaskMemFree pCoFree =
            (FnCoTaskMemFree)(void *)GetProcAddress(ole, "CoTaskMemFree");
        if (pKnown && pCoFree) {
            LPWSTR wpath = NULL;
            if (pKnown(&k_folder_music, 0, NULL, &wpath) == 0 && wpath && wpath[0]) {
                wchar_t stripped[OS_PATH_MAX];
                win_strip_long_prefix_w(wpath, stripped, OS_PATH_MAX);
                b32 ok = win_wide_to_utf8(stripped, out, cap);
                pCoFree(wpath);
                FreeLibrary(ole);
                FreeLibrary(shell);
                if (ok && out[0]) {
                    win_norm_slashes(out);
                    usize n = cstr_len(out);
                    while (n > 1 && out[n - 1] == '/') out[--n] = '\0';
                    return 1;
                }
            } else if (wpath) {
                pCoFree(wpath);
            }
        }
    }
    if (ole) FreeLibrary(ole);
    if (shell) FreeLibrary(shell);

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
    wchar_t wpath[OS_PATH_MAX];
    if (!utf8_to_wide_long(path, wpath, OS_PATH_MAX)) return 0;
    wchar_t wresolved[OS_PATH_MAX];
    DWORD n = 0;
    typedef DWORD (WINAPI *FnGetFinalPathNameByHandleW)(HANDLE, LPWSTR, DWORD, DWORD);
    static FnGetFinalPathNameByHandleW s_get_final = NULL;
    static b32 s_final_probed = 0;
    if (!s_final_probed) {
        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        if (k32) {
            s_get_final = (FnGetFinalPathNameByHandleW)(void *)GetProcAddress(k32, "GetFinalPathNameByHandleW");
        }
        s_final_probed = 1;
    }
    if (s_get_final) {
        HANDLE h = CreateFileW(wpath, 0,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            n = s_get_final(h, wresolved, OS_PATH_MAX, FILE_NAME_NORMALIZED);
            CloseHandle(h);
        }
    }
    if (n == 0 || n >= OS_PATH_MAX) {
        n = GetFullPathNameW(wpath, OS_PATH_MAX, wresolved, NULL);
        if (n == 0 || n >= OS_PATH_MAX) return 0;
    }
    wchar_t wclean[OS_PATH_MAX];
    win_strip_long_prefix_w(wresolved, wclean, OS_PATH_MAX);
    if (!win_wide_to_utf8(wclean, out, cap)) return 0;
    win_norm_slashes(out);
    return 1;
}

static i64 win_filetime_to_unix_nsec(FILETIME ft) {
    u64 v = ((u64)ft.dwHighDateTime << 32) | (u64)ft.dwLowDateTime;
    return (i64)((v % 10000000ULL) * 100ULL);
}

static i32 win_ext_eq_w(const wchar_t *dot, const wchar_t *ext) {
    while (*dot && *ext) {
        wchar_t a = *dot;
        wchar_t b = *ext;
        if (a >= L'A' && a <= L'Z') a += 32;
        if (b >= L'A' && b <= L'Z') b += 32;
        if (a != b) return 0;
        dot++;
        ext++;
    }
    return *dot == 0 && *ext == 0;
}

static i32 win_exec_name_w(const wchar_t *name) {
    if (!name) return 0;
    const wchar_t *dot = NULL;
    for (const wchar_t *p = name; *p; ++p) {
        if (*p == L'/' || *p == L'\\') dot = NULL;
        else if (*p == L'.') dot = p;
    }
    if (!dot) return 0;
    return win_ext_eq_w(dot, L".exe") || win_ext_eq_w(dot, L".bat") ||
           win_ext_eq_w(dot, L".cmd") || win_ext_eq_w(dot, L".com");
}

static void win_fill_stat_fad(OsStat *out, const WIN32_FILE_ATTRIBUTE_DATA *fad,
                              const wchar_t *wpath) {
    out->exists = 1;
    out->is_dir = (fad->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    out->is_file = !out->is_dir;
    if (fad->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        DWORD tag = win32_query_reparse_tag(wpath);
        out->is_symlink = win32_is_symlink_reparse(fad->dwFileAttributes, tag);
    } else {
        out->is_symlink = 0;
    }
    out->is_executable = (!out->is_dir && win_exec_name_w(wpath)) ? 1 : 0;
    out->owned_by_user = 1;
    out->size = ((u64)fad->nFileSizeHigh << 32) | (u64)fad->nFileSizeLow;
    out->ctime_sec = win_filetime_to_unix_sec(fad->ftCreationTime);
    out->mtime_sec = win_filetime_to_unix_sec(fad->ftLastWriteTime);
    out->mtime_nsec = win_filetime_to_unix_nsec(fad->ftLastWriteTime);
    if (out->ctime_sec <= 0) out->ctime_sec = out->mtime_sec;
}

b32 os_stat(const char *path, OsStat *out) {
    if (!out) return 0;
    MemoryZero(out, sizeof(*out));
    if (!path || !path[0]) return 0;
    wchar_t wpath[OS_PATH_MAX];
    if (!utf8_to_wide_long(path, wpath, OS_PATH_MAX)) return 0;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(wpath, GetFileExInfoStandard, &fad)) return 0;
    win_fill_stat_fad(out, &fad, wpath);
    return 1;
}

b32 os_file_set_time(const char *path, i64 mtime_sec, i64 mtime_nsec) {
    if (!path || !path[0]) return 0;
    wchar_t wpath[OS_PATH_MAX];
    if (!utf8_to_wide_long(path, wpath, OS_PATH_MAX)) return 0;
    HANDLE h = CreateFileW(wpath, FILE_WRITE_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    u64 ticks = ((u64)mtime_sec + 11644473600ULL) * 10000000ULL + (u64)mtime_nsec / 100ULL;
    FILETIME ft;
    ft.dwLowDateTime = (DWORD)(ticks & 0xFFFFFFFFu);
    ft.dwHighDateTime = (DWORD)(ticks >> 32);
    b32 ok = SetFileTime(h, NULL, NULL, &ft) ? 1 : 0;
    CloseHandle(h);
    return ok;
}

b32 os_lstat(const char *path, OsStat *out) {
    if (!out) return 0;
    MemoryZero(out, sizeof(*out));
    if (!path || !path[0]) return 0;
    wchar_t wpath[OS_PATH_MAX];
    if (!utf8_to_wide_long(path, wpath, OS_PATH_MAX)) return 0;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(wpath, GetFileExInfoStandard, &fad)) return 0;
    win_fill_stat_fad(out, &fad, wpath);
    return 1;
}

b32 os_file_readable(const char *path) {
    if (!path || !path[0]) return 0;
    wchar_t wpath[OS_PATH_MAX];
    if (!utf8_to_wide_long(path, wpath, OS_PATH_MAX)) return 0;
    HANDLE h = CreateFileW(wpath, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    CloseHandle(h);
    return 1;
}

b32 os_file_read_prefix(const char *path, void *dst, usize cap, usize *out_len, b32 *out_truncated) {
    if (out_len) *out_len = 0;
    if (out_truncated) *out_truncated = 0;
    if (!path || !path[0] || !dst || cap == 0) return 0;
    wchar_t wpath[OS_PATH_MAX];
    if (!utf8_to_wide_long(path, wpath, OS_PATH_MAX)) return 0;
    HANDLE h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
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
    wchar_t wpath[OS_PATH_MAX];
    if (!utf8_to_wide_long(path, wpath, OS_PATH_MAX)) return NULL;
    HANDLE h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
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

static b32 win_write_all_handle(HANDLE h, const void *data, usize len) {
    if (!data && len > 0) return 0;
    const u8 *src = (const u8 *)data;
    usize written_total = 0;
    while (written_total < len) {
        DWORD chunk = (DWORD)((len - written_total) > (1u << 24) ? (1u << 24) : (len - written_total));
        DWORD w = 0;
        if (!WriteFile(h, src + written_total, chunk, &w, NULL) || w == 0) return 0;
        written_total += (usize)w;
    }
    return 1;
}

static volatile LONG g_atomic_tmp_seq = 0;

b32 os_file_write_atomic_parts(const char *path, const void *head, usize head_len,
                               const void *body, usize body_len) {
    if (!path || !path[0]) return 0;
    os_dir_ensure_parent(path);
    u32 seq = (u32)InterlockedIncrement(&g_atomic_tmp_seq);
    char tmp_path[OS_PATH_MAX];
    i32 tmp_n = cstr_fmt(tmp_path, sizeof(tmp_path), "%s.tmp.%u.%u.%u",
                         path,
                         (u32)GetCurrentProcessId(),
                         (u32)GetCurrentThreadId(),
                         seq);
    if (tmp_n <= 0 || (usize)tmp_n >= sizeof(tmp_path)) return 0;
    wchar_t wtmp[OS_PATH_MAX];
    wchar_t wdst[OS_PATH_MAX];
    if (!utf8_to_wide_long(tmp_path, wtmp, OS_PATH_MAX) ||
        !utf8_to_wide_long(path, wdst, OS_PATH_MAX)) {
        return 0;
    }
    HANDLE h = CreateFileW(wtmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    b32 ok = 1;
    if (head && head_len > 0 && !win_write_all_handle(h, head, head_len)) ok = 0;
    if (ok && body && body_len > 0 && !win_write_all_handle(h, body, body_len)) ok = 0;
    if (ok) FlushFileBuffers(h);
    CloseHandle(h);
    if (ok) {
        ok = win32_move_file_retry(wtmp, wdst, MOVEFILE_REPLACE_EXISTING) ? 1 : 0;
    }
    if (!ok) win32_delete_file_retry(wtmp);
    return ok;
}

b32 os_file_write_atomic(const char *path, const void *data, usize len) {
    return os_file_write_atomic_parts(path, data, len, NULL, 0);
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
    wchar_t wglob[OS_PATH_MAX];
    if (!utf8_to_wide_long(glob, wglob, OS_PATH_MAX)) return NULL;
    OsDir *d = (OsDir *)os_mem_calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->find = FindFirstFileExW(wglob, FindExInfoBasic, &d->data, FindExSearchNameMatch, NULL,
                               FIND_FIRST_EX_LARGE_FETCH);
    if (d->find == INVALID_HANDLE_VALUE) {
        d->find = FindFirstFileW(wglob, &d->data);
    }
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
            out_stat->is_symlink = win32_is_symlink_reparse(dir->data.dwFileAttributes,
                                                            dir->data.dwReserved0);
            out_stat->is_executable = (!out_stat->is_dir && win_exec_name_w(dir->data.cFileName)) ? 1 : 0;
            out_stat->owned_by_user = 1;
            out_stat->size = ((u64)dir->data.nFileSizeHigh << 32) | (u64)dir->data.nFileSizeLow;
            out_stat->ctime_sec = win_filetime_to_unix_sec(dir->data.ftCreationTime);
            out_stat->mtime_sec = win_filetime_to_unix_sec(dir->data.ftLastWriteTime);
            out_stat->mtime_nsec = win_filetime_to_unix_nsec(dir->data.ftLastWriteTime);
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

struct OsDirWatch {
    HANDLE handle;
    wchar_t root[OS_PATH_MAX];
    BY_HANDLE_FILE_INFORMATION identity;
    i64 check_ms;
};

/* Change notifications follow a handle, not a replacement at the same path. */
static b32 win_watch_identity(const wchar_t *path, BY_HANDLE_FILE_INFORMATION *out) {
    HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    b32 ok = GetFileInformationByHandle(h, out) != 0;
    CloseHandle(h);
    return ok;
}

OsDirWatch *os_dir_watch_open(const char *root) {
    if (!root || !root[0]) return NULL;
    wchar_t wroot[OS_PATH_MAX];
    if (!utf8_to_wide_long(root, wroot, OS_PATH_MAX)) return NULL;
    DWORD flags = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                  FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE |
                  FILE_NOTIFY_CHANGE_CREATION | FILE_NOTIFY_CHANGE_ATTRIBUTES;
    BY_HANDLE_FILE_INFORMATION identity;
    if (!win_watch_identity(wroot, &identity)) return NULL;
    HANDLE h = FindFirstChangeNotificationW(wroot, TRUE, flags);
    if (h == INVALID_HANDLE_VALUE || h == NULL) return NULL;
    OsDirWatch *watch = (OsDirWatch *)os_mem_calloc(1, sizeof(*watch));
    if (!watch) {
        FindCloseChangeNotification(h);
        return NULL;
    }
    watch->handle = h;
    watch->identity = identity;
    MemoryCopy(watch->root, wroot, (win_wlen(wroot) + 1) * sizeof(*wroot));
    return watch;
}

b32 os_dir_watch_add(OsDirWatch *watch, const char *dir_path) {
    (void)dir_path;
    return watch ? 1 : 0;
}

i32 os_dir_watch_poll(OsDirWatch *watch) {
    if (!watch || !watch->handle) return 0;
    i64 now = os_now_ms();
    if (now - watch->check_ms >= 300) {
        watch->check_ms = now;
        BY_HANDLE_FILE_INFORMATION id;
        if (!win_watch_identity(watch->root, &id) ||
            id.dwVolumeSerialNumber != watch->identity.dwVolumeSerialNumber ||
            id.nFileIndexHigh != watch->identity.nFileIndexHigh ||
            id.nFileIndexLow != watch->identity.nFileIndexLow) return -1;
    }
    DWORD result = WaitForSingleObject(watch->handle, 0);
    if (result == WAIT_TIMEOUT) return 0;
    if (result != WAIT_OBJECT_0 || !FindNextChangeNotification(watch->handle)) return -1;
    return 1;
}

void os_dir_watch_close(OsDirWatch *watch) {
    if (!watch) return;
    if (watch->handle) FindCloseChangeNotification(watch->handle);
    os_mem_free(watch);
}

b32 os_temp_dir_create(const char *name, char *out, usize cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    wchar_t temp_w[OS_PATH_MAX];
    DWORD temp_len = GetTempPathW(OS_PATH_MAX, temp_w);
    if (temp_len == 0 || temp_len >= OS_PATH_MAX) return 0;
    char base[OS_PATH_MAX];
    if (!win_wide_to_utf8(temp_w, base, sizeof(base))) return 0;
    win_norm_slashes(base);
    usize base_len = cstr_len(base);
    while (base_len > 1 && base[base_len - 1] == '/') base[--base_len] = '\0';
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
    for (i32 attempt = 0; attempt < 32; ++attempt) {
        u8 rnd_bytes[8];
        if (!os_random_bytes(rnd_bytes, sizeof(rnd_bytes))) return 0;
        u64 rnd = 0;
        MemoryCopy(&rnd, rnd_bytes, sizeof(rnd));
        usize len = cstr_fmt(out, cap, "%s/%s-%016llx", base, label, rnd);
        if (len >= cap) return 0;
        wchar_t wpath[OS_PATH_MAX];
        if (!utf8_to_wide_long(out, wpath, OS_PATH_MAX)) return 0;
        if (CreateDirectoryW(wpath, NULL)) return 1;
        if (GetLastError() != ERROR_ALREADY_EXISTS) return 0;
    }
    out[0] = '\0';
    return 0;
}

b32 os_dir_remove_tree(const char *path) {
    if (!path || !path[0]) return 0;
    OsStat st;
    if (!os_lstat(path, &st)) return 1;
    wchar_t check_w[OS_PATH_MAX];
    if (!utf8_to_wide_long(path, check_w, OS_PATH_MAX)) return 0;
    if (!st.is_dir || st.is_symlink) return win32_delete_file_retry(check_w) ? 1 : 0;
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
            wchar_t child_w[OS_PATH_MAX];
            if (!utf8_to_wide_long(child, child_w, OS_PATH_MAX) ||
                !win32_delete_file_retry(child_w)) {
                ok = 0;
            }
        }
        if (descended) continue;
        if (frame->dir) {
            os_dir_close(frame->dir);
            frame->dir = NULL;
        }
        wchar_t dir_w[OS_PATH_MAX];
        if (!utf8_to_wide_long(frame->path, dir_w, OS_PATH_MAX) ||
            !RemoveDirectoryW(dir_w)) {
            ok = 0;
        }
        depth--;
    }
    os_mem_free(stack);
    return ok;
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

b32 os_cond_wait_ms(OsCond *c, OsMutex *m, u32 ms) {
    return SleepConditionVariableSRW(&c->cv, &m->lock, ms, 0) != 0;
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

b32 os_prefers_light_theme(void) {
    char env[32];
    if (os_env_get("FASTC_OS_THEME", env, sizeof(env)) && env[0]) {
        if (cstr_eq_nocase(env, "light")) return 1;
        if (cstr_eq_nocase(env, "dark")) return 0;
    }
    HMODULE adv = LoadLibraryW(L"advapi32.dll");
    if (!adv) return 0;
    typedef LONG (WINAPI *FnRegOpenKeyExW)(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY);
    typedef LONG (WINAPI *FnRegQueryValueExW)(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
    typedef LONG (WINAPI *FnRegCloseKey)(HKEY);
    FnRegOpenKeyExW p_open = (FnRegOpenKeyExW)(void *)GetProcAddress(adv, "RegOpenKeyExW");
    FnRegQueryValueExW p_query = (FnRegQueryValueExW)(void *)GetProcAddress(adv, "RegQueryValueExW");
    FnRegCloseKey p_close = (FnRegCloseKey)(void *)GetProcAddress(adv, "RegCloseKey");
    b32 is_light = 0;
    if (p_open && p_query && p_close) {
        HKEY hk = NULL;
        if (p_open(HKEY_CURRENT_USER,
                   L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                   0, KEY_READ, &hk) == ERROR_SUCCESS && hk) {
            DWORD val = 0;
            DWORD vtype = 0;
            DWORD vlen = (DWORD)sizeof(val);
            if (p_query(hk, L"AppsUseLightTheme", NULL, &vtype, (LPBYTE)&val, &vlen) == ERROR_SUCCESS &&
                vtype == REG_DWORD && vlen == (DWORD)sizeof(val)) {
                is_light = val != 0 ? 1 : 0;
            }
            p_close(hk);
        }
    }
    FreeLibrary(adv);
    return is_light;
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
    wchar_t w[OS_PATH_MAX];
    if (!utf8_to_wide_long(path, w, OS_PATH_MAX)) return 0;
    DWORD attr = GetFileAttributesW(w);
    return attr != INVALID_FILE_ATTRIBUTES ? 1 : 0;
}

b32 os_file_read(const char *path, void *dst, usize cap, usize *out_len) {
    if (out_len) *out_len = 0;
    if (!path || !path[0] || (!dst && cap > 0)) return 0;
    wchar_t w[OS_PATH_MAX];
    if (!utf8_to_wide_long(path, w, OS_PATH_MAX)) return 0;
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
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
    wchar_t w[OS_PATH_MAX];
    if (!utf8_to_wide_long(path, w, OS_PATH_MAX)) return 0;
    HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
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
    wchar_t w[OS_PATH_MAX];
    if (!utf8_to_wide_long(path, w, OS_PATH_MAX)) return 0;
    b32 ok = win32_delete_file_retry(w) ? 1 : 0;
    if (!ok) {
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) ok = 1;
    }
    return ok;
}

b32 os_file_rename(const char *src_path, const char *dst_path) {
    if (!src_path || !src_path[0] || !dst_path || !dst_path[0]) return 0;
    wchar_t sw[OS_PATH_MAX];
    wchar_t dw[OS_PATH_MAX];
    if (!utf8_to_wide_long(src_path, sw, OS_PATH_MAX) ||
        !utf8_to_wide_long(dst_path, dw, OS_PATH_MAX)) {
        return 0;
    }
    return win32_move_file_retry(sw, dw, MOVEFILE_REPLACE_EXISTING) ? 1 : 0;
}

b32 os_file_rename_noreplace(const char *src_path, const char *dst_path) {
    if (!src_path || !src_path[0] || !dst_path || !dst_path[0]) return 0;
    wchar_t sw[OS_PATH_MAX];
    wchar_t dw[OS_PATH_MAX];
    if (!utf8_to_wide_long(src_path, sw, OS_PATH_MAX) ||
        !utf8_to_wide_long(dst_path, dw, OS_PATH_MAX)) {
        return 0;
    }
    return win32_move_file_retry(sw, dw, 0) ? 1 : 0;
}

b32 os_file_mkdir(const char *path) {
    if (!path || !path[0]) return 0;
    wchar_t w[OS_PATH_MAX];
    if (!utf8_to_wide_long(path, w, OS_PATH_MAX)) return 0;
    if (CreateDirectoryW(w, NULL)) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        DWORD attrs = GetFileAttributesW(w);
        return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
    }
    return 0;
}

b32 os_symlink_read(const char *path, char *out, usize cap) {
    (void)path;
    (void)out;
    (void)cap;
    return 0;
}

b32 os_symlink_create(const char *target, const char *link_path) {
    if (!target || !target[0] || !link_path || !link_path[0]) return 0;
    wchar_t tw[OS_PATH_MAX];
    wchar_t lw[OS_PATH_MAX];
    if (!utf8_to_wide_long(target, tw, OS_PATH_MAX) ||
        !utf8_to_wide_long(link_path, lw, OS_PATH_MAX)) {
        return 0;
    }
    DWORD attrs = GetFileAttributesW(tw);
    DWORD flags = (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY))
        ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0;
    return CreateSymbolicLinkW(lw, tw, flags) ? 1 : 0;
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
    wchar_t w[OS_PATH_MAX];
    if (!utf8_to_wide_long(path, w, OS_PATH_MAX)) return 0;
    b32 ok = win32_delete_file_retry(w) ? 1 : 0;
    if (!ok) {
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            ok = 1;
        } else {
            MoveFileExW(w, NULL, MOVEFILE_DELAY_UNTIL_REBOOT);
        }
    }
    return ok;
}

b32 os_file_hardlink(const char *existing_path, const char *new_path) {
    if (!existing_path || !existing_path[0] || !new_path || !new_path[0]) return 0;
    wchar_t ew[OS_PATH_MAX];
    wchar_t nw[OS_PATH_MAX];
    if (!utf8_to_wide_long(existing_path, ew, OS_PATH_MAX) ||
        !utf8_to_wide_long(new_path, nw, OS_PATH_MAX)) {
        return 0;
    }
    win32_delete_file_retry(nw);
    return CreateHardLinkW(nw, ew, NULL) ? 1 : 0;
}

b32 os_file_make_executable(const char *path) {
    (void)path;
    return 1;
}

b32 os_file_read_range(const char *path, u64 offset, void *dst, usize len, usize *out_len) {
    if (out_len) *out_len = 0;
    if (!path || !path[0] || (!dst && len > 0)) return 0;
    wchar_t w[OS_PATH_MAX];
    if (!utf8_to_wide_long(path, w, OS_PATH_MAX)) return 0;
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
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

static i64 os_spawn_detached_impl(const char *exe_path, const char *cwd,
                                  const char *const *argv,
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
    wchar_t *cwd_w = (cwd && cwd[0]) ? win_utf8_to_wide_alloc(cwd) : NULL;
    out_free(&cmd);
    if (!exe_w || !cmd_w || ((cwd && cwd[0]) && !cwd_w)) {
        free(exe_w);
        free(cmd_w);
        free(cwd_w);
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
                             NULL, cwd_w, &si, &pi);
    DWORD gle = ok ? 0 : GetLastError();
    free(exe_w);
    free(cmd_w);
    free(cwd_w);
    if (!ok) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "CreateProcessW failed (err %u)", (u32)gle);
        return -1;
    }
    i64 pid = (i64)pi.dwProcessId;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return pid;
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

/* Piped child-process primitives are only used by the native POSIX test harness. */
i64 os_child_spawn(const char *const *argv, const char *const *env_kv,
                   i32 *out_stdin_fd, i32 *out_stdout_fd,
                   char *err_buf, usize err_cap) {
    (void)argv;
    (void)env_kv;
    if (out_stdin_fd) *out_stdin_fd = -1;
    if (out_stdout_fd) *out_stdout_fd = -1;
    if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "piped child spawn unavailable on Win32");
    return -1;
}

void os_child_terminate_group(i64 pid, b32 force_kill) {
    (void)pid;
    (void)force_kill;
}

b32 os_child_status_ok(i32 status) {
    return status == 0;
}

isize os_ipc_read_some_deadline(i32 fd, void *buf, usize cap, u64 deadline_ns) {
    (void)fd;
    (void)buf;
    (void)cap;
    (void)deadline_ns;
    return 0;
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

typedef struct {
    BOOL   fAutoDetect;
    LPWSTR lpszAutoConfigUrl;
    LPWSTR lpszProxy;
    LPWSTR lpszProxyBypass;
} FcWinHttpIeProxyConfig;

enum {
    FC_WINHTTP_ACCESS_TYPE_DEFAULT_PROXY     = 0,
    FC_WINHTTP_ACCESS_TYPE_NAMED_PROXY       = 3,
    FC_WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY   = 4,
    FC_INTERNET_SCHEME_HTTP                  = 1,
    FC_INTERNET_SCHEME_HTTPS                 = 2,
    FC_WINHTTP_FLAG_SECURE                   = 0x00800000,
    FC_WINHTTP_ADDREQ_FLAG_ADD               = 0x20000000,
    FC_WINHTTP_ADDREQ_FLAG_REPLACE           = 0x80000000,
    FC_WINHTTP_QUERY_CONTENT_LENGTH          = 5,
    FC_WINHTTP_QUERY_DATE                    = 9,
    FC_WINHTTP_QUERY_STATUS_CODE             = 19,
    FC_WINHTTP_QUERY_LOCATION                = 33,
    FC_WINHTTP_QUERY_FLAG_NUMBER             = 0x20000000,
    FC_WINHTTP_OPTION_AUTOLOGON_POLICY       = 77,
    FC_WINHTTP_OPTION_SECURE_PROTOCOLS       = 84,
    FC_WINHTTP_OPTION_REDIRECT_POLICY        = 88,
    FC_WINHTTP_OPTION_REDIRECT_POLICY_NEVER  = 0,
    FC_WINHTTP_AUTOLOGON_SECURITY_LEVEL_LOW  = 2,
    FC_WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2   = 0x00000800,
    FC_WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3   = 0x00002000,
    FC_WINHTTP_AUTH_TARGET_PROXY             = 1,
    FC_WINHTTP_AUTH_SCHEME_NTLM              = 0x00000002,
    FC_WINHTTP_AUTH_SCHEME_NEGOTIATE         = 0x00000010,
};

typedef FcHInternet (WINAPI *FnWinHttpOpen)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
typedef FcHInternet (WINAPI *FnWinHttpConnect)(FcHInternet, LPCWSTR, WORD, DWORD);
typedef FcHInternet (WINAPI *FnWinHttpOpenRequest)(FcHInternet, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR *, DWORD);
typedef BOOL (WINAPI *FnWinHttpSetTimeouts)(FcHInternet, int, int, int, int);
typedef BOOL (WINAPI *FnWinHttpSetOption)(FcHInternet, DWORD, LPVOID, DWORD);
typedef BOOL (WINAPI *FnWinHttpSetCredentials)(FcHInternet, DWORD, DWORD, LPCWSTR, LPCWSTR, LPVOID);
typedef BOOL (WINAPI *FnWinHttpQueryAuthSchemes)(FcHInternet, LPDWORD, LPDWORD, LPDWORD);
typedef BOOL (WINAPI *FnWinHttpGetIeProxyCfg)(FcWinHttpIeProxyConfig *);
typedef BOOL (WINAPI *FnWinHttpAddRequestHeaders)(FcHInternet, LPCWSTR, DWORD, DWORD);
typedef BOOL (WINAPI *FnWinHttpSendRequest)(FcHInternet, LPCWSTR, DWORD, LPVOID, DWORD, DWORD, DWORD_PTR);
typedef BOOL (WINAPI *FnWinHttpReceiveResponse)(FcHInternet, LPVOID);
typedef BOOL (WINAPI *FnWinHttpQueryHeaders)(FcHInternet, DWORD, LPCWSTR, LPVOID, LPDWORD, LPDWORD);
typedef BOOL (WINAPI *FnWinHttpReadData)(FcHInternet, LPVOID, DWORD, LPDWORD);
typedef BOOL (WINAPI *FnWinHttpCloseHandle)(FcHInternet);
typedef BOOL (WINAPI *FnWinHttpCrackUrl)(LPCWSTR, DWORD, DWORD, FcUrlComponentsW *);

static b32 win_ascii_is_digit(char c) {
    return c >= '0' && c <= '9';
}

static char win_ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static b32 win_hdr_is_fc_token(s8 line) {
    static const char k_tok[] = "x-fc-token:";
    if (line.len < 11) return 0;
    for (usize i = 0; i < 11; ++i) {
        if (win_ascii_lower(line.data[i]) != k_tok[i]) return 0;
    }
    return 1;
}

static b32 win_parse_fixed_u32(const char *s, usize digits, u32 *out) {
    u32 v = 0;
    for (usize i = 0; i < digits; ++i) {
        if (!win_ascii_is_digit(s[i])) return 0;
        v = v * 10u + (u32)(s[i] - '0');
    }
    *out = v;
    return 1;
}

static i32 win_parse_http_month(const char *m) {
    static const char *const k_months[12] = {
        "jan", "feb", "mar", "apr", "may", "jun",
        "jul", "aug", "sep", "oct", "nov", "dec"
    };
    char lo[4];
    lo[0] = win_ascii_lower(m[0]);
    lo[1] = win_ascii_lower(m[1]);
    lo[2] = win_ascii_lower(m[2]);
    lo[3] = '\0';
    for (i32 i = 0; i < 12; ++i) {
        if (lo[0] == k_months[i][0] && lo[1] == k_months[i][1] && lo[2] == k_months[i][2]) {
            return i + 1;
        }
    }
    return 0;
}

/* Howard Hinnant days_from_civil (Gregorian calendar, pure integer math). */
static i64 win_days_from_civil(i64 y, u32 m, u32 d) {
    y -= (m <= 2u) ? 1 : 0;
    i64 era = (y >= 0 ? y : y - 399) / 400;
    u64 yoe = (u64)(y - era * 400);
    u64 mp = (u64)(m > 2u ? m - 3u : m + 9u);
    u64 doy = (153u * mp + 2u) / 5u + (u64)d - 1u;
    u64 doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + (i64)doe - 719468;
}

/* Parses RFC 7231 IMF-fixdate, e.g. "Fri, 18 Dec 2026 22:00:00 GMT". */
static i64 win_parse_http_date(const char *s) {
    if (!s || !s[0]) return 0;
    const char *comma = cstr_find_char(s, ',');
    const char *p = comma ? comma + 1 : s;
    while (*p == ' ' || *p == '\t') p++;
    u32 day = 0;
    u32 year = 0;
    u32 hour = 0;
    u32 minute = 0;
    u32 second = 0;
    if (cstr_len(p) < 20) return 0;
    if (!win_parse_fixed_u32(p, 2, &day)) return 0;
    p += 2;
    if (*p != ' ') return 0;
    p++;
    i32 month = win_parse_http_month(p);
    if (month <= 0) return 0;
    p += 3;
    if (*p != ' ') return 0;
    p++;
    if (!win_parse_fixed_u32(p, 4, &year)) return 0;
    p += 4;
    if (*p != ' ') return 0;
    p++;
    if (!win_parse_fixed_u32(p, 2, &hour)) return 0;
    p += 2;
    if (*p != ':') return 0;
    p++;
    if (!win_parse_fixed_u32(p, 2, &minute)) return 0;
    p += 2;
    if (*p != ':') return 0;
    p++;
    if (!win_parse_fixed_u32(p, 2, &second)) return 0;
    if (year < 1970u || year > 9999u || day < 1u || day > 31u ||
        hour > 23u || minute > 59u || second > 60u) {
        return 0;
    }
    i64 days = win_days_from_civil((i64)year, (u32)month, day);
    return days * 86400 + (i64)hour * 3600 + (i64)minute * 60 + (i64)second;
}

static void win_format_origin(int scheme, const char *host, u16 port, char *out, usize cap) {
    const char *sch = (scheme == FC_INTERNET_SCHEME_HTTPS) ? "https" : "http";
    u16 def_port = (scheme == FC_INTERNET_SCHEME_HTTPS) ? 443u : 80u;
    b32 is_v6 = (cstr_find_char(host, ':') != NULL && host[0] != '[');
    if (port == 0 || port == def_port) {
        if (is_v6) cstr_fmt(out, cap, "%s://[%s]", sch, host);
        else cstr_fmt(out, cap, "%s://%s", sch, host);
    } else {
        if (is_v6) cstr_fmt(out, cap, "%s://[%s]:%u", sch, host, (u32)port);
        else cstr_fmt(out, cap, "%s://%s:%u", sch, host, (u32)port);
    }
}

static b32 win_starts_with_nocase(const char *s, const char *prefix) {
    if (!s || !prefix) return 0;
    while (*prefix) {
        if (win_ascii_lower(*s) != win_ascii_lower(*prefix)) return 0;
        s++;
        prefix++;
    }
    return 1;
}

static b32 win_resolve_redirect_url(int cur_scheme, const char *cur_host, u16 cur_port,
                                    const char *cur_path, const char *loc,
                                    char *out, usize cap) {
    if (!loc || !loc[0] || !out || cap == 0) return 0;
    if (win_starts_with_nocase(loc, "http://") || win_starts_with_nocase(loc, "https://")) {
        s8_copy_z(s8_from_cstr(loc), out, cap);
        return 1;
    }
    if (cstr_starts_with(loc, "//")) {
        const char *sch = (cur_scheme == FC_INTERNET_SCHEME_HTTPS) ? "https" : "http";
        cstr_fmt(out, cap, "%s:%s", sch, loc);
        return 1;
    }
    char origin[384];
    win_format_origin(cur_scheme, cur_host, cur_port, origin, sizeof(origin));
    if (loc[0] == '/') {
        cstr_fmt(out, cap, "%s%s", origin, loc);
        return 1;
    }
    char base[4096];
    s8_copy_z(s8_from_cstr(cur_path && cur_path[0] ? cur_path : "/"), base, sizeof(base));
    const char *q = cstr_find_char(base, '?');
    if (q) base[(usize)(q - base)] = '\0';
    const char *frag = cstr_find_char(base, '#');
    if (frag) base[(usize)(frag - base)] = '\0';
    if (loc[0] == '?') {
        cstr_fmt(out, cap, "%s%s%s", origin, base, loc);
        return 1;
    }
    const char *sl = cstr_find_last_char(base, '/');
    if (sl) base[(usize)(sl - base) + 1] = '\0';
    else {
        base[0] = '/';
        base[1] = '\0';
    }
    cstr_fmt(out, cap, "%s%s%s", origin, base, loc);
    return 1;
}

static b32 win_check_cancelled(const OsHttpRequest *req, OsHttpResponse *resp) {
    if (req->cancel_flag && __atomic_load_n(req->cancel_flag, __ATOMIC_ACQUIRE)) {
        resp->cancelled = 1;
        cstr_fmt(resp->err, sizeof(resp->err), "Download cancelled");
        return 1;
    }
    return 0;
}

b32 os_http_get(const OsHttpRequest *req, OsHttpResponse *resp) {
    if (!resp) return 0;
    MemoryZero(resp, sizeof(*resp));
    if (!req || !req->url ||
        (!s8_starts_with_nocase(s8_from_cstr(req->url), s8_lit("http://")) &&
         !s8_starts_with_nocase(s8_from_cstr(req->url), s8_lit("https://")))) {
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
    FnWinHttpSetOption         pSetOpt     = (FnWinHttpSetOption)(void *)GetProcAddress(lib, "WinHttpSetOption");
    FnWinHttpSetCredentials    pSetCreds   = (FnWinHttpSetCredentials)(void *)GetProcAddress(lib, "WinHttpSetCredentials");
    FnWinHttpQueryAuthSchemes  pQueryAuth  = (FnWinHttpQueryAuthSchemes)(void *)GetProcAddress(lib, "WinHttpQueryAuthSchemes");
    FnWinHttpGetIeProxyCfg     pGetIeProxy = (FnWinHttpGetIeProxyCfg)(void *)GetProcAddress(lib, "WinHttpGetIEProxyConfigForCurrentUser");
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

    b32 ok = 0;
    FcHInternet hSession = NULL;
    FcHInternet hConnect = NULL;
    FcHInternet hReq = NULL;
    u8 *buf = NULL;
    char cur_url[4096];
    char orig_host[256];
    u16 orig_port = 0;
    b32 strip_token = 0;

    s8_copy_z(s8_from_cstr(req->url), cur_url, sizeof(cur_url));
    orig_host[0] = '\0';

    /* Open session: AUTOMATIC_PROXY (Win8.1+) -> IE proxy config (Win7) -> DEFAULT_PROXY */
    hSession = pOpen(L"FastC-Updater/1.0", FC_WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, NULL, NULL, 0);
    if (!hSession && pGetIeProxy) {
        FcWinHttpIeProxyConfig ie;
        MemoryZero(&ie, sizeof(ie));
        if (pGetIeProxy(&ie)) {
            if (ie.lpszProxy && ie.lpszProxy[0]) {
                hSession = pOpen(L"FastC-Updater/1.0", FC_WINHTTP_ACCESS_TYPE_NAMED_PROXY,
                                 ie.lpszProxy, ie.lpszProxyBypass, 0);
            }
            if (ie.lpszAutoConfigUrl) GlobalFree(ie.lpszAutoConfigUrl);
            if (ie.lpszProxy) GlobalFree(ie.lpszProxy);
            if (ie.lpszProxyBypass) GlobalFree(ie.lpszProxyBypass);
        }
    }
    if (!hSession) {
        hSession = pOpen(L"FastC-Updater/1.0", FC_WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    }
    if (!hSession) {
        cstr_fmt(resp->err, sizeof(resp->err), "WinHttpOpen failed (%u)", (u32)GetLastError());
        goto cleanup;
    }

    /* Enable TLS 1.2 + TLS 1.3 (fallback to TLS 1.2 on Win7/8.1). */
    if (pSetOpt) {
        DWORD protos_12_13 = FC_WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 |
                             FC_WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
        if (!pSetOpt(hSession, FC_WINHTTP_OPTION_SECURE_PROTOCOLS,
                     &protos_12_13, sizeof(protos_12_13))) {
            DWORD protos_12 = FC_WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
            pSetOpt(hSession, FC_WINHTTP_OPTION_SECURE_PROTOCOLS,
                    &protos_12, sizeof(protos_12));
        }
    }
    if (pTimeouts) {
        int tms = (int)(req->timeout_ms > 0 ? req->timeout_ms : 15000u);
        pTimeouts(hSession, tms < 8000 ? tms : 8000, tms < 8000 ? tms : 8000, tms, tms);
    }

    for (i32 hop = 0; hop <= 8; ++hop) {
        if (win_check_cancelled(req, resp)) goto cleanup;

        wchar_t *url_w = win_utf8_to_wide_alloc(cur_url);
        if (!url_w) {
            cstr_fmt(resp->err, sizeof(resp->err), "URL UTF-16 encode failed");
            goto cleanup;
        }
        wchar_t host_w[256];
        wchar_t path_w[4096];
        FcUrlComponentsW uc;
        MemoryZero(&uc, sizeof(uc));
        uc.dwStructSize = sizeof(uc);
        uc.lpszHostName = host_w;
        uc.dwHostNameLength = 256;
        uc.lpszUrlPath = path_w;
        uc.dwUrlPathLength = 4096;

        BOOL cracked = pCrackUrl(url_w, 0, 0, &uc);
        free(url_w);
        if (!cracked || (uc.nScheme != FC_INTERNET_SCHEME_HTTP && uc.nScheme != FC_INTERNET_SCHEME_HTTPS)) {
            cstr_fmt(resp->err, sizeof(resp->err), "WinHttpCrackUrl failed");
            goto cleanup;
        }
        if (uc.dwUrlPathLength == 0) {
            path_w[0] = L'/';
            path_w[1] = L'\0';
        }
        char cur_host[256];
        char cur_path[4096];
        if (!win_wide_to_utf8(host_w, cur_host, sizeof(cur_host)) ||
            !win_wide_to_utf8(path_w, cur_path, sizeof(cur_path))) {
            cstr_fmt(resp->err, sizeof(resp->err), "URL UTF-8 decode failed");
            goto cleanup;
        }
        if (hop == 0) {
            s8_copy_z(s8_from_cstr(cur_host), orig_host, sizeof(orig_host));
            orig_port = uc.nPort;
        } else if (!cstr_eq_nocase(orig_host, cur_host) || orig_port != uc.nPort) {
            strip_token = 1;
        }

        if (hReq) {
            pClose(hReq);
            hReq = NULL;
        }
        if (hConnect) {
            pClose(hConnect);
            hConnect = NULL;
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
        if (pSetOpt) {
            DWORD redir_policy = FC_WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
            pSetOpt(hReq, FC_WINHTTP_OPTION_REDIRECT_POLICY, &redir_policy, sizeof(redir_policy));
        }

        if (req->range_header && req->range_header[0] && pAddHdr) {
            char rh[256];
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
                if (strip_token && win_hdr_is_fc_token(line)) continue;
                char hline[1024];
                char hb[1056];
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

        /* Retry once on HTTP 407 proxy authentication using current Windows credentials. */
        if (status == 407u && (pSetOpt || pSetCreds)) {
            DWORD scheme = FC_WINHTTP_AUTH_SCHEME_NEGOTIATE;
            if (pQueryAuth) {
                DWORD supported = 0;
                DWORD first = 0;
                DWORD target = 0;
                if (pQueryAuth(hReq, &supported, &first, &target)) {
                    if (supported & FC_WINHTTP_AUTH_SCHEME_NEGOTIATE) {
                        scheme = FC_WINHTTP_AUTH_SCHEME_NEGOTIATE;
                    } else if (supported & FC_WINHTTP_AUTH_SCHEME_NTLM) {
                        scheme = FC_WINHTTP_AUTH_SCHEME_NTLM;
                    }
                }
            }
            if (pSetOpt) {
                DWORD autologon = FC_WINHTTP_AUTOLOGON_SECURITY_LEVEL_LOW;
                pSetOpt(hReq, FC_WINHTTP_OPTION_AUTOLOGON_POLICY, &autologon, sizeof(autologon));
            }
            if (pSetCreds) {
                pSetCreds(hReq, FC_WINHTTP_AUTH_TARGET_PROXY, scheme, NULL, NULL, NULL);
            }
            if (pSend(hReq, NULL, 0, NULL, 0, 0, 0) && pRecvResp(hReq, NULL)) {
                status = 0;
                status_sz = sizeof(status);
                pQueryHdr(hReq, FC_WINHTTP_QUERY_STATUS_CODE | FC_WINHTTP_QUERY_FLAG_NUMBER,
                          NULL, &status, &status_sz, NULL);
            }
        }

        resp->status_code = (i32)status;

        if (status == 301u || status == 302u || status == 303u ||
            status == 307u || status == 308u) {
            if (hop == 8) {
                cstr_fmt(resp->err, sizeof(resp->err), "Too many HTTP redirects");
                goto cleanup;
            }
            wchar_t loc_w[4096];
            DWORD loc_sz = sizeof(loc_w);
            if (!pQueryHdr(hReq, FC_WINHTTP_QUERY_LOCATION, NULL, loc_w, &loc_sz, NULL)) {
                cstr_fmt(resp->err, sizeof(resp->err), "Redirect missing Location header");
                goto cleanup;
            }
            char loc_u8[4096];
            if (!win_wide_to_utf8(loc_w, loc_u8, sizeof(loc_u8))) {
                cstr_fmt(resp->err, sizeof(resp->err), "Redirect Location decode failed");
                goto cleanup;
            }
            char next_url[4096];
            if (!win_resolve_redirect_url(uc.nScheme, cur_host, uc.nPort, cur_path,
                                          loc_u8, next_url, sizeof(next_url))) {
                cstr_fmt(resp->err, sizeof(resp->err), "Invalid redirect Location");
                goto cleanup;
            }
            if (uc.nScheme == FC_INTERNET_SCHEME_HTTPS && win_starts_with_nocase(next_url, "http://")) {
                cstr_fmt(resp->err, sizeof(resp->err), "Blocked HTTPS to HTTP redirect downgrade");
                goto cleanup;
            }
            s8_copy_z(s8_from_cstr(next_url), cur_url, sizeof(cur_url));
            continue;
        }
        break;
    }

    s8_copy_z(s8_from_cstr(cur_url), resp->effective_url, sizeof(resp->effective_url));

    wchar_t date_w[128];
    DWORD date_sz = sizeof(date_w);
    if (pQueryHdr(hReq, FC_WINHTTP_QUERY_DATE, NULL, date_w, &date_sz, NULL)) {
        char date_u8[128];
        if (win_wide_to_utf8(date_w, date_u8, sizeof(date_u8))) {
            resp->server_unix_sec = win_parse_http_date(date_u8);
        }
    }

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
        if (win_check_cancelled(req, resp)) goto cleanup;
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
    FreeLibrary(lib);
    return ok;
}

/* ---- TCP Server Sockets (Dynamic Winsock2 ws2_32.dll — zero static imports, IPv4 + IPv6) ---- */

typedef UINT_PTR FcSocket;
#define FC_INVALID_SOCKET ((FcSocket)(~(UINT_PTR)0))

enum {
    FC_SOCKET_ERROR   = -1,
    FC_AF_UNSPEC      = 0,
    FC_AF_INET        = 2,
    FC_AF_INET6       = 23,
    FC_SOCK_STREAM    = 1,
    FC_SOCK_DGRAM     = 2,
    FC_IPPROTO_TCP    = 6,
    FC_IPPROTO_UDP    = 17,
    FC_IPPROTO_IPV6   = 41,
    FC_SOL_SOCKET     = 0xFFFF,
    FC_SO_REUSEADDR   = 0x0004,
    FC_IPV6_V6ONLY    = 27,
    FC_AI_PASSIVE     = 1,
    FC_AI_NUMERICHOST = 4,
    FC_SD_BOTH        = 2,
};

typedef struct {
    u8 raw[4];
} FcInAddr;

typedef struct {
    u8 raw[16];
} FcIn6Addr;

typedef struct {
    USHORT   sa_family;
    char     sa_data[14];
} FcSockAddr;

typedef struct {
    USHORT   sin_family;
    USHORT   sin_port;
    FcInAddr sin_addr;
    char     sin_zero[8];
} FcSockAddrIn;

typedef struct {
    USHORT    sin6_family;
    USHORT    sin6_port;
    ULONG     sin6_flowinfo;
    FcIn6Addr sin6_addr;
    ULONG     sin6_scope_id;
} FcSockAddrIn6;

typedef struct {
    USHORT ss_family;
    char   ss_pad1[6];
    i64    ss_align;
    char   ss_pad2[112];
} FcSockAddrStorage;

typedef struct FcAddrInfo {
    int                ai_flags;
    int                ai_family;
    int                ai_socktype;
    int                ai_protocol;
    SIZE_T             ai_addrlen;
    char              *ai_canonname; /* Win32 ordering: ai_canonname precedes ai_addr */
    FcSockAddr        *ai_addr;
    struct FcAddrInfo *ai_next;
} FcAddrInfo;

typedef struct {
    UINT     fd_count;
    FcSocket fd_array[64];
} FcFdSet;

typedef struct {
    LONG tv_sec;
    LONG tv_usec;
} FcTimeVal;

typedef struct {
    BYTE pad[512];
} FcWsaData;

typedef int      (WINAPI *FnWsaStartup)(WORD, FcWsaData *);
typedef int      (WINAPI *FnWsaGetLastError)(void);
typedef FcSocket (WINAPI *FnSocket)(int, int, int);
typedef int      (WINAPI *FnSetSockOpt)(FcSocket, int, int, const char *, int);
typedef int      (WINAPI *FnBind)(FcSocket, const FcSockAddr *, int);
typedef int      (WINAPI *FnListen)(FcSocket, int);
typedef int      (WINAPI *FnGetSockName)(FcSocket, FcSockAddr *, int *);
typedef FcSocket (WINAPI *FnAccept)(FcSocket, FcSockAddr *, int *);
typedef int      (WINAPI *FnSelect)(int, FcFdSet *, FcFdSet *, FcFdSet *, const FcTimeVal *);
typedef int      (WINAPI *FnRecv)(FcSocket, char *, int, int);
typedef int      (WINAPI *FnSend)(FcSocket, const char *, int, int);
typedef int      (WINAPI *FnCloseSocket)(FcSocket);
typedef int      (WINAPI *FnShutdown)(FcSocket, int);
typedef int      (WINAPI *FnConnect)(FcSocket, const FcSockAddr *, int);
typedef int      (WINAPI *FnGetAddrInfo)(const char *, const char *, const FcAddrInfo *, FcAddrInfo **);
typedef void     (WINAPI *FnFreeAddrInfo)(FcAddrInfo *);
typedef const char *(WINAPI *FnInetNtop)(int, const void *, char *, SIZE_T);
typedef int      (WINAPI *FnInetPton)(int, const char *, void *);

typedef struct {
    b32               init_done;
    b32               ok;
    HMODULE           lib;
    FnWsaStartup      wsa_startup;
    FnWsaGetLastError wsa_last_err;
    FnSocket          socket_fn;
    FnSetSockOpt      setsockopt_fn;
    FnBind            bind_fn;
    FnListen          listen_fn;
    FnGetSockName     getsockname_fn;
    FnAccept          accept_fn;
    FnSelect          select_fn;
    FnRecv            recv_fn;
    FnSend            send_fn;
    FnCloseSocket     closesocket_fn;
    FnShutdown        shutdown_fn;
    FnConnect         connect_fn;
    FnGetAddrInfo     getaddrinfo_fn;
    FnFreeAddrInfo    freeaddrinfo_fn;
    FnInetNtop        inet_ntop_fn;
    FnInetPton        inet_pton_fn;
} FcWs2;

static FcWs2 g_ws2 = {0};
static SRWLOCK g_ws2_lock = SRWLOCK_INIT;

static u16 fc_htons(u16 v) {
    return (u16)(((v & 0x00FFu) << 8) | ((v & 0xFF00u) >> 8));
}

static u16 fc_ntohs(u16 v) {
    return fc_htons(v);
}

static b32 win_ws2_init(void) {
    AcquireSRWLockExclusive(&g_ws2_lock);
    if (!g_ws2.init_done) {
        g_ws2.init_done = 1;
        HMODULE lib = LoadLibraryW(L"ws2_32.dll");
        if (lib) {
            g_ws2.lib            = lib;
            g_ws2.wsa_startup    = (FnWsaStartup)(void *)GetProcAddress(lib, "WSAStartup");
            g_ws2.wsa_last_err   = (FnWsaGetLastError)(void *)GetProcAddress(lib, "WSAGetLastError");
            g_ws2.socket_fn      = (FnSocket)(void *)GetProcAddress(lib, "socket");
            g_ws2.setsockopt_fn  = (FnSetSockOpt)(void *)GetProcAddress(lib, "setsockopt");
            g_ws2.bind_fn        = (FnBind)(void *)GetProcAddress(lib, "bind");
            g_ws2.listen_fn      = (FnListen)(void *)GetProcAddress(lib, "listen");
            g_ws2.getsockname_fn = (FnGetSockName)(void *)GetProcAddress(lib, "getsockname");
            g_ws2.accept_fn      = (FnAccept)(void *)GetProcAddress(lib, "accept");
            g_ws2.select_fn      = (FnSelect)(void *)GetProcAddress(lib, "select");
            g_ws2.recv_fn        = (FnRecv)(void *)GetProcAddress(lib, "recv");
            g_ws2.send_fn        = (FnSend)(void *)GetProcAddress(lib, "send");
            g_ws2.closesocket_fn = (FnCloseSocket)(void *)GetProcAddress(lib, "closesocket");
            g_ws2.shutdown_fn    = (FnShutdown)(void *)GetProcAddress(lib, "shutdown");
            g_ws2.connect_fn     = (FnConnect)(void *)GetProcAddress(lib, "connect");
            g_ws2.getaddrinfo_fn = (FnGetAddrInfo)(void *)GetProcAddress(lib, "getaddrinfo");
            g_ws2.freeaddrinfo_fn = (FnFreeAddrInfo)(void *)GetProcAddress(lib, "freeaddrinfo");
            g_ws2.inet_ntop_fn   = (FnInetNtop)(void *)GetProcAddress(lib, "inet_ntop");
            g_ws2.inet_pton_fn   = (FnInetPton)(void *)GetProcAddress(lib, "inet_pton");

            if (g_ws2.wsa_startup && g_ws2.socket_fn && g_ws2.setsockopt_fn &&
                g_ws2.bind_fn && g_ws2.listen_fn && g_ws2.getsockname_fn &&
                g_ws2.accept_fn && g_ws2.select_fn && g_ws2.recv_fn &&
                g_ws2.send_fn && g_ws2.closesocket_fn && g_ws2.shutdown_fn &&
                g_ws2.connect_fn && g_ws2.getaddrinfo_fn && g_ws2.freeaddrinfo_fn &&
                g_ws2.inet_ntop_fn && g_ws2.inet_pton_fn) {
                FcWsaData wsa;
                MemoryZero(&wsa, sizeof(wsa));
                if (g_ws2.wsa_startup(0x0202u, &wsa) == 0) {
                    g_ws2.ok = 1;
                }
            }
        }
    }
    b32 ready = g_ws2.ok;
    ReleaseSRWLockExclusive(&g_ws2_lock);
    return ready;
}

static int win_ws2_err(void) {
    return g_ws2.wsa_last_err ? g_ws2.wsa_last_err() : 0;
}

static void win_sockaddr_to_ip(const FcSockAddrStorage *ss, char *out, usize cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!ss) return;
    if (ss->ss_family == FC_AF_INET) {
        const FcSockAddrIn *s4 = (const FcSockAddrIn *)ss;
        g_ws2.inet_ntop_fn(FC_AF_INET, &s4->sin_addr, out, (SIZE_T)cap);
    } else if (ss->ss_family == FC_AF_INET6) {
        const FcSockAddrIn6 *s6 = (const FcSockAddrIn6 *)ss;
        char tmp[64];
        tmp[0] = '\0';
        if (g_ws2.inet_ntop_fn(FC_AF_INET6, &s6->sin6_addr, tmp, sizeof(tmp))) {
            if (cstr_starts_with(tmp, "::ffff:")) {
                s8_copy_z(s8_from_cstr(tmp + 7), out, cap);
            } else {
                s8_copy_z(s8_from_cstr(tmp), out, cap);
            }
        }
    }
}

struct OsTcpServer {
    volatile FcSocket sock;
    u16               bound_port;
};

struct OsTcpConn {
    FcSocket sock;
};

OsTcpServer *os_tcp_listen(const char *bind_ip, u16 port, char *err_buf, usize err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    if (!win_ws2_init()) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "ws2_32.dll unavailable");
        return NULL;
    }

    FcSocket s = FC_INVALID_SOCKET;
    b32 try_dual = (!bind_ip || !bind_ip[0] || cstr_eq(bind_ip, "::"));

    if (try_dual) {
        s = g_ws2.socket_fn(FC_AF_INET6, FC_SOCK_STREAM, FC_IPPROTO_TCP);
        if (s != FC_INVALID_SOCKET) {
            int reuse = 1;
            int v6only = 0;
            g_ws2.setsockopt_fn(s, FC_SOL_SOCKET, FC_SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
            g_ws2.setsockopt_fn(s, FC_IPPROTO_IPV6, FC_IPV6_V6ONLY, (const char *)&v6only, sizeof(v6only));
            FcSockAddrIn6 a6;
            MemoryZero(&a6, sizeof(a6));
            a6.sin6_family = FC_AF_INET6;
            a6.sin6_port = fc_htons(port);
            if (g_ws2.bind_fn(s, (const FcSockAddr *)&a6, sizeof(a6)) != 0 ||
                g_ws2.listen_fn(s, 32) != 0) {
                g_ws2.closesocket_fn(s);
                s = FC_INVALID_SOCKET;
            }
        }
        if (s == FC_INVALID_SOCKET && (!bind_ip || !bind_ip[0])) {
            bind_ip = "0.0.0.0";
        }
    }

    if (s == FC_INVALID_SOCKET && (!bind_ip || cstr_eq(bind_ip, "0.0.0.0"))) {
        s = g_ws2.socket_fn(FC_AF_INET, FC_SOCK_STREAM, FC_IPPROTO_TCP);
        if (s == FC_INVALID_SOCKET) {
            if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "socket failed (wsa %d)", win_ws2_err());
            return NULL;
        }
        int reuse = 1;
        g_ws2.setsockopt_fn(s, FC_SOL_SOCKET, FC_SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
        FcSockAddrIn a4;
        MemoryZero(&a4, sizeof(a4));
        a4.sin_family = FC_AF_INET;
        a4.sin_port = fc_htons(port);
        if (g_ws2.bind_fn(s, (const FcSockAddr *)&a4, sizeof(a4)) != 0) {
            int e = win_ws2_err();
            if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "bind :%u failed (wsa %d)", (u32)port, e);
            g_ws2.closesocket_fn(s);
            return NULL;
        }
        if (g_ws2.listen_fn(s, 32) != 0) {
            int e = win_ws2_err();
            if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "listen failed (wsa %d)", e);
            g_ws2.closesocket_fn(s);
            return NULL;
        }
    } else if (s == FC_INVALID_SOCKET) {
        char port_str[16];
        cstr_fmt(port_str, sizeof(port_str), "%u", (u32)port);
        FcAddrInfo hints;
        MemoryZero(&hints, sizeof(hints));
        hints.ai_family = FC_AF_UNSPEC;
        hints.ai_socktype = FC_SOCK_STREAM;
        hints.ai_flags = FC_AI_PASSIVE;
        FcAddrInfo *res = NULL;
        if (g_ws2.getaddrinfo_fn(bind_ip, port_str, &hints, &res) != 0 || !res) {
            if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Invalid bind IP: %s", bind_ip);
            return NULL;
        }
        int last_err = 0;
        for (FcAddrInfo *ai = res; ai; ai = ai->ai_next) {
            s = g_ws2.socket_fn(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
            if (s == FC_INVALID_SOCKET) {
                last_err = win_ws2_err();
                continue;
            }
            int reuse = 1;
            g_ws2.setsockopt_fn(s, FC_SOL_SOCKET, FC_SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
            if (g_ws2.bind_fn(s, ai->ai_addr, (int)ai->ai_addrlen) == 0 &&
                g_ws2.listen_fn(s, 32) == 0) {
                break;
            }
            last_err = win_ws2_err();
            g_ws2.closesocket_fn(s);
            s = FC_INVALID_SOCKET;
        }
        g_ws2.freeaddrinfo_fn(res);
        if (s == FC_INVALID_SOCKET) {
            if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "bind :%u failed (wsa %d)", (u32)port, last_err);
            return NULL;
        }
    }

    u16 actual_port = port;
    FcSockAddrStorage bound;
    int blen = (int)sizeof(bound);
    MemoryZero(&bound, sizeof(bound));
    if (g_ws2.getsockname_fn(s, (FcSockAddr *)&bound, &blen) == 0) {
        if (bound.ss_family == FC_AF_INET) {
            actual_port = fc_ntohs(((const FcSockAddrIn *)&bound)->sin_port);
        } else if (bound.ss_family == FC_AF_INET6) {
            actual_port = fc_ntohs(((const FcSockAddrIn6 *)&bound)->sin6_port);
        }
    }

    OsTcpServer *srv = (OsTcpServer *)os_mem_calloc(1, sizeof(*srv));
    if (!srv) {
        g_ws2.closesocket_fn(s);
        return NULL;
    }
    srv->sock = s;
    srv->bound_port = actual_port;
    return srv;
}

u16 os_tcp_server_port(OsTcpServer *srv) {
    return srv ? srv->bound_port : 0;
}

OsTcpConn *os_tcp_accept(OsTcpServer *srv, i32 timeout_ms, char *peer_ip_out, usize peer_cap) {
    if (peer_ip_out && peer_cap > 0) peer_ip_out[0] = '\0';
    if (!srv || !g_ws2.ok) return NULL;
    FcSocket ls = __atomic_load_n(&srv->sock, __ATOMIC_ACQUIRE);
    if (ls == FC_INVALID_SOCKET) return NULL;
    if (timeout_ms >= 0) {
        FcFdSet rfds;
        rfds.fd_count = 1;
        rfds.fd_array[0] = ls;
        FcTimeVal tv;
        tv.tv_sec = (LONG)(timeout_ms / 1000);
        tv.tv_usec = (LONG)((timeout_ms % 1000) * 1000);
        int ready = g_ws2.select_fn(0, &rfds, NULL, NULL, &tv);
        if (ready <= 0) return NULL;
    }
    if (__atomic_load_n(&srv->sock, __ATOMIC_ACQUIRE) == FC_INVALID_SOCKET) return NULL;
    FcSockAddrStorage peer;
    int plen = (int)sizeof(peer);
    MemoryZero(&peer, sizeof(peer));
    FcSocket cs = g_ws2.accept_fn(ls, (FcSockAddr *)&peer, &plen);
    if (cs == FC_INVALID_SOCKET) return NULL;
    if (peer_ip_out && peer_cap > 0) {
        win_sockaddr_to_ip(&peer, peer_ip_out, peer_cap);
    }
    OsTcpConn *conn = (OsTcpConn *)os_mem_calloc(1, sizeof(*conn));
    if (!conn) {
        g_ws2.closesocket_fn(cs);
        return NULL;
    }
    conn->sock = cs;
    return conn;
}

void os_tcp_server_stop(OsTcpServer *srv) {
    if (!srv || !g_ws2.ok) return;
    FcSocket ls = __atomic_exchange_n(&srv->sock, FC_INVALID_SOCKET, __ATOMIC_ACQ_REL);
    if (ls != FC_INVALID_SOCKET) {
        g_ws2.shutdown_fn(ls, FC_SD_BOTH);
        g_ws2.closesocket_fn(ls);
    }
}

void os_tcp_server_close(OsTcpServer *srv) {
    if (!srv) return;
    os_tcp_server_stop(srv);
    os_mem_free(srv);
}

isize os_tcp_read(OsTcpConn *conn, void *buf, usize cap, i32 timeout_ms) {
    if (!conn || conn->sock == FC_INVALID_SOCKET || !buf || cap == 0 || !g_ws2.ok) return -1;
    if (timeout_ms >= 0) {
        FcFdSet rfds;
        rfds.fd_count = 1;
        rfds.fd_array[0] = conn->sock;
        FcTimeVal tv;
        tv.tv_sec = (LONG)(timeout_ms / 1000);
        tv.tv_usec = (LONG)((timeout_ms % 1000) * 1000);
        int r = g_ws2.select_fn(0, &rfds, NULL, NULL, &tv);
        if (r <= 0) return r == 0 ? 0 : -1;
    }
    int want = (cap > 0x7FFFFFFFu) ? 0x7FFFFFFF : (int)cap;
    return (isize)g_ws2.recv_fn(conn->sock, (char *)buf, want, 0);
}

b32 os_tcp_write_all(OsTcpConn *conn, const void *data, usize len, i32 timeout_ms) {
    if (!conn || conn->sock == FC_INVALID_SOCKET || !g_ws2.ok) return 0;
    const u8 *p = (const u8 *)data;
    usize left = len;
    while (left > 0) {
        if (timeout_ms >= 0) {
            FcFdSet wfds;
            wfds.fd_count = 1;
            wfds.fd_array[0] = conn->sock;
            FcTimeVal tv;
            tv.tv_sec = (LONG)(timeout_ms / 1000);
            tv.tv_usec = (LONG)((timeout_ms % 1000) * 1000);
            int r = g_ws2.select_fn(0, NULL, &wfds, NULL, &tv);
            if (r <= 0) return 0;
        }
        int chunk = (left > 0x7FFFFFFFu) ? 0x7FFFFFFF : (int)left;
        int n = g_ws2.send_fn(conn->sock, (const char *)p, chunk, 0);
        if (n <= 0) return 0;
        p += (usize)n;
        left -= (usize)n;
    }
    return 1;
}

void os_tcp_close(OsTcpConn *conn) {
    if (!conn) return;
    if (conn->sock != FC_INVALID_SOCKET && g_ws2.ok) {
        g_ws2.closesocket_fn(conn->sock);
    }
    os_mem_free(conn);
}

b32 os_local_lan_ip(char *out, usize cap) {
    if (!out || cap < 16) return 0;
    out[0] = '\0';
    if (!win_ws2_init()) return 0;

    FcSocket s = g_ws2.socket_fn(FC_AF_INET, FC_SOCK_DGRAM, FC_IPPROTO_UDP);
    if (s != FC_INVALID_SOCKET) {
        FcSockAddrIn dst;
        MemoryZero(&dst, sizeof(dst));
        dst.sin_family = FC_AF_INET;
        dst.sin_port = fc_htons(53u);
        if (g_ws2.inet_pton_fn(FC_AF_INET, "8.8.8.8", &dst.sin_addr) == 1 &&
            g_ws2.connect_fn(s, (const FcSockAddr *)&dst, sizeof(dst)) == 0) {
            FcSockAddrStorage local;
            int llen = (int)sizeof(local);
            MemoryZero(&local, sizeof(local));
            if (g_ws2.getsockname_fn(s, (FcSockAddr *)&local, &llen) == 0) {
                win_sockaddr_to_ip(&local, out, cap);
                if (out[0]) {
                    g_ws2.closesocket_fn(s);
                    return 1;
                }
            }
        }
        g_ws2.closesocket_fn(s);
    }

    s = g_ws2.socket_fn(FC_AF_INET6, FC_SOCK_DGRAM, FC_IPPROTO_UDP);
    if (s != FC_INVALID_SOCKET) {
        FcSockAddrIn6 dst6;
        MemoryZero(&dst6, sizeof(dst6));
        dst6.sin6_family = FC_AF_INET6;
        dst6.sin6_port = fc_htons(53u);
        if (g_ws2.inet_pton_fn(FC_AF_INET6, "2001:4860:4860::8888", &dst6.sin6_addr) == 1 &&
            g_ws2.connect_fn(s, (const FcSockAddr *)&dst6, sizeof(dst6)) == 0) {
            FcSockAddrStorage local;
            int llen = (int)sizeof(local);
            MemoryZero(&local, sizeof(local));
            if (g_ws2.getsockname_fn(s, (FcSockAddr *)&local, &llen) == 0) {
                win_sockaddr_to_ip(&local, out, cap);
                if (out[0]) {
                    g_ws2.closesocket_fn(s);
                    return 1;
                }
            }
        }
        g_ws2.closesocket_fn(s);
    }
    return 0;
}

void os_reap_orphan_children(void) {
}

/* ---- Native OS File / Folder Picker Dialogs (Win32 COM IFileOpenDialog, zero extra DLL imports) ---- */

typedef struct {
    const wchar_t *pszName;
    const wchar_t *pszSpec;
} FcComDlgFilterSpec;

typedef struct FcIShellItem FcIShellItem;
typedef struct {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(FcIShellItem *self, const FcGuid *riid, void **ppv);
    ULONG   (STDMETHODCALLTYPE *AddRef)(FcIShellItem *self);
    ULONG   (STDMETHODCALLTYPE *Release)(FcIShellItem *self);
    HRESULT (STDMETHODCALLTYPE *BindToHandler)(FcIShellItem *self, void *pbc, const FcGuid *bhid, const FcGuid *riid, void **ppv);
    HRESULT (STDMETHODCALLTYPE *GetParent)(FcIShellItem *self, FcIShellItem **ppsi);
    HRESULT (STDMETHODCALLTYPE *GetDisplayName)(FcIShellItem *self, DWORD sigdn, LPWSTR *ppszName);
    HRESULT (STDMETHODCALLTYPE *GetAttributes)(FcIShellItem *self, DWORD mask, DWORD *pOut);
    HRESULT (STDMETHODCALLTYPE *Compare)(FcIShellItem *self, FcIShellItem *psi, DWORD hint, int *pOrder);
} FcIShellItemVtbl;

struct FcIShellItem {
    const FcIShellItemVtbl *lpVtbl;
};

typedef struct FcIFileDialog FcIFileDialog;
typedef struct {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(FcIFileDialog *self, const FcGuid *riid, void **ppv);
    ULONG   (STDMETHODCALLTYPE *AddRef)(FcIFileDialog *self);
    ULONG   (STDMETHODCALLTYPE *Release)(FcIFileDialog *self);
    HRESULT (STDMETHODCALLTYPE *Show)(FcIFileDialog *self, HWND hwndOwner);
    HRESULT (STDMETHODCALLTYPE *SetFileTypes)(FcIFileDialog *self, UINT cFileTypes, const FcComDlgFilterSpec *rgFilterSpec);
    HRESULT (STDMETHODCALLTYPE *SetFileTypeIndex)(FcIFileDialog *self, UINT iFileType);
    HRESULT (STDMETHODCALLTYPE *GetFileTypeIndex)(FcIFileDialog *self, UINT *piFileType);
    HRESULT (STDMETHODCALLTYPE *Advise)(FcIFileDialog *self, void *pfde, DWORD *pdwCookie);
    HRESULT (STDMETHODCALLTYPE *Unadvise)(FcIFileDialog *self, DWORD dwCookie);
    HRESULT (STDMETHODCALLTYPE *SetOptions)(FcIFileDialog *self, DWORD fos);
    HRESULT (STDMETHODCALLTYPE *GetOptions)(FcIFileDialog *self, DWORD *pfos);
    HRESULT (STDMETHODCALLTYPE *SetDefaultFolder)(FcIFileDialog *self, FcIShellItem *psi);
    HRESULT (STDMETHODCALLTYPE *SetFolder)(FcIFileDialog *self, FcIShellItem *psi);
    HRESULT (STDMETHODCALLTYPE *GetFolder)(FcIFileDialog *self, FcIShellItem **ppsi);
    HRESULT (STDMETHODCALLTYPE *GetCurrentSelection)(FcIFileDialog *self, FcIShellItem **ppsi);
    HRESULT (STDMETHODCALLTYPE *SetFileName)(FcIFileDialog *self, LPCWSTR pszName);
    HRESULT (STDMETHODCALLTYPE *GetFileName)(FcIFileDialog *self, LPWSTR *pszName);
    HRESULT (STDMETHODCALLTYPE *SetTitle)(FcIFileDialog *self, LPCWSTR pszTitle);
    HRESULT (STDMETHODCALLTYPE *SetOkButtonLabel)(FcIFileDialog *self, LPCWSTR pszText);
    HRESULT (STDMETHODCALLTYPE *SetFileNameLabel)(FcIFileDialog *self, LPCWSTR pszLabel);
    HRESULT (STDMETHODCALLTYPE *GetResult)(FcIFileDialog *self, FcIShellItem **ppsi);
} FcIFileDialogVtbl;

struct FcIFileDialog {
    const FcIFileDialogVtbl *lpVtbl;
};

static b32 win_native_picker_disabled(void) {
    char env[16];
    if (os_env_get("FASTC_NATIVE_PICKER", env, sizeof(env)) && env[0] == '0') return 1;
    return 0;
}

static OsPickResult win_run_file_open_dialog(b32 pick_folder, const char *title, const char *start_dir,
                                             const char *filter_name, const char *filter_exts,
                                             char *out_path, usize out_cap) {
    if (!out_path || out_cap == 0) return OS_PICK_UNAVAILABLE;
    out_path[0] = '\0';
    if (win_native_picker_disabled()) return OS_PICK_UNAVAILABLE;

    typedef HRESULT (WINAPI *FnCoInitEx)(void *, DWORD);
    typedef void    (WINAPI *FnCoUninit)(void);
    typedef HRESULT (WINAPI *FnCoCreateInst)(const FcGuid *, void *, DWORD, const FcGuid *, void **);
    typedef void    (WINAPI *FnCoTaskFree)(void *);
    typedef HRESULT (WINAPI *FnSHCreateItem)(LPCWSTR, void *, const FcGuid *, void **);

    HMODULE h_ole = LoadLibraryW(L"ole32.dll");
    if (!h_ole) return OS_PICK_UNAVAILABLE;
    FnCoInitEx pCoInit = (FnCoInitEx)(void *)GetProcAddress(h_ole, "CoInitializeEx");
    FnCoUninit pCoUninit = (FnCoUninit)(void *)GetProcAddress(h_ole, "CoUninitialize");
    FnCoCreateInst pCoCreate = (FnCoCreateInst)(void *)GetProcAddress(h_ole, "CoCreateInstance");
    FnCoTaskFree pCoFree = (FnCoTaskFree)(void *)GetProcAddress(h_ole, "CoTaskMemFree");
    if (!pCoInit || !pCoUninit || !pCoCreate || !pCoFree) {
        FreeLibrary(h_ole);
        return OS_PICK_UNAVAILABLE;
    }

    static const FcGuid k_clsid_file_open = {
        0xdc1c5a9cu, 0xe88au, 0x4ddeu, { 0xa5u, 0xa1u, 0x60u, 0xf8u, 0x2au, 0x20u, 0xaeu, 0xf7u }
    };
    static const FcGuid k_iid_file_open = {
        0xd57c7288u, 0xd4adu, 0x4768u, { 0xbeu, 0x02u, 0x9du, 0x96u, 0x95u, 0x32u, 0xd9u, 0x60u }
    };
    static const FcGuid k_iid_shell_item = {
        0x43826d1eu, 0xe718u, 0x42eeu, { 0xbcu, 0x55u, 0xa1u, 0xe2u, 0x61u, 0xc3u, 0x7bu, 0xfeu }
    };

    /* COINIT_APARTMENTTHREADED (0x2) | COINIT_DISABLE_OLE1DDE (0x4) */
    HRESULT hr_com = pCoInit(NULL, 0x2u | 0x4u);
    b32 did_com_init = (hr_com == S_OK || hr_com == S_FALSE) ? 1 : 0;

    FcIFileDialog *dlg = NULL;
    HRESULT hr = pCoCreate(&k_clsid_file_open, NULL, 0x1u, &k_iid_file_open, (void **)&dlg);
    if (FAILED(hr) || !dlg) {
        if (did_com_init) pCoUninit();
        FreeLibrary(h_ole);
        return OS_PICK_UNAVAILABLE;
    }

    DWORD opts = 0;
    dlg->lpVtbl->GetOptions(dlg, &opts);
    /* FOS_FORCEFILESYSTEM (0x40) | FOS_PATHMUSTEXIST (0x800) | FOS_PICKFOLDERS (0x20) | FOS_FILEMUSTEXIST (0x1000) */
    opts |= 0x40u | 0x800u | (pick_folder ? 0x20u : 0x1000u);
    dlg->lpVtbl->SetOptions(dlg, opts);

    if (title && title[0]) {
        wchar_t *tw = win_utf8_to_wide_alloc(title);
        if (tw) {
            dlg->lpVtbl->SetTitle(dlg, tw);
            free(tw);
        }
    }

    if (!pick_folder && filter_name && filter_name[0] && filter_exts && filter_exts[0]) {
        wchar_t *fn_w = win_utf8_to_wide_alloc(filter_name);
        wchar_t *fe_w = win_utf8_to_wide_alloc(filter_exts);
        if (fn_w && fe_w) {
            FcComDlgFilterSpec specs[2];
            specs[0].pszName = fn_w;
            specs[0].pszSpec = fe_w;
            specs[1].pszName = L"All Files (*.*)";
            specs[1].pszSpec = L"*.*";
            dlg->lpVtbl->SetFileTypes(dlg, 2u, specs);
            dlg->lpVtbl->SetFileTypeIndex(dlg, 1u);
        }
        free(fn_w);
        free(fe_w);
    }

    HMODULE h_shell = NULL;
    if (start_dir && start_dir[0]) {
        h_shell = LoadLibraryW(L"shell32.dll");
        FnSHCreateItem pSHItem = h_shell
            ? (FnSHCreateItem)(void *)GetProcAddress(h_shell, "SHCreateItemFromParsingName")
            : NULL;
        if (pSHItem) {
            wchar_t *sw = win_utf8_to_wide_alloc(start_dir);
            if (sw) {
                for (wchar_t *p = sw; *p; ++p) {
                    if (*p == L'/') *p = L'\\';
                }
                FcIShellItem *folder_item = NULL;
                if (SUCCEEDED(pSHItem(sw, NULL, &k_iid_shell_item, (void **)&folder_item)) && folder_item) {
                    dlg->lpVtbl->SetFolder(dlg, folder_item);
                    folder_item->lpVtbl->Release(folder_item);
                }
                free(sw);
            }
        }
    }

    OsPickResult res = OS_PICK_CANCELLED;
    HRESULT show_hr = dlg->lpVtbl->Show(dlg, NULL);
    if (SUCCEEDED(show_hr)) {
        FcIShellItem *item = NULL;
        if (SUCCEEDED(dlg->lpVtbl->GetResult(dlg, &item)) && item) {
            LPWSTR psz = NULL;
            /* SIGDN_FILESYSPATH = 0x80058000 */
            if (SUCCEEDED(item->lpVtbl->GetDisplayName(item, 0x80058000u, &psz)) && psz) {
                if (win_wide_to_utf8(psz, out_path, out_cap) && out_path[0]) {
                    win_norm_slashes(out_path);
                    res = OS_PICK_SELECTED;
                }
                pCoFree(psz);
            }
            item->lpVtbl->Release(item);
        }
    } else if (show_hr != (HRESULT)0x800704C7u) {
        res = OS_PICK_UNAVAILABLE;
    }

    dlg->lpVtbl->Release(dlg);
    if (h_shell) FreeLibrary(h_shell);
    if (did_com_init) pCoUninit();
    FreeLibrary(h_ole);
    return res;
}

OsPickResult os_pick_folder_dialog(const char *title, const char *start_dir,
                                   char *out_path, usize out_cap) {
    return win_run_file_open_dialog(1, title, start_dir, NULL, NULL, out_path, out_cap);
}

OsPickResult os_pick_file_dialog(const char *title, const char *start_dir,
                                 const char *filter_name, const char *filter_exts,
                                 char *out_path, usize out_cap) {
    return win_run_file_open_dialog(0, title, start_dir, filter_name, filter_exts, out_path, out_cap);
}

/* --- Single-Instance Handoff (per-user mutex + hidden WM_COPYDATA window) --- */

enum { WIN_INSTANCE_QUEUE_MAX = 8 };

struct OsInstanceServer {
    HWND    hwnd;
    HANDLE  mutex;
    wchar_t cls_name[40];
    u32     queue_head;
    u32     queue_count;
    u8     *queue_msg[WIN_INSTANCE_QUEUE_MAX];
    u32     queue_len[WIN_INSTANCE_QUEUE_MAX];
};

static b32 win_instance_names(const char *app_name, wchar_t *cls_name, usize cls_cap,
                              char *mutex_name, usize mutex_cap) {
    if (!app_name || !app_name[0]) return 0;
    u64 h = fnv1a_cstr(FNV1A_64_OFFSET, app_name);
    char state_dir[OS_PATH_MAX];
    if (os_state_dir(state_dir, sizeof(state_dir))) h = fnv1a_cstr(h, state_dir);
    h = fnv1a_cstr(h ^ (h >> 32), app_name);
    usize mn = cstr_fmt(mutex_name, mutex_cap, "Local\\FastC_Instance_%016llx", h);
    if (mn == 0 || mn >= mutex_cap) return 0;
    if (cls_cap < 27) return 0;
    const wchar_t prefix[] = L"FastCInst_";
    usize pos = 0;
    for (usize i = 0; prefix[i]; ++i) cls_name[pos++] = prefix[i];
    char hex[17];
    cstr_fmt(hex, sizeof(hex), "%016llx", h);
    for (usize i = 0; i < 16; ++i) cls_name[pos++] = (wchar_t)hex[i];
    cls_name[pos] = L'\0';
    return 1;
}

static LRESULT CALLBACK win_instance_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    OsInstanceServer *srv = (OsInstanceServer *)(void *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (msg == WM_COPYDATA && srv) {
        const COPYDATASTRUCT *cd = (const COPYDATASTRUCT *)lp;
        if (!cd || cd->dwData != 0x46434950u || !cd->lpData || cd->cbData == 0 || cd->cbData > OS_INSTANCE_MSG_MAX) {
            return FALSE;
        }
        u8 *copy = (u8 *)os_mem_alloc((usize)cd->cbData);
        if (!copy) return FALSE;
        MemoryCopy(copy, cd->lpData, (usize)cd->cbData);
        if (srv->queue_count >= WIN_INSTANCE_QUEUE_MAX) {
            u32 old = srv->queue_head;
            if (srv->queue_msg[old]) os_mem_free(srv->queue_msg[old]);
            srv->queue_msg[old] = NULL;
            srv->queue_len[old] = 0;
            srv->queue_head = (srv->queue_head + 1u) % WIN_INSTANCE_QUEUE_MAX;
            srv->queue_count--;
        }
        u32 slot = (srv->queue_head + srv->queue_count) % WIN_INSTANCE_QUEUE_MAX;
        srv->queue_msg[slot] = copy;
        srv->queue_len[slot] = (u32)cd->cbData;
        srv->queue_count++;
        return TRUE;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static b32 win_instance_try_send(const wchar_t *cls_name, const void *msg, usize len) {
    HWND target = FindWindowExW(HWND_MESSAGE, NULL, cls_name, NULL);
    if (!target) target = FindWindowW(cls_name, NULL);
    if (!target) return 0;
    DWORD owner_pid = 0;
    GetWindowThreadProcessId(target, &owner_pid);
    if (owner_pid) AllowSetForegroundWindow(owner_pid);
    COPYDATASTRUCT cd;
    MemoryZero(&cd, sizeof(cd));
    cd.dwData = 0x46434950u;
    cd.cbData = (DWORD)len;
    cd.lpData = (void *)msg;
    DWORD_PTR result = 0;
    LRESULT ok = SendMessageTimeoutW(target, WM_COPYDATA, 0, (LPARAM)&cd,
                                     SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000u, &result);
    return ok != 0 && result != 0;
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
    wchar_t cls_name[40];
    char mutex_name[80];
    if (!win_instance_names(app_name, cls_name, ArrayCount(cls_name), mutex_name, sizeof(mutex_name))) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "instance_name_unavailable");
        return OS_INSTANCE_FAILED;
    }
    wchar_t *mutex_w = win_utf8_to_wide_alloc(mutex_name);
    if (!mutex_w) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "instance_name_unavailable");
        return OS_INSTANCE_FAILED;
    }
    HANDLE mutex = NULL;
    u64 start_ns = os_now_ns();
    for (int attempt = 0; attempt < 50; ++attempt) {
        if (attempt > 0) {
            if ((os_now_ns() - start_ns) >= 3000000000ull) break;
            Sleep(20);
        }
        if (win_instance_try_send(cls_name, msg, len)) {
            free(mutex_w);
            return OS_INSTANCE_FORWARDED;
        }
        HANDLE handle = CreateMutexW(NULL, FALSE, mutex_w);
        DWORD mutex_err = GetLastError();
        if (!handle) {
            free(mutex_w);
            if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "instance_lock_failed");
            return OS_INSTANCE_FAILED;
        }
        if (mutex_err != ERROR_ALREADY_EXISTS) {
            mutex = handle;
            break;
        }
        CloseHandle(handle);
    }
    free(mutex_w);
    if (!mutex) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "instance_busy_unreachable");
        return OS_INSTANCE_FAILED;
    }

    HINSTANCE hinst = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    MemoryZero(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = win_instance_wnd_proc;
    wc.hInstance = hinst;
    wc.lpszClassName = cls_name;
    ATOM atom = RegisterClassExW(&wc);
    if (!atom && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        CloseHandle(mutex);
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "instance_window_class_failed");
        return OS_INSTANCE_FAILED;
    }
    OsInstanceServer *srv = (OsInstanceServer *)os_mem_calloc(1, sizeof(*srv));
    if (!srv) {
        if (atom) UnregisterClassW(cls_name, hinst);
        CloseHandle(mutex);
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "instance_alloc_failed");
        return OS_INSTANCE_FAILED;
    }
    srv->mutex = mutex;
    {
        usize n = 0;
        while (cls_name[n] && n + 1 < ArrayCount(srv->cls_name)) {
            srv->cls_name[n] = cls_name[n];
            n++;
        }
        srv->cls_name[n] = L'\0';
    }
    srv->hwnd = CreateWindowExW(0, cls_name, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                                NULL, hinst, srv);
    if (!srv->hwnd) {
        if (atom) UnregisterClassW(cls_name, hinst);
        CloseHandle(mutex);
        os_mem_free(srv);
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "instance_window_failed");
        return OS_INSTANCE_FAILED;
    }
    *out_server = srv;
    return OS_INSTANCE_OWNER;
}

isize os_instance_server_poll(OsInstanceServer *srv, void *buf, usize cap) {
    if (!srv || !srv->hwnd) return 0;
    if (srv->queue_count == 0) {
        MSG msg;
        for (u32 i = 0; i < 8u; ++i) {
            if (!PeekMessageW(&msg, srv->hwnd, 0, 0, PM_REMOVE)) break;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (srv->queue_count == 0) return 0;
    u32 slot = srv->queue_head;
    u8 *data = srv->queue_msg[slot];
    u32 len = srv->queue_len[slot];
    srv->queue_msg[slot] = NULL;
    srv->queue_len[slot] = 0;
    srv->queue_head = (srv->queue_head + 1u) % WIN_INSTANCE_QUEUE_MAX;
    srv->queue_count--;
    isize delivered = (isize)len;
    if (buf && cap >= len) MemoryCopy(buf, data, len);
    else delivered = -1;
    os_mem_free(data);
    return delivered;
}

void os_instance_server_close(OsInstanceServer *srv) {
    if (!srv) return;
    HINSTANCE hinst = GetModuleHandleW(NULL);
    if (srv->hwnd) {
        DestroyWindow(srv->hwnd);
        srv->hwnd = NULL;
    }
    if (srv->cls_name[0]) {
        UnregisterClassW(srv->cls_name, hinst);
        srv->cls_name[0] = L'\0';
    }
    for (u32 i = 0; i < WIN_INSTANCE_QUEUE_MAX; ++i) {
        if (srv->queue_msg[i]) os_mem_free(srv->queue_msg[i]);
        srv->queue_msg[i] = NULL;
        srv->queue_len[i] = 0;
    }
    if (srv->mutex) {
        CloseHandle(srv->mutex);
        srv->mutex = NULL;
    }
    os_mem_free(srv);
}

/* ---- Additional OS primitives required by standalone services ---- */
isize os_stdin_read(void *dst, usize cap) {
    if (!dst || cap == 0) return 0;
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    if (!h || h == INVALID_HANDLE_VALUE) return -1;
    DWORD got = 0;
    DWORD want = (DWORD)(cap > 0x40000000u ? 0x40000000u : cap);
    if (!ReadFile(h, dst, want, &got, NULL)) return -1;
    return (isize)got;
}

b32 os_cwd(char *out, usize cap) {
    if (!out || cap == 0) return 0;
    wchar_t w[OS_PATH_MAX];
    DWORD n = GetCurrentDirectoryW(OS_PATH_MAX, w);
    if (n == 0 || n >= OS_PATH_MAX) return 0;
    if (!win_wide_to_utf8(w, out, cap)) return 0;
    for (usize i = 0; out[i]; ++i) {
        if (out[i] == '\\') out[i] = '/';
    }
    return 1;
}

b32 os_file_executable(const char *path) {
    if (!path || !path[0]) return 0;
    OsStat st;
    if (!os_stat(path, &st) || !st.is_file) return 0;
    const char *dot = path;
    const char *last = NULL;
    while (*dot) {
        if (*dot == '.') last = dot;
        dot++;
    }
    if (!last) return 0;
    return cstr_eq_nocase(last, ".exe") || cstr_eq_nocase(last, ".bat") ||
           cstr_eq_nocase(last, ".cmd") || cstr_eq_nocase(last, ".com");
}

static DWORD WINAPI win_detached_thread(LPVOID raw) {
    OsThread *t = (OsThread *)raw;
    if (!t) return 0;
    OsThreadFn fn = t->fn;
    void *arg = t->arg;
    if (t->handle) CloseHandle(t->handle);
    os_mem_free(t);
    if (fn) fn(arg);
    return 0;
}

b32 os_thread_spawn_detached(OsThreadFn fn, void *arg) {
    if (!fn) return 0;
    OsThread *t = (OsThread *)os_mem_calloc(1, sizeof(*t));
    if (!t) return 0;
    t->fn = fn;
    t->arg = arg;
    HANDLE h = CreateThread(NULL, 0, win_detached_thread, t, 0, NULL);
    if (!h) {
        os_mem_free(t);
        return 0;
    }
    t->handle = h;
    return 1;
}

static b32 win_exec_capture_impl(const char *cwd, const char *const *argv,
                                 const char *const *env_kv, u32 timeout_ms,
                                 usize max_bytes, u8 **out_buf, usize *out_len,
                                 i32 *out_exit_code) {
    (void)env_kv;
    if (out_buf) *out_buf = NULL;
    if (out_len) *out_len = 0;
    if (out_exit_code) *out_exit_code = -1;
    if (!argv || !argv[0] || !argv[0][0]) return 0;
    OutBuf cmd;
    out_init(&cmd, 256);
    for (i32 i = 0; argv[i]; ++i) {
        if (i > 0) out_char(&cmd, ' ');
        win_append_quoted_arg(&cmd, argv[i]);
    }
    if (cmd.oom) {
        out_free(&cmd);
        return 0;
    }
    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE rd = NULL;
    HANDLE wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        out_free(&cmd);
        return 0;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    wchar_t *cmd_w = win_utf8_to_wide_alloc(cmd.data ? cmd.data : argv[0]);
    wchar_t *cwd_w = (cwd && cwd[0]) ? win_utf8_to_wide_alloc(cwd) : NULL;
    out_free(&cmd);
    if (!cmd_w || ((cwd && cwd[0]) && !cwd_w)) {
        free(cmd_w);
        free(cwd_w);
        CloseHandle(rd);
        CloseHandle(wr);
        return 0;
    }
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    MemoryZero(&si, sizeof(si));
    MemoryZero(&pi, sizeof(pi));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = NULL;
    BOOL ok = CreateProcessW(NULL, cmd_w, NULL, NULL, TRUE, CREATE_NO_WINDOW,
                             NULL, cwd_w, &si, &pi);
    free(cmd_w);
    free(cwd_w);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        return 0;
    }
    usize cap = max_bytes > 0 ? max_bytes : (16u * 1024u * 1024u);
    u8 *buf = (u8 *)os_mem_alloc(cap + 1);
    if (!buf) {
        CloseHandle(rd);
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return 0;
    }
    usize used = 0;
    i64 deadline = os_now_ms() + (i64)(timeout_ms ? timeout_ms : 5000u);
    DWORD exit_code = 0;
    i32 exited = 0;
    for (u32 spin = 0; spin < 200000; ++spin) {
        DWORD avail = 0;
        if (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            u8 tmp[4096];
            DWORD want = avail > sizeof(tmp) ? (DWORD)sizeof(tmp) : avail;
            DWORD got = 0;
            if (ReadFile(rd, tmp, want, &got, NULL) && got > 0) {
                usize take = used + got < cap ? got : (used < cap ? cap - used : 0);
                if (take > 0) MemoryCopy(buf + used, tmp, take);
                used += take;
                continue;
            }
        }
        if (WaitForSingleObject(pi.hProcess, 5) == WAIT_OBJECT_0) {
            exited = 1;
            DWORD left = 0;
            while (PeekNamedPipe(rd, NULL, 0, NULL, &left, NULL) && left > 0) {
                u8 tmp[4096];
                DWORD want = left > sizeof(tmp) ? (DWORD)sizeof(tmp) : left;
                DWORD got = 0;
                if (!ReadFile(rd, tmp, want, &got, NULL) || got == 0) break;
                usize take = used + got < cap ? got : (used < cap ? cap - used : 0);
                if (take > 0) MemoryCopy(buf + used, tmp, take);
                used += take;
            }
            break;
        }
        if (os_now_ms() >= deadline) break;
    }
    if (!exited) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 100);
    }
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(rd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    buf[used] = 0;
    if (out_buf) *out_buf = buf;
    else os_mem_free(buf);
    if (out_len) *out_len = used;
    if (out_exit_code) *out_exit_code = exited ? (i32)exit_code : -1;
    return exited != 0;
}

b32 os_exec_capture(const char *cwd, const char *const *argv, const char *const *env_kv,
                    u32 timeout_ms, usize max_bytes, u8 **out_buf, usize *out_len,
                    i32 *out_exit_code) {
    return win_exec_capture_impl(cwd, argv, env_kv, timeout_ms, max_bytes,
                                 out_buf, out_len, out_exit_code);
}

b32 os_exec_capture_merged(const char *cwd, const char *const *argv, const char *const *env_kv,
                           u32 timeout_ms, usize max_bytes, u8 **out_buf, usize *out_len,
                           i32 *out_exit_code) {
    return win_exec_capture_impl(cwd, argv, env_kv, timeout_ms, max_bytes,
                                 out_buf, out_len, out_exit_code);
}

/* Local IPC over per-user named pipes; the socket path acts as a marker file. */
struct OsLocalConn {
    HANDLE h;
};

struct OsLocalServer {
    HANDLE h;
    volatile i32 stop;
    char pipe[OS_PATH_MAX];
    char marker[OS_PATH_MAX];
};

static void win_pipe_name(const char *path, char *out, usize cap) {
    u64 h = FNV1A_64_OFFSET;
    if (path) {
        for (const char *p = path; *p; ++p) {
            h ^= (u64)(u8)*p;
            h *= FNV1A_64_PRIME;
        }
    }
    cstr_fmt(out, cap, "\\\\.\\pipe\\fastc-ctl-%016llx", h);
}

static HANDLE win_pipe_create(const char *pipe_name) {
    wchar_t w[OS_PATH_MAX];
    if (!utf8_to_wide_long(pipe_name, w, OS_PATH_MAX)) return INVALID_HANDLE_VALUE;
    return CreateNamedPipeW(w, PIPE_ACCESS_DUPLEX,
                            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                            8, 65536, 65536, 0, NULL);
}

OsLocalServer *os_local_server_open(const char *socket_path, const char *latest_link_path) {
    (void)latest_link_path;
    if (!socket_path || !socket_path[0]) return NULL;
    char pipe[OS_PATH_MAX];
    win_pipe_name(socket_path, pipe, sizeof(pipe));
    HANDLE h = win_pipe_create(pipe);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    OsLocalServer *srv = (OsLocalServer *)os_mem_calloc(1, sizeof(*srv));
    if (!srv) {
        CloseHandle(h);
        return NULL;
    }
    srv->h = h;
    cstr_fmt(srv->pipe, sizeof(srv->pipe), "%s", pipe);
    cstr_fmt(srv->marker, sizeof(srv->marker), "%s", socket_path);
    os_file_write_all(socket_path, pipe, (usize)cstr_len(pipe));
    return srv;
}

OsLocalConn *os_local_server_accept(OsLocalServer *srv, i32 timeout_ms) {
    if (!srv || srv->stop || srv->h == INVALID_HANDLE_VALUE) return NULL;
    HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ev) return NULL;
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = ev;
    BOOL ok = ConnectNamedPipe(srv->h, &ov);
    DWORD err = ok ? 0 : GetLastError();
    if (!ok && err == ERROR_IO_PENDING) {
        DWORD wait = WaitForSingleObject(ev, timeout_ms > 0 ? (DWORD)timeout_ms : 0);
        if (wait != WAIT_OBJECT_0) {
            CancelIoEx(srv->h, &ov);
            CloseHandle(ev);
            return NULL;
        }
        DWORD dummy = 0;
        ok = GetOverlappedResult(srv->h, &ov, &dummy, FALSE);
        if (!ok) {
            CloseHandle(ev);
            return NULL;
        }
    } else if (!ok && err != ERROR_PIPE_CONNECTED) {
        CloseHandle(ev);
        return NULL;
    }
    CloseHandle(ev);
    HANDLE connected = srv->h;
    srv->h = win_pipe_create(srv->pipe);
    OsLocalConn *conn = (OsLocalConn *)os_mem_calloc(1, sizeof(*conn));
    if (!conn) {
        CloseHandle(connected);
        return NULL;
    }
    conn->h = connected;
    return conn;
}

void os_local_server_stop(OsLocalServer *srv) {
    if (!srv) return;
    srv->stop = 1;
    if (srv->h != INVALID_HANDLE_VALUE) CancelIoEx(srv->h, NULL);
}

void os_local_server_close(OsLocalServer *srv) {
    if (!srv) return;
    if (srv->h != INVALID_HANDLE_VALUE && srv->h) CloseHandle(srv->h);
    if (srv->marker[0]) os_file_remove(srv->marker);
    os_mem_free(srv);
}

OsLocalConn *os_local_connect(const char *socket_path, char *err_buf, usize err_cap) {
    if (err_buf && err_cap) err_buf[0] = '\0';
    if (!socket_path || !socket_path[0]) return NULL;
    char pipe[OS_PATH_MAX];
    win_pipe_name(socket_path, pipe, sizeof(pipe));
    wchar_t w[OS_PATH_MAX];
    if (!utf8_to_wide_long(pipe, w, OS_PATH_MAX)) return NULL;
    HANDLE h = CreateFileW(w, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        if (err_buf && err_cap) cstr_fmt(err_buf, err_cap, "named pipe unavailable");
        return NULL;
    }
    OsLocalConn *conn = (OsLocalConn *)os_mem_calloc(1, sizeof(*conn));
    if (!conn) {
        CloseHandle(h);
        return NULL;
    }
    conn->h = h;
    return conn;
}

isize os_local_read(OsLocalConn *conn, void *buf, usize cap) {
    if (!conn || !buf || cap == 0) return 0;
    DWORD got = 0;
    DWORD want = (DWORD)(cap > 0x40000000u ? 0x40000000u : cap);
    if (!ReadFile(conn->h, buf, want, &got, NULL)) return 0;
    return (isize)got;
}

b32 os_local_write_all(OsLocalConn *conn, const void *data, usize len) {
    if (!conn) return 0;
    const u8 *p = (const u8 *)data;
    usize left = len;
    while (left > 0) {
        DWORD chunk = (DWORD)(left > 0x40000000u ? 0x40000000u : left);
        DWORD wrote = 0;
        if (!WriteFile(conn->h, p, chunk, &wrote, NULL) || wrote == 0) return 0;
        p += wrote;
        left -= (usize)wrote;
    }
    return 1;
}

void os_local_shutdown_write(OsLocalConn *conn) {
    (void)conn;
}

void os_local_close(OsLocalConn *conn) {
    if (!conn) return;
    if (conn->h && conn->h != INVALID_HANDLE_VALUE) CloseHandle(conn->h);
    os_mem_free(conn);
}

b32 os_file_stamp(const char *path, OsFileStamp *out) {
    if (out) MemoryZeroStruct(out);
    if (!path || !path[0] || !out) return 0;
    wchar_t w[OS_PATH_MAX];
    if (!utf8_to_wide_long(path, w, OS_PATH_MAX)) return 0;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(w, GetFileExInfoStandard, &fad)) return 0;
    out->sec = win_filetime_to_unix_sec(fad.ftLastWriteTime);
    out->nsec = win_filetime_to_unix_nsec(fad.ftLastWriteTime);
    return 1;
}

/* ---- Reveal a File in Explorer (selects the file when possible) ---- */

b32 os_reveal_file(const char *path) {
    if (!path || !path[0]) return 0;
    char env[16];
    if (os_env_get("FASTC_NATIVE_PICKER", env, sizeof(env)) && env[0] == '0') return 0;
    wchar_t *wpath = win_utf8_to_wide_alloc(path);
    if (!wpath) return 0;
    for (usize i = 0u; i < OS_PATH_MAX && wpath[i]; ++i) {
        if (wpath[i] == L'/') wpath[i] = L'\\';
    }
    usize plen = win_wlen(wpath);
    wchar_t params[OS_PATH_MAX + 16];
    const wchar_t pfx[] = L"/select,\"";
    usize pos = 0u;
    for (usize i = 0u; pfx[i]; ++i) params[pos++] = pfx[i];
    if (pos + plen + 2u >= (usize)(sizeof(params) / sizeof(params[0]))) {
        free(wpath);
        return 0;
    }
    for (usize i = 0u; i < plen; ++i) params[pos++] = wpath[i];
    params[pos++] = L'"';
    params[pos] = L'\0';
    free(wpath);

    HMODULE h_shell = LoadLibraryW(L"shell32.dll");
    if (!h_shell) return 0;
    typedef HINSTANCE (WINAPI *FnShellExecuteW)(HWND, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, INT);
    FnShellExecuteW p_exec = (FnShellExecuteW)(void *)GetProcAddress(h_shell, "ShellExecuteW");
    b32 ok = 0;
    if (p_exec) {
        HINSTANCE r = p_exec(NULL, L"open", L"explorer.exe", params, NULL, SW_SHOWNORMAL);
        ok = ((INT_PTR)r > 32) ? 1 : 0;
    }
    FreeLibrary(h_shell);
    return ok;
}

void os_notify_file_changed(const char *path) {
    if (!path || !path[0]) return;
    wchar_t *wpath = win_utf8_to_wide_alloc(path);
    if (!wpath) return;
    for (usize i = 0u; i < OS_PATH_MAX && wpath[i]; ++i) {
        if (wpath[i] == L'/') wpath[i] = L'\\';
    }
    HMODULE h_shell = LoadLibraryW(L"shell32.dll");
    if (h_shell) {
        typedef void (WINAPI *FnSHChangeNotify)(LONG, UINT, LPCVOID, LPCVOID);
        FnSHChangeNotify p_notify = (FnSHChangeNotify)(void *)GetProcAddress(h_shell, "SHChangeNotify");
        if (p_notify) {
            /* SHCNE_UPDATEITEM = 0x00002000, SHCNF_PATHW = 0x0005 */
            p_notify(0x00002000, 0x0005u, wpath, NULL);
        }
        FreeLibrary(h_shell);
    }
    free(wpath);
}
