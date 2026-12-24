/*
 * host/updater.c - Signed, atomic, delta-capable auto-updater service.
 *
 * Security model (TUF-lite):
 *   - Mandatory Ed25519 signature (Monocypher 4.0.3+) over exact manifest body bytes
 *   - Rollback protection via persisted monotonic `seq` + SemVer comparison
 *   - Freeze protection via signed `expires_unix`
 *   - Endless-data & tamper protection via exact `wire_size`/`wire_sha256` and `raw_size`/`raw_sha256`
 *   - `zstd --patch-from` binary delta with automatic verified fallback to full `.zst`
 *   - Same-directory staging, atomic swap, direct exec/CreateProcessW relaunch,
 *     and 2-attempt boot healthcheck with automatic rollback & bad-version quarantine.
 */

#include "updater.h"
#include "os.h"
#include "updater_crypto.h"

enum {
    UPDATER_MAX_MANIFEST_BYTES = 128 * 1024,
    UPDATER_MAX_BINARY_BYTES   = 128 * 1024 * 1024,
    UPDATER_CHECK_INTERVAL_SEC = 24 * 3600,
    UPDATER_ROLLBACK_MAX_TRIES = 2,
};

typedef enum {
    UPD_JOB_NONE     = 0,
    UPD_JOB_CHECK    = 1,
    UPD_JOB_DOWNLOAD = 2,
} UpdaterJobKind;

typedef struct {
    char url[1024];
    char encoding[24]; /* "zstd", "raw", "zstd-patch" */
    u64  raw_size;
    u64  wire_size;
    u8   raw_sha256[32];
    u8   wire_sha256[32];
    u8   from_sha256[32];
    b32  valid;
} ManifestArtifact;

typedef struct {
    char app[48];
    char version[32];
    u64  seq;
    i64  issued_unix;
    i64  expires_unix;
    char notes[512];
    ManifestArtifact full;
    ManifestArtifact delta;
} ParsedManifest;

typedef struct {
    OsMutex        *mu;
    OsAsyncWorker  *worker;
    volatile i32    cancel_flag;
    volatile i32    shutting_down;
    volatile u32    rev;
    u32             last_drawn_rev;
    b32             initialized;
    b32             boot_confirmed;
    b32             swapping;
    b32             have_pubkey1;
    b32             have_pubkey2;
    u8              pubkey1[32];
    u8              pubkey2[32];
    char            app_name[48];
    char            current_version[32];
    char            exe_path[OS_PATH_MAX];
    char            staged_path[OS_PATH_MAX];
    char            staged_version[32];
    u64             staged_seq;
    b32             staged_ready;
    b32             has_manifest;
    char            active_base_url[512];
    b32             active_from_downgrade;
    ParsedManifest  manifest;
    UpdaterView     view;
    UpdaterView     ui_view;
    int             orig_argc;
    char          **orig_argv;
    void          (*wake_fn)(void);
    void          (*pre_restart_fn)(void);
} UpdaterRuntime;

static UpdaterRuntime g_upd;
static UpdaterAPI     g_upd_api;
static char           g_boot_app_name[48];
static char           g_boot_exe_path[OS_PATH_MAX];

static b32            g_boot_attempt_recorded;

const char *updater_platform_tag(void) {
#if defined(_WIN32)
#  if defined(__aarch64__) || defined(_M_ARM64)
    return "win-arm64";
#  else
    return "win-x64";
#  endif
#elif defined(__FreeBSD__)
#  if defined(__aarch64__)
    return "freebsd-arm64";
#  else
    return "freebsd-x64";
#  endif
#else
#  if defined(__aarch64__)
    return "linux-arm64";
#  elif defined(__riscv)
    return "linux-riscv64";
#  else
    return "linux-x64";
#  endif
#endif
}

/* --- SemVer Parser & Comparison ("vMAJOR.MINOR.PATCH[-PRERELEASE][+BUILD]") --- */
static b32 parse_semver(const char *s, i32 out[3], const char **out_pre, usize *out_pre_len) {
    out[0] = 0;
    out[1] = 0;
    out[2] = 0;
    if (out_pre) *out_pre = NULL;
    if (out_pre_len) *out_pre_len = 0;
    if (!s || !s[0]) return 0;
    if (*s == 'v' || *s == 'V') s++;
    const char *p = s;
    for (i32 i = 0; i < 3; ++i) {
        if (*p < '0' || *p > '9') return 0;
        const char *end = NULL;
        i64 v = cstr_parse_i64_prefix(p, &end);
        if (!end || end == p || v < 0 || v > 999999) return 0;
        out[i] = (i32)v;
        p = end;
        if (i < 2) {
            if (*p != '.') {
                if (i == 1 && (*p == '\0' || *p == '-' || *p == '+')) break;
                return 0;
            }
            p++;
        }
    }
    if (*p == '-') {
        const char *pre_start = p + 1;
        const char *pre_end = pre_start;
        while (*pre_end && *pre_end != '+') pre_end++;
        if (pre_end > pre_start) {
            if (out_pre) *out_pre = pre_start;
            if (out_pre_len) *out_pre_len = (usize)(pre_end - pre_start);
        }
        p = pre_end;
    }
    return (*p == '\0' || *p == '+') ? 1 : 0;
}

i32 updater_semver_cmp(const char *a, const char *b) {
    i32 va[3], vb[3];
    const char *pa = NULL, *pb = NULL;
    usize la = 0, lb = 0;
    if (!parse_semver(a, va, &pa, &la) || !parse_semver(b, vb, &pb, &lb)) return 0;
    for (i32 i = 0; i < 3; ++i) {
        if (va[i] < vb[i]) return -1;
        if (va[i] > vb[i]) return 1;
    }
    if (la == 0 && lb == 0) return 0;
    if (la > 0 && lb == 0) return -1; /* SemVer 2.0: 1.2.0-alpha < 1.2.0 */
    if (la == 0 && lb > 0) return 1;
    return s8_cmp(s8_from_parts(pa, (isize)la), s8_from_parts(pb, (isize)lb));
}

/* --- State & Config Paths --- */
static b32 updater_state_file(const char *app_name, const char *filename, char out[OS_PATH_MAX], b32 create_dir) {
    char base[OS_PATH_MAX];
    if (!os_state_dir(base, sizeof(base))) return 0;
    char dir[OS_PATH_MAX];
    if (cstr_fmt(dir, sizeof(dir), "%s/fastc/updater/%s", base, app_name && app_name[0] ? app_name : "app") >= OS_PATH_MAX - 64) {
        return 0;
    }
    if (create_dir && !os_dir_ensure(dir)) return 0;
    return cstr_fmt(out, OS_PATH_MAX, "%s/%s", dir, filename) < OS_PATH_MAX;
}

static b32 updater_config_file(const char *app_name, char out[OS_PATH_MAX], b32 create_dir) {
    char base[OS_PATH_MAX];
    if (!os_config_dir(base, sizeof(base))) return 0;
    char dir[OS_PATH_MAX];
    if (cstr_fmt(dir, sizeof(dir), "%s/fastc/%s", base, app_name && app_name[0] ? app_name : "app") >= OS_PATH_MAX - 64) {
        return 0;
    }
    if (create_dir && !os_dir_ensure(dir)) return 0;
    return cstr_fmt(out, OS_PATH_MAX, "%s/updater.conf", dir) < OS_PATH_MAX;
}

static b32 updater_old_path(const char *exe_path, char out[OS_PATH_MAX]) {
    if (!exe_path || !exe_path[0] || !out) return 0;
    i32 n = cstr_fmt(out, OS_PATH_MAX, "%s.old", exe_path);
    if (n <= 0 || n >= OS_PATH_MAX) {
        out[0] = '\0';
        return 0;
    }
    return 1;
}

static b32 updater_dir_of(const char *path, char out[OS_PATH_MAX]) {
    const char *sl = cstr_find_last_char(path, '/');
    const char *bs = cstr_find_last_char(path, '\\');
    const char *sep = (bs && (!sl || bs > sl)) ? bs : sl;
    if (!sep) {
        s8_copy_z(s8_lit("."), out, OS_PATH_MAX);
        return 1;
    }
    usize n = (usize)(sep - path);
    if (n == 0) n = 1;
    if (n >= OS_PATH_MAX) return 0;
    MemoryCopy(out, path, n);
    out[n] = '\0';
    return 1;
}

static b32 updater_check_dir_writable(const char *exe_path) {
    char dir[OS_PATH_MAX];
    if (!updater_dir_of(exe_path, dir)) return 0;
    char probe[OS_PATH_MAX];
    if (cstr_fmt(probe, sizeof(probe), "%s/.fc_upd_probe_%llu.tmp", dir, os_pid()) >= OS_PATH_MAX) {
        return 0;
    }
    if (!os_file_write_all(probe, "ok", 2)) return 0;
    os_file_remove(probe);
    return 1;
}

/* --- Key=Value Flat Persistence Helpers --- */
typedef struct {
    u64  last_seen_seq;
    i64  last_check_unix;
} PersistedState;

static void load_persisted_state(const char *app_name, PersistedState *st) {
    MemoryZero(st, sizeof(*st));
    char path[OS_PATH_MAX];
    if (!updater_state_file(app_name, "update_state.txt", path, 0)) return;
    char buf[1024];
    usize len = 0;
    if (!os_file_read(path, buf, sizeof(buf) - 1, &len)) return;
    buf[len] = '\0';
    s8 rem = s8_from_parts((const u8 *)buf, (isize)len);
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        s8 line = s8_trim(ln.ok ? ln.head : rem);
        rem = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
        s8_cut_result kv = s8_cut(line, '=');
        if (!kv.ok) continue;
        s8 k = s8_trim(kv.head);
        i64 v = 0;
        if (!s8_parse_i64(s8_trim(kv.tail), &v)) continue;
        if (s8_eq(k, s8_lit("last_seen_seq")) && v >= 0) st->last_seen_seq = (u64)v;
        else if (s8_eq(k, s8_lit("last_check_unix"))) st->last_check_unix = v;
    }
}

