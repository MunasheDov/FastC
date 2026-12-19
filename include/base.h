#ifndef FASTC_BASE_H
#define FASTC_BASE_H

/*
 * Freestanding, zero-libc base layer (Chris Wellons / nullprogram.com style).
 * Portable across Linux LP64 and Win32 LLP64 (never uses `long`).
 */

#ifndef NO_DEPENDABLE_C_TYPES
#define NO_DEPENDABLE_C_TYPES
#endif

#if defined(__MINGW32__) && !defined(__clang__)
#define FASTC_PRINTF(fmt_idx, arg_idx) __attribute__((format(gnu_printf, fmt_idx, arg_idx)))
#elif defined(__clang__) || defined(__GNUC__)
#define FASTC_PRINTF(fmt_idx, arg_idx) __attribute__((format(printf, fmt_idx, arg_idx)))
#else
#define FASTC_PRINTF(fmt_idx, arg_idx)
#endif

#if defined(__TINYC__)
#define FASTC_TRAP() (*(volatile u8 *)0 = 0)
#else
#define FASTC_TRAP() __builtin_trap()
#endif
#define FASTC_ASSERT(cond) do { if (!(cond)) FASTC_TRAP(); } while (0)

#include <stdarg.h>

typedef signed char        i8;
typedef signed short       i16;
typedef signed int         i32;
typedef signed long long   i64;
typedef unsigned char      u8;
typedef unsigned short     u16;
typedef unsigned int       u32;
typedef unsigned long long u64;
typedef float              f32;
typedef double             f64;
typedef i32                b32;
#if defined(__SIZEOF_POINTER__) && __SIZEOF_POINTER__ == 4
typedef i32                isize;
typedef u32                usize;
typedef u32                uptr;
#elif defined(__LP64__)
typedef signed long        isize;
typedef unsigned long      usize;
typedef unsigned long      uptr;
#else
typedef signed long long   isize;
typedef unsigned long long usize;
typedef unsigned long long uptr;
#endif

/* Dependable C / Unravel Marshal compatibility aliases */
typedef i8  int8;
typedef i16 int16;
typedef i32 int32;
typedef i64 int64;
typedef u8  uint8;
typedef u16 uint16;
typedef u32 uint32;
typedef u64 uint64;

#ifndef NULL
#define NULL ((void *)0)
#endif

#define internal      static
#define global        static
#define local_persist static

#define KB(n) (((u64)(n)) << 10)
#define MB(n) (((u64)(n)) << 20)
#define GB(n) (((u64)(n)) << 30)

#define countof(a)     ((isize)(sizeof(a) / sizeof(*(a))))
#define Min(a, b)      (((a) < (b)) ? (a) : (b))
#define Max(a, b)      (((a) > (b)) ? (a) : (b))
#define Clamp(a, x, b) (((x) < (a)) ? (a) : (((x) > (b)) ? (b) : (x)))
internal inline f32 clamp_f32(f32 lo, f32 x, f32 hi) {
    if (!(x >= lo)) return lo;
    if (x > hi) return hi;
    return x;
}
#define ArrayCount(a)  (sizeof(a) / sizeof((a)[0]))
#define AlignPow2(x, b) (((x) + (b) - 1) & (~((b) - 1)))

/* Intrusive linked-list helpers */
#define SLLQueuePush_NZ(f, l, n, next, z) \
    (((f) == (z)) ? ((f) = (l) = (n), (n)->next = (z)) : ((l)->next = (n), (l) = (n), (n)->next = (z)))
#define SLLQueuePush(f, l, n) SLLQueuePush_NZ(f, l, n, next, NULL)
#define SLLStackPush_N(f, n, next) ((n)->next = (f), (f) = (n))
#define SLLStackPush(f, n) SLLStackPush_N(f, n, next)

#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__)
typedef u64 __attribute__((__may_alias__)) base_u64_alias;
#endif

/* Freestanding memory helpers */
internal inline void base_mem_zero(void *ptr, u64 size) {
#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__) && !defined(__wasm__)
    if (size > 0) __builtin_memset(ptr, 0, (usize)size);
#else
    u8 *p = (u8 *)ptr;
    u64 i = 0;
#if defined(__TINYC__)
    if (size >= 8u && (((uptr)p) & 7u) == 0u) {
        u64 *w = (u64 *)ptr;
        u64 n = size >> 3;
        for (u64 k = 0; k < n; k++) w[k] = 0;
        i = n << 3;
    }
#elif defined(__GNUC__) || defined(__clang__)
    if (size >= 8u && (((uptr)p) & 7u) == 0u) {
        base_u64_alias *w = (base_u64_alias *)ptr;
        u64 n = size >> 3;
        for (u64 k = 0; k < n; k++) w[k] = 0;
        i = n << 3;
    }
#endif
    for (; i < size; i++) p[i] = 0;
#endif
}

internal inline void base_mem_copy(void *dst, const void *src, u64 size) {
#if (defined(__GNUC__) || defined(__clang__)) && !defined(__TINYC__) && !defined(__wasm__)
    if (size > 0) __builtin_memcpy(dst, src, (usize)size);
#else
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    u64 i = 0;
#if defined(__TINYC__)
    if (size >= 8u && ((((uptr)d) | ((uptr)s)) & 7u) == 0u) {
        u64 *dw = (u64 *)dst;
        const u64 *sw = (const u64 *)src;
        u64 n = size >> 3;
        for (u64 k = 0; k < n; k++) dw[k] = sw[k];
        i = n << 3;
    }
#elif defined(__GNUC__) || defined(__clang__)
    if (size >= 8u && ((((uptr)d) | ((uptr)s)) & 7u) == 0u) {
        base_u64_alias *dw = (base_u64_alias *)dst;
        const base_u64_alias *sw = (const base_u64_alias *)src;
        u64 n = size >> 3;
        for (u64 k = 0; k < n; k++) dw[k] = sw[k];
        i = n << 3;
    }
#endif
    for (; i < size; i++) d[i] = s[i];
#endif
}

