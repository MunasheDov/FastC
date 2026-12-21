#define _POSIX_C_SOURCE 200809L
#include "test_api.h"
#include "pcm.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SESSION_MS 5000
#define SESSION_CAP 65536

typedef struct Session {
    pid_t pid;
    int input;
    int output;
    char root[256];
    char response[SESSION_CAP];
    usize response_len;
    b32 live;
} Session;

static Session session;

const char *session_root(void) {
    return session.root;
}

static u64 now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000ULL + (u64)ts.tv_nsec / 1000ULL;
}

void session_remove_root(char *root) {
    char command[512];
    if (!root[0]) return;
    (void)snprintf(command, sizeof(command), "rm -rf -- '%s'", root);
    (void)system(command);
    root[0] = '\0';
}

static void kill_child(void) {
    if (session.pid <= 0) return;
    (void)kill(-session.pid, SIGKILL);
    (void)kill(session.pid, SIGKILL);
    for (i32 tries = 0; tries < 50; ++tries) {
        if (waitpid(session.pid, NULL, WNOHANG) == session.pid) break;
        (void)poll(NULL, 0, 10);
    }
    (void)waitpid(session.pid, NULL, 0);
    session.pid = 0;
}

static void fail_session(void) {
    if (session.input >= 0) close(session.input);
    if (session.output >= 0) close(session.output);
    session.input = -1;
    session.output = -1;
    kill_child();
    session_remove_root(session.root);
    session.live = 0;
}

static b32 wait_fd(int fd, short events, u64 deadline) {
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = events;
    pfd.revents = 0;
    u64 now = now_us();
    if (now >= deadline) return 0;
    u64 left = deadline - now;
    int timeout = (int)(left / 1000ULL);
    if (timeout < 1) timeout = 1;
    if (timeout > SESSION_MS) timeout = SESSION_MS;
    return poll(&pfd, 1, timeout) > 0 && (pfd.revents & events) != 0;
}

static b32 send_all(const char *text, u64 deadline) {
    usize length = strlen(text);
    usize sent = 0;
    for (i32 n = 0; n < SESSION_CAP && sent < length; n++) {
        if (!wait_fd(session.input, POLLOUT, deadline)) return 0;
        isize count = write(session.input, text + sent, length - sent);
        if (count > 0) sent += (usize)count;
        else if (count < 0 && errno != EINTR && errno != EAGAIN) return 0;
    }
    return sent == length;
}

static b32 got_end(void) {
    return session.response_len >= 5 &&
           memcmp(session.response + session.response_len - 5, "\nEND\n", 5) == 0;
}

static b32 read_reply(u64 deadline) {
    session.response_len = 0;
    for (i32 n = 0; n < SESSION_CAP && session.response_len + 1 < SESSION_CAP; n++) {
        if (!wait_fd(session.output, POLLIN, deadline)) return 0;
        isize count = read(session.output, session.response + session.response_len,
                             SESSION_CAP - session.response_len - 1);
        if (count > 0) {
            session.response_len += (usize)count;
            session.response[session.response_len] = '\0';
            if (got_end()) return 1;
        } else if (count == 0) {
            return 0;
        } else if (errno != EINTR && errno != EAGAIN) {
            return 0;
        }
    }
    return 0;
}

b32 session_wavs(const char *dir, const char *first, const char *second) {
    enum { RATE = 48000, FRAMES = RATE * 8, BYTES = FRAMES * 4 };
    static u8 pcm[BYTES];
    _Static_assert(FRAMES <= PCM_LIMIT, "clock fixture exceeds fc_pcm capacity");
    u8 header[44] = "RIFF\0\0\0\0WAVEfmt \020\0\0\0\1\0\2\0"
                    "\0\0\0\0\0\0\0\0\4\0\020\0data";
    for (u32 i = 0; i < 4; ++i) {
        header[4 + i] = (u8)((36 + BYTES) >> (8 * i));
        header[24 + i] = (u8)(RATE >> (8 * i));
        header[28 + i] = (u8)((RATE * 4) >> (8 * i));
        header[40 + i] = (u8)(BYTES >> (8 * i));
    }
    if (!fixture_pcm(pcm, sizeof pcm, 0, FRAMES, 0, 440, RATE)) return 0;
    char path[384];
    if (mkdir(dir, 0700)) return 0;
    for (i32 i = 0; i < 2; i++) {
        snprintf(path, sizeof path, "%s/%s.wav", dir, i ? second : first);
        FILE *file = fopen(path, "wb");
        if (!file) return 0;
        b32 ok = fwrite(header, sizeof header, 1, file) && fwrite(pcm, sizeof pcm, 1, file);
        if (fclose(file) || !ok) return 0;
    }
    return 1;
}

