#ifndef FASTC_SCRATCH_H
#define FASTC_SCRATCH_H

/*
 * Thread-local dual VM scratch arenas (4coder / Allen Webster model).
 *
 * Each thread lazily reserves two 64 MiB virtual address spaces via
 * os_vm_reserve() and commits 64 KiB pages on demand via os_vm_commit().
 * Callers pass any caller-owned arena(s) in `conflicts` so nested helper
 * functions never alias an output arena, and rewind in O(1) with scratch_end().
 *
 * Worker threads release both VM reservations automatically on exit via
 * os_tls_create(). Set FASTC_SCRATCH_POISON=1 (or call scratch_set_poison(1))
 * to fill unzeroed allocations with 0xCD and rewound memory with 0xDD.
 */

#include "os.h"

enum {
    SCRATCH_POOL_COUNT         = 2,
    SCRATCH_DEFAULT_RESERVE    = 64 * 1024 * 1024,
    SCRATCH_COMMIT_GRANULARITY = 64 * 1024,
};

typedef struct ScratchArena {
    u8   *base;
    usize reserved;
    usize committed;
    usize pos;
    usize high_water;
    u64   alloc_count;
    u64   commit_count;
    b32   poison_enabled;
} ScratchArena;

typedef struct Scratch {
    ScratchArena *arena;
    usize         pos;
} Scratch;

typedef struct ScratchStats {
    usize reserved_bytes;
    usize committed_bytes;
    usize active_bytes;
    usize high_water_bytes;
    u64   alloc_count;
    u64   commit_count;
} ScratchStats;

Scratch scratch_begin(ScratchArena *const *conflicts, i32 conflict_count);
void    scratch_end(Scratch s);

void   *scratch_push(ScratchArena *a, usize size, usize align);
void   *scratch_push_zero(ScratchArena *a, usize size, usize align);
char   *scratch_dup_cstr(ScratchArena *a, s8 s);
s8      scratch_fmt(ScratchArena *a, const char *fmt, ...) FASTC_PRINTF(2, 3);

ScratchStats scratch_thread_stats(void);
void         scratch_set_poison(b32 enabled);
void         scratch_thread_release(void);

#define scratch_push_array(a, T, n)      ((T *)scratch_push((a), sizeof(T) * (usize)(n), _Alignof(T)))
#define scratch_push_array_zero(a, T, n) ((T *)scratch_push_zero((a), sizeof(T) * (usize)(n), _Alignof(T)))
#define scratch_push_struct(a, T)        scratch_push_array((a), T, 1)
#define scratch_push_struct_zero(a, T)   scratch_push_array_zero((a), T, 1)

#endif /* FASTC_SCRATCH_H */