internal inline void base_mem_move(void *dst, const void *src, u64 size) {
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    if (d < s) {
        for (u64 i = 0; i < size; i++) d[i] = s[i];
    } else if (d > s) {
        for (u64 i = size; i > 0; i--) d[i - 1] = s[i - 1];
    }
}

internal inline b32 base_mem_match(const void *a, const void *b, u64 size) {
    const u8 *pa = (const u8 *)a;
    const u8 *pb = (const u8 *)b;
    for (u64 i = 0; i < size; i++) {
        if (pa[i] != pb[i]) return 0;
    }
    return 1;
}

#define MemoryZero(p, z)      base_mem_zero((p), (z))
#define MemoryZeroStruct(p)   base_mem_zero((p), sizeof(*(p)))
#define MemoryCopy(d, s, z)   base_mem_copy((d), (s), (z))
#define MemoryMove(d, s, z)   base_mem_move((d), (s), (z))
#define MemoryMatch(a, b, z)  base_mem_match((a), (b), (z))

/* Freestanding math helpers */
internal inline f32 f32_abs(f32 x) { return x < 0.0f ? -x : x; }
internal inline f64 f64_abs(f64 x) { return x < 0.0 ? -x : x; }

internal inline f32 f32_floor(f32 x) {
    i64 i = (i64)x;
    return (x < (f32)i) ? (f32)(i - 1) : (f32)i;
}

internal inline f32 f32_ceil(f32 x) {
    i64 i = (i64)x;
    return (x > (f32)i) ? (f32)(i + 1) : (f32)i;
}

/* ============================ Hashing & MSI Table (Wellons) ============================ */
internal inline u64 hash64_bytes(const void *data, isize len) {
    u64 h = 0x100ULL;
    const u8 *p = (const u8 *)data;
    for (isize i = 0; i < len; i++) {
        h ^= p[i];
        h *= 1111111111111111111ULL;
    }
    return h ^ (h >> 32);
}

