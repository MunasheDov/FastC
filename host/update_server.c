/*
 * host/update_server.c - Self-hosted HTTP/1.1 update endpoint & Ed25519 release publisher.
 *
 * Security invariants:
 *   - Serves ONLY `<root>/<app>/manifest.txt`, `<root>/<app>/<app>-manifest.txt`,
 *     `<root>/<app>/<safe>.zst|.zpatch`, and `<root>/<app>/files/<filename>`.
 *   - Rejects dot-segments, symlinks, non-ASCII/percent-encoded paths, and path traversal.
 *   - Streams files in bounded 64 KiB chunks (supports GET, HEAD, Range: bytes=a-b).
 *   - Never hardcodes any personal IP; manifests use relative `files/...` URLs.
 */

#include "update_server.h"
#include "os.h"
#include "updater.h"
#include "updater_crypto.h"

enum {
    SRV_REQ_BUF_MAX       = 4096,
    SRV_HDR_TIMEOUT_MS    = 5000,
    SRV_CHUNK_BYTES       = 65536,
    SRV_MAX_DELTAS        = 3,
    SRV_MAX_ARCH_CANDS    = 64,
    SRV_DEFAULT_EXP_D     = 90,
    SRV_MAX_BACKEND_USERS = 256,
    SRV_WORKER_THREADS    = 4,
    SRV_QUEUE_CAP         = 32,
};

typedef struct {
    OsTcpConn *conn;
    char       peer_ip[48];
} SrvJob;

typedef struct {
    OsMutex             *mu;
    OsMutex             *q_mu;
    OsCond              *q_cond;
    OsTcpServer         *tcp;
    OsThread            *thread;
    OsThread            *workers[SRV_WORKER_THREADS];
    i32                  worker_count;
    SrvJob               queue[SRV_QUEUE_CAP];
    u32                  q_head;
    u32                  q_count;
    volatile i32         stop_flag;
    volatile u32         rev;
    b32                  initialized;
    b32                  users_truncated;
    u32                  user_count;
    UpdateServerUserInfo users[SRV_MAX_BACKEND_USERS];
    UpdateServerView     view;
} ServerRuntime;

static ServerRuntime g_srv;
static void reload_users_locked(void);

static void srv_bump_rev_locked(void) {
    g_srv.view.revision = __atomic_add_fetch(&g_srv.rev, 1, __ATOMIC_RELEASE);
}

static void srv_note_error_locked(const char *msg) {
    if (!msg) return;
    s8_copy_z(s8_from_cstr(msg), g_srv.view.last_error, sizeof(g_srv.view.last_error));
    srv_bump_rev_locked();
}

static void srv_note_error(const char *msg) {
    if (!g_srv.initialized || !g_srv.mu || !msg) return;
    os_mutex_lock(g_srv.mu);
    srv_note_error_locked(msg);
    os_mutex_unlock(g_srv.mu);
}

static b32 is_safe_ident(const char *s, usize max_len) {
    if (!s || !s[0]) return 0;
    usize n = 0;
    for (; s[n]; ++n) {
        char c = s[n];
        b32 ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) return 0;
        if (n >= max_len) return 0;
    }
    if (s[0] == '.') return 0;
    return 1;
}

/* --- Keygen & Ed25519 Signing --- */

b32 update_server_keygen(const char *key_path, char pubkey_hex_out[65],
                         char *err_buf, usize err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    if (pubkey_hex_out) pubkey_hex_out[0] = '\0';
    if (!key_path || !key_path[0]) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Empty key path");
        return 0;
    }
    u8 seed[32];
    if (!os_random_bytes(seed, sizeof(seed))) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "os_random_bytes failed");
        return 0;
    }
    u8 secret[64];
    u8 pub[32];
    fc_ed25519_keypair(secret, pub, seed);
    MemoryZero(seed, sizeof(seed));

    char sec_hex[129];
    char pub_hex[65];
    fc_hex_encode(secret, 64, sec_hex);
    fc_hex_encode(pub, 32, pub_hex);
    MemoryZero(secret, sizeof(secret));

    os_dir_ensure_parent(key_path);
    char content[512];
    i32 n = cstr_fmt(content, sizeof(content),
                     "# FastC Ed25519 Release Signing Key (keep private!)\n"
                     "key_id=1\n"
                     "secret=%s\n"
                     "public=%s\n",
                     sec_hex, pub_hex);
    MemoryZero(sec_hex, sizeof(sec_hex));
    if (n <= 0 || (usize)n >= sizeof(content) || !os_file_write_atomic(key_path, content, (usize)n)) {
        MemoryZero(content, sizeof(content));
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Failed writing key file %s", key_path);
        return 0;
    }
    MemoryZero(content, sizeof(content));
    if (pubkey_hex_out) s8_copy_z(s8_from_cstr(pub_hex), pubkey_hex_out, 65);
    return 1;
}

b32 update_server_read_key(const char *key_path, u8 secret_out[64], u8 pub_out[32],
                           i64 *key_id_out, char *err_buf, usize err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    if (key_id_out) *key_id_out = 1;
    if (!key_path || !key_path[0]) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Empty signing key path");
        return 0;
    }
    char buf[1024];
    usize len = 0;
    if (!os_file_read(key_path, buf, sizeof(buf) - 1, &len)) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Cannot read signing key: %s", key_path);
        return 0;
    }
    buf[len] = '\0';
    b32 got_sec = 0;
    b32 got_pub = 0;
    s8 rem = s8_from_parts((const u8 *)buf, (isize)len);
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        s8 line = s8_trim(ln.ok ? ln.head : rem);
        rem = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
        if (line.len == 0 || line.data[0] == '#') continue;
        s8_cut_result kv = s8_cut(line, '=');
        if (!kv.ok) continue;
        s8 k = s8_trim(kv.head);
        s8 v = s8_trim(kv.tail);
        if (s8_eq(k, s8_lit("key_id")) && key_id_out) {
            s8_parse_i64(v, key_id_out);
        } else if (s8_eq(k, s8_lit("secret")) && v.len == 128 && secret_out) {
            got_sec = fc_hex_decode((const char *)v.data, 128, secret_out, 64);
        } else if (s8_eq(k, s8_lit("public")) && v.len == 64 && pub_out) {
            got_pub = fc_hex_decode((const char *)v.data, 64, pub_out, 32);
        }
    }
    MemoryZero(buf, sizeof(buf));
    if ((secret_out && !got_sec) || (pub_out && !got_pub)) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Invalid key file format: %s", key_path);
        return 0;
    }
    return 1;
}

b32 update_server_sign_body(const u8 *body, usize body_len,
                            const u8 secret_key[64], i64 key_id,
                            u8 **out_signed, usize *out_len) {
    if (!body || body_len == 0 || !secret_key || !out_signed || !out_len) return 0;
    u8 sig[64];
    fc_ed25519_sign(sig, secret_key, body, body_len);
    char sig_hex[129];
    fc_hex_encode(sig, 64, sig_hex);

    char hdr[256];
    i32 hlen = cstr_fmt(hdr, sizeof(hdr), "sig_v1=%s\nkey_id=%lld\n---\n", sig_hex, key_id);
    if (hlen <= 0 || (usize)hlen >= sizeof(hdr)) return 0;

    usize total = (usize)hlen + body_len;
    u8 *buf = (u8 *)os_mem_alloc(total + 1);
    if (!buf) return 0;
    MemoryCopy(buf, hdr, (usize)hlen);
    MemoryCopy(buf + hlen, body, body_len);
    buf[total] = '\0';
    *out_signed = buf;
    *out_len = total;
    return 1;
}

/* --- Published App Scanning (Populates UpdateServerView.apps[]) --- */

static void parse_manifest_summary(const char *app_dir_name, const char *manifest_path,
                                   UpdateServerAppInfo *out) {
    MemoryZero(out, sizeof(*out));
    s8_copy_z(s8_from_cstr(app_dir_name), out->app_name, sizeof(out->app_name));
    char buf[8192];
    usize len = 0;
    if (!os_file_read(manifest_path, buf, sizeof(buf) - 1, &len)) return;
    buf[len] = '\0';

    enum { SEC_ROOT = 0, SEC_WIN = 1, SEC_LIN = 2, SEC_OTHER = 3 };
    i32 sec = SEC_ROOT;
    b32 in_body = 0;
    s8 rem = s8_from_parts((const u8 *)buf, (isize)len);
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        s8 line = s8_trim(ln.ok ? ln.head : rem);
        rem = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
        if (!in_body) {
            if (s8_eq(line, s8_lit("---"))) in_body = 1;
            continue;
        }
        if (line.len == 0 || line.data[0] == '#') continue;
        if (line.data[0] == '[' && line.data[line.len - 1] == ']') {
            s8 name = s8_from_parts(line.data + 1, line.len - 2);
            if (s8_eq(name, s8_lit("target.win-x64"))) {
                sec = SEC_WIN;
                out->has_win64 = 1;
            } else if (s8_eq(name, s8_lit("target.linux-x64"))) {
                sec = SEC_LIN;
                out->has_linux64 = 1;
            } else {
                sec = SEC_OTHER;
            }
            continue;
        }
        s8_cut_result kv = s8_cut(line, '=');
        if (!kv.ok) continue;
        s8 k = s8_trim(kv.head);
        s8 v = s8_trim(kv.tail);
        if (sec == SEC_ROOT) {
            if (s8_eq(k, s8_lit("version"))) s8_copy_z(v, out->version, sizeof(out->version));
            else if (s8_eq(k, s8_lit("seq"))) {
                i64 n = 0;
                if (s8_parse_i64(v, &n) && n >= 0) out->seq = (u64)n;
            } else if (s8_eq(k, s8_lit("expires_unix"))) {
                s8_parse_i64(v, &out->expires_unix);
            }
        } else if (sec == SEC_WIN && s8_eq(k, s8_lit("wire_size"))) {
            i64 n = 0;
            if (s8_parse_i64(v, &n) && n > 0) out->win_wire_size = (u64)n;
        } else if (sec == SEC_LIN && s8_eq(k, s8_lit("wire_size"))) {
            i64 n = 0;
            if (s8_parse_i64(v, &n) && n > 0) out->linux_wire_size = (u64)n;
        }
    }
}

