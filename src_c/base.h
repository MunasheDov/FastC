#ifndef INFOAPP_BASE_H
#define INFOAPP_BASE_H

/*
 * Freestanding, zero-libc-header base layer.
 * Combines:
 *  - Ryan Fleury (raddbg/src/base): Arena, Temp, String8, String8List, core macros
 *  - Chris Wellons (nullprogram):   libc-free primitives, print-is-append StrBuf
 *  - Eskil Steenberg (Dependable C): fixed-width types (NO_DEPENDABLE_C_TYPES)
 */

#ifndef NO_DEPENDABLE_C_TYPES
#define NO_DEPENDABLE_C_TYPES
#endif

typedef signed char        S8;
typedef signed short       S16;
typedef signed int         S32;
typedef signed long        S64;
typedef unsigned char      U8;
typedef unsigned short     U16;
typedef unsigned int       U32;
typedef unsigned long      U64;
typedef float              F32;
typedef double             F64;
typedef S32                B32;
typedef U64                usize;
typedef S64                isize;

/* Dependable C aliases (LP64 Linux x86-64) */
typedef S8  int8;
typedef S16 int16;
typedef S32 int32;
typedef S64 int64;
typedef U8  uint8;
typedef U16 uint16;
typedef U32 uint32;
typedef U64 uint64;

#ifndef NULL
#define NULL ((void *)0)
#endif

#define internal      static
#define global        static
#define local_persist static

#define KB(n) (((U64)(n)) << 10)
#define MB(n) (((U64)(n)) << 20)
#define GB(n) (((U64)(n)) << 30)

#define Min(a, b)      (((a) < (b)) ? (a) : (b))
#define Max(a, b)      (((a) > (b)) ? (a) : (b))
#define Clamp(a, x, b) (((x) < (a)) ? (a) : (((x) > (b)) ? (b) : (x)))
#define ArrayCount(a)  (sizeof(a) / sizeof((a)[0]))
#define AlignPow2(x, b) (((x) + (b) - 1) & (~((b) - 1)))

/* Intrusive linked-list macros (raddbg) */
#define SLLQueuePush_NZ(f, l, n, next, z) \
    (((f) == (z)) ? ((f) = (l) = (n), (n)->next = (z)) : ((l)->next = (n), (l) = (n), (n)->next = (z)))
#define SLLQueuePush(f, l, n) SLLQueuePush_NZ(f, l, n, next, NULL)
#define SLLStackPush_N(f, n, next) ((n)->next = (f), (f) = (n))
#define SLLStackPush(f, n) SLLStackPush_N(f, n, next)

/* Freestanding memory helpers */
internal inline void base_mem_zero(void *ptr, U64 size) {
    U8 *p = (U8 *)ptr;
    for (U64 i = 0; i < size; i++) p[i] = 0;
}

internal inline void base_mem_copy(void *dst, const void *src, U64 size) {
    U8 *d = (U8 *)dst;
    const U8 *s = (const U8 *)src;
    for (U64 i = 0; i < size; i++) d[i] = s[i];
}

internal inline void base_mem_move(void *dst, const void *src, U64 size) {
    U8 *d = (U8 *)dst;
    const U8 *s = (const U8 *)src;
    if (d < s) {
        for (U64 i = 0; i < size; i++) d[i] = s[i];
    } else if (d > s) {
        for (U64 i = size; i > 0; i--) d[i - 1] = s[i - 1];
    }
}

