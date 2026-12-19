/*
 * tools/fc_release.c - Offline Ed25519 keygen, zstd/delta release publisher & verifier.
 *
 * Usage:
 *   fc_release keygen [--out <key_path>]
 *   fc_release publish --app <name> --version <x.y.z> --target <win-x64|win-arm64|linux-x64|linux-arm64|linux-riscv64|freebsd-x64|freebsd-arm64>
 *                      --bin <file> [--dir <releases_dir>] [--key <key_path>]
 *                      [--notes "Note 1|Note 2"] [--expires-days 90]
 *   fc_release verify --manifest <manifest.txt> --pubkey <64-hex>
 */

#include "os.h"
#include "update_server.h"
#include "updater_crypto.h"

static void default_key_path(char out[OS_PATH_MAX]) {
    char cfg[OS_PATH_MAX];
    if (os_config_dir(cfg, sizeof(cfg))) {
        cstr_fmt(out, OS_PATH_MAX, "%s/fastc/update_signing.key", cfg);
    } else {
        s8_copy_z(s8_lit("update_signing.key"), out, OS_PATH_MAX);
    }
}

static void default_releases_dir(char out[OS_PATH_MAX]) {
    char st[OS_PATH_MAX];
    if (os_state_dir(st, sizeof(st))) {
        cstr_fmt(out, OS_PATH_MAX, "%s/fastc/releases", st);
    } else {
        s8_copy_z(s8_lit("releases"), out, OS_PATH_MAX);
    }
}

static void print_usage(void) {
    os_stderr_fmt(
        "Usage:\n"
        "  fc_release keygen [--out <key_path>]\n"
        "  fc_release publish --app <name> --version <x.y.z> --target <win-x64|win-arm64|linux-x64|linux-arm64|linux-riscv64|freebsd-x64|freebsd-arm64>\n"
        "                     --bin <path> [--dir <releases_dir>] [--key <key_path>]\n"
        "                     [--notes \"Note 1|Note 2\"] [--expires-days 90]\n"
        "  fc_release verify --manifest <manifest.txt> --pubkey <64-hex>\n"
        "  fc_release user add --name <user> [--dir <releases_dir>]\n"
        "  fc_release user list [--dir <releases_dir>]\n"
        "  fc_release user revoke --name <user|token> [--dir <releases_dir>]\n"
        "  fc_release user unrevoke --name <user|token> [--dir <releases_dir>]\n"
        "  fc_release user rename --old <user> --new <name> [--dir <releases_dir>]\n");
}

static int cmd_keygen(int argc, char **argv) {
    char key_path[OS_PATH_MAX];
    default_key_path(key_path);
    for (int i = 2; i < argc; ++i) {
        if (cstr_eq(argv[i], "--out") && i + 1 < argc) {
            s8_copy_z(s8_from_cstr(argv[++i]), key_path, sizeof(key_path));
        }
    }
    char pub_hex[65];
    char err[192];
    if (!update_server_keygen(key_path, pub_hex, err, sizeof(err))) {
        os_stderr_fmt("ERROR: %s\n", err);
        return 1;
    }
    os_stdout_fmt("KEY_PATH=%s\nPUBKEY=%s\n", key_path, pub_hex);
    return 0;
}

static int cmd_publish(int argc, char **argv) {
    const char *app = NULL;
    const char *ver = NULL;
    const char *target = NULL;
    const char *bin_path = NULL;
    const char *notes = "";
    char dir[OS_PATH_MAX];
    char key[OS_PATH_MAX];
    default_releases_dir(dir);
    default_key_path(key);
    i64 exp_days = 90;

    for (int i = 2; i < argc; ++i) {
        if (cstr_eq(argv[i], "--app") && i + 1 < argc) app = argv[++i];
        else if (cstr_eq(argv[i], "--version") && i + 1 < argc) ver = argv[++i];
        else if (cstr_eq(argv[i], "--target") && i + 1 < argc) target = argv[++i];
        else if (cstr_eq(argv[i], "--bin") && i + 1 < argc) bin_path = argv[++i];
        else if (cstr_eq(argv[i], "--dir") && i + 1 < argc) s8_copy_z(s8_from_cstr(argv[++i]), dir, sizeof(dir));
        else if (cstr_eq(argv[i], "--key") && i + 1 < argc) s8_copy_z(s8_from_cstr(argv[++i]), key, sizeof(key));
        else if (cstr_eq(argv[i], "--notes") && i + 1 < argc) notes = argv[++i];
        else if (cstr_eq(argv[i], "--expires-days") && i + 1 < argc) exp_days = cstr_parse_i64_prefix(argv[++i], NULL);
    }
    if (!app || !ver || !target || !bin_path) {
        print_usage();
        return 2;
    }
    char status[256];
    char err[192];
    if (!update_server_publish(dir, app, ver, target, bin_path, notes, key, exp_days,
                               status, sizeof(status), err, sizeof(err))) {
        os_stderr_fmt("ERROR: %s\n", err);
        return 1;
    }
    os_stdout_fmt("OK: %s\nMANIFEST=%s/%s/manifest.txt\n", status, dir, app);
    return 0;
}

