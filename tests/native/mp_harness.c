#include "mp_harness.h"

static MpSession *g_active;
static char g_cmd[MP_CMD_CAP];

void mp_env_init(MpEnv *e, const char *root, const char *music_dir, const char *state_dir) {
    char path[1024];
    MemoryZeroStruct(e);
    cstr_fmt(path, sizeof(path), "%s/config", root);
    (void)os_dir_ensure(path);
    mp_env_add(e, "XDG_CONFIG_HOME=%s", path);
    cstr_fmt(path, sizeof(path), "%s/cache", root);
    (void)os_dir_ensure(path);
    mp_env_add(e, "XDG_CACHE_HOME=%s", path);
    cstr_fmt(path, sizeof(path), "%s/home", root);
    (void)os_dir_ensure(path);
    mp_env_add(e, "HOME=%s", path);
    mp_env_add(e, "FASTC_NO_CLANG=1");
    mp_env_add(e, "FASTC_NO_UPDATE_CHECK=1");
    if (state_dir && state_dir[0]) {
        (void)os_dir_ensure(state_dir);
        mp_env_add(e, "XDG_STATE_HOME=%s", state_dir);
    }
    if (music_dir && music_dir[0]) {
        (void)os_dir_ensure(music_dir);
        mp_env_add(e, "MUSICPLAYER_DIR=%s", music_dir);
    } else {
        mp_env_add(e, "MUSICPLAYER_DIR=");
    }
}

void mp_env_add(MpEnv *e, const char *fmt, ...) {
    if (!e || e->count >= MP_ENV_MAX) return;
    va_list ap;
    va_start(ap, fmt);
    cstr_vfmt(e->storage[e->count], sizeof(e->storage[e->count]), fmt, ap);
    va_end(ap);
    e->ptrs[e->count] = e->storage[e->count];
    e->count++;
    e->ptrs[e->count] = NULL;
}

static void mp_session_kill(MpSession *s) {
    if (!s || s->pid <= 0) return;
    os_child_terminate_group(s->pid, 1);
    b32 reaped = 0;
    for (i32 tries = 0; tries < 50; tries++) {
        i32 status = 0;
        if (os_child_try_reap(s->pid, &status)) {
            reaped = 1;
            break;
        }
        os_sleep_ms(10);
    }
    if (!reaped) {
        i32 status = 0;
        (void)os_child_wait(s->pid, &status);
    }
    s->pid = 0;
}

static void mp_session_fail(MpSession *s) {
    if (s->in_fd >= 0) os_fd_close(s->in_fd);
    if (s->out_fd >= 0) os_fd_close(s->out_fd);
    s->in_fd = -1;
    s->out_fd = -1;
    mp_session_kill(s);
    s->live = 0;
}

static b32 mp_start_impl(MpSession *s, MpEnv *env, const char *size) {
    i32 child_in = -1;
    i32 child_out = -1;
    char error[256];
    MemoryZeroStruct(s);
    s->in_fd = -1;
    s->out_fd = -1;
    const char *argv[10];
    i32 n = 0;
    argv[n++] = "bin/fastc";
    argv[n++] = "--app";
    argv[n++] = "apps/musicplayer";
    if (size && size[0]) {
        argv[n++] = "--size";
        argv[n++] = size;
    }
    argv[n++] = "--headless";
    argv[n++] = "--no-watch";
    argv[n++] = "--stdio";
    argv[n] = NULL;
    s->pid = os_child_spawn(argv, env ? env->ptrs : NULL, &child_in, &child_out,
                            error, sizeof(error));
    if (s->pid <= 0) {
        os_stderr_fmt("mp_start failed: %s\n", error);
        s->pid = 0;
        return 0;
    }
    s->in_fd = child_in;
    s->out_fd = child_out;
    s->live = 1;
    g_active = s;
    return 1;
}

b32 mp_start(MpSession *s, MpEnv *env) {
    return mp_start_impl(s, env, NULL);
}

b32 mp_start_size(MpSession *s, MpEnv *env, const char *size) {
    return mp_start_impl(s, env, size);
}

