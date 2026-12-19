/*
 * freestanding.c - Minimal libc surface for clang --target=wasm32 builds.
 * Only what the export TUs actually reference: bump malloc/free, memcpy/
 * memset/memmove/strlen/str*, ctype helpers, and FastC OS memory shims.
 * Everything else is expected to be imported from the JS host.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>

typedef __SIZE_TYPE__    usize;
typedef __PTRDIFF_TYPE__ isize;
typedef __INT64_TYPE__   i64;
typedef __UINT64_TYPE__  u64;
typedef __UINTPTR_TYPE__ uptr;
typedef unsigned int     u32;

/* --- Bump allocator over a static heap (export frames are short-lived;
       leak-per-frame growth is capped by process/session lifetime). --- */
static unsigned char g_heap[8 * 1024 * 1024];
static usize g_heap_pos = 0;

/* 16-byte aligned allocation header placed immediately before each returned
   pointer so realloc() knows the exact previous allocation size. */
typedef struct {
    usize alloc_size;
    unsigned char pad[16 - sizeof(usize)];
} BumpHeader;

_Static_assert(sizeof(BumpHeader) == 16, "BumpHeader must be 16 bytes");

static void *bump_alloc(usize requested, usize actual, usize align) {
    if (align < 16) align = 16;
    if (actual > sizeof(g_heap) - sizeof(BumpHeader)) return NULL;
    usize p = (g_heap_pos + (align - 1)) & ~(align - 1);
    if (p > sizeof(g_heap) - sizeof(BumpHeader)) return NULL;
    usize data_off = p + sizeof(BumpHeader);
    if (actual > sizeof(g_heap) - data_off) return NULL;
    BumpHeader *hdr = (BumpHeader *)(g_heap + p);
    hdr->alloc_size = requested;
    g_heap_pos = data_off + actual;
    return g_heap + data_off;
}

void *malloc(usize n) {
    return bump_alloc(n, n ? n : 1, 16);
}
void free(void *p) { (void)p; /* bump allocator: no-op */ }
void *calloc(usize count, usize size) {
    if (size != 0 && count > sizeof(g_heap) / size) return NULL;
    usize total = count * size;
    void *p = malloc(total);
    if (p && total > 0) memset(p, 0, total);
    return p;
}
void *realloc(void *ptr, usize n) {
    if (!ptr) return malloc(n);
    if (n == 0) return NULL;
    const unsigned char *raw = (const unsigned char *)ptr;
    usize old_size = 0;
    if (raw >= g_heap + sizeof(BumpHeader) && raw <= g_heap + sizeof(g_heap)) {
        const BumpHeader *hdr = ((const BumpHeader *)ptr) - 1;
        old_size = hdr->alloc_size;
    }
    if (n <= old_size) return ptr;
    void *np = malloc(n);
    if (!np) return NULL;
    usize copy = old_size < n ? old_size : n;
    if (copy > 0) memcpy(np, ptr, copy);
    return np;
}
char *strdup(const char *s) {
    if (!s) return NULL;
    usize n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

/* --- string/memory (compiler may emit calls to these) --- */
void *memcpy(void *dst, const void *src, usize n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    for (usize i = 0; i < n; i++) d[i] = s[i];
    return dst;
}
void *memset(void *dst, int v, usize n) {
    unsigned char *d = (unsigned char *)dst;
    for (usize i = 0; i < n; i++) d[i] = (unsigned char)v;
    return dst;
}
void *memmove(void *dst, const void *src, usize n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if (d < s) { for (usize i = 0; i < n; i++) d[i] = s[i]; }
    else { for (usize i = n; i > 0; i--) d[i - 1] = s[i - 1]; }
    return dst;
}
int memcmp(const void *a, const void *b, usize n) {
    const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
    for (usize i = 0; i < n; i++) if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}
usize strlen(const char *s) {
    usize n = 0;
    if (s) while (s[n]) n++;
    return n;
}
int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}
int strncmp(const char *a, const char *b, usize n) {
    for (usize i = 0; i < n; i++) {
        if (a[i] != b[i]) return (unsigned char)a[i] - (unsigned char)b[i];
        if (!a[i]) return 0;
    }
    return 0;
}
char *strchr(const char *s, int c) {
    if (!s) return NULL;
    while (*s) {
        if (*s == (char)c) return (char *)s;
        s++;
    }
    return (c == '\0') ? (char *)s : NULL;
}
char *strstr(const char *h, const char *n) {
    if (!*n) return (char *)h;
    usize nlen = strlen(n);
    for (; *h; h++) if (strncmp(h, n, nlen) == 0) return (char *)h;
    return NULL;
}
char *strtok_r(char *s, const char *delim, char **save) {
    if (!s) s = *save;
    if (!s) return NULL;
    while (*s && strchr(delim, *s)) s++;
    if (!*s) {
        *save = s;
        return NULL;
    }
    char *start = s;
    while (*s && !strchr(delim, *s)) s++;
    if (*s) {
        *s = '\0';
        *save = s + 1;
    } else {
        *save = s;
    }
    return start;
}

/* --- ctype-lite --- */
int isspace(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }
int isdigit(int c) { return c >= '0' && c <= '9'; }
int isalpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
int tolower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
int toupper(int c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }

/* --- FastC OS layer shims for freestanding WASM --- */
void *os_mem_alloc(usize size) { return malloc(size); }
void *os_mem_calloc(usize count, usize elem_size) { return calloc(count, elem_size); }
void *os_mem_realloc(void *ptr, usize size) { return realloc(ptr, size); }
void  os_mem_free(void *ptr) { free(ptr); }
void  os_stderr_fmt(const char *fmt, ...) { (void)fmt; }
void  os_abort(void) { __builtin_trap(); }
