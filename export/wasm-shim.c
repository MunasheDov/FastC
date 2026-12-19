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
#include <math.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/mman.h>

typedef __SIZE_TYPE__    usize;
typedef __PTRDIFF_TYPE__ isize;
typedef __INT64_TYPE__   i64;
typedef __UINT64_TYPE__  u64;
typedef __UINTPTR_TYPE__ uptr;
typedef unsigned int     u32;

/* stdio stubs (host page owns real IO; status goes nowhere in freestanding) */
void prof_begin(const char *name) { (void)name; }
void prof_end(void) {}
static struct FILE g_stderr_obj, g_stdout_obj;
FILE *stderr = &g_stderr_obj;
FILE *stdout = &g_stdout_obj;

static void shim_out_char(char *buf, usize cap, usize *pos, char ch) {
    if (buf && cap > 0 && *pos + 1 < cap) {
        buf[*pos] = ch;
    }
    (*pos)++;
}

static void shim_out_repeat(char *buf, usize cap, usize *pos, char ch, int count) {
    for (int i = 0; i < count; i++) shim_out_char(buf, cap, pos, ch);
}

static void shim_out_str(char *buf, usize cap, usize *pos, const char *s, usize len) {
    for (usize i = 0; i < len; i++) shim_out_char(buf, cap, pos, s[i]);
}

static usize shim_fmt_uint(char *tmp, u64 v, unsigned int base, int upper) {
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    usize n = 0;
    if (v == 0) {
        tmp[n++] = '0';
        return n;
    }
    while (v != 0) {
        tmp[n++] = digits[v % base];
        v /= base;
    }
    for (usize i = 0, j = n - 1; i < j; i++, j--) {
        char t = tmp[i];
        tmp[i] = tmp[j];
        tmp[j] = t;
    }
    return n;
}

static int shim_is_nan(double x) { return x != x; }
static int shim_is_inf(double x) { return x == (1.0 / 0.0) || x == -(1.0 / 0.0); }

static void shim_emit_padded(char *buf, usize cap, usize *pos,
                             const char *prefix, usize prefix_len,
                             const char *body, usize body_len,
                             int zero_pad_digits,
                             int width, int flag_left, int flag_zero) {
    int total = (int)prefix_len + zero_pad_digits + (int)body_len;
    int pad = width > total ? width - total : 0;
    if (!flag_left && !flag_zero) shim_out_repeat(buf, cap, pos, ' ', pad);
    shim_out_str(buf, cap, pos, prefix, prefix_len);
    if (!flag_left && flag_zero) shim_out_repeat(buf, cap, pos, '0', pad);
    shim_out_repeat(buf, cap, pos, '0', zero_pad_digits);
    shim_out_str(buf, cap, pos, body, body_len);
    if (flag_left) shim_out_repeat(buf, cap, pos, ' ', pad);
}