static void scan_published_apps_locked(void) {
    g_srv.view.app_count = 0;
    if (!g_srv.view.root_dir[0]) return;
    OsDir *d = os_dir_open(g_srv.view.root_dir);
    if (!d) return;
    char name[128];
    b32 is_dir = 0;
    while (os_dir_next(d, name, sizeof(name), &is_dir)) {
        if (!is_dir || name[0] == '.') continue;
        if (g_srv.view.app_count >= UPDATER_SERVER_MAX_APPS) break;
        char mp[OS_PATH_MAX];
        if (cstr_fmt(mp, sizeof(mp), "%s/%s/manifest.txt", g_srv.view.root_dir, name) >= OS_PATH_MAX) continue;
        if (!os_file_exists(mp)) continue;
        parse_manifest_summary(name, mp, &g_srv.view.apps[g_srv.view.app_count]);
        g_srv.view.app_count++;
    }
    os_dir_close(d);
}

/* --- Release Publisher (Full .zst + zstd --patch-from Deltas + Ed25519 Signed Manifest) --- */

typedef struct {
    char target[24];
    char rel_url[160];
    char encoding[24];
    u64  raw_size;
    u64  wire_size;
    char raw_sha[65];
    char wire_sha[65];
    b32  valid;
} PubTarget;

typedef struct {
    char target[24];
    char from_ver[32];
    char rel_url[160];
    u64  wire_size;
    char from_sha[65];
    char wire_sha[65];
} PubDelta;

static b32 hash_file_hex(const char *path, char hex_out[65], u64 *size_out) {
    usize len = 0;
    u8 *data = os_file_read_alloc(path, 128u * 1024u * 1024u, &len);
    if (!data || len == 0) {
        os_mem_free(data);
        return 0;
    }
    u8 h[32];
    fc_sha256_bytes(data, len, h);
    os_mem_free(data);
    fc_hex_encode(h, 32, hex_out);
    if (size_out) *size_out = (u64)len;
    return 1;
}

static b32 is_supported_target(const char *target) {
    if (!target) return 0;
    return cstr_eq(target, "win-x64") ||
           cstr_eq(target, "win-arm64") ||
           cstr_eq(target, "linux-x64") ||
           cstr_eq(target, "linux-arm64") ||
           cstr_eq(target, "linux-riscv64") ||
           cstr_eq(target, "freebsd-x64") ||
           cstr_eq(target, "freebsd-arm64");
}

static b32 run_zstd_compress(const char *in_path, const char *out_path, const char *patch_from) {
    static const char *const k_zstd_bins[] = { "zstd", "/usr/local/bin/zstd", "/usr/bin/zstd" };
    char pf_arg[OS_PATH_MAX];
    if (patch_from && patch_from[0]) {
        cstr_fmt(pf_arg, sizeof(pf_arg), "--patch-from=%s", patch_from);
    } else {
        pf_arg[0] = '\0';
    }
    for (usize bi = 0; bi < ArrayCount(k_zstd_bins); ++bi) {
        const char *argv[12];
        i32 n = 0;
        argv[n++] = k_zstd_bins[bi];
        argv[n++] = "-19";
        argv[n++] = "--quiet";
        argv[n++] = "--force";
        if (pf_arg[0]) {
            argv[n++] = "--long=27";
            argv[n++] = pf_arg;
        }
        argv[n++] = in_path;
        argv[n++] = "-o";
        argv[n++] = out_path;
        argv[n++] = NULL;

        u8 *out = NULL;
        usize out_len = 0;
        i32 ec = -1;
        b32 ran = os_exec_capture(NULL, argv, NULL, 60000, 64 * 1024, &out, &out_len, &ec);
        os_mem_free(out);
        if (ran && ec == 0 && os_file_exists(out_path)) return 1;
        /* Retry next candidate only when execvp could not find the binary (exit 127 or spawn failure). */
        if (ran && ec != 127) return 0;
    }
    return 0;
}

static void load_existing_manifest_targets(const char *manifest_path, const char *expected_ver,
                                           u64 *out_prev_seq, PubTarget *other_target,
                                           PubDelta *other_deltas, i32 *other_delta_count, i32 other_delta_cap,
                                           const char *skip_target) {
    *out_prev_seq = 0;
    MemoryZero(other_target, sizeof(*other_target));
    if (other_delta_count) *other_delta_count = 0;
    char buf[16384];
    usize len = 0;
    if (!os_file_read(manifest_path, buf, sizeof(buf) - 1, &len)) return;
    buf[len] = '\0';

    char prev_ver[32];
    prev_ver[0] = '\0';
    b32 in_body = 0;
    i32 sec_kind = 0; /* 0 = header, 1 = other target, 2 = other delta */
    PubDelta cur_delta;
    MemoryZero(&cur_delta, sizeof(cur_delta));
    s8 rem = s8_from_parts((const u8 *)buf, (isize)len);
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        s8 line = s8_trim(ln.ok ? ln.head : rem);
        rem = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
        if (!in_body) {
            if (s8_eq(line, s8_lit("---"))) in_body = 1;
            continue;
        }
        if (line.len == 0 || line.data[0] == '#') continue;
        if (line.data[0] == '[' && line.data[line.len - 1] == ']') {
            if (sec_kind == 2 && other_deltas && other_delta_count && *other_delta_count < other_delta_cap &&
                cur_delta.target[0] && cur_delta.from_ver[0] && cur_delta.rel_url[0] && cur_delta.wire_size > 0) {
                other_deltas[(*other_delta_count)++] = cur_delta;
            }
            MemoryZero(&cur_delta, sizeof(cur_delta));
            s8 name = s8_from_parts(line.data + 1, line.len - 2);
            sec_kind = 0;
            if (s8_starts_with(name, s8_lit("target.")) && cstr_eq(prev_ver, expected_ver)) {
                s8 t = s8_from_parts(name.data + 7, name.len - 7);
                if (!s8_eq(t, s8_from_cstr(skip_target))) {
                    s8_copy_z(t, other_target->target, sizeof(other_target->target));
                    sec_kind = 1;
                }
            } else if (s8_starts_with(name, s8_lit("delta.")) && cstr_eq(prev_ver, expected_ver)) {
                s8 rest = s8_from_parts(name.data + 6, name.len - 6);
                s8_cut_result dt = s8_cut(rest, '.');
                if (dt.ok && dt.head.len > 0 && dt.tail.len > 0 && !s8_eq(dt.head, s8_from_cstr(skip_target))) {
                    s8_copy_z(dt.head, cur_delta.target, sizeof(cur_delta.target));
                    s8_copy_z(dt.tail, cur_delta.from_ver, sizeof(cur_delta.from_ver));
                    sec_kind = 2;
                }
            }
            continue;
        }
        s8_cut_result kv = s8_cut(line, '=');
        if (!kv.ok) continue;
        s8 k = s8_trim(kv.head);
        s8 v = s8_trim(kv.tail);
        if (sec_kind == 0) {
            if (s8_eq(k, s8_lit("seq"))) {
                i64 n = 0;
                if (s8_parse_i64(v, &n) && n >= 0) *out_prev_seq = (u64)n;
            } else if (s8_eq(k, s8_lit("version"))) {
                s8_copy_z(v, prev_ver, sizeof(prev_ver));
            }
        } else if (sec_kind == 1) {
            if (s8_eq(k, s8_lit("url"))) s8_copy_z(v, other_target->rel_url, sizeof(other_target->rel_url));
            else if (s8_eq(k, s8_lit("encoding"))) s8_copy_z(v, other_target->encoding, sizeof(other_target->encoding));
            else if (s8_eq(k, s8_lit("raw_size"))) {
                i64 n = 0;
                if (s8_parse_i64(v, &n) && n > 0) other_target->raw_size = (u64)n;
            } else if (s8_eq(k, s8_lit("wire_size"))) {
                i64 n = 0;
                if (s8_parse_i64(v, &n) && n > 0) other_target->wire_size = (u64)n;
            } else if (s8_eq(k, s8_lit("raw_sha256"))) s8_copy_z(v, other_target->raw_sha, sizeof(other_target->raw_sha));
            else if (s8_eq(k, s8_lit("wire_sha256"))) s8_copy_z(v, other_target->wire_sha, sizeof(other_target->wire_sha));
        } else if (sec_kind == 2) {
            if (s8_eq(k, s8_lit("url"))) s8_copy_z(v, cur_delta.rel_url, sizeof(cur_delta.rel_url));
            else if (s8_eq(k, s8_lit("from_sha256"))) s8_copy_z(v, cur_delta.from_sha, sizeof(cur_delta.from_sha));
            else if (s8_eq(k, s8_lit("wire_sha256"))) s8_copy_z(v, cur_delta.wire_sha, sizeof(cur_delta.wire_sha));
            else if (s8_eq(k, s8_lit("wire_size"))) {
                i64 n = 0;
                if (s8_parse_i64(v, &n) && n > 0) cur_delta.wire_size = (u64)n;
            }
        }
    }
    if (sec_kind == 2 && other_deltas && other_delta_count && *other_delta_count < other_delta_cap &&
        cur_delta.target[0] && cur_delta.from_ver[0] && cur_delta.rel_url[0] && cur_delta.wire_size > 0) {
        other_deltas[(*other_delta_count)++] = cur_delta;
    }
    if (other_target->target[0] && other_target->rel_url[0] && other_target->wire_size > 0) {
        other_target->valid = 1;
    }
}

