/*
 * wasm-shim.c - Freestanding implementations for the wasm32 export build.
 * No-ops / analysis stubs where the JS host owns the real facility.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/mman.h>

/* stdio stubs (host page owns real IO; status goes nowhere in freestanding) */
void prof_begin(const char *name) { (void)name; }
void prof_end(void) {}
static struct FILE g_stderr_obj, g_stdout_obj;
FILE *stderr = &g_stderr_obj;
FILE *stdout = &g_stdout_obj;

static int shim_vsnprintf(char *buf, usize cap, const char *fmt, va_list ap) {
    (void)ap;
    usize n = 0;
    if (!fmt) {
        if (cap) buf[0] = '\0';
        return 0;
    }
    for (const char *p = fmt; *p && n + 1 < cap; p++) {
        if (*p == '%' && p[1]) {
            p++;
            if (*p == 's' || *p == 'd' || *p == 'i' || *p == 'u' || *p == 'f' || *p == 'x' || *p == 'c' || *p == '%') {
                /* Best-effort: emit placeholder (diagnostics only). */
                if (*p == '%') buf[n++] = '%';
                else buf[n++] = '?';
                continue;
            }
            buf[n++] = *p;
        } else {
            buf[n++] = *p;
        }
    }
    if (cap) buf[n] = '\0';
    return (int)n;
}
int snprintf(char *buf, usize cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = shim_vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    return r;
}
int vsnprintf(char *buf, usize cap, const char *fmt, va_list ap) {
    return shim_vsnprintf(buf, cap, fmt, ap);
}
int printf(const char *fmt, ...) {
    (void)fmt;
    return 0;
}
int fprintf(FILE *f, const char *fmt, ...) {
    (void)f;
    (void)fmt;
    return 0;
}
int sprintf(char *buf, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = snprintf(buf, 1 << 20, fmt);
    (void)ap;
    return r;
}
usize fread(void *p, usize sz, usize n, FILE *f) {
    (void)p;
    (void)sz;
    (void)n;
    (void)f;
    return 0;
}
usize fwrite(const void *p, usize sz, usize n, FILE *f) {
    (void)p;
    (void)sz;
    (void)n;
    (void)f;
    return n;
}
int fputs(const char *s, FILE *f) {
    (void)s;
    (void)f;
    return 0;
}
int fputc(int c, FILE *f) {
    (void)c;
    (void)f;
    return c;
}
char *fgets(char *s, int n, FILE *f) {
    (void)n;
    (void)f;
    if (s) s[0] = '\0';
    return NULL;
}
int fclose(FILE *f) {
    (void)f;
    return 0;
}
FILE *fopen(const char *path, const char *mode) {
    (void)path;
    (void)mode;
    return NULL;
}
int fflush(FILE *f) {
    (void)f;
    return 0;
}
int fseek(FILE *f, i64 off, int whence) {
    (void)f;
    (void)off;
    (void)whence;
    return 0;
}
i64 ftell(FILE *f) {
    (void)f;
    return 0;
}
void perror(const char *s) { (void)s; }

/* time/poll/signal stubs */
int clock_gettime(int clk, struct timespec *ts) {
    (void)clk;
    extern double wasm_js_now_ms(void) __attribute__((weak));
    double ms = wasm_js_now_ms ? wasm_js_now_ms() : 0.0;
    if (ts) {
        ts->tv_sec = (i64)(ms / 1000.0);
        ts->tv_nsec = (i64)((ms - (double)ts->tv_sec * 1000.0) * 1e6);
    }
    return 0;
}
int poll(struct pollfd *fds, u64 nfds, int timeout) {
    (void)fds;
    (void)nfds;
    (void)timeout;
    return 0;
}
typedef void (*shim_sighandler_t)(int);
shim_sighandler_t signal(int sig, shim_sighandler_t handler) {
    (void)sig;
    (void)handler;
    return (shim_sighandler_t)0;
}
int sigemptyset(sigset_t *s) {
    (void)s;
    return 0;
}
int sigaction(int sig, const void *act, void *old) {
    (void)sig;
    (void)act;
    (void)old;
    return 0;
}

/* unistd / fcntl stubs */
isize read(int fd, void *buf, usize n) {
    (void)fd;
    (void)buf;
    (void)n;
    return 0;
}
isize write(int fd, const void *buf, usize n) {
    (void)fd;
    (void)buf;
    return (isize)n;
}
int close(int fd) {
    (void)fd;
    return 0;
}
int getpid(void) { return 1; }
int usleep(unsigned int usec) {
    (void)usec;
    return 0;
}
int fcntl(int fd, int cmd, ...) {
    (void)fd;
    (void)cmd;
    return 0;
}
int open(const char *path, int flags, ...) {
    (void)path;
    (void)flags;
    return -1;
}

/* pthread stubs (single-threaded wasm) */
int pthread_mutex_init(pthread_mutex_t *m, const void *attr) {
    (void)m;
    (void)attr;
    return 0;
}
int pthread_mutex_lock(pthread_mutex_t *m) {
    (void)m;
    return 0;
}
int pthread_mutex_unlock(pthread_mutex_t *m) {
    (void)m;
    return 0;
}
int pthread_create(pthread_t *t, const void *attr, void *(*fn)(void *), void *arg) {
    (void)t;
    (void)attr;
    (void)fn;
    (void)arg;
    return -1; /* no threads in freestanding wasm v1 */
}
int pthread_detach(pthread_t t) {
    (void)t;
    return 0;
}

