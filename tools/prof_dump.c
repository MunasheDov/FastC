/*
 * tools/prof_dump.c — Zero-dependency CLI inspector and latency gate for .spall v3 traces.
 *
 * Usage:
 *   bin/prof_dump <trace.spall> [--spikes <ms>] [--zone <substr>]
 *                 [--budget <zone>=<max_ms>] [--budget-steady <zone>=<max_ms>]
 *                 [--budget-avg <zone>=<avg_ms>] [--quiet]
 */
#include "spall.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { BUDGET_MAX = 64 };
enum { BUDGET_MAX_ALL = 0, BUDGET_AVG = 1, BUDGET_STEADY_MAX = 2, BUDGET_P95 = 3 };

typedef struct {
    char   zone[256];
    double limit_ms;
    int    mode;
} BudgetRule;

typedef struct {
    char     name[256];
    uint64_t calls;
    double   total_ms;
    double   max_ms;
    double   steady_max_ms;
    double  *samples;
    size_t   sample_cap;
} ZoneStat;

typedef struct {
    char     name[256];
    char     args[256];
    uint64_t t0;
} StackFrame;

typedef struct {
    uint32_t    pid;
    uint32_t    tid;
    char        proc_name[256];
    char        name[256];
    StackFrame *stack;
    size_t      depth, stack_cap;
    ZoneStat   *zones;
    size_t      n_zones, zone_cap;
    uint64_t    events;
} ThreadState;

static ThreadState *g_threads;
static size_t g_nthreads, g_thread_cap;

static void *grow(void *data, size_t *cap, size_t stride) {
    size_t n = *cap ? 2 * *cap : 4;
    void *p = n <= SIZE_MAX / stride ? realloc(data, n * stride) : NULL;
    if (!p) {
        fprintf(stderr, "Cannot allocate trace statistics\n");
        exit(1);
    }
    *cap = n;
    return p;
}

static ThreadState *get_thread(uint32_t pid, uint32_t tid) {
    for (size_t i = 0; i < g_nthreads; i++) {
        if (g_threads[i].pid == pid && g_threads[i].tid == tid) return &g_threads[i];
    }
    if (g_nthreads == g_thread_cap)
        g_threads = (ThreadState *)grow(g_threads, &g_thread_cap, sizeof(*g_threads));
    ThreadState *t = &g_threads[g_nthreads++];
    memset(t, 0, sizeof(*t));
    t->pid = pid;
    t->tid = tid;
    snprintf(t->name, sizeof(t->name), "tid-%u", tid);
    return t;
}

static ZoneStat *get_zone(ThreadState *t, const char *name) {
    for (size_t i = 0; i < t->n_zones; i++) {
        if (strcmp(t->zones[i].name, name) == 0) return &t->zones[i];
    }
    if (t->n_zones == t->zone_cap)
        t->zones = (ZoneStat *)grow(t->zones, &t->zone_cap, sizeof(*t->zones));
    ZoneStat *z = &t->zones[t->n_zones++];
    memset(z, 0, sizeof(*z));
    snprintf(z->name, sizeof(z->name), "%s", name);
    return z;
}

static int cmp_double_asc(const void *a, const void *b) {
    double da = *(const double *)a;
    double db = *(const double *)b;
    if (da < db) return -1;
    if (da > db) return 1;
    return 0;
}

static int cmp_zone_total(const void *a, const void *b) {
    const ZoneStat *za = (const ZoneStat *)a;
    const ZoneStat *zb = (const ZoneStat *)b;
    if (zb->total_ms > za->total_ms) return 1;
    if (zb->total_ms < za->total_ms) return -1;
    return 0;
}

