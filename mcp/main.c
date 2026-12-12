/*
 * fastc mcp - stdio MCP server proxying to the running FastC host over UDP.
 *
 * Usage: bin/fastc mcp [--port <N>] [--timeout <sec>]
 *
 * Speaks newline-delimited JSON-RPC 2.0 (MCP stdio transport): one JSON
 * object per line on stdin, one per line on stdout. Diagnostics go to
 * stderr only. The host itself is untouched: every tool call is forwarded
 * as a ctl text/batch packet to 127.0.0.1:<port> and the reply text is
 * returned as MCP text content. If no host answers, the call returns an
 * isError result saying so (initialize/tools still work).
 *
 * Tools (bare names; harness exposes as mcp__fastc__<tool>): ping, reload,
 *        step, eval, screenshot, dump_state, dump_input, dump_layout,
 *        warnings, input_key, input_click, input_scroll, input_text, batch.
 *        Legacy fastc_-prefixed spellings are accepted as aliases.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define MCP_SERVER_NAME "fastc"
#define MCP_SERVER_VERSION "1.0.0"
#define MCP_PROTOCOL_FALLBACK "2024-11-05"

static int g_port = 9876;
static int g_timeout_sec = 5;

/* ---- JSON output helpers (stdout must stay pure JSON-RPC) ---- */
static void json_escape_print(FILE *fp, const char *s) {
    fputc('"', fp);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        switch (c) {
            case '"': fputs("\\\"", fp); break;
            case '\\': fputs("\\\\", fp); break;
            case '\n': fputs("\\n", fp); break;
            case '\r': fputs("\\r", fp); break;
            case '\t': fputs("\\t", fp); break;
            case '\b': fputs("\\b", fp); break;
            case '\f': fputs("\\f", fp); break;
            default:
                if (c < 0x20) fprintf(fp, "\\u%04x", c);
                else fputc(c, fp);
                break;
        }
    }
    fputc('"', fp);
}

static void rpc_result(FILE *fp, const char *id_json, const char *result_json) {
    fprintf(fp, "{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":%s}\n", id_json, result_json);
    fflush(fp);
}

static void rpc_error(FILE *fp, const char *id_json, long code, const char *message) {
    fprintf(fp, "{\"jsonrpc\":\"2.0\",\"id\":%s,\"error\":{\"code\":%ld,\"message\":",
            id_json, code);
    json_escape_print(fp, message);
    fprintf(fp, "}}\n");
    fflush(fp);
}

