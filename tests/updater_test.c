/*
 * tests/updater_test.c - Real ELF harness for end-to-end auto-updater & rollback testing.
 *
 * Modes:
 *   --print-version           : boot_begin -> boot_confirm -> prints version & rollback status
 *   --update-swap             : checks, downloads, verifies, commits atomic swap (no exec)
 *   --update-relaunch         : checks, downloads, verifies, swaps & relaunches self with --print-version
 *   --crash-on-boot           : boot_begin -> exits immediately BEFORE boot_confirm (simulates broken release)
 */

#include "os.h"
#include "updater.h"

/* Patchable marker in mutable .data so -O2 never constant-folds binary-patched v1.0.0 / v1.1.0 / v1.2.0 markers. */
char k_version_marker[48] = "FC_UPD_TEST_VER=1.0.0\0xxxxxxxxxxxxxxxxxxxxxxxx";

static const char *current_marker_ver(void) {
    char *volatile p = k_version_marker;
    return p + 16;
}

int main(int argc, char **argv) {
    char app_buf[48];
    const char *app = "updtest";
    if (os_env_get("FASTC_UPDATE_APP", app_buf, sizeof(app_buf)) && app_buf[0]) {
        app = app_buf;
    }
    const char *ver = current_marker_ver();
    b32 mode_print = 0;
    b32 mode_swap = 0;
    b32 mode_relaunch = 0;
    b32 mode_crash = 0;
    b32 mode_check_only = 0;

    for (int i = 1; i < argc; ++i) {
        if (cstr_eq(argv[i], "--print-version")) mode_print = 1;
        else if (cstr_eq(argv[i], "--update-swap")) mode_swap = 1;
        else if (cstr_eq(argv[i], "--update-relaunch")) mode_relaunch = 1;
        else if (cstr_eq(argv[i], "--crash-on-boot")) mode_crash = 1;
        else if (cstr_eq(argv[i], "--check-only")) mode_check_only = 1;
    }

    /* Always run boot healthcheck first (may auto-rollback & relaunch if attempts >= 2). */
    updater_boot_begin(app, ver, argc, argv);

    if (mode_crash && cstr_starts_with(ver, "1.2.")) {
        /* Simulate a fatal startup crash in v1.2.x BEFORE updater_boot_confirm(). */
        os_stdout_fmt("SIMULATED_CRASH ver=%s\n", ver);
        return 42;
    }

    char url[256];
    char fb_url[256];
    char tok[64];
    char pk[128];
    url[0] = '\0';
    fb_url[0] = '\0';
    tok[0] = '\0';
    pk[0] = '\0';
    os_env_get("FASTC_UPDATE_URL", url, sizeof(url));
    os_env_get("FASTC_UPDATE_FALLBACK_URL", fb_url, sizeof(fb_url));
    os_env_get("FASTC_UPDATE_TOKEN", tok, sizeof(tok));
    os_env_get("FASTC_UPDATE_PUBKEY", pk, sizeof(pk));

    UpdaterConfig cfg;
    MemoryZero(&cfg, sizeof(cfg));
    cfg.app_name = app;
    cfg.current_version = ver;
    cfg.default_feed_url = url;
    cfg.fallback_feed_url = fb_url;
    cfg.access_token = tok;
    cfg.pubkey1_hex = pk;
    cfg.argc = argc;
    cfg.argv = argv;

    if (!updater_init(&cfg)) {
        os_stderr_fmt("ERR updater_init failed\n");
        return 2;
    }

    if (mode_print || mode_crash) {
        updater_boot_confirm();
        UpdaterView v;
        updater_fill_view(&v);
        os_stdout_fmt("RUNNING ver=%s rolled_back=%d from=%s\n",
                      v.current_version, v.rolled_back ? 1 : 0, v.rolled_back_from);
        updater_shutdown();
        return 0;
    }

    updater_check_now();
    if (!updater_wait_idle(15000)) {
        os_stderr_fmt("ERR check timeout\n");
        updater_shutdown();
        return 3;
    }

    UpdaterView v;
    updater_fill_view(&v);
    os_stdout_fmt("CHECK state=%u avail=%s delta=%d full_sz=%llu delta_sz=%llu src=%s err=%s\n",
                  v.state, v.available_version, v.using_delta ? 1 : 0,
                  v.full_size, v.delta_size, v.active_source_url, v.error);

    if (mode_check_only) {
        updater_shutdown();
        return v.state == UPDATER_ERROR ? 10 : 0;
    }

    if (v.state != UPDATER_AVAILABLE) {
        updater_shutdown();
        return 11;
    }

    updater_download();
    if (!updater_wait_idle(30000)) {
        os_stderr_fmt("ERR download timeout\n");
        updater_shutdown();
        return 4;
    }

    updater_fill_view(&v);
    os_stdout_fmt("DOWNLOAD state=%u delta=%d err=%s\n",
                  v.state, v.using_delta ? 1 : 0, v.error);
    if (v.state != UPDATER_READY_RESTART) {
        updater_shutdown();
        return 12;
    }

    if (mode_swap) {
        char err[192];
        if (!updater_commit_staged_swap(err, sizeof(err))) {
            os_stderr_fmt("ERR swap failed: %s\n", err);
            updater_shutdown();
            return 13;
        }
        os_stdout_fmt("SWAP_OK\n");
        updater_shutdown();
        return 0;
    }

    if (mode_relaunch) {
        char *next_argv[3];
        next_argv[0] = argv[0];
        next_argv[1] = "--print-version";
        next_argv[2] = NULL;
        char err[192];
        if (!updater_commit_staged_swap(err, sizeof(err))) {
            os_stderr_fmt("ERR swap failed: %s\n", err);
            updater_shutdown();
            return 13;
        }
        char exe[OS_PATH_MAX];
        if (os_exe_path(exe, sizeof(exe))) {
            os_exec_replace(exe, next_argv);
        }
        return 14;
    }

    updater_shutdown();
    return 0;
}