b32 mp_stop(MpSession *s) {
    b32 okay = 1;
    if (!s || !s->live) {
        if (g_active == s) g_active = NULL;
        return 1;
    }
    (void)mp_cmd(s, "host_stop");
    if (s->in_fd >= 0) os_fd_close(s->in_fd);
    if (s->out_fd >= 0) os_fd_close(s->out_fd);
    s->in_fd = -1;
    s->out_fd = -1;
    if (s->pid > 0) {
        u64 deadline = os_now_ns() + 5000ULL * 1000000ULL;
        b32 done = 0;
        while (os_now_ns() < deadline) {
            i32 status = 0;
            if (os_child_try_reap(s->pid, &status)) {
                s->pid = 0;
                okay = os_child_status_ok(status);
                done = 1;
                break;
            }
            os_sleep_ms(5);
        }
        if (!done) {
            mp_session_kill(s);
            okay = 0;
        }
    }
    s->live = 0;
    if (g_active == s) g_active = NULL;
    return okay;
}

void mp_abort_session(void) {
    if (g_active && g_active->live) {
        (void)mp_stop(g_active);
    }
    g_active = NULL;
}

static b32 mp_send_line(MpSession *s, const char *line, usize len) {
    u64 deadline = os_now_ns() + 10000ULL * 1000000ULL;
    if (!os_ipc_write_deadline(s->in_fd, line, len, deadline)) return 0;
    s->len = 0;
    s->resp[0] = '\0';
    for (i32 n = 0; n < 200000 && s->len + 1 < MP_RESP_CAP; n++) {
        isize got = os_ipc_read_some_deadline(s->out_fd, s->resp + s->len,
                                              MP_RESP_CAP - s->len - 1, deadline);
        if (got <= 0) return 0;
        s->len += (usize)got;
        s->resp[s->len] = '\0';
        if (s->len >= 5 && MemoryMatch(s->resp + s->len - 5, "\nEND\n", 5)) {
            s->resp[s->len - 5] = '\0';
            s->len -= 5;
            return 1;
        }
    }
    return 0;
}

const char *mp_cmd(MpSession *s, const char *fmt, ...) {
    if (!s || !s->live) {
        os_stderr_fmt("mp_cmd: session not live\n");
        return NULL;
    }
    va_list ap;
    va_start(ap, fmt);
    usize need = cstr_vfmt(g_cmd, sizeof(g_cmd) - 2, fmt, ap);
    va_end(ap);
    if (need + 2 >= sizeof(g_cmd)) {
        os_stderr_fmt("mp_cmd: command too long\n");
        return NULL;
    }
    g_cmd[need++] = '\n';
    g_cmd[need] = '\0';
    if (!mp_send_line(s, g_cmd, need)) {
        os_stderr_fmt("mp_cmd failed: %s\n", g_cmd);
        mp_session_fail(s);
        return NULL;
    }
    return s->resp;
}

const char *mp_ok(MpSession *s, const char *fmt, ...) {
    char line[MP_CMD_CAP];
    va_list ap;
    va_start(ap, fmt);
    cstr_vfmt(line, sizeof(line), fmt, ap);
    va_end(ap);
    const char *reply = mp_cmd(s, "%s", line);
    if (!reply || !cstr_starts_with(reply, "OK")) {
        os_stderr_fmt("mp_ok failed: %s => %.600s\n", line, reply ? reply : "(null)");
        return NULL;
    }
    return reply;
}

b32 mp_expect(const char *reply, const char *needle) {
    return reply && needle && cstr_find(reply, needle) != NULL;
}

b32 mp_step(MpSession *s, i32 n) {
    return mp_ok(s, "step %d 16.67", n) != NULL;
}

const char *mp_step_dt(MpSession *s, i32 n, f64 dt_ms) {
    return mp_ok(s, "step %d %.2f", n, dt_ms);
}

b32 mp_wait_scan(MpSession *s, i32 expected) {
    char a[96];
    char b[96];
    cstr_fmt(a, sizeof(a), "Music (%d ", expected);
    cstr_fmt(b, sizeof(b), "ライブラリ (%d ", expected);
    for (i32 tries = 0; tries < 40; tries++) {
        if (!mp_step(s, 2)) return 0;
        if (mp_texts_has(s, a) || mp_texts_has(s, b)) return 1;
        os_sleep_ms(30);
    }
    os_stderr_fmt("wait_scan did not find %d tracks\n", expected);
    return 0;
}