b32 session_start(const char *app, b32 no_audio, b32 clocked, const char *fixture) {
    int in_pipe[2] = {-1, -1};
    int out_pipe[2] = {-1, -1};
    char template[] = "/tmp/fastc-session-XXXXXX";
    char app_path[256];
    char config[320];
    char state[320];
    char cache[320];
    if (session.live || !app || !app[0]) return 0;
    memset(&session, 0, sizeof(session));
    session.input = -1;
    session.output = -1;
    if (!mkdtemp(template)) return 0;
    (void)snprintf(session.root, sizeof(session.root), "%s", template);
    if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0) {
        if (in_pipe[0] >= 0) close(in_pipe[0]);
        if (in_pipe[1] >= 0) close(in_pipe[1]);
        session_remove_root(session.root);
        return 0;
    }
    (void)snprintf(config, sizeof(config), "%s/config", session.root);
    (void)snprintf(state, sizeof(state), "%s/state", fixture ? fixture : session.root);
    (void)snprintf(cache, sizeof(cache), "%s/cache", session.root);
    if (mkdir(config, 0700) != 0 || (!fixture && mkdir(state, 0700) != 0) || mkdir(cache, 0700) != 0) goto error;
    (void)snprintf(app_path, sizeof(app_path), "apps/%s", app);
    char music[320];
    snprintf(music, sizeof music, "%s/music", fixture ? fixture : session.root);
    if (clocked && !session_wavs(music, "clock", "second")) goto error;
    session.pid = fork();
    if (session.pid < 0) goto error;
    if (session.pid == 0) {
        (void)setpgid(0, 0);
        (void)dup2(in_pipe[0], STDIN_FILENO);
        (void)dup2(out_pipe[1], STDOUT_FILENO);
        close(in_pipe[0]);
        close(in_pipe[1]);
        close(out_pipe[0]);
        close(out_pipe[1]);
        (void)setenv("HOME", session.root, 1);
        (void)setenv("XDG_CONFIG_HOME", config, 1);
        if (setenv("XDG_STATE_HOME", state, 1)) _exit(126);
        (void)setenv("XDG_CACHE_HOME", cache, 1);
        if (setenv("FASTC_TEST_NO_AUDIO", no_audio ? "1" : "0", 1)) _exit(126);
        if (setenv("FASTC_TEST_CLOCK", clocked ? "1" : "0", 1)) _exit(126);
        if ((clocked || fixture) && setenv("MUSICPLAYER_DIR", music, 1)) _exit(126);
        execl("bin/fastc", "bin/fastc", "--app", app_path, "--headless",
              "--no-watch", "--stdio", NULL);
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    signal(SIGPIPE, SIG_IGN);
    session.input = in_pipe[1];
    session.output = out_pipe[0];
    (void)fcntl(session.input, F_SETFL, fcntl(session.input, F_GETFL, 0) | O_NONBLOCK);
    (void)fcntl(session.output, F_SETFL, fcntl(session.output, F_GETFL, 0) | O_NONBLOCK);
    session.live = 1;
    return 1;
error:
    close(in_pipe[0]);
    close(in_pipe[1]);
    close(out_pipe[0]);
    close(out_pipe[1]);
    fail_session();
    return 0;
}

const char *session_request(const char *cmd) {
    char line[SESSION_CAP / 2];
    u64 deadline;
    if (!session.live || !cmd || strlen(cmd) >= sizeof(line) - 2) return NULL;
    (void)snprintf(line, sizeof(line), "%s\n", cmd);
    deadline = now_us() + (u64)SESSION_MS * 1000ULL;
    if (!send_all(line, deadline) || !read_reply(deadline)) {
        fail_session();
        return NULL;
    }
    return session.response;
}

b32 session_stop(void) {
    b32 okay = 1;
    if (!session.live) return 1;
    if (!session_request("host_stop")) return 0;
    close(session.input);
    close(session.output);
    session.input = -1;
    session.output = -1;
    if (session.pid > 0) {
        u64 deadline = now_us() + (u64)SESSION_MS * 1000ULL;
        int status = 0;
        for (i32 n = 0; n < SESSION_MS && now_us() < deadline; n++) {
            if (waitpid(session.pid, &status, WNOHANG) == session.pid) {
                session.pid = 0;
                okay = WIFEXITED(status) && WEXITSTATUS(status) == 0;
                break;
            }
            (void)poll(NULL, 0, 5);
        }
        if (session.pid) {
            kill_child();
            okay = 0;
        }
    }
    session_remove_root(session.root);
    session.live = 0;
    return okay;
}

u64 session_us(void) {
    return now_us();
}

b32 session_mp3_library(char *root) {
    char path[320], base[320];
    if (!mkdtemp(root)) {
        root[0] = 0;
        return 0;
    }
    snprintf(path, sizeof path, "%s/state", root);
    if (mkdir(path, 0700)) return 0;
    snprintf(path, sizeof path, "%s/music", root);
    if (mkdir(path, 0700)) return 0;
    snprintf(base, sizeof base, "%s/music/track_0000.mp3", root);
    FILE *file = fopen(base, "wb");
    if (!file) return 0;
    const u8 frame[626] = {0xff, 0xfb, 0xb0};
    for (i32 i = 0; i < 6890; i++) {
        if (!fwrite(frame, sizeof frame, 1, file)) break;
    }
    b32 ok = !ferror(file);
    if (fclose(file) || !ok) return 0;
    for (i32 i = 1; i < 500; i++) {
        snprintf(path, sizeof path, "%s/music/track_%04d.mp3", root, i);
        if (link(base, path)) return 0;
    }
    return 1;
}

b32 session_has_cache(const char *root) {
    char path[320];
    struct stat st;
    snprintf(path, sizeof path, "%s/state/musicplayer/meta.tsv", root);
    return !stat(path, &st) && st.st_size > 10000;
}
