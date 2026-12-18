/*
 * freestanding.c - Minimal libc surface for clang --target=wasm32 builds.
 * Only what the export TUs actually reference: bump malloc/free, memcpy/
 * memset/memmove/strlen/str*, clock_gettime/poll/signal shims, rand seed.
 * Everything else is expected to be weak-imported from the JS host.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>

/* --- Bump allocator over a static heap (export frames are short-lived;
       leak-per-frame growth is capped by process/session lifetime). --- */
static unsigned char g_heap[8 * 1024 * 1024];
static usize g_heap_pos = 0;

static void *bump_alloc(usize n, usize align) {
    usize p = (g_heap_pos + (align - 1)) & ~(align - 1);
    if (p + n > sizeof(g_heap)) return NULL;
    g_heap_pos = p + n;
    return g_heap + p;
}

void *malloc(usize n) { return bump_alloc(n ? n : 1, 16); }
void free(void *p) { (void)p; /* bump allocator: no-op */ }
void *calloc(usize count, usize size) {
    usize total = count * size;
    void *p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}
void *realloc(void *ptr, usize n) {
    if (!ptr) return malloc(n);
    void *np = malloc(n);
    if (!np) return NULL;
    memcpy(np, ptr, n > 4096 ? 4096 : n);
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
    for (; *h; h++) if (strncmp(h, n, strlen(n)) == 0) return (char *)h;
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

/* --- PRNG seed (xorshift from a JS-supplied entropy import when present) --- */
extern u32 wasm_js_random_u32(void) __attribute__((weak));
u64 wasm_rng_seed(void) {
    if (wasm_js_random_u32) {
        u64 v = ((u64)wasm_js_random_u32() << 32) | wasm_js_random_u32();
        return v ? v : 0xA341316C5EED1234ULL;
    }
    static u64 x = 0x12345678abcdefULL;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return x;
}

/* --- math shims (HostAPI) via compiler-rt style approximations --- */
float wasm_powf(float x, float y) {
    /* exp(y*log(x)) with Taylor/series fallbacks; good enough for UI math. */
    extern float wasm_expf(float);
    extern float wasm_logf(float);
    if (x <= 0.0f) return 0.0f;
    return wasm_expf(y * wasm_logf(x));
}
float wasm_logf(float x) {
    if (x <= 0.0f) return -3.4e38f;
    /* frexp-style decomposition + atanh series (good to ~1e-4). */
    int e = 0;
    float m = x;
    while (m >= 2.0f) {
        m *= 0.5f;
        e++;
    }
    while (m < 0.5f) {
        m *= 2.0f;
        e--;
    }
    float z = (m - 1.0f) / (m + 1.0f);
    float z2 = z * z, term = z, sum = 0.0f;
    for (int i = 1; i < 32; i += 2) { sum += term / (float)i; term *= z2; }
    return 2.0f * sum + (float)e * 0.6931471805599453f;
}
float wasm_expf(float x) {
    if (x < -80.0f) return 0.0f;
    if (x > 80.0f) return 3.4e38f;
    float sum = 1.0f, term = 1.0f;
    for (int i = 1; i < 20; i++) { term *= x / (float)i; sum += term; }
    return sum;
}
float wasm_cbrtf(float x) {
    if (x == 0.0f) return 0.0f;
    float sign = x < 0.0f ? -1.0f : 1.0f;
    float ax = x < 0.0f ? -x : x;
    float g = ax > 1.0f ? ax * 0.5f : 1.0f;
    for (int i = 0; i < 24; i++) g = (2.0f * g + ax / (g * g)) / 3.0f;
    return sign * g;
}

/* --- file stubs for scoped saves (host page owns persistence) --- */
extern int wasm_js_save_file(const char *name, const void *data, u64 size)
    __attribute__((weak));
extern int wasm_js_load_file(const char *name, void *buf, u64 cap,
                             u64 *out_size) __attribute__((weak));
int wasm_save_file(const char *name, const void *data, u64 size) {
    if (wasm_js_save_file) return wasm_js_save_file(name, data, size);
    return 0;
}
int wasm_load_file(const char *name, void *buf, u64 cap, u64 *out_size) {
    if (wasm_js_load_file) return wasm_js_load_file(name, buf, cap, out_size);
    (void)name;
    (void)buf;
    (void)cap;
    if (out_size) *out_size = 0;
    return 0;
}

/* --- FastC OS layer shims for freestanding WASM --- */
void *os_mem_alloc(usize size) { return malloc(size); }
void *os_mem_calloc(usize count, usize elem_size) { return calloc(count, elem_size); }
void *os_mem_realloc(void *ptr, usize size) { return realloc(ptr, size); }
void  os_mem_free(void *ptr) { free(ptr); }
void  os_stderr_fmt(const char *fmt, ...) { (void)fmt; }
void  os_abort(void) { __builtin_trap(); }