void mp_ctrl_key(MpSession *s, const char *key) {
    (void)mp_ok(s, "input keydown ctrl");
    (void)mp_key(s, key);
    (void)mp_step(s, 1);
    (void)mp_ok(s, "input keyup ctrl");
    (void)mp_step(s, 2);
}

void mp_shift_click(MpSession *s, i32 x, i32 y) {
    (void)mp_ok(s, "input keydown shift");
    (void)mp_click_at(s, x, y);
    (void)mp_step(s, 1);
    (void)mp_ok(s, "input keyup shift");
    (void)mp_step(s, 2);
}

b32 mp_click_widget(MpSession *s, const char *key) {
    return mp_ok(s, "input click-widget %s", key) != NULL;
}

b32 mp_key(MpSession *s, const char *key) {
    return mp_ok(s, "input key %s", key) != NULL;
}

b32 mp_keydown(MpSession *s, const char *key) {
    return mp_ok(s, "input keydown %s", key) != NULL;
}

b32 mp_keyup(MpSession *s, const char *key) {
    return mp_ok(s, "input keyup %s", key) != NULL;
}

b32 mp_click_at(MpSession *s, i32 x, i32 y) {
    return mp_ok(s, "input click %d %d", x, y) != NULL;
}

b32 mp_rclick_at(MpSession *s, i32 x, i32 y) {
    return mp_ok(s, "input rclick %d %d", x, y) != NULL;
}

b32 mp_mousedown(MpSession *s, i32 x, i32 y) {
    return mp_ok(s, "input mousedown %d %d", x, y) != NULL;
}

b32 mp_mouseup(MpSession *s, i32 x, i32 y) {
    return mp_ok(s, "input mouseup %d %d", x, y) != NULL;
}

b32 mp_move(MpSession *s, i32 x, i32 y) {
    return mp_ok(s, "input move %d %d", x, y) != NULL;
}

b32 mp_scroll(MpSession *s, i32 dx, i32 dy) {
    return mp_ok(s, "input scroll %d %d", dx, dy) != NULL;
}

b32 mp_input_text(MpSession *s, const char *fmt, ...) {
    char text[2048];
    char cmd[MP_CMD_CAP];
    va_list ap;
    va_start(ap, fmt);
    cstr_vfmt(text, sizeof(text), fmt, ap);
    va_end(ap);
    cstr_fmt(cmd, sizeof(cmd), "input text %s", text);
    const char *reply = mp_cmd(s, "%s", cmd);
    return reply && cstr_starts_with(reply, "OK");
}

static const char *find_after(const char *line, const char *needle) {
    const char *at = cstr_find(line, needle);
    return at ? at + cstr_len(needle) : NULL;
}

static i32 parse_i32_field(const char *line, const char *needle, i32 fallback) {
    const char *at = find_after(line, needle);
    if (!at) return fallback;
    return (i32)cstr_parse_i64_prefix(at, NULL);
}

static b32 parse_widget_line(const char *line, MpWidget *w) {
    MemoryZeroStruct(w);
    const char *q1 = find_after(line, "WIDGET \"");
    if (!q1) return 0;
    const char *q2 = cstr_find_char(q1, '"');
    if (!q2) return 0;
    usize klen = (usize)(q2 - q1);
    if (klen >= sizeof(w->key)) klen = sizeof(w->key) - 1u;
    MemoryCopy(w->key, q1, klen);
    w->key[klen] = '\0';
    w->x = parse_i32_field(line, " x=", 0);
    w->y = parse_i32_field(line, " y=", 0);
    w->w = parse_i32_field(line, " w=", 0);
    w->h = parse_i32_field(line, " h=", 0);
    w->cx = parse_i32_field(line, " cx=", 0);
    w->cy = parse_i32_field(line, " cy=", 0);
    const char *lab = find_after(line, " label=\"");
    if (lab) {
        const char *lend = cstr_find_char(lab, '"');
        if (lend) {
            usize llen = (usize)(lend - lab);
            if (llen >= sizeof(w->label)) llen = sizeof(w->label) - 1u;
            MemoryCopy(w->label, lab, llen);
            w->label[llen] = '\0';
            w->disabled = cstr_find(lend + 1, "disabled=1") != NULL;
        }
    }
    return 1;
}