b32 update_server_publish(const char *root_dir, const char *app_name,
                          const char *version, const char *target,
                          const char *bin_path, const char *notes,
                          const char *key_path, i64 expires_days,
                          char *status_buf, usize status_cap,
                          char *err_buf, usize err_cap) {
    if (status_buf && status_cap > 0) status_buf[0] = '\0';
    if (err_buf && err_cap > 0) err_buf[0] = '\0';

    if (!root_dir || !root_dir[0] || !is_safe_ident(app_name, 40) || !is_safe_ident(version, 28)) {
        const char *m = "Invalid root_dir, app_name, or version";
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "%s", m);
        srv_note_error(m);
        return 0;
    }
    if (!is_supported_target(target)) {
        const char *m = "Target must be win-x64, win-arm64, linux-x64, linux-arm64, linux-riscv64, freebsd-x64, or freebsd-arm64";
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "%s", m);
        srv_note_error(m);
        return 0;
    }
    if (!bin_path || !os_file_readable(bin_path)) {
        char m[192];
        cstr_fmt(m, sizeof(m), "Binary not readable: %s", bin_path ? bin_path : "");
        if (err_buf && err_cap > 0) s8_copy_z(s8_from_cstr(m), err_buf, err_cap);
        srv_note_error(m);
        return 0;
    }

    u8 secret[64];
    u8 pub[32];
    i64 key_id = 1;
    char kerr[192];
    if (!update_server_read_key(key_path, secret, pub, &key_id, kerr, sizeof(kerr))) {
        if (err_buf && err_cap > 0) s8_copy_z(s8_from_cstr(kerr), err_buf, err_cap);
        srv_note_error(kerr);
        return 0;
    }

    char app_dir[OS_PATH_MAX];
    char files_dir[OS_PATH_MAX];
    char arch_dir[OS_PATH_MAX];
    cstr_fmt(app_dir, sizeof(app_dir), "%s/%s", root_dir, app_name);
    cstr_fmt(files_dir, sizeof(files_dir), "%s/files", app_dir);
    cstr_fmt(arch_dir, sizeof(arch_dir), "%s/.archive", app_dir);
    if (!os_dir_ensure(files_dir) || !os_dir_ensure(arch_dir)) {
        MemoryZero(secret, sizeof(secret));
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Failed creating release directories");
        return 0;
    }

    PubTarget cur;
    MemoryZero(&cur, sizeof(cur));
    s8_copy_z(s8_from_cstr(target), cur.target, sizeof(cur.target));
    if (!hash_file_hex(bin_path, cur.raw_sha, &cur.raw_size)) {
        MemoryZero(secret, sizeof(secret));
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Failed reading/hashing binary");
        return 0;
    }

    const char *ext = cstr_starts_with(target, "win-") ? ".exe" : "";
    char wire_file[OS_PATH_MAX];
    /* Flat relative URLs work identically on self-hosted servers AND GitHub Releases downloads. */
    cstr_fmt(cur.rel_url, sizeof(cur.rel_url), "%s-%s-%s%s.zst", app_name, target, version, ext);
    cstr_fmt(wire_file, sizeof(wire_file), "%s/%s", app_dir, cur.rel_url);

    if (run_zstd_compress(bin_path, wire_file, NULL)) {
        s8_copy_z(s8_lit("zstd"), cur.encoding, sizeof(cur.encoding));
    } else {
        /* Fallback to raw if zstd CLI is absent. */
        cstr_fmt(cur.rel_url, sizeof(cur.rel_url), "%s-%s-%s%s", app_name, target, version, ext);
        cstr_fmt(wire_file, sizeof(wire_file), "%s/%s", app_dir, cur.rel_url);
        usize blen = 0;
        u8 *bdata = os_file_read_alloc(bin_path, 128u * 1024u * 1024u, &blen);
        b32 w_ok = bdata && os_file_write_atomic(wire_file, bdata, blen);
        os_mem_free(bdata);
        if (!w_ok) {
            MemoryZero(secret, sizeof(secret));
            if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Failed writing release binary");
            return 0;
        }
        s8_copy_z(s8_lit("raw"), cur.encoding, sizeof(cur.encoding));
    }
    if (!hash_file_hex(wire_file, cur.wire_sha, &cur.wire_size)) {
        MemoryZero(secret, sizeof(secret));
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Failed hashing compressed artifact");
        return 0;
    }
    cur.valid = 1;

    /* Generate zstd --patch-from deltas from the newest SRV_MAX_DELTAS archived versions. */
    typedef struct {
        char ename[128];
        char old_ver[32];
        i64  mtime_sec;
        i64  mtime_nsec;
    } ArchCand;
    ArchCand cands[SRV_MAX_ARCH_CANDS];
    i32 cand_count = 0;

    PubDelta deltas[SRV_MAX_DELTAS];
    i32 delta_count = 0;
    char prefix[64];
    cstr_fmt(prefix, sizeof(prefix), "%s-", target);
    usize prefix_len = cstr_len(prefix);
    OsDir *ad = os_dir_open(arch_dir);
    if (ad) {
        char ename[128];
        b32 is_d = 0;
        while (os_dir_next(ad, ename, sizeof(ename), &is_d) && cand_count < SRV_MAX_ARCH_CANDS) {
            if (is_d || !cstr_starts_with(ename, prefix)) continue;
            usize elen = cstr_len(ename);
            if (elen <= prefix_len + 4 || !cstr_eq(ename + elen - 4, ".bin")) continue;
            char old_ver[32];
            usize vlen = elen - prefix_len - 4;
            if (vlen == 0 || vlen >= sizeof(old_ver)) continue;
            MemoryCopy(old_ver, ename + prefix_len, vlen);
            old_ver[vlen] = '\0';
            if (cstr_eq(old_ver, version)) continue;

            char old_bin[OS_PATH_MAX];
            cstr_fmt(old_bin, sizeof(old_bin), "%s/%s", arch_dir, ename);
            OsStat ast;
            MemoryZero(&ast, sizeof(ast));
            os_stat(old_bin, &ast);

            ArchCand *c = &cands[cand_count++];
            s8_copy_z(s8_from_cstr(ename), c->ename, sizeof(c->ename));
            s8_copy_z(s8_from_cstr(old_ver), c->old_ver, sizeof(c->old_ver));
            c->mtime_sec = ast.exists ? ast.mtime_sec : 0;
            c->mtime_nsec = ast.exists ? ast.mtime_nsec : 0;
        }
        os_dir_close(ad);
    }

    /* Insertion sort candidates by mtime descending (newest first, no recursion). */
    for (i32 i = 1; i < cand_count; ++i) {
        ArchCand key = cands[i];
        i32 j = i - 1;
        while (j >= 0 &&
               (cands[j].mtime_sec < key.mtime_sec ||
                (cands[j].mtime_sec == key.mtime_sec && cands[j].mtime_nsec < key.mtime_nsec))) {
            cands[j + 1] = cands[j];
            j--;
        }
        cands[j + 1] = key;
    }

    for (i32 ci = 0; ci < cand_count && delta_count < SRV_MAX_DELTAS; ++ci) {
        char old_bin[OS_PATH_MAX];
        cstr_fmt(old_bin, sizeof(old_bin), "%s/%s", arch_dir, cands[ci].ename);
        PubDelta pd;
        MemoryZero(&pd, sizeof(pd));
        s8_copy_z(s8_from_cstr(target), pd.target, sizeof(pd.target));
        s8_copy_z(s8_from_cstr(cands[ci].old_ver), pd.from_ver, sizeof(pd.from_ver));
        cstr_fmt(pd.rel_url, sizeof(pd.rel_url), "%s-%s-%s-to-%s.zpatch",
                 app_name, target, cands[ci].old_ver, version);
        char patch_path[OS_PATH_MAX];
        cstr_fmt(patch_path, sizeof(patch_path), "%s/%s", app_dir, pd.rel_url);

        u64 old_sz = 0;
        if (hash_file_hex(old_bin, pd.from_sha, &old_sz) &&
            run_zstd_compress(bin_path, patch_path, old_bin) &&
            hash_file_hex(patch_path, pd.wire_sha, &pd.wire_size) &&
            pd.wire_size < cur.wire_size) {
            deltas[delta_count++] = pd;
        } else {
            os_file_remove(patch_path);
        }
    }

    /* Archive this raw binary for future --patch-from deltas. */
    char cur_arch[OS_PATH_MAX];
    cstr_fmt(cur_arch, sizeof(cur_arch), "%s/%s-%s.bin", arch_dir, target, version);
    {
        usize blen = 0;
        u8 *bdata = os_file_read_alloc(bin_path, 128u * 1024u * 1024u, &blen);
        if (bdata) {
            os_file_write_atomic(cur_arch, bdata, blen);
            os_mem_free(bdata);
        }
    }

    /* Build manifest body (preserving other platform target & deltas if publishing same version). */
    char manifest_path[OS_PATH_MAX];
    cstr_fmt(manifest_path, sizeof(manifest_path), "%s/manifest.txt", app_dir);
    u64 prev_seq = 0;
    PubTarget other;
    PubDelta other_deltas[SRV_MAX_DELTAS];
    i32 other_delta_count = 0;
    load_existing_manifest_targets(manifest_path, version, &prev_seq, &other,
                                   other_deltas, &other_delta_count, SRV_MAX_DELTAS, target);
    u64 next_seq = prev_seq + 1;
    i64 now = os_wall_unix_sec();
    i64 exp_days = expires_days > 0 ? expires_days : SRV_DEFAULT_EXP_D;
    i64 expires_unix = now + exp_days * 86400;

    OutBuf body;
    out_init(&body, 2048);
    out_fmt(&body, "app=%s\nversion=%s\nseq=%llu\nissued_unix=%lld\nexpires_unix=%lld\n",
            app_name, version, next_seq, now, expires_unix);
    if (notes && notes[0]) {
        out_fmt(&body, "notes=%s\n", notes);
    }
    out_fmt(&body,
            "\n[target.%s]\nurl=%s\nencoding=%s\nraw_size=%llu\nraw_sha256=%s\nwire_size=%llu\nwire_sha256=%s\n",
            cur.target, cur.rel_url, cur.encoding, cur.raw_size, cur.raw_sha, cur.wire_size, cur.wire_sha);
    if (other.valid) {
        out_fmt(&body,
                "\n[target.%s]\nurl=%s\nencoding=%s\nraw_size=%llu\nraw_sha256=%s\nwire_size=%llu\nwire_sha256=%s\n",
                other.target, other.rel_url, other.encoding, other.raw_size, other.raw_sha, other.wire_size, other.wire_sha);
    }
    for (i32 i = 0; i < delta_count; ++i) {
        out_fmt(&body,
                "\n[delta.%s.%s]\nurl=%s\nencoding=zstd-patch\nfrom_sha256=%s\nwire_size=%llu\nwire_sha256=%s\n",
                deltas[i].target, deltas[i].from_ver, deltas[i].rel_url,
                deltas[i].from_sha, deltas[i].wire_size, deltas[i].wire_sha);
    }
    for (i32 i = 0; i < other_delta_count; ++i) {
        out_fmt(&body,
                "\n[delta.%s.%s]\nurl=%s\nencoding=zstd-patch\nfrom_sha256=%s\nwire_size=%llu\nwire_sha256=%s\n",
                other_deltas[i].target, other_deltas[i].from_ver, other_deltas[i].rel_url,
                other_deltas[i].from_sha, other_deltas[i].wire_size, other_deltas[i].wire_sha);
    }

    u8 *signed_buf = NULL;
    usize signed_len = 0;
    b32 sign_ok = 0;
    if (!body.oom && body.data) {
        sign_ok = update_server_sign_body((const u8 *)body.data, body.len, secret, key_id,
                                          &signed_buf, &signed_len);
    }
    MemoryZero(secret, sizeof(secret));
    out_free(&body);
    if (!sign_ok) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Signing failed");
        return 0;
    }
    b32 wrote = os_file_write_atomic(manifest_path, signed_buf, signed_len);
    /* Also write `<app>-manifest.txt` so uploading this folder flat to GitHub Releases works for multi-app repos. */
    char gh_manifest_path[OS_PATH_MAX];
    cstr_fmt(gh_manifest_path, sizeof(gh_manifest_path), "%s/%s-manifest.txt", app_dir, app_name);
    if (wrote) os_file_write_atomic(gh_manifest_path, signed_buf, signed_len);
    os_mem_free(signed_buf);
    if (!wrote) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Failed writing %s", manifest_path);
        return 0;
    }

    if (status_buf && status_cap > 0) {
        cstr_fmt(status_buf, status_cap,
                 "Published %s v%s (%s, seq=%llu, %llu B wire, %d delta%s)",
                 app_name, version, target, next_seq, cur.wire_size,
                 delta_count, delta_count == 1 ? "" : "s");
    }
    if (g_srv.initialized && g_srv.mu) {
        os_mutex_lock(g_srv.mu);
        scan_published_apps_locked();
        reload_users_locked();
        if (status_buf) s8_copy_z(s8_from_cstr(status_buf), g_srv.view.last_status, sizeof(g_srv.view.last_status));
        g_srv.view.last_error[0] = '\0';
        srv_bump_rev_locked();
        os_mutex_unlock(g_srv.mu);
    }
    return 1;
}