/* stat/mkdir/mman stubs */
int stat(const char *path, struct stat *st) {
    (void)path;
    if (st) {
        st->st_mode = 0100644;
        st->st_size = 0;
    }
    return -1;
}
int mkdir(const char *path, int mode) {
    (void)path;
    (void)mode;
    return 0;
}
void *mmap(void *addr, usize len, int prot, int flags, int fd, i64 off) {
    (void)addr;
    (void)len;
    (void)prot;
    (void)flags;
    (void)fd;
    (void)off;
    return (void *)-1;
}
int munmap(void *addr, usize len) {
    (void)addr;
    (void)len;
    return 0;
}

/* stdlib helpers */
i64 strtol(const char *s, char **end, int base) {
    (void)base;
    if (!s) return 0;
    i64 v = 0;
    int neg = 0;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '-') {
        neg = 1;
        s++;
    } else if (*s == '+') {
        s++;
    }
    if (!*s || *s < '0' || *s > '9') {
        if (end) *end = (char *)s;
        return 0;
    }
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        s++;
    }
    if (end) *end = (char *)s;
    return neg ? -v : v;
}
double strtod(const char *s, char **end) {
    if (!s) return 0.0;
    double v = 0.0;
    int neg = 0;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '-') {
        neg = 1;
        s++;
    }
    int any = 0;
    while (*s >= '0' && *s <= '9') {
        v = v * 10.0 + (double)(*s - '0');
        s++;
        any = 1;
    }
    if (*s == '.') {
        s++;
        double frac = 0.1;
        while (*s >= '0' && *s <= '9') {
            v += frac * (double)(*s - '0');
            frac *= 0.1;
            s++;
            any = 1;
        }
    }
    if (end) *end = (char *)(any ? s : s);
    return neg ? -v : v;
}
int atoi(const char *s) { return (int)strtol(s, NULL, 10); }
int abs(int x) { return x < 0 ? -x : x; }
void qsort(void *base, usize nmemb, usize size, int (*cmp)(const void *, const void *)) {
    unsigned char *b = (unsigned char *)base;
    /* insertion sort: microui uses qsort only for tiny container lists */
    for (usize i = 1; i < nmemb; i++) {
        unsigned char tmp[32];
        if (size > sizeof(tmp)) continue;
        memcpy(tmp, b + i * size, size);
        usize j = i;
        while (j > 0 && cmp(b + (j - 1) * size, tmp) > 0) {
            memcpy(b + j * size, b + (j - 1) * size, size);
            j--;
        }
        memcpy(b + j * size, tmp, size);
    }
}
void exit(int code) { (void)code; for (;;) { } }
void abort(void) { for (;;) { } }

/* Key-mask helpers (defined in host/cmd_core.c natively; duplicated here
   for the freestanding link — keep in sync with cmd_core.c). */
typedef unsigned int shim_u32;
void platform_key_mask_set(shim_u32 mask[4], int k) {
    if (k > 0 && k < 128) mask[k >> 5] |= (1u << (k & 31));
}
void platform_key_mask_clear(shim_u32 mask[4], int k) {
    if (k > 0 && k < 128) mask[k >> 5] &= ~(1u << (k & 31));
}
int platform_key_mask_get(const shim_u32 mask[4], int k) {
    if (k <= 0 || k >= 128) return 0;
    return (mask[k >> 5] & (1u << (k & 31))) != 0;
}

/* math (wasm has native f32 ops for sqrt; trig via series) */
float fabsf(float x) { return x < 0.0f ? -x : x; }
float sqrtf(float x) {
    if (x <= 0.0f) return 0.0f;
    float g = x * 0.5f + 0.5f;
    for (int i = 0; i < 24; i++) g = 0.5f * (g + x / g);
    return g;
}
float ceilf(float x) {
    int i = (int)x;
    return x > (float)i ? (float)(i + 1) : x;
}
float floorf(float x) {
    int i = (int)x;
    return x < (float)i ? (float)(i - 1) : x;
}
float fmaxf(float a, float b) { return a > b ? a : b; }
float fminf(float a, float b) { return a < b ? a : b; }
static float wasm_sinf(float x) {
    /* Range-reduce to [-pi,pi], Taylor to x^11. */
    const float PI = 3.14159265f;
    while (x > PI) x -= 2.0f * PI;
    while (x < -PI) x += 2.0f * PI;
    float x2 = x * x, term = x, sum = x;
    float fact = 1.0f;
    for (int i = 3; i <= 11; i += 2) {
        term *= -x2 / ((float)(i - 1) * (float)i);
        sum += term;
    }
    (void)fact;
    return sum;
}
float sinf(float x) { return wasm_sinf(x); }
double sin(double x) { return (double)wasm_sinf((float)x); }
float cosf(float x) { return wasm_sinf(x + 1.5707963f); }
double cos(double x) { return (double)wasm_sinf((float)x + 1.5707963f); }
