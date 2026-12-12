/*
 * fastc mcp - stdio MCP server (direct, in-process transport).
 *
 * Two entry points, one protocol:
 *   bin/fastc mcp             standalone stdio server (no host; tools that
 *                             need a live app return isError guidance)
 *   bin/fastc --mcp-stdio     host-integrated: stdin lines execute on the
 *                             frame loop via host/cmd_core.c (preferred)
 *
 * Speaks newline-delimited JSON-RPC 2.0 (MCP stdio transport): one JSON
 * object per line on stdin, one per line on stdout. Diagnostics -> stderr.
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

#define MCP_SERVER_NAME "fastc"
#define MCP_SERVER_VERSION "1.0.0"
#define MCP_PROTOCOL_FALLBACK "2024-11-05"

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

/* Transport callback: how a tool call reaches command execution.
   Standalone (no host): always errors with guidance. Direct mode
   (--mcp-stdio on the host) swaps in transport_direct (see below). */
typedef int (*McpTransportFn)(const char *packet, char *reply, size_t cap,
                              char *errbuf, size_t ecap);

static int transport_nohost(const char *packet, char *reply, size_t cap, char *errbuf, size_t ecap) {
    (void)packet; (void)reply; (void)cap;
    snprintf(errbuf, ecap,
             "ERR no FastC host attached to this MCP server (launch the host with --mcp-stdio)");
    return 0;
}

static McpTransportFn g_transport = transport_nohost;

/* Forward one command packet; on failure fill errbuf and return 0. */
static int host_call(const char *packet, char *reply, size_t cap, char *errbuf, size_t ecap) {
    return g_transport(packet, reply, cap, errbuf, ecap);
}