/* --- Per-User Revocable Keys & Telemetry (<root>/.users.tsv + <root>/.server.conf) --- */

static b32 srv_parse_semver(const char *s, i32 out[3]) {
    out[0] = 0;
    out[1] = 0;
    out[2] = 0;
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
            if (*p != '.') return (i == 1 && (*p == '\0' || *p == '-' || *p == '+'));
            p++;
        }
    }
    return 1;
}

static i32 srv_semver_cmp(const char *a, const char *b) {
    i32 va[3], vb[3];
    if (!srv_parse_semver(a, va) || !srv_parse_semver(b, vb)) return -1;
    for (i32 i = 0; i < 3; ++i) {
        if (va[i] < vb[i]) return -1;
        if (va[i] > vb[i]) return 1;
    }
    return 0;
}

static void srv_sanitize_field(const char *in, char *out, usize cap) {
    if (!out || cap == 0) return;
    usize w = 0;
    if (in) {
        for (usize i = 0; in[i] && w + 1 < cap; ++i) {
            char c = in[i];
            if (c == '\t' || c == '\r' || c == '\n') c = ' ';
            out[w++] = c;
        }
    }
    out[w] = '\0';
}

static void srv_recompute_user_up_to_date(UpdateServerUserInfo *u,
                                          const UpdateServerAppInfo *apps, u32 app_count) {
    u->up_to_date = 0;
    if (!u->last_app[0] || !u->last_version[0]) return;
    for (u32 i = 0; i < app_count; ++i) {
        if (cstr_eq(apps[i].app_name, u->last_app)) {
            u->up_to_date = (srv_semver_cmp(u->last_version, apps[i].version) >= 0) ? 1 : 0;
            return;
        }
    }
}

static b32 load_users_file_ex(const char *root_dir, UpdateServerUserInfo *out_users,
                              u32 max_users, u32 *out_count, b32 *out_truncated,
                              b32 *out_read_error) {
    if (out_count) *out_count = 0;
    if (out_truncated) *out_truncated = 0;
    if (out_read_error) *out_read_error = 0;
    if (!root_dir || !root_dir[0] || !out_users || max_users == 0) return 0;
    char path[OS_PATH_MAX];
    if (cstr_fmt(path, sizeof(path), "%s/.users.tsv", root_dir) >= OS_PATH_MAX) {
        if (out_read_error) *out_read_error = 1;
        return 0;
    }
    if (!os_file_exists(path)) return 0;
    usize len = 0;
    u8 *buf = os_file_read_alloc(path, 4u * 1024u * 1024u, &len);
    if (!buf) {
        os_stderr_fmt("update_server: failed reading %s (file too large or unreadable)\n", path);
        if (out_read_error) *out_read_error = 1;
        return 0;
    }

    u32 count = 0;
    b32 truncated = 0;
    s8 rem = s8_from_parts(buf, (isize)len);
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        s8 line = s8_trim(ln.ok ? ln.head : rem);
        rem = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
        if (line.len == 0 || line.data[0] == '#') continue;

        s8 cols[11];
        i32 ncol = 0;
        s8 r = line;
        while (ncol < 11) {
            s8_cut_result c = s8_cut(r, '\t');
            if (c.ok) {
                cols[ncol++] = c.head;
                r = c.tail;
            } else {
                cols[ncol++] = r;
                break;
            }
        }
        if (ncol < 4) continue;
        UpdateServerUserInfo u;
        MemoryZero(&u, sizeof(u));
        i64 v = 0;
        if (s8_parse_i64(cols[0], &v) && v >= 0) u.id = (u32)v;
        s8_copy_z(cols[1], u.name, sizeof(u.name));
        s8_copy_z(cols[2], u.token, sizeof(u.token));
        if (s8_parse_i64(cols[3], &v)) u.revoked = v ? 1 : 0;
        if (ncol > 4 && s8_parse_i64(cols[4], &v)) u.last_seen_unix = v;
        if (ncol > 5) s8_copy_z(cols[5], u.last_app, sizeof(u.last_app));
        if (ncol > 6) s8_copy_z(cols[6], u.last_version, sizeof(u.last_version));
        if (ncol > 7 && s8_parse_i64(cols[7], &v) && v >= 0) u.bytes_transferred = (u64)v;
        if (ncol > 8 && s8_parse_i64(cols[8], &v) && v >= 0) u.check_count = (u32)v;
        if (ncol > 9 && s8_parse_i64(cols[9], &v) && v >= 0) u.download_count = (u32)v;
        if (ncol > 10) s8_copy_z(cols[10], u.last_ip, sizeof(u.last_ip));
        if (u.name[0] && u.token[0]) {
            if (count >= max_users) {
                truncated = 1;
                break;
            }
            out_users[count++] = u;
        }
    }
    os_mem_free(buf);
    if (out_count) *out_count = count;
    if (out_truncated) *out_truncated = truncated;
    return 1;
}

b32 update_server_load_users_file(const char *root_dir, UpdateServerUserInfo *out_users,
                                  u32 max_users, u32 *out_count) {
    return load_users_file_ex(root_dir, out_users, max_users, out_count, NULL, NULL);
}

static b32 save_users_file(const char *root_dir, const UpdateServerUserInfo *users, u32 count) {
    if (!root_dir || !root_dir[0]) return 0;
    os_dir_ensure(root_dir);
    char path[OS_PATH_MAX];
    if (cstr_fmt(path, sizeof(path), "%s/.users.tsv", root_dir) >= OS_PATH_MAX) return 0;
    OutBuf o;
    out_init(&o, 2048);
    out_cstr(&o, "# id\tname\ttoken\trevoked\tlast_seen\tlast_app\tlast_version\tbytes\tchecks\tdownloads\tlast_ip\n");
    for (u32 i = 0; i < count; ++i) {
        const UpdateServerUserInfo *u = &users[i];
        out_fmt(&o, "%u\t%s\t%s\t%d\t%lld\t%s\t%s\t%llu\t%u\t%u\t%s\n",
                u->id, u->name, u->token, u->revoked ? 1 : 0, u->last_seen_unix,
                u->last_app, u->last_version, u->bytes_transferred,
                u->check_count, u->download_count, u->last_ip);
    }
    if (!o.data || o.oom || o.len == 0) {
        out_free(&o);
        return 0;
    }
    b32 ok = os_file_write_atomic(path, o.data, o.len);
    out_free(&o);
    return ok;
}

static void load_server_conf_locked(void) {
    if (!g_srv.view.root_dir[0]) return;
    char path[OS_PATH_MAX];
    if (cstr_fmt(path, sizeof(path), "%s/.server.conf", g_srv.view.root_dir) >= OS_PATH_MAX) return;
    char buf[512];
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
        if (s8_eq(s8_trim(kv.head), s8_lit("require_token"))) {
            i64 v = 0;
            if (s8_parse_i64(s8_trim(kv.tail), &v)) g_srv.view.require_token = v ? 1 : 0;
        } else if (s8_eq(s8_trim(kv.head), s8_lit("port"))) {
            i64 v = 0;
            if (s8_parse_i64(s8_trim(kv.tail), &v) && v > 0 && v <= 65535) g_srv.view.port = (u16)v;
        }
    }
}

static void save_server_conf_locked(void) {
    if (!g_srv.view.root_dir[0]) return;
    os_dir_ensure(g_srv.view.root_dir);
    char path[OS_PATH_MAX];
    if (cstr_fmt(path, sizeof(path), "%s/.server.conf", g_srv.view.root_dir) >= OS_PATH_MAX) return;
    char buf[128];
    i32 n = cstr_fmt(buf, sizeof(buf), "port=%u\nrequire_token=%d\n",
                     (u32)g_srv.view.port, g_srv.view.require_token ? 1 : 0);
    if (n > 0 && (usize)n < sizeof(buf)) {
        if (!os_file_write_atomic(path, buf, (usize)n)) {
            os_stderr_fmt("update_server: failed writing %s\n", path);
            srv_note_error_locked("Failed writing .server.conf");
        }
    }
}

static void sync_users_to_view_locked(void) {
    u32 vis = g_srv.user_count < UPDATER_SERVER_MAX_USERS ? g_srv.user_count : UPDATER_SERVER_MAX_USERS;
    g_srv.view.user_count = vis;
    for (u32 i = 0; i < vis; ++i) {
        g_srv.view.users[i] = g_srv.users[i];
    }
}

