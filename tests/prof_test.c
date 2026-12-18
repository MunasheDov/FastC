/* Exercise Spall profiler writer, multi-process Host+Guest attach, and bin/prof_dump. */
#define _POSIX_C_SOURCE 200809L
#include "os.h"
#include "fastc_prof.h"

#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
    os_stderr_fmt("%s:%d: %s failed\n", __FILE__, __LINE__, #expr); \
    _exit(1); \
} } while (0)

enum { WORKERS = 16 };

static void worker(void *name) {
    fastc_prof_thread_name((const char *)name);
    fastc_prof_begin_args("worker_scope", (const char *)name);
    fastc_prof_end();
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    char dir[256];
    cstr_fmt(dir, sizeof(dir), "/tmp/fastc-prof-test-%llu", os_pid());
    CHECK(os_dir_ensure(dir));
    char path[512];
    cstr_fmt(path, sizeof(path), "%s/trace.spall", dir);

    CHECK(fastc_prof_init(path));
    fastc_prof_begin("host_zone");
    for (int i = 0; i < WORKERS; i++) {
        char name[32];
        cstr_fmt(name, sizeof(name), "worker-%02d", i);
        OsThread *th = os_thread_spawn(worker, name);
        CHECK(th != NULL);
        os_thread_join(th);
    }
    fastc_prof_end();
    fastc_prof_flush();

    /* Fork a child mimicking split-mode Guest attaching to the same .spall file. */
    pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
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
    {
        const char *cmd[] = { argv[1], path, "--spikes", "0", NULL };
        u8 *out = NULL;
        usize out_len = 0;
        i32 code = -1;
        CHECK(os_exec_capture(NULL, cmd, NULL, 5000, 1024 * 1024, &out, &out_len, &code));
        CHECK(code == 0 && out != NULL);
        int saw_host = 0, saw_guest = 0, workers = 0;
        s8 rem = s8_from_parts(out, (isize)out_len);
        while (rem.len > 0) {
            s8_cut_result ln = s8_cut(rem, '\n');
            rem = ln.tail;
            if (s8_find(ln.head, s8_lit("host_zone")) >= 0) saw_host++;
            if (s8_find(ln.head, s8_lit("guest_zone")) >= 0) saw_guest++;
            if (s8_find(ln.head, s8_lit("worker_scope")) >= 0) workers++;
        }
        os_mem_free(out);
        CHECK(saw_host >= 1 && saw_guest >= 1 && workers >= WORKERS);
    }

    /* Budget pass check (--quiet) */
    {
        const char *cmd[] = {
            argv[1], path, "--quiet",
            "--budget", "host_zone=5000", "--budget", "guest_zone=5000",
            "--budget-avg", "worker_scope=5000", NULL
        };
        i32 code = -1;
        CHECK(os_exec_capture(NULL, cmd, NULL, 5000, 64 * 1024, NULL, NULL, &code));
        CHECK(code == 0);
    }

    /* Budget failure check: missing zone must fail with exit code 2 */
    {
        const char *cmd[] = {
            argv[1], path, "--quiet",
            "--budget", "nonexistent_zone=100", NULL
        };
        i32 code = -1;
        CHECK(os_exec_capture(NULL, cmd, NULL, 5000, 64 * 1024, NULL, NULL, &code));
        CHECK(code == 2);
    }

    /* Budget failure check: impossible 0.00ms budget on host_zone must fail with exit code 2 */
    {
        const char *cmd[] = {
            argv[1], path, "--quiet",
            "--budget", "host_zone=0.0", NULL
        };
        i32 code = -1;
        CHECK(os_exec_capture(NULL, cmd, NULL, 5000, 64 * 1024, NULL, NULL, &code));
        CHECK(code == 2);
    }

    /* Steady budget requires >=2 calls on a thread; host_zone has only 1 call so must fail (exit 2). */
    {
        const char *cmd[] = {
            argv[1], path, "--quiet",
            "--budget-steady", "host_zone=5000", NULL
        };
        i32 code = -1;
        CHECK(os_exec_capture(NULL, cmd, NULL, 5000, 64 * 1024, NULL, NULL, &code));
        CHECK(code == 2);
    }

    os_file_remove(path);
    rmdir(dir);
    os_stdout_fmt("prof_test: Host+Guest unified trace + workers + budgets OK\n");
    return 0;
}