b32 mp_widgets(MpSession *s, MpWidgets *w) {
    MemoryZeroStruct(w);
    const char *reply = mp_cmd(s, "dump layout widgets");
    if (!reply) return 0;
    const char *p = reply;
    while (*p) {
        const char *nl = cstr_find_char(p, '\n');
        usize len = nl ? (usize)(nl - p) : (usize)cstr_len(p);
        char line[1024];
        usize copy = len < sizeof(line) - 1u ? len : sizeof(line) - 1u;
        MemoryCopy(line, p, copy);
        line[copy] = '\0';
        if (cstr_starts_with(line, "WIDGET \"") && w->count < MP_MAX_WIDGETS) {
            if (parse_widget_line(line, &w->items[w->count])) w->count++;
        }
        if (!nl) break;
        p = nl + 1;
    }
    return 1;
}

const MpWidget *mp_widget(MpWidgets *w, const char *key) {
    for (i32 i = 0; i < w->count; i++) {
        if (cstr_eq(w->items[i].key, key)) return &w->items[i];
    }
    return NULL;
}

const MpWidget *mp_widget_row(MpWidgets *w, const char *prefix, const char *label_sub) {
    for (i32 i = 0; i < w->count; i++) {
        if (cstr_starts_with(w->items[i].key, prefix) &&
            (!label_sub || cstr_find(w->items[i].label, label_sub))) {
            return &w->items[i];
        }
    }
    return NULL;
}

i32 mp_widget_prefix_count(MpWidgets *w, const char *prefix) {
    i32 n = 0;
    for (i32 i = 0; i < w->count; i++) {
        if (cstr_starts_with(w->items[i].key, prefix)) n++;
    }
    return n;
}

b32 mp_widget_exists(MpSession *s, const char *key) {
    MpWidgets w;
    if (!mp_widgets(s, &w)) return 0;
    return mp_widget(&w, key) != NULL;
}

b32 mp_widget_row_exists(MpSession *s, const char *prefix, const char *label_sub) {
    MpWidgets w;
    if (!mp_widgets(s, &w)) return 0;
    return mp_widget_row(&w, prefix, label_sub) != NULL;
}

b32 mp_widget_label_has(MpSession *s, const char *key, const char *sub) {
    MpWidgets w;
    if (!mp_widgets(s, &w)) return 0;
    const MpWidget *widget = mp_widget(&w, key);
    return widget && cstr_find(widget->label, sub) != NULL;
}

b32 mp_widget_label_eq(MpSession *s, const char *key, const char *expected) {
    MpWidgets w;
    if (!mp_widgets(s, &w)) return 0;
    const MpWidget *widget = mp_widget(&w, key);
    return widget && cstr_eq(widget->label, expected);
}

b32 mp_widget_disabled(MpSession *s, const char *key) {
    MpWidgets w;
    if (!mp_widgets(s, &w)) return 0;
    const MpWidget *widget = mp_widget(&w, key);
    return widget && widget->disabled;
}

b32 mp_widget_row_key(MpSession *s, const char *prefix, const char *label_sub,
                      char *out, usize cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    MpWidgets w;
    if (!mp_widgets(s, &w)) return 0;
    const MpWidget *row = mp_widget_row(&w, prefix, label_sub);
    if (!row) return 0;
    s8_copy_z(s8_from_cstr(row->key), out, cap);
    return 1;
}