static void reload_users_locked(void) {
    g_srv.user_count = 0;
    g_srv.users_truncated = 0;
    g_srv.view.user_count = 0;
    if (!g_srv.view.root_dir[0]) return;
    b32 read_err = 0;
    load_users_file_ex(g_srv.view.root_dir, g_srv.users,
                       SRV_MAX_BACKEND_USERS, &g_srv.user_count, &g_srv.users_truncated, &read_err);
    if (read_err) {
        g_srv.users_truncated = 1;
        srv_note_error_locked("Failed reading .users.tsv (file too large or unreadable)");
    }
    for (u32 i = 0; i < g_srv.user_count; ++i) {
        srv_recompute_user_up_to_date(&g_srv.users[i], g_srv.view.apps, g_srv.view.app_count);
    }
    sync_users_to_view_locked();
}

static void srv_user_err(b32 locked, const char *msg, char *err_buf, usize err_cap) {
    if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "%s", msg);
    if (locked) srv_note_error_locked(msg);
    else srv_note_error(msg);
}

b32 update_server_user_add(const char *root_dir, const char *name,
                           char token_out[40], char *err_buf, usize err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    if (token_out) token_out[0] = '\0';
    if (!root_dir || !root_dir[0]) {
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Empty releases root_dir");
        return 0;
    }
    char clean_name[48];
    srv_sanitize_field(name, clean_name, sizeof(clean_name));
    s8 trimmed = s8_trim(s8_from_cstr(clean_name));
    s8_copy_z(trimmed, clean_name, sizeof(clean_name));
    if (!clean_name[0]) {
        srv_user_err(0, "User name cannot be empty", err_buf, err_cap);
        return 0;
    }

    UpdateServerUserInfo *list = (UpdateServerUserInfo *)os_mem_calloc(SRV_MAX_BACKEND_USERS, sizeof(*list));
    if (!list) {
        srv_user_err(0, "Out of memory", err_buf, err_cap);
        return 0;
    }

    b32 locked = (g_srv.initialized && g_srv.mu) ? 1 : 0;
    if (locked) os_mutex_lock(g_srv.mu);

    b32 ok = 0;
    u32 count = 0;
    b32 truncated = 0;
    b32 read_err = 0;
    load_users_file_ex(root_dir, list, SRV_MAX_BACKEND_USERS, &count, &truncated, &read_err);
    if (read_err) {
        srv_user_err(locked, "Failed reading .users.tsv; refusing to overwrite", err_buf, err_cap);
        goto done;
    }
    if (truncated) {
        srv_user_err(locked, "User database exceeds 256 entries; refusing to overwrite", err_buf, err_cap);
        goto done;
    }
    if (count >= SRV_MAX_BACKEND_USERS) {
        srv_user_err(locked, "Maximum user limit reached", err_buf, err_cap);
        goto done;
    }
    u32 max_id = 0;
    for (u32 i = 0; i < count; ++i) {
        if (list[i].id > max_id) max_id = list[i].id;
        if (cstr_eq_nocase(list[i].name, clean_name)) {
            srv_user_err(locked, "A user with that name already exists", err_buf, err_cap);
            goto done;
        }
    }

    u8 raw_tok[16];
    if (!os_random_bytes(raw_tok, sizeof(raw_tok))) {
        srv_user_err(locked, "Failed generating random token", err_buf, err_cap);
        goto done;
    }
    UpdateServerUserInfo nu;
    MemoryZero(&nu, sizeof(nu));
    nu.id = max_id + 1;
    s8_copy_z(s8_from_cstr(clean_name), nu.name, sizeof(nu.name));
    fc_hex_encode(raw_tok, sizeof(raw_tok), nu.token);
    MemoryZero(raw_tok, sizeof(raw_tok));
    list[count++] = nu;

    if (!save_users_file(root_dir, list, count)) {
        srv_user_err(locked, "Failed writing .users.tsv", err_buf, err_cap);
        goto done;
    }
    if (token_out) s8_copy_z(s8_from_cstr(nu.token), token_out, 40);

    if (locked) {
        reload_users_locked();
        cstr_fmt(g_srv.view.last_status, sizeof(g_srv.view.last_status),
                 "Added user '%s' (key %.10s...)", nu.name, nu.token);
        g_srv.view.last_error[0] = '\0';
        srv_bump_rev_locked();
    }
    ok = 1;

done:
    if (locked) os_mutex_unlock(g_srv.mu);
    os_mem_free(list);
    return ok;
}

b32 update_server_user_set_revoked(const char *root_dir, const char *name_or_token,
                                   b32 revoked, char *err_buf, usize err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    if (!root_dir || !name_or_token || !name_or_token[0]) return 0;

    UpdateServerUserInfo *list = (UpdateServerUserInfo *)os_mem_calloc(SRV_MAX_BACKEND_USERS, sizeof(*list));
    if (!list) {
        srv_user_err(0, "Out of memory", err_buf, err_cap);
        return 0;
    }

    b32 locked = (g_srv.initialized && g_srv.mu) ? 1 : 0;
    if (locked) os_mutex_lock(g_srv.mu);

    b32 ok = 0;
    u32 count = 0;
    b32 truncated = 0;
    b32 read_err = 0;
    load_users_file_ex(root_dir, list, SRV_MAX_BACKEND_USERS, &count, &truncated, &read_err);
    if (read_err) {
        srv_user_err(locked, "Failed reading .users.tsv; refusing to overwrite", err_buf, err_cap);
        goto done;
    }
    if (truncated) {
        srv_user_err(locked, "User database exceeds 256 entries; refusing to overwrite", err_buf, err_cap);
        goto done;
    }
    i32 hit = -1;
    for (u32 i = 0; i < count; ++i) {
        if (cstr_eq_nocase(list[i].name, name_or_token) || cstr_eq(list[i].token, name_or_token)) {
            hit = (i32)i;
            break;
        }
    }
    if (hit < 0) {
        srv_user_err(locked, "User not found", err_buf, err_cap);
        goto done;
    }
    list[hit].revoked = revoked ? 1 : 0;
    if (!save_users_file(root_dir, list, count)) {
        srv_user_err(locked, "Failed writing .users.tsv", err_buf, err_cap);
        goto done;
    }
    if (locked) {
        reload_users_locked();
        cstr_fmt(g_srv.view.last_status, sizeof(g_srv.view.last_status),
                 "%s user '%s'", revoked ? "Revoked" : "Restored", list[hit].name);
        g_srv.view.last_error[0] = '\0';
        srv_bump_rev_locked();
    }
    ok = 1;

done:
    if (locked) os_mutex_unlock(g_srv.mu);
    os_mem_free(list);
    return ok;
}

b32 update_server_user_rename(const char *root_dir, const char *old_name,
                              const char *new_name, char *err_buf, usize err_cap) {
    if (err_buf && err_cap > 0) err_buf[0] = '\0';
    if (!root_dir || !old_name || !new_name) return 0;
    char clean_new[48];
    srv_sanitize_field(new_name, clean_new, sizeof(clean_new));
    s8_copy_z(s8_trim(s8_from_cstr(clean_new)), clean_new, sizeof(clean_new));
    if (!clean_new[0]) return 0;

    UpdateServerUserInfo *list = (UpdateServerUserInfo *)os_mem_calloc(SRV_MAX_BACKEND_USERS, sizeof(*list));
    if (!list) {
        srv_user_err(0, "Out of memory", err_buf, err_cap);
        return 0;
    }

    b32 locked = (g_srv.initialized && g_srv.mu) ? 1 : 0;
    if (locked) os_mutex_lock(g_srv.mu);

    b32 ok = 0;
    u32 count = 0;
    b32 truncated = 0;
    b32 read_err = 0;
    load_users_file_ex(root_dir, list, SRV_MAX_BACKEND_USERS, &count, &truncated, &read_err);
    if (read_err) {
        srv_user_err(locked, "Failed reading .users.tsv; refusing to overwrite", err_buf, err_cap);
        goto done;
    }
    if (truncated) {
        srv_user_err(locked, "User database exceeds 256 entries; refusing to overwrite", err_buf, err_cap);
        goto done;
    }
    i32 hit = -1;
    for (u32 i = 0; i < count; ++i) {
        if (cstr_eq_nocase(list[i].name, old_name) || cstr_eq(list[i].token, old_name)) {
            hit = (i32)i;
            break;
        }
    }
    if (hit < 0) {
        srv_user_err(locked, "User not found", err_buf, err_cap);
        goto done;
    }
    s8_copy_z(s8_from_cstr(clean_new), list[hit].name, sizeof(list[hit].name));
    if (!save_users_file(root_dir, list, count)) {
        srv_user_err(locked, "Failed writing .users.tsv", err_buf, err_cap);
        goto done;
    }
    if (locked) {
        reload_users_locked();
        cstr_fmt(g_srv.view.last_status, sizeof(g_srv.view.last_status),
                 "Renamed user to '%s'", clean_new);
        g_srv.view.last_error[0] = '\0';
        srv_bump_rev_locked();
    }
    ok = 1;

done:
    if (locked) os_mutex_unlock(g_srv.mu);
    os_mem_free(list);
    return ok;
}

void update_server_set_require_token(b32 require_token) {
    if (!g_srv.initialized || !g_srv.mu) return;
    os_mutex_lock(g_srv.mu);
    g_srv.view.require_token = require_token ? 1 : 0;
    save_server_conf_locked();
    srv_bump_rev_locked();
    os_mutex_unlock(g_srv.mu);
}

/* --- HTTP/1.1 Static Server Worker --- */

static void parse_http_header_value(const char *req_text, const char *hdr_name,
                                    char *out, usize out_cap) {
    if (!out || out_cap == 0) return;
    out[0] = '\0';
    s8 rem = s8_from_cstr(req_text);
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        s8 line = s8_trim(ln.ok ? ln.head : rem);
        rem = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
        if (line.len == 0) break;
        s8_cut_result kv = s8_cut(line, ':');
        if (!kv.ok) continue;
        char kbuf[48];
        s8_copy_z(s8_trim(kv.head), kbuf, sizeof(kbuf));
        if (cstr_eq_nocase(kbuf, hdr_name)) {
            s8_copy_z(s8_trim(kv.tail), out, out_cap);
            return;
        }
    }
}