internal inline B32 base_mem_match(const void *a, const void *b, U64 size) {
    const U8 *pa = (const U8 *)a;
    const U8 *pb = (const U8 *)b;
    for (U64 i = 0; i < size; i++) {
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
internal inline F32 f32_abs(F32 x) { return x < 0.0f ? -x : x; }
internal inline F64 f64_abs(F64 x) { return x < 0.0 ? -x : x; }

internal inline F32 f32_floor(F32 x) {
    S64 i = (S64)x;
    return (x < (F32)i) ? (F32)(i - 1) : (F32)i;
}

internal inline F32 f32_ceil(F32 x) {
    S64 i = (S64)x;
    return (x > (F32)i) ? (F32)(i + 1) : (F32)i;
}

/* ============================ Arena (raddbg + nullprogram) ============================ */
typedef struct Arena Arena;
struct Arena {
    U8  *base;
    U64  cap;
    U64  pos;
};

typedef struct Temp Temp;
struct Temp {
    Arena *arena;
    U64    pos;
};

internal inline Arena arena_from_buffer(void *buf, U64 cap) {
    Arena a;
    a.base = (U8 *)buf;
    a.cap  = cap;
    a.pos  = 0;
    return a;
}

internal inline void arena_clear(Arena *a) {
    if (a) a->pos = 0;
}

internal inline void *arena_push(Arena *a, U64 size, U64 align, B32 zero) {
    if (!a || !a->base) return NULL;
    U64 aligned = AlignPow2(a->pos, align);
    if (aligned + size > a->cap) return NULL;
    void *ptr = a->base + aligned;
    a->pos = aligned + size;
    if (zero) MemoryZero(ptr, size);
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

#define push_array_no_zero(a, T, c) ((T *)arena_push((a), sizeof(T) * (U64)(c), 8, 0))
#define push_array(a, T, c)         ((T *)arena_push((a), sizeof(T) * (U64)(c), 8, 1))
#define push_struct(a, T)           push_array((a), T, 1)

/* ============================ String8 (raddbg) ============================ */
typedef struct String8 String8;
struct String8 {
    U8  *str;
    U64  size;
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
    U64          node_count;
    U64          total_size;
};

internal inline U64 cstring8_length(const char *c) {
    if (!c) return 0;
    const char *p = c;
    while (*p) p++;
    return (U64)(p - c);
}

internal inline String8 str8(U8 *str, U64 size) {
    String8 s;
    s.str  = str;
    s.size = size;
    return s;
}

#define str8_lit(s) str8((U8 *)(s), sizeof(s) - 1)

internal inline String8 str8_cstring(const char *c) {
    return str8((U8 *)c, cstring8_length(c));
}

internal inline B32 str8_match(String8 a, String8 b) {
    if (a.size != b.size) return 0;
    return MemoryMatch(a.str, b.str, a.size);
}

internal inline B32 cstr_match(const char *a, const char *b) {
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
        U8 *z = push_array(arena, U8, 1);
        return str8(z, 0);
    }
    U64 total = list->total_size + sep.size * (list->node_count - 1);
    U8 *buf = push_array_no_zero(arena, U8, total + 1);
    if (!buf) return str8(NULL, 0);
    U64 off = 0;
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

/* ====================== Print-Is-Append StrBuf (nullprogram) ====================== */
typedef struct StrBuf StrBuf;
struct StrBuf {
    U8  *buf;
    U64  cap;
    U64  len;
};

internal inline StrBuf sb_from_buf(char *buf, U64 cap) {
    StrBuf sb;
    sb.buf = (U8 *)buf;
    sb.cap = cap;
    sb.len = 0;
    if (cap > 0) sb.buf[0] = 0;
    return sb;
}

internal inline StrBuf sb_from_arena(Arena *a, U64 cap) {
    U8 *mem = push_array_no_zero(a, U8, cap);
    return sb_from_buf((char *)mem, mem ? cap : 0);
}

internal inline void sb_char(StrBuf *sb, char c) {
    if (sb->len + 1 < sb->cap) {
        sb->buf[sb->len++] = (U8)c;
        sb->buf[sb->len]   = 0;
    }
}

internal inline void sb_str8(StrBuf *sb, String8 s) {
    if (!s.str || s.size == 0 || sb->cap == 0) return;
    U64 avail = (sb->len + 1 < sb->cap) ? (sb->cap - 1 - sb->len) : 0;
    U64 n = Min(s.size, avail);
    MemoryCopy(sb->buf + sb->len, s.str, n);
    sb->len += n;
    sb->buf[sb->len] = 0;
}

internal inline void sb_cstr(StrBuf *sb, const char *c) {
    sb_str8(sb, str8_cstring(c));
}

internal inline void sb_u64_pad(StrBuf *sb, U64 v, S32 min_digits, char pad_char) {
    char tmp[32];
    S32 n = 0;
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

internal inline void sb_u64(StrBuf *sb, U64 v) {
    sb_u64_pad(sb, v, 1, '0');
}

internal inline void sb_s64(StrBuf *sb, S64 v) {
    if (v < 0) {
        sb_char(sb, '-');
        sb_u64(sb, (U64)(-(v + 1)) + 1);
    } else {
        sb_u64(sb, (U64)v);
    }
}

internal inline void sb_f64(StrBuf *sb, F64 v, S32 decimals) {
    if (v < 0.0) {
        sb_char(sb, '-');
        v = -v;
    }
    U64 mult = 1;
    for (S32 i = 0; i < decimals; i++) mult *= 10;
    U64 scaled = (U64)(v * (F64)mult + 0.5);
    U64 whole  = scaled / mult;
    U64 frac   = scaled % mult;
    sb_u64(sb, whole);
    if (decimals > 0) {
        sb_char(sb, '.');
        sb_u64_pad(sb, frac, decimals, '0');
    }
}

internal inline String8 sb_str(StrBuf *sb) {
    return str8(sb->buf, sb->len);
}

internal inline const char *sb_cstr_out(StrBuf *sb) {
    return sb->buf ? (const char *)sb->buf : "";
}

#endif /* INFOAPP_BASE_H */
