#define _GNU_SOURCE
#include "recorder.h"
#include "fastc_prof.h"
#include "os.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum {
    REC_RING_SLOTS = 8,
    REC_MAX_DIM = 4096,
};

typedef struct {
    unsigned char *rgba;
    int width;
    int height;
    int cursor_x;
    int cursor_y;
    int repeat_count;
    int ready;
} RecorderSlot;

static pthread_mutex_t g_rec_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_rec_cv = PTHREAD_COND_INITIALIZER;

static struct {
    int active;
    int stopping;
    int worker_running;
    pthread_t worker;
    pid_t child_pid;
    int pipe_fd;

    int width;
    int height;
    int fps;
    double start_sec;
    double next_capture_sec;

    unsigned frames_captured;
    unsigned frames_dropped;
    u64 bytes_written;

    char encoder[32];
    char output_path[256];
    char last_error[160];

    RecorderSlot slots[REC_RING_SLOTS];
    usize slot_cap;
    int write_index;
    int read_index;
    int queued_count;
    int in_flight_slot;
    int pending_repeat;
} g_rec = {
    .child_pid = -1,
    .pipe_fd = -1,
    .in_flight_slot = -1,
};

static double rec_now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int find_executable_on_path(const char *name) {
    char path_buf[4096];
    const char *path_env = os_env_get("PATH", path_buf, sizeof(path_buf)) && path_buf[0]
        ? path_buf : "/usr/local/bin:/usr/bin:/bin";
    const char *cursor = path_env;
    char candidate[512];
    while (*cursor) {
        const char *colon = (char *)cstr_find_char(cursor, ':');
        usize dir_len = colon ? (usize)(colon - cursor) : (usize)cstr_len(cursor);
        if (dir_len > 0 && dir_len + 1 + (usize)cstr_len(name) + 1 < sizeof(candidate)) {
            MemoryCopy(candidate, cursor, dir_len);
            candidate[dir_len] = '/';
            s8_copy_z(s8_from_cstr(name), candidate + dir_len + 1, sizeof(candidate) - dir_len - 1);
            if (access(candidate, X_OK) == 0) return 1;
        }
        if (!colon) break;
        cursor = colon + 1;
    }
    return 0;
}