static void srv_log_request(const char *peer_ip, const char *user_name,
                            const char *method, const char *path,
                            i32 status, u64 bytes_sent) {
    if (!g_srv.initialized || !g_srv.mu) return;
    os_mutex_lock(g_srv.mu);
    g_srv.view.total_requests++;
    g_srv.view.total_bytes_sent += bytes_sent;
    if (g_srv.view.log_count < UPDATER_SERVER_MAX_LOGS) {
        g_srv.view.log_count++;
    } else {
        for (u32 i = 1; i < UPDATER_SERVER_MAX_LOGS; ++i) {
            g_srv.view.logs[i - 1] = g_srv.view.logs[i];
        }
    }
    UpdateServerLogEntry *e = &g_srv.view.logs[g_srv.view.log_count - 1];
    MemoryZero(e, sizeof(*e));
    e->seq = g_srv.view.total_requests;
    e->status = status;
    e->bytes_sent = bytes_sent;
    s8_copy_z(s8_from_cstr(peer_ip ? peer_ip : "?"), e->peer_ip, sizeof(e->peer_ip));
    s8_copy_z(s8_from_cstr(user_name ? user_name : ""), e->user_name, sizeof(e->user_name));
    s8_copy_z(s8_from_cstr(method ? method : "?"), e->method, sizeof(e->method));
    s8_copy_z(s8_from_cstr(path ? path : "/"), e->path, sizeof(e->path));
    srv_bump_rev_locked();
    os_mutex_unlock(g_srv.mu);
}

static void send_http_simple(OsTcpConn *c, i32 code, const char *reason,
                             const char *ctype, const char *body, b32 head_only) {
    usize blen = body ? cstr_len(body) : 0;
    char hdr[512];
    i32 hlen = cstr_fmt(hdr, sizeof(hdr),
                        "HTTP/1.1 %d %s\r\n"
                        "Content-Type: %s\r\n"
                        "Content-Length: %llu\r\n"
                        "X-Content-Type-Options: nosniff\r\n"
                        "Connection: close\r\n\r\n",
                        code, reason, ctype, (u64)blen);
    if (hlen > 0) os_tcp_write_all(c, hdr, (usize)hlen, 3000);
    if (!head_only && blen > 0) os_tcp_write_all(c, body, blen, 3000);
}

/* Validates URL path strictly as `/<app>/manifest.txt`, `/<app>/<app>-manifest.txt`,
 * `/<app>/<safe>.zst|.zpatch` (flat GitHub-compatible), or `/<app>/files/<safe>`. */
static b32 map_safe_url_to_file(const char *root_dir, const char *url_path,
                                char out_path[OS_PATH_MAX], const char **out_ctype,
                                b32 *out_is_manifest) {
    if (out_is_manifest) *out_is_manifest = 0;
    if (!url_path || url_path[0] != '/') return 0;
    const char *p = url_path + 1;
    const char *sl1 = cstr_find_char(p, '/');
    if (!sl1) return 0;
    usize app_len = (usize)(sl1 - p);
    if (app_len == 0 || app_len >= 48) return 0;
    char app[48];
    MemoryCopy(app, p, app_len);
    app[app_len] = '\0';
    if (!is_safe_ident(app, 44)) return 0;

    const char *rest = sl1 + 1;
    char app_manifest[64];
    cstr_fmt(app_manifest, sizeof(app_manifest), "%s-manifest.txt", app);
    if (cstr_eq(rest, "manifest.txt") || cstr_eq(rest, app_manifest)) {
        *out_ctype = "text/plain; charset=utf-8";
        if (out_is_manifest) *out_is_manifest = 1;
        return cstr_fmt(out_path, OS_PATH_MAX, "%s/%s/%s", root_dir, app, rest) < OS_PATH_MAX;
    }
    if (cstr_starts_with(rest, "files/")) {
        const char *fname = rest + 6;
        if (!is_safe_ident(fname, 128)) return 0;
        *out_ctype = "application/octet-stream";
        return cstr_fmt(out_path, OS_PATH_MAX, "%s/%s/files/%s", root_dir, app, fname) < OS_PATH_MAX;
    }
    if (is_safe_ident(rest, 128)) {
        usize rlen = cstr_len(rest);
        if ((rlen > 4 && cstr_eq(rest + rlen - 4, ".zst")) ||
            (rlen > 7 && cstr_eq(rest + rlen - 7, ".zpatch"))) {
            *out_ctype = "application/octet-stream";
            return cstr_fmt(out_path, OS_PATH_MAX, "%s/%s/%s", root_dir, app, rest) < OS_PATH_MAX;
        }
    }
    return 0;
}

static b32 parse_range_header(const char *req_text, u64 file_size,
                              b32 *has_range, u64 *start_out, u64 *end_out) {
    *has_range = 0;
    *start_out = 0;
    *end_out = file_size > 0 ? file_size - 1 : 0;

    s8 rem = s8_from_cstr(req_text);
    while (rem.len > 0) {
        s8_cut_result ln = s8_cut(rem, '\n');
        s8 line = s8_trim(ln.ok ? ln.head : rem);
        rem = ln.ok ? ln.tail : s8_from_parts(NULL, 0);
        if (line.len == 0) break;
        s8_cut_result kv = s8_cut(line, ':');
        if (!kv.ok) continue;
        char kbuf[32];
        s8_copy_z(s8_trim(kv.head), kbuf, sizeof(kbuf));
        if (!cstr_eq_nocase(kbuf, "Range")) continue;
        s8 v = s8_trim(kv.tail);
        if (!s8_starts_with(v, s8_lit("bytes="))) return 0;
        s8 spec = s8_from_parts(v.data + 6, v.len - 6);
        s8_cut_result dash = s8_cut(spec, '-');
        if (!dash.ok) return 0;
        *has_range = 1;
        if (file_size == 0) return 0;
        if (dash.head.len == 0) {
            i64 suffix = 0;
            if (!s8_parse_i64(dash.tail, &suffix) || suffix <= 0) return 0;
            u64 s = (u64)suffix >= file_size ? 0 : file_size - (u64)suffix;
            *start_out = s;
            *end_out = file_size - 1;
            return 1;
        }
        i64 st = 0;
        if (!s8_parse_i64(dash.head, &st) || st < 0 || (u64)st >= file_size) return 0;
        *start_out = (u64)st;
        if (dash.tail.len == 0) {
            *end_out = file_size - 1;
        } else {
            i64 en = 0;
            if (!s8_parse_i64(dash.tail, &en) || en < st) return 0;
            *end_out = (u64)en >= file_size ? file_size - 1 : (u64)en;
        }
        return 1;
    }
    return 1;
}

static b32 buf_has_hdr_end(const char *buf, usize len) {
    for (usize i = 0; i + 1 < len; ++i) {
        if (buf[i] == '\n' && buf[i + 1] == '\n') return 1;
        if (i + 3 < len && buf[i] == '\r' && buf[i + 1] == '\n' &&
            buf[i + 2] == '\r' && buf[i + 3] == '\n') return 1;
    }
    return 0;
}

static b32 const_time_cstr_eq(const char *a, const char *b) {
    if (!a || !b) return 0;
    usize la = (usize)cstr_len(a);
    usize lb = (usize)cstr_len(b);
    usize n = la > lb ? la : lb;
    u8 diff = (u8)((la != lb) ? 1u : 0u);
    for (usize i = 0; i < n; ++i) {
        u8 ca = i < la ? (u8)a[i] : 0u;
        u8 cb = i < lb ? (u8)b[i] : 0u;
        diff |= (u8)(ca ^ cb);
    }
    return diff == 0 ? 1 : 0;
}

