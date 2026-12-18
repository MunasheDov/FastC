#include "scratch.h"

extern void fastc_prof_begin(const char *name) __attribute__((weak));
extern void fastc_prof_end(void) __attribute__((weak));

typedef struct ScratchThreadPool {
    ScratchArena arenas[SCRATCH_POOL_COUNT];
} ScratchThreadPool;

static OsTlsKey *g_scratch_tls = NULL;
static volatile i32 g_scratch_tls_state = 0; /* 0 = uninit, 1 = creating, 2 = ready */
static _Thread_local ScratchThreadPool *t_scratch_pool = NULL;

static void scratch_fill_byte(u8 *dst, usize len, u8 val) {
    for (usize i = 0; i < len; ++i) dst[i] = val;
}

static void scratch_pool_destroy(void *raw) {
    ScratchThreadPool *pool = (ScratchThreadPool *)raw;
    if (!pool) return;
    for (i32 i = 0; i < SCRATCH_POOL_COUNT; ++i) {
        if (pool->arenas[i].base && pool->arenas[i].reserved > 0) {
            os_vm_release(pool->arenas[i].base, pool->arenas[i].reserved);
        }
    }
    os_mem_free(pool);
}

static void scratch_ensure_tls(void) {
    if (__atomic_load_n(&g_scratch_tls_state, __ATOMIC_ACQUIRE) == 2) return;
    i32 expected = 0;
    if (__atomic_compare_exchange_n(&g_scratch_tls_state, &expected, 1, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        g_scratch_tls = os_tls_create(scratch_pool_destroy);
        __atomic_store_n(&g_scratch_tls_state, 2, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(&g_scratch_tls_state, __ATOMIC_ACQUIRE) != 2) {
            os_sleep_us(50);
        }
    }
}

static b32 scratch_env_poison_enabled(void) {
#ifdef FASTC_SCRATCH_POISON
    return 1;
#else
    char val[16];
    if (os_env_get("FASTC_SCRATCH_POISON", val, sizeof(val))) {
        return val[0] == '1' || val[0] == 'y' || val[0] == 'Y';
    }
    return 0;
#endif
}

static ScratchThreadPool *scratch_pool_get(void) {
    if (t_scratch_pool) return t_scratch_pool;
    scratch_ensure_tls();
    ScratchThreadPool *pool = (ScratchThreadPool *)os_mem_calloc(1, sizeof(ScratchThreadPool));
    if (!pool) os_abort();
    b32 poison = scratch_env_poison_enabled();
    for (i32 i = 0; i < SCRATCH_POOL_COUNT; ++i) {
        u8 *mem = (u8 *)os_vm_reserve((usize)SCRATCH_DEFAULT_RESERVE);
        if (!mem) os_abort();
        pool->arenas[i] = (ScratchArena){
            .base = mem,
            .reserved = (usize)SCRATCH_DEFAULT_RESERVE,
            .committed = 0,
            .pos = 0,
            .high_water = 0,
            .alloc_count = 0,
            .commit_count = 0,
            .poison_enabled = poison,
        };
    }
    t_scratch_pool = pool;
    if (g_scratch_tls) os_tls_set(g_scratch_tls, pool);
    return pool;
}

Scratch scratch_begin(ScratchArena *const *conflicts, i32 conflict_count) {
    ScratchThreadPool *pool = scratch_pool_get();
    for (i32 i = 0; i < SCRATCH_POOL_COUNT; ++i) {
        ScratchArena *cand = &pool->arenas[i];
        b32 collides = 0;
        for (i32 j = 0; j < conflict_count; ++j) {
            if (conflicts && conflicts[j] == cand) {
                collides = 1;
                break;
            }
        }
        if (!collides) {
            return (Scratch){ .arena = cand, .pos = cand->pos };
        }
    }
    os_stderr_fmt("FastC scratch: all %d dual scratch arenas conflicted\n", SCRATCH_POOL_COUNT);
    os_abort();
    return (Scratch){0};
}

void scratch_end(Scratch s) {
    if (!s.arena) return;
    if (s.pos > s.arena->pos) {
        os_stderr_fmt("FastC scratch: invalid rewind (%llu > %llu)\n",
                      (u64)s.pos, (u64)s.arena->pos);
        os_abort();
    }
    if (s.arena->poison_enabled && s.arena->pos > s.pos) {
        scratch_fill_byte(s.arena->base + s.pos, s.arena->pos - s.pos, 0xDDu);
    }
    s.arena->pos = s.pos;
}

void *scratch_push(ScratchArena *a, usize size, usize align) {
    if (!a || !a->base) os_abort();
    if (align == 0 || (align & (align - 1)) != 0) align = 8;
    usize aligned = (a->pos + (align - 1)) & ~(align - 1);
    usize alloc_size = size ? size : 1;
    if (aligned > a->reserved || alloc_size > a->reserved - aligned) {
        os_stderr_fmt("FastC scratch: arena overflow (need %llu, reserved %llu)\n",
                      (u64)(aligned + alloc_size), (u64)a->reserved);
        os_abort();
    }
    usize end = aligned + alloc_size;
    if (end > a->committed) {
        usize gran = (usize)SCRATCH_COMMIT_GRANULARITY;
        usize target = (end + (gran - 1)) & ~(gran - 1);
        if (target > a->reserved) target = a->reserved;
        usize delta = target - a->committed;
        if (fastc_prof_begin) fastc_prof_begin("scratch_commit");
        b32 ok = os_vm_commit(a->base + a->committed, delta);
        if (fastc_prof_end) fastc_prof_end();
        if (!ok) {
            os_stderr_fmt("FastC scratch: os_vm_commit failed (%llu bytes)\n", (u64)delta);
            os_abort();
        }
        a->committed = target;
        a->commit_count++;
    }
    void *ptr = a->base + aligned;
    a->pos = end;
    if (end > a->high_water) a->high_water = end;
    a->alloc_count++;
    if (a->poison_enabled && size > 0) {
        scratch_fill_byte((u8 *)ptr, size, 0xCDu);
    }
    return ptr;
}

void *scratch_push_zero(ScratchArena *a, usize size, usize align) {
    void *ptr = scratch_push(a, size, align);
    if (size > 0) MemoryZero(ptr, size);
    return ptr;
}

char *scratch_dup_cstr(ScratchArena *a, s8 s) {
    usize n = s.len > 0 ? (usize)s.len : 0;
    char *dst = (char *)scratch_push(a, n + 1, 1);
    if (n > 0 && s.data) MemoryCopy(dst, s.data, n);
    dst[n] = '\0';
    return dst;
}

s8 scratch_fmt(ScratchArena *a, const char *fmt, ...) {
    if (!a || !fmt) return s8_from_parts(NULL, 0);
    va_list ap;
    char probe[1];
    va_start(ap, fmt);
    usize need = cstr_vfmt(probe, sizeof(probe), fmt, ap);
    va_end(ap);
    char *dst = (char *)scratch_push(a, need + 1, 1);
    va_start(ap, fmt);
    cstr_vfmt(dst, need + 1, fmt, ap);
    va_end(ap);
    return s8_from_parts((const u8 *)dst, (isize)need);
}

ScratchStats scratch_thread_stats(void) {
    ScratchStats stats;
    MemoryZero(&stats, sizeof(stats));
    ScratchThreadPool *pool = t_scratch_pool;
    if (!pool) return stats;
    for (i32 i = 0; i < SCRATCH_POOL_COUNT; ++i) {
        const ScratchArena *a = &pool->arenas[i];
        stats.reserved_bytes += a->reserved;
        stats.committed_bytes += a->committed;
        stats.active_bytes += a->pos;
        stats.high_water_bytes += a->high_water;
        stats.alloc_count += a->alloc_count;
        stats.commit_count += a->commit_count;
    }
    return stats;
}

void scratch_set_poison(b32 enabled) {
    ScratchThreadPool *pool = scratch_pool_get();
    for (i32 i = 0; i < SCRATCH_POOL_COUNT; ++i) {
        pool->arenas[i].poison_enabled = enabled ? 1 : 0;
    }
}

void scratch_thread_release(void) {
    ScratchThreadPool *pool = t_scratch_pool;
    if (!pool) return;
    t_scratch_pool = NULL;
    if (g_scratch_tls) os_tls_set(g_scratch_tls, NULL);
    scratch_pool_destroy(pool);
}
