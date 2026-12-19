#include "base.h"
#include "os.h"
/*
 * tools/prof_dump.c — Zero-libc CLI inspector and latency gate for .spall v3 traces.
 *
 * Usage:
 *   bin/prof_dump <trace.spall> [--spikes <ms>] [--zone <substr>]
 *                 [--budget <zone>=<max_ms>] [--budget-steady <zone>=<max_ms>]
 *                 [--budget-avg <zone>=<avg_ms>] [--quiet]
 */
#include "../host/prof_wire.h"

#include <stdint.h>

enum { BUDGET_MAX = 64 };
enum { BUDGET_MAX_ALL = 0, BUDGET_AVG = 1, BUDGET_STEADY_MAX = 2, BUDGET_P95 = 3 };

typedef struct {
    char   zone[256];
    double limit_ms;
    int    mode;
} BudgetRule;

typedef struct {
    char     name[256];
    u64 calls;
    double   total_ms;
    double   max_ms;
    double   steady_max_ms;
    double  *samples;
    usize   sample_cap;
} ZoneStat;

typedef struct {
    char     name[256];
    char     args[256];
    u64 t0;
} StackFrame;

typedef struct {
    u32    pid;
    u32    tid;
    char        proc_name[256];
    char        name[256];
    StackFrame *stack;
    usize      depth, stack_cap;
    ZoneStat   *zones;
    usize      n_zones, zone_cap;
    u64    events;
} ThreadState;

static ThreadState *g_threads;
static usize g_nthreads, g_thread_cap;

static void *grow(void *data, usize *cap, usize stride) {
    usize n = *cap ? 2 * *cap : 4;
    void *p = n <= SIZE_MAX / stride ? os_mem_realloc(data, n * stride) : NULL;
    if (!p) {
        os_stderr_fmt("Cannot allocate trace statistics\n");
        os_abort();
    }
    *cap = n;
    return p;
}

static ThreadState *get_thread(u32 pid, u32 tid) {
    for (usize i = 0; i < g_nthreads; i++) {
        if (g_threads[i].pid == pid && g_threads[i].tid == tid) return &g_threads[i];
    }
    if (g_nthreads == g_thread_cap)
        g_threads = (ThreadState *)grow(g_threads, &g_thread_cap, sizeof(*g_threads));
    ThreadState *t = &g_threads[g_nthreads++];
    MemoryZero(t, sizeof(*t));
    t->pid = pid;
    t->tid = tid;
    cstr_fmt(t->name, sizeof(t->name), "tid-%u", tid);
    return t;
}

static ZoneStat *get_zone(ThreadState *t, const char *name) {
    for (usize i = 0; i < t->n_zones; i++) {
        if (cstr_eq(t->zones[i].name, name)) return &t->zones[i];
    }
    if (t->n_zones == t->zone_cap)
        t->zones = (ZoneStat *)grow(t->zones, &t->zone_cap, sizeof(*t->zones));
    ZoneStat *z = &t->zones[t->n_zones++];
    MemoryZero(z, sizeof(*z));
    cstr_fmt(z->name, sizeof(z->name), "%s", name);
    return z;
}

static void sort_doubles_asc(double *arr, usize n) {
    /* Iterative heapsort: O(n log n) worst-case, zero recursion. */
    for (usize start = n / 2; start > 0; start--) {
        usize root = start - 1;
        for (;;) {
            usize child = root * 2 + 1;
            if (child >= n) break;
            if (child + 1 < n && arr[child] < arr[child + 1]) child++;
            if (arr[root] < arr[child]) {
                double tmp = arr[root];
                arr[root] = arr[child];
                arr[child] = tmp;
                root = child;
            } else {
                break;
            }
        }
    }
    for (usize end = n; end > 1; end--) {
        double tmp = arr[end - 1];
        arr[end - 1] = arr[0];
        arr[0] = tmp;
        usize root = 0;
        usize limit = end - 1;
        for (;;) {
            usize child = root * 2 + 1;
            if (child >= limit) break;
            if (child + 1 < limit && arr[child] < arr[child + 1]) child++;
            if (arr[root] < arr[child]) {
                double t = arr[root];
                arr[root] = arr[child];
                arr[child] = t;
                root = child;
            } else {
                break;
            }
        }
    }
}

static void sort_zones_desc(ZoneStat *arr, usize n) {
    for (usize i = 1; i < n; i++) {
        ZoneStat key = arr[i];
        usize j = i;
        while (j > 0 && arr[j - 1].total_ms < key.total_ms) {
            arr[j] = arr[j - 1];
            j--;
        }
        arr[j] = key;
    }
}

