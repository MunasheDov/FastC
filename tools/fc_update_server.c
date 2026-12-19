/*
 * tools/fc_update_server.c - Standalone headless HTTP/1.1 FastC Update Server.
 *
 * Port defaults to saved port in <releases_dir>/.server.conf (or 8080). Never hardcodes any IP or personal port.
 *
 * Usage:
 *   fc_update_server [--port <port>] [--bind 0.0.0.0] [--dir <releases_dir>] [--require-token]
 */

#include "os.h"
#include "update_server.h"

static volatile i32 g_running = 1;

int main(int argc, char **argv) {
    b32 port_specified = 0;
    u16 port = UPDATER_SERVER_DEFAULT_PORT;
    const char *bind_ip = "0.0.0.0";
    char dir[OS_PATH_MAX];
    dir[0] = '\0';
    b32 set_req_tok = 0;
    b32 req_tok_val = 0;

    for (int i = 1; i < argc; ++i) {
        if (cstr_eq(argv[i], "--port") && i + 1 < argc) {
            i64 p = cstr_parse_i64_prefix(argv[++i], NULL);
            if (p >= 0 && p <= 65535) {
                port = (u16)p;
                port_specified = 1;
            }
        } else if (cstr_eq(argv[i], "--bind") && i + 1 < argc) {
            bind_ip = argv[++i];
        } else if (cstr_eq(argv[i], "--dir") && i + 1 < argc) {
            s8_copy_z(s8_from_cstr(argv[++i]), dir, sizeof(dir));
        } else if (cstr_eq(argv[i], "--require-token")) {
            set_req_tok = 1;
            req_tok_val = 1;
        } else if (cstr_eq(argv[i], "--help") || cstr_eq(argv[i], "-h")) {
            os_stdout_fmt("Usage: fc_update_server [--port <port>] [--bind 0.0.0.0] [--dir <releases_dir>] [--require-token]\n");
            return 0;
        }
    }

    os_install_quit_signals(&g_running);
    update_server_init(dir[0] ? dir : NULL, NULL);
    if (!port_specified) {
        UpdateServerView init_v;
        update_server_fill_view(&init_v);
        if (init_v.port > 0) port = init_v.port;
    }
    if (set_req_tok) update_server_set_require_token(req_tok_val);

    char err[192];
    if (!update_server_start(port, bind_ip, dir[0] ? dir : NULL, err, sizeof(err))) {
        os_stderr_fmt("ERROR: %s\n", err);
        update_server_shutdown();
        return 1;
    }

    UpdateServerView v;
    update_server_fill_view(&v);
    os_stdout_fmt("READY port=%u bind=%s dir=%s\n", (u32)v.port, v.bind_ip, v.root_dir);
    if (v.lan_ip[0]) {
        os_stdout_fmt("LAN_BASE=http://%s:%u/\n", v.lan_ip, (u32)v.port);
    }

    while (__atomic_load_n(&g_running, __ATOMIC_ACQUIRE)) {
        os_sleep_ms(100);
    }
    update_server_shutdown();
    return 0;
}
