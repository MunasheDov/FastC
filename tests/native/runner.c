/* Test executable entry point: CLI, diagnostics and protocol assertions. */
#include "test_api.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *id;
    const char *app;
    b32 (*run)(void);
} Scenario;

static b32 scan_cache(void);

static const Scenario cases[] = {
    {"musicplayer.scan-cache", "musicplayer", scan_cache},
    {"demo.restore", "demo", scenario_restore},
    {"musicplayer.import", "musicplayer", scenario_import},
    {"musicplayer.clock", "musicplayer", scenario_clock},
    {"musicplayer.no-audio", "musicplayer", scenario_no_audio},
    {"demo.counter", "demo", scenario_demo},
    {"musicplayer.font-cancel", "musicplayer", scenario_musicplayer},
};
enum { CASES = sizeof(cases) / sizeof(cases[0]) };
static i32 requests, generation, tick;

b32 expect_reply(const char *cmd, const char *expected, const char *file, i32 line) {
    const char *reply = session_request(cmd);
    requests++;
    if (reply && !strncmp(reply, "OK", 2) && strstr(reply, expected)) {
        if (!strcmp(cmd, "reload force")) generation++;
        if (!strcmp(cmd, "step 1")) tick++;
        return 1;
    }
    fprintf(stderr, "%s:%d gen=%d step=%d request=%d %s expected=[%s] actual=[%.512s]\n",
            file, line, generation, tick, requests, cmd, expected, reply ? reply : "transport failed or timed out");
    return 0;
}

static b32 healthy(void) {
    char marker[96];
    snprintf(marker, sizeof(marker), "guest_alive=1 gen=%d overlay=0 ", generation);
    CHECK("status", marker);
    return 1;
}

static b32 scan_phase(const char *root, b32 warm) {
    u64 begin = session_us();
    if (!session_start("musicplayer", 0, 0, root)) return 0;
    u64 visible = 0;
    for (i32 i = 0; i < (warm ? 40 : 160); i++) {
        CHECK("step 2", "OK steps=2 ");
        const char *text = session_request("dump layout text");
        requests++;
        if (!text || strncmp(text, "OK", 2)) return 0;
        u64 elapsed = session_us() - begin;
        if (!visible && strstr(text, "Music (500 ")) visible = elapsed;
        if (strstr(text, "Music (500 · 24:") || strstr(text, "Music (500 · 25:")) {
            fprintf(stderr, "scan warm=%d visible_us=%llu complete_us=%llu\n", warm, visible, elapsed);
            if (!warm) CHECK("audit layout", "issues=0");
            return healthy() && (warm ? elapsed < 1000000 : visible && visible < 1500000);
        }
    }
    fprintf(stderr, "scan timed out: warm=%d visible_us=%llu\n", warm, visible);
    return 0;
}

static b32 scan_cache(void) {
    char root[] = "/tmp/fastc-scan-XXXXXX";
    generation = 1;
    tick = 0;
    b32 ok = session_mp3_library(root) && scan_phase(root, 0) && session_stop() &&
             session_has_cache(root) && scan_phase(root, 1);
    if (!session_stop()) ok = 0;
    session_remove_root(root);
    return ok;
}

static b32 execute(const Scenario *test, i32 repeat, i32 seed) {
    b32 clocked = test->run == scenario_clock;
    b32 ok = 1;
    u64 setup = 0;
    i32 trial = 0;
    for (; ok && trial < repeat; trial++) {
        if (trial && test->run == scenario_import && !session_stop()) return 0;
        if (test->run != scan_cache && (!trial || test->run == scenario_import)) {
            u64 begin = session_us();
            generation = 1;
            tick = 0;
            requests = 0;
            ok = session_start(test->app, test->run == scenario_no_audio, clocked || test->run == scenario_import, NULL) &&
                 expect_reply("step 1", "OK steps=1 ", __FILE__, __LINE__) && healthy();
            setup = session_us() - begin;
        }
        u64 start = session_us();
        i32 before = requests;
        ok = ok && test->run() && (test->run == scan_cache || healthy());
        u64 elapsed = session_us() - start;
        printf("{\"id\":\"%s\",\"trial\":%d,\"ok\":%d,\"setup_us\":%llu,\"run_us\":%llu,\"requests\":%d}\n",
               test->id, trial + 1, ok, setup,
               elapsed, requests - before);
    }
    if (!session_stop()) ok = 0;
    if (!ok) fprintf(stderr, "fixture=%s replay: bin/fc_scenarios --id %s --seed %d --repeat %d\n",
                     test->app, test->id, seed, trial ? trial : 1);
    return ok;
}

int main(int argc, char **argv) {
    const char *id = NULL;
    const char *group = NULL;
    i32 repeat = 1;
    i32 seed = 0;
    b32 list = 0;
    for (i32 i = 1; i < argc && i < 16; ++i) {
        const char *arg = argv[i];
        if (!strcmp(arg, "--list")) list = 1;
        else if (++i >= argc) return 2;
        else if (!strcmp(arg, "--id")) id = argv[i];
        else if (!strcmp(arg, "--group")) group = argv[i];
        else {
            char *end;
            i64 value = strtol(argv[i], &end, 10);
            if (*end || end == argv[i] || value < 0 || value > 2147483647) return 2;
            if (!strcmp(arg, "--seed")) seed = (i32)value;
            else if (!strcmp(arg, "--repeat") && value && value <= 1000) repeat = (i32)value;
            else return 2;
        }
    }
    if (argc > 16) return 2;
    for (i32 i = 0; i < CASES; i++) {
        for (i32 j = 0; j < i; j++) {
            if (!strcmp(cases[i].id, cases[j].id)) return 2;
        }
    }
    i32 count = 0;
    for (i32 i = 0; i < CASES; ++i) {
        const Scenario *test = &cases[(i + seed % CASES) % CASES];
        if (id && strcmp(id, test->id)) continue;
        if (group && strcmp(group, test->app)) continue;
        if (list) puts(test->id);
        else if (!execute(test, repeat, seed)) return 1;
        count++;
    }
    if (!count) fprintf(stderr, "No scenarios selected; use --list\n");
    return count ? 0 : 2;
}
