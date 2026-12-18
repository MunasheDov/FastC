/* Exercise Spall profiler writer, multi-process Host+Guest attach, and bin/prof_dump. */
#define _POSIX_C_SOURCE 200809L
#include "fastc_prof.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s failed\n", __FILE__, __LINE__, #expr); \
    exit(1); \
} } while (0)

enum { WORKERS = 16 };

static void *worker(void *name) {
    fastc_prof_thread_name((const char *)name);
    fastc_prof_begin_args("worker_scope", (const char *)name);
    fastc_prof_end();
    return NULL;
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    char dir[] = "/tmp/fastc-prof-test-XXXXXX";
    CHECK(mkdtemp(dir));
    char path[512];
    snprintf(path, sizeof(path), "%s/trace.spall", dir);

    CHECK(fastc_prof_init(path));
    fastc_prof_begin("host_zone");
    for (int i = 0; i < WORKERS; i++) {
        char name[32];
        snprintf(name, sizeof(name), "worker-%02d", i);
        pthread_t th;
        CHECK(pthread_create(&th, NULL, worker, name) == 0);
        CHECK(pthread_join(th, NULL) == 0);
    }
    fastc_prof_end();
    fastc_prof_flush();

    /* Fork a child mimicking split-mode Guest attaching to the same .spall file. */
    pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        /* Fresh child process attaches to Host's trace file. */
        fastc_prof_shutdown();
        CHECK(fastc_prof_attach(path, "fastc_guest", "Guest"));
        fastc_prof_begin("guest_zone");
        fastc_prof_end();
        fastc_prof_shutdown();
        _exit(0);
    }
    int st = 0;
    CHECK(waitpid(child, &st, 0) == child && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    fastc_prof_shutdown();

    /* Run bin/prof_dump and verify Host, Guest, and all 16 worker threads appear cleanly. */
    int pfd[2];
    CHECK(pipe(pfd) == 0);
    pid_t dp = fork();
    CHECK(dp >= 0);
    if (dp == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        execl(argv[1], argv[1], path, "--spikes", "0", (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    FILE *f = fdopen(pfd[0], "r");
    CHECK(f);
    int saw_host = 0, saw_guest = 0, workers = 0;
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, "host_zone")) saw_host++;
        if (strstr(line, "guest_zone")) saw_guest++;
        if (strstr(line, "worker_scope")) workers++;
    }
    fclose(f);
    CHECK(waitpid(dp, &st, 0) == dp && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    CHECK(saw_host >= 1 && saw_guest >= 1 && workers >= WORKERS);

    /* Budget pass check (--quiet) */
    pid_t bp = fork();
    CHECK(bp >= 0);
    if (bp == 0) {
        execl(argv[1], argv[1], path, "--quiet",
              "--budget", "host_zone=5000", "--budget", "guest_zone=5000",
              "--budget-avg", "worker_scope=5000", (char *)NULL);
        _exit(127);
    }
    CHECK(waitpid(bp, &st, 0) == bp && WIFEXITED(st) && WEXITSTATUS(st) == 0);

    /* Budget failure check: missing zone must fail with exit code 2 */
    pid_t mf = fork();
    CHECK(mf >= 0);
    if (mf == 0) {
        execl(argv[1], argv[1], path, "--quiet",
              "--budget", "nonexistent_zone=100", (char *)NULL);
        _exit(127);
    }
    CHECK(waitpid(mf, &st, 0) == mf && WIFEXITED(st) && WEXITSTATUS(st) == 2);

    /* Budget failure check: impossible 0.00ms budget on host_zone must fail with exit code 2 */
    pid_t bf = fork();
    CHECK(bf >= 0);
    if (bf == 0) {
        execl(argv[1], argv[1], path, "--quiet",
              "--budget", "host_zone=0.0", (char *)NULL);
        _exit(127);
    }
    CHECK(waitpid(bf, &st, 0) == bf && WIFEXITED(st) && WEXITSTATUS(st) == 2);

    /* Steady budget requires >=2 calls on a thread; host_zone has only 1 call so must fail (exit 2). */
    pid_t sf = fork();
    CHECK(sf >= 0);
    if (sf == 0) {
        execl(argv[1], argv[1], path, "--quiet",
              "--budget-steady", "host_zone=5000", (char *)NULL);
        _exit(127);
    }
    CHECK(waitpid(sf, &st, 0) == sf && WIFEXITED(st) && WEXITSTATUS(st) == 2);

    unlink(path);
    rmdir(dir);
    puts("prof_test: Host+Guest unified trace + workers + budgets OK");
    return 0;
}
