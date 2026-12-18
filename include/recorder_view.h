#ifndef FASTC_RECORDER_VIEW_H
#define FASTC_RECORDER_VIEW_H
#include "base.h"

/* Pointer-free recording status shared read-only from Host to Guest plugins. */
typedef struct {
    int active;
    int width;
    int height;
    int fps;
    unsigned frames_captured;
    unsigned frames_dropped;
    unsigned elapsed_ms;
    u64 bytes_written;
    char encoder[32];
    char output_path[256];
    char last_error[160];
} RecorderStatus;

typedef struct {
    const RecorderStatus *status;
    void (*start)(const char *path, int fps);
    void (*stop)(void);
} RecorderAPI;

#endif /* FASTC_RECORDER_VIEW_H */
