#include "scratch.h"
#include <assert.h>

typedef struct {
    i32 id;
    b32 ok;
    usize high_water;
} WorkerArg;

/* Helper allocating into caller-supplied arena while taking a non-conflicting scratch. */
static s8 build_joined_in_arena(ScratchArena *out_arena, const char *a, const char *b) {
    Scratch tmp = scratch_begin(&out_arena, 1);
    assert(tmp.arena != out_arena);
    s8 left = scratch_fmt(tmp.arena, "[%s]", a);
    s8 right = scratch_fmt(tmp.arena, "(%s)", b);
    s8 joined = scratch_fmt(out_arena, "%.*s+%.*s",
                            (i32)left.len, (const char *)left.data,
                            (i32)right.len, (const char *)right.data);
    scratch_end(tmp);
    return joined;
}

static void worker_entry(void *raw) {
    WorkerArg *arg = (WorkerArg *)raw;
    Scratch s = scratch_begin(NULL, 0);
    u8 *buf = scratch_push_array_zero(s.arena, u8, 256 * 1024);
    for (usize i = 0; i < 256 * 1024; i += 4096) buf[i] = (u8)(arg->id + 1);
    s8 msg = scratch_fmt(s.arena, "worker-%d", arg->id);
    assert(msg.len >= 8 && msg.data[0] == 'w');
    ScratchStats st = scratch_thread_stats();
    arg->high_water = st.high_water_bytes;
    arg->ok = (st.committed_bytes >= 256 * 1024 && st.high_water_bytes >= 256 * 1024);
    scratch_end(s);
    /* Do NOT call scratch_thread_release() here: verify OS TLS destructor cleans up cleanly. */
}

int main(void) {
    /* 1. Basic push, alignment, zeroing, high-water mark, and on-demand page commit. */
    {
        Scratch s = scratch_begin(NULL, 0);
        u8 *b1 = scratch_push_array(s.arena, u8, 3);
        u64 *aligned = scratch_push_array_zero(s.arena, u64, 4);
        assert(((uptr)aligned & 7u) == 0);
        for (i32 i = 0; i < 4; ++i) assert(aligned[i] == 0);
        b1[0] = 42;
        assert(b1[0] == 42);

        /* Cross multiple 64 KiB commit boundaries. */
        u8 *big = scratch_push_array_zero(s.arena, u8, 200 * 1024);
        big[0] = 0xAA;
        big[200 * 1024 - 1] = 0x55;
        ScratchStats st = scratch_thread_stats();
        assert(st.committed_bytes >= 256 * 1024);
        assert(st.high_water_bytes >= 200 * 1024);
        assert(st.commit_count >= 2);
        scratch_end(s);

        ScratchStats after = scratch_thread_stats();
        assert(after.active_bytes == 0);
        assert(after.high_water_bytes == st.high_water_bytes);
    }

    /* 2. Dual-arena conflict avoidance: caller output arena + nested helper scratch. */
    {
        Scratch outer = scratch_begin(NULL, 0);
        s8 r1 = build_joined_in_arena(outer.arena, "alpha", "beta");
        s8 r2 = build_joined_in_arena(outer.arena, "gamma", "delta");
        assert(s8_eq(r1, s8_lit("[alpha]+(beta)")));
        assert(s8_eq(r2, s8_lit("[gamma]+(delta)")));
        char *dup = scratch_dup_cstr(outer.arena, r1);
        assert(cstr_eq(dup, "[alpha]+(beta)"));
        scratch_end(outer);
    }

    /* 3. Debug poisoning (0xCD on push, 0xDD on rewind). */
    {
        scratch_set_poison(1);
        Scratch s = scratch_begin(NULL, 0);
        u8 *p = scratch_push_array(s.arena, u8, 64);
        for (i32 i = 0; i < 64; ++i) assert(p[i] == 0xCDu);
        u8 *z = scratch_push_array_zero(s.arena, u8, 32);
        for (i32 i = 0; i < 32; ++i) assert(z[i] == 0);
        scratch_end(s);
        for (i32 i = 0; i < 64; ++i) assert(p[i] == 0xDDu);
        scratch_set_poison(0);
    }

    /* 4. Multi-threaded thread-local isolation and TLS exit cleanup. */
    {
        enum { THREADS = 8 };
        WorkerArg args[THREADS];
        OsThread *threads[THREADS];
        for (i32 i = 0; i < THREADS; ++i) {
            args[i] = (WorkerArg){ .id = i, .ok = 0, .high_water = 0 };
            threads[i] = os_thread_spawn(worker_entry, &args[i]);
            assert(threads[i] != NULL);
        }
        for (i32 i = 0; i < THREADS; ++i) {
            os_thread_join(threads[i]);
            assert(args[i].ok);
        }
    }

    scratch_thread_release();
    os_stdout_fmt("scratch arena tests passed\n");
    return 0;
}
