#ifndef FASTC_PROF_H
#define FASTC_PROF_H
#include "base.h"

/*
 * Spall v3 binary profiler for FastC (Host + split-mode Guest unified trace).
 *
 * - Zero-lock per-thread 256 KiB SpallBuffer using CLOCK_MONOTONIC nanoseconds.
 * - Host calls fastc_prof_init(path) (default ~/.local/state/fastc/last_run.spall,
 *   rotating the previous run to prev_run.spall).
 * - Split-mode Guest calls fastc_prof_attach(path) to append its chunks into the
 *   exact same .spall file on the same monotonic timeline.
 * - Inspect traces with `bin/prof_dump <trace.spall> [--spikes <ms>] [--zone <sub]]`
 *   or visually with `./scripts/view_prof.py`.
 */

int         fastc_prof_init(const char *path);
int         fastc_prof_attach(const char *path, const char *proc_name, const char *thread_name);
void        fastc_prof_shutdown(void);
void        fastc_prof_thread_name(const char *name);
void        fastc_prof_begin(const char *name);
void        fastc_prof_begin_args(const char *name, const char *args);
void        fastc_prof_end(void);
void        fastc_prof_flush(void);
void        fastc_prof_emergency_flush(void);
const char *fastc_prof_path(void);
int         fastc_prof_enabled(void);

#endif /* FASTC_PROF_H */
