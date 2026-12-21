#pragma once

#include "os.h"

enum {
    INSTANCE_MAX_PATHS = 64,
};

typedef struct {
    const char *dir;
    const char *paths[INSTANCE_MAX_PATHS];
    u32 path_count;
} InstanceRequest;

/* Encode a complete handoff request. With dst NULL returns the required byte
 * count (0 if the request exceeds OS_INSTANCE_MSG_MAX or path limits). */
usize instance_encode(u8 *dst, usize cap, const char *dir,
                      const char *const *paths, u32 count);

/* Decode and validate an incoming handoff message in place. Returned strings
 * point into msg and stay valid until its buffer is reused. */
b32 instance_decode(const char *msg, usize len, InstanceRequest *out);