/* ---- Tools ---- */
static void send_tools_list(FILE *fp, const char *id_json) {
    fprintf(fp,
        "{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":{\"tools\":["
        "{\"name\":\"ping\",\"description\":\"Ping the running FastC host (app, gen, bounds, headless, overlay).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
        "{\"name\":\"reload\",\"description\":\"Hot-reload the app plugin (JIT compile + Marshal migrate + crash replay).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"force\":{\"type\":\"boolean\",\"description\":\"Force recompile even if unchanged.\"}}}},"
        "{\"name\":\"step\",\"description\":\"Run N deterministic frames immediately (no sleep races).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"frames\":{\"type\":\"integer\",\"description\":\"Frames to run (1..6000; fast replay).\"},\"dt_ms\":{\"type\":\"number\",\"description\":\"Frame dt in ms (default 16.67).\"}},\"required\":[\"frames\"]}},"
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
        "{\"name\":\"batch\",\"description\":\"Send several newline-separated ctl commands as ONE atomic packet (eval not allowed inside).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"commands\":{\"type\":\"string\",\"description\":\"Newline-separated ctl commands.\"}},\"required\":[\"commands\"]}},"
        "{\"name\":\"status\",\"description\":\"Lifecycle snapshot: phase, split/guest liveness, gen, overlay, history depth.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
        "{\"name\":\"guest_kill\",\"description\":\"Terminate the Guest subprocess (split mode). Host stays up.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"grace_ms\":{\"type\":\"integer\",\"description\":\"SIGTERM grace before SIGKILL (default 200).\"}}}}},"
        "{\"name\":\"guest_restart\",\"description\":\"Kill + respawn Guest, replaying input history (noreplay=1 skips).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"noreplay\":{\"type\":\"boolean\"}}}}},"
        "{\"name\":\"host_stop\",\"description\":\"Graceful host shutdown (replies, then exits). Rare: only when work is done.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
        "{\"name\":\"host_kill\",\"description\":\"Emergency immediate host exit, no cleanup. Last resort.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
        "{\"name\":\"audio_stats\",\"description\":\"Audio introspection: backend, pushed/dropped/clips, peak/RMS + 32-band spectrum. Works headless (null backend still analyzes).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
        "{\"name\":\"audio_tone\",\"description\":\"Play a test tone (sine blip) through the audio path.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"freq_hz\":{\"type\":\"number\",\"default\":440},\"duration_ms\":{\"type\":\"integer\",\"default\":250},\"volume\":{\"type\":\"number\",\"default\":0.5}}}},"
        "{\"name\":\"audio_dump_wav\",\"description\":\"Dump last ~2s of mixed output as WAV (offline check with sox/python).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\",\"description\":\"Output .wav path.\"}},\"required\":[\"path\"]}},"
        "{\"name\":\"probe_set\",\"description\":\"Upload a read-only probe (C statements; return nonzero to record a hit). Fires after every step; hits land in the status log.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"slot\":{\"type\":\"integer\",\"description\":\"Slot 0..7.\"},\"code\":{\"type\":\"string\",\"description\":\"Probe body; use st/in/prev/out. Return 1 on hit.\"},\"max_hits\":{\"type\":\"integer\",\"description\":\"Auto-disable after N hits (0=unlimited).\"}},\"required\":[\"slot\",\"code\"]}},"
        "{\"name\":\"probe_list\",\"description\":\"List probe slots, hit counts, and last hit text.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
        "{\"name\":\"probe_clear\",\"description\":\"Clear one probe slot (or all when slot omitted).\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"slot\":{\"type\":\"integer\"}}}}" 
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
    } else if (strcmp(tool, "probe_set") == 0) {
        long slot = -1, max_hits = 0;
        char code[8192] = "";
        if (!json_get_long(params, "slot", &slot) || !json_get_string(params, "code", code, sizeof(code)) || !code[0]) {
            tool_text_result(fp, id_json, "ERR probe_set needs slot (0..7) and code", 1);
            return;
        }
        json_get_long(params, "max_hits", &max_hits);
        for (char *q = code; *q; q++) if (*q == '\n') *q = ' ';
        snprintf(packet, sizeof(packet), "probe set %ld %ld %s", slot, max_hits, code);
    } else if (strcmp(tool, "probe_list") == 0) {
        snprintf(packet, sizeof(packet), "probe list");
    } else if (strcmp(tool, "probe_clear") == 0) {
        long slot = -1;
        if (json_get_long(params, "slot", &slot)) snprintf(packet, sizeof(packet), "probe clear %ld", slot);
        else snprintf(packet, sizeof(packet), "probe clear");
    } else if (strcmp(tool, "status") == 0) {
        snprintf(packet, sizeof(packet), "status");
    } else if (strcmp(tool, "guest_kill") == 0) {
        long grace = 200;
        json_get_long(params, "grace_ms", &grace);
        snprintf(packet, sizeof(packet), "guest_kill %ld", grace);
    } else if (strcmp(tool, "guest_restart") == 0) {
        int nr = 0;
        json_get_bool(params, "noreplay", &nr);
        snprintf(packet, sizeof(packet), nr ? "guest_restart noreplay" : "guest_restart");
    } else if (strcmp(tool, "host_stop") == 0) {
        snprintf(packet, sizeof(packet), "host_stop");
    } else if (strcmp(tool, "host_kill") == 0) {
        snprintf(packet, sizeof(packet), "host_kill");
    } else if (strcmp(tool, "audio_stats") == 0) {
        snprintf(packet, sizeof(packet), "audio_stats");
    } else if (strcmp(tool, "audio_tone") == 0) {
        double f = 440.0, v = 0.5; long ms = 250;
        json_get_double(params, "freq_hz", &f);
        json_get_long(params, "duration_ms", &ms);
        json_get_double(params, "volume", &v);
        snprintf(packet, sizeof(packet), "audio_tone %.1f %ld %.3f", f, ms, v);
    } else if (strcmp(tool, "audio_dump_wav") == 0) {
        char path[1024] = "";
        if (!json_get_string(params, "path", path, sizeof(path)) || !path[0]) {
            tool_text_result(fp, id_json, "ERR missing required string argument: path", 1);
            return;
        }
        snprintf(packet, sizeof(packet), "audio_dump %s", path);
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

/* Handle one JSON-RPC request line; writes any response to `out`.
   Shared by proxy mode (blocking stdin loop) and direct mode (queued). */
static void mcp_handle_line(char *line, FILE *out) {
    char id_json[256];
    json_get_id(line, id_json, sizeof(id_json));

    char method[128] = "";
    json_get_string(line, "method", method, sizeof(method));

    if (strcmp(method, "initialize") == 0) {
        /* Negotiate: echo the client's version only when known/supported,
           else fall back. Some strict clients reject unknown echoes. */
        char proto[64] = MCP_PROTOCOL_FALLBACK;
        char want[64] = "";
        const char *pp = json_find_key(line, "protocolVersion");
        if (pp) {
            json_skip_ws(&pp);
            if (*pp == '"') {
                json_get_string(line, "protocolVersion", want, sizeof(want));
                if (strcmp(want, "2024-11-05") == 0 || strcmp(want, "2025-03-26") == 0 ||
                    strcmp(want, "2025-06-18") == 0 || strcmp(want, "2025-11-25") == 0) {
                    snprintf(proto, sizeof(proto), "%s", want);
                }
            }
        }
        fprintf(out,
            "{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":{"
            "\"protocolVersion\":\"%s\","
            "\"capabilities\":{\"tools\":{\"listChanged\":false}},"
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

/* Standalone entry point removed in the UDP-strip cleanup: the only
   supported MCP mode is host-integrated (--mcp-stdio). This stub keeps
   old launch lines failing loudly with guidance instead of silently. */
int mcp_main(int argc, char **argv) {
    (void)argc; (void)argv;
    fprintf(stderr,
        "fastc mcp: standalone mode removed; launch the host with --mcp-stdio\n"
        "  ./bin/fastc --app apps/<name> --mcp-stdio\n");
    return 2;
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

/* ---- Comms thread: reads stdin, answers status-class locally from the
   atomic snapshot, queues everything else for the frame loop. The frame
   loop (mcp_stdio_poll) drains the queue and executes via cmd_core, so
   only ONE thread ever touches PlatformRuntime. stdout writes are
   serialized by g_out_mu (reader-thread fast replies vs loop replies). */
#include <pthread.h>
static pthread_mutex_t g_out_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_q_mu = PTHREAD_MUTEX_INITIALIZER;
#define MCP_QUEUE_MAX 64
static char *g_queue[MCP_QUEUE_MAX];
static int g_q_head = 0, g_q_tail = 0, g_q_count = 0;
static volatile int g_reader_stop = 0;
static pthread_t g_reader_thr;
static int g_reader_started = 0;

/* Fast-path: can this line be answered without the frame loop?
   initialize/notifications/ping/tools/list + tools/call ping/status. */
static int mcp_try_fast_reply(char *line) {
    char method[128] = "";
    json_get_string(line, "method", method, sizeof(method));
    char id_json[256];
    json_get_id(line, id_json, sizeof(id_json));

    /* Build reply into a memory stream, then single locked write. */
    char *rbuf = NULL; size_t rlen = 0;
    FILE *mf = open_memstream(&rbuf, &rlen);
    if (!mf) return 0;

    if (strcmp(method, "initialize") == 0 || strcmp(method, "ping") == 0 ||
        strcmp(method, "tools/list") == 0 ||
        strncmp(method, "notifications/", 14) == 0) {
        mcp_handle_line(line, mf);
    } else if (strcmp(method, "tools/call") == 0) {
        char tname[96] = "";
        json_get_string(line, "name", tname, sizeof(tname));
        if (strcmp(tname, "ping") == 0 || strcmp(tname, "status") == 0 ||
            strcmp(tname, "fastc_ping") == 0 || strcmp(tname, "fastc_status") == 0) {
            /* Answer from the atomic snapshot — safe while loop is wedged. */
            int phase = __atomic_load_n(&g_rt.snap_phase, __ATOMIC_RELAXED);
            int gen = __atomic_load_n(&g_rt.snap_gen, __ATOMIC_RELAXED);
            int ov = __atomic_load_n(&g_rt.snap_overlay, __ATOMIC_RELAXED);
            int alive = __atomic_load_n(&g_rt.snap_guest_alive, __ATOMIC_RELAXED);
            uint64 frame = __atomic_load_n(&g_rt.snap_frame, __ATOMIC_RELAXED);
            U64 now = platform_now_ns();
            U64 since = __atomic_load_n(&g_rt.snap_phase_since_ns, __ATOMIC_RELAXED);
            double age_ms = since ? (double)(now - since) / 1e6 : 0.0;
            const char *phases[] = { "running", "stepping", "guest_dead", "overlay" };
            char text[1024];
            if (tname[0] == 'f') { /* legacy fastc_ prefix */ }
            if (strstr(tname, "status")) {
                snprintf(text, sizeof(text),
                         "OK phase=%s app=%s split=%d guest_alive=%d gen=%d overlay=%d frame=%llu phase_age_ms=%.1f headless=%d bounds=%d stopping=%d mcp_stdio=1\n",
                         phases[phase & 3], g_rt.app_dir, g_rt.split_mode, alive, gen, ov,
                         (unsigned long long)frame, age_ms, g_rt.headless, g_rt.use_bounds,
                         g_rt.host_stop_requested);
            } else {
                snprintf(text, sizeof(text),
                         "OK pong app=%s gen=%d bounds=%d headless=%d overlay=%d (comms-thread)\n",
                         g_rt.app_dir, gen, g_rt.use_bounds, g_rt.headless, ov);
            }
            tool_text_result(mf, id_json, text, 0);
        } else {
            fclose(mf); free(rbuf);
            return 0; /* needs frame loop */
        }
    } else {
        fclose(mf); free(rbuf);
        return 0; /* unknown/notification: queue it (handle_line replies) */
    }
    fclose(mf);
    if (rbuf && rlen > 0) {
        /* rbuf lines already end with \n */
        pthread_mutex_lock(&g_out_mu);
        fwrite(rbuf, 1, rlen, stdout);
        fflush(stdout);
        pthread_mutex_unlock(&g_out_mu);
    }
    free(rbuf);
    return 1;
}

static void *mcp_reader_main(void *arg) {
    (void)arg;
    char *line = NULL;
    size_t cap = 0;
    ssize_t nread;
    while (!g_reader_stop && (nread = getline(&line, &cap, stdin)) > 0) {
        while (nread > 0 && (line[nread - 1] == '\n' || line[nread - 1] == '\r')) line[--nread] = '\0';
        if (nread == 0) continue;
        if (mcp_try_fast_reply(line)) continue;
        pthread_mutex_lock(&g_q_mu);
        if (g_q_count < MCP_QUEUE_MAX) {
            g_queue[g_q_tail] = strdup(line);
            g_q_tail = (g_q_tail + 1) % MCP_QUEUE_MAX;
            g_q_count++;
        }
        pthread_mutex_unlock(&g_q_mu);
    }
    free(line);
    return NULL;
}

int mcp_stdio_init(int direct) {
    (void)direct;
    /* NOTE: stdin stays BLOCKING now (reader thread owns it). */
    g_transport = transport_direct;
    g_direct_ready = 1;
    g_reader_stop = 0;
    if (pthread_create(&g_reader_thr, NULL, mcp_reader_main, NULL) == 0) {
        pthread_detach(g_reader_thr);
        g_reader_started = 1;
    }
    fprintf(stderr, "fastc mcp: direct stdio transport active (comms thread + frame-loop queue)\n");
    return 0;
}

int mcp_stdio_fd(void) { return STDIN_FILENO; }

void mcp_stdio_poll(FrameInput *in_template, InputPrev prev) {
    (void)in_template; (void)prev;
    if (!g_direct_ready) return;
    for (;;) {
        char *line = NULL;
        pthread_mutex_lock(&g_q_mu);
        if (g_q_count > 0) {
            line = g_queue[g_q_head];
            g_queue[g_q_head] = NULL;
            g_q_head = (g_q_head + 1) % MCP_QUEUE_MAX;
            g_q_count--;
        }
        pthread_mutex_unlock(&g_q_mu);
        if (!line) break;
        /* Execute under out lock so replies never interleave with fast-path. */
        char *rbuf = NULL; size_t rlen = 0;
        FILE *mf = open_memstream(&rbuf, &rlen);
        if (mf) {
            mcp_handle_line(line, mf);
            fclose(mf);
            if (rbuf && rlen > 0) {
                pthread_mutex_lock(&g_out_mu);
                fwrite(rbuf, 1, rlen, stdout);
                fflush(stdout);
                pthread_mutex_unlock(&g_out_mu);
            }
            free(rbuf);
        }
        free(line);
    }
}

void mcp_stdio_shutdown(void) {
    g_direct_ready = 0;
    g_reader_stop = 1;
    /* Reader thread is detached and blocked in getline; process exit
       reclaims it. Drain queue best-effort. */
    if (g_reader_started) { /* no join: host is exiting anyway */ }
}