static void handle_http_conn(OsTcpConn *c, const char *peer_ip, const char *root_dir) {
    char req_buf[SRV_REQ_BUF_MAX];
    usize got = 0;
    i64 deadline_ms = os_now_ms() + SRV_HDR_TIMEOUT_MS;
    i32 fast_zeros = 0;
    b32 bad_prefix = 0;
    for (u32 iter = 0; iter < SRV_REQ_BUF_MAX && got < sizeof(req_buf) - 1; ++iter) {
        if (__atomic_load_n(&g_srv.stop_flag, __ATOMIC_ACQUIRE)) return;
        i64 rem_ms = deadline_ms - os_now_ms();
        if (rem_ms <= 0) break;
        i32 wait_ms = (i32)(rem_ms > 500 ? 500 : rem_ms);
        i64 t0 = os_now_ms();
        isize r = os_tcp_read(c, req_buf + got, sizeof(req_buf) - 1 - got, wait_ms);
        if (r < 0) break;
        if (r == 0) {
            /* Immediate 0 return indicates peer EOF rather than poll timeout. */
            if (os_now_ms() - t0 < (wait_ms / 2)) {
                fast_zeros++;
                if (fast_zeros >= 2) break;
            }
            continue;
        }
        fast_zeros = 0;
        got += (usize)r;
        req_buf[got] = '\0';
        if ((u8)req_buf[0] < 0x20u || (u8)req_buf[0] >= 0x7Fu) {
            bad_prefix = 1;
            break;
        }
        if (buf_has_hdr_end(req_buf, got)) break;
    }
    if (got == 0) return;
    if (bad_prefix) {
        send_http_simple(c, 400, "Bad Request", "text/plain", "Bad Request\n", 0);
        srv_log_request(peer_ip, "", "?", "?", 400, 12);
        return;
    }
    req_buf[got] = '\0';

    /* Parse request line: METHOD SP PATH SP HTTP/1.x */
    s8 req_s = s8_from_parts((const u8 *)req_buf, (isize)got);
    s8_cut_result l1 = s8_cut(req_s, '\n');
    s8 line = s8_trim(l1.ok ? l1.head : req_s);
    s8_cut_result m_sp = s8_cut(line, ' ');
    if (!m_sp.ok) {
        send_http_simple(c, 400, "Bad Request", "text/plain", "Bad Request\n", 0);
        srv_log_request(peer_ip, "", "?", "?", 400, 12);
        return;
    }
    s8_cut_result p_sp = s8_cut(m_sp.tail, ' ');
    if (!p_sp.ok) {
        send_http_simple(c, 400, "Bad Request", "text/plain", "Bad Request\n", 0);
        srv_log_request(peer_ip, "", "?", "?", 400, 12);
        return;
    }
    char method[16];
    char url_path[256];
    s8_copy_z(m_sp.head, method, sizeof(method));
    s8_cut_result qcut = s8_cut(p_sp.head, '?');
    s8_copy_z(qcut.ok ? qcut.head : p_sp.head, url_path, sizeof(url_path));

    b32 head_only = cstr_eq(method, "HEAD");
    if (!head_only && !cstr_eq(method, "GET")) {
        send_http_simple(c, 405, "Method Not Allowed", "text/plain", "Method Not Allowed\n", 0);
        srv_log_request(peer_ip, "", method, url_path, 405, 19);
        return;
    }

    if (cstr_eq(url_path, "/") || cstr_eq(url_path, "/health")) {
        OutBuf idx;
        out_init(&idx, 512);
        out_cstr(&idx, "FastC Update Server OK\n");
        if (g_srv.initialized && g_srv.mu) {
            os_mutex_lock(g_srv.mu);
            for (u32 i = 0; i < g_srv.view.app_count; ++i) {
                const UpdateServerAppInfo *a = &g_srv.view.apps[i];
                out_fmt(&idx, "/%s/manifest.txt v%s seq=%llu\n", a->app_name, a->version, a->seq);
            }
            os_mutex_unlock(g_srv.mu);
        }
        if (idx.oom) {
            send_http_simple(c, 500, "Internal Server Error", "text/plain", "Out of memory\n", head_only);
            srv_log_request(peer_ip, "", method, url_path, 500, head_only ? 0 : 14);
            out_free(&idx);
            return;
        }
        send_http_simple(c, 200, "OK", "text/plain; charset=utf-8", idx.data ? idx.data : "OK\n", head_only);
        srv_log_request(peer_ip, "", method, url_path, 200, head_only ? 0 : (u64)idx.len);
        out_free(&idx);
        return;
    }

    /* Authenticate per-user token & capture client telemetry headers. */
    char hdr_token[64];
    char hdr_app[48];
    char hdr_ver[32];
    parse_http_header_value(req_buf, "X-FC-Token", hdr_token, sizeof(hdr_token));
    parse_http_header_value(req_buf, "X-FC-App", hdr_app, sizeof(hdr_app));
    parse_http_header_value(req_buf, "X-FC-Version", hdr_ver, sizeof(hdr_ver));

    char user_name[48];
    user_name[0] = '\0';
    i32 matched_uid = -1;
    b32 auth_denied = 0;
    if (g_srv.initialized && g_srv.mu) {
        os_mutex_lock(g_srv.mu);
        reload_users_locked();
        load_server_conf_locked();
        if (hdr_token[0]) {
            for (u32 i = 0; i < g_srv.user_count; ++i) {
                if (const_time_cstr_eq(g_srv.users[i].token, hdr_token)) {
                    s8_copy_z(s8_from_cstr(g_srv.users[i].name), user_name, sizeof(user_name));
                    if (g_srv.users[i].revoked) {
                        auth_denied = 1;
                    } else {
                        matched_uid = (i32)g_srv.users[i].id;
                    }
                    break;
                }
            }
            if (matched_uid < 0 && !auth_denied && g_srv.view.require_token) auth_denied = 1;
        } else if (g_srv.view.require_token) {
            auth_denied = 1;
        }
        os_mutex_unlock(g_srv.mu);
    }
    if (auth_denied) {
        send_http_simple(c, 403, "Forbidden", "text/plain", "Access key required or revoked\n", head_only);
        srv_log_request(peer_ip, user_name, method, url_path, 403, head_only ? 0 : 31);
        return;
    }

    char file_path[OS_PATH_MAX];
    const char *ctype = "application/octet-stream";
    b32 is_manifest = 0;
    if (!map_safe_url_to_file(root_dir, url_path, file_path, &ctype, &is_manifest)) {
        send_http_simple(c, 403, "Forbidden", "text/plain", "Forbidden\n", head_only);
        srv_log_request(peer_ip, user_name, method, url_path, 403, head_only ? 0 : 10);
        return;
    }

    OsStat st;
    if (!os_lstat(file_path, &st) || !st.exists || !st.is_file || st.is_symlink) {
        send_http_simple(c, 404, "Not Found", "text/plain", "Not Found\n", head_only);
        srv_log_request(peer_ip, user_name, method, url_path, 404, head_only ? 0 : 10);
        return;
    }

    b32 has_range = 0;
    u64 r_start = 0;
    u64 r_end = 0;
    if (!parse_range_header(req_buf, st.size, &has_range, &r_start, &r_end)) {
        send_http_simple(c, 416, "Range Not Satisfiable", "text/plain", "Range Not Satisfiable\n", head_only);
        srv_log_request(peer_ip, user_name, method, url_path, 416, 0);
        return;
    }

    u64 send_len = st.size > 0 ? (r_end - r_start + 1) : 0;
    i32 status = has_range ? 206 : 200;
    char hdr[512];
    i32 hlen = 0;
    if (has_range) {
        hlen = cstr_fmt(hdr, sizeof(hdr),
                        "HTTP/1.1 206 Partial Content\r\n"
                        "Content-Type: %s\r\n"
                        "Content-Length: %llu\r\n"
                        "Content-Range: bytes %llu-%llu/%llu\r\n"
                        "Accept-Ranges: bytes\r\n"
                        "X-Content-Type-Options: nosniff\r\n"
                        "Connection: close\r\n\r\n",
                        ctype, send_len, r_start, r_end, st.size);
    } else {
        hlen = cstr_fmt(hdr, sizeof(hdr),
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: %s\r\n"
                        "Content-Length: %llu\r\n"
                        "Accept-Ranges: bytes\r\n"
                        "Cache-Control: no-cache\r\n"
                        "X-Content-Type-Options: nosniff\r\n"
                        "Connection: close\r\n\r\n",
                        ctype, send_len);
    }
    if (hlen <= 0 || !os_tcp_write_all(c, hdr, (usize)hlen, 3000)) {
        srv_log_request(peer_ip, user_name, method, url_path, status, 0);
        return;
    }

    u64 sent = 0;
    if (!head_only && send_len > 0) {
        u8 *chunk = (u8 *)os_mem_alloc(SRV_CHUNK_BYTES);
        if (chunk) {
            u64 off = r_start;
            while (sent < send_len && !__atomic_load_n(&g_srv.stop_flag, __ATOMIC_ACQUIRE)) {
                usize want = (usize)((send_len - sent) > SRV_CHUNK_BYTES ? SRV_CHUNK_BYTES : (send_len - sent));
                usize rd = 0;
                if (!os_file_read_range(file_path, off, chunk, want, &rd) || rd == 0) break;
                if (!os_tcp_write_all(c, chunk, rd, 10000)) break;
                off += (u64)rd;
                sent += (u64)rd;
            }
            os_mem_free(chunk);
        }
    }

    /* Persist per-user transfer & version telemetry (serialized under g_srv.mu). */
    if (matched_uid > 0 && g_srv.initialized && g_srv.mu) {
        os_mutex_lock(g_srv.mu);
        scan_published_apps_locked();
        reload_users_locked();
        if (!g_srv.users_truncated) {
            for (u32 i = 0; i < g_srv.user_count; ++i) {
                if ((i32)g_srv.users[i].id == matched_uid) {
                    UpdateServerUserInfo *u = &g_srv.users[i];
                    u->last_seen_unix = os_wall_unix_sec();
                    u->bytes_transferred += sent;
                    if (is_manifest) u->check_count++;
                    else u->download_count++;
                    if (hdr_app[0]) s8_copy_z(s8_from_cstr(hdr_app), u->last_app, sizeof(u->last_app));
                    if (hdr_ver[0]) s8_copy_z(s8_from_cstr(hdr_ver), u->last_version, sizeof(u->last_version));
                    if (peer_ip && peer_ip[0]) s8_copy_z(s8_from_cstr(peer_ip), u->last_ip, sizeof(u->last_ip));
                    srv_recompute_user_up_to_date(u, g_srv.view.apps, g_srv.view.app_count);
                    save_users_file(g_srv.view.root_dir, g_srv.users, g_srv.user_count);
                    sync_users_to_view_locked();
                    break;
                }
            }
        }
        os_mutex_unlock(g_srv.mu);
    }

    srv_log_request(peer_ip, user_name, method, url_path, status, sent);
}

static void worker_thread_fn(void *arg) {
    (void)arg;
    for (;;) {
        os_mutex_lock(g_srv.q_mu);
        while (g_srv.q_count == 0 && !__atomic_load_n(&g_srv.stop_flag, __ATOMIC_ACQUIRE)) {
            os_cond_wait(g_srv.q_cond, g_srv.q_mu);
        }
        if (g_srv.q_count == 0) {
            os_mutex_unlock(g_srv.q_mu);
            break;
        }
        SrvJob job = g_srv.queue[g_srv.q_head];
        g_srv.q_head = (g_srv.q_head + 1) % SRV_QUEUE_CAP;
        g_srv.q_count--;
        os_mutex_unlock(g_srv.q_mu);

        if (!__atomic_load_n(&g_srv.stop_flag, __ATOMIC_ACQUIRE)) {
            char root[OS_PATH_MAX];
            os_mutex_lock(g_srv.mu);
            s8_copy_z(s8_from_cstr(g_srv.view.root_dir), root, sizeof(root));
            os_mutex_unlock(g_srv.mu);
            handle_http_conn(job.conn, job.peer_ip, root);
        }
        os_tcp_close(job.conn);
    }
}

static void server_thread_fn(void *arg) {
    (void)arg;
    while (!__atomic_load_n(&g_srv.stop_flag, __ATOMIC_ACQUIRE)) {
        char peer[48];
        OsTcpConn *c = os_tcp_accept(g_srv.tcp, 150, peer, sizeof(peer));
        if (!c) continue;
        b32 queued = 0;
        os_mutex_lock(g_srv.q_mu);
        if (g_srv.q_count < SRV_QUEUE_CAP && !__atomic_load_n(&g_srv.stop_flag, __ATOMIC_ACQUIRE)) {
            u32 idx = (g_srv.q_head + g_srv.q_count) % SRV_QUEUE_CAP;
            g_srv.queue[idx].conn = c;
            s8_copy_z(s8_from_cstr(peer), g_srv.queue[idx].peer_ip, sizeof(g_srv.queue[idx].peer_ip));
            g_srv.q_count++;
            os_cond_signal(g_srv.q_cond);
            queued = 1;
        }
        os_mutex_unlock(g_srv.q_mu);
        if (!queued) {
            send_http_simple(c, 503, "Service Unavailable", "text/plain", "Server busy\n", 0);
            os_tcp_close(c);
        }
    }
}

/* --- Public Server Control API --- */