static int parse_budget_rule(const char *spec, int mode, BudgetRule *out) {
    const char *eq = cstr_find_char(spec, '=');
    if (!eq || eq == spec || !eq[1]) return 0;
    usize name_len = (usize)(eq - spec);
    if (name_len >= sizeof(out->zone)) return 0;
    const char *end = NULL;
    double value = cstr_parse_f64_prefix(eq + 1, &end);
    if (!end || end == eq + 1 || *end != '\0' || value < 0.0) return 0;
    MemoryCopy(out->zone, spec, name_len);
    out->zone[name_len] = '\0';
    out->limit_ms = value;
    out->mode = mode;
    return 1;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        os_stderr_fmt("Usage: %s <trace.spall> [--spikes <ms>] [--zone <substr>] [--budget <zone>=<max_ms>] [--budget-steady <zone>=<max_ms>] [--budget-avg <zone>=<avg_ms>] [--quiet]\n", argv[0]);
        return 1;
    }
    const char *path = argv[1];
    double spike_ms = -1.0;
    const char *zone_filter = NULL;
    int quiet = 0;
    BudgetRule budgets[BUDGET_MAX];
    int budget_count = 0;
    for (int i = 2; i < argc; i++) {
        if (cstr_eq(argv[i], "--spikes") && i + 1 < argc) {
            spike_ms = cstr_parse_f64_prefix(argv[++i], NULL);
        } else if (cstr_eq(argv[i], "--zone") && i + 1 < argc) {
            zone_filter = argv[++i];
        } else if (cstr_eq(argv[i], "--quiet")) {
            quiet = 1;
        } else if ((cstr_eq(argv[i], "--budget") ||
                    cstr_eq(argv[i], "--budget-avg") ||
                    cstr_eq(argv[i], "--budget-steady") ||
                    cstr_eq(argv[i], "--budget-p95")) && i + 1 < argc) {
            int mode = BUDGET_MAX_ALL;
            if (cstr_eq(argv[i], "--budget-avg")) mode = BUDGET_AVG;
            else if (cstr_eq(argv[i], "--budget-steady")) mode = BUDGET_STEADY_MAX;
            else if (cstr_eq(argv[i], "--budget-p95")) mode = BUDGET_P95;
            if (budget_count >= BUDGET_MAX) {
                os_stderr_fmt("Too many --budget rules (max %d)\n", BUDGET_MAX);
                return 1;
            }
            if (!parse_budget_rule(argv[++i], mode, &budgets[budget_count])) {
                os_stderr_fmt("Invalid budget spec: %s (expected zone=ms)\n", argv[i]);
                return 1;
            }
            budget_count++;
        } else {
            os_stderr_fmt("Unknown argument: %s\n", argv[i]);
            return 1;
        }
    }

    usize fsize = 0;
    u8 *buf = os_file_read_alloc(path, 512ULL * 1024ULL * 1024ULL, &fsize);
    if (!buf) {
        os_stderr_fmt("Failed to read %s\n", path);
        return 1;
    }
    if (fsize < sizeof(SpallHeader)) {
        os_stderr_fmt("File too small to be a .spall trace (%zu bytes)\n", fsize);
        os_mem_free(buf);
        return 1;
    }

    SpallHeader hdr;
    MemoryCopy(&hdr, buf, sizeof(hdr));
    if (hdr.magic_header != 0x0BADF00D || hdr.version != 3) {
        os_stderr_fmt("Unsupported .spall header: magic=0x%llx version=%llu\n",
                      (u64)hdr.magic_header, (u64)hdr.version);
        os_mem_free(buf);
        return 1;
    }
    double ts_to_ms = hdr.timestamp_unit * 1e-6;

    u64 t_min = UINT64_MAX, t_max = 0;
    usize pos = sizeof(SpallHeader);
    int chunks = 0;

    if (spike_ms >= 0.0) {
        os_stdout_fmt("=== Spikes >= %.2f ms in %s ===\n", spike_ms, path);
    }

    while (pos + sizeof(SpallBufferHeader) <= fsize) {
        SpallBufferHeader bh;
        MemoryCopy(&bh, buf + pos, sizeof(bh));
        pos += sizeof(bh);
        if (pos + bh.size > fsize) goto malformed;
        usize chunk_end = pos + bh.size;
        chunks++;

        ThreadState *t = get_thread(bh.pid, bh.tid);
        while (pos < chunk_end) {
            u8 type = buf[pos];
            if (type == SpallEventType_Begin) {
                if (pos + sizeof(SpallBeginEvent) > chunk_end) goto malformed;
                SpallBeginEvent ev;
                MemoryCopy(&ev, buf + pos, sizeof(ev));
                pos += sizeof(ev);
                if (pos + ev.name_length + ev.args_length > chunk_end) goto malformed;
                if (ev.when < t_min) t_min = ev.when;
                if (ev.when > t_max) t_max = ev.when;
                if (t->depth == t->stack_cap)
                    t->stack = (StackFrame *)grow(t->stack, &t->stack_cap, sizeof(*t->stack));
                StackFrame *sf = &t->stack[t->depth++];
                MemoryCopy(sf->name, buf + pos, ev.name_length);
                sf->name[ev.name_length] = '\0';
                MemoryCopy(sf->args, buf + pos + ev.name_length, ev.args_length);
                sf->args[ev.args_length] = '\0';
                sf->t0 = ev.when;
                pos += ev.name_length + ev.args_length;
                t->events++;
            } else if (type == SpallEventType_End) {
                if (pos + sizeof(SpallEndEvent) > chunk_end) goto malformed;
                SpallEndEvent ev;
                MemoryCopy(&ev, buf + pos, sizeof(ev));
                pos += sizeof(ev);
                if (ev.when > t_max) t_max = ev.when;
                if (t->depth > 0) {
                    StackFrame *sf = &t->stack[--t->depth];
                    double dur_ms = (ev.when >= sf->t0) ? (double)(ev.when - sf->t0) * ts_to_ms : 0.0;
                    ZoneStat *z = get_zone(t, sf->name);
                    if (z->calls > 0 && dur_ms > z->steady_max_ms) z->steady_max_ms = dur_ms;
                    if (z->calls == z->sample_cap)
                        z->samples = (double *)grow(z->samples, &z->sample_cap, sizeof(*z->samples));
                    z->samples[z->calls] = dur_ms;
                    z->calls++;
                    z->total_ms += dur_ms;
                    if (dur_ms > z->max_ms) z->max_ms = dur_ms;
                    if (spike_ms >= 0.0 && dur_ms >= spike_ms &&
                        (!zone_filter || cstr_find(sf->name, zone_filter))) {
                        double rel_ms = (t_min != UINT64_MAX && sf->t0 >= t_min)
                                        ? (double)(sf->t0 - t_min) * ts_to_ms : 0.0;
                        os_stdout_fmt("  t=%8.1fms  [%-14s]  %-28s  %7.2f ms%s%s\n",
                                      rel_ms, t->name, sf->name, dur_ms,
                                      sf->args[0] ? "  args=" : "", sf->args);
                    }
                }
                t->events++;
            } else if (type == SpallEventType_NameThread || type == SpallEventType_NameProcess) {
                if (pos + sizeof(SpallNameContainerEvent) > chunk_end) goto malformed;
                SpallNameContainerEvent ev;
                MemoryCopy(&ev, buf + pos, sizeof(ev));
                pos += sizeof(ev);
                if (pos + ev.name_length > chunk_end) goto malformed;
                if (type == SpallEventType_NameThread) {
                    MemoryCopy(t->name, buf + pos, ev.name_length);
                    t->name[ev.name_length] = '\0';
                } else {
                    MemoryCopy(t->proc_name, buf + pos, ev.name_length);
                    t->proc_name[ev.name_length] = '\0';
                }
                pos += ev.name_length;
            } else if (type == SpallEventType_Pad_Skip) {
                if (pos + sizeof(SpallPadSkipEvent) > chunk_end) goto malformed;
                SpallPadSkipEvent ev;
                MemoryCopy(&ev, buf + pos, sizeof(ev));
                pos += sizeof(ev);
                if (ev.size > chunk_end - pos) goto malformed;
                pos += ev.size;
            } else {
                goto malformed;
            }
        }
    }
    if (pos != fsize) goto malformed;

    double span_ms = (t_min != UINT64_MAX && t_max >= t_min) ? (double)(t_max - t_min) * ts_to_ms : 0.0;
    if (!quiet) {
        os_stdout_fmt("\n=== Spall Trace: %s (%.1f KB, %d chunks, %.1f ms span, %zu threads) ===\n",
                      path, (double)fsize / 1024.0, chunks, span_ms, g_nthreads);

        for (usize i = 0; i < g_nthreads; i++) {
            ThreadState *t = &g_threads[i];
            if (t->n_zones > 1) sort_zones_desc(t->zones, t->n_zones);
            os_stdout_fmt("\nThread [%s%s%s] (pid=%u, tid=%u, %llu events):\n",
                          t->proc_name[0] ? t->proc_name : "", t->proc_name[0] ? "/" : "",
                          t->name, t->pid, t->tid, (u64)t->events);
            os_stdout_fmt("  %-30s  %7s  %9s  %8s  %8s\n", "Zone", "Calls", "Total ms", "Avg ms", "Max ms");
            for (usize k = 0; k < t->n_zones; k++) {
                ZoneStat *z = &t->zones[k];
                if (zone_filter && !cstr_find(z->name, zone_filter)) continue;
                os_stdout_fmt("  %-30s  %7llu  %9.2f  %8.2f  %8.2f\n",
                              z->name, (u64)z->calls, z->total_ms,
                              z->calls ? z->total_ms / (double)z->calls : 0.0, z->max_ms);
            }
        }
    }

    int status = 0;
    if (budget_count > 0) {
        int failed = 0;
        for (int b = 0; b < budget_count; b++) {
            const BudgetRule *rule = &budgets[b];
            u64 total_calls = 0;
            u64 steady_calls = 0;
            double total_ms = 0.0;
            double max_ms = 0.0;
            double steady_max_ms = 0.0;
            for (usize i = 0; i < g_nthreads; i++) {
                const ThreadState *t = &g_threads[i];
                for (usize k = 0; k < t->n_zones; k++) {
                    const ZoneStat *z = &t->zones[k];
                    if (!cstr_eq(z->name, rule->zone)) continue;
                    total_calls += z->calls;
                    if (z->calls > 1) {
                        steady_calls += z->calls - 1;
                        if (z->steady_max_ms > steady_max_ms) steady_max_ms = z->steady_max_ms;
                    }
                    total_ms += z->total_ms;
                    if (z->max_ms > max_ms) max_ms = z->max_ms;
                }
            }
            if (total_calls == 0 || (rule->mode == BUDGET_STEADY_MAX && steady_calls == 0)) {
                os_stdout_fmt("FAIL budget zone=%s reason=%s budget_ms=%.2f\n",
                              rule->zone,
                              total_calls == 0 ? "missing_zone" : "need_at_least_2_calls",
                              rule->limit_ms);
                failed++;
                continue;
            }
            double avg_ms = total_ms / (double)total_calls;
            double measured = max_ms;
            const char *kind = "max_ms";
            if (rule->mode == BUDGET_AVG) {
                measured = avg_ms;
                kind = "avg_ms";
            } else if (rule->mode == BUDGET_STEADY_MAX) {
                measured = steady_max_ms;
                kind = "steady_max_ms";
            } else if (rule->mode == BUDGET_P95) {
                double *all_samples = (double *)os_mem_alloc((usize)total_calls * sizeof(double));
                usize filled = 0;
                if (all_samples) {
                    for (usize i = 0; i < g_nthreads; i++) {
                        const ThreadState *t = &g_threads[i];
                        for (usize k = 0; k < t->n_zones; k++) {
                            const ZoneStat *z = &t->zones[k];
                            if (!cstr_eq(z->name, rule->zone)) continue;
                            MemoryCopy(all_samples + filled, z->samples, (usize)z->calls * sizeof(double));
                            filled += (usize)z->calls;
                        }
                    }
                    sort_doubles_asc(all_samples, filled);
                    usize idx = (filled > 1) ? (usize)((double)(filled - 1) * 0.95) : 0;
                    measured = all_samples[idx];
                    os_mem_free(all_samples);
                }
                kind = "p95_ms";
            }
            if (measured > rule->limit_ms) {
                os_stdout_fmt("FAIL budget zone=%s %s=%.2f budget_ms=%.2f calls=%llu avg_ms=%.2f max_ms=%.2f\n",
                              rule->zone, kind, measured, rule->limit_ms,
                              (u64)total_calls, avg_ms, max_ms);
                failed++;
            } else {
                os_stdout_fmt("PASS budget zone=%s %s=%.2f budget_ms=%.2f calls=%llu avg_ms=%.2f max_ms=%.2f\n",
                              rule->zone, kind, measured, rule->limit_ms,
                              (u64)total_calls, avg_ms, max_ms);
            }
        }
        if (failed > 0) status = 2;
    }
    goto cleanup;
malformed:
    os_stderr_fmt("Malformed or truncated trace at byte %zu\n", pos);
    status = 1;
cleanup:
    for (usize i = 0; i < g_nthreads; i++) {
        for (usize k = 0; k < g_threads[i].n_zones; k++) os_mem_free(g_threads[i].zones[k].samples);
        os_mem_free(g_threads[i].stack);
        os_mem_free(g_threads[i].zones);
    }
    os_mem_free(g_threads);
    os_mem_free(buf);
    return status;
}