static void save_persisted_state(const char *app_name, const PersistedState *st) {
    char path[OS_PATH_MAX];
    if (!updater_state_file(app_name, "update_state.txt", path, 1)) return;
    char buf[256];
    i32 n = cstr_fmt(buf, sizeof(buf), "last_seen_seq=%llu\nlast_check_unix=%lld\n",
                     st->last_seen_seq, st->last_check_unix);
    if (n > 0 && (usize)n < sizeof(buf)) {
        os_file_write_atomic(path, buf, (usize)n);
    }
}

static b32 is_version_quarantined(const char *app_name, const char *version) {
    if (!version || !version[0]) return 0;
    char path[OS_PATH_MAX];
    if (!updater_state_file(app_name, "update_quarantine.txt", path, 0)) return 0;
    char buf[1024];
    usize len = 0;
    if (!os_file_read(path, buf, sizeof(buf) - 1, &len)) return 0;
    buf[len] = '\0';
    s8 rem = s8_from_parts((const u8 *)buf, (isize)len);
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        s8 line = s8_trim(ln.ok ? ln.head : rem);
        rem = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
        s8_cut_result kv = s8_cut(line, '=');
        if (!kv.ok) continue;
        if (s8_eq(s8_trim(kv.head), s8_lit("bad_version")) &&
            s8_eq(s8_trim(kv.tail), s8_from_cstr(version))) {
            return 1;
        }
    }
    return 0;
}

static void add_version_quarantine(const char *app_name, const char *version) {
    if (!version || !version[0]) return;
    char path[OS_PATH_MAX];
    if (!updater_state_file(app_name, "update_quarantine.txt", path, 1)) return;
    char buf[128];
    i32 n = cstr_fmt(buf, sizeof(buf), "bad_version=%s\n", version);
    if (n > 0 && (usize)n < sizeof(buf)) {
        os_file_write_atomic(path, buf, (usize)n);
    }
}

static void save_user_config_locked(void) {
    char path[OS_PATH_MAX];
    if (!updater_config_file(g_upd.app_name, path, 1)) {
        s8_copy_z(s8_lit("Failed resolving updater config path"),
                  g_upd.view.error, sizeof(g_upd.view.error));
        return;
    }
    char pk_hex[65];
    pk_hex[0] = '\0';
    if (g_upd.have_pubkey1) fc_hex_encode(g_upd.pubkey1, 32, pk_hex);
    OutBuf o;
    out_init(&o, 4096);
    out_fmt(&o, "url=%s\nfallback_url=%s\nauto_check=%d\ntoken=%s\npubkey=%s\n",
            g_upd.view.feed_url, g_upd.view.fallback_url,
            g_upd.view.auto_check ? 1 : 0, g_upd.view.access_token, pk_hex);
    if (o.oom || !o.data || o.len == 0) {
        out_free(&o);
        s8_copy_z(s8_lit("Failed formatting updater config"),
                  g_upd.view.error, sizeof(g_upd.view.error));
        return;
    }
    b32 ok = os_file_write_atomic(path, o.data, o.len);
    out_free(&o);
    if (!ok) {
        s8_copy_z(s8_lit("Failed saving updater config"),
                  g_upd.view.error, sizeof(g_upd.view.error));
    }
}

static void load_user_config_locked(const char *default_url, const char *fallback_url,
                                    const char *default_token) {
    g_upd.view.auto_check = 1;
    if (default_url && default_url[0]) {
        s8_copy_z(s8_from_cstr(default_url), g_upd.view.feed_url, sizeof(g_upd.view.feed_url));
    }
    if (fallback_url && fallback_url[0]) {
        s8_copy_z(s8_from_cstr(fallback_url), g_upd.view.fallback_url, sizeof(g_upd.view.fallback_url));
    }
    if (default_token && default_token[0]) {
        s8_copy_z(s8_from_cstr(default_token), g_upd.view.access_token, sizeof(g_upd.view.access_token));
    }
    char path[OS_PATH_MAX];
    if (updater_config_file(g_upd.app_name, path, 0)) {
        char buf[4096];
        usize len = 0;
        if (os_file_read(path, buf, sizeof(buf) - 1, &len)) {
            buf[len] = '\0';
            s8 rem = s8_from_parts((const u8 *)buf, (isize)len);
            while (rem.len > 0) {
                s8_cut_result ln = s8_cut(rem, '\n');
                s8 line = s8_trim(ln.ok ? ln.head : rem);
                rem = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
                s8_cut_result kv = s8_cut(line, '=');
                if (!kv.ok) continue;
                s8 k = s8_trim(kv.head);
                s8 v = s8_trim(kv.tail);
                if (s8_eq(k, s8_lit("url"))) {
                    s8_copy_z(v, g_upd.view.feed_url, sizeof(g_upd.view.feed_url));
                } else if (s8_eq(k, s8_lit("fallback_url")) && !g_upd.view.fallback_url[0] && v.len > 0) {
                    s8_copy_z(v, g_upd.view.fallback_url, sizeof(g_upd.view.fallback_url));
                } else if (s8_eq(k, s8_lit("token"))) {
                    s8_copy_z(v, g_upd.view.access_token, sizeof(g_upd.view.access_token));
                } else if (s8_eq(k, s8_lit("auto_check"))) {
                    i64 ac = 1;
                    if (s8_parse_i64(v, &ac)) g_upd.view.auto_check = ac ? 1 : 0;
                } else if (s8_eq(k, s8_lit("pubkey")) && !g_upd.have_pubkey1 && v.len == 64) {
                    if (fc_hex_decode((const char *)v.data, 64, g_upd.pubkey1, 32)) {
                        g_upd.have_pubkey1 = 1;
                    }
                }
            }
        }
    }

    char env[256];
    if (os_env_get("FASTC_UPDATE_URL", env, sizeof(env)) && env[0]) {
        s8_copy_z(s8_from_cstr(env), g_upd.view.feed_url, sizeof(g_upd.view.feed_url));
    }
    if (os_env_get("FASTC_UPDATE_FALLBACK_URL", env, sizeof(env)) && env[0]) {
        s8_copy_z(s8_from_cstr(env), g_upd.view.fallback_url, sizeof(g_upd.view.fallback_url));
    }
    if (os_env_get("FASTC_UPDATE_TOKEN", env, sizeof(env)) && env[0]) {
        s8_copy_z(s8_from_cstr(env), g_upd.view.access_token, sizeof(g_upd.view.access_token));
    }
    if (os_env_get("FASTC_NO_UPDATE_CHECK", env, sizeof(env)) && env[0] && !cstr_eq(env, "0")) {
        g_upd.view.auto_check = 0;
    }
#ifndef FASTC_RELEASE_BUILD
    if (os_env_get("FASTC_UPDATE_PUBKEY", env, sizeof(env)) && cstr_len(env) == 64) {
        if (fc_hex_decode(env, 64, g_upd.pubkey1, 32)) {
            g_upd.have_pubkey1 = 1;
        }
    }
#endif
    g_upd.view.configured = (g_upd.view.feed_url[0] || g_upd.view.fallback_url[0]) ? 1 : 0;
}

/* --- Boot Healthcheck & Automatic Crash-Loop Rollback --- */

static void updater_refresh_ui_view(void) {
    if (!g_upd.initialized || !g_upd.mu) return;
    os_mutex_lock(g_upd.mu);
    g_upd.ui_view = g_upd.view;
    os_mutex_unlock(g_upd.mu);
}

static b32 relaunch_exe_direct(const char *exe_path, int orig_argc, char **orig_argv,
                               char *err_buf, usize err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
#ifdef _WIN32
    char pid_s[32];
    cstr_fmt(pid_s, sizeof(pid_s), "%llu", os_pid());
    const char *argv_buf[32];
    i32 n = 0;
    argv_buf[n++] = exe_path;
    argv_buf[n++] = "--updated-from-pid";
    argv_buf[n++] = pid_s;
    for (int i = 1; i < orig_argc && n < 30; ++i) {
        if (cstr_eq(orig_argv[i], "--updated-from-pid") && i + 1 < orig_argc) {
            i++;
            continue;
        }
        argv_buf[n++] = orig_argv[i];
    }
    argv_buf[n] = NULL;
    char err[128];
    err[0] = '\0';
    for (i32 attempt = 0; attempt < 3; ++attempt) {
        if (attempt > 0) os_sleep_ms(100);
        err[0] = '\0';
        if (os_spawn_detached(exe_path, argv_buf, err, sizeof(err))) {
            os_exit_immediate(0);
            return 1;
        }
    }
    if (err_buf && err_cap > 0) {
        cstr_fmt(err_buf, err_cap, "%s", err[0] ? err : "Failed relaunching updated executable");
    }
    return 0;
#else
    char *argv_buf[32];
    i32 n = 0;
    argv_buf[n++] = (char *)exe_path;
    for (int i = 1; i < orig_argc && n < 31; ++i) {
        if (cstr_eq(orig_argv[i], "--updated-from-pid") && i + 1 < orig_argc) {
            i++;
            continue;
        }
        argv_buf[n++] = orig_argv[i];
    }
    argv_buf[n] = NULL;
    os_exec_replace(exe_path, argv_buf);
    if (err_buf && err_cap > 0) {
        cstr_fmt(err_buf, err_cap, "Failed replacing process with updated executable");
    }
    return 0;
#endif
}

