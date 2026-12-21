#include "test_api.h"
#include "pcm.h"
#include "os.h"

#define SESSION_MS 5000
#define SESSION_CAP 65536

typedef struct Session {
    i64 pid;
    i32 input;
    i32 output;
    char root[512];
    char response[SESSION_CAP];
    usize response_len;
    b32 live;
} Session;

static Session session;

const char *session_root(void) {
    return session.root;
}

u64 session_us(void) {
    return os_now_ns() / 1000ULL;
}

void session_remove_root(char *root) {
    if (!root || !root[0]) return;
    (void)os_dir_remove_tree(root);
    root[0] = '\0';
}

static void kill_child(void) {
    if (session.pid <= 0) return;
    os_child_terminate_group(session.pid, 1);
    b32 reaped = 0;
    for (i32 tries = 0; tries < 50; ++tries) {
        i32 status = 0;
        if (os_child_try_reap(session.pid, &status)) {
            reaped = 1;
            break;
        }
        os_sleep_ms(10);
    }
    if (!reaped) {
        i32 status = 0;
        (void)os_child_wait(session.pid, &status);
    }
    session.pid = 0;
}

static void fail_session(void) {
    if (session.input >= 0) os_fd_close(session.input);
    if (session.output >= 0) os_fd_close(session.output);
    session.input = -1;
    session.output = -1;
    kill_child();
    session_remove_root(session.root);
    session.live = 0;
}

static b32 send_all(const char *text, u64 deadline_ns) {
    usize length = cstr_len(text);
    if (length > SESSION_CAP) return 0;
    return os_ipc_write_deadline(session.input, text, length, deadline_ns);
}

static b32 got_end(void) {
    return session.response_len >= 5 &&
           MemoryMatch(session.response + session.response_len - 5, "\nEND\n", 5);
}