/* Tool success/error as MCP CallToolResult JSON fragments. */
static void tool_text_result(FILE *fp, const char *id_json, const char *text, int is_error) {
    fprintf(fp, "{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":{\"content\":[{\"type\":\"text\",\"text\":",
            id_json);
    json_escape_print(fp, text);
    fprintf(fp, "}],\"isError\":%s}}\n", is_error ? "true" : "false");
    fflush(fp);
}

/* ---- Minimal JSON extraction (flat objects, string/number/bool values) ---- */
static const char *json_find_key(const char *s, const char *key) {
    /* Find "key" then ':' ; naive but adequate for MCP client payloads. */
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = s;
    while ((p = strstr(p, pat)) != NULL) {
        const char *q = p + strlen(pat);
        while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r') q++;
        if (*q == ':') return q + 1;
        p += strlen(pat);
    }
    return NULL;
}

static void json_skip_ws(const char **pp) {
    while (**pp == ' ' || **pp == '\t' || **pp == '\n' || **pp == '\r') (*pp)++;
}

/* Copy a JSON string (handling \" \\ \/ \n etc; \uXXXX -> '?') into buf. */
static int json_get_string(const char *obj, const char *key, char *buf, size_t cap) {
    const char *v = json_find_key(obj, key);
    if (!v) return 0;
    json_skip_ws(&v);
    if (*v != '"') return 0;
    v++;
    size_t n = 0;
    while (*v && *v != '"') {
        char c = *v++;
        if (c == '\\' && *v) {
            char e = *v++;
            switch (e) {
                case 'n': c = '\n'; break;
                case 't': c = '\t'; break;
                case 'r': c = '\r'; break;
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                case 'u':
                    /* Skip 4 hex digits; emit replacement (ASCII-only API). */
                    for (int i = 0; i < 4 && *v; i++) v++;
                    c = '?';
                    break;
                default: c = e; break;
            }
        }
        if (n + 1 < cap) buf[n++] = c;
    }
    buf[n] = '\0';
    return 1;
}

static int json_get_long(const char *obj, const char *key, long *out) {
    const char *v = json_find_key(obj, key);
    if (!v) return 0;
    json_skip_ws(&v);
    char *end = NULL;
    long x = strtol(v, &end, 10);
    if (end == v) return 0;
    *out = x;
    return 1;
}

static int json_get_double(const char *obj, const char *key, double *out) {
    const char *v = json_find_key(obj, key);
    if (!v) return 0;
    json_skip_ws(&v);
    char *end = NULL;
    double x = strtod(v, &end);
    if (end == v) return 0;
    *out = x;
    return 1;
}

static int json_get_bool(const char *obj, const char *key, int *out) {
    const char *v = json_find_key(obj, key);
    if (!v) return 0;
    json_skip_ws(&v);
    if (strncmp(v, "true", 4) == 0) { *out = 1; return 1; }
    if (strncmp(v, "false", 5) == 0) { *out = 0; return 1; }
    return 0;
}

/* Extract the raw id token (kept verbatim so numbers/strings round-trip). */
static void json_get_id(const char *obj, char *buf, size_t cap) {
    snprintf(buf, cap, "null");
    const char *v = json_find_key(obj, "id");
    if (!v) return;
    json_skip_ws(&v);
    size_t n = 0;
    if (*v == '"') {
        buf[n++] = '"'; v++;
        while (*v && *v != '"' && n + 1 < cap) {
            if (*v == '\\' && v[1]) { buf[n++] = *v++; }
            buf[n++] = *v++;
        }
        if (*v == '"' && n + 1 < cap) buf[n++] = '"';
    } else {
        while (*v && *v != ',' && *v != '}' && *v != ']' && *v != '\n' &&
               n + 1 < cap) buf[n++] = *v++;
        while (n > 0 && (buf[n - 1] == ' ' || buf[n - 1] == '\t')) n--;
    }
    buf[n] = '\0';
    if (n == 0) snprintf(buf, cap, "null");
}

/* ---- UDP forwarding to the running host ---- */
static int udp_exchange(const char *packet, size_t packet_len, char *reply, size_t reply_cap) {
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) return -1;
    struct timeval tv;
    tv.tv_sec = g_timeout_sec;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((uint16_t)g_port);

    if (sendto(fd, packet, packet_len, 0, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    ssize_t got = recvfrom(fd, reply, reply_cap - 1, 0, NULL, NULL);
    close(fd);
    if (got < 0) return -1;
    reply[got] = '\0';
    return (int)got;
}

/* Transport callback: how a tool call reaches command execution.
   - proxy mode (default): UDP packet to a separately running host.
   - direct mode (--direct, host-integrated): host/cmd_core.c in-process;
     implemented in the direct section below (frame-loop polled). */
typedef int (*McpTransportFn)(const char *packet, char *reply, size_t cap,
                              char *errbuf, size_t ecap);

static int transport_udp(const char *packet, char *reply, size_t cap, char *errbuf, size_t ecap) {
    if (udp_exchange(packet, strlen(packet), reply, cap) >= 0) return 1;
    snprintf(errbuf, ecap,
             "ERR fastc host not reachable on 127.0.0.1:%d (is bin/fastc --app ... running? log: /tmp/fastc.log)",
             g_port);
    return 0;
}

static McpTransportFn g_transport = transport_udp;

/* Forward one ctl packet; on failure fill errbuf and return 0. */
static int host_call(const char *packet, char *reply, size_t cap, char *errbuf, size_t ecap) {
    return g_transport(packet, reply, cap, errbuf, ecap);
}

/* ---- Tools ---- */
static void send_tools_list(FILE *fp, const char *id_json) {
    fprintf(fp,
        "{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":{\"tools\":["
        "{\"name\":\"ping\",\"description\":\"Ping the running FastC host (app, gen, bounds, headless, overlay).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
        "{\"name\":\"reload\",\"description\":\"Hot-reload the app plugin (JIT compile + Marshal migrate + crash replay).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"force\":{\"type\":\"boolean\",\"description\":\"Force recompile even if unchanged.\"}}}},"
        "{\"name\":\"step\",\"description\":\"Run N deterministic frames immediately (no sleep races).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"frames\":{\"type\":\"integer\",\"description\":\"Frames to run (1..600).\"},\"dt_ms\":{\"type\":\"number\",\"description\":\"Frame dt in ms (default 16.67).\"}},\"required\":[\"frames\"]}},"
        "{\"name\":\"eval\",\"description\":\"Compile and run C inside the live app (vars: st, arena, ctx, host, procs, in, prev, out). Mutates live state.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"code\":{\"type\":\"string\",\"description\":\"C statements; append output with sb_cstr(out,...)/sb_s64(out,...).\"}},\"required\":[\"code\"]}},"
        "{\"name\":\"screenshot\",\"description\":\"Render a fresh frame and save a PNG (or PPM). Windowed host only.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"description\":\"Output path, e.g. /tmp/frame.png\"}},\"required\":[\"path\"]}},"
        "{\"name\":\"dump_state\",\"description\":\"Marshal dump of live AppState (optional substring field filter).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"field\":{\"type\":\"string\",\"description\":\"Optional field substring filter.\"}}}},"
        "{\"name\":\"dump_input\",\"description\":\"Marshal dump of last completed FrameInput (optional substring filter).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"field\":{\"type\":\"string\",\"description\":\"Optional field substring filter.\"}}}},"
        "{\"name\":\"dump_layout\",\"description\":\"Dump microui draw commands with exact pixel coords (cheap; check before screenshots).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"mode\":{\"type\":\"string\",\"description\":\"all | text | rects (default all).\"}}}},"
        "{\"name\":\"warnings\",\"description\":\"Latest async clang warnings check for the active app.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
        "{\"name\":\"input_key\",\"description\":\"Inject a key tap/hold/release. Consumed on the next frame.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"action\":{\"type\":\"string\",\"description\":\"key (tap) | keydown (hold) | keyup (release).\"},\"key\":{\"type\":\"string\",\"description\":\"left,right,up,down,space,enter,esc,backspace,tab,shift,ctrl,alt,a-z,0-9\"}},\"required\":[\"action\",\"key\"]}},"
        "{\"name\":\"input_click\",\"description\":\"Inject a left mouse click (went_down+went_up in one frame, or held with mousedown/mouseup).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"integer\"},\"y\":{\"type\":\"integer\"},\"action\":{\"type\":\"string\",\"description\":\"click (default) | mousedown | mouseup.\"}},\"required\":[\"x\",\"y\"]}},"
        "{\"name\":\"input_scroll\",\"description\":\"Inject a scroll wheel delta (also forwarded to microui).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"dx\":{\"type\":\"number\"},\"dy\":{\"type\":\"number\"}},\"required\":[\"dx\",\"dy\"]}},"
        "{\"name\":\"input_text\",\"description\":\"Inject typed runes for the next frame (get_typed_runes / microui textbox).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\"}},\"required\":[\"text\"]}},"
        "{\"name\":\"batch\",\"description\":\"Send several newline-separated ctl commands as ONE atomic packet (eval not allowed inside).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"commands\":{\"type\":\"string\",\"description\":\"Newline-separated ctl commands.\"}},\"required\":[\"commands\"]}}"
        "]}}\n",
        id_json);
    fflush(fp);
}

static void handle_tool_call(FILE *fp, const char *id_json, const char *params) {
    char name[96] = "";
    json_get_string(params, "name", name, sizeof(name));
    /* Tools are advertised bare (ping, reload, ...); Prospero exposes them as
       mcp__fastc__<tool>. Accept the legacy fastc_-prefixed spelling too so
       hardcoded clients keep working. */
    const char *tool = name;
    if (strncmp(tool, "fastc_", 6) == 0) tool += 6;

    /* Arguments object: find "arguments" -- tools are flat, so searching the
       whole params object for argument keys is safe for our tool set. */
    char packet[60000];
    char reply[65536];
    char errbuf[512];

    if (strcmp(tool, "ping") == 0) {
        packet[0] = '\0';
        snprintf(packet, sizeof(packet), "ping");
    } else if (strcmp(tool, "reload") == 0) {
        int force = 0;
        json_get_bool(params, "force", &force);
        snprintf(packet, sizeof(packet), force ? "reload force" : "reload");
    } else if (strcmp(tool, "step") == 0) {
        long frames = 1;
        double dt = 16.6667;
        if (!json_get_long(params, "frames", &frames) || frames < 1) frames = 1;
        if (frames > 600) frames = 600;
        json_get_double(params, "dt_ms", &dt);
        if (dt <= 0.0) dt = 16.6667;
        snprintf(packet, sizeof(packet), "step %ld %.4f", frames, dt);
    } else if (strcmp(tool, "eval") == 0) {
        static char code[8192 + 4096];
        code[0] = '\0';
        if (!json_get_string(params, "code", code, sizeof(code)) || !code[0]) {
            tool_text_result(fp, id_json, "ERR missing required string argument: code", 1);
            return;
        }
        /* eval is whole-packet only on the host; forward as one packet. */
        snprintf(packet, sizeof(packet), "eval %s", code);
        packet[sizeof(packet) - 1] = '\0';
        if (!host_call(packet, reply, sizeof(reply), errbuf, sizeof(errbuf))) {
            tool_text_result(fp, id_json, errbuf, 1);
            return;
        }
        tool_text_result(fp, id_json, reply, strncmp(reply, "ERR", 3) == 0);
        return;
    } else if (strcmp(tool, "screenshot") == 0) {
        char path[1024] = "";
        if (!json_get_string(params, "path", path, sizeof(path)) || !path[0]) {
            tool_text_result(fp, id_json, "ERR missing required string argument: path", 1);
            return;
        }
        snprintf(packet, sizeof(packet), "screenshot %s", path);
    } else if (strcmp(tool, "dump_state") == 0) {
        char field[256] = "";
        if (json_get_string(params, "field", field, sizeof(field)) && field[0])
            snprintf(packet, sizeof(packet), "dump state %s", field);
        else
            snprintf(packet, sizeof(packet), "dump state");
    } else if (strcmp(tool, "dump_input") == 0) {
        char field[256] = "";
        if (json_get_string(params, "field", field, sizeof(field)) && field[0])
            snprintf(packet, sizeof(packet), "dump input %s", field);
        else
            snprintf(packet, sizeof(packet), "dump input");
    } else if (strcmp(tool, "dump_layout") == 0) {
        char mode[32] = "all";
        json_get_string(params, "mode", mode, sizeof(mode));
        if (strcmp(mode, "text") == 0 || strcmp(mode, "rects") == 0 || strcmp(mode, "all") == 0)
            snprintf(packet, sizeof(packet), "dump layout %s", mode);
        else
            snprintf(packet, sizeof(packet), "dump layout");
    } else if (strcmp(tool, "warnings") == 0) {
        snprintf(packet, sizeof(packet), "warnings");
    } else if (strcmp(tool, "input_key") == 0) {
        char action[32] = "key", key[64] = "";
        json_get_string(params, "action", action, sizeof(action));
        if (!json_get_string(params, "key", key, sizeof(key)) || !key[0]) {
            tool_text_result(fp, id_json, "ERR missing required string argument: key", 1);
            return;
        }
        if (strcmp(action, "keydown") == 0 || strcmp(action, "keyup") == 0 || strcmp(action, "key") == 0)
            snprintf(packet, sizeof(packet), "input %s %s", action, key);
        else {
            tool_text_result(fp, id_json, "ERR invalid action (want key|keydown|keyup)", 1);
            return;
        }
    } else if (strcmp(tool, "input_click") == 0) {
        long x = 0, y = 0;
        char action[32] = "click";
        if (!json_get_long(params, "x", &x) || !json_get_long(params, "y", &y)) {
            tool_text_result(fp, id_json, "ERR missing required integer arguments: x, y", 1);
            return;
        }
        json_get_string(params, "action", action, sizeof(action));
        if (strcmp(action, "mousedown") == 0 || strcmp(action, "mouseup") == 0 || strcmp(action, "click") == 0)
            snprintf(packet, sizeof(packet), "input %s %ld %ld", action, x, y);
        else {
            tool_text_result(fp, id_json, "ERR invalid action (want click|mousedown|mouseup)", 1);
            return;
        }
    } else if (strcmp(tool, "input_scroll") == 0) {
        double dx = 0.0, dy = 0.0;
        if (!json_get_double(params, "dx", &dx) || !json_get_double(params, "dy", &dy)) {
            tool_text_result(fp, id_json, "ERR missing required number arguments: dx, dy", 1);
            return;
        }
        snprintf(packet, sizeof(packet), "input scroll %.4f %.4f", dx, dy);
    } else if (strcmp(tool, "input_text") == 0) {
        char text[4096] = "";
        if (!json_get_string(params, "text", text, sizeof(text))) {
            tool_text_result(fp, id_json, "ERR missing required string argument: text", 1);
            return;
        }
        /* Newlines would split into extra commands; strip them. */
        for (char *p = text; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
        snprintf(packet, sizeof(packet), "input text %s", text);
    } else if (strcmp(tool, "batch") == 0) {
        static char cmds[8192 + 4096];
        cmds[0] = '\0';
        if (!json_get_string(params, "commands", cmds, sizeof(cmds)) || !cmds[0]) {
            tool_text_result(fp, id_json, "ERR missing required string argument: commands", 1);
            return;
        }
        if (!host_call(cmds, reply, sizeof(reply), errbuf, sizeof(errbuf))) {
            tool_text_result(fp, id_json, errbuf, 1);
            return;
        }
        tool_text_result(fp, id_json, reply, strncmp(reply, "ERR", 3) == 0);
        return;
    } else {
        char msg[256];
        snprintf(msg, sizeof(msg), "ERR unknown tool: %s", name[0] ? name : "(missing)");
        tool_text_result(fp, id_json, msg, 1);
        return;
    }

    if (!host_call(packet, reply, sizeof(reply), errbuf, sizeof(errbuf))) {
        tool_text_result(fp, id_json, errbuf, 1);
        return;
    }
    tool_text_result(fp, id_json, reply, strncmp(reply, "ERR", 3) == 0);
}

static void mcp_print_usage(FILE *fp) {
    fprintf(fp,
        "fastc mcp - stdio MCP server (transport adapters over host/cmd_core.c)\n"
        "USAGE:\n"
        "  bin/fastc mcp [--port <port>] [--timeout <sec>]   proxy to a running host (UDP)\n"
        "  bin/fastc --mcp-stdio                            in-process, executed on the frame loop\n"
        "Speaks newline-delimited JSON-RPC on stdin/stdout; diagnostics on stderr.\n");
}

/* Handle one JSON-RPC request line; writes any response to `out`.
   Shared by proxy mode (blocking stdin loop) and direct mode (queued). */
static void mcp_handle_line(char *line, FILE *out) {
    char id_json[256];
    json_get_id(line, id_json, sizeof(id_json));

    char method[128] = "";
    json_get_string(line, "method", method, sizeof(method));

    if (strcmp(method, "initialize") == 0) {
        char proto[64] = MCP_PROTOCOL_FALLBACK;
        char want[64] = "";
        const char *pp = json_find_key(line, "protocolVersion");
        if (pp) {
            json_skip_ws(&pp);
            if (*pp == '"') {
                json_get_string(line, "protocolVersion", want, sizeof(want));
                if (want[0]) snprintf(proto, sizeof(proto), "%s", want);
            }
        }
        fprintf(out,
            "{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":{"
            "\"protocolVersion\":\"%s\","
            "\"capabilities\":{\"tools\":{}},"
            "\"serverInfo\":{\"name\":\"%s\",\"version\":\"%s\"}}}\n",
            id_json, proto, MCP_SERVER_NAME, MCP_SERVER_VERSION);
        fflush(out);
    } else if (strcmp(method, "notifications/initialized") == 0 ||
               strncmp(method, "notifications/", 14) == 0) {
        /* Notifications have no response. */
    } else if (strcmp(method, "ping") == 0) {
        rpc_result(out, id_json, "{}");
    } else if (strcmp(method, "tools/list") == 0) {
        send_tools_list(out, id_json);
    } else if (strcmp(method, "tools/call") == 0) {
        const char *params = json_find_key(line, "params");
        handle_tool_call(out, id_json, params ? params : line);
    } else if (method[0] == '\0') {
        if (strcmp(id_json, "null") != 0 && !json_find_key(line, "result") &&
            !json_find_key(line, "error")) {
            rpc_error(out, id_json, -32600, "Invalid Request: missing method");
        }
    } else {
        char msg[256];
        snprintf(msg, sizeof(msg), "Method not found: %s", method);
        rpc_error(out, id_json, -32601, msg);
    }
}

int mcp_main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "--usage") == 0 || strcmp(argv[i], "-h") == 0) {
            mcp_print_usage(stdout);
            return 0;
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            g_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            g_timeout_sec = atoi(argv[++i]);
            if (g_timeout_sec < 1) g_timeout_sec = 1;
        } else {
            fprintf(stderr, "fastc mcp: unknown argument %s\n", argv[i]);
            mcp_print_usage(stderr);
            return 2;
        }
    }

    fprintf(stderr, "fastc mcp: serving on stdio (proxy), host=127.0.0.1:%d\n", g_port);

    char *line = NULL;
    size_t cap = 0;
    ssize_t nread;
    while ((nread = getline(&line, &cap, stdin)) > 0) {
        while (nread > 0 && (line[nread - 1] == '\n' || line[nread - 1] == '\r')) line[--nread] = '\0';
        if (nread == 0) continue;
        mcp_handle_line(line, stdout);
    }
    free(line);
    return 0;
}

/* ================= Direct (in-process) transport =================
 * Enabled with --mcp-stdio on the host. stdin lines are queued (never
 * executed inline — stdin may be a pipe read by the poll below); the host
 * frame loop drains the queue via mcp_stdio_poll(), executing tool calls
 * through host/cmd_core.c on the step thread. Responses go to stdout. */
#include <poll.h>
#include <fcntl.h>
#include "host_internal.h"

static int g_direct_ready = 0;

static int transport_direct(const char *packet, char *reply, size_t cap, char *errbuf, size_t ecap) {
    (void)errbuf; (void)ecap;
    /* Capture cmd_execute_packet output via a memory stream. */
    char *rbuf = NULL;
    size_t rlen = 0;
    FILE *mf = open_memstream(&rbuf, &rlen);
    if (!mf) return 0;
    FrameInput *in = &g_rt.step_in_scratch;
    InputPrev prev = g_rt.has_prev_input ? (InputPrev)&g_rt.prev_input : NULL;
    /* cmd_execute_packet takes a mutable packet copy for eval/text paths;
       packet here is const tool text — copy it. */
    char *copy = strdup(packet);
    if (!copy) { fclose(mf); free(rbuf); return 0; }
    cmd_execute_packet(copy, strlen(copy), in, prev, mf);
    free(copy);
    fclose(mf);
    if (!rbuf) rbuf = strdup("");
    snprintf(reply, cap, "%s", rbuf);
    free(rbuf);
    return 1;
}

int mcp_stdio_init(int direct) {
    (void)direct;
    int fl = fcntl(STDIN_FILENO, F_GETFL, 0);
    if (fl >= 0) fcntl(STDIN_FILENO, F_SETFL, fl | O_NONBLOCK);
    g_transport = transport_direct;
    g_direct_ready = 1;
    fprintf(stderr, "fastc mcp: direct stdio transport active (frame-loop executed)\n");
    return 0;
}

int mcp_stdio_fd(void) { return STDIN_FILENO; }

void mcp_stdio_poll(FrameInput *in_template, InputPrev prev) {
    (void)in_template; (void)prev;
    if (!g_direct_ready) return;
    static char *partial = NULL;
    static size_t partial_len = 0, partial_cap = 0;
    char chunk[8192];
    for (;;) {
        struct pollfd pfd;
        pfd.fd = STDIN_FILENO; pfd.events = POLLIN; pfd.revents = 0;
        if (poll(&pfd, 1, 0) <= 0) break;
        ssize_t r = read(STDIN_FILENO, chunk, sizeof(chunk));
        if (r <= 0) break;
        if (partial_len + (size_t)r + 1 > partial_cap) {
            partial_cap = (partial_len + (size_t)r + 1) * 2;
            partial = (char *)realloc(partial, partial_cap);
            if (!partial) return;
        }
        memcpy(partial + partial_len, chunk, (size_t)r);
        partial_len += (size_t)r;
        partial[partial_len] = '\0';
        /* Drain complete lines (MCP stdio = one JSON object per line). */
        char *nl;
        while ((nl = strchr(partial, '\n')) != NULL) {
            size_t linelen = (size_t)(nl - partial);
            while (linelen > 0 && partial[linelen - 1] == '\r') linelen--;
            partial[linelen] = '\0';
            if (linelen > 0) mcp_handle_line(partial, stdout);
            size_t rest = partial_len - ((size_t)(nl - partial) + 1);
            memmove(partial, nl + 1, rest);
            partial_len = rest;
            partial[partial_len] = '\0';
            if (rest == 0) break;
        }
        if (r < (ssize_t)sizeof(chunk)) break;
    }
}

void mcp_stdio_shutdown(void) { g_direct_ready = 0; }
