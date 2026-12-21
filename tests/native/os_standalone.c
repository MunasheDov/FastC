#define _POSIX_C_SOURCE 200809L
#include "test_api.h"
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static char root[] = "/tmp/fc-player-XXXXXX";
static char library[128], extra[128], socket_path[128], ini[128];
static pid_t owner;

static pid_t launch(b32 single, const char *frames, b32 forward) {
    pid_t pid = fork();
    if (pid) return pid;
    const char *args[12] = {"bin/musicplayer", "--headless", "--dir", library};
    i32 n = 4;
    if (single) args[n++] = "--single-instance";
    if (frames) {
        args[n++] = "--frames";
        args[n++] = frames;
    }
    if (forward) args[n++] = extra;
    execv(args[0], (char *const *)args);
    _exit(127);
}

static b32 run(b32 single, const char *frames, b32 forward) {
    pid_t pid = launch(single, frames, forward);
    if (pid <= 0) return 0;
    for (i32 n = 0; n < 1000; n++) {
        int status;
        if (waitpid(pid, &status, WNOHANG) == pid) return WIFEXITED(status) && !WEXITSTATUS(status);
        poll(NULL, 0, 5);
    }
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
    return 0;
}

static b32 queued(void) {
    for (i32 i = 0; i < 200; i++) {
        FILE *f = fopen(ini, "rb");
        if (f) {
            char text[16384];
            text[fread(text, 1, sizeof text - 1, f)] = 0;
            fclose(f);
            if (strstr(text, "\nplay\t2\t0\t") && strstr(text, "pl\t") &&
                strstr(text, "01_first.wav") && strstr(text, "02_second.wav")) return 1;
        }
        poll(NULL, 0, 10);
    }
    return 0;
}

static b32 alive(void) {
    if (owner > 0 && waitpid(owner, NULL, WNOHANG) == 0) return 1;
    owner = 0;
    return 0;
}

#define REQUIRE(expr) do { if (!(expr)) return #expr; } while (0)
static const char *exercise(void) {
    snprintf(library, sizeof library, "%s/library", root);
    snprintf(extra, sizeof extra, "%s/extra", root);
    snprintf(ini, sizeof ini, "%s/musicplayer/state.ini", root);
    REQUIRE(session_wavs(library, "lib", "track"));
    REQUIRE(session_wavs(extra, "02_second", "01_first"));
    REQUIRE(!setenv("HOME", root, 1));
    REQUIRE(!setenv("XDG_CONFIG_HOME", root, 1));
    REQUIRE(!setenv("XDG_CACHE_HOME", root, 1));
    REQUIRE(!setenv("XDG_STATE_HOME", root, 1));
    REQUIRE(!setenv("MUSICPLAYER_DIR", library, 1));
    REQUIRE(!setenv("FASTC_NO_UPDATE_CHECK", "1", 1));
    REQUIRE(!setenv("FASTC_AUDIO", "null", 1));
    REQUIRE(run(0, "8", 0));
    REQUIRE(run(0, "60", 1));
    REQUIRE(queued());
    char handoff[128];
    snprintf(handoff, sizeof handoff, "%s/handoff", root);
    REQUIRE(!mkdir(handoff, 0700));
    REQUIRE(!setenv("XDG_STATE_HOME", handoff, 1));
    snprintf(socket_path, sizeof socket_path, "%s/handoff/musicplayer/instance.sock", root);
    snprintf(ini, sizeof ini, "%s/handoff/musicplayer/state.ini", root);
    owner = launch(1, NULL, 0);
    for (i32 n = 0; n < 400 && access(socket_path, F_OK) && alive(); n++) poll(NULL, 0, 5);
    REQUIRE(alive() && !access(socket_path, F_OK));
    REQUIRE(run(1, "2", 1));
    REQUIRE(queued() && alive());
    REQUIRE(run(1, "2", 0) && alive());
    REQUIRE(!kill(owner, SIGKILL));
    REQUIRE(waitpid(owner, NULL, 0) == owner);
    owner = 0;
    REQUIRE(!access(socket_path, F_OK));
    REQUIRE(run(1, "2", 0));
    REQUIRE(access(socket_path, F_OK) != 0);
    return NULL;
}

int main(void) {
    if (!mkdtemp(root)) return 1;
    const char *error = exercise();
    if (owner > 0) {
        kill(owner, SIGKILL);
        waitpid(owner, NULL, 0);
    }
    session_remove_root(root);
    if (error) fprintf(stderr, "musicplayer.standalone failed: %s\n", error);
    return error != NULL;
}