static b32 read_reply(u64 deadline_ns) {
    session.response_len = 0;
    for (i32 n = 0; n < SESSION_CAP && session.response_len + 1 < SESSION_CAP; n++) {
        isize count = os_ipc_read_some_deadline(session.output,
                                                session.response + session.response_len,
                                                SESSION_CAP - session.response_len - 1,
                                                deadline_ns);
        if (count <= 0) return 0;
        session.response_len += (usize)count;
        session.response[session.response_len] = '\0';
        if (got_end()) return 1;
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
    if (!os_dir_ensure(dir)) return 0;
    usize total = sizeof(header) + sizeof(pcm);
    u8 *content = (u8 *)os_mem_alloc(total);
    if (!content) return 0;
    MemoryCopy(content, header, sizeof(header));
    MemoryCopy(content + sizeof(header), pcm, sizeof(pcm));
    b32 ok = 1;
    char path[768];
    for (i32 i = 0; i < 2; i++) {
        if (cstr_fmt(path, sizeof(path), "%s/%s.wav", dir, i ? second : first) >= sizeof(path) ||
            !os_file_write_all(path, content, total)) {
            ok = 0;
            break;
        }
    }
    os_mem_free(content);
    return ok;
}

b32 session_start(const char *app, b32 no_audio, b32 clocked, const char *fixture) {
    char config[640];
    char state[640];
    char cache[640];
    char music[640];
    char app_path[320];
    i32 child_in = -1;
    i32 child_out = -1;
    if (session.live || !app || !app[0]) return 0;
    MemoryZeroStruct(&session);
    session.input = -1;
    session.output = -1;
    if (!os_temp_dir_create("fastc-session", session.root, sizeof(session.root))) return 0;
    if (cstr_fmt(config, sizeof(config), "%s/config", session.root) >= sizeof(config) ||
        cstr_fmt(state, sizeof(state), "%s/state", fixture ? fixture : session.root) >= sizeof(state) ||
        cstr_fmt(cache, sizeof(cache), "%s/cache", session.root) >= sizeof(cache) ||
        cstr_fmt(music, sizeof(music), "%s/music", fixture ? fixture : session.root) >= sizeof(music) ||
        cstr_fmt(app_path, sizeof(app_path), "apps/%s", app) >= sizeof(app_path)) {
        goto error;
    }
    if (!os_dir_ensure(config) || (!fixture && !os_dir_ensure(state)) || !os_dir_ensure(cache)) {
        goto error;
    }
    if (clocked && !session_wavs(music, "clock", "second")) goto error;
    char home_env[640];
    char config_env[700];
    char state_env[700];
    char cache_env[700];
    char music_env[700];
    char no_audio_env[64];
    char clock_env[64];
    const char *env_kv[9];
    i32 env_count = 0;
    if (cstr_fmt(home_env, sizeof(home_env), "HOME=%s", session.root) >= sizeof(home_env) ||
        cstr_fmt(config_env, sizeof(config_env), "XDG_CONFIG_HOME=%s", config) >= sizeof(config_env) ||
        cstr_fmt(state_env, sizeof(state_env), "XDG_STATE_HOME=%s", state) >= sizeof(state_env) ||
        cstr_fmt(cache_env, sizeof(cache_env), "XDG_CACHE_HOME=%s", cache) >= sizeof(cache_env) ||
        cstr_fmt(no_audio_env, sizeof(no_audio_env), "FASTC_TEST_NO_AUDIO=%d",
                 no_audio ? 1 : 0) >= sizeof(no_audio_env) ||
        cstr_fmt(clock_env, sizeof(clock_env), "FASTC_TEST_CLOCK=%d",
                 clocked ? 1 : 0) >= sizeof(clock_env)) {
        goto error;
    }
    env_kv[env_count++] = home_env;
    env_kv[env_count++] = config_env;
    env_kv[env_count++] = state_env;
    env_kv[env_count++] = cache_env;
    env_kv[env_count++] = no_audio_env;
    env_kv[env_count++] = clock_env;
    if (clocked || fixture) {
        if (cstr_fmt(music_env, sizeof(music_env), "MUSICPLAYER_DIR=%s", music) >= sizeof(music_env)) {
            goto error;
        }
        env_kv[env_count++] = music_env;
    }
    env_kv[env_count] = NULL;
    const char *argv[] = {"bin/fastc", "--app", app_path, "--headless", "--no-watch", "--stdio", NULL};
    char error[256];
    session.pid = os_child_spawn(argv, env_kv, &child_in, &child_out, error, sizeof(error));
    if (session.pid <= 0) {
        session.pid = 0;
        goto error;
    }
    session.input = child_in;
    session.output = child_out;
    session.live = 1;
    return 1;
error:
    if (child_in >= 0) os_fd_close(child_in);
    if (child_out >= 0) os_fd_close(child_out);
    fail_session();
    return 0;
}

const char *session_request(const char *cmd) {
    char line[SESSION_CAP / 2];
    if (!session.live || !cmd || (usize)cstr_len(cmd) >= sizeof(line) - 2) return NULL;
    (void)cstr_fmt(line, sizeof(line), "%s\n", cmd);
    u64 deadline = os_now_ns() + (u64)SESSION_MS * 1000000ULL;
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
    if (session.input >= 0) os_fd_close(session.input);
    if (session.output >= 0) os_fd_close(session.output);
    session.input = -1;
    session.output = -1;
    if (session.pid > 0) {
        u64 deadline = os_now_ns() + (u64)SESSION_MS * 1000000ULL;
        for (i32 n = 0; n < SESSION_MS && os_now_ns() < deadline; n++) {
            i32 status = 0;
            if (os_child_try_reap(session.pid, &status)) {
                session.pid = 0;
                okay = os_child_status_ok(status);
                break;
            }
            os_sleep_ms(5);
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

b32 session_mp3_library(char *root, usize cap) {
    char path[768];
    char base[768];
    if (!root || cap == 0) return 0;
    root[0] = '\0';
    if (!os_temp_dir_create("fastc-scan", root, cap)) return 0;
    if (cstr_fmt(path, sizeof(path), "%s/state", root) >= sizeof(path) || !os_dir_ensure(path)) goto error;
    if (cstr_fmt(path, sizeof(path), "%s/music", root) >= sizeof(path) || !os_dir_ensure(path)) goto error;
    if (cstr_fmt(base, sizeof(base), "%s/music/track_0000.mp3", root) >= sizeof(base)) goto error;
    const u8 frame[626] = {0xff, 0xfb, 0xb0};
    enum { FRAMES = 6890 };
    usize total = sizeof(frame) * (usize)FRAMES;
    u8 *content = (u8 *)os_mem_alloc(total);
    if (!content) goto error;
    for (i32 i = 0; i < FRAMES; i++) {
        MemoryCopy(content + (usize)i * sizeof(frame), frame, sizeof(frame));
    }
    b32 ok = os_file_write_all(base, content, total);
    os_mem_free(content);
    if (!ok) goto error;
    for (i32 i = 1; i < 500; i++) {
        if (cstr_fmt(path, sizeof(path), "%s/music/track_%04d.mp3", root, i) >= sizeof(path)) goto error;
        if (!os_file_hardlink(base, path)) goto error;
    }
    return 1;
error:
    (void)os_dir_remove_tree(root);
    root[0] = '\0';
    return 0;
}

b32 session_has_cache(const char *root) {
    char path[768];
    OsStat st;
    if (cstr_fmt(path, sizeof(path), "%s/state/musicplayer/meta.tsv", root) >= sizeof(path)) return 0;
    return os_stat(path, &st) && st.size > 10000;
}