void updater_boot_begin(const char *app_name, const char *current_version,
                        int argc, char **argv) {
    (void)current_version;
    if (!app_name || !app_name[0]) return;
    s8_copy_z(s8_from_cstr(app_name), g_boot_app_name, sizeof(g_boot_app_name));
    if (!os_exe_path(g_boot_exe_path, sizeof(g_boot_exe_path))) g_boot_exe_path[0] = '\0';

    /* 1. If launched by a previous version right after swap, wait for old PID to release file locks. */
    b32 prev_pid_still_alive = 0;
    for (int i = 1; i + 1 < argc; ++i) {
        if (cstr_eq(argv[i], "--updated-from-pid")) {
            i64 prev_pid = cstr_parse_i64_prefix(argv[i + 1], NULL);
            if (prev_pid > 0 && !os_wait_pid_exit((u64)prev_pid, 5000)) {
                prev_pid_still_alive = 1;
            }
            break;
        }
    }

    /* 2. Check update_pending.txt for crash-loop rollback. */
    char pend_path[OS_PATH_MAX];
    if (!updater_state_file(app_name, "update_pending.txt", pend_path, 0)) return;
    char buf[512];
    usize len = 0;
    if (!os_file_read(pend_path, buf, sizeof(buf) - 1, &len)) return;
    buf[len] = '\0';

    char from_ver[32];
    char to_ver[32];
    from_ver[0] = '\0';
    to_ver[0] = '\0';
    i64 attempts = 0;
    s8 rem = s8_from_parts((const u8 *)buf, (isize)len);
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        s8 line = s8_trim(ln.ok ? ln.head : rem);
        rem = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
        s8_cut_result kv = s8_cut(line, '=');
        if (!kv.ok) continue;
        s8 k = s8_trim(kv.head);
        s8 v = s8_trim(kv.tail);
        if (s8_eq(k, s8_lit("from_version"))) s8_copy_z(v, from_ver, sizeof(from_ver));
        else if (s8_eq(k, s8_lit("to_version"))) s8_copy_z(v, to_ver, sizeof(to_ver));
        else if (s8_eq(k, s8_lit("attempts"))) s8_parse_i64(v, &attempts);
    }

    char old_exe[OS_PATH_MAX];
    if (!g_boot_exe_path[0] || !updater_old_path(g_boot_exe_path, old_exe)) {
        old_exe[0] = '\0';
    }

    if (attempts >= UPDATER_ROLLBACK_MAX_TRIES && old_exe[0] && os_file_exists(old_exe)) {
        /* New version failed to reach healthy startup twice — roll back automatically! */
        char bad_exe[OS_PATH_MAX];
        usize bad_len = cstr_fmt(bad_exe, sizeof(bad_exe), "%s.bad", g_boot_exe_path);
        b32 bad_ok = (bad_len > 0 && bad_len < sizeof(bad_exe));
        if (bad_ok) os_file_remove(bad_exe);
        b32 swapped = 0;
#ifdef _WIN32
        if (bad_ok && os_file_rename(g_boot_exe_path, bad_exe)) {
            if (os_file_rename(old_exe, g_boot_exe_path)) {
                swapped = 1;
                os_notify_file_changed(g_boot_exe_path);
                os_file_remove_or_defer(bad_exe);
            } else {
                os_file_rename(bad_exe, g_boot_exe_path);
            }
        }
#else
        if (os_file_rename(old_exe, g_boot_exe_path)) {
            os_file_make_executable(g_boot_exe_path);
            swapped = 1;
        }
#endif
        if (swapped || !os_file_exists(old_exe)) {
            os_file_remove(pend_path);
        }
        if (swapped) {
            add_version_quarantine(app_name, to_ver);
            char notice_path[OS_PATH_MAX];
            if (updater_state_file(app_name, "update_rollback_notice.txt", notice_path, 1)) {
                char nb[128];
                i32 nn = cstr_fmt(nb, sizeof(nb), "rolled_back_from=%s\n", to_ver);
                if (nn > 0) os_file_write_atomic(notice_path, nb, (usize)nn);
            }
            if (!relaunch_exe_direct(g_boot_exe_path, argc, argv, NULL, 0)) {
                os_exit_immediate(1);
            }
        }
        return;
    }

    /* Record this boot attempt once per process before heavy initialization begins.
     * Skip incrementing if the previous updater PID is still alive to avoid racing on attempts. */
    if (!g_boot_attempt_recorded && !prev_pid_still_alive) {
        g_boot_attempt_recorded = 1;
        char next_buf[256];
        i32 nn = cstr_fmt(next_buf, sizeof(next_buf), "from_version=%s\nto_version=%s\nattempts=%lld\n",
                          from_ver, to_ver, attempts + 1);
        if (nn > 0 && (usize)nn < sizeof(next_buf)) {
            os_file_write_atomic(pend_path, next_buf, (usize)nn);
        }
    }
}

void updater_boot_confirm(void) {
    if (g_upd.boot_confirmed) return;
    g_upd.boot_confirmed = 1;
    const char *app = g_upd.app_name[0] ? g_upd.app_name : g_boot_app_name;
    const char *exe = g_upd.exe_path[0] ? g_upd.exe_path : g_boot_exe_path;
    if (!app[0]) return;

    char pend_path[OS_PATH_MAX];
    b32 was_just_updated = 0;
    if (updater_state_file(app, "update_pending.txt", pend_path, 0)) {
        was_just_updated = os_file_exists(pend_path);
        os_file_remove(pend_path);
    }
    if (exe[0]) {
        char old_exe[OS_PATH_MAX];
        if (updater_old_path(exe, old_exe) && os_file_exists(old_exe)) {
            os_file_remove_or_defer(old_exe);
        }
    }
    char notice_path[OS_PATH_MAX];
    if (updater_state_file(app, "update_rollback_notice.txt", notice_path, 0)) {
        char buf[256];
        usize len = 0;
        if (os_file_read(notice_path, buf, sizeof(buf) - 1, &len)) {
            buf[len] = '\0';
            s8_cut_result kv = s8_cut(s8_trim(s8_from_parts((const u8 *)buf, (isize)len)), '=');
            if (kv.ok && s8_eq(s8_trim(kv.head), s8_lit("rolled_back_from"))) {
                if (g_upd.mu) os_mutex_lock(g_upd.mu);
                g_upd.view.rolled_back = 1;
                s8_copy_z(s8_trim(kv.tail), g_upd.view.rolled_back_from, sizeof(g_upd.view.rolled_back_from));
                g_upd.view.revision = __atomic_add_fetch(&g_upd.rev, 1, __ATOMIC_RELEASE);
                if (g_upd.mu) os_mutex_unlock(g_upd.mu);
            }
        }
        os_file_remove(notice_path);
    }
    /* Immediately check in with self-hosted server after a fresh upgrade so user status flips to "Up to date". */
    if (was_just_updated && g_upd.initialized && g_upd.view.configured && g_upd.view.auto_check) {
        updater_check_now();
    }
}

/* --- Iterative Signed Manifest Parser & TUF-Lite Verifier --- */

static b32 resolve_artifact_url(const char *feed_url, const char *art_url,
                                char out[1024], char err[192]) {
    if (!art_url || !art_url[0]) {
        cstr_fmt(err, 192, "Empty artifact URL in manifest");
        return 0;
    }
    s8 art_s = s8_from_cstr(art_url);
    if (s8_starts_with_nocase(art_s, s8_lit("http://")) ||
        s8_starts_with_nocase(art_s, s8_lit("https://"))) {
        if ((usize)art_s.len >= 1024) {
            cstr_fmt(err, 192, "Artifact URL too long");
            return 0;
        }
        s8_copy_z(art_s, out, 1024);
        return 1;
    }
    /* Reject path traversal or backslashes in relative URLs. */
    if (art_url[0] == '/' || cstr_find_char(art_url, '\\') != NULL) {
        cstr_fmt(err, 192, "Unsafe relative URL in manifest");
        return 0;
    }
    const char *p = art_url;
    while (*p) {
        if (p[0] == '.' && p[1] == '.' && (p[2] == '/' || p[2] == '\0')) {
            cstr_fmt(err, 192, "Path traversal rejected in manifest URL");
            return 0;
        }
        const char *sl = cstr_find_char(p, '/');
        if (!sl) break;
        p = sl + 1;
    }
    if (!feed_url || !feed_url[0]) {
        cstr_fmt(err, 192, "Cannot resolve relative URL against empty feed");
        return 0;
    }
    /* Strip ?query and #fragment before locating the base directory slash. */
    usize base_len = (usize)cstr_len(feed_url);
    const char *q = cstr_find_char(feed_url, '?');
    const char *h = cstr_find_char(feed_url, '#');
    if (q && (usize)(q - feed_url) < base_len) base_len = (usize)(q - feed_url);
    if (h && (usize)(h - feed_url) < base_len) base_len = (usize)(h - feed_url);

    s8 feed_s = s8_from_parts(feed_url, (isize)base_len);
    isize scheme_end = 0;
    isize sep = s8_find(feed_s, s8_lit("://"));
    if (sep >= 0) scheme_end = sep + 3;

    isize last_sl = -1;
    for (isize i = (isize)base_len - 1; i >= scheme_end; --i) {
        if (feed_url[i] == '/') {
            last_sl = i;
            break;
        }
    }
    if (last_sl < 0) {
        cstr_fmt(err, 192, "Cannot resolve relative URL against feed");
        return 0;
    }
    usize dir_len = (usize)(last_sl + 1);
    usize rel_len = (usize)art_s.len;
    if (dir_len + rel_len >= 1024) {
        cstr_fmt(err, 192, "Resolved URL too long");
        return 0;
    }
    MemoryCopy(out, feed_url, dir_len);
    MemoryCopy(out + dir_len, art_url, rel_len);
    out[dir_len + rel_len] = '\0';
    return 1;
}

