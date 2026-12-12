#include "host_internal.h"
#include <fcntl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "marshal.h"  /* state-dump transform lives in cmd_core; kept for parity */

static int g_udp_fd = -1;

/* Transport core lives in host/cmd_core.c (cmd_execute_packet/line/marshal/eval). */

/* ---- Key Mask & Name Helpers ---- */
void platform_key_mask_set(U32 mask[4], int k) {
    if (k > 0 && k < 128) mask[k >> 5] |= (1u << (k & 31));
}
void platform_key_mask_clear(U32 mask[4], int k) {
    if (k > 0 && k < 128) mask[k >> 5] &= ~(1u << (k & 31));
}
int platform_key_mask_get(const U32 mask[4], int k) {
    if (k <= 0 || k >= 128) return 0;
    return (mask[k >> 5] & (1u << (k & 31))) != 0;
}

int platform_keyname_to_keycode(const char *name) {
    if (!name || !name[0]) return KEY_NONE;
    if (name[1] == '\0') {
        char c = name[0];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) return (int)(unsigned char)c;
        if (c == ' ') return KEY_SPACE;
        return KEY_NONE;
    }
    if (strcasecmp(name, "left") == 0)      return KEY_LEFT;
    if (strcasecmp(name, "right") == 0)     return KEY_RIGHT;
    if (strcasecmp(name, "up") == 0)        return KEY_UP;
    if (strcasecmp(name, "down") == 0)      return KEY_DOWN;
    if (strcasecmp(name, "space") == 0)     return KEY_SPACE;
    if (strcasecmp(name, "enter") == 0 || strcasecmp(name, "return") == 0) return KEY_ENTER;
    if (strcasecmp(name, "esc") == 0 || strcasecmp(name, "escape") == 0)   return KEY_ESCAPE;
    if (strcasecmp(name, "backspace") == 0) return KEY_BACKSPACE;
    if (strcasecmp(name, "tab") == 0)       return KEY_TAB;
    if (strcasecmp(name, "shift") == 0)     return KEY_SHIFT;
    if (strcasecmp(name, "ctrl") == 0)      return KEY_CTRL;
    if (strcasecmp(name, "alt") == 0)       return KEY_ALT;
    return KEY_NONE;
}

/* ---- Agent Discoverability: Levenshtein "Did you mean" + Progressive Help ---- */
int platform_levenshtein(const char *a, const char *b) {
    int la = (int)strlen(a), lb = (int)strlen(b);
    if (la > 63) la = 63;
    if (lb > 63) lb = 63;
    int prev[64], cur[64];
    for (int j = 0; j <= lb; j++) prev[j] = j;
    for (int i = 1; i <= la; i++) {
        cur[0] = i;
        for (int j = 1; j <= lb; j++) {
            int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            int del = prev[j] + 1;
            int ins = cur[j - 1] + 1;
            int sub = prev[j - 1] + cost;
            int m = del < ins ? del : ins;
            cur[j] = m < sub ? m : sub;
        }
        memcpy(prev, cur, (size_t)(lb + 1) * sizeof(int));
    }
    return prev[lb];
}

const char *platform_suggest(const char *got, const char *const *candidates, int count) {
    if (!got || !got[0]) return NULL;
    const char *best = NULL;
    int best_d = 3;
    for (int i = 0; i < count; i++) {
        int d = platform_levenshtein(got, candidates[i]);
        if (d < best_d) { best_d = d; best = candidates[i]; }
    }
    return best;
}

