#include "base.h"
#include "os.h"

#define CHECK(cond) do { if (!(cond)) { os_stderr_fmt("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static i32 run_cmd(const char *const *argv, const char *const *env, char *out, usize out_cap) {
    u8 *buf = NULL;
    usize len = 0;
    i32 code = -1;
    if (out && out_cap) out[0] = '\0';
    if (!os_exec_capture(NULL, argv, env, 15000, 65536, &buf, &len, &code)) {
        os_mem_free(buf);
        return -1;
    }
    if (out && out_cap) {
        usize n = len < out_cap - 1 ? len : out_cap - 1;
        if (buf && n > 0) MemoryCopy(out, buf, n);
        out[n] = '\0';
    }
    os_mem_free(buf);
    return code;
}

static i32 wait_for_file(const char *path, u32 timeout_ms) {
    i64 deadline = os_now_ms() + (i64)timeout_ms;
    for (i32 spin = 0; spin < 400; ++spin) {
        if (os_file_exists(path)) return 1;
        if (os_now_ms() >= deadline) break;
        os_sleep_ms(15);
    }
    return 0;
}

int main(void) {
    char root[OS_PATH_MAX];
    char state_home[OS_PATH_MAX];
    if (!os_temp_dir_create("tm-standalone-root", root, sizeof(root))) return 1;
    if (!os_temp_dir_create("tm-standalone-state", state_home, sizeof(state_home))) return 1;
    char path[OS_PATH_MAX];
    char sub[OS_PATH_MAX];
    cstr_fmt(sub, sizeof(sub), "%s/sub", root);
    CHECK(os_dir_ensure(sub) != 0);
    cstr_fmt(path, sizeof(path), "%s/a.txt", root);
    CHECK(os_file_write_all(path, "hello treemap\nsecond line\n", 25));
    cstr_fmt(path, sizeof(path), "%s/sub/big.bin", root);
    u8 big[10000];
    MemoryZero(big, sizeof(big));
    CHECK(os_file_write_all(path, big, sizeof(big)));

    char env_state[OS_PATH_MAX + 32];
    cstr_fmt(env_state, sizeof(env_state), "XDG_STATE_HOME=%s", state_home);
    char env_sock[OS_PATH_MAX + 40];
    char sock[OS_PATH_MAX];
    cstr_fmt(sock, sizeof(sock), "%s/ctl.sock", state_home);
    cstr_fmt(env_sock, sizeof(env_sock), "FASTC_TREEMAP_CTL_SOCK=%s", sock);
    const char *env_query[] = { env_state, NULL };
    const char *env_ctl[] = { env_state, env_sock, NULL };

    char out[8192];
    const char *q_status[] = { FASTC_TREEMAP_BIN, "query", "--root", root, "status", NULL };
    CHECK(run_cmd(q_status, env_query, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"ok\":true") != NULL);
    CHECK(cstr_find(out, "\"files\":2") != NULL);
    CHECK(cstr_find(out, "\"scanning\":false") != NULL);
    const char *q_top[] = { FASTC_TREEMAP_BIN, "query", "--root", root, "top", NULL };
    CHECK(run_cmd(q_top, env_query, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "sub/big.bin") != NULL);
    CHECK(cstr_find(out, "a.txt") != NULL);
    const char *q_sizes[] = { FASTC_TREEMAP_BIN, "query", "--root", root, "sizes", "", "--limit", "1", NULL };
    CHECK(run_cmd(q_sizes, env_query, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "sub/big.bin") == NULL);
    CHECK(cstr_find(out, "\"name\":\"sub\"") != NULL);
    const char *q_search[] = { FASTC_TREEMAP_BIN, "query", "--root", root, "search", "big", NULL };
    CHECK(run_cmd(q_search, env_query, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "sub/big.bin") != NULL);
    const char *q_read[] = { FASTC_TREEMAP_BIN, "query", "--root", root, "read", "a.txt", NULL };
    CHECK(run_cmd(q_read, env_query, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "hello treemap") != NULL);

    const char *q_mkdir[] = { FASTC_TREEMAP_BIN, "query", "--root", root, "mkdir", "made", NULL };
    CHECK(run_cmd(q_mkdir, env_query, out, sizeof(out)) == 0);
    cstr_fmt(path, sizeof(path), "%s/made", root);
    CHECK(os_file_exists(path));
    const char *q_trash[] = { FASTC_TREEMAP_BIN, "query", "--root", root, "delete", "made", NULL };
    CHECK(run_cmd(q_trash, env_query, out, sizeof(out)) == 0);
    CHECK(!os_file_exists(path));
    const char *q_undo[] = { FASTC_TREEMAP_BIN, "query", "--root", root, "undo", NULL };
    CHECK(run_cmd(q_undo, env_query, out, sizeof(out)) == 0);
    CHECK(os_file_exists(path));
    const char *q_redo[] = { FASTC_TREEMAP_BIN, "query", "--root", root, "redo", NULL };
    CHECK(run_cmd(q_redo, env_query, out, sizeof(out)) == 0);
    CHECK(!os_file_exists(path));
    const char *q_perm[] = { FASTC_TREEMAP_BIN, "query", "--root", root, "delete", "--permanent", "sub/big.bin", NULL };
    CHECK(run_cmd(q_perm, env_query, out, sizeof(out)) == 0);
    cstr_fmt(path, sizeof(path), "%s/sub/big.bin", root);
    CHECK(!os_file_exists(path));

    /* Running UI (headless) over the local control socket. */
    const char *app_argv[] = { FASTC_TREEMAP_BIN, "--headless", "--root", root, "--ctl-socket", sock, NULL };
    char spawn_err[160];
    i64 pid = os_child_spawn(app_argv, env_query, NULL, NULL, spawn_err, sizeof(spawn_err));
    CHECK(pid > 0);
    CHECK(wait_for_file(sock, 4000) != 0);
    const char *c_status[] = { FASTC_TREEMAP_BIN, "ctl", "status", NULL };
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"ok\":true") != NULL);
    CHECK(cstr_find(out, "\"lens\":") != NULL);
    const char *c_open[] = { FASTC_TREEMAP_BIN, "ctl", "open", "a.txt", NULL };
    CHECK(run_cmd(c_open, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"viewer_open\":true") != NULL);
    CHECK(cstr_find(out, "\"preview_path\":\"a.txt\"") != NULL);
    const char *c_lens[] = { FASTC_TREEMAP_BIN, "ctl", "lens", "Git diff", NULL };
    CHECK(run_cmd(c_lens, env_ctl, out, sizeof(out)) == 0);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"lens\":4") != NULL);
    const char *c_quit[] = { FASTC_TREEMAP_BIN, "ctl", "quit", NULL };
    CHECK(run_cmd(c_quit, env_ctl, out, sizeof(out)) == 0);
    i32 child_status = 0;
    if (!os_child_wait(pid, &child_status)) {
        os_child_terminate(pid, 1);
        os_child_wait(pid, &child_status);
    }
    os_child_terminate(pid, 1);

    char app_state[OS_PATH_MAX];
    cstr_fmt(app_state, sizeof(app_state), "%s/treemap", state_home);
    os_dir_remove_tree(app_state);
    os_dir_remove_tree(root);
    os_dir_remove_tree(state_home);
    os_stdout_write("treemap standalone test OK\n", 27);
    return 0;
}