static int shim_vsnprintf(char *buf, usize cap, const char *fmt, va_list ap) {
    usize pos = 0;
    if (!fmt) {
        if (buf && cap > 0) buf[0] = '\0';
        return 0;
    }
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') {
            shim_out_char(buf, cap, &pos, *p);
            continue;
        }
        p++;
        if (!*p) break;
        if (*p == '%') {
            shim_out_char(buf, cap, &pos, '%');
            continue;
        }

        int flag_left = 0, flag_plus = 0, flag_space = 0, flag_zero = 0, flag_alt = 0;
        for (;;) {
            if (*p == '-') flag_left = 1;
            else if (*p == '+') flag_plus = 1;
            else if (*p == ' ') flag_space = 1;
            else if (*p == '0') flag_zero = 1;
            else if (*p == '#') flag_alt = 1;
            else break;
            p++;
        }

        int width = 0;
        if (*p == '*') {
            width = va_arg(ap, int);
            if (width < 0) {
                flag_left = 1;
                width = -width;
            }
            p++;
        } else {
            while (*p >= '0' && *p <= '9') {
                width = width * 10 + (*p - '0');
                p++;
            }
        }

        int has_prec = 0;
        int prec = 0;
        if (*p == '.') {
            has_prec = 1;
            p++;
            if (*p == '*') {
                prec = va_arg(ap, int);
                if (prec < 0) {
                    has_prec = 0;
                    prec = 0;
                }
                p++;
            } else {
                while (*p >= '0' && *p <= '9') {
                    prec = prec * 10 + (*p - '0');
                    p++;
                }
            }
        }

        /* Length modifier: 0=default, 1=hh, 2=h, 3=l, 4=ll, 5=z, 6=t */
        int len_mod = 0;
        if (*p == 'h') {
            p++;
            if (*p == 'h') {
                len_mod = 1;
                p++;
            } else {
                len_mod = 2;
            }
        } else if (*p == 'l') {
            p++;
            if (*p == 'l') {
                len_mod = 4;
                p++;
            } else {
                len_mod = 3;
            }
        } else if (*p == 'z') {
            len_mod = 5;
            p++;
        } else if (*p == 't') {
            len_mod = 6;
            p++;
        }

        char spec = *p;
        if (!spec) break;

        if (spec == 'c') {
            char ch = (char)va_arg(ap, int);
            shim_emit_padded(buf, cap, &pos, "", 0, &ch, 1, 0, width, flag_left, 0);
        } else if (spec == 's') {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            usize slen = 0;
            if (has_prec) {
                while (slen < (usize)prec && s[slen]) slen++;
            } else {
                slen = strlen(s);
            }
            shim_emit_padded(buf, cap, &pos, "", 0, s, slen, 0, width, flag_left, 0);
        } else if (spec == 'd' || spec == 'i') {
            i64 sv = 0;
            if (len_mod == 4) sv = va_arg(ap, i64);
            else if (len_mod == 3) sv = (i64)va_arg(ap, isize);
            else if (len_mod == 5) sv = (i64)va_arg(ap, isize);
            else if (len_mod == 6) sv = (i64)va_arg(ap, isize);
            else if (len_mod == 2) sv = (short)va_arg(ap, int);
            else if (len_mod == 1) sv = (signed char)va_arg(ap, int);
            else sv = va_arg(ap, int);

            char prefix[2];
            usize prefix_len = 0;
            u64 uv;
            if (sv < 0) {
                prefix[prefix_len++] = '-';
                uv = (u64)(-(sv + 1)) + 1ULL;
            } else {
                if (flag_plus) prefix[prefix_len++] = '+';
                else if (flag_space) prefix[prefix_len++] = ' ';
                uv = (u64)sv;
            }
            char tmp[32];
            usize dlen = (has_prec && prec == 0 && uv == 0) ? 0 : shim_fmt_uint(tmp, uv, 10, 0);
            int zp = (has_prec && prec > (int)dlen) ? (prec - (int)dlen) : 0;
            int use_zero = flag_zero && !has_prec && !flag_left;
            shim_emit_padded(buf, cap, &pos, prefix, prefix_len, tmp, dlen, zp, width, flag_left, use_zero);
        } else if (spec == 'u' || spec == 'x' || spec == 'X' || spec == 'o') {
            u64 uv = 0;
            if (len_mod == 4) uv = va_arg(ap, u64);
            else if (len_mod == 3) uv = (u64)va_arg(ap, usize);
            else if (len_mod == 5) uv = (u64)va_arg(ap, usize);
            else if (len_mod == 6) uv = (u64)va_arg(ap, isize);
            else if (len_mod == 2) uv = (unsigned short)va_arg(ap, unsigned int);
            else if (len_mod == 1) uv = (unsigned char)va_arg(ap, unsigned int);
            else uv = va_arg(ap, unsigned int);

            unsigned int base = (spec == 'u') ? 10u : (spec == 'o' ? 8u : 16u);
            int upper = (spec == 'X');
            char prefix[3];
            usize prefix_len = 0;
            if (flag_alt && uv != 0) {
                if (spec == 'x') {
                    prefix[prefix_len++] = '0';
                    prefix[prefix_len++] = 'x';
                } else if (spec == 'X') {
                    prefix[prefix_len++] = '0';
                    prefix[prefix_len++] = 'X';
                } else if (spec == 'o') {
                    prefix[prefix_len++] = '0';
                }
            }
            char tmp[32];
            usize dlen = (has_prec && prec == 0 && uv == 0) ? 0 : shim_fmt_uint(tmp, uv, base, upper);
            if (flag_alt && spec == 'o' && uv == 0 && has_prec && prec == 0) {
                tmp[0] = '0';
                dlen = 1;
            }
            int zp = (has_prec && prec > (int)dlen) ? (prec - (int)dlen) : 0;
            int use_zero = flag_zero && !has_prec && !flag_left;
            shim_emit_padded(buf, cap, &pos, prefix, prefix_len, tmp, dlen, zp, width, flag_left, use_zero);
        } else if (spec == 'p') {
            uptr pv = (uptr)va_arg(ap, void *);
            char tmp[32];
            usize dlen = shim_fmt_uint(tmp, (u64)pv, 16, 0);
            int zp = (has_prec && prec > (int)dlen) ? (prec - (int)dlen) : 0;
            shim_emit_padded(buf, cap, &pos, "0x", 2, tmp, dlen, zp, width, flag_left, 0);
        } else if (spec == 'f' || spec == 'F') {
            double dv = va_arg(ap, double);
            int fprec = has_prec ? prec : 6;
            if (fprec > 18) fprec = 18;
            char prefix[2];
            usize prefix_len = 0;
            int is_neg = 0;
            /* Detect negative values including -0.0 via sign bit */
            union { double d; u64 u; } uval;
            uval.d = dv;
            if (uval.u >> 63) {
                is_neg = 1;
                dv = -dv;
            }
            if (is_neg) prefix[prefix_len++] = '-';
            else if (flag_plus) prefix[prefix_len++] = '+';
            else if (flag_space) prefix[prefix_len++] = ' ';

            if (shim_is_nan(dv)) {
                const char *ns = (spec == 'F') ? "NAN" : "nan";
                shim_emit_padded(buf, cap, &pos, prefix, prefix_len, ns, 3, 0, width, flag_left, 0);
            } else if (shim_is_inf(dv)) {
                const char *is = (spec == 'F') ? "INF" : "inf";
                shim_emit_padded(buf, cap, &pos, prefix, prefix_len, is, 3, 0, width, flag_left, 0);
            } else {
                double scale = 1.0;
                for (int i = 0; i < fprec; i++) scale *= 10.0;
                double rounded = dv;
                if (rounded < 9.0e18) {
                    rounded = (double)((u64)(dv * scale + 0.5)) / scale;
                    u64 ipart = (u64)rounded;
                    double frac = rounded - (double)ipart;
                    u64 fpart = 0;
                    if (fprec > 0) {
                        double fs = frac * scale + 0.5;
                        fpart = (u64)fs;
                        u64 limit = (u64)scale;
                        if (fpart >= limit) {
                            fpart -= limit;
                            ipart++;
                        }
                    }
                    char fbuf[96];
                    usize flen = shim_fmt_uint(fbuf, ipart, 10, 0);
                    if (fprec > 0 || flag_alt) {
                        fbuf[flen++] = '.';
                        if (fprec > 0) {
                            char frac_digits[32];
                            usize fd = shim_fmt_uint(frac_digits, fpart, 10, 0);
                            for (int z = fprec - (int)fd; z > 0 && flen < sizeof(fbuf); z--) {
                                fbuf[flen++] = '0';
                            }
                            for (usize i = 0; i < fd && flen < sizeof(fbuf); i++) {
                                fbuf[flen++] = frac_digits[i];
                            }
                        }
                    }
                    int use_zero = flag_zero && !flag_left;
                    shim_emit_padded(buf, cap, &pos, prefix, prefix_len, fbuf, flen, 0, width, flag_left, use_zero);
                } else {
                    const char *big = "inf";
                    shim_emit_padded(buf, cap, &pos, prefix, prefix_len, big, 3, 0, width, flag_left, 0);
                }
            }
        } else {
            shim_out_char(buf, cap, &pos, '%');
            shim_out_char(buf, cap, &pos, spec);
        }
    }
    if (buf && cap > 0) {
        usize term = pos < cap ? pos : cap - 1;
        buf[term] = '\0';
    }
    return (int)pos;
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
    int r = shim_vsnprintf(buf, (usize)(1u << 20), fmt, ap);
    va_end(ap);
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
int fseek(FILE *f, isize off, int whence) {
    (void)f;
    (void)off;
    (void)whence;
    return 0;
}
isize ftell(FILE *f) {
    (void)f;
    return 0;
}
void perror(const char *s) { (void)s; }

