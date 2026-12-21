#include "test_api.h"
#include "os.h"

static char root[512];
static char library[512];
static char extra[512];
static char socket_path[512];
static char ini[512];
static i64 owner;

static i64 launch(b32 single, const char *frames, b32 forward) {
    const char *args[12] = {"bin/musicplayer", "--headless", "--dir", library};
    i32 n = 4;
    if (single) args[n++] = "--single-instance";
    if (frames) {
        args[n++] = "--frames";
        args[n++] = frames;
    }
    if (forward) args[n++] = extra;
    args[n] = NULL;
    char error[256];
    return os_child_spawn(args, NULL, NULL, NULL, error, sizeof(error));
}

static b32 run(b32 single, const char *frames, b32 forward) {
    i64 pid = launch(single, frames, forward);
    if (pid <= 0) return 0;
    for (i32 n = 0; n < 1000; n++) {
        i32 status = 0;
        if (os_child_try_reap(pid, &status)) return os_child_status_ok(status);
        os_sleep_ms(5);
    }
    os_child_terminate(pid, 1);
    i32 status = 0;
    (void)os_child_wait(pid, &status);
    return 0;
}

static b32 queued(void) {
    for (i32 i = 0; i < 200; i++) {
        char text[16384];
        usize length = 0;
        b32 truncated = 0;
        if (os_file_read_prefix(ini, text, sizeof(text) - 1, &length, &truncated)) {
            text[length] = '\0';
            if (cstr_find(text, "\nplay\t2\t0\t") && cstr_find(text, "pl\t") &&
                cstr_find(text, "01_first.wav") && cstr_find(text, "02_second.wav")) {
                return 1;
            }
        }
        os_sleep_ms(10);
    }
    return 0;
}

static b32 alive(void) {
    if (owner > 0 && !os_child_try_reap(owner, NULL)) return 1;
    owner = 0;
    return 0;
}

#define REQUIRE(expr) do { if (!(expr)) return #expr; } while (0)
static const char *exercise(void) {
    if (cstr_fmt(library, sizeof(library), "%s/library", root) >= sizeof(library)) return "library path";
    if (cstr_fmt(extra, sizeof(extra), "%s/extra", root) >= sizeof(extra)) return "extra path";
    if (cstr_fmt(ini, sizeof(ini), "%s/musicplayer/state.ini", root) >= sizeof(ini)) return "ini path";
    REQUIRE(session_wavs(library, "lib", "track"));
    REQUIRE(session_wavs(extra, "02_second", "01_first"));
    REQUIRE(os_env_set("HOME", root));
    REQUIRE(os_env_set("XDG_CONFIG_HOME", root));
    REQUIRE(os_env_set("XDG_CACHE_HOME", root));
    REQUIRE(os_env_set("XDG_STATE_HOME", root));
    REQUIRE(os_env_set("MUSICPLAYER_DIR", library));
    REQUIRE(os_env_set("FASTC_NO_UPDATE_CHECK", "1"));
    REQUIRE(os_env_set("FASTC_AUDIO", "null"));
    REQUIRE(run(0, "8", 0));
    REQUIRE(run(0, "60", 1));
    REQUIRE(queued());
    char handoff[512];
    if (cstr_fmt(handoff, sizeof(handoff), "%s/handoff", root) >= sizeof(handoff)) return "handoff path";
    REQUIRE(os_dir_ensure(handoff));
    REQUIRE(os_env_set("XDG_STATE_HOME", handoff));
    if (cstr_fmt(socket_path, sizeof(socket_path), "%s/handoff/musicplayer/instance.sock", root) >=
        sizeof(socket_path)) {
        return "socket path";
    }
    if (cstr_fmt(ini, sizeof(ini), "%s/handoff/musicplayer/state.ini", root) >= sizeof(ini)) {
        return "handoff ini path";
    }
    owner = launch(1, NULL, 0);
    for (i32 n = 0; n < 400 && !os_file_exists(socket_path) && alive(); n++) os_sleep_ms(5);
    REQUIRE(alive() && os_file_exists(socket_path));
    REQUIRE(run(1, "2", 1));
    REQUIRE(queued() && alive());
    REQUIRE(run(1, "2", 0) && alive());
    os_child_terminate(owner, 1);
    i32 status = 0;
    REQUIRE(os_child_wait(owner, &status));
    owner = 0;
    REQUIRE(os_file_exists(socket_path));
    REQUIRE(run(1, "2", 0));
    REQUIRE(!os_file_exists(socket_path));
    return NULL;
}

int main(void) {
    if (!os_temp_dir_create("fc-player", root, sizeof(root))) return 1;
    const char *error = exercise();
    if (owner > 0) {
        os_child_terminate(owner, 1);
        i32 status = 0;
        (void)os_child_wait(owner, &status);
    }
    session_remove_root(root);
    if (error) os_stderr_fmt("musicplayer.standalone failed: %s\n", error);
    return error != NULL;
}