static b32 parse_text_line(const char *line, MpText *t) {
    MemoryZeroStruct(t);
    if (!cstr_starts_with(line, "TEXT ")) return 0;
    const char *p = line + 5;
    t->x = (i32)cstr_parse_i64_prefix(p, &p);
    t->y = (i32)cstr_parse_i64_prefix(p, &p);
    const char *font = cstr_find(p, "font=");
    if (!font) return 0;
    const char *q = cstr_find_char(font, '"');
    if (!q) return 0;
    q++;
    const char *end = cstr_find_last_char(line, '"');
    if (!end || end < q) return 0;
    usize len = (usize)(end - q);
    if (len >= sizeof(t->text)) len = sizeof(t->text) - 1u;
    MemoryCopy(t->text, q, len);
    t->text[len] = '\0';
    return 1;
}

b32 mp_texts(MpSession *s, MpTexts *t) {
    MemoryZeroStruct(t);
    const char *reply = mp_cmd(s, "dump layout text");
    if (!reply) return 0;
    const char *p = reply;
    while (*p) {
        const char *nl = cstr_find_char(p, '\n');
        usize len = nl ? (usize)(nl - p) : (usize)cstr_len(p);
        char line[1024];
        usize copy = len < sizeof(line) - 1u ? len : sizeof(line) - 1u;
        MemoryCopy(line, p, copy);
        line[copy] = '\0';
        if (cstr_starts_with(line, "TEXT ") && t->count < MP_MAX_TEXTS) {
            if (parse_text_line(line, &t->items[t->count])) t->count++;
        }
        if (!nl) break;
        p = nl + 1;
    }
    return 1;
}

b32 mp_texts_has(MpSession *s, const char *needle) {
    MpTexts t;
    if (!mp_texts(s, &t)) return 0;
    for (i32 i = 0; i < t.count; i++) {
        if (cstr_find(t.items[i].text, needle)) return 1;
    }
    return 0;
}

b32 mp_texts_has_all(MpSession *s, const char *a, const char *b) {
    MpTexts t;
    if (!mp_texts(s, &t)) return 0;
    for (i32 i = 0; i < t.count; i++) {
        if (cstr_find(t.items[i].text, a) && cstr_find(t.items[i].text, b)) return 1;
    }
    return 0;
}

b32 mp_texts_has_prefix_and(MpSession *s, const char *prefix, const char *sub) {
    MpTexts t;
    if (!mp_texts(s, &t)) return 0;
    for (i32 i = 0; i < t.count; i++) {
        if (cstr_starts_with(t.items[i].text, prefix) && cstr_find(t.items[i].text, sub)) return 1;
    }
    return 0;
}

b32 mp_texts_has_any(MpSession *s, const char *a, const char *b) {
    return mp_texts_has(s, a) || mp_texts_has(s, b);
}

b32 mp_texts_has_exact(MpSession *s, const char *needle) {
    MpTexts t;
    if (!mp_texts(s, &t)) return 0;
    for (i32 i = 0; i < t.count; i++) {
        if (cstr_eq(t.items[i].text, needle)) return 1;
    }
    return 0;
}

b32 mp_texts_x(MpSession *s, const char *needle, i32 *out_x) {
    MpTexts t;
    if (!mp_texts(s, &t)) return 0;
    for (i32 i = 0; i < t.count; i++) {
        if (cstr_find(t.items[i].text, needle)) {
            if (out_x) *out_x = t.items[i].x;
            return 1;
        }
    }
    return 0;
}

b32 mp_texts_join(MpSession *s, char *out, usize cap) {
    MpTexts t;
    if (!mp_texts(s, &t)) return 0;
    StrBuf sb = sb_from_buf(out, (u64)cap);
    for (i32 i = 0; i < t.count; i++) {
        if (i > 0) sb_cstr(&sb, " | ");
        sb_cstr(&sb, t.items[i].text);
    }
    return 1;
}

static char *trim_span(char *s) {
    while (*s == ' ' || *s == '\t' || *s == '\r') s++;
    usize len = (usize)cstr_len(s);
    while (len > 0u && (s[len - 1u] == ' ' || s[len - 1u] == '\t' || s[len - 1u] == '\r')) {
        s[--len] = '\0';
    }
    return s;
}