b32 update_server_init(const char *default_root_dir, const char *default_key_path) {
    if (g_srv.initialized) return 1;
    MemoryZero(&g_srv, sizeof(g_srv));
    g_srv.mu = os_mutex_create();
    g_srv.q_mu = os_mutex_create();
    g_srv.q_cond = os_cond_create();
    if (!g_srv.mu || !g_srv.q_mu || !g_srv.q_cond) {
        if (g_srv.q_cond) {
            os_cond_destroy(g_srv.q_cond);
            g_srv.q_cond = NULL;
        }
        if (g_srv.q_mu) {
            os_mutex_destroy(g_srv.q_mu);
            g_srv.q_mu = NULL;
        }
        if (g_srv.mu) {
            os_mutex_destroy(g_srv.mu);
            g_srv.mu = NULL;
        }
        return 0;
    }

    g_srv.view.port = UPDATER_SERVER_DEFAULT_PORT;
    s8_copy_z(s8_lit("0.0.0.0"), g_srv.view.bind_ip, sizeof(g_srv.view.bind_ip));
    os_local_lan_ip(g_srv.view.lan_ip, sizeof(g_srv.view.lan_ip));

    if (default_root_dir && default_root_dir[0]) {
        s8_copy_z(s8_from_cstr(default_root_dir), g_srv.view.root_dir, sizeof(g_srv.view.root_dir));
    } else {
        char st[OS_PATH_MAX];
        if (os_state_dir(st, sizeof(st))) {
            cstr_fmt(g_srv.view.root_dir, sizeof(g_srv.view.root_dir), "%s/fastc/releases", st);
        }
    }
    if (default_key_path && default_key_path[0]) {
        s8_copy_z(s8_from_cstr(default_key_path), g_srv.view.key_path, sizeof(g_srv.view.key_path));
    } else {
        char cfg[OS_PATH_MAX];
        if (os_config_dir(cfg, sizeof(cfg))) {
            cstr_fmt(g_srv.view.key_path, sizeof(g_srv.view.key_path), "%s/fastc/update_signing.key", cfg);
        }
    }

    u8 pub[32];
    if (g_srv.view.key_path[0] &&
        update_server_read_key(g_srv.view.key_path, NULL, pub, NULL, NULL, 0)) {
        fc_hex_encode(pub, 32, g_srv.view.pubkey_hex);
    }
    scan_published_apps_locked();
    load_server_conf_locked();
    reload_users_locked();
    g_srv.initialized = 1;
    srv_bump_rev_locked();
    return 1;
}

b32 update_server_start(u16 port, const char *bind_ip, const char *root_dir,
                        char *err_buf, usize err_cap) {
    if (!g_srv.initialized) update_server_init(root_dir, NULL);
    update_server_stop();

    os_mutex_lock(g_srv.mu);
    if (port > 0) g_srv.view.port = port;
    if (bind_ip && bind_ip[0]) s8_copy_z(s8_from_cstr(bind_ip), g_srv.view.bind_ip, sizeof(g_srv.view.bind_ip));
    if (root_dir && root_dir[0]) s8_copy_z(s8_from_cstr(root_dir), g_srv.view.root_dir, sizeof(g_srv.view.root_dir));
    os_dir_ensure(g_srv.view.root_dir);
    os_local_lan_ip(g_srv.view.lan_ip, sizeof(g_srv.view.lan_ip));

    char b_ip[48];
    s8_copy_z(s8_from_cstr(g_srv.view.bind_ip), b_ip, sizeof(b_ip));
    u16 listen_port = port; /* allow 0 for ephemeral test ports */
    os_mutex_unlock(g_srv.mu);

    char err[192];
    err[0] = '\0';
    OsTcpServer *tcp = os_tcp_listen(b_ip, listen_port, err, sizeof(err));
    if (!tcp) {
        if (err_buf && err_cap > 0) s8_copy_z(s8_from_cstr(err), err_buf, err_cap);
        os_mutex_lock(g_srv.mu);
        g_srv.view.running = 0;
        s8_copy_z(s8_from_cstr(err), g_srv.view.last_error, sizeof(g_srv.view.last_error));
        srv_bump_rev_locked();
        os_mutex_unlock(g_srv.mu);
        return 0;
    }

    u16 actual_port = os_tcp_server_port(tcp);
    __atomic_store_n(&g_srv.stop_flag, 0, __ATOMIC_RELEASE);
    g_srv.tcp = tcp;
    os_mutex_lock(g_srv.q_mu);
    g_srv.q_head = 0;
    g_srv.q_count = 0;
    os_mutex_unlock(g_srv.q_mu);

    g_srv.worker_count = 0;
    for (i32 i = 0; i < SRV_WORKER_THREADS; ++i) {
        OsThread *wt = os_thread_spawn(worker_thread_fn, NULL);
        if (!wt) break;
        g_srv.workers[g_srv.worker_count++] = wt;
    }
    if (g_srv.worker_count == 0) {
        os_tcp_server_close(tcp);
        g_srv.tcp = NULL;
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Failed spawning worker threads");
        return 0;
    }

    g_srv.thread = os_thread_spawn(server_thread_fn, NULL);
    if (!g_srv.thread) {
        __atomic_store_n(&g_srv.stop_flag, 1, __ATOMIC_RELEASE);
        os_mutex_lock(g_srv.q_mu);
        os_cond_broadcast(g_srv.q_cond);
        os_mutex_unlock(g_srv.q_mu);
        for (i32 i = 0; i < g_srv.worker_count; ++i) {
            os_thread_join(g_srv.workers[i]);
            g_srv.workers[i] = NULL;
        }
        g_srv.worker_count = 0;
        os_tcp_server_close(tcp);
        g_srv.tcp = NULL;
        if (err_buf && err_cap > 0) cstr_fmt(err_buf, err_cap, "Failed spawning server thread");
        return 0;
    }

    os_mutex_lock(g_srv.mu);
    load_server_conf_locked();
    g_srv.view.running = 1;
    g_srv.view.port = actual_port;
    g_srv.view.last_error[0] = '\0';
    cstr_fmt(g_srv.view.last_status, sizeof(g_srv.view.last_status),
             "Listening on %s:%u", g_srv.view.bind_ip, (u32)actual_port);
    scan_published_apps_locked();
    if (port > 0) save_server_conf_locked();
    reload_users_locked();
    srv_bump_rev_locked();
    os_mutex_unlock(g_srv.mu);
    return 1;
}

void update_server_stop(void) {
    if (!g_srv.initialized) return;
    if (!g_srv.tcp && !g_srv.thread && g_srv.worker_count == 0) return;
    __atomic_store_n(&g_srv.stop_flag, 1, __ATOMIC_RELEASE);
    if (g_srv.tcp) os_tcp_server_stop(g_srv.tcp);
    if (g_srv.thread) {
        os_thread_join(g_srv.thread);
        g_srv.thread = NULL;
    }
    if (g_srv.q_mu && g_srv.q_cond) {
        os_mutex_lock(g_srv.q_mu);
        os_cond_broadcast(g_srv.q_cond);
        os_mutex_unlock(g_srv.q_mu);
    }
    for (i32 i = 0; i < g_srv.worker_count; ++i) {
        if (g_srv.workers[i]) {
            os_thread_join(g_srv.workers[i]);
            g_srv.workers[i] = NULL;
        }
    }
    g_srv.worker_count = 0;
    if (g_srv.q_mu) {
        os_mutex_lock(g_srv.q_mu);
        while (g_srv.q_count > 0) {
            OsTcpConn *c = g_srv.queue[g_srv.q_head].conn;
            g_srv.q_head = (g_srv.q_head + 1) % SRV_QUEUE_CAP;
            g_srv.q_count--;
            if (c) os_tcp_close(c);
        }
        os_mutex_unlock(g_srv.q_mu);
    }
    if (g_srv.tcp) {
        os_tcp_server_close(g_srv.tcp);
        g_srv.tcp = NULL;
    }
    os_mutex_lock(g_srv.mu);
    g_srv.view.running = 0;
    cstr_fmt(g_srv.view.last_status, sizeof(g_srv.view.last_status), "Server stopped");
    srv_bump_rev_locked();
    os_mutex_unlock(g_srv.mu);
}

void update_server_shutdown(void) {
    if (!g_srv.initialized) return;
    update_server_stop();
    if (g_srv.q_cond) {
        os_cond_destroy(g_srv.q_cond);
        g_srv.q_cond = NULL;
    }
    if (g_srv.q_mu) {
        os_mutex_destroy(g_srv.q_mu);
        g_srv.q_mu = NULL;
    }
    if (g_srv.mu) {
        os_mutex_destroy(g_srv.mu);
        g_srv.mu = NULL;
    }
    g_srv.initialized = 0;
}

void update_server_refresh(void) {
    if (!g_srv.initialized || !g_srv.mu) return;
    os_mutex_lock(g_srv.mu);
    os_local_lan_ip(g_srv.view.lan_ip, sizeof(g_srv.view.lan_ip));
    u8 pub[32];
    if (g_srv.view.key_path[0] &&
        update_server_read_key(g_srv.view.key_path, NULL, pub, NULL, NULL, 0)) {
        fc_hex_encode(pub, 32, g_srv.view.pubkey_hex);
    }
    scan_published_apps_locked();
    load_server_conf_locked();
    reload_users_locked();
    srv_bump_rev_locked();
    os_mutex_unlock(g_srv.mu);
}

b32 update_server_is_running(void) {
    if (!g_srv.initialized || !g_srv.mu) return 0;
    os_mutex_lock(g_srv.mu);
    b32 r = g_srv.view.running;
    os_mutex_unlock(g_srv.mu);
    return r;
}

u16 update_server_bound_port(void) {
    if (!g_srv.initialized || !g_srv.mu) return 0;
    os_mutex_lock(g_srv.mu);
    u16 p = g_srv.view.port;
    os_mutex_unlock(g_srv.mu);
    return p;
}

u32 update_server_revision(void) {
    return __atomic_load_n(&g_srv.rev, __ATOMIC_ACQUIRE);
}

void update_server_fill_view(UpdateServerView *out) {
    if (!out) return;
    if (!g_srv.initialized || !g_srv.mu) {
        MemoryZero(out, sizeof(*out));
        return;
    }
    os_mutex_lock(g_srv.mu);
    *out = g_srv.view;
    os_mutex_unlock(g_srv.mu);
}