static b32 parse_and_verify_manifest(const u8 *raw, usize raw_len,
                                     const char *expected_app,
                                     const char *current_ver,
                                     i64 server_unix_sec,
                                     b32 have_pk1, const u8 pk1[32],
                                     b32 have_pk2, const u8 pk2[32],
                                     ParsedManifest *out, char err[192]) {
    MemoryZero(out, sizeof(*out));
    if (!raw || raw_len == 0) {
        cstr_fmt(err, 192, "Empty manifest");
        return 0;
    }

    /* Locate header/body separator "---\n" or "---\r\n" strictly iteratively. */
    u8 sig[64];
    b32 have_sig = 0;
    i64 key_id = 1;
    const u8 *body = NULL;
    usize body_len = 0;

    usize pos = 0;
    while (pos < raw_len) {
        usize line_start = pos;
        while (pos < raw_len && raw[pos] != '\n') pos++;
        usize line_end = pos;
        if (pos < raw_len && raw[pos] == '\n') pos++;
        usize trim_end = line_end;
        if (trim_end > line_start && raw[trim_end - 1] == '\r') trim_end--;
        s8 line = s8_trim(s8_from_parts(raw + line_start, (isize)(trim_end - line_start)));
        if (s8_eq(line, s8_lit("---"))) {
            body = raw + pos;
            body_len = raw_len - pos;
            break;
        }
        if (line.len == 0 || line.data[0] == '#') continue;
        s8_cut_result kv = s8_cut(line, '=');
        if (!kv.ok) continue;
        s8 k = s8_trim(kv.head);
        s8 v = s8_trim(kv.tail);
        if (s8_eq(k, s8_lit("sig_v1"))) {
            if (v.len == 128 && fc_hex_decode((const char *)v.data, 128, sig, 64)) {
                have_sig = 1;
            }
        } else if (s8_eq(k, s8_lit("key_id"))) {
            s8_parse_i64(v, &key_id);
        }
    }

    if (!body || body_len == 0 || !have_sig) {
        cstr_fmt(err, 192, "Unsigned or malformed manifest");
        return 0;
    }

    const u8 *pk = NULL;
    if (key_id == 1 && have_pk1) pk = pk1;
    else if (key_id == 2 && have_pk2) pk = pk2;
    if (!pk) {
        cstr_fmt(err, 192, "No trusted public key for key_id=%lld", key_id);
        return 0;
    }
    if (!fc_ed25519_verify(sig, pk, body, body_len)) {
        cstr_fmt(err, 192, "Ed25519 signature verification failed");
        return 0;
    }

    /* Parse signed body iteratively. */
    char want_target[64];
    char want_delta[96];
    cstr_fmt(want_target, sizeof(want_target), "target.%s", updater_platform_tag());
    cstr_fmt(want_delta, sizeof(want_delta), "delta.%s.%s", updater_platform_tag(), current_ver);

    enum { SEC_ROOT = 0, SEC_TARGET = 1, SEC_DELTA = 2, SEC_OTHER = 3 };
    i32 sec = SEC_ROOT;

    s8 rem = s8_from_parts(body, (isize)body_len);
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        s8 line = s8_trim(ln.ok ? ln.head : rem);
        rem = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
        if (line.len == 0 || line.data[0] == '#') continue;
        if (line.data[0] == '[' && line.data[line.len - 1] == ']') {
            s8 name = s8_from_parts(line.data + 1, line.len - 2);
            if (s8_eq(name, s8_from_cstr(want_target))) sec = SEC_TARGET;
            else if (s8_eq(name, s8_from_cstr(want_delta))) sec = SEC_DELTA;
            else sec = SEC_OTHER;
            continue;
        }
        s8_cut_result kv = s8_cut(line, '=');
        if (!kv.ok) continue;
        s8 k = s8_trim(kv.head);
        s8 v = s8_trim(kv.tail);

        if (sec == SEC_ROOT) {
            if (s8_eq(k, s8_lit("app"))) s8_copy_z(v, out->app, sizeof(out->app));
            else if (s8_eq(k, s8_lit("version"))) s8_copy_z(v, out->version, sizeof(out->version));
            else if (s8_eq(k, s8_lit("notes"))) s8_copy_z(v, out->notes, sizeof(out->notes));
            else if (s8_eq(k, s8_lit("seq"))) {
                i64 n = 0;
                if (s8_parse_i64(v, &n) && n >= 0) out->seq = (u64)n;
            } else if (s8_eq(k, s8_lit("issued_unix"))) {
                s8_parse_i64(v, &out->issued_unix);
            } else if (s8_eq(k, s8_lit("expires_unix"))) {
                s8_parse_i64(v, &out->expires_unix);
            }
        } else if (sec == SEC_TARGET || sec == SEC_DELTA) {
            ManifestArtifact *a = (sec == SEC_TARGET) ? &out->full : &out->delta;
            if (s8_eq(k, s8_lit("url"))) s8_copy_z(v, a->url, sizeof(a->url));
            else if (s8_eq(k, s8_lit("encoding"))) s8_copy_z(v, a->encoding, sizeof(a->encoding));
            else if (s8_eq(k, s8_lit("raw_size"))) {
                i64 n = 0;
                if (s8_parse_i64(v, &n) && n > 0) a->raw_size = (u64)n;
            } else if (s8_eq(k, s8_lit("wire_size"))) {
                i64 n = 0;
                if (s8_parse_i64(v, &n) && n > 0) a->wire_size = (u64)n;
            } else if (s8_eq(k, s8_lit("raw_sha256")) && v.len == 64) {
                fc_hex_decode((const char *)v.data, 64, a->raw_sha256, 32);
            } else if (s8_eq(k, s8_lit("wire_sha256")) && v.len == 64) {
                fc_hex_decode((const char *)v.data, 64, a->wire_sha256, 32);
            } else if (s8_eq(k, s8_lit("from_sha256")) && v.len == 64) {
                fc_hex_decode((const char *)v.data, 64, a->from_sha256, 32);
            }
        }
    }

    if (!cstr_eq(out->app, expected_app)) {
        cstr_fmt(err, 192, "Manifest app '%s' != '%s'", out->app, expected_app);
        return 0;
    }
    if (!out->version[0] || out->seq == 0) {
        cstr_fmt(err, 192, "Manifest missing version or seq");
        return 0;
    }
    i64 now = os_wall_unix_sec();
    if (out->expires_unix <= 0 || now > out->expires_unix) {
        i64 skew = 0;
        if (server_unix_sec > 0) {
            skew = now > server_unix_sec ? (now - server_unix_sec) : (server_unix_sec - now);
        }
        if (server_unix_sec > 0 && skew > 300) {
            cstr_fmt(err, 192, "Manifest expired (freeze protection; check system clock)");
        } else {
            cstr_fmt(err, 192, "Manifest expired (freeze protection)");
        }
        return 0;
    }
    if (out->full.url[0] && out->full.raw_size > 0 && out->full.wire_size > 0 &&
        out->full.raw_size <= UPDATER_MAX_BINARY_BYTES &&
        out->full.wire_size <= UPDATER_MAX_BINARY_BYTES) {
        out->full.valid = 1;
    }
    if (out->delta.url[0] && out->delta.wire_size > 0 &&
        out->delta.wire_size <= UPDATER_MAX_BINARY_BYTES) {
        out->delta.raw_size = out->full.raw_size;
        MemoryCopy(out->delta.raw_sha256, out->full.raw_sha256, 32);
        out->delta.valid = 1;
    }
    if (!out->full.valid) {
        cstr_fmt(err, 192, "No valid target.%s entry in manifest", updater_platform_tag());
        return 0;
    }
    return 1;
}

static b32 hash_file_sha256(const char *path, u8 out_hash[32], u8 **out_bytes, usize *out_len) {
    usize len = 0;
    u8 *data = os_file_read_alloc(path, UPDATER_MAX_BINARY_BYTES, &len);
    if (!data || len == 0) {
        os_mem_free(data);
        return 0;
    }
    fc_sha256_bytes(data, len, out_hash);
    if (out_bytes) *out_bytes = data;
    else os_mem_free(data);
    if (out_len) *out_len = len;
    return 1;
}

static b32 verify_exe_magic(const u8 *data, usize len) {
    if (!data || len < 4) return 0;
#ifdef _WIN32
    return (data[0] == 'M' && data[1] == 'Z') ? 1 : 0;
#else
    return (data[0] == 0x7fu && data[1] == 'E' && data[2] == 'L' && data[3] == 'F') ? 1 : 0;
#endif
}

static void bump_rev_locked(void) {
    g_upd.view.revision = __atomic_add_fetch(&g_upd.rev, 1, __ATOMIC_RELEASE);
    void (*wake)(void) = __atomic_load_n(&g_upd.wake_fn, __ATOMIC_ACQUIRE);
    if (wake) wake();
}

void updater_set_wake_fn(void (*fn)(void)) {
    __atomic_store_n(&g_upd.wake_fn, fn, __ATOMIC_RELEASE);
}

void updater_set_pre_restart_fn(void (*fn)(void)) {
    __atomic_store_n(&g_upd.pre_restart_fn, fn, __ATOMIC_RELEASE);
}

static void dl_progress_cb(u64 received, u64 total, void *ctx) {
    (void)ctx;
    os_mutex_lock(g_upd.mu);
    g_upd.view.download_bytes = received;
    if (total > 0) g_upd.view.download_total = total;
    bump_rev_locked();
    os_mutex_unlock(g_upd.mu);
}

/* --- Background Job Implementation (Multi-URL HTTPS -> HTTP -> GitHub Fallback + User Telemetry) --- */

typedef struct {
    char url[256];
    b32  is_auto_downgrade;
} FeedCandidate;

