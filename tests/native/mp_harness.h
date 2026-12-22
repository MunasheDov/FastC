#pragma once
#include "base.h"
#include "os.h"

enum {
    MP_RESP_CAP = 256 * 1024,
    MP_CMD_CAP = 4096,
    MP_MAX_WIDGETS = 512,
    MP_MAX_TEXTS = 512,
    MP_ENV_MAX = 20,
};

typedef struct {
    i64 pid;
    i32 in_fd;
    i32 out_fd;
    b32 live;
    char resp[MP_RESP_CAP];
    usize len;
} MpSession;

typedef struct {
    char key[128];
    char label[256];
    i32 x;
    i32 y;
    i32 w;
    i32 h;
    i32 cx;
    i32 cy;
    b32 disabled;
} MpWidget;

typedef struct {
    MpWidget items[MP_MAX_WIDGETS];
    i32 count;
} MpWidgets;

typedef struct {
    i32 x;
    i32 y;
    char text[256];
} MpText;

typedef struct {
    MpText items[MP_MAX_TEXTS];
    i32 count;
} MpTexts;

typedef struct {
    const char *ptrs[MP_ENV_MAX + 1];
    char storage[MP_ENV_MAX][1024];
    i32 count;
} MpEnv;

void mp_env_init(MpEnv *e, const char *root, const char *music_dir, const char *state_dir);
void mp_env_add(MpEnv *e, const char *fmt, ...);

b32 mp_start(MpSession *s, MpEnv *env);
b32 mp_start_size(MpSession *s, MpEnv *env, const char *size);
b32 mp_stop(MpSession *s);
void mp_abort_session(void);

const char *mp_cmd(MpSession *s, const char *fmt, ...);
const char *mp_ok(MpSession *s, const char *fmt, ...);
b32 mp_expect(const char *reply, const char *needle);
b32 mp_step(MpSession *s, i32 n);
const char *mp_step_dt(MpSession *s, i32 n, f64 dt_ms);
b32 mp_wait_scan(MpSession *s, i32 expected);
void mp_ctrl_key(MpSession *s, const char *key);
void mp_shift_click(MpSession *s, i32 x, i32 y);

b32 mp_click_widget(MpSession *s, const char *key);
b32 mp_key(MpSession *s, const char *key);
b32 mp_keydown(MpSession *s, const char *key);
b32 mp_keyup(MpSession *s, const char *key);
b32 mp_click_at(MpSession *s, i32 x, i32 y);
b32 mp_rclick_at(MpSession *s, i32 x, i32 y);
b32 mp_mousedown(MpSession *s, i32 x, i32 y);
b32 mp_mouseup(MpSession *s, i32 x, i32 y);
b32 mp_move(MpSession *s, i32 x, i32 y);
b32 mp_scroll(MpSession *s, i32 dx, i32 dy);
b32 mp_input_text(MpSession *s, const char *fmt, ...);

b32 mp_widgets(MpSession *s, MpWidgets *w);
const MpWidget *mp_widget(MpWidgets *w, const char *key);
const MpWidget *mp_widget_row(MpWidgets *w, const char *prefix, const char *label_sub);
i32 mp_widget_prefix_count(MpWidgets *w, const char *prefix);
b32 mp_widget_exists(MpSession *s, const char *key);
b32 mp_widget_row_exists(MpSession *s, const char *prefix, const char *label_sub);
b32 mp_widget_label_has(MpSession *s, const char *key, const char *sub);
b32 mp_widget_label_eq(MpSession *s, const char *key, const char *expected);
b32 mp_widget_disabled(MpSession *s, const char *key);
b32 mp_widget_row_key(MpSession *s, const char *prefix, const char *label_sub, char *out, usize cap);

b32 mp_texts(MpSession *s, MpTexts *t);
b32 mp_texts_has(MpSession *s, const char *needle);
b32 mp_texts_has_all(MpSession *s, const char *a, const char *b);
b32 mp_texts_has_prefix_and(MpSession *s, const char *prefix, const char *sub);
b32 mp_texts_has_any(MpSession *s, const char *a, const char *b);
b32 mp_texts_has_exact(MpSession *s, const char *needle);
b32 mp_texts_x(MpSession *s, const char *needle, i32 *out_x);
b32 mp_texts_join(MpSession *s, char *out, usize cap);

b32 mp_state_get(MpSession *s, const char *key, char *out, usize cap);
b32 mp_state_unquoted(MpSession *s, const char *key, char *out, usize cap);
b32 mp_state_eq(MpSession *s, const char *key, const char *expected);
b32 mp_state_contains(MpSession *s, const char *key, const char *needle);
b32 mp_state_eq_unquoted(MpSession *s, const char *key, const char *expected);
i32 mp_state_i32(MpSession *s, const char *key);
f64 mp_state_f64(MpSession *s, const char *key);

const char *mp_lstrip_arrow(const char *s);
b32 mp_audit_ok(MpSession *s);
b32 mp_file_contains(const char *path, const char *needle);
b32 mp_file_set_mtime(const char *path, i64 sec, i64 nsec);
b32 mp_file_stamp_now(const char *path, OsFileStamp *out);
b32 mp_write_file(const char *path, const void *data, usize len);
b32 mp_write_text(const char *path, const char *text);
b32 mp_pathf(char *out, usize cap, const char *fmt, ...);

#define MP_CHECK(cond) do { \
    if (!(cond)) { \
        os_stderr_fmt("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 0; \
    } \
} while (0)

#define MP_CHECK_HAS(reply, needle) do { \
    const char *mp_reply_ = (reply); \
    if (!mp_expect(mp_reply_, (needle))) { \
        os_stderr_fmt("FAIL %s:%d: expected [%s] in [%.600s]\n", \
                      __FILE__, __LINE__, (needle), mp_reply_ ? mp_reply_ : "(null)"); \
        return 0; \
    } \
} while (0)