internal inline u64 hash64_u64(u64 x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

#define FNV1A_64_OFFSET 14695981039346656037ULL
#define FNV1A_64_PRIME  1099511628211ULL

internal inline u64 fnv1a_bytes(u64 seed, const void *data, usize len) {
    u64 h = seed;
    const u8 *p = (const u8 *)data;
    for (usize i = 0; i < len; i++) {
        h ^= (u64)p[i];
        h *= FNV1A_64_PRIME;
    }
    return h;
}

internal inline u64 fnv1a_cstr(u64 seed, const char *s) {
    u64 h = seed;
    if (!s) return h;
    for (const u8 *p = (const u8 *)s; *p; p++) {
        h ^= (u64)*p;
        h *= FNV1A_64_PRIME;
    }
    return h;
}

/* Masked-Step-Index (MSI) hash table probe step (nullprogram.com).
 * Capacity is (1 << exp); loop with:
 *   for (i32 i = (i32)hash;;) { i = msi_next(hash, exp, i); ... } */
internal inline i32 msi_next(u64 hash, i32 exp, i32 idx) {
    u32 mask = ((u32)1 << exp) - 1u;
    u32 step = (u32)(hash >> (64 - exp)) | 1u;
    return (i32)(((u32)idx + step) & mask);
}

/* ============================ Arena (Wellons) ============================ */
typedef struct Arena Arena;
struct Arena {
    u8  *base;
    u64  cap;
    u64  pos;
};

typedef struct Temp Temp;
struct Temp {
    Arena *arena;
    u64    pos;
};

internal inline Arena arena_from_buffer(void *buf, u64 cap) {
    Arena a;
    a.base = (u8 *)buf;
    a.cap  = cap;
    a.pos  = 0;
    return a;
}

internal inline void arena_clear(Arena *a) {
    if (a) a->pos = 0;
}

internal inline void *arena_push(Arena *a, u64 size, u64 align, b32 zero) {
    if (!a || !a->base) return NULL;
    u64 aligned = AlignPow2(a->pos, align);
    if (aligned > a->cap || size > a->cap - aligned) return NULL;
    void *ptr = a->base + aligned;
    a->pos = aligned + size;
    if (zero) MemoryZero(ptr, size);
    return ptr;
}

internal inline void *arena_alloc(Arena *a, isize size, isize align, isize count) {
    if (!a || !a->base || size <= 0 || count <= 0 || align <= 0) return NULL;
    u64 aligned = AlignPow2(a->pos, (u64)align);
    if (aligned > a->cap) return NULL;
    u64 avail = a->cap - aligned;
    if ((u64)count > avail / (u64)size) return NULL;
    u64 bytes = (u64)count * (u64)size;
    void *ptr = a->base + aligned;
    a->pos = aligned + bytes;
    MemoryZero(ptr, bytes);
    return ptr;
}

internal inline Temp temp_begin(Arena *a) {
    Temp t;
    t.arena = a;
    t.pos   = a ? a->pos : 0;
    return t;
}

internal inline void temp_end(Temp t) {
    if (t.arena) t.arena->pos = t.pos;
}

#define arena_new(a, T, n)          ((T *)arena_alloc((a), (isize)sizeof(T), 8, (isize)(n)))
#define push_array_no_zero(a, T, c) ((T *)arena_push((a), sizeof(T) * (u64)(c), 8, 0))
#define push_array(a, T, c)         ((T *)arena_push((a), sizeof(T) * (u64)(c), 8, 1))
#define push_struct(a, T)           push_array((a), T, 1)

/* ============================ Counted Strings: s8 (Wellons) ============================ */
typedef struct {
    u8   *data;
    isize len;
} s8;

typedef struct {
    s8  head;
    s8  tail;
    b32 ok;
} s8_cut_result;

#define s8(lit) ((s8){ (u8 *)(lit), (isize)(sizeof(lit) - 1) })
#define s8_lit(lit) s8(lit)

internal inline isize cstr_len(const char *c) {
    if (!c) return 0;
    const char *p = c;
    while (*p) p++;
    return (isize)(p - c);
}

internal inline usize cstr_nlen(const char *c, usize max_len) {
    if (!c) return 0;
    usize n = 0;
    while (n < max_len && c[n]) n++;
    return n;
}

internal inline s8 s8_from_parts(const void *data, isize len) {
    s8 r;
    r.data = (u8 *)data;
    r.len  = len > 0 ? len : 0;
    return r;
}

internal inline s8 s8_from_cstr(const char *c) {
    return s8_from_parts(c, cstr_len(c));
}

internal inline s8 s8_slice(s8 s, isize start, isize end) {
    if (start < 0) start = 0;
    if (end > s.len) end = s.len;
    if (start >= end) return s8_from_parts(s.data, 0);
    return s8_from_parts(s.data + start, end - start);
}

internal inline b32 s8_eq(s8 a, s8 b) {
    if (a.len != b.len) return 0;
    if (a.len == 0) return 1;
    return base_mem_match(a.data, b.data, (u64)a.len);
}

internal inline i32 s8_cmp(s8 a, s8 b) {
    isize n = a.len < b.len ? a.len : b.len;
    for (isize i = 0; i < n; i++) {
        if (a.data[i] != b.data[i]) return (i32)a.data[i] - (i32)b.data[i];
    }
    return a.len < b.len ? -1 : (a.len > b.len ? 1 : 0);
}

internal inline u8 ascii_lower(u8 c) {
    return (c >= 'A' && c <= 'Z') ? (u8)(c + ('a' - 'A')) : c;
}

internal inline u8 ascii_upper(u8 c) {
    return (c >= 'a' && c <= 'z') ? (u8)(c - ('a' - 'A')) : c;
}

internal inline b32 ascii_is_digit(u8 c) {
    return c >= '0' && c <= '9';
}

internal inline b32 ascii_is_alpha(u8 c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

internal inline b32 ascii_is_alnum(u8 c) {
    return ascii_is_alpha(c) || ascii_is_digit(c);
}

internal inline b32 ascii_is_space(u8 c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

internal inline b32 ascii_is_xdigit(u8 c) {
    return ascii_is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

internal inline b32 s8_eq_nocase(s8 a, s8 b) {
    if (a.len != b.len) return 0;
    for (isize i = 0; i < a.len; i++) {
        if (ascii_lower(a.data[i]) != ascii_lower(b.data[i])) return 0;
    }
    return 1;
}

internal inline b32 s8_starts_with(s8 s, s8 prefix) {
    if (prefix.len > s.len) return 0;
    return s8_eq(s8_from_parts(s.data, prefix.len), prefix);
}

internal inline b32 s8_starts_with_nocase(s8 s, s8 prefix) {
    if (prefix.len > s.len) return 0;
    return s8_eq_nocase(s8_from_parts(s.data, prefix.len), prefix);
}

internal inline b32 s8_ends_with(s8 s, s8 suffix) {
    if (suffix.len > s.len) return 0;
    return s8_eq(s8_from_parts(s.data + (s.len - suffix.len), suffix.len), suffix);
}

internal inline isize s8_find(s8 hay, s8 needle) {
    if (needle.len <= 0) return 0;
    if (needle.len > hay.len) return -1;
    u8 first = needle.data[0];
    isize limit = hay.len - needle.len;
    for (isize i = 0; i <= limit; i++) {
        if (hay.data[i] != first) continue;
        isize j = 1;
        while (j < needle.len && hay.data[i + j] == needle.data[j]) j++;
        if (j == needle.len) return i;
    }
    return -1;
}

internal inline isize s8_find_nocase(s8 hay, s8 needle) {
    if (needle.len <= 0) return 0;
    if (needle.len > hay.len) return -1;
    u8 first = ascii_lower(needle.data[0]);
    isize limit = hay.len - needle.len;
    for (isize i = 0; i <= limit; i++) {
        if (ascii_lower(hay.data[i]) != first) continue;
        isize j = 1;
        while (j < needle.len && ascii_lower(hay.data[i + j]) == ascii_lower(needle.data[j])) j++;
        if (j == needle.len) return i;
    }
    return -1;
}

internal inline const void *mem_find_byte(const void *ptr, u8 byte, usize len) {
    const u8 *p = (const u8 *)ptr;
    for (usize i = 0; i < len; i++) {
        if (p[i] == byte) return p + i;
    }
    return NULL;
}

internal inline b32 cstr_eq(const char *a, const char *b) {
    return s8_eq(s8_from_cstr(a), s8_from_cstr(b));
}

internal inline b32 cstr_eq_nocase(const char *a, const char *b) {
    return s8_eq_nocase(s8_from_cstr(a), s8_from_cstr(b));
}

internal inline i32 cstr_cmp(const char *a, const char *b) {
    return s8_cmp(s8_from_cstr(a), s8_from_cstr(b));
}

internal inline b32 cstr_starts_with(const char *s, const char *prefix) {
    if (!s || !prefix) return 0;
    while (*prefix) {
        if (*s != *prefix) return 0;
        s++;
        prefix++;
    }
    return 1;
}

internal inline const char *cstr_find_char(const char *s, char ch) {
    if (!s) return NULL;
    for (const char *p = s; *p; p++) {
        if (*p == ch) return p;
    }
    return ch == '\0' ? s + cstr_len(s) : NULL;
}

internal inline const char *cstr_find_last_char(const char *s, char ch) {
    if (!s) return NULL;
    const char *found = NULL;
    for (const char *p = s; *p; p++) {
        if (*p == ch) found = p;
    }
    return found;
}

internal inline const char *cstr_find(const char *hay, const char *needle) {
    if (!hay || !needle) return NULL;
    isize idx = s8_find(s8_from_cstr(hay), s8_from_cstr(needle));
    return idx >= 0 ? hay + idx : NULL;
}

internal inline i64 cstr_parse_i64_prefix(const char *s, const char **out_end) {
    if (!s) {
        if (out_end) *out_end = NULL;
        return 0;
    }
    const char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    b32 neg = 0;
    if (*p == '-') {
        neg = 1;
        p++;
    } else if (*p == '+') {
        p++;
    }
    u64 limit = neg ? 9223372036854775808ULL : 9223372036854775807ULL;
    u64 acc = 0;
    b32 overflow = 0;
    const char *digits_start = p;
    while (*p >= '0' && *p <= '9') {
        u64 digit = (u64)(*p - '0');
        if (!overflow) {
            if (acc > (limit - digit) / 10ULL) {
                acc = limit;
                overflow = 1;
            } else {
                acc = acc * 10ULL + digit;
            }
        }
        p++;
    }
    if (out_end) *out_end = (p == digits_start) ? s : p;
    if (neg) return (acc == 0) ? 0 : (-(i64)(acc - 1ULL) - 1);
    return (i64)acc;
}

internal inline f64 cstr_parse_f64_prefix(const char *s, const char **out_end) {
    if (!s) {
        if (out_end) *out_end = NULL;
        return 0.0;
    }
    const char *p = s;
    while (ascii_is_space((u8)*p)) p++;
    b32 neg = 0;
    if (*p == '-') {
        neg = 1;
        p++;
    } else if (*p == '+') {
        p++;
    }
    b32 any = 0;
    f64 val = 0.0;
    while (ascii_is_digit((u8)*p)) {
        val = val * 10.0 + (f64)(*p - '0');
        any = 1;
        p++;
    }
    if (*p == '.') {
        p++;
        f64 frac = 0.1;
        while (ascii_is_digit((u8)*p)) {
            val += (f64)(*p - '0') * frac;
            frac *= 0.1;
            any = 1;
            p++;
        }
    }
    if (any && (*p == 'e' || *p == 'E')) {
        const char *exp_p = p + 1;
        b32 exp_neg = 0;
        if (*exp_p == '-') {
            exp_neg = 1;
            exp_p++;
        } else if (*exp_p == '+') {
            exp_p++;
        }
        if (ascii_is_digit((u8)*exp_p)) {
            i32 exp_val = 0;
            while (ascii_is_digit((u8)*exp_p)) {
                if (exp_val < 308) exp_val = exp_val * 10 + (*exp_p - '0');
                exp_p++;
            }
            f64 pow10 = 1.0;
            f64 base10 = 10.0;
            i32 e = exp_val;
            while (e > 0) {
                if (e & 1) pow10 *= base10;
                base10 *= base10;
                e >>= 1;
            }
            val = exp_neg ? (val / pow10) : (val * pow10);
            p = exp_p;
        }
    }
    if (!any) {
        if (out_end) *out_end = s;
        return 0.0;
    }
    if (out_end) *out_end = p;
    return neg ? -val : val;
}

internal inline s8 s8_next_word(s8 *rest) {
    if (!rest) return s8_from_parts(NULL, 0);
    isize i = 0;
    while (i < rest->len && ascii_is_space(rest->data[i])) i++;
    isize start = i;
    while (i < rest->len && !ascii_is_space(rest->data[i])) i++;
    s8 word = s8_slice(*rest, start, i);
    *rest = s8_slice(*rest, i, rest->len);
    return word;
}

internal inline u64 cstr_parse_u64_prefix(const char *s, i32 base, const char **out_end) {
    if (!s) {
        if (out_end) *out_end = NULL;
        return 0;
    }
    const char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (base == 0) {
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
            base = 16;
            p += 2;
        } else {
            base = 10;
        }
    } else if (base == 16 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
    }
    u64 acc = 0;
    const char *digits_start = p;
    while (*p) {
        i32 d = -1;
        if (*p >= '0' && *p <= '9') d = *p - '0';
        else if (*p >= 'a' && *p <= 'f') d = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'F') d = *p - 'A' + 10;
        if (d < 0 || d >= base) break;
        acc = acc * (u64)base + (u64)d;
        p++;
    }
    if (out_end) *out_end = (p == digits_start) ? s : p;
    return acc;
}

internal inline usize s8_copy_z(s8 s, char *dst, usize cap) {
    if (!dst || cap == 0) return 0;
    usize n = (usize)(s.len > 0 ? s.len : 0);
    if (n >= cap) n = cap - 1;
    if (n > 0) MemoryCopy(dst, s.data, n);
    dst[n] = '\0';
    return n;
}

internal inline usize s8_copy_lower_z(s8 s, char *dst, usize cap) {
    if (!dst || cap == 0) return 0;
    usize n = (usize)(s.len > 0 ? s.len : 0);
    if (n >= cap) n = cap - 1;
    for (usize i = 0; i < n; i++) {
        dst[i] = (char)ascii_lower(s.data[i]);
    }
    dst[n] = '\0';
    return n;
}

internal inline s8_cut_result s8_cut(s8 s, u8 sep) {
    s8_cut_result r;
    for (isize i = 0; i < s.len; i++) {
        if (s.data[i] == sep) {
            r.head = s8_from_parts(s.data, i);
            r.tail = s8_from_parts(s.data + i + 1, s.len - i - 1);
            r.ok = 1;
            return r;
        }
    }
    r.head = s;
    r.tail = s8_from_parts(s.data + s.len, 0);
    r.ok = 0;
    return r;
}

internal inline s8_cut_result s8_cut_last(s8 s, u8 sep) {
    s8_cut_result r;
    for (isize i = s.len - 1; i >= 0; i--) {
        if (s.data[i] == sep) {
            r.head = s8_from_parts(s.data, i);
            r.tail = s8_from_parts(s.data + i + 1, s.len - i - 1);
            r.ok = 1;
            return r;
        }
    }
    r.head = s;
    r.tail = s8_from_parts(s.data + s.len, 0);
    r.ok = 0;
    return r;
}

internal inline s8 s8_trim(s8 s) {
    isize beg = 0;
    isize end = s.len;
    while (beg < end && (s.data[beg] == ' ' || s.data[beg] == '\t' ||
                         s.data[beg] == '\r' || s.data[beg] == '\n')) {
        beg++;
    }
    while (end > beg && (s.data[end - 1] == ' ' || s.data[end - 1] == '\t' ||
                         s.data[end - 1] == '\r' || s.data[end - 1] == '\n')) {
        end--;
    }
    return s8_slice(s, beg, end);
}

internal inline u64 s8_hash(s8 s) {
    return hash64_bytes(s.data, s.len);
}

internal inline u64 fnv1a_s8(u64 seed, s8 s) {
    return fnv1a_bytes(seed, s.data, (usize)(s.len > 0 ? s.len : 0));
}

internal inline s8 s8_clone(Arena *a, s8 s) {
    u8 *mem = push_array_no_zero(a, u8, (u64)s.len + 1);
    if (!mem) return s8_from_parts(NULL, 0);
    if (s.len > 0) MemoryCopy(mem, s.data, (u64)s.len);
    mem[s.len] = 0;
    return s8_from_parts(mem, s.len);
}

internal inline b32 s8_parse_i64(s8 s, i64 *out) {
    s = s8_trim(s);
    if (s.len == 0) return 0;
    isize i = 0;
    b32 neg = 0;
    if (s.data[i] == '-') {
        neg = 1;
        i++;
    } else if (s.data[i] == '+') {
        i++;
    }
    if (i >= s.len) return 0;
    u64 limit = neg ? 9223372036854775808ULL : 9223372036854775807ULL;
    u64 acc = 0;
    for (; i < s.len; i++) {
        u8 ch = s.data[i];
        if (ch < '0' || ch > '9') return 0;
        u64 digit = (u64)(ch - '0');
        if (acc > (limit - digit) / 10ULL) return 0;
        acc = acc * 10ULL + digit;
    }
    if (out) {
        if (neg) *out = (acc == 0) ? 0 : (-(i64)(acc - 1ULL) - 1);
        else *out = (i64)acc;
    }
    return 1;
}

internal inline b32 s8_parse_hex64(s8 s, u64 *out) {
    s = s8_trim(s);
    if (s.len <= 0 || s.len > 16) return 0;
    u64 acc = 0;
    for (isize i = 0; i < s.len; i++) {
        u8 ch = s.data[i];
        u64 nib = 0;
        if (ch >= '0' && ch <= '9') nib = (u64)(ch - '0');
        else if (ch >= 'a' && ch <= 'f') nib = (u64)(ch - 'a' + 10);
        else if (ch >= 'A' && ch <= 'F') nib = (u64)(ch - 'A' + 10);
        else return 0;
        acc = (acc << 4) | nib;
    }
    if (out) *out = acc;
    return 1;
}

internal inline b32 s8_parse_f64(s8 s, f64 *out) {
    s = s8_trim(s);
    if (s.len == 0) return 0;
    isize i = 0;
    b32 neg = 0;
    if (s.data[i] == '-') {
        neg = 1;
        i++;
    } else if (s.data[i] == '+') {
        i++;
    }
    b32 any_digit = 0;
    f64 val = 0.0;
    while (i < s.len && s.data[i] >= '0' && s.data[i] <= '9') {
        val = val * 10.0 + (f64)(s.data[i] - '0');
        any_digit = 1;
        i++;
    }
    if (i < s.len && s.data[i] == '.') {
        i++;
        f64 scale = 0.1;
        while (i < s.len && s.data[i] >= '0' && s.data[i] <= '9') {
            val += (f64)(s.data[i] - '0') * scale;
            scale *= 0.1;
            any_digit = 1;
            i++;
        }
    }
    if (!any_digit || i != s.len) return 0;
    if (out) *out = neg ? -val : val;
    return 1;
}

/* Legacy String8 compatibility wrapper over s8 */
typedef struct String8 String8;
struct String8 {
    u8  *str;
    u64  size;
};

typedef struct String8Node String8Node;
struct String8Node {
    String8Node *next;
    String8      string;
};

typedef struct String8List String8List;
struct String8List {
    String8Node *first;
    String8Node *last;
    u64          node_count;
    u64          total_size;
};

internal inline u64 cstring8_length(const char *c) {
    return (u64)cstr_len(c);
}

internal inline String8 str8(u8 *str, u64 size) {
    String8 s;
    s.str  = str;
    s.size = size;
    return s;
}

#define str8_lit(s) str8((u8 *)(s), sizeof(s) - 1)

internal inline String8 str8_cstring(const char *c) {
    return str8((u8 *)c, cstring8_length(c));
}

internal inline b32 str8_match(String8 a, String8 b) {
    if (a.size != b.size) return 0;
    return MemoryMatch(a.str, b.str, a.size);
}

internal inline b32 cstr_match(const char *a, const char *b) {
    return str8_match(str8_cstring(a), str8_cstring(b));
}

internal inline void str8_list_push(Arena *arena, String8List *list, String8 s) {
    String8Node *node = push_struct(arena, String8Node);
    if (!node) return;
    node->string = s;
    SLLQueuePush(list->first, list->last, node);
    list->node_count++;
    list->total_size += s.size;
}

internal inline String8 str8_list_join(Arena *arena, String8List *list, String8 sep) {
    if (list->node_count == 0) {
        u8 *z = push_array(arena, u8, 1);
        return str8(z, 0);
    }
    u64 total = list->total_size + sep.size * (list->node_count - 1);
    u8 *buf = push_array_no_zero(arena, u8, total + 1);
    if (!buf) return str8(NULL, 0);
    u64 off = 0;
    for (String8Node *n = list->first; n != NULL; n = n->next) {
        MemoryCopy(buf + off, n->string.str, n->string.size);
        off += n->string.size;
        if (n->next && sep.size > 0) {
            MemoryCopy(buf + off, sep.str, sep.size);
            off += sep.size;
        }
    }
    buf[off] = 0;
    return str8(buf, off);
}

/* ====================== Print-Is-Append StrBuf (Wellons) ====================== */
typedef struct StrBuf StrBuf;
struct StrBuf {
    u8  *buf;
    u64  cap;
    u64  len;
};

internal inline StrBuf sb_from_buf(char *buf, u64 cap) {
    StrBuf sb;
    sb.buf = (u8 *)buf;
    sb.cap = cap;
    sb.len = 0;
    if (cap > 0) sb.buf[0] = 0;
    return sb;
}

internal inline StrBuf sb_from_arena(Arena *a, u64 cap) {
    u8 *mem = push_array_no_zero(a, u8, cap);
    return sb_from_buf((char *)mem, mem ? cap : 0);
}

internal inline void sb_char(StrBuf *sb, char c) {
    if (sb->len + 1 < sb->cap) {
        sb->buf[sb->len++] = (u8)c;
        sb->buf[sb->len]   = 0;
    }
}

internal inline void sb_s8(StrBuf *sb, s8 s) {
    if (!s.data || s.len <= 0 || sb->cap == 0) return;
    u64 avail = (sb->len + 1 < sb->cap) ? (sb->cap - 1 - sb->len) : 0;
    u64 n = Min((u64)s.len, avail);
    MemoryCopy(sb->buf + sb->len, s.data, n);
    sb->len += n;
    sb->buf[sb->len] = 0;
}

internal inline void sb_str8(StrBuf *sb, String8 s) {
    sb_s8(sb, s8_from_parts(s.str, (isize)s.size));
}

internal inline void sb_cstr(StrBuf *sb, const char *c) {
    sb_s8(sb, s8_from_cstr(c));
}

internal inline void sb_u64_pad(StrBuf *sb, u64 v, i32 min_digits, char pad_char) {
    char tmp[32];
    i32 n = 0;
    if (v == 0) {
        tmp[n++] = '0';
    } else {
        while (v > 0 && n < 31) {
            tmp[n++] = (char)('0' + (v % 10));
            v /= 10;
        }
    }
    while (n < min_digits && n < 31) tmp[n++] = pad_char;
    while (n > 0) sb_char(sb, tmp[--n]);
}

internal inline void sb_u64(StrBuf *sb, u64 v) {
    sb_u64_pad(sb, v, 1, '0');
}

internal inline void sb_hex64(StrBuf *sb, u64 v) {
    static const char hex[] = "0123456789abcdef";
    for (i32 shift = 60; shift >= 0; shift -= 4) {
        sb_char(sb, hex[(v >> shift) & 0xfu]);
    }
}

internal inline void sb_s64(StrBuf *sb, i64 v) {
    if (v < 0) {
        sb_char(sb, '-');
        sb_u64(sb, (u64)(-(v + 1)) + 1);
    } else {
        sb_u64(sb, (u64)v);
    }
}

internal inline void sb_f64(StrBuf *sb, f64 v, i32 decimals) {
    if (decimals < 0) decimals = 0;
    if (decimals > 9) decimals = 9;
    if (v != v) {
        sb_cstr(sb, "nan");
        return;
    }
    if (v < 0.0) {
        sb_char(sb, '-');
        v = -v;
    }
    if (v > 1e15) {
        sb_cstr(sb, "inf");
        return;
    }
    u64 mult = 1;
    for (i32 i = 0; i < decimals; i++) mult *= 10ULL;
    u64 whole  = (u64)v;
    f64 frac_f = v - (f64)whole;
    u64 frac   = (u64)(frac_f * (f64)mult + 0.5);
    if (frac >= mult) {
        frac -= mult;
        whole += 1ULL;
    }
    sb_u64(sb, whole);
    if (decimals > 0) {
        sb_char(sb, '.');
        sb_u64_pad(sb, frac, decimals, '0');
    }
}

internal inline s8 sb_s8_view(StrBuf *sb) {
    return s8_from_parts(sb->buf, (isize)sb->len);
}

internal inline String8 sb_str(StrBuf *sb) {
    return str8(sb->buf, sb->len);
}

internal inline const char *sb_cstr_out(StrBuf *sb) {
    return sb->buf ? (const char *)sb->buf : "";
}

/* Freestanding Wellons printf-compatible formatter into StrBuf (zero libc).
 * Supports flags (-, 0, +), width (digits or *), precision (.N or .*),
 * lengths (l, ll, z), and specifiers (%s, %c, %d, %i, %u, %x, %X, %p, %f, %g, %%).
 * Returns total bytes that would be produced (like snprintf) while safely clamping writes. */
internal inline usize sb_vfmt(StrBuf *sb, const char *fmt, va_list ap) FASTC_PRINTF(2, 0);
internal inline usize sb_vfmt(StrBuf *sb, const char *fmt, va_list ap) {
    usize total = 0;
    if (!fmt) return 0;
    const char *p = fmt;
    while (*p) {
        if (*p != '%') {
            if (sb) sb_char(sb, *p);
            total++;
            p++;
            continue;
        }
        p++;
        if (*p == '%') {
            if (sb) sb_char(sb, '%');
            total++;
            p++;
            continue;
        }
        b32 flag_left = 0;
        b32 flag_zero = 0;
        b32 flag_plus = 0;
        for (;;) {
            if (*p == '-') {
                flag_left = 1;
                p++;
            } else if (*p == '0') {
                flag_zero = 1;
                p++;
            } else if (*p == '+') {
                flag_plus = 1;
                p++;
            } else {
                break;
            }
        }
        i32 width = 0;
        if (*p == '*') {
            width = va_arg(ap, i32);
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
        i32 prec = -1;
        if (*p == '.') {
            p++;
            if (*p == '*') {
                prec = va_arg(ap, i32);
                if (prec < 0) prec = -1;
                p++;
            } else {
                prec = 0;
                while (*p >= '0' && *p <= '9') {
                    prec = prec * 10 + (*p - '0');
                    p++;
                }
            }
        }
        i32 len_mod = 0; /* 0=int, 1=l, 2=ll, 3=z */
        if (*p == 'l') {
            p++;
            len_mod = 1;
            if (*p == 'l') {
                p++;
                len_mod = 2;
            }
        } else if (*p == 'z') {
            p++;
            len_mod = 3;
        }
        char spec = *p;
        if (!spec) break;
        p++;

        if (spec == 's') {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            usize slen = 0;
            if (prec >= 0) {
                while (slen < (usize)prec && s[slen]) slen++;
            } else {
                slen = (usize)cstr_len(s);
            }
            i32 pad = width > (i32)slen ? width - (i32)slen : 0;
            if (!flag_left) {
                for (i32 i = 0; i < pad; i++) {
                    if (sb) sb_char(sb, ' ');
                    total++;
                }
            }
            if (sb && slen > 0) sb_s8(sb, s8_from_parts(s, (isize)slen));
            total += slen;
            if (flag_left) {
                for (i32 i = 0; i < pad; i++) {
                    if (sb) sb_char(sb, ' ');
                    total++;
                }
            }
        } else if (spec == 'c') {
            char ch = (char)va_arg(ap, i32);
            i32 pad = width > 1 ? width - 1 : 0;
            if (!flag_left) {
                for (i32 i = 0; i < pad; i++) {
                    if (sb) sb_char(sb, ' ');
                    total++;
                }
            }
            if (sb) sb_char(sb, ch);
            total++;
            if (flag_left) {
                for (i32 i = 0; i < pad; i++) {
                    if (sb) sb_char(sb, ' ');
                    total++;
                }
            }
        } else if (spec == 'd' || spec == 'i') {
            i64 val = 0;
            if (len_mod == 2) val = va_arg(ap, i64);
            else if (len_mod == 3) val = (i64)va_arg(ap, isize);
            else if (len_mod == 1) val = (i64)va_arg(ap, long);
            else val = (i64)va_arg(ap, i32);
            char sign = 0;
            u64 mag = 0;
            if (val < 0) {
                sign = '-';
                mag = (u64)(-(val + 1)) + 1ULL;
            } else {
                if (flag_plus) sign = '+';
                mag = (u64)val;
            }
            char digits[32];
            i32 nd = 0;
            if (mag == 0) {
                digits[nd++] = '0';
            } else {
                while (mag > 0 && nd < 31) {
                    digits[nd++] = (char)('0' + (mag % 10ULL));
                    mag /= 10ULL;
                }
            }
            i32 content = nd + (sign ? 1 : 0);
            i32 pad = width > content ? width - content : 0;
            if (!flag_left && !flag_zero) {
                for (i32 i = 0; i < pad; i++) {
                    if (sb) sb_char(sb, ' ');
                    total++;
                }
            }
            if (sign) {
                if (sb) sb_char(sb, sign);
                total++;
            }
            if (!flag_left && flag_zero) {
                for (i32 i = 0; i < pad; i++) {
                    if (sb) sb_char(sb, '0');
                    total++;
                }
            }
            for (i32 i = nd - 1; i >= 0; i--) {
                if (sb) sb_char(sb, digits[i]);
                total++;
            }
            if (flag_left) {
                for (i32 i = 0; i < pad; i++) {
                    if (sb) sb_char(sb, ' ');
                    total++;
                }
            }
        } else if (spec == 'u' || spec == 'x' || spec == 'X' || spec == 'p') {
            u64 val = 0;
            b32 is_ptr = (spec == 'p');
            if (is_ptr) {
                val = (u64)(uptr)va_arg(ap, void *);
            } else if (len_mod == 2) {
                val = va_arg(ap, u64);
            } else if (len_mod == 3) {
                val = (u64)va_arg(ap, usize);
            } else if (len_mod == 1) {
                val = (u64)va_arg(ap, unsigned long);
            } else {
                val = (u64)va_arg(ap, u32);
            }
            u64 base = (spec == 'u') ? 10ULL : 16ULL;
            const char *alpha = (spec == 'X') ? "0123456789ABCDEF" : "0123456789abcdef";
            char digits[32];
            i32 nd = 0;
            if (val == 0) {
                digits[nd++] = '0';
            } else {
                while (val > 0 && nd < 31) {
                    digits[nd++] = alpha[val % base];
                    val /= base;
                }
            }
            i32 prefix_len = is_ptr ? 2 : 0;
            i32 content = nd + prefix_len;
            i32 pad = width > content ? width - content : 0;
            if (!flag_left && !flag_zero) {
                for (i32 i = 0; i < pad; i++) {
                    if (sb) sb_char(sb, ' ');
                    total++;
                }
            }
            if (is_ptr) {
                if (sb) {
                    sb_char(sb, '0');
                    sb_char(sb, 'x');
                }
                total += 2;
            }
            if (!flag_left && flag_zero) {
                for (i32 i = 0; i < pad; i++) {
                    if (sb) sb_char(sb, '0');
                    total++;
                }
            }
            for (i32 i = nd - 1; i >= 0; i--) {
                if (sb) sb_char(sb, digits[i]);
                total++;
            }
            if (flag_left) {
                for (i32 i = 0; i < pad; i++) {
                    if (sb) sb_char(sb, ' ');
                    total++;
                }
            }
        } else if (spec == 'f' || spec == 'g') {
            f64 val = va_arg(ap, f64);
            i32 dec = prec >= 0 ? prec : (spec == 'g' ? 4 : 6);
            if (dec > 9) dec = 9;
            char fbuf[64];
            StrBuf fb = sb_from_buf(fbuf, sizeof(fbuf));
            if (val != val) {
                sb_cstr(&fb, "nan");
            } else {
                b32 neg = val < 0.0;
                if (neg) val = -val;
                if (val > 1e15) {
                    if (neg) sb_char(&fb, '-');
                    sb_cstr(&fb, "inf");
                } else {
                    if (neg) sb_char(&fb, '-');
                    else if (flag_plus) sb_char(&fb, '+');
                    u64 mult = 1;
                    for (i32 i = 0; i < dec; i++) mult *= 10ULL;
                    u64 whole = (u64)val;
                    f64 frac_f = val - (f64)whole;
                    u64 frac = (u64)(frac_f * (f64)mult + 0.5);
                    if (frac >= mult) {
                        frac -= mult;
                        whole += 1ULL;
                    }
                    sb_u64(&fb, whole);
                    if (dec > 0) {
                        sb_char(&fb, '.');
                        sb_u64_pad(&fb, frac, dec, '0');
                        if (spec == 'g') {
                            while (fb.len > 0 && fb.buf[fb.len - 1] == '0') fb.len--;
                            if (fb.len > 0 && fb.buf[fb.len - 1] == '.') fb.len--;
                            fb.buf[fb.len] = 0;
                        }
                    }
                }
            }
            i32 pad = width > (i32)fb.len ? width - (i32)fb.len : 0;
            char pchar = (!flag_left && flag_zero) ? '0' : ' ';
            if (!flag_left) {
                for (i32 i = 0; i < pad; i++) {
                    if (sb) sb_char(sb, pchar);
                    total++;
                }
            }
            if (sb && fb.len > 0) sb_s8(sb, sb_s8_view(&fb));
            total += (usize)fb.len;
            if (flag_left) {
                for (i32 i = 0; i < pad; i++) {
                    if (sb) sb_char(sb, ' ');
                    total++;
                }
            }
        } else {
            if (sb) {
                sb_char(sb, '%');
                sb_char(sb, spec);
            }
            total += 2;
        }
    }
    return total;
}

internal inline usize sb_fmt(StrBuf *sb, const char *fmt, ...) FASTC_PRINTF(2, 3);
internal inline usize sb_fmt(StrBuf *sb, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    usize n = sb_vfmt(sb, fmt, ap);
    va_end(ap);
    return n;
}

internal inline usize cstr_vfmt(char *dst, usize cap, const char *fmt, va_list ap) FASTC_PRINTF(3, 0);
internal inline usize cstr_vfmt(char *dst, usize cap, const char *fmt, va_list ap) {
    StrBuf sb = sb_from_buf(dst, (u64)cap);
    return sb_vfmt(cap > 0 ? &sb : NULL, fmt, ap);
}

internal inline usize cstr_fmt(char *dst, usize cap, const char *fmt, ...) FASTC_PRINTF(3, 4);
internal inline usize cstr_fmt(char *dst, usize cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    usize n = cstr_vfmt(dst, cap, fmt, ap);
    va_end(ap);
    return n;
}

/* Shared quantitative formatters (used across ManagerC views & plugins) */
internal inline void fmt_compact_count(u64 count, char *out, u64 cap) {
    StrBuf sb = sb_from_buf(out, cap);
    if (count >= 1000000ULL) {
        u64 m10 = (count + 50000ULL) / 100000ULL;
        sb_u64(&sb, m10 / 10ULL);
        sb_char(&sb, '.');
        sb_u64(&sb, m10 % 10ULL);
        sb_char(&sb, 'M');
    } else if (count >= 1000ULL) {
        u64 k10 = (count + 50ULL) / 100ULL;
        sb_u64(&sb, k10 / 10ULL);
        sb_char(&sb, '.');
        sb_u64(&sb, k10 % 10ULL);
        sb_char(&sb, 'k');
    } else {
        sb_u64(&sb, count);
    }
}

internal inline void fmt_bytes_iec(u64 bytes, char *out, u64 cap) {
    StrBuf sb = sb_from_buf(out, cap);
    if (bytes >= 1024ULL * 1024ULL) {
        u64 mb10 = (bytes * 10ULL) / (1024ULL * 1024ULL);
        sb_u64(&sb, mb10 / 10ULL);
        sb_char(&sb, '.');
        sb_u64(&sb, mb10 % 10ULL);
        sb_cstr(&sb, " MB");
    } else if (bytes >= 1024ULL) {
        u64 kb10 = (bytes * 10ULL) / 1024ULL;
        sb_u64(&sb, kb10 / 10ULL);
        sb_char(&sb, '.');
        sb_u64(&sb, kb10 % 10ULL);
        sb_cstr(&sb, " KB");
    } else {
        sb_u64(&sb, bytes);
        sb_cstr(&sb, " B");
    }
}

/* Howard Hinnant civil-from-days UTC date formatter (YYYY-MM-DD, libc-free). */
internal inline void fmt_utc_date(i64 unix_sec, char *out, u64 cap) {
    StrBuf sb = sb_from_buf(out, cap);
    if (unix_sec <= 0) {
        sb_cstr(&sb, "unknown");
        return;
    }
    i64 z = unix_sec / 86400 + 719468;
    i64 era = (z >= 0 ? z : z - 146096) / 146097;
    u64 doe = (u64)(z - era * 146097);
    u64 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    i64 y = (i64)yoe + era * 400;
    u64 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    u64 mp = (5 * doy + 2) / 153;
    u64 d = doy - (153 * mp + 2) / 5 + 1;
    u64 m = mp < 10 ? mp + 3 : mp - 9;
    y += (m <= 2);

    sb_s64(&sb, y);
    sb_char(&sb, '-');
    sb_u64_pad(&sb, m, 2, '0');
    sb_char(&sb, '-');
    sb_u64_pad(&sb, d, 2, '0');
}

#endif /* FASTC_BASE_H */