static void ensure_parent_dirs(const char *path) {
    char tmp[256];
    cstr_fmt(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
}

/* Crisp 16x16 arrow cursor stamped onto top-down RGBA frame so video viewers
 * see exact hover positions (X11 hardware cursors are absent from glReadPixels). */
static void stamp_cursor_rgba(unsigned char *rgba, int w, int h, int cx, int cy) {
    static const char *const glyph[16] = {
        "B...............",
        "BB..............",
        "BWB.............",
        "BWWB............",
        "BWWWB...........",
        "BWWWWB..........",
        "BWWWWWB.........",
        "BWWWWWWB........",
        "BWWWWWWWB.......",
        "BWWWWWWWWB......",
        "BWWWWWBBBB......",
        "BWWBWWB.........",
        "BWB.BWWB........",
        "BB..BWWB........",
        ".....BWWB.......",
        "......BB........",
    };
    if (!rgba || cx < -16 || cy < -16 || cx >= w || cy >= h) return;
    for (int gy = 0; gy < 16; ++gy) {
        int py = cy + gy;
        if (py < 0 || py >= h) continue;
        unsigned char *row = rgba + (usize)py * (usize)w * 4u;
        for (int gx = 0; gx < 16; ++gx) {
            char ch = glyph[gy][gx];
            if (ch == '.') continue;
            int px = cx + gx;
            if (px < 0 || px >= w) continue;
            unsigned char *pix = row + (usize)px * 4u;
            if (ch == 'W') {
                pix[0] = 248;
                pix[1] = 250;
                pix[2] = 255;
                pix[3] = 255;
            } else {
                pix[0] = 10;
                pix[1] = 12;
                pix[2] = 16;
                pix[3] = 255;
            }
        }
    }
}

static void flip_rgba_vertical(unsigned char *rgba, int w, int h, unsigned char *row_scratch) {
    usize stride = (usize)w * 4u;
    int half = h / 2;
    for (int y = 0; y < half; ++y) {
        unsigned char *top = rgba + (usize)y * stride;
        unsigned char *bot = rgba + (usize)(h - 1 - y) * stride;
        MemoryCopy(row_scratch, top, stride);
        MemoryCopy(top, bot, stride);
        MemoryCopy(bot, row_scratch, stride);
    }
}

static int write_all_pipe(int fd, const unsigned char *data, usize size) {
    usize sent = 0;
    while (sent < size) {
        isize n = write(fd, data + sent, size - sent);
        if (n < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (n == 0) return 0;
        sent += (usize)n;
    }
    return 1;
}

static void *recorder_worker_main(void *arg) {
    (void)arg;
    fastc_prof_thread_name("RecorderWorker");
    usize row_cap = (usize)g_rec.width * 4u;
    unsigned char *row_scratch = (unsigned char *)os_mem_alloc(row_cap ? row_cap : 4u);

    for (;;) {
        pthread_mutex_lock(&g_rec_mu);
        while (g_rec.queued_count == 0 && !g_rec.stopping) {
            pthread_cond_wait(&g_rec_cv, &g_rec_mu);
        }
        if (g_rec.queued_count == 0 && g_rec.stopping) {
            pthread_mutex_unlock(&g_rec_mu);
            break;
        }
        int idx = g_rec.read_index;
        RecorderSlot slot = g_rec.slots[idx];
        int fd = g_rec.pipe_fd;
        pthread_mutex_unlock(&g_rec_mu);

        int ok = 0;
        int written_frames = 0;
        if (slot.rgba && fd >= 0 && row_scratch) {
            fastc_prof_begin("recorder_encode_frame");
            flip_rgba_vertical(slot.rgba, slot.width, slot.height, row_scratch);
            stamp_cursor_rgba(slot.rgba, slot.width, slot.height, slot.cursor_x, slot.cursor_y);
            usize frame_bytes = (usize)slot.width * (usize)slot.height * 4u;
            int reps = slot.repeat_count > 0 ? slot.repeat_count : 1;
            ok = 1;
            for (int r = 0; r < reps; ++r) {
                if (!write_all_pipe(fd, slot.rgba, frame_bytes)) {
                    ok = 0;
                    break;
                }
                written_frames++;
            }
            fastc_prof_end();
        }

        pthread_mutex_lock(&g_rec_mu);
        g_rec.slots[idx].ready = 0;
        g_rec.read_index = (g_rec.read_index + 1) % REC_RING_SLOTS;
        g_rec.queued_count--;
        if (ok) {
            g_rec.frames_captured += (unsigned)written_frames;
        } else {
            g_rec.stopping = 1;
            cstr_fmt(g_rec.last_error, sizeof(g_rec.last_error), "Encoder pipe closed unexpectedly");
        }
        pthread_mutex_unlock(&g_rec_mu);
    }

    os_mem_free(row_scratch);
    fastc_prof_flush();
    return NULL;
}

static int spawn_encoder_child(const char *output_path, int w, int h, int fps,
                               int *out_write_fd, pid_t *out_pid, char out_enc[32]) {
    int use_ffmpeg = find_executable_on_path("ffmpeg");
    int use_gst = !use_ffmpeg && find_executable_on_path("gst-launch-1.0");
    if (!use_ffmpeg && !use_gst) return 0;

    int pipe_fds[2];
    if (pipe2(pipe_fds, O_CLOEXEC) != 0) return 0;

    pid_t pid = fork();
    if (pid < 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return 0;
    }
    if (pid == 0) {
        if (dup2(pipe_fds[0], STDIN_FILENO) < 0) _exit(127);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        close(pipe_fds[0]);
        close(pipe_fds[1]);

        if (use_ffmpeg) {
            char size_arg[32], fps_arg[16];
            cstr_fmt(size_arg, sizeof(size_arg), "%dx%d", w, h);
            cstr_fmt(fps_arg, sizeof(fps_arg), "%d", fps);
            const char *argv[] = {
                "ffmpeg", "-loglevel", "error", "-y",
                "-f", "rawvideo", "-pix_fmt", "rgba",
                "-s", size_arg, "-r", fps_arg, "-i", "pipe:0",
                "-c:v", "libvpx-vp9", "-crf", "20", "-b:v", "0",
                "-deadline", "realtime", "-cpu-used", "5", "-row-mt", "1",
                "-g", "60", "-pix_fmt", "yuv420p", output_path, NULL
            };
            execvp("ffmpeg", (char *const *)argv);
        } else {
            char w_arg[24], h_arg[24], fps_arg[32], loc_arg[288];
            cstr_fmt(w_arg, sizeof(w_arg), "width=%d", w);
            cstr_fmt(h_arg, sizeof(h_arg), "height=%d", h);
            cstr_fmt(fps_arg, sizeof(fps_arg), "framerate=%d/1", fps);
            cstr_fmt(loc_arg, sizeof(loc_arg), "location=%s", output_path);
            const char *argv[] = {
                "gst-launch-1.0", "-q",
                "fdsrc", "fd=0", "!",
                "rawvideoparse", "format=rgba", w_arg, h_arg, fps_arg, "!",
                "videoconvert", "!", "video/x-raw,format=I420", "!",
                "vp9enc", "deadline=1", "cpu-used=5", "end-usage=cq",
                "cq-level=18", "target-bitrate=4000000", "keyframe-max-dist=60",
                "threads=4", "!",
                "webmmux", "!",
                "filesink", loc_arg, NULL
            };
            execvp("gst-launch-1.0", (char *const *)argv);
        }
        _exit(127);
    }

    close(pipe_fds[0]);
    *out_write_fd = pipe_fds[1];
    *out_pid = pid;
    cstr_fmt(out_enc, 32, "%s", use_ffmpeg ? "ffmpeg-vp9" : "gst-vp9");
    return 1;
}

int recorder_start(const char *path, int fps, int win_w, int win_h) {
    if (!path || !path[0]) return 0;
    if (recorder_is_active()) recorder_stop();

    int cap_w = (win_w > 0 ? win_w : 1160) & ~1;
    int cap_h = (win_h > 0 ? win_h : 800) & ~1;
    if (cap_w < 16 || cap_h < 16 || cap_w > REC_MAX_DIM || cap_h > REC_MAX_DIM) {
        pthread_mutex_lock(&g_rec_mu);
        cstr_fmt(g_rec.last_error, sizeof(g_rec.last_error), "Invalid window dimensions (%dx%d)", win_w, win_h);
        pthread_mutex_unlock(&g_rec_mu);
        return 0;
    }
    int clamped_fps = fps <= 0 ? 30 : (fps < 10 ? 10 : (fps > 60 ? 60 : fps));

    ensure_parent_dirs(path);
    signal(SIGPIPE, SIG_IGN);

    int write_fd = -1;
    pid_t child = -1;
    char enc_name[32] = "";
    if (!spawn_encoder_child(path, cap_w, cap_h, clamped_fps, &write_fd, &child, enc_name)) {
        pthread_mutex_lock(&g_rec_mu);
        cstr_fmt(g_rec.last_error, sizeof(g_rec.last_error), "Neither ffmpeg nor gst-launch-1.0 found on PATH");
        pthread_mutex_unlock(&g_rec_mu);
        return 0;
    }

    usize frame_bytes = (usize)cap_w * (usize)cap_h * 4u;
    pthread_mutex_lock(&g_rec_mu);
    for (int i = 0; i < REC_RING_SLOTS; ++i) {
        os_mem_free(g_rec.slots[i].rgba);
        g_rec.slots[i].rgba = (unsigned char *)os_mem_alloc(frame_bytes);
        g_rec.slots[i].ready = 0;
        if (!g_rec.slots[i].rgba) {
            for (int j = 0; j < i; ++j) { os_mem_free(g_rec.slots[j].rgba); g_rec.slots[j].rgba = NULL; }
            cstr_fmt(g_rec.last_error, sizeof(g_rec.last_error), "Out of memory allocating capture ring");
            pthread_mutex_unlock(&g_rec_mu);
            close(write_fd);
            waitpid(child, NULL, 0);
            return 0;
        }
    }
    g_rec.slot_cap = frame_bytes;
    g_rec.width = cap_w;
    g_rec.height = cap_h;
    g_rec.fps = clamped_fps;
    g_rec.pipe_fd = write_fd;
    g_rec.child_pid = child;
    g_rec.write_index = 0;
    g_rec.read_index = 0;
    g_rec.queued_count = 0;
    g_rec.in_flight_slot = -1;
    g_rec.frames_captured = 0;
    g_rec.frames_dropped = 0;
    g_rec.bytes_written = 0;
    g_rec.stopping = 0;
    g_rec.start_sec = rec_now_sec();
    g_rec.next_capture_sec = g_rec.start_sec;
    cstr_fmt(g_rec.encoder, sizeof(g_rec.encoder), "%s", enc_name);
    cstr_fmt(g_rec.output_path, sizeof(g_rec.output_path), "%s", path);
    g_rec.last_error[0] = '\0';
    g_rec.active = 1;
    g_rec.worker_running = 1;
    pthread_mutex_unlock(&g_rec_mu);

    if (pthread_create(&g_rec.worker, NULL, recorder_worker_main, NULL) != 0) {
        pthread_mutex_lock(&g_rec_mu);
        g_rec.active = 0;
        g_rec.worker_running = 0;
        cstr_fmt(g_rec.last_error, sizeof(g_rec.last_error), "Failed to spawn RecorderWorker thread");
        pthread_mutex_unlock(&g_rec_mu);
        close(write_fd);
        waitpid(child, NULL, 0);
        return 0;
    }
    return 1;
}

void recorder_stop(void) {
    pthread_mutex_lock(&g_rec_mu);
    if (!g_rec.active && !g_rec.worker_running) {
        pthread_mutex_unlock(&g_rec_mu);
        return;
    }
    g_rec.active = 0;
    g_rec.stopping = 1;
    int join_worker = g_rec.worker_running;
    pthread_cond_broadcast(&g_rec_cv);
    pthread_mutex_unlock(&g_rec_mu);

    if (join_worker) {
        pthread_join(g_rec.worker, NULL);
    }

    pthread_mutex_lock(&g_rec_mu);
    g_rec.worker_running = 0;
    int fd = g_rec.pipe_fd;
    pid_t pid = g_rec.child_pid;
    g_rec.pipe_fd = -1;
    g_rec.child_pid = -1;
    char saved_path[256];
    cstr_fmt(saved_path, sizeof(saved_path), "%s", g_rec.output_path);
    for (int i = 0; i < REC_RING_SLOTS; ++i) {
        os_mem_free(g_rec.slots[i].rgba);
        g_rec.slots[i].rgba = NULL;
        g_rec.slots[i].ready = 0;
    }
    g_rec.slot_cap = 0;
    g_rec.queued_count = 0;
    g_rec.in_flight_slot = -1;
    pthread_mutex_unlock(&g_rec_mu);

    if (fd >= 0) close(fd);
    if (pid > 0) {
        int status = 0;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            pthread_mutex_lock(&g_rec_mu);
            if (!g_rec.last_error[0]) {
                cstr_fmt(g_rec.last_error, sizeof(g_rec.last_error), "Encoder exited with status %d", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
            }
            pthread_mutex_unlock(&g_rec_mu);
        }
    }

    struct stat st;
    if (saved_path[0] && stat(saved_path, &st) == 0) {
        pthread_mutex_lock(&g_rec_mu);
        g_rec.bytes_written = (u64)st.st_size;
        pthread_mutex_unlock(&g_rec_mu);
    }
}

void recorder_shutdown(void) {
    recorder_stop();
}

int recorder_is_active(void) {
    pthread_mutex_lock(&g_rec_mu);
    int active = g_rec.active && !g_rec.stopping;
    pthread_mutex_unlock(&g_rec_mu);
    return active;
}

int recorder_target_fps(void) {
    pthread_mutex_lock(&g_rec_mu);
    int fps = g_rec.fps > 0 ? g_rec.fps : 30;
    pthread_mutex_unlock(&g_rec_mu);
    return fps;
}

void recorder_get_status(RecorderStatus *out_status) {
    if (!out_status) return;
    MemoryZero(out_status, sizeof(*out_status));
    pthread_mutex_lock(&g_rec_mu);
    out_status->active = g_rec.active && !g_rec.stopping;
    out_status->width = g_rec.width;
    out_status->height = g_rec.height;
    out_status->fps = g_rec.fps;
    out_status->frames_captured = g_rec.frames_captured;
    out_status->frames_dropped = g_rec.frames_dropped;
    if (out_status->active) {
        double elapsed = rec_now_sec() - g_rec.start_sec;
        out_status->elapsed_ms = elapsed > 0.0 ? (unsigned)(elapsed * 1000.0) : 0u;
    } else if (g_rec.fps > 0 && g_rec.frames_captured > 0) {
        out_status->elapsed_ms = (unsigned)((u64)g_rec.frames_captured * 1000ULL / (u64)g_rec.fps);
    }
    out_status->bytes_written = g_rec.bytes_written;
    cstr_fmt(out_status->encoder, sizeof(out_status->encoder), "%s", g_rec.encoder);
    cstr_fmt(out_status->output_path, sizeof(out_status->output_path), "%s", g_rec.output_path);
    cstr_fmt(out_status->last_error, sizeof(out_status->last_error), "%s", g_rec.last_error);
    pthread_mutex_unlock(&g_rec_mu);

    if (out_status->active && out_status->output_path[0]) {
        struct stat st;
        if (stat(out_status->output_path, &st) == 0) {
            out_status->bytes_written = (u64)st.st_size;
        }
    }
}

int recorder_want_frame(int win_w, int win_h, double now_sec, int *out_w, int *out_h) {
    pthread_mutex_lock(&g_rec_mu);
    if (!g_rec.active || g_rec.stopping) {
        pthread_mutex_unlock(&g_rec_mu);
        return 0;
    }
    if (win_w < g_rec.width || win_h < g_rec.height) {
        pthread_mutex_unlock(&g_rec_mu);
        return 0;
    }
    double period = 1.0 / (double)(g_rec.fps > 0 ? g_rec.fps : 30);
    if (now_sec + 0.002 < g_rec.next_capture_sec) {
        pthread_mutex_unlock(&g_rec_mu);
        return 0;
    }
    int repeats = 1;
    double behind = now_sec - g_rec.next_capture_sec;
    if (behind > period * 0.5) {
        repeats = 1 + (int)(behind / period + 0.5);
        if (repeats > 4) repeats = 4;
    }
    g_rec.next_capture_sec += (double)repeats * period;
    if (g_rec.next_capture_sec < now_sec - period * 2.0) {
        g_rec.next_capture_sec = now_sec + period;
    }
    g_rec.pending_repeat = repeats;
    if (out_w) *out_w = g_rec.width;
    if (out_h) *out_h = g_rec.height;
    pthread_mutex_unlock(&g_rec_mu);
    return 1;
}

unsigned char *recorder_begin_capture(int w, int h) {
    pthread_mutex_lock(&g_rec_mu);
    if (!g_rec.active || g_rec.stopping || w != g_rec.width || h != g_rec.height) {
        pthread_mutex_unlock(&g_rec_mu);
        return NULL;
    }
    if (g_rec.queued_count >= REC_RING_SLOTS) {
        g_rec.frames_dropped++;
        pthread_mutex_unlock(&g_rec_mu);
        return NULL;
    }
    int slot = g_rec.write_index;
    g_rec.in_flight_slot = slot;
    unsigned char *buf = g_rec.slots[slot].rgba;
    pthread_mutex_unlock(&g_rec_mu);
    return buf;
}

void recorder_submit_capture(unsigned char *buffer, int w, int h, int cursor_x, int cursor_y) {
    pthread_mutex_lock(&g_rec_mu);
    int slot = g_rec.in_flight_slot;
    g_rec.in_flight_slot = -1;
    if (!g_rec.active || g_rec.stopping || slot < 0 || slot >= REC_RING_SLOTS ||
        g_rec.slots[slot].rgba != buffer) {
        pthread_mutex_unlock(&g_rec_mu);
        return;
    }
    g_rec.slots[slot].width = w;
    g_rec.slots[slot].height = h;
    g_rec.slots[slot].cursor_x = cursor_x;
    g_rec.slots[slot].cursor_y = cursor_y;
    g_rec.slots[slot].repeat_count = g_rec.pending_repeat > 0 ? g_rec.pending_repeat : 1;
    g_rec.slots[slot].ready = 1;
    g_rec.write_index = (g_rec.write_index + 1) % REC_RING_SLOTS;
    g_rec.queued_count++;
    pthread_cond_signal(&g_rec_cv);
    pthread_mutex_unlock(&g_rec_mu);
}
