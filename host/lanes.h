#ifndef FASTC_LANES_H
#define FASTC_LANES_H
#include "base.h"

#include <stddef.h>

typedef struct {
    usize first;
    usize one_past_last;
} LaneRange;

typedef struct LanePool LanePool;
typedef void (*LaneTaskFn)(void *user_data);

/* worker_count == 0 selects a bounded count from the host CPU count. */
LanePool *lane_pool_create(int worker_count);
void lane_pool_destroy(LanePool *pool);
int lane_pool_count(const LanePool *pool);

/* Run task across all lanes in parallel; returns when every lane finishes. */
void lane_pool_run(LanePool *pool, LaneTaskFn task, void *user_data);

int lane_index(void);
int lane_count(void);
LaneRange lane_range(usize total_count);
void lane_sync(void);

#endif