void ctl_print_cli_usage(FILE *fp) {
    fprintf(fp,
        "fastc - FastC libtcc JIT application host (5 ms reloads, -b bounds, UDP RPC)\n"
        "USAGE:\n"
        "  bin/fastc [--app <dir>] [--udp-port <port>] [--size <WxH>] [--headless]\n"
        "            [--no-watch] [--no-bounds] [--status-out <path>] [--jit-bench] [--help]\n"
        "  bin/fastc ctl [--port <port>] [--timeout <sec>] <command...>\n"
        "  bin/fastc ctl [--port <port>] [--timeout <sec>] --batch   (commands on stdin, one per line)\n"
        "  bin/fastc mcp [--port <port>] [--timeout <sec>]          (stdio MCP server proxying to this host)\n"
        "FLAGS:\n"
        "  --app <dir>         Plugin directory containing app.c and app_state.h (default: apps/demo)\n"
        "  --udp-port <port>   Localhost UDP control port on 127.0.0.1 (default: 9876, 0=disable)\n"
        "  --size <WxH>        Initial window / virtual viewport size (default: 1280x800)\n"
        "  --headless          Run without X11/GL window (for CI / agent-only testing)\n"
        "  --no-watch          Disable 100ms file-watcher auto-reload (use `fastc ctl reload` explicitly)\n"
        "  --no-bounds         Disable libtcc -b bounds checking (default: ON)\n"
        "  --status-out <path> Plain-text status/crash log file (default: /tmp/fastc.log)\n"
        "  --jit-bench         Run 4 in-memory JIT compiles and exit\n"
        "  --help, --usage     Print this compact index and exit\n"
        "UDP COMMANDS (use `bin/fastc ctl help` or send `help` to 127.0.0.1:<port>):\n"
        "  ping | reload [force] | step <N> [dt_ms] | eval <C> | input click|mousedown|mouseup|scroll|key|keydown|keyup|text\n"
        "  screenshot <path.png> | dump state [field] | dump input | dump layout [all|text|rects] | warnings | help [cmd]\n");
}

/* ---- UDP Socket Lifecycle ---- */
int ctl_server_init(int port) {
    if (port <= 0) return -1;
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return -1;
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port        = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    g_udp_fd = fd;
    return fd;
}

int ctl_server_fd(void) { return g_udp_fd; }

void ctl_server_shutdown(void) {
    if (g_udp_fd >= 0) {
        close(g_udp_fd);
        g_udp_fd = -1;
    }
}

static void udp_reply_str(const struct sockaddr_in *peer, socklen_t peer_len, const char *buf, size_t len) {
    if (g_udp_fd < 0 || !peer) return;
    static const char TRUNC_MSG[] = "\n... TRUNCATED (exceeded 60KB UDP limit; use `dump state <field>`)\nEND\n";
    if (len > 59900) {
        static char clipped[60000];
        size_t keep = 59900 - sizeof(TRUNC_MSG);
        memcpy(clipped, buf, keep);
        memcpy(clipped + keep, TRUNC_MSG, sizeof(TRUNC_MSG) - 1);
        sendto(g_udp_fd, clipped, keep + sizeof(TRUNC_MSG) - 1, 0, (const struct sockaddr *)peer, peer_len);
    } else {
        sendto(g_udp_fd, buf, len, 0, (const struct sockaddr *)peer, peer_len);
    }
}

/* Layout/state dumps live in host/cmd_core.c (called by cmd_execute_line). */

/* ---- UDP transport adapter: socket I/O only; execution via cmd_core ---- */
void ctl_server_poll(FrameInput *in_template, InputPrev prev) {
    if (g_udp_fd < 0) return;

    static char pkt_buf[65536];
    struct sockaddr_in peer;
    socklen_t peer_len = sizeof(peer);
    ssize_t n;
    while ((n = recvfrom(g_udp_fd, pkt_buf, sizeof(pkt_buf) - 1, 0,
                         (struct sockaddr *)&peer, &peer_len)) > 0) {
        pkt_buf[n] = '\0';
        char *reply_buf = NULL;
        size_t reply_len = 0;
        FILE *cfp = open_memstream(&reply_buf, &reply_len);
        if (!cfp) { peer_len = sizeof(peer); continue; }
        cmd_execute_packet(pkt_buf, (size_t)n, in_template, prev, cfp);
        fclose(cfp);
        if (reply_buf) {
            udp_reply_str(&peer, peer_len, reply_buf, reply_len);
            free(reply_buf);
        }
        peer_len = sizeof(peer);
    }
}
