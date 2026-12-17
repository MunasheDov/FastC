#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "lanes.h"
#include "fastc_prof.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
    unsigned long long generation;
    LaneTaskFn active_task;
    void *active_user_data;
    pthread_mutex_t dispatch_mutex;
    pthread_cond_t dispatch_condition;
    pthread_barrier_t sync_barrier;
    pthread_barrier_t done_barrier;
    pthread_t workers[LANE_MAX_COUNT];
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

LaneRange lane_range(size_t total_count) {
    int count = lane_count();
    int index = lane_index();
    if (count <= 1 || total_count == 0) {
        return (LaneRange){ 0, index == 0 ? total_count : 0 };
    }
    size_t base = total_count / (size_t)count;
    size_t remainder = total_count % (size_t)count;
    size_t idx = (size_t)index;
    size_t first = idx * base + (idx < remainder ? idx : remainder);
    size_t span = base + (idx < remainder ? 1 : 0);
    return (LaneRange){ first, first + span };
}

void lane_sync(void) {
    if (tls_lane_pool && tls_lane_pool->count > 1) {
        pthread_barrier_wait(&tls_lane_pool->sync_barrier);
    }
}

static void *lane_worker_main(void *argument) {
    LaneWorkerArg *worker = (LaneWorkerArg *)argument;
    LanePool *pool = worker->pool;
    tls_lane_pool = pool;
    tls_lane_index = worker->index;

    char thread_name[24];
    snprintf(thread_name, sizeof thread_name, "Lane%d", worker->index);
    fastc_prof_thread_name(thread_name);

    unsigned long long seen_generation = 0;
    for (;;) {
        pthread_mutex_lock(&pool->dispatch_mutex);
        while (!pool->shutting_down && pool->generation == seen_generation) {
            pthread_cond_wait(&pool->dispatch_condition, &pool->dispatch_mutex);
        }
        int stopping = pool->shutting_down;
        seen_generation = pool->generation;
        LaneTaskFn task = pool->active_task;
        void *user_data = pool->active_user_data;
        pthread_mutex_unlock(&pool->dispatch_mutex);

        if (stopping) break;
        if (task) task(user_data);
        pthread_barrier_wait(&pool->done_barrier);
    }

    fastc_prof_flush();
    tls_lane_pool = NULL;
    tls_lane_index = 0;
    return NULL;
}

LanePool *lane_pool_create(int worker_count) {
    if (worker_count <= 0) {
        long cpus = sysconf(_SC_NPROCESSORS_ONLN);
        worker_count = cpus > 0 ? (int)cpus : 1;
    }
    if (worker_count < 1) worker_count = 1;
    if (worker_count > LANE_MAX_COUNT) worker_count = LANE_MAX_COUNT;

    LanePool *pool = (LanePool *)calloc(1, sizeof(*pool));
    if (!pool) return NULL;
    pool->count = worker_count;

    if (worker_count == 1) return pool;

    pthread_mutex_init(&pool->dispatch_mutex, NULL);
    pthread_cond_init(&pool->dispatch_condition, NULL);
    pthread_barrier_init(&pool->sync_barrier, NULL, (unsigned)worker_count);
    pthread_barrier_init(&pool->done_barrier, NULL, (unsigned)worker_count);

    int spawned = 0;
    for (int index = 1; index < worker_count; ++index) {
        pool->worker_args[index] = (LaneWorkerArg){ .pool = pool, .index = index };
        if (pthread_create(&pool->workers[index], NULL, lane_worker_main,
                           &pool->worker_args[index]) != 0) {
            break;
        }
        spawned++;
    }
    if (spawned != worker_count - 1) {
        pthread_mutex_lock(&pool->dispatch_mutex);
        pool->shutting_down = 1;
        pthread_cond_broadcast(&pool->dispatch_condition);
        pthread_mutex_unlock(&pool->dispatch_mutex);
        for (int index = 1; index <= spawned; ++index) pthread_join(pool->workers[index], NULL);
        pthread_barrier_destroy(&pool->done_barrier);
        pthread_barrier_destroy(&pool->sync_barrier);
        pthread_cond_destroy(&pool->dispatch_condition);
        pthread_mutex_destroy(&pool->dispatch_mutex);
        pool->count = 1;
    }
    return pool;
}

void lane_pool_destroy(LanePool *pool) {
    if (!pool) return;
    if (pool->count > 1) {
        pthread_mutex_lock(&pool->dispatch_mutex);
        pool->shutting_down = 1;
        pthread_cond_broadcast(&pool->dispatch_condition);
        pthread_mutex_unlock(&pool->dispatch_mutex);
        for (int index = 1; index < pool->count; ++index) {
            pthread_join(pool->workers[index], NULL);
        }
        pthread_barrier_destroy(&pool->done_barrier);
        pthread_barrier_destroy(&pool->sync_barrier);
        pthread_cond_destroy(&pool->dispatch_condition);
        pthread_mutex_destroy(&pool->dispatch_mutex);
    }
    free(pool);
}

int lane_pool_count(const LanePool *pool) {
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

    pthread_mutex_lock(&pool->dispatch_mutex);
    pool->active_task = task;
    pool->active_user_data = user_data;
    pool->generation++;
    pthread_cond_broadcast(&pool->dispatch_condition);
    pthread_mutex_unlock(&pool->dispatch_mutex);

    LanePool *previous_pool = tls_lane_pool;
    int previous_index = tls_lane_index;
    tls_lane_pool = pool;
    tls_lane_index = 0;
    task(user_data);
    pthread_barrier_wait(&pool->done_barrier);
    tls_lane_pool = previous_pool;
    tls_lane_index = previous_index;
}