/* Missing string.h helpers declared in export/wasm-shim/string.h */
char *strcpy(char *d, const char *s) {
    char *ret = d;
    while ((*d++ = *s++) != '\0') {}
    return ret;
}
char *strncpy(char *d, const char *s, usize n) {
    usize i = 0;
    for (; i < n && s[i] != '\0'; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = '\0';
    return d;
}
char *strcat(char *d, const char *s) {
    char *ret = d;
    while (*d) d++;
    while ((*d++ = *s++) != '\0') {}
    return ret;
}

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
int poll(struct pollfd *fds, usize nfds, int timeout) {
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
void *mmap(void *addr, usize len, int prot, int flags, int fd, isize off) {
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
isize strtol(const char *s, char **end, int base) {
    if (!s) return 0;
    isize v = 0;
    int neg = 0;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
    if (*s == '-') {
        neg = 1;
        s++;
    } else if (*s == '+') {
        s++;
    }
    if (base == 0) {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            base = 16;
            s += 2;
        } else if (s[0] == '0') {
            base = 8;
        } else {
            base = 10;
        }
    } else if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
    }
    if (base < 2 || base > 36) base = 10;
    int any = 0;
    while (*s) {
        int d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'z') d = 10 + (*s - 'a');
        else if (*s >= 'A' && *s <= 'Z') d = 10 + (*s - 'A');
        else break;
        if (d >= base) break;
        v = v * base + d;
        s++;
        any = 1;
    }
    if (end) *end = any ? (char *)s : (char *)s;
    return neg ? -v : v;
}
double strtod(const char *s, char **end) {
    if (!s) return 0.0;
    double v = 0.0;
    int neg = 0;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
    if (*s == '-') {
        neg = 1;
        s++;
    } else if (*s == '+') {
        s++;
    }
    while (*s >= '0' && *s <= '9') {
        v = v * 10.0 + (double)(*s - '0');
        s++;
    }
    if (*s == '.') {
        s++;
        double frac = 0.1;
        while (*s >= '0' && *s <= '9') {
            v += frac * (double)(*s - '0');
            frac *= 0.1;
            s++;
        }
    }
    if (end) *end = (char *)s;
    return neg ? -v : v;
}
int atoi(const char *s) { return (int)strtol(s, NULL, 10); }
int abs(int x) { return x < 0 ? -x : x; }

