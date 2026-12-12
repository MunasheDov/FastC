#include "host_internal.h"
#include <fcntl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "marshal.h"

static int g_udp_fd = -1;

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

void ctl_write_help(FILE *out, const char *topic) {
    if (!topic || !topic[0]) {
        fprintf(out,
            "OK commands=ping,reload,step,eval,input,screenshot,dump,warnings,help\n"
            "  ping                          Check liveness, active app, gen, bounds, headless, overlay\n"
            "  reload [force]                Compile app.c (+ Marshal migrate + crash replay); skips if unchanged\n"
            "  step <N> [dt_ms]              Run N deterministic frames immediately (default dt=16.67ms)\n"
            "  eval <C snippet>              Compile & run C inside live app (st, arena, ctx, host, procs, in, out)\n"
            "  input click <x> <y>           Inject left mouse click (went_down+went_up) at window coordinates\n"
            "  input mousedown|mouseup <x> <y> Inject left mouse press / release (held state persists)\n"
            "  input scroll <dx> <dy>        Inject scroll wheel delta (also forwarded to microui)\n"
            "  input key|keydown|keyup <k>   Inject key tap, hold, or release (left,right,up,down,space,enter,esc,shift,a-z,0-9)\n"
            "  input text <str>              Inject typed runes for this frame (get_typed_runes / microui textbox)\n"
            "  --batch (client-side)         Send many newline-separated commands in ONE packet (atomic, ordered)\n"
            "  screenshot <path.png>         Render fresh frame and save PNG (or PPM if .ppm)\n"
            "  dump state [field]            Marshal print of live AppState (optional field substring filter)\n"
            "  dump input                    Marshal print of last completed FrameInput snapshot\n"
            "  dump layout [all|text|rects]  Dump microui draw commands with exact pixel coords\n"
            "  warnings                      Return latest async clang -Wall/-Wextra/-Wshadow/-Wconversion check\n"
            "  help <cmd>                    Detailed syntax and example for a single command\n"
            "END\n");
        return;
    }
    if (strcmp(topic, "reload") == 0) {
        fprintf(out, "OK cmd=reload\n  syntax: reload [force]\n  reply:  OK gen=<N> compile_ms=<ms> cached=<0|1> bounds=<0|1> state_migrated=<0|1> migrate_ms=<ms> state_bytes=<B> repro_fixed=<0|1>\n  errors: ERR compile_error ... END | ERR runtime_crash ... END\nEND\n");
    } else if (strcmp(topic, "step") == 0) {
        fprintf(out, "OK cmd=step\n  syntax: step <frames:1..600> [dt_ms:float]\n  reply:  OK steps=<N> dt_ms=<ms>\n  example: step 60 16.67\nEND\n");
    } else if (strcmp(topic, "eval") == 0) {
        fprintf(out, "OK cmd=eval\n  syntax: eval <C statements>\n  vars:   AppState *st, Arena *arena, mu_Context *ctx, const HostAPI *host, PluginProcs *procs, FrameInput *in, StrBuf *out\n  example: eval sb_cstr(out, \"score=\"); sb_s64(out, st->score);\nEND\n");
    } else if (strcmp(topic, "screenshot") == 0) {
        fprintf(out, "OK cmd=screenshot\n  syntax: screenshot <path.png|path.ppm>\n  reply:  OK path=<path> w=<w> h=<h>\n  example: screenshot /tmp/view.png\nEND\n");
    } else if (strcmp(topic, "dump") == 0) {
        fprintf(out, "OK cmd=dump\n  syntax: dump state [field] | dump input | dump layout [all|text|rects]\n  example: dump layout text\nEND\n");
    } else if (strcmp(topic, "input") == 0) {
        fprintf(out, "OK cmd=input\n  syntax: input click <x> <y> | input mousedown|mouseup <x> <y> | input scroll <dx> <dy> | input key|keydown|keyup <name> | input text <str>\n  example: input key left\nEND\n");
    } else if (strcmp(topic, "warnings") == 0) {
        fprintf(out, "OK cmd=warnings\n  syntax: warnings\n  reply:  OK gen=<N> warnings=<W> errors=<E> done=<0|1> (+ clang diagnostics) END\nEND\n");
    } else if (strcmp(topic, "ping") == 0) {
        fprintf(out, "OK cmd=ping\n  syntax: ping\n  reply:  OK pong app=<dir> gen=<N> bounds=<0|1> headless=<0|1> overlay=<0|1>\nEND\n");
    } else {
        static const char *const CMDS[] = {"ping","reload","step","eval","input","screenshot","dump","warnings","help"};
        const char *sug = platform_suggest(topic, CMDS, 9);
        fprintf(out, "ERR unknown_topic got=%s%s%s valid=ping,reload,step,eval,input,screenshot,dump,warnings,help\n",
                topic, sug ? " did_you_mean=" : "", sug ? sug : "");
    }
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

/* ---- Layout & State Dumps ---- */
static void ctl_write_layout_dump(FILE *out, mu_Context *ctx, int mode) {
    int count = 0;
    mu_Command *cmd = NULL;
    while (mu_next_command(ctx, &cmd)) {
        if ((mode == 0 && (cmd->type == MU_COMMAND_RECT || cmd->type == MU_COMMAND_TEXT || cmd->type == MU_COMMAND_CLIP)) ||
            (mode == 1 && cmd->type == MU_COMMAND_TEXT) ||
            (mode == 2 && cmd->type == MU_COMMAND_RECT)) count++;
    }
    fprintf(out, "OK commands=%d\n", count);
    cmd = NULL;
    while (mu_next_command(ctx, &cmd)) {
        if (cmd->type == MU_COMMAND_CLIP && mode == 0) {
            mu_Rect r = cmd->clip.rect;
            fprintf(out, "CLIP %d %d %d %d\n", r.x, r.y, r.w, r.h);
        } else if (cmd->type == MU_COMMAND_RECT && (mode == 0 || mode == 2)) {
            mu_Rect r = cmd->rect.rect;
            mu_Color c = cmd->rect.color;
            fprintf(out, "RECT %d %d %d %d rgba=%u,%u,%u,%u\n", r.x, r.y, r.w, r.h, c.r, c.g, c.b, c.a);
        } else if (cmd->type == MU_COMMAND_TEXT && (mode == 0 || mode == 1)) {
            fprintf(out, "TEXT %d %d font=%lu \"%s\"\n",
                    cmd->text.pos.x, cmd->text.pos.y, (unsigned long)(usize)cmd->text.font, cmd->text.str);
        }
    }
    fprintf(out, "END\n");
}

static void ctl_write_state_dump(FILE *out, const char *schema, const void *state, const char *field_filter) {
    if (!schema || !state) {
        fprintf(out, "ERR no_state\n");
        return;
    }
    MarshalHandleHeader *from = marshal_parser_from_c_code((char *)schema, 0, TRUE);
    MarshalHandleHeader *to   = marshal_parser_from_c_code((char *)schema, 0, FALSE);
    if (!from || !to) {
        if (from) marshal_handle_free(from);
        if (to)   marshal_handle_free(to);
        fprintf(out, "ERR marshal_parse_failed\n");
        return;
    }
    void *cache = marshal_transform_create(from, to, TRUE, FALSE);
    if (!cache || !marshal_transform(cache, from, to, (uint8 *)state, NULL)) {
        if (cache) marshal_transform_destroy(cache);
        marshal_handle_free(from);
        marshal_handle_free(to);
        fprintf(out, "ERR marshal_transform_failed\n");
        return;
    }
    marshal_transform_destroy(cache);
    marshal_handle_free(from);

    if (field_filter && field_filter[0]) {
        char *full_buf = NULL;
        size_t full_len = 0;
        FILE *tmp = open_memstream(&full_buf, &full_len);
        if (tmp) {
            marshal_print(to, tmp, FALSE);
            fclose(tmp);
            fprintf(out, "OK filter=%s\n", field_filter);
            int matched = 0;
            char *p = full_buf;
            while (p && *p) {
                char *nl = strchr(p, '\n');
                if (nl) *nl = '\0';
                if (strstr(p, field_filter) != NULL) {
                    fprintf(out, "%s\n", p);
                    matched++;
                }
                if (!nl) break;
                p = nl + 1;
            }
            if (matched == 0) fprintf(out, "(no matching field)\n");
            fprintf(out, "END\n");
            free(full_buf);
        } else {
            fprintf(out, "ERR memstream_failed\n");
        }
    } else {
        fprintf(out, "OK\n");
        marshal_print(to, out, FALSE);
        fprintf(out, "END\n");
    }
    marshal_handle_free(to);
}

/* ---- Main UDP Poll & Dispatch ---- */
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

        /* Binary Marshal packet: first byte == 0x01 */
        if ((unsigned char)pkt_buf[0] == 0x01 && n > 1) {
            MarshalHandleHeader mh;
            if (marshal_handle_create_static(&mh, (uint8 *)(pkt_buf + 1), (size_t)(n - 1), MARSHAL_VL_VERIFY)) {
                MarshalHandleHeader *to = marshal_parser_from_c_code(g_rt.state_schema, 0, TRUE);
                void *cache = to ? marshal_transform_create(&mh, to, FALSE, TRUE) : NULL;
                if (cache && marshal_transform(cache, &mh, to, NULL, (uint8 *)g_rt.app_state)) {
                    g_rt.force_redraw = 1;
                    fprintf(cfp, "OK marshal_applied bytes=%ld\n", (long)(n - 1));
                } else {
                    fprintf(cfp, "ERR marshal_apply_failed\n");
                }
                if (cache) marshal_transform_destroy(cache);
                if (to)    marshal_handle_free(to);
            } else {
                fprintf(cfp, "ERR marshal_invalid_packet\n");
            }
        } else if (strncmp(pkt_buf, "eval ", 5) == 0 || strncmp(pkt_buf, "eval\n", 5) == 0) {
#ifdef USE_LIBTCC_JIT
            in_template->screen_w = g_rt.win_w;
            in_template->screen_h = g_rt.win_h;
            in_template->mouse_x = g_rt.mouse_pos.x;
            in_template->mouse_y = g_rt.mouse_pos.y;
            jit_eval_c_snippet(pkt_buf + 5, cfp, in_template, prev);
            g_rt.force_redraw = 1;
#else
            fprintf(cfp, "ERR jit_disabled\n");
#endif
        } else {
            char *saveptr = NULL;
            char *cmd_line = strtok_r(pkt_buf, "\r\n", &saveptr);
            while (cmd_line) {
                if (strcmp(cmd_line, "ping") == 0) {
                    fprintf(cfp, "OK pong app=%s gen=%d bounds=%d headless=%d overlay=%d\n",
                            g_rt.app_dir, g_rt.active_gen, g_rt.use_bounds, g_rt.headless, g_rt.overlay.active);
                } else if (strcmp(cmd_line, "help") == 0 || strcmp(cmd_line, "usage") == 0) {
                    ctl_write_help(cfp, NULL);
                } else if (strncmp(cmd_line, "help ", 5) == 0) {
                    ctl_write_help(cfp, cmd_line + 5);
                } else if (strcmp(cmd_line, "warnings") == 0) {
                    pthread_mutex_lock(&g_rt.clang_mu);
                    fprintf(cfp, "OK gen=%d warnings=%d errors=%d done=%d\n",
                            g_rt.clang_gen, g_rt.clang_warns, g_rt.clang_errs, g_rt.clang_done);
                    if (g_rt.clang_sample[0]) fputs(g_rt.clang_sample, cfp);
                    fprintf(cfp, "END\n");
                    pthread_mutex_unlock(&g_rt.clang_mu);
                } else if (strcmp(cmd_line, "dump layout") == 0 || strcmp(cmd_line, "dump layout all") == 0) {
                    ctl_write_layout_dump(cfp, &g_rt.mu_ctx, 0);
                } else if (strcmp(cmd_line, "dump layout text") == 0) {
                    ctl_write_layout_dump(cfp, &g_rt.mu_ctx, 1);
                } else if (strcmp(cmd_line, "dump layout rects") == 0) {
                    ctl_write_layout_dump(cfp, &g_rt.mu_ctx, 2);
                } else if (strcmp(cmd_line, "dump state") == 0) {
                    ctl_write_state_dump(cfp, g_rt.state_schema, g_rt.app_state, NULL);
                } else if (strncmp(cmd_line, "dump state ", 11) == 0) {
                    ctl_write_state_dump(cfp, g_rt.state_schema, g_rt.app_state, cmd_line + 11);
                } else if (strncmp(cmd_line, "step ", 5) == 0 || strcmp(cmd_line, "step") == 0) {
                    int steps = 1;
                    float dt_ms = 16.6667f;
                    if (cmd_line[4] == ' ') {
                        int got = sscanf(cmd_line + 5, "%d %f", &steps, &dt_ms);
                        if (got < 1) {
                            fprintf(cfp, "ERR bad_args cmd=step expected=\"step <frames:1..600> [dt_ms:float]\"\n");
                            steps = 0;
                        }
                    }
                    if (steps > 0) {
                        if (steps > 600) steps = 600;
                        if (dt_ms <= 0.0f) dt_ms = 16.6667f;
                        int crashed = 0;
                        FrameOutput last_out;
                        memset(&last_out, 0, sizeof(last_out));
                        for (int si = 0; si < steps; si++) {
                            FrameInput sin;
                            memset(&sin, 0, sizeof(sin));
                            input_prefill_frame(&sin, dt_ms * 0.001f);
                            InputPrev sprev = g_rt.has_prev_input ? (InputPrev)&g_rt.prev_input : NULL;
                            last_out = jit_safe_step(sin, sprev, &crashed);
                            input_commit_frame(&sin);
                            if (crashed) break;
                        }
                        if (last_out.did_draw && !g_rt.headless) {
                            backend_present(&g_rt.mu_ctx, &last_out, g_rt.mouse_pos, g_rt.win_w, g_rt.win_h);
                        }
                        g_rt.force_redraw = 1;
                        if (crashed) {
                            fprintf(cfp, "ERR runtime_crash gen=%d rolled_back_to=%d loc=%s:%d msg=%s\n",
                                    g_rt.overlay.failed_gen, g_rt.overlay.kept_gen,
                                    g_rt.overlay.src_file[0] ? g_rt.overlay.src_file : "?",
                                    g_rt.overlay.src_line, g_rt.overlay.summary);
                        } else {
                            fprintf(cfp, "OK steps=%d dt_ms=%.2f\n", steps, dt_ms);
                        }
                    }
                } else if (strncmp(cmd_line, "input mousedown ", 16) == 0) {
                    int cx = 0, cy = 0;
                    if (sscanf(cmd_line + 16, "%d %d", &cx, &cy) == 2) {
                        g_rt.mouse_pos.x = (float)cx;
                        g_rt.mouse_pos.y = (float)cy;
                        mu_input_mousemove(&g_rt.mu_ctx, cx, cy);
                        mu_input_mousedown(&g_rt.mu_ctx, cx, cy, MU_MOUSE_LEFT);
                        if ((g_rt.held_mouse & (1u << MOUSE_BUTTON_LEFT)) == 0)
                            g_rt.pending_mouse_down |= (1u << MOUSE_BUTTON_LEFT);
                        g_rt.held_mouse |= (1u << MOUSE_BUTTON_LEFT);
                        g_rt.force_redraw = 1;
                        fprintf(cfp, "OK mousedown=%d,%d\n", cx, cy);
                    } else {
                        fprintf(cfp, "ERR bad_args cmd=input_mousedown expected=\"input mousedown <x:int> <y:int>\" hint=\"help input\"\n");
                    }
                } else if (strncmp(cmd_line, "input mouseup ", 14) == 0) {
                    int cx = 0, cy = 0;
                    if (sscanf(cmd_line + 14, "%d %d", &cx, &cy) == 2) {
                        g_rt.mouse_pos.x = (float)cx;
                        g_rt.mouse_pos.y = (float)cy;
                        mu_input_mousemove(&g_rt.mu_ctx, cx, cy);
                        mu_input_mouseup(&g_rt.mu_ctx, cx, cy, MU_MOUSE_LEFT);
                        if ((g_rt.held_mouse & (1u << MOUSE_BUTTON_LEFT)) != 0)
                            g_rt.pending_mouse_up |= (1u << MOUSE_BUTTON_LEFT);
                        g_rt.held_mouse &= ~(1u << MOUSE_BUTTON_LEFT);
                        g_rt.force_redraw = 1;
                        fprintf(cfp, "OK mouseup=%d,%d\n", cx, cy);
                    } else {
                        fprintf(cfp, "ERR bad_args cmd=input_mouseup expected=\"input mouseup <x:int> <y:int>\" hint=\"help input\"\n");
                    }
                } else if (strncmp(cmd_line, "input click ", 12) == 0) {
                    int cx = 0, cy = 0;
                    if (sscanf(cmd_line + 12, "%d %d", &cx, &cy) == 2) {
                        g_rt.mouse_pos.x = (float)cx;
                        g_rt.mouse_pos.y = (float)cy;
                        mu_input_mousemove(&g_rt.mu_ctx, cx, cy);
                        mu_input_mousedown(&g_rt.mu_ctx, cx, cy, MU_MOUSE_LEFT);
                        mu_input_mouseup(&g_rt.mu_ctx, cx, cy, MU_MOUSE_LEFT);
                        g_rt.pending_mouse_down |= (1u << MOUSE_BUTTON_LEFT);
                        g_rt.pending_mouse_up |= (1u << MOUSE_BUTTON_LEFT);
                        g_rt.force_redraw = 1;
                        fprintf(cfp, "OK click=%d,%d\n", cx, cy);
                    } else {
                        fprintf(cfp, "ERR bad_args cmd=input_click expected=\"input click <x:int> <y:int>\" hint=\"help input\"\n");
                    }
                } else if (strncmp(cmd_line, "input scroll ", 13) == 0) {
                    float sx = 0, sy = 0;
                    if (sscanf(cmd_line + 13, "%f %f", &sx, &sy) == 2) {
                        g_rt.pending_wheel_x += sx;
                        g_rt.pending_wheel_y += sy;
                        g_rt.force_redraw = 1;
                        fprintf(cfp, "OK scroll=%.1f,%.1f\n", sx, sy);
                    } else {
                        fprintf(cfp, "ERR bad_args cmd=input_scroll expected=\"input scroll <dx:float> <dy:float>\" hint=\"help input\"\n");
                    }
                } else if (strncmp(cmd_line, "input key ", 10) == 0) {
                    char kname[32] = "";
                    if (sscanf(cmd_line + 10, "%31s", kname) == 1) {
                        int kc = platform_keyname_to_keycode(kname);
                        if (kc != KEY_NONE) {
                            platform_key_mask_set(g_rt.pending_keys_down, kc);
                            g_rt.force_redraw = 1;
                            fprintf(cfp, "OK key=%s code=%d\n", kname, kc);
                        } else {
                            fprintf(cfp, "ERR unknown_key got=%s valid=left,right,up,down,space,enter,esc,backspace,tab,shift,ctrl,alt,a-z,0-9\n", kname);
                        }
                    } else {
                        fprintf(cfp, "ERR bad_args cmd=input_key expected=\"input key <name>\" hint=\"help input\"\n");
                    }
                } else if (strncmp(cmd_line, "input keydown ", 14) == 0) {
                    char kname[32] = "";
                    if (sscanf(cmd_line + 14, "%31s", kname) == 1) {
                        int kc = platform_keyname_to_keycode(kname);
                        if (kc != KEY_NONE) {
                            if (!platform_key_mask_get(g_rt.held_keys, kc))
                                platform_key_mask_set(g_rt.pending_keys_down, kc);
                            platform_key_mask_set(g_rt.held_keys, kc);
                            g_rt.force_redraw = 1;
                            fprintf(cfp, "OK keydown=%s code=%d\n", kname, kc);
                        } else {
                            fprintf(cfp, "ERR unknown_key got=%s\n", kname);
                        }
                    } else {
                        fprintf(cfp, "ERR bad_args cmd=input_keydown expected=\"input keydown <name>\"\n");
                    }
                } else if (strncmp(cmd_line, "input keyup ", 12) == 0) {
                    char kname[32] = "";
                    if (sscanf(cmd_line + 12, "%31s", kname) == 1) {
                        int kc = platform_keyname_to_keycode(kname);
                        if (kc != KEY_NONE) {
                            if (platform_key_mask_get(g_rt.held_keys, kc))
                                platform_key_mask_set(g_rt.pending_keys_up, kc);
                            platform_key_mask_clear(g_rt.held_keys, kc);
                            g_rt.force_redraw = 1;
                            fprintf(cfp, "OK keyup=%s code=%d\n", kname, kc);
                        } else {
                            fprintf(cfp, "ERR unknown_key got=%s\n", kname);
                        }
                    } else {
                        fprintf(cfp, "ERR bad_args cmd=input_keyup expected=\"input keyup <name>\"\n");
                    }
                } else if (strncmp(cmd_line, "input text ", 11) == 0) {
                    const char *txt = cmd_line + 11;
                    int tlen = (int)strlen(txt);
                    U32 room = (U32)HOST_TEXT_INPUT_MAX - g_rt.pending_text_len;
                    U32 n = Min((U32)tlen, room);
                    if (n > 0) {
                        memcpy(g_rt.pending_text + g_rt.pending_text_len, txt, n);
                        g_rt.pending_text_len += n;
                    }
                    char nbuf[HOST_TEXT_INPUT_MAX + 1];
                    memcpy(nbuf, txt, n);
                    nbuf[n] = '\0';
                    if (n > 0) mu_input_text(&g_rt.mu_ctx, nbuf);
                    g_rt.force_redraw = 1;
                    fprintf(cfp, "OK text_len=%u queued=%u\n", (unsigned)tlen, (unsigned)n);
                } else if (strcmp(cmd_line, "dump input") == 0 || strncmp(cmd_line, "dump input ", 11) == 0) {
                    char *schema = input_schema_for_marshal();
                    if (!schema || !input_schema_layout_matches((unsigned)sizeof(FrameInput))) {
                        fprintf(cfp, "ERR input_layout_mismatch packed=%u c=%u\n",
                                schema ? input_schema_packed_size() : 0u, (unsigned)sizeof(FrameInput));
                    } else {
                        const char *filter = (cmd_line[10] == ' ') ? cmd_line + 11 : NULL;
                        ctl_write_state_dump(cfp, schema,
                                             g_rt.has_prev_input ? (const void *)&g_rt.prev_input
                                                                 : (const void *)in_template, filter);
                    }
                    free(schema);
                } else if (strncmp(cmd_line, "screenshot ", 11) == 0) {
                    const char *out_path = cmd_line + 11;
                    FrameInput sin;
                    memset(&sin, 0, sizeof(sin));
                    input_prefill_frame(&sin, g_rt.has_prev_input ? g_rt.prev_input.dt : 0.016f);
                    InputPrev sprev = g_rt.has_prev_input ? (InputPrev)&g_rt.prev_input : NULL;
                    sin.has_events = 1;
                    int crashed = 0;
                    FrameOutput sout = jit_safe_step(sin, sprev, &crashed);
                    input_commit_frame(&sin);
                    if (sout.did_draw) {
                        backend_present(&g_rt.mu_ctx, &sout, g_rt.mouse_pos, g_rt.win_w, g_rt.win_h);
                    }
                    if (backend_save_screenshot(out_path, g_rt.win_w, g_rt.win_h)) {
                        fprintf(cfp, "OK path=%s w=%d h=%d\n", out_path, g_rt.win_w, g_rt.win_h);
                    } else {
                        fprintf(cfp, "ERR screenshot_failed path=%s%s\n", out_path,
                                g_rt.headless ? " reason=headless_no_gl" : "");
                    }
                } else if (strcmp(cmd_line, "reload") == 0 || strcmp(cmd_line, "reload force") == 0) {
#ifdef USE_LIBTCC_JIT
                    int force = (strcmp(cmd_line, "reload force") == 0);
                    int cached = 0, crashed = 0, repro_fixed = 0, migrated = 0;
                    double compile_ms = 0.0, migrate_ms = 0.0;
                    if (jit_reload_app(force, &cached, &crashed, &repro_fixed, &migrated, &compile_ms, &migrate_ms)) {
                        if (!crashed) {
                            fprintf(cfp, "OK gen=%d compile_ms=%.2f cached=%d bounds=%d state_migrated=%d migrate_ms=%.2f state_bytes=%lu repro_fixed=%d\n",
                                    g_rt.active_gen, compile_ms, cached, g_rt.use_bounds, migrated, migrate_ms,
                                    (unsigned long)g_rt.app_state_sz, repro_fixed);
                        } else {
                            fprintf(cfp, "ERR runtime_crash gen=%d rolled_back_to=%d loc=%s:%d msg=%s\n",
                                    g_rt.overlay.failed_gen, g_rt.overlay.kept_gen,
                                    g_rt.overlay.src_file[0] ? g_rt.overlay.src_file : "?",
                                    g_rt.overlay.src_line, g_rt.overlay.summary);
                            for (int bi = 0; bi < g_rt.overlay.bt_count; bi++) fprintf(cfp, "  %s\n", g_rt.overlay.bt_lines[bi]);
                            fprintf(cfp, "END\n");
                        }
                    } else {
                        fprintf(cfp, "ERR compile_error gen=%d kept_gen=%d loc=%s:%d\n",
                                jit_total_gens() + 1, g_rt.active_gen,
                                g_rt.overlay.src_file[0] ? g_rt.overlay.src_file : "?", g_rt.overlay.src_line);
                        for (int bi = 0; bi < g_rt.overlay.bt_count; bi++) fprintf(cfp, "  %s\n", g_rt.overlay.bt_lines[bi]);
                        fprintf(cfp, "END\n");
                    }
#else
                    fprintf(cfp, "ERR jit_disabled\n");
#endif
                } else {
                    static const char *const CMDS[] = {"ping","reload","step","eval","input","screenshot","dump","warnings","help"};
                    char first_tok[64] = "";
                    sscanf(cmd_line, "%63s", first_tok);
                    const char *sug = platform_suggest(first_tok, CMDS, 9);
                    fprintf(cfp, "ERR unknown_cmd got=%s%s%s valid=ping,reload,step,eval,input,screenshot,dump,warnings,help hint=\"help\"\n",
                            first_tok, sug ? " did_you_mean=" : "", sug ? sug : "");
                }
                cmd_line = strtok_r(NULL, "\r\n", &saveptr);
            }
        }
        fclose(cfp);
        if (reply_buf) {
            udp_reply_str(&peer, peer_len, reply_buf, reply_len);
            free(reply_buf);
        }
        peer_len = sizeof(peer);
    }
}