static int cmd_verify(int argc, char **argv) {
    const char *manifest_path = NULL;
    const char *pubkey_hex = NULL;
    for (int i = 2; i < argc; ++i) {
        if (cstr_eq(argv[i], "--manifest") && i + 1 < argc) manifest_path = argv[++i];
        else if (cstr_eq(argv[i], "--pubkey") && i + 1 < argc) pubkey_hex = argv[++i];
    }
    if (!manifest_path || !pubkey_hex || cstr_len(pubkey_hex) != 64) {
        print_usage();
        return 2;
    }
    u8 pk[32];
    if (!fc_hex_decode(pubkey_hex, 64, pk, 32)) {
        os_stderr_fmt("ERROR: Invalid 64-hex pubkey\n");
        return 1;
    }
    usize len = 0;
    u8 *raw = os_file_read_alloc(manifest_path, 256 * 1024, &len);
    if (!raw || len == 0) {
        os_mem_free(raw);
        os_stderr_fmt("ERROR: Could not read %s\n", manifest_path);
        return 1;
    }
    u8 sig[64];
    b32 have_sig = 0;
    const u8 *body = NULL;
    usize body_len = 0;
    usize pos = 0;
    while (pos < len) {
        usize ls = pos;
        while (pos < len && raw[pos] != '\n') pos++;
        usize le = pos;
        if (pos < len && raw[pos] == '\n') pos++;
        if (le > ls && raw[le - 1] == '\r') le--;
        s8 line = s8_trim(s8_from_parts(raw + ls, (isize)(le - ls)));
        if (s8_eq(line, s8_lit("---"))) {
            body = raw + pos;
            body_len = len - pos;
            break;
        }
        s8_cut_result kv = s8_cut(line, '=');
        if (kv.ok && s8_eq(s8_trim(kv.head), s8_lit("sig_v1"))) {
            s8 v = s8_trim(kv.tail);
            if (v.len == 128 && fc_hex_decode((const char *)v.data, 128, sig, 64)) have_sig = 1;
        }
    }
    b32 ok = have_sig && body && body_len > 0 && fc_ed25519_verify(sig, pk, body, body_len);
    os_mem_free(raw);
    if (!ok) {
        os_stderr_fmt("VERIFY_FAIL\n");
        return 1;
    }
    os_stdout_fmt("VERIFY_OK\n");
    return 0;
}

static int cmd_user(int argc, char **argv) {
    if (argc < 3) {
        print_usage();
        return 2;
    }
    const char *sub = argv[2];
    const char *name = NULL;
    const char *old_name = NULL;
    const char *new_name = NULL;
    char dir[OS_PATH_MAX];
    default_releases_dir(dir);
    for (int i = 3; i < argc; ++i) {
        if (cstr_eq(argv[i], "--name") && i + 1 < argc) name = argv[++i];
        else if (cstr_eq(argv[i], "--old") && i + 1 < argc) old_name = argv[++i];
        else if (cstr_eq(argv[i], "--new") && i + 1 < argc) new_name = argv[++i];
        else if (cstr_eq(argv[i], "--dir") && i + 1 < argc) s8_copy_z(s8_from_cstr(argv[++i]), dir, sizeof(dir));
    }

    char err[192];
    if (cstr_eq(sub, "add")) {
        if (!name) {
            print_usage();
            return 2;
        }
        char tok[40];
        if (!update_server_user_add(dir, name, tok, err, sizeof(err))) {
            os_stderr_fmt("ERROR: %s\n", err);
            return 1;
        }
        os_stdout_fmt("USER=%s\nTOKEN=%s\n", name, tok);
        return 0;
    }
    if (cstr_eq(sub, "revoke") || cstr_eq(sub, "unrevoke")) {
        if (!name) {
            print_usage();
            return 2;
        }
        b32 rev = cstr_eq(sub, "revoke") ? 1 : 0;
        if (!update_server_user_set_revoked(dir, name, rev, err, sizeof(err))) {
            os_stderr_fmt("ERROR: %s\n", err);
            return 1;
        }
        os_stdout_fmt("OK %s %s\n", rev ? "revoked" : "restored", name);
        return 0;
    }
    if (cstr_eq(sub, "rename")) {
        if (!old_name || !new_name) {
            print_usage();
            return 2;
        }
        if (!update_server_user_rename(dir, old_name, new_name, err, sizeof(err))) {
            os_stderr_fmt("ERROR: %s\n", err);
            return 1;
        }
        os_stdout_fmt("OK renamed %s -> %s\n", old_name, new_name);
        return 0;
    }
    if (cstr_eq(sub, "list")) {
        enum { FC_REL_MAX_LIST_USERS = 256 };
        UpdateServerUserInfo *users = (UpdateServerUserInfo *)os_mem_calloc(
            FC_REL_MAX_LIST_USERS, sizeof(*users));
        if (!users) {
            os_stderr_fmt("ERROR: Out of memory\n");
            return 1;
        }
        u32 count = 0;
        update_server_load_users_file(dir, users, FC_REL_MAX_LIST_USERS, &count);
        for (u32 i = 0; i < count; ++i) {
            const UpdateServerUserInfo *u = &users[i];
            os_stdout_fmt("id=%u name=%s status=%s app=%s ver=%s bytes=%llu checks=%u downloads=%u ip=%s token=%s\n",
                          u->id, u->name, u->revoked ? "REVOKED" : "ACTIVE",
                          u->last_app[0] ? u->last_app : "-",
                          u->last_version[0] ? u->last_version : "-",
                          u->bytes_transferred, u->check_count, u->download_count,
                          u->last_ip[0] ? u->last_ip : "-", u->token);
        }
        os_mem_free(users);
        return 0;
    }
    print_usage();
    return 2;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        print_usage();
        return 2;
    }
    if (cstr_eq(argv[1], "keygen")) return cmd_keygen(argc, argv);
    if (cstr_eq(argv[1], "publish")) return cmd_publish(argc, argv);
    if (cstr_eq(argv[1], "verify")) return cmd_verify(argc, argv);
    if (cstr_eq(argv[1], "user")) return cmd_user(argc, argv);
    print_usage();
    return 2;
}