static b32 url_is_https(const char *url) {
    return url && s8_starts_with_nocase(s8_from_cstr(url), s8_lit("https://"));
}

static b32 url_is_loopback_http(const char *url) {
    if (!url) return 0;
    s8 s = s8_from_cstr(url);
    if (!s8_starts_with_nocase(s, s8_lit("http://"))) return 0;
    s8 host = s8_from_parts(s.data + 7, s.len - 7);
    static const char *const k_hosts[] = { "127.0.0.1", "localhost", "[::1]" };
    for (usize i = 0; i < ArrayCount(k_hosts); ++i) {
        s8 h = s8_from_cstr(k_hosts[i]);
        if (s8_starts_with_nocase(host, h)) {
            if (host.len == h.len) return 1;
            u8 c = host.data[h.len];
            if (c == ':' || c == '/' || c == '?' || c == '#') return 1;
        }
    }
    return 0;
}

static b32 url_is_third_party_git(const char *url) {
    if (!url) return 0;
    s8 s = s8_from_cstr(url);
    if (s8_starts_with_nocase(s, s8_lit("https://"))) s = s8_from_parts(s.data + 8, s.len - 8);
    else if (s8_starts_with_nocase(s, s8_lit("http://"))) s = s8_from_parts(s.data + 7, s.len - 7);
    return s8_starts_with_nocase(s, s8_lit("github.com/")) ||
           s8_starts_with_nocase(s, s8_lit("api.github.com/")) ||
           s8_starts_with_nocase(s, s8_lit("raw.githubusercontent.com/")) ||
           s8_starts_with_nocase(s, s8_lit("release-assets.githubusercontent.com/")) ||
           s8_starts_with_nocase(s, s8_lit("objects.githubusercontent.com/")) ||
           s8_starts_with_nocase(s, s8_lit("gitlab.com/")) ||
           s8_starts_with_nocase(s, s8_lit("codeberg.org/")) ||
           s8_starts_with_nocase(s, s8_lit("bitbucket.org/"));
}

static void format_client_headers(const char *url, b32 is_auto_downgrade,
                                  const char *app_name, const char *cur_ver,
                                  const char *token, char out[256]) {
    out[0] = '\0';
    /* Never send private per-user access keys or client telemetry headers to third-party Git hosts. */
    if (url_is_third_party_git(url)) return;
    /* Never leak X-FC-Token over an auto-downgraded http:// fallback. */
    b32 send_token = token && token[0] &&
                     (!is_auto_downgrade || url_is_https(url) || url_is_loopback_http(url));
    if (send_token) {
        cstr_fmt(out, 256, "X-FC-Token: %s\nX-FC-App: %s\nX-FC-Version: %s\n",
                 token, app_name, cur_ver);
    } else {
        cstr_fmt(out, 256, "X-FC-App: %s\nX-FC-Version: %s\n", app_name, cur_ver);
    }
}

static void add_candidate_url(FeedCandidate list[8], i32 *count, const char *url, b32 is_auto_downgrade) {
    if (!url || !url[0] || *count >= 8) return;
    s8 u = s8_from_cstr(url);
    if (!s8_starts_with_nocase(u, s8_lit("http://")) &&
        !s8_starts_with_nocase(u, s8_lit("https://"))) return;
    for (i32 i = 0; i < *count; ++i) {
        if (cstr_eq(list[i].url, url)) {
            /* Explicit user-configured HTTP overrides an earlier auto-downgraded entry. */
            if (!is_auto_downgrade) list[i].is_auto_downgrade = 0;
            return;
        }
    }
    s8_copy_z(u, list[*count].url, sizeof(list[*count].url));
    list[*count].is_auto_downgrade = is_auto_downgrade;
    (*count)++;
}

static void append_url_list(FeedCandidate list[8], i32 *count, const char *raw_csv, const char *app_name) {
    if (!raw_csv || !raw_csv[0]) return;
    s8 rem = s8_from_cstr(raw_csv);
    while (rem.len > 0 && *count < 8) {
        isize sep = -1;
        for (isize i = 0; i < rem.len; ++i) {
            if (rem.data[i] == ',' || rem.data[i] == ';') {
                sep = i;
                break;
            }
        }
        s8 tok = sep >= 0 ? s8_from_parts(rem.data, sep) : rem;
        rem = sep >= 0 ? s8_from_parts(rem.data + sep + 1, rem.len - sep - 1) : s8_from_parts(NULL, 0);
        tok = s8_trim(tok);
        if (tok.len <= 0) continue;
        char u[256];
        s8_copy_z(tok, u, sizeof(u));
        /* If user pasted a bare host or IP:PORT (e.g. "1.2.3.4:8080" or "updates.example.com"), expand cleanly. */
        if (!s8_starts_with_nocase(s8_from_cstr(u), s8_lit("http://")) &&
            !s8_starts_with_nocase(s8_from_cstr(u), s8_lit("https://"))) {
            if (cstr_find_char(u, '/') == NULL && cstr_find_char(u, ' ') == NULL) {
                char expanded[256];
                const char *app = (app_name && app_name[0]) ? app_name : "app";
                cstr_fmt(expanded, sizeof(expanded), "https://%s/%s/manifest.txt", u, app);
                s8_copy_z(s8_from_cstr(expanded), u, sizeof(u));
            }
        }
        add_candidate_url(list, count, u, 0);
        /* For self-hosted HTTPS endpoints, automatically add HTTP fallback next (without X-FC-Token). */
        if (url_is_https(u) && !url_is_third_party_git(u)) {
            char http_fb[256];
            cstr_fmt(http_fb, sizeof(http_fb), "http://%s", u + 8);
            add_candidate_url(list, count, http_fb, 1);
        }
    }
}