static int parse_budget_rule(const char *spec, int mode, BudgetRule *out) {
    const char *eq = strchr(spec, '=');
    if (!eq || eq == spec || !eq[1]) return 0;
    size_t name_len = (size_t)(eq - spec);
    if (name_len >= sizeof(out->zone)) return 0;
    char *end = NULL;
    double value = strtod(eq + 1, &end);
    if (!end || *end != '\0' || value < 0.0) return 0;
    memcpy(out->zone, spec, name_len);
    out->zone[name_len] = '\0';
    out->limit_ms = value;
    out->mode = mode;
    return 1;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <trace.spall> [--spikes <ms>] [--zone <substr>] [--budget <zone>=<max_ms>] [--budget-steady <zone>=<max_ms>] [--budget-avg <zone>=<avg_ms>] [--quiet]\n", argv[0]);
        return 1;
    }
    const char *path = argv[1];
    double spike_ms = -1.0;
    const char *zone_filter = NULL;
    int quiet = 0;
    BudgetRule budgets[BUDGET_MAX];
    int budget_count = 0;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--spikes") == 0 && i + 1 < argc) {
            spike_ms = atof(argv[++i]);
        } else if (strcmp(argv[i], "--zone") == 0 && i + 1 < argc) {
            zone_filter = argv[++i];
        } else if (strcmp(argv[i], "--quiet") == 0) {
            quiet = 1;
        } else if ((strcmp(argv[i], "--budget") == 0 ||
                    strcmp(argv[i], "--budget-avg") == 0 ||
                    strcmp(argv[i], "--budget-steady") == 0 ||
                    strcmp(argv[i], "--budget-p95") == 0) && i + 1 < argc) {
            int mode = BUDGET_MAX_ALL;
            if (strcmp(argv[i], "--budget-avg") == 0) mode = BUDGET_AVG;
            else if (strcmp(argv[i], "--budget-steady") == 0) mode = BUDGET_STEADY_MAX;
            else if (strcmp(argv[i], "--budget-p95") == 0) mode = BUDGET_P95;
            if (budget_count >= BUDGET_MAX) {
                fprintf(stderr, "Too many --budget rules (max %d)\n", BUDGET_MAX);
                return 1;
            }
            if (!parse_budget_rule(argv[++i], mode, &budgets[budget_count])) {
                fprintf(stderr, "Invalid budget spec: %s (expected zone=ms)\n", argv[i]);
                return 1;
            }
            budget_count++;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            return 1;
        }
    }

    FILE *f = fopen(path, "rb");
    if (!f) {
        perror("fopen");
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long fsize = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (fsize < (long)sizeof(SpallHeader)) {
        fprintf(stderr, "File too small to be a .spall trace (%ld bytes)\n", fsize);
        fclose(f);
        return 1;
    }

    uint8_t *buf = (uint8_t *)malloc((size_t)fsize);
    if (!buf || fread(buf, 1, (size_t)fsize, f) != (size_t)fsize) {
        fprintf(stderr, "Failed to read %s\n", path);
        free(buf);
        fclose(f);
        return 1;
    }
    fclose(f);

    SpallHeader hdr;
    memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.magic_header != 0x0BADF00D || hdr.version != 3) {
        fprintf(stderr, "Unsupported .spall header: magic=0x%llx version=%llu\n",
                (unsigned long long)hdr.magic_header, (unsigned long long)hdr.version);
        free(buf);
        return 1;
    }
    double ts_to_ms = hdr.timestamp_unit * 1e-6;

    uint64_t t_min = UINT64_MAX, t_max = 0;
    size_t pos = sizeof(SpallHeader);
    int chunks = 0;

    if (spike_ms >= 0.0) {
        printf("=== Spikes >= %.2f ms in %s ===\n", spike_ms, path);
    }

    while (pos + sizeof(SpallBufferHeader) <= (size_t)fsize) {
        SpallBufferHeader bh;
        memcpy(&bh, buf + pos, sizeof(bh));
        pos += sizeof(bh);
        if (pos + bh.size > (size_t)fsize) goto malformed;
        size_t chunk_end = pos + bh.size;
        chunks++;

        ThreadState *t = get_thread(bh.pid, bh.tid);
        while (pos < chunk_end) {
            uint8_t type = buf[pos];
            if (type == SpallEventType_Begin) {
                if (pos + sizeof(SpallBeginEvent) > chunk_end) goto malformed;
                SpallBeginEvent ev;
                memcpy(&ev, buf + pos, sizeof(ev));
                pos += sizeof(ev);
                if (pos + ev.name_length + ev.args_length > chunk_end) goto malformed;
                if (ev.when < t_min) t_min = ev.when;
                if (ev.when > t_max) t_max = ev.when;
                if (t->depth == t->stack_cap)
                    t->stack = (StackFrame *)grow(t->stack, &t->stack_cap, sizeof(*t->stack));
                StackFrame *sf = &t->stack[t->depth++];
                memcpy(sf->name, buf + pos, ev.name_length);
                sf->name[ev.name_length] = '\0';
                memcpy(sf->args, buf + pos + ev.name_length, ev.args_length);
                sf->args[ev.args_length] = '\0';
                sf->t0 = ev.when;
                pos += ev.name_length + ev.args_length;
                t->events++;
            } else if (type == SpallEventType_End) {
                if (pos + sizeof(SpallEndEvent) > chunk_end) goto malformed;
                SpallEndEvent ev;
                memcpy(&ev, buf + pos, sizeof(ev));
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
                        (!zone_filter || strstr(sf->name, zone_filter))) {
                        double rel_ms = (t_min != UINT64_MAX && sf->t0 >= t_min)
                                        ? (double)(sf->t0 - t_min) * ts_to_ms : 0.0;
                        printf("  t=%8.1fms  [%-14s]  %-28s  %7.2f ms%s%s\n",
                               rel_ms, t->name, sf->name, dur_ms,
                               sf->args[0] ? "  args=" : "", sf->args);
                    }
                }
                t->events++;
            } else if (type == SpallEventType_NameThread || type == SpallEventType_NameProcess) {
                if (pos + sizeof(SpallNameContainerEvent) > chunk_end) goto malformed;
                SpallNameContainerEvent ev;
                memcpy(&ev, buf + pos, sizeof(ev));
                pos += sizeof(ev);
                if (pos + ev.name_length > chunk_end) goto malformed;
                if (type == SpallEventType_NameThread) {
                    memcpy(t->name, buf + pos, ev.name_length);
                    t->name[ev.name_length] = '\0';
                } else {
                    memcpy(t->proc_name, buf + pos, ev.name_length);
                    t->proc_name[ev.name_length] = '\0';
                }
                pos += ev.name_length;
            } else if (type == SpallEventType_Pad_Skip) {
                if (pos + sizeof(SpallPadSkipEvent) > chunk_end) goto malformed;
                SpallPadSkipEvent ev;
                memcpy(&ev, buf + pos, sizeof(ev));
                pos += sizeof(ev);
                if (ev.size > chunk_end - pos) goto malformed;
                pos += ev.size;
            } else {
                goto malformed;
            }
        }
    }
    if (pos != (size_t)fsize) goto malformed;

    double span_ms = (t_min != UINT64_MAX && t_max >= t_min) ? (double)(t_max - t_min) * ts_to_ms : 0.0;
    if (!quiet) {
        printf("\n=== Spall Trace: %s (%.1f KB, %d chunks, %.1f ms span, %zu threads) ===\n",
               path, (double)fsize / 1024.0, chunks, span_ms, g_nthreads);

        for (size_t i = 0; i < g_nthreads; i++) {
            ThreadState *t = &g_threads[i];
            if (t->n_zones > 1) qsort(t->zones, t->n_zones, sizeof(ZoneStat), cmp_zone_total);
            printf("\nThread [%s%s%s] (pid=%u, tid=%u, %llu events):\n",
                   t->proc_name[0] ? t->proc_name : "", t->proc_name[0] ? "/" : "",
                   t->name, t->pid, t->tid, (unsigned long long)t->events);
            printf("  %-30s  %7s  %9s  %8s  %8s\n", "Zone", "Calls", "Total ms", "Avg ms", "Max ms");
            for (size_t k = 0; k < t->n_zones; k++) {
                ZoneStat *z = &t->zones[k];
                if (zone_filter && !strstr(z->name, zone_filter)) continue;
                printf("  %-30s  %7llu  %9.2f  %8.2f  %8.2f\n",
                       z->name, (unsigned long long)z->calls, z->total_ms,
                       z->calls ? z->total_ms / (double)z->calls : 0.0, z->max_ms);
            }
        }
    }

    int status = 0;
    if (budget_count > 0) {
        int failed = 0;
        for (int b = 0; b < budget_count; b++) {
            const BudgetRule *rule = &budgets[b];
            uint64_t total_calls = 0;
            uint64_t steady_calls = 0;
            double total_ms = 0.0;
            double max_ms = 0.0;
            double steady_max_ms = 0.0;
            for (size_t i = 0; i < g_nthreads; i++) {
                const ThreadState *t = &g_threads[i];
                for (size_t k = 0; k < t->n_zones; k++) {
                    const ZoneStat *z = &t->zones[k];
                    if (strcmp(z->name, rule->zone) != 0) continue;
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
                printf("FAIL budget zone=%s reason=%s budget_ms=%.2f\n",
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
                double *all_samples = (double *)malloc((size_t)total_calls * sizeof(double));
                size_t filled = 0;
                if (all_samples) {
                    for (size_t i = 0; i < g_nthreads; i++) {
                        const ThreadState *t = &g_threads[i];
                        for (size_t k = 0; k < t->n_zones; k++) {
                            const ZoneStat *z = &t->zones[k];
                            if (strcmp(z->name, rule->zone) != 0) continue;
                            memcpy(all_samples + filled, z->samples, (size_t)z->calls * sizeof(double));
                            filled += (size_t)z->calls;
                        }
                    }
                    qsort(all_samples, filled, sizeof(double), cmp_double_asc);
                    size_t idx = (filled > 1) ? (size_t)((double)(filled - 1) * 0.95) : 0;
                    measured = all_samples[idx];
                    free(all_samples);
                }
                kind = "p95_ms";
            }
            if (measured > rule->limit_ms) {
                printf("FAIL budget zone=%s %s=%.2f budget_ms=%.2f calls=%llu avg_ms=%.2f max_ms=%.2f\n",
                       rule->zone, kind, measured, rule->limit_ms,
                       (unsigned long long)total_calls, avg_ms, max_ms);
                failed++;
            } else {
                printf("PASS budget zone=%s %s=%.2f budget_ms=%.2f calls=%llu avg_ms=%.2f max_ms=%.2f\n",
                       rule->zone, kind, measured, rule->limit_ms,
                       (unsigned long long)total_calls, avg_ms, max_ms);
            }
        }
        if (failed > 0) status = 2;
    }
    goto cleanup;
malformed:
    fprintf(stderr, "Malformed or truncated trace at byte %zu\n", pos);
    status = 1;
cleanup:
    for (size_t i = 0; i < g_nthreads; i++) {
        for (size_t k = 0; k < g_threads[i].n_zones; k++) free(g_threads[i].zones[k].samples);
        free(g_threads[i].stack);
        free(g_threads[i].zones);
    }
    free(g_threads);
    free(buf);
    return status;
}
