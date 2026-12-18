#ifndef FASTC_BASE_H
#define FASTC_BASE_H

/*
 * Freestanding, zero-libc base layer (Chris Wellons / nullprogram.com style).
 * Portable across Linux LP64 and Win32 LLP64 (never uses `long`).
 */

#ifndef NO_DEPENDABLE_C_TYPES
#define NO_DEPENDABLE_C_TYPES
#endif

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
#define ArrayCount(a)  (sizeof(a) / sizeof((a)[0]))
#define AlignPow2(x, b) (((x) + (b) - 1) & (~((b) - 1)))

/* Intrusive linked-list helpers */
#define SLLQueuePush_NZ(f, l, n, next, z) \
    (((f) == (z)) ? ((f) = (l) = (n), (n)->next = (z)) : ((l)->next = (n), (l) = (n), (n)->next = (z)))
#define SLLQueuePush(f, l, n) SLLQueuePush_NZ(f, l, n, next, NULL)
#define SLLStackPush_N(f, n, next) ((n)->next = (f), (f) = (n))
#define SLLStackPush(f, n) SLLStackPush_N(f, n, next)

/* Freestanding memory helpers */
internal inline void base_mem_zero(void *ptr, u64 size) {
    u8 *p = (u8 *)ptr;
    for (u64 i = 0; i < size; i++) p[i] = 0;
}

internal inline void base_mem_copy(void *dst, const void *src, u64 size) {
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    for (u64 i = 0; i < size; i++) d[i] = s[i];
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
    u64 acc = 0;
    for (; i < s.len; i++) {
        u8 ch = s.data[i];
        if (ch < '0' || ch > '9') return 0;
        u64 digit = (u64)(ch - '0');
        if (acc > (9223372036854775807ULL - digit) / 10ULL) return 0;
        acc = acc * 10ULL + digit;
    }
    if (out) *out = neg ? -(i64)acc : (i64)acc;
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
    if (v < 0.0) {
        sb_char(sb, '-');
        v = -v;
    }
    u64 mult = 1;
    for (i32 i = 0; i < decimals; i++) mult *= 10;
    u64 scaled = (u64)(v * (f64)mult + 0.5);
    u64 whole  = scaled / mult;
    u64 frac   = scaled % mult;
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
internal inline void fmt_utc_date(u32 unix_sec, char *out, u64 cap) {
    StrBuf sb = sb_from_buf(out, cap);
    if (unix_sec == 0) {
        sb_cstr(&sb, "unknown");
        return;
    }
    i64 z = (i64)(unix_sec / 86400u) + 719468;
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
