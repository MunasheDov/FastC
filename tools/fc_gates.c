#include "base.h"
#include "os.h"

/* Native headless verification gates: layout, stale, perf, clang, contracts. */

enum {
    GATE_SESSION_BUF = 512 * 1024,
    GATE_SESSION_REPLY = 512 * 1024,
    GATE_PATH_MAX = 1024,
    GATE_ENV_MAX = 8,
    GATE_MAX_TARGETS = 64,
};

typedef struct {
    i64 pid;
    i32 in_fd;
    i32 out_fd;
    char *io;
    usize io_len;
    char *reply;
    b32 live;
    b32 owns_workdir;
    char workdir[GATE_PATH_MAX];
} GateSession;

typedef struct {
    i32 checks;
    i32 failures;
} GateCounts;

static void gate_check_ok(GateCounts *c, const char *fmt, ...) {
    (void)fmt;
    c->checks++;
}

static void gate_fail(GateCounts *c, const char *fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    cstr_vfmt(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    os_stderr_fmt("FAIL %s\n", buf);
    c->failures++;
}

static b32 str_contains(const char *text, const char *needle) {
    return text && cstr_find(text, needle) != NULL;
}

static b32 str_starts_ok(const char *text) {
    return text && cstr_starts_with(text, "OK");
}

static b32 parse_u64_field(const char *text, const char *key, u64 *out) {
    if (!text || !key) return 0;
    const char *at = cstr_find(text, key);
    if (!at) return 0;
    at += cstr_len(key);
    while (*at == ' ' || *at == '\t') at++;
    const char *end = NULL;
    u64 value = cstr_parse_u64_prefix(at, 10, &end);
    if (!end || end == at) return 0;
    if (out) *out = value;
    return 1;
}

static b32 session_open(GateSession *s, const char *app, const char *size,
                        const char *const *extra_env, const char *workdir) {
    MemoryZeroStruct(s);
    s->in_fd = -1;
    s->out_fd = -1;
    if (workdir && workdir[0]) {
        if (cstr_fmt(s->workdir, sizeof(s->workdir), "%s", workdir) >= sizeof(s->workdir)) return 0;
        s->owns_workdir = 0;
    } else {
        if (!os_temp_dir_create("fastc-gate", s->workdir, sizeof(s->workdir))) return 0;
        s->owns_workdir = 1;
    }
    char xdg_state[GATE_PATH_MAX];
    char xdg_config[GATE_PATH_MAX];
    char status_path[GATE_PATH_MAX];
    char env_state[GATE_PATH_MAX + 32];
    char env_config[GATE_PATH_MAX + 32];
    if (cstr_fmt(xdg_state, sizeof(xdg_state), "%s/xdg_state", s->workdir) >= sizeof(xdg_state) ||
        cstr_fmt(xdg_config, sizeof(xdg_config), "%s/xdg_config", s->workdir) >= sizeof(xdg_config) ||
        cstr_fmt(status_path, sizeof(status_path), "%s/status.log", s->workdir) >= sizeof(status_path)) {
        return 0;
    }
    (void)os_dir_ensure(xdg_state);
    (void)os_dir_ensure(xdg_config);
    cstr_fmt(env_state, sizeof(env_state), "XDG_STATE_HOME=%s", xdg_state);
    cstr_fmt(env_config, sizeof(env_config), "XDG_CONFIG_HOME=%s", xdg_config);
    const char *env[GATE_ENV_MAX + 4];
    i32 env_count = 0;
    env[env_count++] = env_state;
    env[env_count++] = env_config;
    if (extra_env) {
        for (i32 i = 0; extra_env[i] && env_count < GATE_ENV_MAX + 3; i++) {
            env[env_count++] = extra_env[i];
        }
    }
    env[env_count] = NULL;
    const char *args[] = {
        "bin/fastc", "--app", app, "--size", size ? size : "1280x800",
        "--headless", "--no-watch", "--stdio", "--split",
        "--status-out", status_path, NULL,
    };
    char error[256];
    s->pid = os_child_spawn(args, env, &s->in_fd, &s->out_fd, error, sizeof(error));
    if (s->pid <= 0) {
        s->pid = 0;
        os_stderr_fmt("gate session spawn failed: %s\n", error);
        return 0;
    }
    s->io = (char *)os_mem_alloc(GATE_SESSION_BUF);
    s->reply = (char *)os_mem_alloc(GATE_SESSION_REPLY);
    if (!s->io || !s->reply) {
        os_mem_free(s->io);
        os_mem_free(s->reply);
        return 0;
    }
    s->io[0] = '\0';
    s->reply[0] = '\0';
    s->live = 1;
    return 1;
}

static const char *session_cmd(GateSession *s, const char *text, u64 timeout_ms) {
    if (!s || !s->live || !text) return NULL;
    u64 deadline = os_now_ns() + timeout_ms * 1000000ULL;
    usize text_len = (usize)cstr_len(text);
    if (!os_ipc_write_deadline(s->in_fd, text, text_len, deadline) ||
        !os_ipc_write_deadline(s->in_fd, "\n", 1u, deadline)) {
        return NULL;
    }
    usize end_len = 5u;
    for (;;) {
        for (usize i = 0; i + end_len <= s->io_len; i++) {
            if (!MemoryMatch(s->io + i, "\nEND\n", end_len)) continue;
            usize reply_len = i;
            if (reply_len >= GATE_SESSION_REPLY) reply_len = GATE_SESSION_REPLY - 1u;
            MemoryCopy(s->reply, s->io, reply_len);
            s->reply[reply_len] = '\0';
            usize remain = s->io_len - (i + end_len);
            if (remain > 0u) MemoryCopy(s->io, s->io + i + end_len, remain);
            s->io_len = remain;
            s->io[remain] = '\0';
            return s->reply;
        }
        if (s->io_len + 1u >= GATE_SESSION_BUF) return NULL;
        isize got = os_ipc_read_some_deadline(s->out_fd, s->io + s->io_len,
                                              GATE_SESSION_BUF - s->io_len - 1u, deadline);
        if (got <= 0) return NULL;
        s->io_len += (usize)got;
        s->io[s->io_len] = '\0';
    }
}

static const char *session_ok(GateSession *s, const char *text, u64 timeout_ms) {
    const char *reply = session_cmd(s, text, timeout_ms ? timeout_ms : 15000u);
    if (!str_starts_ok(reply)) return NULL;
    return reply;
}

static void session_close(GateSession *s) {
    if (!s) return;
    if (s->live) {
        (void)session_cmd(s, "host_stop", 1000u);
        if (s->in_fd >= 0) os_fd_close(s->in_fd);
        if (s->out_fd >= 0) os_fd_close(s->out_fd);
        s->in_fd = -1;
        s->out_fd = -1;
        b32 reaped = 0;
        for (i32 i = 0; i < 50; i++) {
            i32 status = 0;
            if (os_child_try_reap(s->pid, &status)) {
                reaped = 1;
                break;
            }
            os_sleep_ms(10);
        }
        if (!reaped) {
            os_child_terminate_group(s->pid, 1);
            i32 status = 0;
            (void)os_child_wait(s->pid, &status);
        }
        s->pid = 0;
        s->live = 0;
    }
    os_mem_free(s->io);
    os_mem_free(s->reply);
    s->io = NULL;
    s->reply = NULL;
    if (s->owns_workdir && s->workdir[0]) {
        (void)os_dir_remove_tree(s->workdir);
        s->workdir[0] = '\0';
    }
}

static b32 wait_managerc_ready(GateSession *s) {
    u64 deadline = os_now_ns() + 8000000000ULL;
    for (i32 i = 0; i < 400 && os_now_ns() < deadline; i++) {
        if (!session_ok(s, "step 1", 15000u)) return 0;
        const char *tree = session_ok(s, "project tree", 15000u);
        if (tree && str_contains(tree, "scanning=0")) return 1;
        os_sleep_ms(20);
    }
    return 0;
}

static b32 audit_issues(const char *reply, u64 *out_issues) {
    if (!reply) return 0;
    if (!parse_u64_field(reply, "issues=", out_issues)) return 0;
    return 1;
}

static i32 gate_layout(GateCounts *c) {
    static const char *const small_apps[] = { "demo", "features", "controlpad", "tetris" };
    for (usize i = 0; i < ArrayCount(small_apps); i++) {
        char app_dir[64];
        cstr_fmt(app_dir, sizeof(app_dir), "apps/%s", small_apps[i]);
        GateSession s;
        if (!session_open(&s, app_dir, "1280x800", NULL, NULL)) {
            gate_fail(c, "layout:%s open failed", small_apps[i]);
            continue;
        }
        const char *step = session_ok(&s, "step 2", 15000u);
        const char *audit = step ? session_ok(&s, "audit layout", 15000u) : NULL;
        u64 issues = 0;
        if (!audit || !audit_issues(audit, &issues)) {
            gate_fail(c, "layout:%s audit failed", small_apps[i]);
        } else if (issues != 0u) {
            gate_fail(c, "layout:%s@1280x800 issues=%llu", small_apps[i], issues);
        } else {
            gate_check_ok(c, "layout:%s@1280x800", small_apps[i]);
        }
        session_close(&s);
    }
    static const char *const commands_1280[][18] = {
        { NULL },
        { "input click-widget p0_new_tab", "step 2", NULL },
        { "input click-widget p0_float", "step 2", NULL },
        { "input click-widget p1_close", "step 1", "input click-widget color_mode", "step 2", NULL },
        { "input key esc", "step 1", "project select host/main.c", "step 2",
          "input click-widget p0_split_h", "step 2", "input click-widget p2_view",
          "step 1", "input click-widget p2_view:Source", "step 2", NULL },
        { "input click-widget decisions_toggle", "step 2", NULL },
        { "input keydown ctrl", "input keydown shift", "input key p", "step 2",
          "input keyup shift", "input keyup ctrl", NULL },
        { "input key esc", "step 1", "input click-widget options_toggle", "step 2", NULL },
        { "input key esc", "step 1", "input click-widget p2_view", "step 1",
          "input click-widget p2_view:Recorder", "step 2", NULL },
        { "project history-sync", "step 1", "input click-widget p2_view",
          "input click-widget p2_view:Graph", "step 2", NULL },
    };
    static const char *const names_1280[] = {
        "default", "tabbed_pane", "floating_pane", "color_dropdown", "source_open",
        "inbox_open", "palette_open", "options_open", "recorder_open", "graph_open",
    };
    static const char *const commands_1040[][4] = {
        { NULL },
        { "input click-widget options_toggle", "step 2", NULL },
    };
    static const char *const names_1040[] = { "default", "options_open" };
    static const char *const sizes[] = { "1280x800", "1040x700" };
    for (usize si = 0; si < ArrayCount(sizes); si++) {
        GateSession s;
        if (!session_open(&s, "apps/managerc", sizes[si], NULL, NULL)) {
            gate_fail(c, "layout:managerc/%s open failed", sizes[si]);
            continue;
        }
        if (!wait_managerc_ready(&s)) {
            gate_fail(c, "layout:managerc/%s scan timed out", sizes[si]);
            session_close(&s);
            continue;
        }
        i32 state_count = si == 0 ? (i32)ArrayCount(names_1280) : (i32)ArrayCount(names_1040);
        for (i32 state = 0; state < state_count; state++) {
            const char *const *cmds = si == 0 ? commands_1280[state] : commands_1040[state];
            b32 sent = 1;
            for (i32 k = 0; cmds[k]; k++) {
                if (!session_ok(&s, cmds[k], 15000u)) {
                    sent = 0;
                    break;
                }
            }
            const char *name = si == 0 ? names_1280[state] : names_1040[state];
            const char *audit = sent ? session_ok(&s, "audit layout", 15000u) : NULL;
            u64 issues = 0;
            if (!sent || !audit || !audit_issues(audit, &issues)) {
                gate_fail(c, "layout:managerc/%s@%s failed", name, sizes[si]);
            } else if (issues != 0u) {
                gate_fail(c, "layout:managerc/%s@%s issues=%llu", name, sizes[si], issues);
            } else {
                gate_check_ok(c, "layout:managerc/%s@%s", name, sizes[si]);
            }
        }
        session_close(&s);
    }
    return c->failures;
}

static b32 extract_hash(const char *reply, char *out, usize cap) {
    const char *at = cstr_find(reply ? reply : "", "hash=");
    if (!at) return 0;
    at += 5u;
    usize n = 0;
    while (*at && *at != ' ' && *at != '\n' && *at != '\r' && n + 1u < cap) {
        out[n++] = *at++;
    }
    out[n] = '\0';
    return n > 0u;
}

static b32 stale_click_changes(GateSession *s, const char *key, const char *label, GateCounts *c) {
    char h0[32] = "", h1[32] = "", click[64];
    if (!extract_hash(session_ok(s, "dump layout hash", 15000u), h0, sizeof(h0))) {
        gate_fail(c, "%s missing initial hash", label);
        return 0;
    }
    cstr_fmt(click, sizeof(click), "input click-widget %s", key);
    if (!session_ok(s, click, 15000u) || !session_ok(s, "step 1", 15000u) ||
        !extract_hash(session_ok(s, "dump layout hash", 15000u), h1, sizeof(h1))) {
        gate_fail(c, "%s missing frame hash", label);
        return 0;
    }
    if (cstr_eq(h0, h1)) {
        gate_fail(c, "%s frame-1 hash unchanged (%s)", label, h0);
        return 0;
    }
    gate_check_ok(c, "%s (%s->%s)", label, h0, h1);
    return 1;
}

static i32 gate_stale(GateCounts *c) {
    static const char *const apps[] = { "apps/demo", "apps/features" };
    static const char *const keys[] = { "increment", "count" };
    for (usize i = 0; i < ArrayCount(apps); i++) {
        GateSession s;
        if (!session_open(&s, apps[i], "1280x800", NULL, NULL)) {
            gate_fail(c, "stale:%s open failed", apps[i]);
            continue;
        }
        char label[96];
        cstr_fmt(label, sizeof(label), "stale:%s", apps[i]);
        if (!session_ok(&s, "step 2", 15000u)) {
            gate_fail(c, "%s step failed", label);
            session_close(&s);
            continue;
        }
        (void)stale_click_changes(&s, keys[i], label, c);
        if (i == 0u) {
            const char *state = session_ok(&s, "dump state", 15000u);
            u64 counter = 0;
            b32 state_ok = state && parse_u64_field(state, "counter =", &counter) && counter == 1u;
            const char *rendered = session_ok(&s, "dump layout text", 15000u);
            if (!state_ok) {
                gate_fail(c, "stale:demo/state expected counter=1");
            } else if (!rendered || !str_contains(rendered, "Counter: 1")) {
                gate_fail(c, "stale:demo/render missing Counter: 1");
            } else {
                gate_check_ok(c, "stale:demo state/render");
            }
        }
        session_close(&s);
    }
    GateSession s;
    if (session_open(&s, "apps/managerc", "1280x800", NULL, NULL) && wait_managerc_ready(&s)) {
        static const char *const keys_m[] = {
            "wrappers_toggle", "decisions_toggle", "options_toggle", "p0_tm_more",
        };
        for (usize i = 0; i < ArrayCount(keys_m); i++) {
            char label[96];
            cstr_fmt(label, sizeof(label), "stale:managerc/%s", keys_m[i]);
            (void)stale_click_changes(&s, keys_m[i], label, c);
        }
    } else {
        gate_fail(c, "stale:managerc open/scan failed");
    }
    session_close(&s);
    return c->failures;
}

static b32 create_perf_fixture(const char *root) {
    const char *stb_rel = "third_party/stb/stb_truetype.h";
    char stb_dst_dir[GATE_PATH_MAX], stb_dst[GATE_PATH_MAX];
    if (cstr_fmt(stb_dst_dir, sizeof(stb_dst_dir), "%s/third_party/stb", root) >= sizeof(stb_dst_dir) ||
        cstr_fmt(stb_dst, sizeof(stb_dst), "%s/%s", root, stb_rel) >= sizeof(stb_dst)) return 0;
    if (!os_dir_ensure(stb_dst_dir)) return 0;
    usize slen = 0;
    u8 *sdata = os_file_read_alloc(stb_rel, 4 * 1024 * 1024, &slen);
    if (!sdata) return 0;
    b32 ok = os_file_write_all(stb_dst, sdata, slen);
    os_mem_free(sdata);
    if (!ok) return 0;
    char content[32768];
    for (i32 module = 0; module < 24 && ok; module++) {
        char dir[GATE_PATH_MAX];
        if (cstr_fmt(dir, sizeof(dir), "%s/src/module_%02d", root, module) >= sizeof(dir) || !os_dir_ensure(dir)) {
            ok = 0;
            break;
        }
        for (i32 unit = 0; unit < 24 && ok; unit++) {
            i32 lines = 8 + (module * 13 + unit * 37) % 192;
            StrBuf sb = sb_from_buf(content, sizeof(content));
            for (i32 i = 0; i < lines; i++) {
                sb_fmt(&sb, "int value_%d_%d_%d(void) { return %d; }\n", module, unit, i, i);
            }
            char path[GATE_PATH_MAX];
            if (cstr_fmt(path, sizeof(path), "%s/unit_%02d.c", dir, unit) >= sizeof(path) ||
                !os_file_write_all(path, content, sb.len)) {
                ok = 0;
                break;
            }
        }
    }
    return ok;
}

static i32 gate_perf(GateCounts *c, f64 budget_scale) {
    char td[GATE_PATH_MAX];
    if (!os_temp_dir_create("fastc-gate-prof", td, sizeof(td))) {
        gate_fail(c, "perf temp dir failed");
        return c->failures;
    }
    char project[GATE_PATH_MAX];
    char project_root[GATE_PATH_MAX];
    char trace_path[GATE_PATH_MAX];
    if (cstr_fmt(project, sizeof(project), "%s/project", td) >= sizeof(project) ||
        cstr_fmt(trace_path, sizeof(trace_path), "%s/managerc.spall", td) >= sizeof(trace_path) ||
        !os_dir_ensure(project) || !os_path_realpath(project, project_root, sizeof(project_root)) ||
        !create_perf_fixture(project)) {
        gate_fail(c, "perf fixture creation failed");
        os_dir_remove_tree(td);
        return c->failures;
    }
    char prof_env[GATE_PATH_MAX + 32];
    cstr_fmt(prof_env, sizeof(prof_env), "FASTC_PROF_PATH=%s", trace_path);
    char open_cmd[GATE_PATH_MAX + 32];
    cstr_fmt(open_cmd, sizeof(open_cmd), "project open %s", project);
    {
        const char *seed_env[] = { "FASTC_NO_PROF=1", "FASTC_NO_CLANG=1", NULL };
        GateSession seed;
        if (session_open(&seed, "apps/managerc", "1280x800", seed_env, td)) {
            (void)session_ok(&seed, open_cmd, 15000u);
        } else {
            gate_fail(c, "perf seed session failed");
        }
        session_close(&seed);
    }
    const char *measured_env[] = { prof_env, "FASTC_NO_PROF=0", "FASTC_NO_CLANG=1", NULL };
    GateSession s;
    if (!session_open(&s, "apps/managerc", "1280x800", measured_env, td) || !wait_managerc_ready(&s)) {
        gate_fail(c, "perf measured session failed");
        session_close(&s);
        (void)os_dir_remove_tree(td);
        return c->failures;
    }
    const char *tree = session_ok(&s, "project tree", 15000u);
    b32 tree_ok = tree && str_contains(tree, "tree_count=605 truncated=0");
    char root_line[GATE_PATH_MAX + 32];
    cstr_fmt(root_line, sizeof(root_line), "root=%s", project_root);
    const char *status = session_ok(&s, "project status", 15000u);
    b32 fixture_ok = 1;
    if (!status || !str_contains(status, root_line)) fixture_ok = 0;
    if (!tree_ok) fixture_ok = 0;
    if (!fixture_ok) gate_fail(c, "perf fixture mismatch");
    else gate_check_ok(c, "perf:fixture");
    static const char *const perf_cmds[] = {
        "step 5", "input click-widget wrappers_toggle", "step 3",
        "input click-widget wrappers_toggle", "step 3",
        "input click-widget p0_new_tab", "step 2",
        "project select third_party/stb/stb_truetype.h", "step 3", NULL,
    };
    for (i32 i = 0; perf_cmds[i]; i++) {
        if (!session_ok(&s, perf_cmds[i], 15000u)) gate_fail(c, "perf command failed: %s", perf_cmds[i]);
    }
    session_close(&s);
    if (!os_file_exists(trace_path)) {
        gate_fail(c, "perf:spall missing trace");
        (void)os_dir_remove_tree(td);
        return c->failures;
    }
    char b1[64], b2[64], b3[64], b4[64], b5[64], b6[64], b7[64], b8[64];
    cstr_fmt(b1, sizeof(b1), "guest_step=%.2f", 150.0 * budget_scale);
    cstr_fmt(b2, sizeof(b2), "guest_step=%.2f", 16.6 * budget_scale);
    cstr_fmt(b3, sizeof(b3), "guest_step=%.2f", 12.0 * budget_scale);
    cstr_fmt(b4, sizeof(b4), "tm_rebuild_layout=%.2f", 8.0 * budget_scale);
    cstr_fmt(b5, sizeof(b5), "tm_squarify=%.2f", 1.0 * budget_scale);
    cstr_fmt(b6, sizeof(b6), "tm_custom_draw=%.2f", 4.0 * budget_scale);
    cstr_fmt(b7, sizeof(b7), "tok_rebuild=%.2f", 5.0 * budget_scale);
    cstr_fmt(b8, sizeof(b8), "source_index=%.2f", 3.0 * budget_scale);
    const char *argv[] = {
        "bin/prof_dump", trace_path, "--quiet",
        "--budget", b1, "--budget-p95", b2, "--budget-avg", b3, "--budget-steady", b4,
        "--budget", b5, "--budget", b6, "--budget", b7, "--budget", b8, NULL,
    };
    u8 *out = NULL;
    usize out_len = 0;
    i32 exit_code = -1;
    if (!os_exec_capture_merged(NULL, argv, NULL, 20000u, 1024 * 1024, &out, &out_len, &exit_code) ||
        exit_code != 0) {
        gate_fail(c, "perf:managerc prof_dump failed (%d)", exit_code);
        if (out) os_stderr_fmt("%s\n", (const char *)out);
    } else {
        gate_check_ok(c, "perf:managerc budgets");
    }
    os_mem_free(out);
    (void)os_dir_remove_tree(td);
    return c->failures;
}

static b32 check_clang_file(GateCounts *c, const char *label, const char *dir, const char *app_c) {
    char inc_dir[GATE_PATH_MAX];
    cstr_fmt(inc_dir, sizeof(inc_dir), "-I%s", dir);
    const char *argv[] = {
        "clang", "-fsyntax-only", "-Wall", "-Wextra", inc_dir,
        "-Iinclude", "-Ithird_party/stb", app_c, NULL,
    };
    u8 *out = NULL;
    usize len = 0;
    i32 code = -1;
    b32 capture = os_exec_capture_merged(NULL, argv, NULL, 20000u, 1024 * 1024, &out, &len, &code);
    b32 bad = !capture || code != 0 || (out && (str_contains((const char *)out, "warning:") ||
                                                str_contains((const char *)out, "error:")));
    if (bad) {
        gate_fail(c, "%s clang diagnostics", label);
        if (out) os_stderr_fmt("%s\n", (const char *)out);
    } else {
        gate_check_ok(c, "%s", label);
    }
    os_mem_free(out);
    return !bad;
}

static i32 gate_clang(GateCounts *c) {
    GateSession s;
    if (!session_open(&s, "apps/demo", "1280x800", NULL, NULL)) {
        gate_fail(c, "clang:demo open failed");
    } else {
        const char *reply = NULL;
        u64 deadline = os_now_ns() + 10000000000ULL;
        for (i32 i = 0; i < 200 && os_now_ns() < deadline; i++) {
            if (!session_ok(&s, "step 1", 15000u)) break;
            reply = session_ok(&s, "warnings", 15000u);
            if (reply && str_contains(reply, "done=1")) break;
            os_sleep_ms(50);
        }
        u64 done = 0, errors = 1, warnings = 0;
        if (!reply || !parse_u64_field(reply, "done=", &done) || done != 1u) {
            gate_fail(c, "clang:demo async check did not finish");
        } else if (!parse_u64_field(reply, "errors=", &errors) ||
                   !parse_u64_field(reply, "warnings=", &warnings) || errors > 0u || warnings > 0u) {
            gate_fail(c, "clang:demo errors=%llu warnings=%llu", errors, warnings);
        } else {
            gate_check_ok(c, "clang:demo errors=0 warnings=0");
        }
        session_close(&s);
    }
    static const char *const roots[][2] = {
        { "apps", "clang:app" },
        { "plugins", "clang:plugin" },
        { "apps/managerc/plugins", "clang:managerc-plugin" },
    };
    for (usize r = 0; r < ArrayCount(roots); r++) {
        OsDir *dir = os_dir_open(roots[r][0]);
        if (!dir) continue;
        char name[128];
        OsStat st;
        while (os_dir_next_stat(dir, name, sizeof(name), &st)) {
            if (cstr_eq(name, ".") || cstr_eq(name, "..") || !st.is_dir) continue;
            if (r == 0u && cstr_eq(name, "demo")) continue;
            char sub[GATE_PATH_MAX], app_c[GATE_PATH_MAX], label[160];
            cstr_fmt(sub, sizeof(sub), "%s/%s", roots[r][0], name);
            cstr_fmt(app_c, sizeof(app_c), "%s/app.c", sub);
            if (!os_file_exists(app_c)) continue;
            cstr_fmt(label, sizeof(label), "%s/%s", roots[r][1], name);
            (void)check_clang_file(c, label, sub, app_c);
        }
        os_dir_close(dir);
    }
    return c->failures;
}

static b32 validate_contract_line(const char *line, const char *repo, char *bad_out, usize cap) {
    /* lock <16hex> <category> <path>:<line> | <title> | <note> */
    if (!cstr_starts_with(line, "lock ")) {
        cstr_fmt(bad_out, cap, "malformed contract line");
        return 0;
    }
    const char *p = line + 5;
    while (*p == ' ') p++;
    for (i32 i = 0; i < 16; i++) {
        if (!ascii_is_xdigit((u8)p[i])) {
            cstr_fmt(bad_out, cap, "malformed contract line");
            return 0;
        }
    }
    p += 16;
    while (*p == ' ') p++;
    while (*p && *p != ' ') p++;
    while (*p == ' ') p++;
    const char *path_start = p;
    const char *colon = NULL;
    while (*p && *p != ' ' && *p != '|') {
        if (*p == ':' && !colon) colon = p;
        p++;
    }
    if (!colon || colon == path_start || colon[1] < '0' || colon[1] > '9') {
        cstr_fmt(bad_out, cap, "malformed contract line");
        return 0;
    }
    while (*p == ' ') p++;
    if (*p != '|') {
        cstr_fmt(bad_out, cap, "malformed contract line");
        return 0;
    }
    usize plen = (usize)(colon - path_start);
    if (plen == 1u && path_start[0] == '.') return 1;
    char full[GATE_PATH_MAX];
    if (cstr_fmt(full, sizeof(full), "%s/%.*s", repo, (i32)plen, path_start) >= sizeof(full)) return 0;
    if (!os_file_exists(full)) {
        cstr_fmt(bad_out, cap, "locked target missing: %.*s", (i32)plen, path_start);
        return 0;
    }
    return 1;
}

static i32 gate_contracts(GateCounts *c, const char *repo_arg, b32 skip_redirects) {
    char repo[GATE_PATH_MAX];
    if (!os_path_realpath(repo_arg, repo, sizeof(repo))) {
        gate_fail(c, "contracts repo path invalid: %s", repo_arg);
        return c->failures;
    }
    if (!skip_redirects) {
        const char *argv[] = { "bin/fastc", "redirects", repo, "--check", NULL };
        u8 *out = NULL;
        usize len = 0;
        i32 code = -1;
        if (!os_exec_capture_merged(NULL, argv, NULL, 15000u, 1024 * 1024, &out, &len, &code) ||
            code != 0) {
            gate_fail(c, "contracts:redirects unresolved redirects or explain questions");
            if (out) os_stderr_fmt("%s\n", (const char *)out);
        } else {
            gate_check_ok(c, "contracts:redirects");
        }
        os_mem_free(out);
    }
    char path[GATE_PATH_MAX];
    cstr_fmt(path, sizeof(path), "%s/.managerc_contracts", repo);
    if (!os_file_exists(path)) {
        gate_check_ok(c, "contracts:file none");
        return c->failures;
    }
    usize data_len = 0;
    u8 *data = os_file_read_alloc(path, 1024 * 1024, &data_len);
    if (!data) {
        gate_fail(c, "contracts:file unreadable");
        return c->failures;
    }
    const char *p = (const char *)data;
    i32 valid = 0, bad = 0, lineno = 0;
    while (*p) {
        const char *nl = cstr_find_char(p, '\n');
        usize len = nl ? (usize)(nl - p) : (usize)cstr_len(p);
        lineno++;
        char line[1024];
        usize copy = len < sizeof(line) - 1u ? len : sizeof(line) - 1u;
        MemoryCopy(line, p, copy);
        line[copy] = '\0';
        while (copy > 0u && (line[copy - 1u] == '\r' || line[copy - 1u] == ' ')) line[--copy] = '\0';
        const char *trim = line;
        while (*trim == ' ' || *trim == '\t') trim++;
        if (*trim && *trim != '#') {
            char bad_msg[256];
            if (validate_contract_line(trim, repo, bad_msg, sizeof(bad_msg))) {
                valid++;
            } else {
                bad++;
                gate_fail(c, "contracts:.managerc_contracts:%d %s: %s", lineno, bad_msg, trim);
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    os_mem_free(data);
    if (bad == 0) gate_check_ok(c, "contracts:file %d valid", valid);
    return c->failures;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        os_stderr_fmt("usage: fc_gates <layout|stale|perf|clang|contracts> [--repo PATH] [--skip-redirects] [--budget-scale F]\n");
        return 2;
    }
    const char *gate = argv[1];
    const char *repo = ".";
    b32 skip_redirects = 0;
    f64 budget_scale = 1.0;
    char scale_env[32];
    if (os_env_get("FASTC_BUDGET_SCALE", scale_env, sizeof(scale_env)) && scale_env[0]) {
        budget_scale = cstr_parse_f64_prefix(scale_env, NULL);
        if (budget_scale <= 0.0) budget_scale = 1.0;
    }
    for (i32 i = 2; i < argc; i++) {
        if (cstr_eq(argv[i], "--repo") && i + 1 < argc) repo = argv[++i];
        else if (cstr_eq(argv[i], "--skip-redirects")) skip_redirects = 1;
        else if (cstr_eq(argv[i], "--budget-scale") && i + 1 < argc) budget_scale = cstr_parse_f64_prefix(argv[++i], NULL);
        else if (cstr_eq(argv[i], "--jobs") && i + 1 < argc) i++;
        else {
            os_stderr_fmt("ERR unknown argument: %s\n", argv[i]);
            return 2;
        }
    }
    GateCounts counts;
    MemoryZero(&counts, sizeof(counts));
    if (cstr_eq(gate, "layout")) gate_layout(&counts);
    else if (cstr_eq(gate, "stale")) gate_stale(&counts);
    else if (cstr_eq(gate, "perf")) gate_perf(&counts, budget_scale);
    else if (cstr_eq(gate, "clang")) gate_clang(&counts);
    else if (cstr_eq(gate, "contracts")) gate_contracts(&counts, repo, skip_redirects);
    else {
        os_stderr_fmt("ERR unknown gate: %s\n", gate);
        return 2;
    }
    if (counts.failures > 0) return 1;
    os_stdout_fmt("%s: %d checks ok\n", gate, counts.checks);
    return 0;
}