static void shim_swap_bytes(unsigned char *a, unsigned char *b, usize size) {
    if (a == b) return;
    for (usize k = 0; k < size; k++) {
        unsigned char t = a[k];
        a[k] = b[k];
        b[k] = t;
    }
}

void qsort(void *base, usize nmemb, usize size, int (*cmp)(const void *, const void *)) {
    if (!base || nmemb < 2 || size == 0 || !cmp) return;
    unsigned char *b = (unsigned char *)base;
    /* Iterative insertion sort with byte-by-byte swap handles any element size. */
    for (usize i = 1; i < nmemb; i++) {
        usize j = i;
        while (j > 0 && cmp(b + (j - 1) * size, b + j * size) > 0) {
            shim_swap_bytes(b + (j - 1) * size, b + j * size, size);
            j--;
        }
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

/* math (freestanding f32/f64 implementations without recursion) */
float fabsf(float x) { return x < 0.0f ? -x : x; }
float sqrtf(float x) {
    if (x != x) return x;
    if (x < 0.0f) return 0.0f / 0.0f;
    if (x == 0.0f) return 0.0f;
    double d = (double)x;
    double g = d > 1.0 ? d * 0.5 : 1.0;
    for (int i = 0; i < 32; i++) g = 0.5 * (g + d / g);
    return (float)g;
}
float ceilf(float x) {
    if (x != x || x >= 8388608.0f || x <= -8388608.0f) return x;
    int i = (int)x;
    return x > (float)i ? (float)(i + 1) : (float)i;
}
float floorf(float x) {
    if (x != x || x >= 8388608.0f || x <= -8388608.0f) return x;
    int i = (int)x;
    return x < (float)i ? (float)(i - 1) : (float)i;
}
float fmaxf(float a, float b) {
    if (a != a) return b;
    if (b != b) return a;
    return a > b ? a : b;
}
float fminf(float a, float b) {
    if (a != a) return b;
    if (b != b) return a;
    return a < b ? a : b;
}
float expf(float x) {
    if (x != x) return x;
    if (x > 88.722839f) return 1.0f / 0.0f;
    if (x < -103.97208f) return 0.0f;
    const double LN2 = 0.69314718055994530942;
    const double INV_LN2 = 1.44269504088896340736;
    double xd = (double)x;
    int k = (int)(xd * INV_LN2 + (xd >= 0.0 ? 0.5 : -0.5));
    double r = xd - (double)k * LN2;
    double term = 1.0;
    double sum = 1.0;
    for (int i = 1; i <= 14; i++) {
        term *= r / (double)i;
        sum += term;
    }
    if (k >= 0) {
        double p = 1.0;
        double base = 2.0;
        int e = k;
        while (e > 0) {
            if (e & 1) p *= base;
            base *= base;
            e >>= 1;
        }
        return (float)(sum * p);
    } else {
        double p = 1.0;
        double base = 2.0;
        int e = -k;
        while (e > 0) {
            if (e & 1) p *= base;
            base *= base;
            e >>= 1;
        }
        return (float)(sum / p);
    }
}
float logf(float x) {
    if (x != x) return x;
    if (x < 0.0f) return 0.0f / 0.0f;
    if (x == 0.0f) return -1.0f / 0.0f;
    if (x == 1.0f / 0.0f) return x;
    const double LN2 = 0.69314718055994530942;
    const double SQRT2 = 1.41421356237309504880;
    double m = (double)x;
    int k = 0;
    while (m >= SQRT2) {
        m *= 0.5;
        k++;
    }
    while (m < 1.0 / SQRT2) {
        m *= 2.0;
        k--;
    }
    double y = (m - 1.0) / (m + 1.0);
    double y2 = y * y;
    double term = y;
    double sum = y;
    for (int i = 3; i <= 19; i += 2) {
        term *= y2;
        sum += term / (double)i;
    }
    return (float)((double)k * LN2 + 2.0 * sum);
}
float cbrtf(float x) {
    if (x != x || x == 0.0f || x == 1.0f / 0.0f || x == -1.0f / 0.0f) return x;
    int neg = x < 0.0f;
    double ax = neg ? -(double)x : (double)x;
    union { float f; u32 u; } uval;
    uval.f = (float)ax;
    uval.u = uval.u / 3u + 0x2a5137a0u;
    double g = (double)uval.f;
    if (g <= 0.0) g = 1.0;
    for (int i = 0; i < 8; i++) {
        g = (2.0 * g + ax / (g * g)) / 3.0;
    }
    return (float)(neg ? -g : g);
}
float powf(float x, float y) {
    if (y == 0.0f) return 1.0f;
    if (x == 1.0f) return 1.0f;
    if (x != x || y != y) return 0.0f / 0.0f;
    if (x == 0.0f) return y > 0.0f ? 0.0f : (1.0f / 0.0f);
    if (y == floorf(y) && fabsf(y) <= 1073741824.0f) {
        isize e = (isize)y;
        int neg_exp = e < 0;
        usize ue = neg_exp ? (usize)(-e) : (usize)e;
        double base = (double)x;
        double res = 1.0;
        while (ue > 0) {
            if (ue & 1u) res *= base;
            base *= base;
            ue >>= 1;
        }
        return (float)(neg_exp ? (1.0 / res) : res);
    }
    if (x < 0.0f) return 0.0f / 0.0f;
    return expf(y * logf(x));
}
static float wasm_sinf(float x) {
    const double PI = 3.14159265358979323846;
    const double TWO_PI = 6.28318530717958647692;
    double xd = (double)x;
    i64 q = (i64)(xd / TWO_PI + (xd >= 0.0 ? 0.5 : -0.5));
    xd -= (double)q * TWO_PI;
    while (xd > PI) xd -= TWO_PI;
    while (xd < -PI) xd += TWO_PI;
    double x2 = xd * xd, term = xd, sum = xd;
    for (int i = 3; i <= 15; i += 2) {
        term *= -x2 / ((double)(i - 1) * (double)i);
        sum += term;
    }
    return (float)sum;
}
float sinf(float x) { return wasm_sinf(x); }
double sin(double x) { return (double)wasm_sinf((float)x); }
float cosf(float x) { return wasm_sinf(x + 1.57079633f); }
double cos(double x) { return (double)wasm_sinf((float)x + 1.57079633f); }
