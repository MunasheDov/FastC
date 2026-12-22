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

static i32 wait_ctl_has(const char *const *env, const char *const *argv,
                        const char *needle, u32 timeout_ms) {
    char out[8192];
    i64 deadline = os_now_ms() + (i64)timeout_ms;
    for (i32 spin = 0; spin < 400; ++spin) {
        if (run_cmd(argv, env, out, sizeof(out)) != -1 && cstr_find(out, needle)) return 1;
        if (os_now_ms() >= deadline) break;
        os_sleep_ms(25);
    }
    return 0;
}

static i32 write_lines(const char *path, i32 count) {
    char buf[512];
    usize off = 0;
    for (i32 i = 0; i < count && off + 5 < sizeof(buf); ++i) {
        MemoryCopy(buf + off, "line\n", 5);
        off += 5;
    }
    return os_file_write_all(path, buf, off);
}

int main(void) {
    char root[OS_PATH_MAX];
    char state_home[OS_PATH_MAX];
    if (!os_temp_dir_create("tm-standalone-root", root, sizeof(root))) return 1;
    if (!os_temp_dir_create("tm-standalone-state", state_home, sizeof(state_home))) return 1;
    char path[OS_PATH_MAX];
    char lines_root[OS_PATH_MAX];
    if (!os_temp_dir_create("tm-standalone-lines", lines_root, sizeof(lines_root))) return 1;
    cstr_fmt(path, sizeof(path), "%s/plain.txt", lines_root);
    CHECK(write_lines(path, 10) != 0);
    cstr_fmt(path, sizeof(path), "%s/notes.txt", lines_root);
    CHECK(write_lines(path, 30) != 0);
    cstr_fmt(path, sizeof(path), "%s/exec-tool", lines_root);
    CHECK(write_lines(path, 5) != 0);
    CHECK(os_file_make_executable(path) != 0);
    cstr_fmt(path, sizeof(path), "%s/tool.EXE", lines_root);
    CHECK(write_lines(path, 8) != 0);
    cstr_fmt(path, sizeof(path), "%s/data", lines_root);
    u8 binary[64] = {0};
    CHECK(os_file_write_all(path, binary, sizeof(binary)) != 0);

    char git_root[OS_PATH_MAX];
    if (!os_temp_dir_create("tm-standalone-git", git_root, sizeof(git_root))) return 1;
    char git_sub[OS_PATH_MAX];
    cstr_fmt(git_sub, sizeof(git_sub), "%s/src", git_root);
    CHECK(os_dir_ensure(git_sub) != 0);
    cstr_fmt(path, sizeof(path), "%s/root.txt", git_root);
    CHECK(os_file_write_all(path, "a\nb\n", 4));
    cstr_fmt(path, sizeof(path), "%s/a.txt", git_sub);
    CHECK(os_file_write_all(path, "x\ny\n", 4));
    {
        char gtmp[256];
        const char *g_init[] = { "git", "-C", git_root, "init", "-q", NULL };
        const char *g_email[] = { "git", "-C", git_root, "config", "user.email", "tm@example.invalid", NULL };
        const char *g_name[] = { "git", "-C", git_root, "config", "user.name", "Treemap Test", NULL };
        const char *g_add[] = { "git", "-C", git_root, "add", ".", NULL };
        const char *g_commit[] = { "git", "-C", git_root, "commit", "-q", "-m", "init", NULL };
        CHECK(run_cmd(g_init, NULL, gtmp, sizeof(gtmp)) == 0);
        CHECK(run_cmd(g_email, NULL, gtmp, sizeof(gtmp)) == 0);
        CHECK(run_cmd(g_name, NULL, gtmp, sizeof(gtmp)) == 0);
        CHECK(run_cmd(g_add, NULL, gtmp, sizeof(gtmp)) == 0);
        CHECK(run_cmd(g_commit, NULL, gtmp, sizeof(gtmp)) == 0);
    }
    cstr_fmt(path, sizeof(path), "%s/root.txt", git_root);
    CHECK(os_file_write_all(path, "a\nb\nc\n", 6));

    char git_parent[OS_PATH_MAX];
    if (!os_temp_dir_create("tm-standalone-nested", git_parent, sizeof(git_parent))) return 1;
    char nested_repo[OS_PATH_MAX];
    cstr_fmt(nested_repo, sizeof(nested_repo), "%s/repo", git_parent);
    CHECK(os_dir_ensure(nested_repo) != 0);
    cstr_fmt(path, sizeof(path), "%s/note.txt", nested_repo);
    CHECK(os_file_write_all(path, "one\n", 4));
    {
        char gtmp[256];
        const char *g_init[] = { "git", "-C", nested_repo, "init", "-q", NULL };
        const char *g_email[] = { "git", "-C", nested_repo, "config", "user.email", "tm@example.invalid", NULL };
        const char *g_name[] = { "git", "-C", nested_repo, "config", "user.name", "Treemap Test", NULL };
        const char *g_add[] = { "git", "-C", nested_repo, "add", ".", NULL };
        const char *g_commit[] = { "git", "-C", nested_repo, "commit", "-q", "-m", "init", NULL };
        CHECK(run_cmd(g_init, NULL, gtmp, sizeof(gtmp)) == 0);
        CHECK(run_cmd(g_email, NULL, gtmp, sizeof(gtmp)) == 0);
        CHECK(run_cmd(g_name, NULL, gtmp, sizeof(gtmp)) == 0);
        CHECK(run_cmd(g_add, NULL, gtmp, sizeof(gtmp)) == 0);
        CHECK(run_cmd(g_commit, NULL, gtmp, sizeof(gtmp)) == 0);
    }
    cstr_fmt(path, sizeof(path), "%s/note.txt", nested_repo);
    CHECK(os_file_write_all(path, "one\ntwo\n", 8));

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
    u64 seed_before = 0;
    u64 seed_after = 0;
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

    /* Query-mode status detects Git at the repo root and in subdirectories. */
    {
        const char *q_git[] = { FASTC_TREEMAP_BIN, "query", "--root", git_root, "status", NULL };
        CHECK(run_cmd(q_git, env_query, out, sizeof(out)) == 0);
        CHECK(cstr_find(out, "\"git_repo\":true") != NULL);
        CHECK(cstr_find(out, "\"git_modified\":1") != NULL);
        const char *q_git_sub[] = { FASTC_TREEMAP_BIN, "query", "--root", git_sub, "status", NULL };
        CHECK(run_cmd(q_git_sub, env_query, out, sizeof(out)) == 0);
        CHECK(cstr_find(out, "\"git_repo\":true") != NULL);
        CHECK(cstr_find(out, "\"git_modified\":0") != NULL);
    }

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

    /* Folder tile for header/double-click zoom and body/file behavior checks. */
    char dir_a[OS_PATH_MAX];
    cstr_fmt(dir_a, sizeof(dir_a), "%s/dirA", root);
    CHECK(os_dir_ensure(dir_a) != 0);
    cstr_fmt(path, sizeof(path), "%s/dirA/big.dat", root);
    u8 big_folder[50000];
    MemoryZero(big_folder, sizeof(big_folder));
    CHECK(os_file_write_all(path, big_folder, sizeof(big_folder)));
    cstr_fmt(path, sizeof(path), "%s/dirA/small.txt", root);
    CHECK(os_file_write_all(path, "small\n", 7));

    /* Disposable file for unified Ctrl+Z/Ctrl+Y routing checks in the running UI. */
    cstr_fmt(path, sizeof(path), "%s/undo-me.txt", root);
    CHECK(os_file_write_all(path, "undo\n", 5));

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
    /* Close the viewer, then exercise live preview dropdowns and overlays. */
    const char *c_back[] = { FASTC_TREEMAP_BIN, "ctl", "back", NULL };
    CHECK(run_cmd(c_back, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(200);
    const char *c_click_lens[] = { FASTC_TREEMAP_BIN, "ctl", "click", "860", "22", NULL };
    const char *c_hover_opt3[] = { FASTC_TREEMAP_BIN, "ctl", "hover", "860", "129", NULL };
    const char *c_click_opt3[] = { FASTC_TREEMAP_BIN, "ctl", "click", "860", "129", NULL };
    const char *c_esc[] = { FASTC_TREEMAP_BIN, "ctl", "key", "esc", NULL };
    CHECK(run_cmd(c_click_lens, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(200);
    CHECK(run_cmd(c_hover_opt3, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(200);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"lens\":4,\"lens_preview\":3") != NULL);
    CHECK(run_cmd(c_esc, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(200);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"lens\":4,\"lens_preview\":4") != NULL);
    CHECK(run_cmd(c_click_lens, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(200);
    CHECK(run_cmd(c_click_opt3, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(200);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"lens\":3,\"lens_preview\":3") != NULL);
    CHECK(run_cmd(c_lens, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(150);

    const char *c_click_prev[] = { FASTC_TREEMAP_BIN, "ctl", "click", "1055", "22", NULL };
    CHECK(run_cmd(c_click_prev, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(200);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"preview_enabled\":true") != NULL);
    CHECK(run_cmd(c_click_prev, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(200);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"preview_enabled\":false") != NULL);

    /* Folder tiles: header click zooms, clicking a child file opens the file, and H hides paths. */
    const char *c_lens_file[] = { FASTC_TREEMAP_BIN, "ctl", "lens", "File type", NULL };
    CHECK(run_cmd(c_lens_file, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(200);
    const char *c_hdr_click[] = { FASTC_TREEMAP_BIN, "ctl", "click", "200", "52", NULL };
    CHECK(run_cmd(c_hdr_click, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(350);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"zoom\":\"dirA\"") != NULL);
    /* The Up button beside the path leaves the zoom level. */
    const char *c_up_btn[] = { FASTC_TREEMAP_BIN, "ctl", "click", "89", "22", NULL };
    CHECK(run_cmd(c_up_btn, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(350);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"zoom\":\"\"") != NULL);
    const char *c_hover_body[] = { FASTC_TREEMAP_BIN, "ctl", "hover", "200", "300", NULL };
    CHECK(run_cmd(c_hover_body, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"hover\":\"dirA/big.dat\"") != NULL);
    const char *c_body_click[] = { FASTC_TREEMAP_BIN, "ctl", "click", "200", "300", NULL };
    CHECK(run_cmd(c_body_click, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(350);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"viewer_open\":true") != NULL);
    CHECK(run_cmd(c_back, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(200);

    /* Mouse Back leaves the viewer without undoing lens/preview settings. */
    const char *c_file_open[] = { FASTC_TREEMAP_BIN, "ctl", "open", "a.txt", NULL };
    const char *c_mouseback[] = { FASTC_TREEMAP_BIN, "ctl", "mouseback", NULL };
    CHECK(run_cmd(c_click_prev, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(200);
    CHECK(run_cmd(c_file_open, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_mouseback, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"viewer_open\":false") != NULL);
    CHECK(cstr_find(out, "\"preview_enabled\":true") != NULL);
    CHECK(cstr_find(out, "\"lens\":0") != NULL);
    const char *c_ctrl_z[] = { FASTC_TREEMAP_BIN, "ctl", "key", "ctrl+z", NULL };
    const char *c_ctrl_y[] = { FASTC_TREEMAP_BIN, "ctl", "key", "ctrl+y", NULL };
    CHECK(run_cmd(c_ctrl_z, env_ctl, out, sizeof(out)) == 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"preview_enabled\":false", 1500) != 0);
    CHECK(run_cmd(c_ctrl_y, env_ctl, out, sizeof(out)) == 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"preview_enabled\":true", 1500) != 0);
    CHECK(run_cmd(c_click_prev, env_ctl, out, sizeof(out)) == 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"preview_enabled\":false", 1500) != 0);

    /* Ctrl+Z/Y undo and redo file operations when those happened most recently. */
    const char *c_del_undo[] = { FASTC_TREEMAP_BIN, "ctl", "delete", "undo-me.txt", NULL };
    CHECK(run_cmd(c_del_undo, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(450);
    cstr_fmt(path, sizeof(path), "%s/undo-me.txt", root);
    CHECK(!os_file_exists(path));
    CHECK(run_cmd(c_ctrl_z, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(450);
    CHECK(os_file_exists(path));
    CHECK(run_cmd(c_ctrl_y, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(450);
    CHECK(!os_file_exists(path));

    const char *c_key_h[] = { FASTC_TREEMAP_BIN, "ctl", "key", "h", NULL };
    CHECK(run_cmd(c_hover_body, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(200);
    CHECK(run_cmd(c_key_h, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(350);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"hidden_count\":1") != NULL);
    const char *c_hidden_btn[] = { FASTC_TREEMAP_BIN, "ctl", "click", "755", "22", NULL };
    const char *c_hidden_item[] = { FASTC_TREEMAP_BIN, "ctl", "click", "1000", "84", NULL };
    CHECK(run_cmd(c_hidden_btn, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_hidden_item, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(350);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"hidden_count\":0") != NULL);

    /* H hides the selected directory; palette unhides it by name. */
    const char *c_sel_dir[] = { FASTC_TREEMAP_BIN, "ctl", "selection", "dirA", NULL };
    const char *c_hover_off[] = { FASTC_TREEMAP_BIN, "ctl", "hover", "10", "790", NULL };
    const char *c_ctrl_p[] = { FASTC_TREEMAP_BIN, "ctl", "key", "ctrl+p", NULL };
    const char *c_type_unhide[] = { FASTC_TREEMAP_BIN, "ctl", "type", "unhide dirA", NULL };
    const char *c_pal_enter[] = { FASTC_TREEMAP_BIN, "ctl", "key", "enter", NULL };
    CHECK(run_cmd(c_sel_dir, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(150);
    CHECK(run_cmd(c_hover_off, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(150);
    CHECK(run_cmd(c_key_h, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(350);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"hidden_count\":1") != NULL);
    CHECK(run_cmd(c_ctrl_p, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_type_unhide, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(300);
    CHECK(run_cmd(c_pal_enter, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(300);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"hidden_count\":0") != NULL);

    /* Context menu Hide <file> hides the right-clicked file; palette unhides it. */
    const char *c_rclick_body[] = { FASTC_TREEMAP_BIN, "ctl", "rclick", "200", "300", NULL };
    const char *c_ctx_hide[] = { FASTC_TREEMAP_BIN, "ctl", "click", "260", "466", NULL };
    const char *c_type_unhide_file[] = { FASTC_TREEMAP_BIN, "ctl", "type", "unhide big.dat", NULL };
    CHECK(run_cmd(c_rclick_body, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"menu_kind\":2") != NULL);
    CHECK(run_cmd(c_ctx_hide, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(300);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"hidden_count\":1") != NULL);
    CHECK(run_cmd(c_ctrl_p, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_type_unhide_file, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(300);
    CHECK(run_cmd(c_pal_enter, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(300);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"hidden_count\":0") != NULL);

    /* Palette Filter: Hide Current Folder hides the zoomed folder and returns to its parent. */
    const char *c_zoom_dir[] = { FASTC_TREEMAP_BIN, "ctl", "zoom", "dirA", NULL };
    const char *c_type_hide_folder[] = { FASTC_TREEMAP_BIN, "ctl", "type", "hide current folder", NULL };
    CHECK(run_cmd(c_zoom_dir, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_ctrl_p, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_type_hide_folder, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(300);
    CHECK(run_cmd(c_pal_enter, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(300);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"hidden_count\":1") != NULL);
    CHECK(cstr_find(out, "\"zoom\":\"\"") != NULL);
    const char *c_type_show_all[] = { FASTC_TREEMAP_BIN, "ctl", "type", "show all hidden", NULL };
    CHECK(run_cmd(c_ctrl_p, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_type_show_all, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(300);
    CHECK(run_cmd(c_pal_enter, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(300);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"hidden_count\":0") != NULL);

    const char *c_folders_btn[] = { FASTC_TREEMAP_BIN, "ctl", "click", "674", "22", NULL };
    CHECK(run_cmd(c_folders_btn, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(300);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"hide_wrappers\":true") != NULL);
    CHECK(run_cmd(c_folders_btn, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(300);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"hide_wrappers\":false") != NULL);

    /* Multiple find matches hand off to the palette, which opens the highlighted result on Enter. */
    cstr_fmt(path, sizeof(path), "%s/matchA.txt", root);
    CHECK(os_file_write_all(path, "alpha\n", 6));
    cstr_fmt(path, sizeof(path), "%s/matchB.txt", root);
    CHECK(os_file_write_all(path, "beta\n", 5));
    /* An empty folder is indexed but not drawn. It must not block dirA. */
    cstr_fmt(path, sizeof(path), "%s/delta", root);
    CHECK(os_dir_ensure(path));
    const char *c_rescan[] = { FASTC_TREEMAP_BIN, "ctl", "rescan", NULL };
    CHECK(run_cmd(c_rescan, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(600);
    const char *c_slash[] = { FASTC_TREEMAP_BIN, "ctl", "key", "/", NULL };
    const char *c_type_match[] = { FASTC_TREEMAP_BIN, "ctl", "type", "match", NULL };
    const char *c_enter[] = { FASTC_TREEMAP_BIN, "ctl", "key", "enter", NULL };
    /* dA matches both dirA and big.dat; the folder wins on Enter. */
    const char *c_find[] = { FASTC_TREEMAP_BIN, "ctl", "key", "ctrl+f", NULL };
    const char *c_fuzzy[] = { FASTC_TREEMAP_BIN, "ctl", "type", "dA", NULL };
    CHECK(run_cmd(c_find, env_ctl, out, sizeof(out)) == 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"find_open\":true", 1500));
    CHECK(run_cmd(c_fuzzy, env_ctl, out, sizeof(out)) == 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"find_count\":3", 1500));
    CHECK(run_cmd(c_enter, env_ctl, out, sizeof(out)) == 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"zoom\":\"dirA\"", 1500));
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"palette_open\":false") != NULL);
    CHECK(os_dir_remove_tree(path));
    CHECK(run_cmd(c_back, env_ctl, out, sizeof(out)) == 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"zoom\":\"\"", 1500));
    CHECK(run_cmd(c_slash, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_type_match, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(350);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"find_count\":2") != NULL);
    CHECK(run_cmd(c_enter, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(350);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"palette_open\":true") != NULL);
    CHECK(run_cmd(c_enter, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(350);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"viewer_open\":true") != NULL);
    CHECK(run_cmd(c_back, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(200);
    cstr_fmt(path, sizeof(path), "%s/matchA.txt", root);
    os_file_remove(path);
    cstr_fmt(path, sizeof(path), "%s/matchB.txt", root);
    os_file_remove(path);
    CHECK(run_cmd(c_rescan, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(500);

    /* Randomizing folder colors updates and persists the Directory lens seed. */
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    const char *seed_key = "\"dir_color_seed\":";
    const char *seedp = cstr_find(out, seed_key);
    CHECK(seedp != NULL);
    seed_before = cstr_parse_u64_prefix(seedp + (usize)cstr_len(seed_key), 10, NULL);
    const char *c_type_rand[] = { FASTC_TREEMAP_BIN, "ctl", "type", "randomize folder colors", NULL };
    CHECK(run_cmd(c_ctrl_p, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_type_rand, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(300);
    CHECK(run_cmd(c_pal_enter, env_ctl, out, sizeof(out)) == 0);
    for (i32 spin = 0; spin < 80; ++spin) {
        os_sleep_ms(25);
        CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
        seedp = cstr_find(out, seed_key);
        if (!seedp) continue;
        seed_after = cstr_parse_u64_prefix(seedp + (usize)cstr_len(seed_key), 10, NULL);
        if (seed_after != 0 && seed_after != seed_before) break;
    }
    CHECK(seed_after != 0);
    CHECK(seed_after != seed_before);

    /* Exercise all three metrics with a script, a named executable and a NUL probe. */
    const char *c_metric_files[] = { FASTC_TREEMAP_BIN, "ctl", "metric", "files", NULL };
    const char *c_root_lines[] = { FASTC_TREEMAP_BIN, "ctl", "root", lines_root, NULL };
    const char *c_metric_lines[] = { FASTC_TREEMAP_BIN, "ctl", "metric", "lines", NULL };
    const char *c_metric_bytes[] = { FASTC_TREEMAP_BIN, "ctl", "metric", "bytes", NULL };
    const char *c_bins_btn[] = { FASTC_TREEMAP_BIN, "ctl", "click", "753", "22", NULL };
    const char *c_root_back[] = { FASTC_TREEMAP_BIN, "ctl", "root", root, NULL };
    CHECK(run_cmd(c_root_lines, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(450);
    CHECK(run_cmd(c_metric_lines, env_ctl, out, sizeof(out)) == 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"line_ready\":true", 3000) != 0);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"metric\":2") != NULL);
    CHECK(cstr_find(out, "\"tile_count\":5") != NULL);
    CHECK(cstr_find(out, "\"area_metric\":0,\"visible_code\":45") != NULL);
    CHECK(run_cmd(c_bins_btn, env_ctl, out, sizeof(out)) == 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"area_metric\":2,\"visible_code\":40", 1500));
    CHECK(wait_ctl_has(env_ctl, c_status, "\"tile_count\":2", 1500));
    CHECK(run_cmd(c_metric_files, env_ctl, out, sizeof(out)) == 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"area_metric\":1,\"visible_code\":40", 1500));
    CHECK(run_cmd(c_bins_btn, env_ctl, out, sizeof(out)) == 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"tile_count\":5", 1500));
    CHECK(run_cmd(c_metric_bytes, env_ctl, out, sizeof(out)) == 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"area_metric\":0", 1500));
    CHECK(run_cmd(c_bins_btn, env_ctl, out, sizeof(out)) == 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"tile_count\":2", 1500));
    CHECK(run_cmd(c_bins_btn, env_ctl, out, sizeof(out)) == 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"tile_count\":5", 1500));
    const char *c_stat_plain[] = { FASTC_TREEMAP_BIN, "ctl", "stat", "plain.txt", NULL };
    const char *c_stat_notes[] = { FASTC_TREEMAP_BIN, "ctl", "stat", "notes.txt", NULL };
    CHECK(wait_ctl_has(env_ctl, c_stat_plain, "\"code_lines\":10", 3000) != 0);
    cstr_fmt(path, sizeof(path), "%s/plain.txt", lines_root);
    CHECK(write_lines(path, 3) != 0);
    CHECK(wait_ctl_has(env_ctl, c_stat_plain, "\"code_lines\":3", 3000) != 0);
    cstr_fmt(path, sizeof(path), "%s/notes.txt", lines_root);
    CHECK(os_file_remove(path) != 0);
    CHECK(wait_ctl_has(env_ctl, c_stat_notes, "\"code\":\"not_found\"", 3000) != 0);
    CHECK(run_cmd(c_root_back, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(400);

    /* Toolbar pin/unpin toggles with feedback; pinned folders open from the palette. */
    const char *c_pin_btn[] = { FASTC_TREEMAP_BIN, "ctl", "click", "1083", "22", NULL };
    const char *c_type_pinned[] = { FASTC_TREEMAP_BIN, "ctl", "type", "pinned folder:", NULL };
    CHECK(run_cmd(c_pin_btn, env_ctl, out, sizeof(out)) == 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"pinned\":true", 1500) != 0);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"fav_count\":1") != NULL);
    CHECK(run_cmd(c_root_lines, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(400);
    CHECK(run_cmd(c_ctrl_p, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_type_pinned, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(300);
    CHECK(run_cmd(c_pal_enter, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(350);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, root) != NULL);
    CHECK(cstr_find(out, "\"pinned\":true") != NULL);
    CHECK(run_cmd(c_pin_btn, env_ctl, out, sizeof(out)) == 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"pinned\":false", 1500) != 0);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"fav_count\":0") != NULL);

    /* Relative pins resolve against the current root and still open from another root. */
    const char *c_pin_dir[] = { FASTC_TREEMAP_BIN, "ctl", "pin", "dirA", NULL };
    char fav_dir[OS_PATH_MAX];
    cstr_fmt(fav_dir, sizeof(fav_dir), "%s/dirA", root);
    CHECK(run_cmd(c_pin_dir, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(200);
    CHECK(run_cmd(c_root_lines, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(400);
    CHECK(run_cmd(c_ctrl_p, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_type_pinned, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(300);
    CHECK(run_cmd(c_pal_enter, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(350);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, fav_dir) != NULL);
    const char *c_unpin_dir[] = { FASTC_TREEMAP_BIN, "ctl", "unpin", fav_dir, NULL };
    CHECK(run_cmd(c_unpin_dir, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(200);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"fav_count\":0") != NULL);
    CHECK(run_cmd(c_root_back, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(400);

    /* Zooming into a nested repository detects that repository for Git lenses. */
    const char *c_root_nested[] = { FASTC_TREEMAP_BIN, "ctl", "root", git_parent, NULL };
    const char *c_zoom_repo[] = { FASTC_TREEMAP_BIN, "ctl", "zoom", "repo", NULL };
    CHECK(run_cmd(c_root_nested, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(400);
    CHECK(run_cmd(c_zoom_repo, env_ctl, out, sizeof(out)) == 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"ui_git_repo\":true", 2500) != 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"git_modified\":1", 2500) != 0);
    CHECK(run_cmd(c_root_back, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(400);
    const char *c_root_nested_repo[] = { FASTC_TREEMAP_BIN, "ctl", "root", nested_repo, NULL };
    CHECK(run_cmd(c_root_nested_repo, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(400);
    CHECK(run_cmd(c_up_btn, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(400);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, git_parent) != NULL);
    CHECK(run_cmd(c_root_back, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(400);

    /* External working-tree edits refresh the Git lens live without a manual rescan. */
    const char *c_root_git[] = { FASTC_TREEMAP_BIN, "ctl", "root", git_root, NULL };
    CHECK(run_cmd(c_root_git, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(500);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"git_modified\":1") != NULL);
    cstr_fmt(path, sizeof(path), "%s/root.txt", git_root);
    CHECK(os_file_write_all(path, "a\nb\n", 4));
    CHECK(wait_ctl_has(env_ctl, c_status, "\"git_modified\":0", 4500) != 0);
    CHECK(os_file_write_all(path, "a\nb\nc\n", 6));
    CHECK(wait_ctl_has(env_ctl, c_status, "\"git_modified\":1", 4500) != 0);
    CHECK(run_cmd(c_root_back, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(400);

    /* External nested create, move, size edit, and delete refresh the index without Rescan. */
    char watch_dir[OS_PATH_MAX];
    char watch_deep[OS_PATH_MAX];
    char watch_file[OS_PATH_MAX];
    char watch_moved[OS_PATH_MAX];
    cstr_fmt(watch_dir, sizeof(watch_dir), "%s/watchDir", root);
    cstr_fmt(watch_deep, sizeof(watch_deep), "%s/deep", watch_dir);
    cstr_fmt(watch_file, sizeof(watch_file), "%s/deep.txt", watch_deep);
    cstr_fmt(watch_moved, sizeof(watch_moved), "%s/moved.txt", watch_deep);
    CHECK(os_dir_ensure(watch_deep) != 0);
    CHECK(os_file_write_all(watch_file, "one\n", 4));
    const char *c_watch_search[] = { FASTC_TREEMAP_BIN, "ctl", "search", "deep.txt", NULL };
    const char *c_watch_stat_deep[] = { FASTC_TREEMAP_BIN, "ctl", "stat", "watchDir/deep/deep.txt", NULL };
    const char *c_watch_stat_old[] = { FASTC_TREEMAP_BIN, "ctl", "stat", "watchDir/deep/deep.txt", NULL };
    const char *c_watch_stat_moved[] = { FASTC_TREEMAP_BIN, "ctl", "stat", "watchDir/deep/moved.txt", NULL };
    CHECK(wait_ctl_has(env_ctl, c_watch_search, "watchDir/deep/deep.txt", 4000) != 0);
    CHECK(wait_ctl_has(env_ctl, c_watch_stat_deep, "\"bytes\":4", 3000) != 0);
    CHECK(os_file_rename(watch_file, watch_moved) != 0);
    CHECK(wait_ctl_has(env_ctl, c_watch_stat_old, "\"code\":\"not_found\"", 3000) != 0);
    CHECK(wait_ctl_has(env_ctl, c_watch_stat_moved, "\"ok\":true", 3000) != 0);
    CHECK(os_file_write_all(watch_moved, "one\ntwo\n", 8));
    CHECK(wait_ctl_has(env_ctl, c_watch_stat_moved, "\"bytes\":8", 3000) != 0);
    CHECK(os_file_remove(watch_moved) != 0);
    CHECK(wait_ctl_has(env_ctl, c_watch_stat_moved, "\"code\":\"not_found\"", 3000) != 0);
    const char *c_watch_stat_dirl[] = { FASTC_TREEMAP_BIN, "ctl", "stat", "watchDir/deep", NULL };
    CHECK(os_dir_remove_tree(watch_deep) != 0);
    CHECK(wait_ctl_has(env_ctl, c_watch_stat_dirl, "\"code\":\"not_found\"", 3000) != 0);
    CHECK(os_dir_remove_tree(watch_dir) != 0);
    CHECK(wait_ctl_has(env_ctl, c_status, "\"scanning\":false", 3000) != 0);

    /* Toolbar Open: built-in folder browser descends with Tab, typed paths resolve from root. */
    const char *c_open_click[] = { FASTC_TREEMAP_BIN, "ctl", "click", "1191", "22", NULL };
    const char *c_ctrl_a[] = { FASTC_TREEMAP_BIN, "ctl", "key", "ctrl+a", NULL };
    const char *c_tab[] = { FASTC_TREEMAP_BIN, "ctl", "key", "tab", NULL };
    const char *c_ok_key[] = { FASTC_TREEMAP_BIN, "ctl", "key", "enter", NULL };
    CHECK(run_cmd(c_open_click, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(350);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"modal\":1") != NULL);
    CHECK(run_cmd(c_tab, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(350);
    CHECK(run_cmd(c_ok_key, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(300);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    char diraroot[OS_PATH_MAX];
    cstr_fmt(diraroot, sizeof(diraroot), "%s/dirA", root);
    CHECK(cstr_find(out, diraroot) != NULL);

    const char *c_root_reset[] = { FASTC_TREEMAP_BIN, "ctl", "root", root, NULL };
    CHECK(run_cmd(c_root_reset, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_open_click, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_ctrl_a, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(100);
    const char *c_type_sub[] = { FASTC_TREEMAP_BIN, "ctl", "type", "sub", NULL };
    CHECK(run_cmd(c_type_sub, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(250);
    CHECK(run_cmd(c_ok_key, env_ctl, out, sizeof(out)) == 0);
    os_sleep_ms(300);
    CHECK(run_cmd(c_status, env_ctl, out, sizeof(out)) == 0);
    char subroot[OS_PATH_MAX];
    cstr_fmt(subroot, sizeof(subroot), "%s/sub", root);
    CHECK(cstr_find(out, subroot) != NULL);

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

    /* Relaunch without --root: opens the last directory (root/sub). */
    os_file_remove(sock);
    const char *last_argv[] = { FASTC_TREEMAP_BIN, "--headless", "--ctl-socket", sock, NULL };
    pid = os_child_spawn(last_argv, env_query, NULL, NULL, spawn_err, sizeof(spawn_err));
    CHECK(pid > 0);
    CHECK(wait_for_file(sock, 4000) != 0);
    i32 restored_seed = 0;
    for (i32 spin = 0; spin < 80; ++spin) {
        os_sleep_ms(25);
        if (run_cmd(c_status, env_ctl, out, sizeof(out)) != 0) continue;
        seedp = cstr_find(out, "\"dir_color_seed\":");
        if (!seedp) continue;
        if (cstr_parse_u64_prefix(seedp + (usize)cstr_len("\"dir_color_seed\":"), 10, NULL) == seed_after) {
            restored_seed = 1;
            break;
        }
    }
    CHECK(restored_seed != 0);
    CHECK(cstr_find(out, "\"root\":\"") != NULL);
    CHECK(cstr_find(out, subroot) != NULL);
    CHECK(run_cmd(c_quit, env_ctl, out, sizeof(out)) == 0);
    child_status = 0;
    if (!os_child_wait(pid, &child_status)) {
        os_child_terminate(pid, 1);
        os_child_wait(pid, &child_status);
    }
    os_child_terminate(pid, 1);

    /* First-ever launch with no saved directory opens the current working dir. */
    char orig_cwd[OS_PATH_MAX];
    CHECK(os_cwd(orig_cwd, sizeof(orig_cwd)) != 0);
    char fresh_state[OS_PATH_MAX];
    if (!os_temp_dir_create("tm-standalone-fresh", fresh_state, sizeof(fresh_state))) return 1;
    char env_fresh_state[OS_PATH_MAX + 32];
    cstr_fmt(env_fresh_state, sizeof(env_fresh_state), "XDG_STATE_HOME=%s", fresh_state);
    char sock2[OS_PATH_MAX];
    cstr_fmt(sock2, sizeof(sock2), "%s/ctl.sock", fresh_state);
    char env_sock2[OS_PATH_MAX + 40];
    cstr_fmt(env_sock2, sizeof(env_sock2), "FASTC_TREEMAP_CTL_SOCK=%s", sock2);
    const char *env_ctl2[] = { env_fresh_state, env_sock2, NULL };
    CHECK(os_chdir(root) != 0);
    os_file_remove(sock2);
    const char *fresh_argv[] = { FASTC_TREEMAP_BIN, "--headless", "--ctl-socket", sock2, NULL };
    pid = os_child_spawn(fresh_argv, env_ctl2, NULL, NULL, spawn_err, sizeof(spawn_err));
    CHECK(os_chdir(orig_cwd) != 0);
    CHECK(pid > 0);
    CHECK(wait_for_file(sock2, 4000) != 0);
    CHECK(run_cmd(c_status, env_ctl2, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"root\":\"") != NULL);
    CHECK(cstr_find(out, "tm-standalone-root") != NULL);
    os_sleep_ms(400);
    const char *fresh_zoom[] = { FASTC_TREEMAP_BIN, "ctl", "zoom", "dirA", NULL };
    CHECK(run_cmd(fresh_zoom, env_ctl2, out, sizeof(out)) == 0);
    os_sleep_ms(350);
    CHECK(run_cmd(c_status, env_ctl2, out, sizeof(out)) == 0);
    CHECK(cstr_find(out, "\"zoom\":\"dirA\"") != NULL);
    CHECK(run_cmd(c_quit, env_ctl2, out, sizeof(out)) == 0);
    child_status = 0;
    if (!os_child_wait(pid, &child_status)) {
        os_child_terminate(pid, 1);
        os_child_wait(pid, &child_status);
    }
    os_child_terminate(pid, 1);

    /* Relaunch remembers the zoomed current directory as the launch root. */
    os_file_remove(sock2);
    pid = os_child_spawn(fresh_argv, env_ctl2, NULL, NULL, spawn_err, sizeof(spawn_err));
    CHECK(pid > 0);
    CHECK(wait_for_file(sock2, 4000) != 0);
    CHECK(run_cmd(c_status, env_ctl2, out, sizeof(out)) == 0);
    char zoom_root[OS_PATH_MAX];
    cstr_fmt(zoom_root, sizeof(zoom_root), "%s/dirA", root);
    CHECK(cstr_find(out, zoom_root) != NULL);
    CHECK(run_cmd(c_quit, env_ctl2, out, sizeof(out)) == 0);
    child_status = 0;
    if (!os_child_wait(pid, &child_status)) {
        os_child_terminate(pid, 1);
        os_child_wait(pid, &child_status);
    }
    os_child_terminate(pid, 1);

    os_dir_remove_tree(fresh_state);
    os_dir_remove_tree(app_state);
    os_dir_remove_tree(git_parent);
    os_dir_remove_tree(git_root);
    os_dir_remove_tree(lines_root);
    os_dir_remove_tree(root);
    os_dir_remove_tree(state_home);
    os_stdout_write("treemap standalone test OK\n", 27);
    return 0;
}