static void run_check_job(void) {
    char feed_url[256];
    char fallback_url[256];
    char token[64];
    char app_name[48];
    char cur_ver[32];
    char exe_path[OS_PATH_MAX];
    b32 have_pk1 = 0;
    b32 have_pk2 = 0;
    u8 pk1[32], pk2[32];

    os_mutex_lock(g_upd.mu);
    s8_copy_z(s8_from_cstr(g_upd.view.feed_url), feed_url, sizeof(feed_url));
    s8_copy_z(s8_from_cstr(g_upd.view.fallback_url), fallback_url, sizeof(fallback_url));
    s8_copy_z(s8_from_cstr(g_upd.view.access_token), token, sizeof(token));
    s8_copy_z(s8_from_cstr(g_upd.app_name), app_name, sizeof(app_name));
    s8_copy_z(s8_from_cstr(g_upd.current_version), cur_ver, sizeof(cur_ver));
    s8_copy_z(s8_from_cstr(g_upd.exe_path), exe_path, sizeof(exe_path));
    have_pk1 = g_upd.have_pubkey1;
    have_pk2 = g_upd.have_pubkey2;
    MemoryCopy(pk1, g_upd.pubkey1, 32);
    MemoryCopy(pk2, g_upd.pubkey2, 32);

    FeedCandidate candidates[8];
    MemoryZero(candidates, sizeof(candidates));
    i32 cand_count = 0;
    append_url_list(candidates, &cand_count, feed_url, app_name);
    append_url_list(candidates, &cand_count, fallback_url, app_name);

    if (cand_count == 0) {
        g_upd.view.state = UPDATER_IDLE;
        g_upd.view.configured = 0;
        g_upd.view.error[0] = '\0';
        bump_rev_locked();
        os_mutex_unlock(g_upd.mu);
        return;
    }
    g_upd.view.state = UPDATER_CHECKING;
    g_upd.view.error[0] = '\0';
    bump_rev_locked();
    os_mutex_unlock(g_upd.mu);

    ParsedManifest pm;
    MemoryZero(&pm, sizeof(pm));
    char active_url[512];
    active_url[0] = '\0';
    b32 active_from_downgrade = 0;
    char last_err[192];
    last_err[0] = '\0';
    b32 got_valid = 0;
    b32 cancelled = 0;

    for (i32 ci = 0; ci < cand_count; ++ci) {
        if (__atomic_load_n(&g_upd.cancel_flag, __ATOMIC_ACQUIRE)) {
            cancelled = 1;
            break;
        }
        char hdrs[256];
        format_client_headers(candidates[ci].url, candidates[ci].is_auto_downgrade,
                              app_name, cur_ver, token, hdrs);

        OsHttpRequest req;
        MemoryZero(&req, sizeof(req));
        req.url = candidates[ci].url;
        req.extra_headers = hdrs[0] ? hdrs : NULL;
        req.timeout_ms = 8000;
        req.max_bytes = UPDATER_MAX_MANIFEST_BYTES;
        req.cancel_flag = &g_upd.cancel_flag;

        OsHttpResponse resp;
        if (!os_http_get(&req, &resp)) {
            if (resp.cancelled) {
                cancelled = 1;
                os_http_response_free(&resp);
                break;
            }
            if (!last_err[0]) {
                cstr_fmt(last_err, sizeof(last_err), "%s",
                         resp.err[0] ? resp.err : "Could not reach update server");
            }
            os_http_response_free(&resp);
            continue;
        }
        if (resp.status_code != 200) {
            if (resp.status_code == 403) {
                cstr_fmt(last_err, sizeof(last_err), "Access key rejected or revoked (HTTP 403)");
            } else if (!last_err[0]) {
                cstr_fmt(last_err, sizeof(last_err), "Server returned HTTP %d", resp.status_code);
            }
            os_http_response_free(&resp);
            continue;
        }

        char verr[192];
        verr[0] = '\0';
        b32 ok = parse_and_verify_manifest(resp.body, resp.body_len, app_name, cur_ver,
                                           resp.server_unix_sec,
                                           have_pk1, pk1, have_pk2, pk2, &pm, verr);
        if (ok) {
            /* Always keep the logical feed URL as the base for relative artifact resolution
             * and UI display. Redirect targets (e.g., GitHub Releases -> release-assets.githubusercontent.com
             * presigned Azure blob URLs with per-object UUIDs & JWTs) do not host sibling files
             * and return HTTP 618 if queried directly with a relative filename. */
            s8_copy_z(s8_from_cstr(candidates[ci].url), active_url, sizeof(active_url));
            active_from_downgrade = candidates[ci].is_auto_downgrade;
            os_http_response_free(&resp);
            got_valid = 1;
            break;
        }
        os_http_response_free(&resp);
        /* Keep cryptographic/verification error if no later fallback succeeds. */
        s8_copy_z(s8_from_cstr(verr), last_err, sizeof(last_err));
    }

    if (!got_valid) {
        os_mutex_lock(g_upd.mu);
        g_upd.view.state = cancelled ? UPDATER_IDLE : UPDATER_ERROR;
        if (!cancelled) {
            s8_copy_z(s8_from_cstr(last_err[0] ? last_err : "Could not reach update server"),
                      g_upd.view.error, sizeof(g_upd.view.error));
        }
        bump_rev_locked();
        os_mutex_unlock(g_upd.mu);
        return;
    }

    /* Enforce monotonic seq (rollback protection). */
    PersistedState ps;
    load_persisted_state(app_name, &ps);
    if (pm.seq < ps.last_seen_seq) {
        os_mutex_lock(g_upd.mu);
        g_upd.view.state = UPDATER_ERROR;
        cstr_fmt(g_upd.view.error, sizeof(g_upd.view.error),
                 "Rollback blocked: manifest seq %llu < %llu", pm.seq, ps.last_seen_seq);
        bump_rev_locked();
        os_mutex_unlock(g_upd.mu);
        return;
    }
    ps.last_seen_seq = pm.seq;
    ps.last_check_unix = os_wall_unix_sec();
    save_persisted_state(app_name, &ps);

    i32 cmp = updater_semver_cmp(pm.version, cur_ver);
    b32 quarantined = (cmp > 0) && is_version_quarantined(app_name, pm.version);
    b32 delta_matches = 0;
    if (cmp > 0 && !quarantined && pm.delta.valid && exe_path[0]) {
        u8 cur_hash[32];
        if (hash_file_sha256(exe_path, cur_hash, NULL, NULL) &&
            MemoryMatch(cur_hash, pm.delta.from_sha256, 32)) {
            delta_matches = 1;
        }
    }

    os_mutex_lock(g_upd.mu);
    g_upd.view.last_check_unix = ps.last_check_unix;
    s8_copy_z(s8_from_cstr(active_url), g_upd.active_base_url, sizeof(g_upd.active_base_url));
    g_upd.active_from_downgrade = active_from_downgrade;
    s8_copy_z(s8_from_cstr(active_url), g_upd.view.active_source_url, sizeof(g_upd.view.active_source_url));
    if (cmp <= 0 || quarantined) {
        g_upd.has_manifest = 0;
        g_upd.view.state = UPDATER_UP_TO_DATE;
        g_upd.view.available_version[0] = '\0';
        g_upd.view.notes[0] = '\0';
        g_upd.view.using_delta = 0;
        g_upd.view.delta_size = 0;
        g_upd.view.full_size = 0;
        if (quarantined) {
            cstr_fmt(g_upd.view.error, sizeof(g_upd.view.error),
                     "Skipped quarantined v%s (previously rolled back)", pm.version);
        }
    } else {
        g_upd.manifest = pm;
        g_upd.has_manifest = 1;
        g_upd.view.state = UPDATER_AVAILABLE;
        s8_copy_z(s8_from_cstr(pm.version), g_upd.view.available_version, sizeof(g_upd.view.available_version));
        s8_copy_z(s8_from_cstr(pm.notes), g_upd.view.notes, sizeof(g_upd.view.notes));
        g_upd.view.using_delta = delta_matches;
        g_upd.view.delta_size = delta_matches ? pm.delta.wire_size : 0;
        g_upd.view.full_size = pm.full.wire_size;
        g_upd.view.can_write_install = exe_path[0] ? updater_check_dir_writable(exe_path) : 0;
    }
    bump_rev_locked();
    os_mutex_unlock(g_upd.mu);
}

static b32 download_and_decode_artifact(const char *feed_url,
                                        b32 from_auto_downgrade,
                                        const ManifestArtifact *art,
                                        b32 is_delta,
                                        const u8 *old_exe_bytes, usize old_exe_len,
                                        u8 **out_raw, usize *out_raw_len,
                                        b32 *out_cancelled, char err[192]) {
    *out_raw = NULL;
    *out_raw_len = 0;
    *out_cancelled = 0;

    char url[1024];
    if (!resolve_artifact_url(feed_url, art->url, url, err)) return 0;

    os_mutex_lock(g_upd.mu);
    g_upd.view.download_bytes = 0;
    g_upd.view.download_total = art->wire_size;
    g_upd.view.using_delta = is_delta;
    bump_rev_locked();
    os_mutex_unlock(g_upd.mu);

    char hdrs[256];
    os_mutex_lock(g_upd.mu);
    format_client_headers(url, from_auto_downgrade,
                          g_upd.app_name, g_upd.current_version, g_upd.view.access_token, hdrs);
    os_mutex_unlock(g_upd.mu);

    OsHttpRequest req;
    MemoryZero(&req, sizeof(req));
    req.url = url;
    req.extra_headers = hdrs[0] ? hdrs : NULL;
    req.timeout_ms = 60000;
    req.max_bytes = (usize)art->wire_size;
    req.cancel_flag = &g_upd.cancel_flag;
    req.on_progress = dl_progress_cb;

    OsHttpResponse resp;
    if (!os_http_get(&req, &resp)) {
        *out_cancelled = resp.cancelled;
        cstr_fmt(err, 192, "%s", resp.err[0] ? resp.err : "Download failed");
        os_http_response_free(&resp);
        return 0;
    }
    if (resp.status_code != 200) {
        cstr_fmt(err, 192, "Artifact HTTP %d", resp.status_code);
        os_http_response_free(&resp);
        return 0;
    }
    if ((u64)resp.body_len != art->wire_size) {
        cstr_fmt(err, 192, "Wire size mismatch (%llu != %llu)", (u64)resp.body_len, art->wire_size);
        os_http_response_free(&resp);
        return 0;
    }

    u8 wire_hash[32];
    fc_sha256_bytes(resp.body, resp.body_len, wire_hash);
    if (!MemoryMatch(wire_hash, art->wire_sha256, 32)) {
        cstr_fmt(err, 192, "Wire SHA-256 mismatch (corrupt or tampered)");
        os_http_response_free(&resp);
        return 0;
    }

    u8 *decoded = NULL;
    usize decoded_len = 0;
    if (cstr_eq(art->encoding, "raw")) {
        decoded = resp.body;
        decoded_len = resp.body_len;
        resp.body = NULL;
    } else if (cstr_eq(art->encoding, "zstd") || cstr_eq(art->encoding, "zstd-patch")) {
        decoded = (u8 *)os_mem_alloc((usize)art->raw_size);
        if (!decoded) {
            os_http_response_free(&resp);
            cstr_fmt(err, 192, "Out of memory allocating %llu bytes", art->raw_size);
            return 0;
        }
        const u8 *dict = is_delta ? old_exe_bytes : NULL;
        usize dict_len = is_delta ? old_exe_len : 0;
        if (!fc_zstd_decompress(resp.body, resp.body_len, dict, dict_len,
                                decoded, (usize)art->raw_size, &decoded_len)) {
            os_mem_free(decoded);
            os_http_response_free(&resp);
            cstr_fmt(err, 192, is_delta ? "zstd delta patch failed" : "zstd decompression failed");
            return 0;
        }
        os_http_response_free(&resp);
    } else {
        os_http_response_free(&resp);
        cstr_fmt(err, 192, "Unsupported encoding '%s'", art->encoding);
        return 0;
    }

    if ((u64)decoded_len != art->raw_size) {
        os_mem_free(decoded);
        cstr_fmt(err, 192, "Decoded size mismatch (%llu != %llu)", (u64)decoded_len, art->raw_size);
        return 0;
    }
    u8 raw_hash[32];
    fc_sha256_bytes(decoded, decoded_len, raw_hash);
    if (!MemoryMatch(raw_hash, art->raw_sha256, 32)) {
        os_mem_free(decoded);
        cstr_fmt(err, 192, "Binary SHA-256 mismatch after decode");
        return 0;
    }
    if (!verify_exe_magic(decoded, decoded_len)) {
        os_mem_free(decoded);
        cstr_fmt(err, 192, "Downloaded file is not a valid executable");
        return 0;
    }

    *out_raw = decoded;
    *out_raw_len = decoded_len;
    return 1;
}

