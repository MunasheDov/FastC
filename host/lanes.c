#include "lanes.h"
#include "os.h"
#include "fastc_prof.h"

enum {
    LANE_MAX_COUNT = 16,
};

typedef struct {
    LanePool *pool;
    int index;
} LaneWorkerArg;

struct LanePool {
    int count;
    int shutting_down;
    u64 generation;
    LaneTaskFn active_task;
    void *active_user_data;
    OsMutex *dispatch_mutex;
    OsCond *dispatch_condition;
    OsBarrier *sync_barrier;
    OsBarrier *done_barrier;
    OsThread *workers[LANE_MAX_COUNT];
    LaneWorkerArg worker_args[LANE_MAX_COUNT];
};

static _Thread_local LanePool *tls_lane_pool = NULL;
static _Thread_local int tls_lane_index = 0;

int lane_index(void) {
    return tls_lane_pool ? tls_lane_index : 0;
}

int lane_count(void) {
    return tls_lane_pool ? tls_lane_pool->count : 1;
}

LaneRange lane_range(usize total_count) {
    int count = lane_count();
    int index = lane_index();
    if (count <= 1 || total_count == 0) {
        return (LaneRange){ 0, index == 0 ? total_count : 0 };
    }
    usize base = total_count / (usize)count;
    usize remainder = total_count % (usize)count;
    usize idx = (usize)index;
    usize first = idx * base + (idx < remainder ? idx : remainder);
    usize span = base + (idx < remainder ? 1 : 0);
    return (LaneRange){ first, first + span };
}

void lane_sync(void) {
    if (tls_lane_pool && tls_lane_pool->count > 1) {
        os_barrier_wait(tls_lane_pool->sync_barrier);
    }
}

static void lane_worker_main(void *argument) {
    LaneWorkerArg *worker = (LaneWorkerArg *)argument;
    LanePool *pool = worker->pool;
    tls_lane_pool = pool;
    tls_lane_index = worker->index;

    char thread_name[24];
    StrBuf sb = sb_from_buf(thread_name, sizeof(thread_name));
    sb_cstr(&sb, "Lane");
    sb_s64(&sb, worker->index);
    fastc_prof_thread_name(thread_name);

    u64 seen_generation = 0;
    for (;;) {
        os_mutex_lock(pool->dispatch_mutex);
        while (!pool->shutting_down && pool->generation == seen_generation) {
            os_cond_wait(pool->dispatch_condition, pool->dispatch_mutex);
        }
        int stopping = pool->shutting_down;
        seen_generation = pool->generation;
        LaneTaskFn task = pool->active_task;
        void *user_data = pool->active_user_data;
        os_mutex_unlock(pool->dispatch_mutex);

        if (stopping) break;
        if (task) task(user_data);
        os_barrier_wait(pool->done_barrier);
    }

    fastc_prof_flush();
    tls_lane_pool = NULL;
    tls_lane_index = 0;
}

LanePool *lane_pool_create(int worker_count) {
    if (worker_count <= 0) {
        worker_count = os_cpu_count();
    }
    if (worker_count < 1) worker_count = 1;
    if (worker_count > LANE_MAX_COUNT) worker_count = LANE_MAX_COUNT;

    LanePool *pool = (LanePool *)os_mem_calloc(1, sizeof(*pool));
    if (!pool) return NULL;
    pool->count = worker_count;

    if (worker_count == 1) return pool;

    pool->dispatch_mutex = os_mutex_create();
    pool->dispatch_condition = os_cond_create();
    pool->sync_barrier = os_barrier_create((u32)worker_count);
    pool->done_barrier = os_barrier_create((u32)worker_count);
    if (!pool->dispatch_mutex || !pool->dispatch_condition ||
        !pool->sync_barrier || !pool->done_barrier) {
        os_barrier_destroy(pool->done_barrier);
        os_barrier_destroy(pool->sync_barrier);
        os_cond_destroy(pool->dispatch_condition);
        os_mutex_destroy(pool->dispatch_mutex);
        pool->count = 1;
        return pool;
    }

    int spawned = 0;
    for (int index = 1; index < worker_count; ++index) {
        pool->worker_args[index].pool = pool;
        pool->worker_args[index].index = index;
        pool->workers[index] = os_thread_spawn(lane_worker_main, &pool->worker_args[index]);
        if (!pool->workers[index]) break;
        spawned++;
    }

    if (spawned != worker_count - 1) {
        os_mutex_lock(pool->dispatch_mutex);
        pool->shutting_down = 1;
        os_cond_broadcast(pool->dispatch_condition);
        os_mutex_unlock(pool->dispatch_mutex);
        for (int index = 1; index <= spawned; ++index) {
            os_thread_join(pool->workers[index]);
            pool->workers[index] = NULL;
        }
        os_barrier_destroy(pool->done_barrier);
        os_barrier_destroy(pool->sync_barrier);
        os_cond_destroy(pool->dispatch_condition);
        os_mutex_destroy(pool->dispatch_mutex);
        pool->done_barrier = NULL;
        pool->sync_barrier = NULL;
        pool->dispatch_condition = NULL;
        pool->dispatch_mutex = NULL;
        pool->count = 1;
    }
    return pool;
}

void lane_pool_destroy(LanePool *pool) {
    if (!pool) return;
    if (pool->count > 1) {
        os_mutex_lock(pool->dispatch_mutex);
        pool->shutting_down = 1;
        os_cond_broadcast(pool->dispatch_condition);
        os_mutex_unlock(pool->dispatch_mutex);
        for (int index = 1; index < pool->count; ++index) {
            os_thread_join(pool->workers[index]);
        }
        os_barrier_destroy(pool->done_barrier);
        os_barrier_destroy(pool->sync_barrier);
        os_cond_destroy(pool->dispatch_condition);
        os_mutex_destroy(pool->dispatch_mutex);
    }
    os_mem_free(pool);
}

int lane_pool_size(const LanePool *pool) {
    return pool ? pool->count : 1;
}

void lane_pool_run(LanePool *pool, LaneTaskFn task, void *user_data) {
    if (!task) return;
    if (!pool || pool->count <= 1) {
        LanePool *previous_pool = tls_lane_pool;
        int previous_index = tls_lane_index;
        tls_lane_pool = pool;
        tls_lane_index = 0;
        task(user_data);
        tls_lane_pool = previous_pool;
        tls_lane_index = previous_index;
        return;
    }

    os_mutex_lock(pool->dispatch_mutex);
    pool->active_task = task;
    pool->active_user_data = user_data;
    pool->generation++;
    os_cond_broadcast(pool->dispatch_condition);
    os_mutex_unlock(pool->dispatch_mutex);

    LanePool *previous_pool = tls_lane_pool;
    int previous_index = tls_lane_index;
    tls_lane_pool = pool;
    tls_lane_index = 0;
    task(user_data);
    os_barrier_wait(pool->done_barrier);
    tls_lane_pool = previous_pool;
    tls_lane_index = previous_index;
}