b32 mp_state_get(MpSession *s, const char *key, char *out, usize cap) {
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    const char *reply = mp_cmd(s, "dump state");
    if (!reply) return 0;
    usize klen = (usize)cstr_len(key);
    const char *p = reply;
    b32 found = 0;
    while (*p) {
        const char *nl = cstr_find_char(p, '\n');
        usize len = nl ? (usize)(nl - p) : (usize)cstr_len(p);
        char line[2048];
        usize copy = len < sizeof(line) - 1u ? len : sizeof(line) - 1u;
        MemoryCopy(line, p, copy);
        line[copy] = '\0';
        if (!cstr_starts_with(line, "OK ")) {
            char *eq = (char *)cstr_find_char(line, '=');
            if (eq) {
                *eq = '\0';
                char *k = trim_span(line);
                if (cstr_eq(k, key)) {
                    s8_copy_z(s8_from_cstr(trim_span(eq + 1)), out, cap);
                    found = 1;
                }
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    (void)klen;
    return found;
}

b32 mp_state_unquoted(MpSession *s, const char *key, char *out, usize cap) {
    char raw[2048];
    if (!mp_state_get(s, key, raw, sizeof(raw))) return 0;
    usize len = (usize)cstr_len(raw);
    const char *p = raw;
    if (len >= 2u && p[0] == '"' && p[len - 1u] == '"') {
        p++;
        len -= 2u;
    }
    if (len >= cap) len = cap - 1u;
    MemoryCopy(out, p, len);
    out[len] = '\0';
    return 1;
}

b32 mp_state_eq(MpSession *s, const char *key, const char *expected) {
    char v[2048];
    if (!mp_state_get(s, key, v, sizeof(v))) return 0;
    return cstr_eq(v, expected);
}

b32 mp_state_contains(MpSession *s, const char *key, const char *needle) {
    char v[2048];
    if (!mp_state_get(s, key, v, sizeof(v))) return 0;
    return cstr_find(v, needle) != NULL;
}

b32 mp_state_eq_unquoted(MpSession *s, const char *key, const char *expected) {
    char v[2048];
    if (!mp_state_unquoted(s, key, v, sizeof(v))) return 0;
    return cstr_eq(v, expected);
}

i32 mp_state_i32(MpSession *s, const char *key) {
    char v[256];
    if (!mp_state_get(s, key, v, sizeof(v))) return 0;
    return (i32)cstr_parse_i64_prefix(v, NULL);
}

f64 mp_state_f64(MpSession *s, const char *key) {
    char v[256];
    if (!mp_state_get(s, key, v, sizeof(v))) return 0.0;
    return cstr_parse_f64_prefix(v, NULL);
}

const char *mp_lstrip_arrow(const char *s) {
    for (;;) {
        if (s[0] == ' ') {
            s++;
        } else if ((u8)s[0] == 0xE2u && (u8)s[1] == 0x96u && (u8)s[2] == 0xB8u) {
            s += 3;
        } else {
            return s;
        }
    }
}

b32 mp_audit_ok(MpSession *s) {
    const char *reply = mp_cmd(s, "audit layout");
    if (!reply || !cstr_find(reply, "issues=0")) {
        os_stderr_fmt("audit layout failed: %.600s\n", reply ? reply : "(null)");
        return 0;
    }
    return 1;
}

b32 mp_file_contains(const char *path, const char *needle) {
    usize len = 0;
    u8 *data = os_file_read_alloc(path, 4u * 1024u * 1024u, &len);
    if (!data) return 0;
    (void)len;
    b32 found = cstr_find((const char *)data, needle) != NULL;
    os_mem_free(data);
    return found;
}

b32 mp_file_set_mtime(const char *path, i64 sec, i64 nsec) {
    return os_file_set_time(path, sec, nsec);
}

b32 mp_file_stamp_now(const char *path, OsFileStamp *out) {
    return os_file_stamp(path, out);
}

b32 mp_write_file(const char *path, const void *data, usize len) {
    if (!os_dir_ensure_parent(path)) return 0;
    return os_file_write_all(path, data, len);
}

b32 mp_write_text(const char *path, const char *text) {
    return mp_write_file(path, text, (usize)cstr_len(text));
}

b32 mp_pathf(char *out, usize cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    usize n = cstr_vfmt(out, cap, fmt, ap);
    va_end(ap);
    return n > 0 && n < cap;
}