static void run_download_job(void) {
    char feed_url[512];
    char exe_path[OS_PATH_MAX];
    b32 from_downgrade = 0;
    ParsedManifest pm;

    os_mutex_lock(g_upd.mu);
    if (!g_upd.has_manifest || g_upd.swapping) {
        os_mutex_unlock(g_upd.mu);
        return;
    }
    g_upd.staged_ready = 0;
    pm = g_upd.manifest;
    const char *src_u = g_upd.active_base_url[0] ? g_upd.active_base_url
                      : (g_upd.view.active_source_url[0] ? g_upd.view.active_source_url : g_upd.view.feed_url);
    s8_copy_z(s8_from_cstr(src_u), feed_url, sizeof(feed_url));
    from_downgrade = g_upd.active_from_downgrade;
    s8_copy_z(s8_from_cstr(g_upd.exe_path), exe_path, sizeof(exe_path));
    g_upd.view.state = UPDATER_DOWNLOADING;
    g_upd.view.error[0] = '\0';
    bump_rev_locked();
    os_mutex_unlock(g_upd.mu);

    if (!exe_path[0] || !updater_check_dir_writable(exe_path)) {
        os_mutex_lock(g_upd.mu);
        g_upd.view.can_write_install = 0;
        g_upd.view.state = UPDATER_ERROR;
        cstr_fmt(g_upd.view.error, sizeof(g_upd.view.error),
                 "Install directory is read-only; cannot self-update");
        bump_rev_locked();
        os_mutex_unlock(g_upd.mu);
        return;
    }

    u8 *raw_bin = NULL;
    usize raw_len = 0;
    b32 cancelled = 0;
    char err[192];
    err[0] = '\0';
    b32 used_delta = 0;

    /* 1. Try delta first if manifest has matching delta for current exe. */
    if (pm.delta.valid) {
        u8 cur_hash[32];
        u8 *old_bytes = NULL;
        usize old_len = 0;
        if (hash_file_sha256(exe_path, cur_hash, &old_bytes, &old_len) &&
            MemoryMatch(cur_hash, pm.delta.from_sha256, 32)) {
            if (download_and_decode_artifact(feed_url, from_downgrade, &pm.delta, 1, old_bytes, old_len,
                                             &raw_bin, &raw_len, &cancelled, err)) {
                used_delta = 1;
            }
        }
        os_mem_free(old_bytes);
    }

    /* 2. Fallback to full verified download if delta unavailable or failed (unless cancelled). */
    if (!raw_bin && !cancelled) {
        err[0] = '\0';
        download_and_decode_artifact(feed_url, from_downgrade, &pm.full, 0, NULL, 0,
                                     &raw_bin, &raw_len, &cancelled, err);
    }

    if (!raw_bin) {
        os_mutex_lock(g_upd.mu);
        g_upd.staged_ready = 0;
        g_upd.view.state = cancelled ? UPDATER_AVAILABLE : UPDATER_ERROR;
        if (!cancelled) s8_copy_z(s8_from_cstr(err), g_upd.view.error, sizeof(g_upd.view.error));
        bump_rev_locked();
        os_mutex_unlock(g_upd.mu);
        return;
    }

    /* 3. Stage verified executable in the exact same directory as running exe (same filesystem!). */
    os_mutex_lock(g_upd.mu);
    g_upd.view.state = UPDATER_APPLYING;
    g_upd.view.using_delta = used_delta;
    bump_rev_locked();
    os_mutex_unlock(g_upd.mu);

    char staged[OS_PATH_MAX];
    usize staged_len = cstr_fmt(staged, sizeof(staged), "%s.new.%llu", exe_path, os_pid());
    if (staged_len == 0 || staged_len >= sizeof(staged)) {
        os_mem_free(raw_bin);
        os_mutex_lock(g_upd.mu);
        g_upd.staged_ready = 0;
        g_upd.view.state = UPDATER_ERROR;
        cstr_fmt(g_upd.view.error, sizeof(g_upd.view.error), "Executable path too long for staging");
        bump_rev_locked();
        os_mutex_unlock(g_upd.mu);
        return;
    }
    b32 wrote = os_file_write_all(staged, raw_bin, raw_len) && os_file_make_executable(staged);
    os_mem_free(raw_bin);

    if (!wrote) {
        os_file_remove(staged);
        os_mutex_lock(g_upd.mu);
        g_upd.staged_ready = 0;
        g_upd.view.state = UPDATER_ERROR;
        cstr_fmt(g_upd.view.error, sizeof(g_upd.view.error), "Failed staging new binary");
        bump_rev_locked();
        os_mutex_unlock(g_upd.mu);
        return;
    }

    os_mutex_lock(g_upd.mu);
    if (g_upd.swapping) {
        os_mutex_unlock(g_upd.mu);
        os_file_remove(staged);
        return;
    }
    if (g_upd.staged_path[0] && !cstr_eq(g_upd.staged_path, staged)) {
        os_file_remove(g_upd.staged_path);
    }
    s8_copy_z(s8_from_cstr(staged), g_upd.staged_path, sizeof(g_upd.staged_path));
    s8_copy_z(s8_from_cstr(pm.version), g_upd.staged_version, sizeof(g_upd.staged_version));
    g_upd.staged_seq = pm.seq;
    g_upd.staged_ready = 1;
    g_upd.view.state = UPDATER_READY_RESTART;
    g_upd.view.download_bytes = g_upd.view.download_total;
    bump_rev_locked();
    os_mutex_unlock(g_upd.mu);
}

static void updater_worker_fn(const void *req_ptr, void *ctx) {
    (void)ctx;
    if (__atomic_load_n(&g_upd.shutting_down, __ATOMIC_ACQUIRE)) return;
    UpdaterJobKind kind = *(const UpdaterJobKind *)req_ptr;
    if (kind == UPD_JOB_CHECK) run_check_job();
    else if (kind == UPD_JOB_DOWNLOAD) run_download_job();
}

/* --- Atomic Swap & Relaunch --- */

b32 updater_commit_staged_swap(char *err_buf, usize err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    os_mutex_lock(g_upd.mu);
    if (g_upd.swapping || !g_upd.staged_ready || !g_upd.staged_path[0] || !g_upd.exe_path[0]) {
        b32 busy = g_upd.swapping;
        os_mutex_unlock(g_upd.mu);
        if (err_buf && err_cap > 0) {
            cstr_fmt(err_buf, err_cap, busy ? "Update swap already in progress" : "No staged update ready");
        }
        return 0;
    }
    g_upd.swapping = 1;
    char staged[OS_PATH_MAX];
    char exe_path[OS_PATH_MAX];
    char cur_ver[32];
    char new_ver[32];
    char app_name[48];
    s8_copy_z(s8_from_cstr(g_upd.staged_path), staged, sizeof(staged));
    s8_copy_z(s8_from_cstr(g_upd.exe_path), exe_path, sizeof(exe_path));
    s8_copy_z(s8_from_cstr(g_upd.current_version), cur_ver, sizeof(cur_ver));
    s8_copy_z(s8_from_cstr(g_upd.staged_version), new_ver, sizeof(new_ver));
    s8_copy_z(s8_from_cstr(g_upd.app_name), app_name, sizeof(app_name));
    os_mutex_unlock(g_upd.mu);

    b32 ok = 0;
    char old_exe[OS_PATH_MAX];
    if (!updater_old_path(exe_path, old_exe)) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Executable path too long for backup");
        goto done;
    }

    /* Write boot health-check marker BEFORE swapping so a boot crash triggers automatic rollback. */
    char pend_path[OS_PATH_MAX];
    pend_path[0] = '\0';
    if (updater_state_file(app_name, "update_pending.txt", pend_path, 1)) {
        char pbuf[256];
        i32 pn = cstr_fmt(pbuf, sizeof(pbuf), "from_version=%s\nto_version=%s\nattempts=0\n",
                          cur_ver, new_ver);
        if (pn > 0 && (usize)pn < sizeof(pbuf)) {
            os_file_write_atomic(pend_path, pbuf, (usize)pn);
        }
    } else {
        pend_path[0] = '\0';
    }

    os_file_remove(old_exe);
#ifdef _WIN32
    /* Win32 permits renaming a running .exe on the same volume, then moving .new into its slot. */
    if (!os_file_rename(exe_path, old_exe)) {
        if (pend_path[0]) os_file_remove(pend_path);
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Failed renaming running executable to .old");
        goto done;
    }
    if (!os_file_rename(staged, exe_path)) {
        os_file_rename(old_exe, exe_path);
        if (pend_path[0]) os_file_remove(pend_path);
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Failed moving staged binary into place");
        goto done;
    }
    os_notify_file_changed(exe_path);
#else
    /* Linux/BSD: hardlink backup to .old, falling back to full copy on FAT32/exFAT/NFS/FUSE. */
    if (!os_file_hardlink(exe_path, old_exe)) {
        usize cur_len = 0;
        u8 *cur_bytes = os_file_read_alloc(exe_path, UPDATER_MAX_BINARY_BYTES, &cur_len);
        b32 copied = cur_bytes && cur_len > 0 &&
                     os_file_write_all(old_exe, cur_bytes, cur_len) &&
                     os_file_make_executable(old_exe);
        os_mem_free(cur_bytes);
        if (!copied) {
            os_file_remove(old_exe);
            if (pend_path[0]) os_file_remove(pend_path);
            if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Failed backing up current executable to .old");
            goto done;
        }
    }
    if (!os_file_rename(staged, exe_path)) {
        os_file_remove(old_exe);
        if (pend_path[0]) os_file_remove(pend_path);
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Atomic rename failed");
        goto done;
    }
    os_file_make_executable(exe_path);
#endif
    ok = 1;

done:
    os_mutex_lock(g_upd.mu);
    g_upd.swapping = 0;
    if (ok) {
        g_upd.staged_ready = 0;
        g_upd.staged_path[0] = '\0';
        bump_rev_locked();
    }
    os_mutex_unlock(g_upd.mu);
    return ok;
}

/* --- Public API --- */

void updater_check_now(void) {
    if (!g_upd.initialized || !g_upd.worker) return;
    if (__atomic_load_n(&g_upd.shutting_down, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&g_upd.cancel_flag, 0, __ATOMIC_RELEASE);
    UpdaterJobKind k = UPD_JOB_CHECK;
    os_worker_submit(g_upd.worker, &k);
}

void updater_download(void) {
    if (!g_upd.initialized || !g_upd.worker) return;
    if (__atomic_load_n(&g_upd.shutting_down, __ATOMIC_ACQUIRE)) return;
    os_mutex_lock(g_upd.mu);
    b32 busy = g_upd.swapping;
    os_mutex_unlock(g_upd.mu);
    if (busy) return;
    __atomic_store_n(&g_upd.cancel_flag, 0, __ATOMIC_RELEASE);
    UpdaterJobKind k = UPD_JOB_DOWNLOAD;
    os_worker_submit(g_upd.worker, &k);
}

void updater_cancel(void) {
    if (!g_upd.initialized) return;
    __atomic_store_n(&g_upd.cancel_flag, 1, __ATOMIC_RELEASE);
}

void updater_apply_and_restart(void) {
    if (!g_upd.initialized) return;
    char err[192];
    if (!updater_commit_staged_swap(err, sizeof(err))) {
        os_mutex_lock(g_upd.mu);
        g_upd.view.state = UPDATER_ERROR;
        s8_copy_z(s8_from_cstr(err), g_upd.view.error, sizeof(g_upd.view.error));
        bump_rev_locked();
        g_upd.ui_view = g_upd.view;
        os_mutex_unlock(g_upd.mu);
        return;
    }
    void (*pre_restart)(void) = __atomic_load_n(&g_upd.pre_restart_fn, __ATOMIC_ACQUIRE);
    if (pre_restart) pre_restart();
    if (!relaunch_exe_direct(g_upd.exe_path, g_upd.orig_argc, g_upd.orig_argv, err, sizeof(err))) {
        os_mutex_lock(g_upd.mu);
        g_upd.view.state = UPDATER_ERROR;
        s8_copy_z(s8_from_cstr(err), g_upd.view.error, sizeof(g_upd.view.error));
        bump_rev_locked();
        g_upd.ui_view = g_upd.view;
        os_mutex_unlock(g_upd.mu);
    }
}

void updater_set_feed_url(const char *url) {
    if (!g_upd.initialized) return;
    os_mutex_lock(g_upd.mu);
    const char *next = url ? url : "";
    b32 changed = !cstr_eq(g_upd.view.feed_url, next);
    s8_copy_z(s8_from_cstr(next), g_upd.view.feed_url, sizeof(g_upd.view.feed_url));
    g_upd.view.configured = (g_upd.view.feed_url[0] || g_upd.view.fallback_url[0]) ? 1 : 0;
    g_upd.view.error[0] = '\0';
    if (changed) {
        g_upd.active_base_url[0] = '\0';
        g_upd.view.active_source_url[0] = '\0';
        g_upd.has_manifest = 0;
        if (!g_upd.swapping && g_upd.staged_path[0]) {
            os_file_remove(g_upd.staged_path);
            g_upd.staged_path[0] = '\0';
        }
        g_upd.staged_ready = 0;
        if (g_upd.view.state != UPDATER_CHECKING && g_upd.view.state != UPDATER_DOWNLOADING &&
            g_upd.view.state != UPDATER_APPLYING) {
            g_upd.view.state = UPDATER_IDLE;
            g_upd.view.available_version[0] = '\0';
            g_upd.view.notes[0] = '\0';
        }
    }
    save_user_config_locked();
    bump_rev_locked();
    g_upd.ui_view = g_upd.view;
    os_mutex_unlock(g_upd.mu);
}

void updater_set_auto_check(b32 enabled) {
    if (!g_upd.initialized) return;
    os_mutex_lock(g_upd.mu);
    g_upd.view.auto_check = enabled ? 1 : 0;
    save_user_config_locked();
    bump_rev_locked();
    g_upd.ui_view = g_upd.view;
    os_mutex_unlock(g_upd.mu);
}

void updater_set_access_token(const char *token) {
    if (!g_upd.initialized) return;
    os_mutex_lock(g_upd.mu);
    s8_copy_z(s8_from_cstr(token ? token : ""), g_upd.view.access_token, sizeof(g_upd.view.access_token));
    g_upd.view.error[0] = '\0';
    save_user_config_locked();
    bump_rev_locked();
    g_upd.ui_view = g_upd.view;
    os_mutex_unlock(g_upd.mu);
}

b32 updater_init(const UpdaterConfig *cfg) {
    if (!cfg || !cfg->app_name || !cfg->app_name[0]) return 0;
    if (g_upd.initialized) return 1;

    MemoryZero(&g_upd, sizeof(g_upd));
    g_upd.mu = os_mutex_create();
    if (!g_upd.mu) return 0;

    s8_copy_z(s8_from_cstr(cfg->app_name), g_upd.app_name, sizeof(g_upd.app_name));
    s8_copy_z(s8_from_cstr(cfg->app_name), g_upd.view.app_name, sizeof(g_upd.view.app_name));

    const char *ver = (cfg->current_version && cfg->current_version[0]) ? cfg->current_version : "0.1.0";
    char fake_ver[32];
    if (os_env_get("FASTC_FAKE_VERSION", fake_ver, sizeof(fake_ver)) && fake_ver[0]) {
        ver = fake_ver;
    }
    s8_copy_z(s8_from_cstr(ver), g_upd.current_version, sizeof(g_upd.current_version));
    s8_copy_z(s8_from_cstr(ver), g_upd.view.current_version, sizeof(g_upd.view.current_version));

    if (cfg->pubkey1_hex && cstr_len(cfg->pubkey1_hex) == 64 &&
        fc_hex_decode(cfg->pubkey1_hex, 64, g_upd.pubkey1, 32)) {
        g_upd.have_pubkey1 = 1;
    }
    if (cfg->pubkey2_hex && cstr_len(cfg->pubkey2_hex) == 64 &&
        fc_hex_decode(cfg->pubkey2_hex, 64, g_upd.pubkey2, 32)) {
        g_upd.have_pubkey2 = 1;
    }

    if (os_exe_path(g_upd.exe_path, sizeof(g_upd.exe_path))) {
        g_upd.view.can_write_install = updater_check_dir_writable(g_upd.exe_path);
    }
    g_upd.orig_argc = cfg->argc;
    g_upd.orig_argv = cfg->argv;

    load_user_config_locked(cfg->default_feed_url, cfg->fallback_feed_url, cfg->access_token);

    PersistedState ps;
    load_persisted_state(g_upd.app_name, &ps);
    g_upd.view.last_check_unix = ps.last_check_unix;

    g_upd.worker = os_worker_create("fc-updater", sizeof(UpdaterJobKind), updater_worker_fn, NULL);
    if (!g_upd.worker) {
        os_mutex_destroy(g_upd.mu);
        g_upd.mu = NULL;
        return 0;
    }

    g_upd.initialized = 1;
    g_upd.view.revision = __atomic_add_fetch(&g_upd.rev, 1, __ATOMIC_RELEASE);
    g_upd.ui_view = g_upd.view;

    g_upd_api.view = &g_upd.ui_view;
    g_upd_api.check_now = updater_check_now;
    g_upd_api.download = updater_download;
    g_upd_api.cancel = updater_cancel;
    g_upd_api.apply_and_restart = updater_apply_and_restart;
    g_upd_api.set_feed_url = updater_set_feed_url;
    g_upd_api.set_auto_check = updater_set_auto_check;
    g_upd_api.set_access_token = updater_set_access_token;

    /* Quiet background check on launch (rate-limited to at most once every 24h). */
    b32 skip_flag = 0;
    for (int i = 1; i < cfg->argc; ++i) {
        if (cstr_eq(cfg->argv[i], "--no-update-check")) skip_flag = 1;
    }
    if (!skip_flag && g_upd.view.auto_check && g_upd.view.configured) {
        i64 now = os_wall_unix_sec();
        if (ps.last_check_unix == 0 ||
            now < ps.last_check_unix ||
            (now - ps.last_check_unix) >= UPDATER_CHECK_INTERVAL_SEC) {
            updater_check_now();
        }
    }
    return 1;
}

void updater_shutdown(void) {
    if (!g_upd.initialized) return;
    __atomic_store_n(&g_upd.shutting_down, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_upd.cancel_flag, 1, __ATOMIC_RELEASE);
    if (g_upd.worker) {
        os_worker_destroy(g_upd.worker);
        g_upd.worker = NULL;
    }
    if (g_upd.staged_path[0]) {
        os_file_remove(g_upd.staged_path);
        g_upd.staged_path[0] = '\0';
    }
    if (g_upd.mu) {
        os_mutex_destroy(g_upd.mu);
        g_upd.mu = NULL;
    }
    g_upd.initialized = 0;
}

const UpdaterAPI *updater_api(void) {
    if (!g_upd.initialized) return NULL;
    updater_refresh_ui_view();
    return &g_upd_api;
}

void updater_fill_view(UpdaterView *out) {
    if (!out) return;
    if (!g_upd.initialized || !g_upd.mu) {
        MemoryZero(out, sizeof(*out));
        return;
    }
    os_mutex_lock(g_upd.mu);
    *out = g_upd.view;
    os_mutex_unlock(g_upd.mu);
}

u32 updater_revision(void) {
    return __atomic_load_n(&g_upd.rev, __ATOMIC_ACQUIRE);
}

b32 updater_needs_redraw(void) {
    u32 r = updater_revision();
    if (g_upd.initialized && r != g_upd.ui_view.revision) {
        updater_refresh_ui_view();
    }
    if (r != g_upd.last_drawn_rev) {
        g_upd.last_drawn_rev = r;
        return 1;
    }
    return 0;
}

b32 updater_wait_idle(u32 timeout_ms) {
    if (!g_upd.initialized || !g_upd.worker) return 1;
    return os_worker_wait_timeout(g_upd.worker, timeout_ms);
}

b32 updater_stage_ready(void) {
    if (!g_upd.initialized || !g_upd.mu) return 0;
    os_mutex_lock(g_upd.mu);
    b32 r = g_upd.staged_ready;
    os_mutex_unlock(g_upd.mu);
    return r;
}
