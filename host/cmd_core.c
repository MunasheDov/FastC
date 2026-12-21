/*
 * cmd_core.c - Transport-agnostic command execution (the internal API).
 *
 * Every control surface funnels here:
 *   - MCP stdio tools          (mcp/main.c, in-process direct transport)
 *   - future transports        (add an adapter; do not touch dispatch; UDP removed 2026-12)
 *
 * Packet framing (dispatched by cmd_execute_packet):
 *   newline-separated     -> cmd_execute_line per line (batch = many lines)
 *
 * All execution happens on the caller's thread (the host frame loop for
 * live traffic), preserving the single-writer invariant over PlatformRuntime.
 */

#include "host_internal.h"
#include "os.h"
#include "recorder.h"
#include "project.h"
#include "media.h"
#ifdef USE_LIBTCC_JIT
#include "plugins.h"
#endif

void ctl_write_help(OutBuf *out, const char *topic) {
    if (!topic || !topic[0]) {
        out_fmt(out,
            "OK commands=ping,reload,step,input,screenshot,dump,inspect,diff,fault,warnings,help\n"
            "  ping                          Check liveness, active app, gen, bounds, headless, overlay\n"
            "  reload [force]                Compile app.c and migrate state (or respawn & replay)\n"
            "  step <N> [dt_ms]              Run N deterministic frames immediately (default dt=16.67ms)\n"
            "  input click <x> <y>           Inject left mouse click (went_down+went_up) at window coordinates\n"
            "  input rclick <x> <y>          Inject right mouse click at window coordinates\n"
            "  input mclick <x> <y>          Inject middle mouse click at window coordinates\n"
            "  input mouse-back              Inject mouse Back button click (Undo)\n"
            "  input mouse-forward           Inject mouse Forward button click (Redo)\n"
            "  input click-widget <key|lbl>  Resolve live widget center by key or label and inject left click\n"
            "  input move <x> <y>            Move mouse pointer to window coordinates (hover/preview)\n"
            "  input hover-widget <key|lbl>  Resolve live widget center by key or label and move pointer there\n"
            "  input nav back|forward        Inject mouse Back/Forward navigation event (buttons 8/9, Alt+Left/Right)\n"
            "  input mousedown|mouseup <x> <y> Inject left mouse press / release (held state persists)\n"
            "  input scroll <dx> <dy>        Inject scroll wheel delta (also forwarded to microui)\n"
            "  input key|keydown|keyup <k>   Inject key tap, hold, or release (left,right,up,down,pageup,pagedown,home,end,delete,space,enter,esc,backspace,tab,shift,ctrl,alt,a-z,0-9)\n"
            "  input text <str>              Inject typed runes for this frame (get_typed_runes / microui textbox)\n"
            "  probe set/list/clear          Observer snippets; usage probe for syntax\n"
            "  screenshot <path.png>         Render fresh frame and save PNG (or PPM if .ppm)\n"
            "  dump state [field]            Print live AppState (optional field substring filter)\n"
            "  project                       ManagerC source selection and status (usage project)\n"
            "  apps [show|index]             List, toggle Ctrl+P or switch app (graphical split)\n"
            "  plugins                       List active loaded plugin descriptors, ABI, and capabilities\n"
            "  media-clock N|reset           Headless: advance 0..480000 frames at 48 kHz or zero output count\n"
            "  fixture save|restore NAME     Headless split demo checkpoint (usage fixture)\n"
            "  timeline                      pause, rewind [tick], replay [tick], resume (usage timeline)\n"
            "  diff [state]                  Changes between last two committed split ticks\n"
            "  inspect [state]               Host committed AppState with tick and generation\n"
            "  fault                         Symbolized location, memory/signal analysis, source snippet, and backtrace\n"
            "  dump settings                 Desired title, text size, window size, event_driven\n"
            "  set settings <k> <val>        Edit live App settings (text.size, window.size, window.title, window.event_driven)\n"
            "  dump undo                     List Host media snapshots around the cursor\n"
            "  dump input                    Print last completed FrameInput snapshot\n"
            "  dump layout [all|text|rects|widgets|hash] Dump draw commands, widget hitboxes, or 64-bit frame hash\n"
            "  audit layout                  Check duplicate keys, out-of-viewport widgets/text, and overlapping labels\n"
            "  warnings                      Return latest async clang -Wall/-Wextra/-Wshadow/-Wconversion check\n"
            "  host_restart                  Re-exec the Host binary on disk while preserving live Guest state and undo history\n"
            "  help <cmd>                    Detailed syntax and example for a single command\n"
            "END\n");
        return;
    }
    if (cstr_eq(topic, "reload")) {
        out_fmt(out, "OK cmd=reload\n  syntax: reload [force] | reload plugin <name>\n  reply:  OK gen=<N> compile_ms=<ms> cached=<0|1> bounds=<0|1> state_migrated=<0|1> migrate_ms=<ms> state_bytes=<B> repro_fixed=<0|1>\n  errors: ERR compile_error ... END | ERR runtime_crash ... END\nEND\n");
    } else if (cstr_eq(topic, "step")) {
        out_fmt(out, "OK cmd=step\n  syntax: step <frames:1..600> [dt_ms:float]\n  reply:  OK steps=<N> dt_ms=<ms>\n  example: step 60 16.67\nEND\n");
    } else if (cstr_eq(topic, "screenshot")) {
        out_fmt(out, "OK cmd=screenshot\n  syntax: screenshot <path.png|path.ppm>\n  reply:  OK path=<path> w=<w> h=<h>\n  example: screenshot /tmp/view.png\nEND\n");
    } else if (cstr_eq(topic, "project")) {
        out_fmt(out, "OK cmd=project\n  project status | project open <root> | project cd <relative-dir> | project select <relative-file>\n  ManagerC split only. Changes visible on next live tick.\nEND\n");
    } else if (cstr_eq(topic, "apps")) {
        out_fmt(out, "OK cmd=apps\n  apps lists apps; apps show toggles Ctrl+P; apps <index> queues switch.\nEND\n");
    } else if (cstr_eq(topic, "plugins")) {
        out_fmt(out, "OK cmd=plugins\n  syntax: plugins\n  reply:  OK plugins=<N> + PLUGIN slot=.. name=.. abi=.. gen=.. state_bytes=.. bounds=.. caps=.. app=..\nEND\n");
    } else if (cstr_eq(topic, "fixture")) {
        out_fmt(out, "OK cmd=fixture\n  fixture save NAME | fixture restore NAME\n"
                     "  Running headless split apps/demo only. NAME: 1-31 letters, digits, _ or -.\n"
                     "  One session-local checkpoint. Replacement, automatic snapshots or reload invalidate it.\n"
                     "  Restore resets staged input, restores undo and discards future ticks. Repeatable until expiry.\nEND\n");
    } else if (cstr_eq(topic, "timeline") || cstr_eq(topic, "pause") || cstr_eq(topic, "rewind") || cstr_eq(topic, "replay") || cstr_eq(topic, "resume")) {
        out_fmt(out, "OK cmd=timeline\n  timeline | pause | rewind [absolute_tick] | replay [absolute_tick] | resume\n  Split only. Rewind defaults to snapshot; replay defaults to tip. Both leave execution paused.\n  Resume discards future inputs after cursor. Inspect with inspect state.\nEND\n");
    } else if (cstr_eq(topic, "diff")) {
        out_fmt(out, "OK cmd=diff\n  syntax: diff [state]\n  Compare adjacent split ticks, including array elements. Reload and recovery reset the baseline.\nEND\n");
    } else if (cstr_eq(topic, "inspect")) {
        out_fmt(out, "OK cmd=inspect\n  syntax: inspect [state]\n  reply:  Host committed AppState with tick and generation, without contacting Guest\n  example: inspect state\nEND\n");
    } else if (cstr_eq(topic, "fault")) {
        out_fmt(out, "OK cmd=fault\n  syntax: fault\n  reply:  OK fault none | OK fault kind=.. loc=file:line func=.. (+ msg, analysis, trigger, code snippet, symbolized backtrace)\nEND\n");
    } else if (cstr_eq(topic, "dump")) {
        out_fmt(out, "OK cmd=dump\n  syntax: dump state [field] | dump settings | dump input | dump undo | dump layout [all|text|rects|widgets|hash]\n  example: dump layout hash\nEND\n");
    } else if (cstr_eq(topic, "audit")) {
        out_fmt(out, "OK cmd=audit\n  syntax: audit layout\n  reply:  OK issues=<N> duplicates=.. widget_oob=.. text_oob=.. text_overlaps=.. (+ ISSUE lines) END\nEND\n");
    } else if (cstr_eq(topic, "set")) {
        out_fmt(out, "OK cmd=set\n  syntax: set settings <text.size|window.size|window.title|window.event_driven> <value>\n  example: set settings text.size 22\nEND\n");
    } else if (cstr_eq(topic, "probe")) {
        out_fmt(out, "OK cmd=probe\n  syntax: probe set <slot:0..7> <max_hits> <C statements returning b32> | probe list | probe clear [slot]\n  vars:   AppState *st, FrameInput *in, StrBuf *out (append hit text)\n  example: probe set 0 5 if (st->score > 1000) { sb_cstr(out, \"score high\"); return 1; }\nEND\n");
    } else if (cstr_eq(topic, "input")) {
        out_fmt(out, "OK cmd=input\n  syntax: input click <x> <y> | input rclick <x> <y> | input mclick <x> <y> | input mouse-back | input mouse-forward | input click-widget <key|label> | input move <x> <y> | input hover-widget <key|label> | input mousedown|mouseup <x> <y> | input scroll <dx> <dy> | input key|keydown|keyup <name> | input text <str>\n  example: input click-widget increment\nEND\n");
    } else if (cstr_eq(topic, "audio_stats") || cstr_eq(topic, "audio_tone") || cstr_eq(topic, "audio_dump")) {
        out_fmt(out, "OK cmd=audio\n  syntax: audio_stats | audio_tone <hz> <ms> <vol> | audio_dump <path.wav>\nEND\n");
    } else if (cstr_eq(topic, "warnings")) {
        out_fmt(out, "OK cmd=warnings\n  syntax: warnings\n  reply:  OK gen=<N> warnings=<W> errors=<E> done=<0|1> (+ clang diagnostics) END\nEND\n");
    } else if (cstr_eq(topic, "status")) {
        out_fmt(out, "OK cmd=status\n  syntax: status\n  reply:  OK phase=.. split=.. guest=.. overlay=.. gen=.. history=.. (see also ping)\nEND\n");
    } else if (cstr_eq(topic, "guest_kill") || cstr_eq(topic, "guest_restart")) {
        out_fmt(out, "OK cmd=guest\n  syntax: guest_kill [grace_ms] | guest_restart [noreplay]\n  reply:  OK guest_killed/guest_restarted ...\nEND\n");
    } else if (cstr_eq(topic, "host_stop") || cstr_eq(topic, "host_kill") || cstr_eq(topic, "host_restart")) {
        out_fmt(out, "OK cmd=host\n  syntax: host_restart | host_stop | host_kill\n  reply:  OK host_restarting (state-preserving execv) / OK host_stopping / (kill: no reply guarantee)\nEND\n");
    } else if (cstr_eq(topic, "ping")) {
        out_fmt(out, "OK cmd=ping\n  syntax: ping\n  reply:  OK pong app=<dir> gen=<N> bounds=<0|1> headless=<0|1> overlay=<0|1>\nEND\n");
    } else {
        static const char *const CMDS[] = {"ping", "status", "fault", "guest_kill", "guest_restart", "host_restart", "host_stop", "host_kill", "reload", "step", "input", "screenshot", "dump", "audit", "inspect", "diff", "warnings", "audio_stats", "audio_tone", "audio_dump", "probe", "help"};
        const char *sug = platform_suggest(topic, CMDS, (int)(sizeof(CMDS)/sizeof(CMDS[0])));
        out_fmt(out, "ERR unknown_topic got=%s%s%s valid=ping,reload,step,input,screenshot,dump,inspect,diff,fault,warnings,help\n",
                topic, sug ? " did_you_mean=" : "", sug ? sug : "");
    }
}

/* ---- Key mask & suggestion helpers (shared by backend + dispatch) ---- */
/* (platform_key_mask_* moved to host/input.c so standalone exports link zero cmd_core code.) */

int platform_keyname_to_keycode(const char *name) {
    if (!name || !name[0]) return KEY_NONE;
    if (name[1] == '\0') {
        char c = name[0];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ',' || c == '.' || c == '/') return (int)(unsigned char)c;
        if (c == ' ') return KEY_SPACE;
        return KEY_NONE;
    }
    if (cstr_eq_nocase(name, "left"))      return KEY_LEFT;
    if (cstr_eq_nocase(name, "right"))     return KEY_RIGHT;
    if (cstr_eq_nocase(name, "up"))        return KEY_UP;
    if (cstr_eq_nocase(name, "down"))      return KEY_DOWN;
    if (cstr_eq_nocase(name, "pageup"))      return KEY_PAGEUP;
    if (cstr_eq_nocase(name, "pagedown"))    return KEY_PAGEDOWN;
    if (cstr_eq_nocase(name, "home"))        return KEY_HOME;
    if (cstr_eq_nocase(name, "end"))         return KEY_END;
    if (cstr_eq_nocase(name, "delete"))      return KEY_DELETE;
    if (cstr_eq_nocase(name, "f1"))          return KEY_F1;
    if (cstr_eq_nocase(name, "media_prev"))  return KEY_MEDIA_PREV;
    if (cstr_eq_nocase(name, "media_play"))  return KEY_MEDIA_PLAY_PAUSE;
    if (cstr_eq_nocase(name, "media_next"))  return KEY_MEDIA_NEXT;
    if (cstr_eq_nocase(name, "space"))     return KEY_SPACE;
    if (cstr_eq_nocase(name, "enter") || cstr_eq_nocase(name, "return")) return KEY_ENTER;
    if (cstr_eq_nocase(name, "esc") || cstr_eq_nocase(name, "escape"))   return KEY_ESCAPE;
    if (cstr_eq_nocase(name, "backspace")) return KEY_BACKSPACE;
    if (cstr_eq_nocase(name, "tab"))       return KEY_TAB;
    if (cstr_eq_nocase(name, "shift"))     return KEY_SHIFT;
    if (cstr_eq_nocase(name, "ctrl"))      return KEY_CTRL;
    if (cstr_eq_nocase(name, "alt"))       return KEY_ALT;
    return KEY_NONE;
}

int platform_levenshtein(const char *a, const char *b) {
    int la = (int)(usize)cstr_len(a), lb = (int)(usize)cstr_len(b);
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
        MemoryCopy(prev, cur, (usize)(lb + 1) * sizeof(int));
    }
    return prev[lb];
}

const char *platform_suggest(const char *got, const char *const *candidates, int count) {
    if (!got || !got[0]) return NULL;
    const char *best = NULL;
    int best_d = 3;
    for (int i = 0; i < count; i++) {
        int d = platform_levenshtein(got, candidates[i]);
        if (d < best_d) {
            best_d = d;
            best = candidates[i];
        }
    }
    return best;
}

/* ---- CLI usage (host --help) ---- */
void ctl_print_cli_usage(OutBuf *fp) {
    out_fmt(fp,
        "fastc - FastC libtcc JIT application host (5 ms reloads, -b bounds, plain-text stdio control)\n"
        "USAGE:\n"
        "  bin/fastc [--app <dir>] [--size <WxH>] [--headless]\n"
        "            [--no-watch] [--no-bounds] [--status-out <path>] [--jit-bench] [--no-stdio] [--split] [--help]\n"
        "  bin/fastc ctl [--pid <pid>] [command...]\n"
        "FLAGS:\n"
        "  --app <dir>         Plugin directory containing app.c and app_state.h (default: apps/demo)\n"
        "  --size <WxH>        Initial window / virtual viewport size (default: 1280x800)\n"
        "  --headless          Run without X11/GL window (for CI / agent-only testing)\n"
        "  --fresh             Skip saved state on graphical split startup (Ctrl+P selects apps)\n"
        "  --no-watch          Disable 100ms file-watcher auto-reload (and auto Host self-restart)\n"
        "  --no-host-watch     Show an update pill instead of auto-restarting when bin/fastc is rebuilt\n"
        "  --no-bounds         Disable libtcc -b bounds checking (default: ON)\n"
        "  --status-out <path> Plain-text status/crash log file (default: /tmp/fastc.log)\n"
        "  --stdio / --no-stdio Enable (DEFAULT) or disable stdin/stdout + live control socket transport\n"
        "  --help, --usage     Print this compact index and exit\n"
        "CONTROL: plain-text verbs on stdin or `bin/fastc ctl` (ping, status, reload, step, inspect, dump_*)\n");
}

/* ---- Layout & State Dumps ---- */
static void ctl_write_widget_dump(OutBuf *out) {
    int total = fastc_widget_count(&g_rt.guest.app);
    int count = 0;
    for (int i = 0; i < total; i++) {
        DrawRect clip;
        u32 flags = 0;
        if (fastc_widget_at(&g_rt.guest.app, i, NULL, NULL, NULL, &clip, &flags) &&
            (flags & UI_INTERACTIVE) && clip.w > 0 && clip.h > 0) count++;
    }
    out_fmt(out, "OK widgets=%d\n", count);
    for (int i = 0; i < total; i++) {
        const char *name = NULL, *label = NULL;
        DrawRect rect, clip;
        u32 flags = 0;
        if (!fastc_widget_at(&g_rt.guest.app, i, &name, &label, &rect, &clip, &flags)) continue;
        if (!(flags & UI_INTERACTIVE) || clip.w <= 0 || clip.h <= 0) continue;
        char safe[64];
        usize w = 0;
        for (usize k = 0; label && label[k] && w + 1 < sizeof(safe); k++) {
            char ch = label[k];
            if (ch == '"' || ch == '\n' || ch == '\r') ch = ' ';
            safe[w++] = ch;
        }
        safe[w] = '\0';
        int cx = clip.x + clip.w / 2;
        int cy = clip.y + clip.h / 2;
        out_fmt(out, "WIDGET \"%s\" x=%d y=%d w=%d h=%d cx=%d cy=%d label=\"%s\"%s\n",
                name ? name : "", clip.x, clip.y, clip.w, clip.h, cx, cy, safe,
                (flags & UI_DISABLED) ? " disabled=1" : "");
    }
    out_fmt(out, "END\n");
}

static void ctl_write_layout_dump(OutBuf *out, const DrawStream *ds, int mode) {
    int count = 0;
    if (ds) {
        for (u32 i = 0; i < ds->cmd_count; ++i) {
            i32 t = ds->cmds[i].type;
            if ((mode == 0 && (t == DRAW_CMD_RECT || t == DRAW_CMD_TEXT || t == DRAW_CMD_CLIP)) ||
                (mode == 1 && t == DRAW_CMD_TEXT) ||
                (mode == 2 && t == DRAW_CMD_RECT)) count++;
        }
    }
    out_fmt(out, "OK commands=%d\n", count);
    if (ds) {
        for (u32 i = 0; i < ds->cmd_count; ++i) {
            const DrawCmd *cmd = &ds->cmds[i];
            if (cmd->type == DRAW_CMD_CLIP && mode == 0) {
                DrawRect r = cmd->u.clip.rect;
                out_fmt(out, "CLIP %d %d %d %d\n", r.x, r.y, r.w, r.h);
            } else if (cmd->type == DRAW_CMD_RECT && (mode == 0 || mode == 2)) {
                DrawRect r = cmd->u.rect.rect;
                DrawColor c = cmd->u.rect.color;
                out_fmt(out, "RECT %d %d %d %d rgba=%u,%u,%u,%u\n", r.x, r.y, r.w, r.h, c.r, c.g, c.b, c.a);
            } else if (cmd->type == DRAW_CMD_TEXT && (mode == 0 || mode == 1)) {
                out_fmt(out, "TEXT %d %d font=%d \"%s\"\n",
                        cmd->u.text.pos.x, cmd->u.text.pos.y, cmd->u.text.font_tag,
                        draw_stream_text_str(ds, cmd));
            }
        }
    }
    out_fmt(out, "END\n");
}

static void ctl_write_layout_hash(OutBuf *out, const DrawStream *stream) {
    u64 hash = FNV1A_64_OFFSET;
    u32 text_cmds = 0;
    u32 text_bytes = 0;
    if (stream) {
        for (u32 index = 0; index < stream->cmd_count; ++index) {
            const DrawCmd *cmd = &stream->cmds[index];
            hash = fnv1a_bytes(hash, &cmd->type, sizeof(cmd->type));
            if (cmd->type == DRAW_CMD_CLIP) {
                hash = fnv1a_bytes(hash, &cmd->u.clip.rect, sizeof(cmd->u.clip.rect));
            } else if (cmd->type == DRAW_CMD_RECT) {
                hash = fnv1a_bytes(hash, &cmd->u.rect.rect, sizeof(cmd->u.rect.rect));
                hash = fnv1a_bytes(hash, &cmd->u.rect.color, sizeof(cmd->u.rect.color));
            } else if (cmd->type == DRAW_CMD_SDF) {
                hash = fnv1a_bytes(hash, &cmd->u.sdf.rect, sizeof(cmd->u.sdf.rect));
            } else if (cmd->type == DRAW_CMD_ICON) {
                hash = fnv1a_bytes(hash, &cmd->u.icon.rect, sizeof(cmd->u.icon.rect));
                hash = fnv1a_bytes(hash, &cmd->u.icon.id, sizeof(cmd->u.icon.id));
                hash = fnv1a_bytes(hash, &cmd->u.icon.color, sizeof(cmd->u.icon.color));
            } else if (cmd->type == DRAW_CMD_TEXT) {
                const char *text = draw_stream_text_str(stream, cmd);
                hash = fnv1a_bytes(hash, &cmd->u.text.font_tag, sizeof(cmd->u.text.font_tag));
                hash = fnv1a_bytes(hash, &cmd->u.text.font_px, sizeof(cmd->u.text.font_px));
                hash = fnv1a_bytes(hash, &cmd->u.text.pos, sizeof(cmd->u.text.pos));
                hash = fnv1a_bytes(hash, &cmd->u.text.color, sizeof(cmd->u.text.color));
                hash = fnv1a_bytes(hash, &cmd->u.text.text_len, sizeof(cmd->u.text.text_len));
                hash = fnv1a_bytes(hash, text, cmd->u.text.text_len);
                text_cmds++;
                text_bytes += cmd->u.text.text_len;
            }
        }
    }
    out_fmt(out, "OK hash=0x%016llx cmds=%u text_cmds=%u text_bytes=%u\nEND\n",
            (u64)hash, stream ? stream->cmd_count : 0u, text_cmds, text_bytes);
}

static float audit_font_scale(i32 font_tag) {
    switch (font_tag) {
        case 2:  return 0.85f;
        case 3:  return 1.35f;
        case 4:  return 1.65f;
        default: return 1.00f;
    }
}

static void audit_sanitize_text(const char *src, char *dst, usize dst_cap) {
    usize out_len = 0;
    for (usize i = 0; src && src[i] && out_len + 1 < dst_cap; ++i) {
        char ch = src[i];
        if (ch == '"' || ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
        dst[out_len++] = ch;
    }
    dst[out_len] = '\0';
}

static void ctl_write_layout_audit(OutBuf *out, const DrawStream *stream) {
    enum { AUDIT_REPORT_MAX = 24 };
    typedef struct {
        u32  cmd_idx;
        int  x0, y0, x1, y1;
        char text[48];
    } AuditTextBox;
    typedef struct {
        u32 cmd_idx;
        int x0, y0, x1, y1;
    } AuditOpaqueBox;

    int viewport_w = (g_rt.in.has_prev_input && g_rt.in.prev_input.screen_w > 0)
                     ? (int)g_rt.in.prev_input.screen_w : g_rt.win_w;
    int viewport_h = (g_rt.in.has_prev_input && g_rt.in.prev_input.screen_h > 0)
                     ? (int)g_rt.in.prev_input.screen_h : g_rt.win_h;
    if (viewport_w <= 0) viewport_w = 1280;
    if (viewport_h <= 0) viewport_h = 800;
    float font_px = g_rt.guest.committed_settings.font_size > 0.0f
                    ? g_rt.guest.committed_settings.font_size : 16.0f;

    int duplicate_keys = fastc_ui_duplicate_count(&g_rt.guest.app);
    int widget_count = 0;
    int widget_oob = 0;
    int text_runs = 0;
    int text_oob = 0;
    int text_clipped = 0;
    int text_overlaps = 0;

    char issues[AUDIT_REPORT_MAX][256];
    int issue_lines = 0;

    Scratch sc = scratch_begin(NULL, 0);
    typedef struct {
        DrawRect clip;
        u8       cropped_top;
        u8       cropped_bot;
    } AuditScrollCrop;
    int total_widgets = fastc_widget_count(&g_rt.guest.app);
    u32 max_crops = (u32)(total_widgets > 0 ? total_widgets : 1);
    AuditScrollCrop *crops = scratch_push_array_zero(sc.arena, AuditScrollCrop, max_crops);
    int crop_count = 0;
    for (int i = 0; i < total_widgets; ++i) {
        const char *name = NULL;
        DrawRect rect, clip;
        u32 flags = 0;
        if (!fastc_widget_at(&g_rt.guest.app, i, &name, NULL, &rect, &clip, &flags)) continue;
        if (clip.w > 0 && clip.h > 0 && (clip.y > rect.y || clip.y + clip.h < rect.y + rect.h) &&
            (u32)crop_count < max_crops) {
            crops[crop_count].clip = clip;
            crops[crop_count].cropped_top = (clip.y > rect.y) ? 1u : 0u;
            crops[crop_count].cropped_bot = (clip.y + clip.h < rect.y + rect.h) ? 1u : 0u;
            crop_count++;
        }
        if (!(flags & UI_INTERACTIVE) || clip.w <= 0 || clip.h <= 0) continue;
        widget_count++;
        if (clip.x < 0 || clip.y < 0 || clip.x + clip.w > viewport_w || clip.y + clip.h > viewport_h) {
            widget_oob++;
            if (issue_lines < AUDIT_REPORT_MAX) {
                cstr_fmt(issues[issue_lines++], sizeof(issues[0]), "ISSUE widget_oob key=\"%s\" rect=%d,%d,%d,%d viewport=%dx%d", name ? name : "", clip.x, clip.y, clip.w, clip.h, viewport_w, viewport_h);
            }
        }
    }

    u32 max_boxes = (stream && stream->cmd_count > 0) ? stream->cmd_count : 1u;
    AuditTextBox *boxes = scratch_push_array_zero(sc.arena, AuditTextBox, max_boxes);
    AuditOpaqueBox *opaques = scratch_push_array_zero(sc.arena, AuditOpaqueBox, max_boxes);
    int box_count = 0;
    int opaque_count = 0;
    DrawRect viewport_rect = draw_rect(0, 0, viewport_w, viewport_h);
    DrawRect active_clip = viewport_rect;

    if (stream && boxes && opaques) {
        for (u32 i = 0; i < stream->cmd_count; ++i) {
            const DrawCmd *cmd = &stream->cmds[i];
            if (cmd->type == DRAW_CMD_CLIP) {
                DrawRect r = cmd->u.clip.rect;
                if (r.w >= DRAW_STREAM_UNCLIPPED || r.h >= DRAW_STREAM_UNCLIPPED) {
                    active_clip = viewport_rect;
                } else {
                    active_clip = ds__rect_intersect(r, viewport_rect);
                }
            } else if (cmd->type == DRAW_CMD_RECT || cmd->type == DRAW_CMD_SDF) {
                DrawRect opaque = draw_rect(0, 0, 0, 0);
                int is_opaque = 0;
                if (cmd->type == DRAW_CMD_RECT && cmd->u.rect.color.a >= 200) {
                    opaque = ds__rect_intersect(cmd->u.rect.rect, active_clip);
                    is_opaque = (opaque.w > 0 && opaque.h > 0);
                } else if (cmd->type == DRAW_CMD_SDF && cmd->u.sdf.rect.border <= 0.0f &&
                           cmd->u.sdf.rect.colors[0].a >= 200 && cmd->u.sdf.rect.colors[1].a >= 200 &&
                           cmd->u.sdf.rect.colors[2].a >= 200 && cmd->u.sdf.rect.colors[3].a >= 200) {
                    DrawRect sdf_r = draw_rect((int)cmd->u.sdf.rect.x, (int)cmd->u.sdf.rect.y,
                                            (int)cmd->u.sdf.rect.w, (int)cmd->u.sdf.rect.h);
                    opaque = ds__rect_intersect(sdf_r, active_clip);
                    is_opaque = (opaque.w > 0 && opaque.h > 0);
                }
                if (is_opaque) {
                    OS_ASSERT((u32)opaque_count < max_boxes, "layout audit opaque overflow");
                    opaques[opaque_count].cmd_idx = i;
                    opaques[opaque_count].x0 = opaque.x;
                    opaques[opaque_count].y0 = opaque.y;
                    opaques[opaque_count].x1 = opaque.x + opaque.w;
                    opaques[opaque_count].y1 = opaque.y + opaque.h;
                    opaque_count++;
                }
            } else if (cmd->type == DRAW_CMD_TEXT) {
                const char *text = draw_stream_text_str(stream, cmd);
                u32 trimmed_len = cmd->u.text.text_len;
                while (trimmed_len > 0 && (unsigned char)text[trimmed_len - 1] <= 32) trimmed_len--;
                if (trimmed_len == 0) continue;
                text_runs++;
                float run_px = cmd->u.text.font_px > 0.0f ? cmd->u.text.font_px : font_px;
                float measured_w = backend_measure_text(cmd->u.text.font_tag, run_px,
                                                        text, (i32)trimmed_len);
                float font_scale = audit_font_scale(cmd->u.text.font_tag);
                int text_w = (int)(measured_w + 0.5f);
                int text_h = (int)(run_px * font_scale + 0.5f);
                int glyph_h = (int)(run_px * font_scale * ((cmd->u.text.font_tag == 5) ? 1.28f : 1.18f) + 0.5f);
                if (text_w < 1) text_w = 1;
                if (text_h < 1) text_h = 1;
                if (glyph_h < text_h) glyph_h = text_h;
                DrawRect raw = draw_rect(cmd->u.text.pos.x, cmd->u.text.pos.y, text_w, text_h);
                DrawRect vis = ds__rect_intersect(raw, active_clip);
                if (vis.w <= 0 || vis.h <= 0) continue;

                /* Flag text that starts outside the viewport without an explicit interior clip. */
                int unclipped_to_viewport = (active_clip.x == 0 && active_clip.y == 0 &&
                                             active_clip.w == viewport_w && active_clip.h == viewport_h);
                if (unclipped_to_viewport &&
                    (raw.x < 0 || raw.y < 0 || raw.x + raw.w > viewport_w || raw.y + raw.h > viewport_h)) {
                    text_oob++;
                    if (issue_lines < AUDIT_REPORT_MAX) {
                        char safe[48];
                        audit_sanitize_text(text, safe, sizeof(safe));
                        cstr_fmt(issues[issue_lines++], sizeof(issues[0]), "ISSUE text_oob text=\"%s\" rect=%d,%d,%d,%d viewport=%dx%d", safe, raw.x, raw.y, raw.w, raw.h, viewport_w, viewport_h);
                    }
                }

                /* Single-line widget/header clipping detector: when a text run's active clip
                   is single-line height (< 2.2x line height), horizontal slicing or vertical
                   descender cropping is always unintentional (intentional truncation uses
                   UI_ELLIPSIS so the emitted run stays inside active_clip). */
                int single_line_clip = (!unclipped_to_viewport && active_clip.h > 0 &&
                                        active_clip.h < (int)(glyph_h * 2.2f));
                if (single_line_clip) {
                    int scroll_top = 0, scroll_bot = 0;
                    for (int ci = 0; ci < crop_count; ++ci) {
                        if (crops[ci].clip.x == active_clip.x && crops[ci].clip.y == active_clip.y &&
                            crops[ci].clip.w == active_clip.w && crops[ci].clip.h == active_clip.h) {
                            scroll_top |= (int)crops[ci].cropped_top;
                            scroll_bot |= (int)crops[ci].cropped_bot;
                        }
                    }
                    int over_x = (raw.x + raw.w) - (active_clip.x + active_clip.w);
                    int cut_top = scroll_top ? 0 : (active_clip.y - raw.y);
                    int cut_bot = scroll_bot ? 0 : ((raw.y + glyph_h) - (active_clip.y + active_clip.h));
                    if (over_x > 3 || cut_top > 1 || cut_bot > 2) {
                        text_clipped++;
                        if (issue_lines < AUDIT_REPORT_MAX) {
                            char safe[48];
                            audit_sanitize_text(text, safe, sizeof(safe));
                            cstr_fmt(issues[issue_lines++], sizeof(issues[0]), "ISSUE text_clipped text=\"%s\" over_x=%d cut_y=%d/%d text=%dx%d clip=%d,%d,%d,%d", safe, over_x > 0 ? over_x : 0, cut_top > 0 ? cut_top : 0, cut_bot > 0 ? cut_bot : 0, raw.w, glyph_h, active_clip.x, active_clip.y, active_clip.w, active_clip.h);
                        }
                    }
                }

                int vx0 = vis.x, vy0 = vis.y, vx1 = vis.x + vis.w, vy1 = vis.y + vis.h;
                char safe[48];
                audit_sanitize_text(text, safe, sizeof(safe));
                for (int j = 0; j < box_count; ++j) {
                    int ix0 = vx0 > boxes[j].x0 ? vx0 : boxes[j].x0;
                    int iy0 = vy0 > boxes[j].y0 ? vy0 : boxes[j].y0;
                    int ix1 = vx1 < boxes[j].x1 ? vx1 : boxes[j].x1;
                    int iy1 = vy1 < boxes[j].y1 ? vy1 : boxes[j].y1;
                    if (ix1 - ix0 >= 4 && iy1 - iy0 >= 4) {
                        /* If an opaque surface painted over the intersection between the two
                           text runs (e.g. a floating dropdown or modal), they do not collide. */
                        int occluded = 0;
                        for (int q = opaque_count - 1; q >= 0 && opaques[q].cmd_idx > boxes[j].cmd_idx; --q) {
                            if (opaques[q].x0 <= ix0 && opaques[q].y0 <= iy0 &&
                                opaques[q].x1 >= ix1 && opaques[q].y1 >= iy1) {
                                occluded = 1;
                                break;
                            }
                        }
                        if (!occluded) {
                            text_overlaps++;
                            if (issue_lines < AUDIT_REPORT_MAX) {
                                cstr_fmt(issues[issue_lines++], sizeof(issues[0]), "ISSUE text_overlap a=\"%s\" rect_a=%d,%d,%d,%d b=\"%s\" rect_b=%d,%d,%d,%d overlap=%dx%d", boxes[j].text, boxes[j].x0, boxes[j].y0, boxes[j].x1 - boxes[j].x0, boxes[j].y1 - boxes[j].y0, safe, vx0, vy0, vis.w, vis.h, ix1 - ix0, iy1 - iy0);
                            }
                        }
                    }
                }
                OS_ASSERT((u32)box_count < max_boxes, "layout audit text box overflow");
                boxes[box_count].cmd_idx = i;
                boxes[box_count].x0 = vx0;
                boxes[box_count].y0 = vy0;
                boxes[box_count].x1 = vx1;
                boxes[box_count].y1 = vy1;
                cstr_fmt(boxes[box_count].text, sizeof(boxes[box_count].text), "%s", safe);
                box_count++;
            }
        }
    }
    scratch_end(sc);

    int total_issues = duplicate_keys + widget_oob + text_oob + text_clipped + text_overlaps;
    out_fmt(out, "OK issues=%d duplicates=%d widget_oob=%d text_oob=%d text_clipped=%d text_overlaps=%d widgets=%d text_runs=%d viewport=%dx%d\n",
            total_issues, duplicate_keys, widget_oob, text_oob, text_clipped, text_overlaps,
            widget_count, text_runs, viewport_w, viewport_h);
    for (int i = 0; i < issue_lines; ++i) {
        out_fmt(out, "%s\n", issues[i]);
    }
    out_fmt(out, "END\n");
}

static void ctl_write_diff(OutBuf *out) {
    const char *schema;
    const void *state;
    usize bytes;
    u64 tick;
    int gen;
    const unsigned char *before = host_previous_state();
    if (!before || !host_committed_view(&schema, &state, &bytes, &tick, &gen)) {
        out_fmt(out, "ERR no_adjacent_commits\n");
        return;
    }
    FcSchema sc;
    if (!schema || !fc_schema_parse_c(schema, (usize)cstr_len(schema), NULL, &sc, NULL, 0) ||
        sc.field_count == 0u || (usize)sc.struct_size != bytes) {
        fc_schema_free(&sc);
        out_fmt(out, "ERR invalid_diff_layout\n");
        return;
    }
    out_fmt(out, "OK diff from=%llu to=%llu gen=%d\n", (u64)(tick - 1), (u64)tick, gen);
    fc_schema_diff(&sc, before, state, bytes, out);
    fc_schema_free(&sc);
}

static void ctl_write_state_dump_parsed(OutBuf *out, const FcSchema *sc, const void *state,
                                        usize state_bytes, const char *field_filter, const char *header) {
    if (!sc || !sc->fields || !state) {
        out_fmt(out, "ERR no_state\n");
        return;
    }
    if (field_filter && field_filter[0]) {
        out_fmt(out, "OK filter=%s\n", field_filter);
        usize before_len = out->len;
        fc_schema_dump(sc, state, state_bytes, field_filter, out);
        if (out->len == before_len) out_fmt(out, "(no matching field)\n");
        out_fmt(out, "END\n");
    } else {
        out_fmt(out, "%s\n", header);
        fc_schema_dump(sc, state, state_bytes, NULL, out);
        out_fmt(out, "END\n");
    }
}

static void ctl_write_state_dump_text(OutBuf *out, const char *schema, const void *state,
                                      usize state_bytes, const char *field_filter, const char *header) {
    if (!schema || !state) {
        out_fmt(out, "ERR no_state\n");
        return;
    }
    FcSchema sc;
    char err[256] = "";
    if (!fc_schema_parse_c(schema, (usize)cstr_len(schema), NULL, &sc, err, sizeof(err))) {
        out_fmt(out, "ERR schema_parse_failed %s\n", err);
        return;
    }
    ctl_write_state_dump_parsed(out, &sc, state, state_bytes, field_filter, header);
    fc_schema_free(&sc);
}

static void fi_emit_line(OutBuf *out, const char *filter, const char *name, const char *fmt, ...) FASTC_PRINTF(4, 5);
static void fi_emit_line(OutBuf *out, const char *filter, const char *name, const char *fmt, ...) {
    if (filter && filter[0] && cstr_find(name, filter) == NULL) return;
    out_fmt(out, "%s = ", name);
    va_list ap;
    va_start(ap, fmt);
    char buf[512];
    usize n = cstr_vfmt(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) out_bytes(out, buf, n < sizeof(buf) ? n : sizeof(buf) - 1);
    out_char(out, '\n');
}

static void fi_emit_u32_arr4(OutBuf *out, const char *filter, const char *name, const u32 v[4]) {
    if (filter && filter[0] && cstr_find(name, filter) == NULL) return;
    out_fmt(out, "%s[4] = [%u, %u, %u, %u]\n", name, v[0], v[1], v[2], v[3]);
}

static void ctl_write_frame_input(OutBuf *out, const FrameInput *fi, const char *filter) {
    if (!fi) {
        out_fmt(out, "ERR no_input\n");
        return;
    }
    b32 has_filter = (filter && filter[0]);
    if (has_filter) out_fmt(out, "OK filter=%s\n", filter);
    else out_fmt(out, "OK\n");
    usize before_len = out->len;

    fi_emit_line(out, filter, "struct_size", "%u", fi->struct_size);
    fi_emit_line(out, filter, "screen_w", "%d", fi->screen_w);
    fi_emit_line(out, filter, "screen_h", "%d", fi->screen_h);
    fi_emit_line(out, filter, "dt", "%.6g", (double)fi->dt);
    fi_emit_line(out, filter, "time_ns", "%llu", (u64)fi->time_ns);
    fi_emit_line(out, filter, "mouse_x", "%.6g", (double)fi->mouse_x);
    fi_emit_line(out, filter, "mouse_y", "%.6g", (double)fi->mouse_y);
    fi_emit_line(out, filter, "mouse_dx", "%.6g", (double)fi->mouse_dx);
    fi_emit_line(out, filter, "mouse_dy", "%.6g", (double)fi->mouse_dy);
    fi_emit_line(out, filter, "wheel_x", "%.6g", (double)fi->wheel_x);
    fi_emit_line(out, filter, "wheel_y", "%.6g", (double)fi->wheel_y);
    fi_emit_line(out, filter, "scroll_lines", "%.6g", (double)fi->scroll_lines);
    fi_emit_u32_arr4(out, filter, "keys_held", fi->keys_held);
    fi_emit_u32_arr4(out, filter, "keys_went_down", fi->keys_went_down);
    fi_emit_u32_arr4(out, filter, "keys_went_up", fi->keys_went_up);
    fi_emit_u32_arr4(out, filter, "keys_repeat", fi->keys_repeat);
    fi_emit_line(out, filter, "mouse_held", "%u", fi->mouse_held);
    fi_emit_line(out, filter, "mouse_went_down", "%u", fi->mouse_went_down);
    fi_emit_line(out, filter, "mouse_went_up", "%u", fi->mouse_went_up);
    fi_emit_line(out, filter, "modifiers", "%u", fi->modifiers);
    fi_emit_line(out, filter, "text_len", "%u", fi->text_len);
    if (!has_filter || cstr_find("text", filter) != NULL) {
        u32 n = fi->text_len < (u32)HOST_TEXT_INPUT_MAX ? fi->text_len : (u32)HOST_TEXT_INPUT_MAX;
        out_cstr(out, "text = \"");
        for (u32 i = 0; i < n; i++) {
            u8 ch = fi->text[i];
            if (ch == '"' || ch == '\\') {
                out_char(out, '\\');
                out_char(out, (char)ch);
            } else if (ch >= 32 && ch < 127) {
                out_char(out, (char)ch);
            } else {
                out_fmt(out, "\\x%02x", ch);
            }
        }
        out_cstr(out, "\"\n");
    }
    fi_emit_line(out, filter, "has_events", "%u", (u32)fi->has_events);
    fi_emit_line(out, filter, "resized", "%u", (u32)fi->resized);
    fi_emit_line(out, filter, "nav_back", "%u", (u32)fi->nav_back);
    fi_emit_line(out, filter, "nav_forward", "%u", (u32)fi->nav_forward);
    fi_emit_line(out, filter, "font_inc", "%u", (u32)fi->font_inc);
    fi_emit_line(out, filter, "font_dec", "%u", (u32)fi->font_dec);
    fi_emit_line(out, filter, "font_reset", "%u", (u32)fi->font_reset);

    if (has_filter && out->len == before_len) out_fmt(out, "(no matching field)\n");
    out_fmt(out, "END\n");
}

/* Forward one command packet to the split-mode Guest supervisor using a scratch reply buffer. */
static b32 ctl_forward_supervisor(OutBuf *reply, const char *packet) {
    Scratch sc = scratch_begin(NULL, 0);
    enum { RPC_REPLY_CAP = 65536 };
    char *rbuf = scratch_push_array(sc.arena, char, RPC_REPLY_CAP);
    b32 ok = host_supervisor_rpc(packet, rbuf, RPC_REPLY_CAP) != 0;
    if (ok) out_cstr(reply, rbuf);
    else out_fmt(reply, "ERR guest_unavailable\n");
    scratch_end(sc);
    return ok;
}

static b32 parse_one_word(const char *s, char *out, usize cap, const char **rest_out) {
    if (out && cap > 0) out[0] = '\0';
    if (!s) return 0;
    const char *p = s;
    while (ascii_is_space((u8)*p)) p++;
    const char *start = p;
    while (*p && !ascii_is_space((u8)*p)) p++;
    if (p == start) return 0;
    if (out && cap > 0) s8_copy_z(s8_from_parts((const u8 *)start, (isize)(p - start)), out, cap);
    if (rest_out) *rest_out = p;
    return 1;
}

static b32 parse_two_ints(const char *s, int *a, int *b) {
    const char *e1 = NULL, *e2 = NULL;
    i64 v1 = cstr_parse_i64_prefix(s, &e1);
    if (!e1 || e1 == s) return 0;
    i64 v2 = cstr_parse_i64_prefix(e1, &e2);
    if (!e2 || e2 == e1) return 0;
    *a = (int)v1;
    *b = (int)v2;
    return 1;
}

static b32 parse_two_floats(const char *s, float *a, float *b, b32 allow_comma) {
    const char *e1 = NULL, *e2 = NULL;
    f64 v1 = cstr_parse_f64_prefix(s, &e1);
    if (!e1 || e1 == s) return 0;
    const char *p = e1;
    if (allow_comma) {
        while (ascii_is_space((u8)*p)) p++;
        if (*p == ',') p++;
    }
    f64 v2 = cstr_parse_f64_prefix(p, &e2);
    if (!e2 || e2 == p) return 0;
    *a = (float)v1;
    *b = (float)v2;
    return 1;
}

static b32 parse_ok_xy(const char *s, int *x, int *y) {
    if (!s || !cstr_starts_with(s, "OK x=")) return 0;
    const char *e1 = NULL, *e2 = NULL;
    i64 vx = cstr_parse_i64_prefix(s + 5, &e1);
    if (!e1 || e1 == s + 5 || !cstr_starts_with(e1, " y=")) return 0;
    i64 vy = cstr_parse_i64_prefix(e1 + 3, &e2);
    if (!e2 || e2 == e1 + 3) return 0;
    *x = (int)vx;
    *y = (int)vy;
    return 1;
}

typedef struct {
    const char *cmd_line;
    const char *verb;
    const char *arg;
    int         argc;
    OutBuf     *reply;
    FrameInput *in_template;
} CmdCtx;

typedef int (*CmdHandlerFn)(const CmdCtx *ctx);

static void cmd_emit_guest_dead(OutBuf *reply) {
    out_fmt(reply, "ERR guest_dead gen=%d loc=%s:%d (use \"fault\" for report or \"reload\" to respawn)\n",
            g_rt.sup.overlay.failed_gen ? g_rt.sup.overlay.failed_gen : g_rt.active_gen,
            g_rt.sup.overlay.src_file[0] ? g_rt.sup.overlay.src_file : "?",
            g_rt.sup.overlay.src_line);
}

static void cmd_emit_fault_summary(OutBuf *reply, const char *prefix) {
    char hdr[512];
    const char *kind = g_rt.sup.overlay.kind[0] ? g_rt.sup.overlay.kind : "fault";
    const char *file = g_rt.sup.overlay.src_file[0] ? g_rt.sup.overlay.src_file : "?";
    const char *func = g_rt.sup.overlay.func[0] ? g_rt.sup.overlay.func : "?";
    if (cstr_starts_with(prefix, "OK")) {
        cstr_fmt(hdr, sizeof(hdr), "%s kind=%s gen=%d kept_gen=%d loc=%s:%d func=%s tick=%llu",
                 prefix, kind, g_rt.sup.overlay.failed_gen, g_rt.sup.overlay.kept_gen,
                 file, g_rt.sup.overlay.src_line, func, (u64)g_rt.sup.overlay.tick);
    } else {
        cstr_fmt(hdr, sizeof(hdr), "%s gen=%d rolled_back_to=%d kind=%s loc=%s:%d func=%s tick=%llu",
                 prefix, g_rt.sup.overlay.failed_gen, g_rt.sup.overlay.kept_gen, kind,
                 file, g_rt.sup.overlay.src_line, func, (u64)g_rt.sup.overlay.tick);
    }
    host_format_fault_report(reply, hdr);
}

#ifdef USE_LIBTCC_JIT
static int cmd_handle_project(const CmdCtx *ctx) {
    OutBuf *reply = ctx->reply;
    const ProjectView *v = host_project_view();
    const char *op = ctx->cmd_line + 7;
    while (*op == ' ' || *op == '\t') op++;
    if (!v || g_rt.is_guest) {
        out_fmt(reply, "ERR requires_managerc_split\n");
    } else if (!*op || cstr_eq(op, "status")) {
        out_fmt(reply, "OK revision=%llu bytes=%u status=%s\nroot=%s\ndirectory=%s\nselected=%s\nsuggestions=%d first=%s\nopen_result=%d\n",
                v->revision, v->length, v->status, v->root, v->directory, v->selected,
                v->suggestion_count, v->suggestions[0], v->open_result);
    } else if (cstr_eq(op, "tree")) {
        unsigned tb = v->tree_count > 0 ? v->tree[0].bytes : 0;
        unsigned tl = v->tree_count > 0 ? v->tree[0].lines : 0;
        unsigned tc = v->tree_count > 0 ? v->tree[0].code_lines : 0;
        unsigned ts = v->tree_count > 0 ? v->tree[0].statements : 0;
        out_fmt(reply, "OK tree_count=%d truncated=%d scanning=%d bytes=%u lines=%u code_lines=%u statements=%u max_fan_in=%u max_fan_out=%u lint_total=%u lint_files=%u lint_max=%u\n",
                v->tree_count, v->tree_truncated, v->tree_scanning, tb, tl, tc, ts, v->max_fan_in, v->max_fan_out,
                v->lint_total_violations, v->lint_files_with_issues, v->lint_max_file);
    } else if (cstr_eq(op, "repetition") || cstr_starts_with(op, "repetition ")) {
        int index = op[10] ? project_tree_lookup(v, s8_from_cstr(op + 11)) : 0;
        if (index < 0 || index >= v->tree_count) {
            out_fmt(reply, "ERR unknown_path\n");
        } else {
            const ProjectTreeNode *n = &v->tree[index];
            out_fmt(reply, "OK index=%d repeat_total=%u repeat_tokens=%u repeat_kind=%u repeat_line=%u repeat_peer=%d repeat_peer_line=%u\n",
                    index, n->repeat_total, n->repeat_tokens, n->repeat_kind, n->repeat_line,
                    n->repeat_peer, n->repeat_peer_line);
        }
    } else if (cstr_eq(op, "lint")) {
        out_fmt(reply, "OK total=%u files=%u max_file=%u legacy_types=%u raw_long=%u cramped_comma=%u multi_stmt=%u libc_calls=%u posix_includes=%u target=%s\n",
                v->lint_total_violations, v->lint_files_with_issues, v->lint_max_file,
                v->lint_rule_totals[PROJECT_LINT_LEGACY_TYPES],
                v->lint_rule_totals[PROJECT_LINT_RAW_LONG],
                v->lint_rule_totals[PROJECT_LINT_CRAMPED_COMMA],
                v->lint_rule_totals[PROJECT_LINT_MULTI_STMT],
                v->lint_rule_totals[PROJECT_LINT_LIBC_CALLS],
                v->lint_rule_totals[PROJECT_LINT_POSIX_INCLUDES],
                v->lint_target[0] ? v->lint_target : "none");
        if (v->lint_detail[0]) out_fmt(reply, "%s\n", v->lint_detail);
    } else if (cstr_eq(op, "colors")) {
        out_fmt(reply, "OK hue_rules=%d\n", v->hue_rule_count);
        for (int i = 0; i < v->hue_rule_count; ++i)
            out_fmt(reply, "HUE %s %.1f %.3f\n", v->hue_rules[i].ext, v->hue_rules[i].hue_deg, v->hue_rules[i].chroma);
    } else if (cstr_eq(op, "prefs")) {
        out_fmt(reply, "OK loaded=%d metric=%d color_mode=%d hide_wrappers=%d hide_binaries=%d hidden=%d\n",
                v->prefs.loaded, v->prefs.metric, v->prefs.color_mode,
                v->prefs.hide_wrappers, v->prefs.hide_binaries, v->prefs.hidden_count);
        for (int i = 0; i < v->prefs.hidden_count && i < PROJECT_HIDDEN_MAX; ++i)
            out_fmt(reply, "HIDDEN %s\n", v->prefs.hidden_paths[i]);
    } else if (cstr_eq(op, "options")) {
        const ProjectOptions *o = &v->options;
        out_fmt(reply, "OK options_rev=%llu style=%d log_scale=%d intensity=%.2f center_hue=%.1f center_chroma=%.3f metric=%d color=%d hide_wrappers=%d hide_binaries=%d chroma_boost=%.2f font_size=%.1f anim_speed=%.2f\npath=%s\ndiag=%s\n",
                v->options_revision, o->git_diff_style, o->git_diff_log_scale,
                o->git_diff_intensity, o->git_diff_center_hue, o->git_diff_center_chroma,
                o->default_metric, o->default_color_mode, o->hide_wrappers, o->hide_binaries,
                o->chroma_boost, o->font_size, o->anim_speed,
                v->options_path, v->options_diag[0] ? v->options_diag : "none");
    } else if (cstr_eq(op, "git")) {
        out_fmt(reply, "OK available=%d scanning=%d branch=%s max_commits=%u modified=%d added=%d untracked=%d conflicts=%d authors=%d max_diff_lines=%u\n",
                v->git_available, v->git_scanning, v->git_branch, v->git_max_commits,
                v->git_modified_files, v->git_added_files, v->git_untracked_files,
                v->git_conflict_files, v->git_author_count, v->git_max_diff_lines);
    } else if (cstr_eq(op, "history")) {
        unsigned last_total = v->history_count > 0 ? v->history_points[v->history_count - 1].total_lines : 0;
        unsigned last_own = v->history_count > 0 ? v->history_points[v->history_count - 1].own_lines : 0;
        unsigned last_dep = v->history_count > 0 ? v->history_points[v->history_count - 1].dep_lines : 0;
        out_fmt(reply, "OK history_rev=%llu available=%d scanning=%d total_commits=%d points=%d series=%d total=%u own=%u dep=%u\n",
                v->history_revision, v->history_available, v->history_scanning,
                v->history_total_commits, v->history_count, v->history_series_count,
                last_total, last_own, last_dep);
        for (int i = 0; i < v->history_series_count && i < PROJECT_HISTORY_SERIES_MAX; ++i) {
            const ProjectHistorySeries *s = &v->history_series[i];
            out_fmt(reply, "SERIES %s dep=%u current=%u max=%u\n",
                    s->name, (unsigned)s->is_dep, s->current_lines, s->max_lines);
        }
    } else if (cstr_eq(op, "diff-status")) {
        out_fmt(reply, "OK diff_rev=%llu scanning=%d truncated=%d bytes=%u target=%s\n",
                v->diff_revision, v->diff_scanning, v->diff_truncated, v->diff_length, v->diff_target);
        if (v->diff_length > 0) {
            unsigned preview = v->diff_length < 4096u ? v->diff_length : 4096u;
            out_bytes(reply, v->diff_text, preview);
            if (v->diff_text[preview - 1] != '\n') out_char(reply, '\n');
        }
    } else if (cstr_eq(op, "decisions")) {
        static const char *const cat_names[PROJECT_DECISION_CATEGORY_COUNT] = {
            "cap", "fallback", "footprint", "schema", "test", "note", "dep"
        };
        static const char *const status_names[5] = {
            "pending", "accepted", "locked", "rejected", "explain"
        };
        out_fmt(reply, "OK decision_rev=%llu scanning=%d scope=%d head=%s checkpoint=%s count=%d total=%d pending=%d rejected=%d explain=%d locked=%d accepted=%d\n",
                v->decision_revision, v->decision_scanning, v->decision_scope,
                v->decision_head[0] ? v->decision_head : "none",
                v->decision_checkpoint[0] ? v->decision_checkpoint : "none",
                v->decision_count, v->decision_total_found,
                v->decision_pending_count, v->decision_rejected_count,
                v->decision_explain_count, v->decision_locked_count,
                v->decision_accepted_count);
        for (int i = 0; i < v->decision_count && i < PROJECT_DECISIONS_MAX; ++i) {
            const ProjectDecision *d = &v->decisions[i];
            const char *cat = d->category < PROJECT_DECISION_CATEGORY_COUNT ? cat_names[d->category] : "other";
            const char *st_name = d->status < 5 ? status_names[d->status] : "pending";
            out_fmt(reply, "DECISION %016llx %s sev=%u %s %s:%u | %s | %s | %s\n",
                    d->fingerprint, cat, (unsigned)d->severity, st_name,
                    d->path, d->line, d->title, d->detail, d->note);
        }
    } else if (cstr_eq(op, "redirects")) {
        static const char *const cat_names[PROJECT_DECISION_CATEGORY_COUNT] = {
            "cap", "fallback", "footprint", "schema", "test", "note", "dep"
        };
        out_fmt(reply, "OK redirects=%d explain=%d locked=%d root=%s\n",
                v->decision_rejected_count, v->decision_explain_count,
                v->decision_locked_count, v->root);
        for (int i = 0; i < v->decision_count && i < PROJECT_DECISIONS_MAX; ++i) {
            const ProjectDecision *d = &v->decisions[i];
            if (d->status != PROJECT_DECISION_REJECTED && d->status != PROJECT_DECISION_EXPLAIN) continue;
            const char *cat = d->category < PROJECT_DECISION_CATEGORY_COUNT ? cat_names[d->category] : "other";
            const char *kind = d->status == PROJECT_DECISION_REJECTED ? "REDIRECT" : "EXPLAIN";
            out_fmt(reply, "%s %016llx %s %s:%u | %s | %s | %s\n",
                    kind, d->fingerprint, cat, d->path, d->line, d->title, d->detail,
                    d->note[0] ? d->note : (d->status == PROJECT_DECISION_EXPLAIN
                        ? "Explain why this was chosen and what alternatives exist"
                        : "Reconsider or revise this decision"));
        }
    } else if (g_rt.sup.timeline_paused || !host_supervisor_alive()) {
        out_fmt(reply, "ERR project_not_live\n");
    } else if (project_request(op)) {
        out_fmt(reply, "OK project_updated next_tick=1\n");
    } else {
        out_fmt(reply, "ERR project %s\n", project_current()->status);
    }
    return 1;
}

static int cmd_handle_apps(const CmdCtx *ctx) {
    OutBuf *reply = ctx->reply;
    if (g_rt.is_guest) {
        out_fmt(reply, "ERR host_only\n");
    } else if (ctx->argc == 1) {
        launcher_refresh();
        out_fmt(reply, "OK apps=%d\n", launcher_count());
        for (int i = 0; i < launcher_count(); i++) out_fmt(reply, "%d %s\n", i, launcher_path(i));
    } else if (ctx->argc == 2 && cstr_eq(ctx->arg, "log")) {
        u32 n = host_event_count();
        out_fmt(reply, "OK events=%u err_title=%s\n", n, host_last_error_title());
        if (host_last_error_detail()[0]) out_fmt(reply, "LAST_ERROR %s\n", host_last_error_detail());
        for (u32 i = 0; i < n; ++i) {
            const HostEventEntry *e = host_event_at(i);
            if (!e) continue;
            const char *lv = e->level == HOST_LOG_ERROR ? "ERROR"
                           : e->level == HOST_LOG_WARN  ? "WARN" : "INFO";
            out_fmt(reply, "#%llu %.2fs [%s] %s: %s\n", (u64)e->seq, e->time_sec, lv, e->category, e->message);
        }
    } else if (ctx->argc == 2 && cstr_eq(ctx->arg, "restart")) {
        if (g_rt.headless) {
            if (host_switch_app(g_rt.app_dir)) {
                out_fmt(reply, "OK app_restarted gen=%d\n", g_rt.active_gen);
            } else {
                out_fmt(reply, "ERR app_restart_failed %s\n", host_last_error_detail());
            }
        } else {
            launcher_queue_restart();
            out_fmt(reply, "OK restart_queued\n");
        }
    } else if (ctx->argc >= 2 && cstr_eq(ctx->arg, "preview")) {
        s8 cur = s8_from_cstr(ctx->cmd_line);
        (void)s8_next_word(&cur);
        (void)s8_next_word(&cur);
        s8 w_path = s8_trim(cur);
        char pbuf[256];
        s8_copy_z(w_path, pbuf, sizeof(pbuf));
        if (cstr_eq(pbuf, "stop")) {
            host_preview_unload();
            out_fmt(reply, "OK preview_stopped\n");
        } else if (cstr_eq(pbuf, "restart")) {
            const char *pp = host_control_preview_path();
            if (pp && pp[0] && host_preview_load(pp, 0)) {
                out_fmt(reply, "OK preview_restarted path=%s\n", host_control_preview_path());
            } else {
                HostControlView v;
                host_control_fill_view(&v);
                out_fmt(reply, "ERR preview_restart_failed %s\n",
                        v.preview_error[0] ? v.preview_error : "no preview applet active");
            }
        } else if (pbuf[0]) {
            if (host_preview_load(pbuf, 0)) {
                out_fmt(reply, "OK preview_loaded path=%s\n", host_control_preview_path());
            } else {
                HostControlView v;
                host_control_fill_view(&v);
                out_fmt(reply, "ERR preview_failed %s\n", v.preview_error);
            }
        } else {
            out_fmt(reply, "ERR usage_apps_preview\n");
        }
    } else if (ctx->argc >= 2 && cstr_eq(ctx->arg, "window")) {
        s8 cur = s8_from_cstr(ctx->cmd_line);
        (void)s8_next_word(&cur);
        (void)s8_next_word(&cur);
        s8 w_path = s8_trim(cur);
        char pbuf[256];
        s8_copy_z(w_path, pbuf, sizeof(pbuf));
        if (pbuf[0] && host_launch_new_window(pbuf)) {
            out_fmt(reply, "OK window_launched\n");
        } else {
            out_fmt(reply, "ERR window_launch_failed %s\n", host_last_error_detail());
        }
    } else if (g_rt.headless) {
        out_fmt(reply, "ERR graphical_split_only\n");
    } else if (ctx->argc == 2 && cstr_eq(ctx->arg, "show")) {
        launcher_toggle();
        out_fmt(reply, "OK visible=%d\n", launcher_visible());
    } else if (ctx->argc == 2) {
        const char *ae = NULL;
        i64 idx = cstr_parse_i64_prefix(ctx->arg, &ae);
        if (ctx->arg[0] >= '0' && ctx->arg[0] <= '9' && ae && *ae == '\0' && idx >= 0 && idx < (i64)launcher_count()) {
            launcher_select((int)idx);
            out_fmt(reply, "OK switch_queued\n");
        } else {
            out_fmt(reply, "ERR usage_apps\n");
        }
    } else {
        out_fmt(reply, "ERR usage_apps\n");
    }
    return 1;
}
#endif

static int cmd_handle_media_clock(const CmdCtx *ctx) {
    const char *end = NULL;
    i64 n = ctx->argc == 2 ? cstr_parse_i64_prefix(ctx->arg, &end) : -1;
    u64 total, position;
    b32 paused, playing;
    b32 reset = ctx->argc == 2 && cstr_eq(ctx->arg, "reset");
    if (!reset && (!end || *end || end == ctx->arg || n < 0 || n > 480000)) {
        out_fmt(ctx->reply, "ERR usage_media_clock\n");
    } else if (!g_rt.headless || !media_clock_step(reset ? 0 : (u32)n, reset, &total, &paused, &playing, &position)) {
        out_fmt(ctx->reply, "ERR clock_unavailable\n");
    } else {
        out_fmt(ctx->reply, "OK frames=%llu paused=%d playing=%d position=%llu\n", total, paused, playing, position);
    }
    return 1;
}

static int cmd_handle_fixture(const CmdCtx *ctx) {
    const char *rest = ctx->cmd_line;
    char name[33];
    int save = cstr_eq(ctx->arg, "save");
    if (ctx->argc != 3 || (!save && !cstr_eq(ctx->arg, "restore")) ||
        !parse_one_word(rest, NULL, 0, &rest) || !parse_one_word(rest, NULL, 0, &rest) ||
        !parse_one_word(rest, name, sizeof name, &rest) || parse_one_word(rest, NULL, 0, NULL)) {
        out_fmt(ctx->reply, "ERR usage_fixture\n");
        return 1;
    }
    const char *error = host_fixture(name, save);
    if (error) out_fmt(ctx->reply, "ERR fixture_%s\n", error);
    else out_fmt(ctx->reply, "OK fixture %s name=%s tick=%llu gen=%d\n",
                 ctx->arg, name, (u64)g_rt.committed_tick, g_rt.active_gen);
    return 1;
}

static int cmd_handle_timeline(const CmdCtx *ctx) {
    OutBuf *reply = ctx->reply;
    int rewind_cmd = cstr_eq(ctx->verb, "rewind");
    int replay = cstr_eq(ctx->verb, "replay");
    u64 cursor = g_rt.committed_tick, tip = g_rt.sup.history_total;
    int arg_is_uint = 0;
    u64 arg_val = 0;
    if (ctx->argc == 2 && ctx->arg[0] >= '0' && ctx->arg[0] <= '9') {
        const char *ae = NULL;
        i64 parsed = cstr_parse_i64_prefix(ctx->arg, &ae);
        if (ae && *ae == '\0' && parsed >= 0) {
            arg_is_uint = 1;
            arg_val = (u64)parsed;
        }
    }
    if (ctx->argc > 2 || (ctx->argc == 2 && ((!rewind_cmd && !replay) || !arg_is_uint))) {
        out_fmt(reply, "ERR usage_timeline\n");
        return 1;
    }
    if (cstr_cmp(ctx->verb, "timeline")) {
        if (cstr_eq(ctx->verb, "resume")) {
            if (!g_rt.sup.timeline_paused) {
                out_fmt(reply, "ERR not_paused\n");
                return 1;
            }
            host_timeline_resume();
        } else {
            u64 target = ctx->argc == 2 ? arg_val : rewind_cmd ? g_rt.sup.state_snapshot_frame : replay ? tip : cursor;
            if ((rewind_cmd && target > cursor) || (replay && target < cursor) || host_timeline_seek(target)) {
                out_fmt(reply, "ERR timeline_seek_failed\n");
                return 1;
            }
        }
    }
    out_fmt(reply, "OK timeline paused=%d base=%llu cursor=%llu tip=%llu\n", g_rt.sup.timeline_paused,
            (u64)g_rt.sup.state_snapshot_frame, (u64)g_rt.committed_tick,
            (u64)g_rt.sup.history_total);
    return 1;
}

static int cmd_handle_status_info(const CmdCtx *ctx) {
    OutBuf *reply = ctx->reply;
    const char *cmd_line = ctx->cmd_line;
    if (cstr_eq(cmd_line, "ping")) {
        out_fmt(reply, "OK pong app=%s gen=%d bounds=%d headless=%d overlay=%d\n",
                g_rt.app_dir, g_rt.active_gen, g_rt.use_bounds, g_rt.headless, g_rt.sup.overlay.active);
        return 1;
    }
    if (cstr_eq(cmd_line, "status")) {
        host_poll_binary_update(platform_now_sec());
        const char *phase = g_rt.sup.guest_dead ? "guest_dead" : (g_rt.sup.overlay.active ? "overlay" : "running");
        out_fmt(reply, "OK phase=%s app=%s split=1 guest_alive=%d guest_pid=%d gen=%d overlay=%d headless=%d bounds=%d history=%d history_total=%llu committed_tick=%llu recovery_error_stage=%s recovery_error_tick=%llu stopping=%d mcp_stdio=%d host_outdated=%d\n",
                phase, g_rt.app_dir,
                host_supervisor_alive(), (int)g_rt.sup.guest_pid, g_rt.active_gen,
                g_rt.sup.overlay.active, g_rt.headless, g_rt.use_bounds,
                g_rt.sup.history_len, (u64)g_rt.sup.history_total,
                (u64)g_rt.committed_tick,
                g_rt.sup.recovery_error_stage[0] ? g_rt.sup.recovery_error_stage : "none",
                (u64)g_rt.sup.recovery_error_tick,
                g_rt.sup.host_stop_requested, g_rt.mcp_stdio_on, g_rt.sup.host_outdated);
        if (g_rt.sup.overlay.active && g_rt.sup.overlay.summary[0])
            out_fmt(reply, "  overlay: kind=%s loc=%s:%d func=%s %s (use \"fault\" for snippet/bt)\n",
                    g_rt.sup.overlay.kind[0] ? g_rt.sup.overlay.kind : "fault",
                    g_rt.sup.overlay.src_file[0] ? g_rt.sup.overlay.src_file : "?",
                    g_rt.sup.overlay.src_line,
                    g_rt.sup.overlay.func[0] ? g_rt.sup.overlay.func : "?",
                    g_rt.sup.overlay.summary);
        return 1;
    }
    if (cstr_eq(cmd_line, "fault")) {
        if (!g_rt.sup.overlay.active) {
            out_fmt(reply, "OK fault none\n");
        } else {
            cmd_emit_fault_summary(reply, "OK fault");
        }
        return 1;
    }
    if (cstr_eq(cmd_line, "warnings")) {
        if (g_rt.sup.clang_mu) os_mutex_lock(g_rt.sup.clang_mu);
        out_fmt(reply, "OK gen=%d warnings=%d errors=%d done=%d\n",
                g_rt.sup.clang_gen, g_rt.sup.clang_warns, g_rt.sup.clang_errs, g_rt.sup.clang_done);
        if (g_rt.sup.clang_sample[0]) {
            usize slen = (usize)cstr_len(g_rt.sup.clang_sample);
            out_bytes(reply, g_rt.sup.clang_sample, slen);
            if (g_rt.sup.clang_sample[slen - 1] != '\n') out_char(reply, '\n');
        }
        out_fmt(reply, "END\n");
        if (g_rt.sup.clang_mu) os_mutex_unlock(g_rt.sup.clang_mu);
        return 1;
    }
    if (cstr_eq(cmd_line, "diff") || cstr_eq(cmd_line, "diff state")) {
        ctl_write_diff(reply);
        return 1;
    }
    if (cstr_eq(cmd_line, "inspect") || cstr_eq(cmd_line, "inspect state")) {
        const char *schema;
        const void *state;
        usize bytes;
        u64 tick;
        int gen;
        if (host_committed_view(&schema, &state, &bytes, &tick, &gen)) {
            char header[128];
            cstr_fmt(header, sizeof(header), "OK inspect state tick=%llu gen=%d bytes=%zu", (u64)tick, gen, bytes);
            ctl_write_state_dump_text(reply, schema, state, bytes, NULL, header);
        } else {
            out_fmt(reply, "ERR no_committed_state\n");
        }
        return 1;
    }
    return 0;
}

static int cmd_handle_lifecycle(const CmdCtx *ctx) {
    OutBuf *reply = ctx->reply;
    const char *cmd_line = ctx->cmd_line;
    if (cstr_starts_with(cmd_line, "guest_kill")) {
        i64 grace = 200;
        const char *end = NULL;
        i64 parsed = cstr_parse_i64_prefix(cmd_line + 10, &end);
        if (end && end != cmd_line + 10) grace = parsed;
        grace = Clamp(0, grace, 5000);
        int killed = host_supervisor_kill_guest((int)grace);
        out_fmt(reply, "OK guest_killed=%d grace_ms=%lld (reload to respawn)\n", killed, grace);
        return 1;
    }
    if (cstr_starts_with(cmd_line, "guest_restart")) {
        int noreplay = cstr_find(cmd_line + 13, "noreplay") != NULL;
        if (host_supervisor_alive()) host_supervisor_kill_guest(200);
        int saved_len = g_rt.sup.history_len;
        if (noreplay) {
            g_rt.sup.history_len = 0;
            g_rt.sup.history_head = 0;
            g_rt.sup.history_total = 0;
            g_rt.committed_tick = 0;
        }
        if (host_supervisor_respawn_with_replay() == 0) {
            g_rt.sup.overlay.active = 0;
            out_fmt(reply, "OK guest_restarted replayed=%d\n", noreplay ? 0 : saved_len);
        } else {
            out_fmt(reply, "ERR guest_restart_failed stage=%s tick=%llu committed_tick=%llu history_total=%llu\n",
                    g_rt.sup.recovery_error_stage[0] ? g_rt.sup.recovery_error_stage : "unknown",
                    (u64)g_rt.sup.recovery_error_tick,
                    (u64)g_rt.committed_tick,
                    (u64)g_rt.sup.history_total);
            if (cstr_eq(g_rt.sup.recovery_error_stage, "reproduced_crash") && g_rt.sup.overlay.active)
                host_format_fault_report(reply, NULL);
        }
        return 1;
    }
    if (cstr_eq(cmd_line, "host_restart")) {
        if (!g_rt.sup.exe_path[0] || !os_file_executable(g_rt.sup.exe_path)) {
            out_fmt(reply, "ERR host_restart_unavailable path=%s\n",
                    g_rt.sup.exe_path[0] ? g_rt.sup.exe_path : "unknown");
        } else {
            g_rt.sup.host_restart_requested = 1;
            g_rt.running = 0;
            out_fmt(reply, "OK host_restarting path=%s\n", g_rt.sup.exe_path);
        }
        return 1;
    }
    if (cstr_eq(cmd_line, "host_stop")) {
        g_rt.sup.host_stop_requested = 1;
        g_rt.running = 0;
        out_fmt(reply, "OK host_stopping (graceful; guest terminated first)\n");
        return 1;
    }
    if (cstr_eq(cmd_line, "host_kill")) {
        out_fmt(reply, "OK host_kill (immediate exit, no cleanup)\n");
        out_flush(reply);
        os_exit_immediate(70);
        return 1;
    }
    if (cstr_eq(cmd_line, "help") || cstr_eq(cmd_line, "usage")) {
        ctl_write_help(reply, NULL);
        return 1;
    }
    if (cstr_starts_with(cmd_line, "usage ")) {
        ctl_write_help(reply, cmd_line + 6);
        return 1;
    }
    if (cstr_starts_with(cmd_line, "help ")) {
        ctl_write_help(reply, cmd_line + 5);
        return 1;
    }
    return 0;
}

static int cmd_handle_record(const CmdCtx *ctx) {
    OutBuf *reply = ctx->reply;
    const char *cmd_line = ctx->cmd_line;
    if (cmd_line[6] != '\0' && cmd_line[6] != ' ') return 0;
    const char *sub = cmd_line[6] == ' ' ? cmd_line + 7 : "status";
    while (*sub == ' ') sub++;
    if (cstr_starts_with(sub, "start ")) {
        char out_path[256] = "";
        int fps = 30;
        const char *after_path = NULL;
        int n = parse_one_word(sub + 6, out_path, sizeof out_path, &after_path) ? 1 : 0;
        if (n == 1 && after_path) {
            const char *ef = NULL;
            i64 pf = cstr_parse_i64_prefix(after_path, &ef);
            if (ef && ef != after_path) {
                fps = (int)pf;
                n = 2;
            }
        }
        if (n < 1 || !out_path[0]) {
            out_fmt(reply, "ERR bad_args usage=\"record start <path.webm> [fps]\"\n");
        } else if (g_rt.headless) {
            out_fmt(reply, "ERR record_requires_window (headless mode has no GL framebuffer)\n");
        } else if (recorder_start(out_path, fps, g_rt.win_w, g_rt.win_h)) {
            RecorderStatus rs;
            recorder_get_status(&rs);
            g_rt.force_redraw = 1;
            out_fmt(reply, "OK record_started path=%s width=%d height=%d fps=%d encoder=%s\n",
                    rs.output_path, rs.width, rs.height, rs.fps, rs.encoder);
        } else {
            RecorderStatus rs;
            recorder_get_status(&rs);
            out_fmt(reply, "ERR record_start_failed error=\"%s\"\n",
                    rs.last_error[0] ? rs.last_error : "unknown");
        }
    } else if (cstr_eq(sub, "stop")) {
        recorder_stop();
        RecorderStatus rs;
        recorder_get_status(&rs);
        g_rt.force_redraw = 1;
        out_fmt(reply, "OK record_stopped path=%s frames=%u dropped=%u bytes=%llu encoder=%s%s%s\n",
                rs.output_path, rs.frames_captured, rs.frames_dropped,
                rs.bytes_written, rs.encoder,
                rs.last_error[0] ? " error=" : "",
                rs.last_error[0] ? rs.last_error : "");
    } else {
        RecorderStatus rs;
        recorder_get_status(&rs);
        out_fmt(reply, "OK record active=%d path=%s width=%d height=%d fps=%d frames=%u dropped=%u elapsed_ms=%u bytes=%llu encoder=%s\n",
                rs.active, rs.output_path[0] ? rs.output_path : "none",
                rs.width, rs.height, rs.fps, rs.frames_captured, rs.frames_dropped,
                rs.elapsed_ms, rs.bytes_written, rs.encoder[0] ? rs.encoder : "none");
    }
    return 1;
}

static int cmd_handle_audio(const CmdCtx *ctx) {
    OutBuf *reply = ctx->reply;
    const char *cmd_line = ctx->cmd_line;
    if (cstr_eq(cmd_line, "audio_stats")) {
        AudioStats as;
        MemoryZero(&as, sizeof(as));
        host_audio_stats(&as);
        const char *bn[] = {"none", "alsa", "pulse", "wasapi", "wasm", "null"};
        out_fmt(reply, "OK backend=%s running=%d sample_rate=%d channels=%d pushed=%llu dropped=%llu xruns=%llu clips=%llu peak=%.3f rms=%.3f\n",
                bn[as.backend_id <= 5 ? as.backend_id : 5], as.running, as.sample_rate, as.channels,
                (u64)as.frames_pushed, (u64)as.frames_dropped,
                (u64)as.xruns, (u64)as.clips, as.peak, as.rms);
        out_fmt(reply, "spectrum:");
        for (int i = 0; i < 32; i++) out_fmt(reply, " %.2f", as.spectrum[i]);
        out_fmt(reply, "\nEND\n");
        return 1;
    }
    if (cstr_starts_with(cmd_line, "audio_tone ")) {
        float f = 440.0f;
        int ms = 250;
        float v = 0.5f;
        const char *e1 = NULL, *e2 = NULL, *e3 = NULL;
        f64 pf = cstr_parse_f64_prefix(cmd_line + 11, &e1);
        if (e1 && e1 != cmd_line + 11) {
            f = (float)pf;
            i64 pms = cstr_parse_i64_prefix(e1, &e2);
            if (e2 && e2 != e1) {
                ms = (int)pms;
                f64 pv = cstr_parse_f64_prefix(e2, &e3);
                if (e3 && e3 != e2) v = (float)pv;
            }
        }
        i32 pushed = host_audio_tone(f, ms, v);
        out_fmt(reply, "OK audio_tone freq=%.1f ms=%d vol=%.2f frames=%d\n", f, ms, v, pushed);
        return 1;
    }
    if (cstr_starts_with(cmd_line, "audio_dump ")) {
        const char *path = cmd_line + 11;
        if (audio_dump_wav(path)) out_fmt(reply, "OK audio_dump path=%s\n", path);
        else out_fmt(reply, "ERR audio_dump_failed path=%s\n", path);
        return 1;
    }
    return 0;
}

static int cmd_handle_dump_set(const CmdCtx *ctx) {
    OutBuf *reply = ctx->reply;
    const char *cmd_line = ctx->cmd_line;
    if (!g_rt.is_guest && (cstr_starts_with(cmd_line, "dump state") ||
                           cstr_starts_with(cmd_line, "dump layout") ||
                           cstr_eq(cmd_line, "audit layout") ||
                           cstr_eq(cmd_line, "dump settings") ||
                           cstr_starts_with(cmd_line, "set settings ") ||
                           cstr_eq(cmd_line, "plugins"))) {
        if (ctl_forward_supervisor(reply, cmd_line) && cstr_starts_with(cmd_line, "set settings ")) {
            g_rt.force_redraw = 1;
        }
        return 1;
    }
    if (cstr_eq(cmd_line, "plugins")) {
#ifdef USE_LIBTCC_JIT
        Scratch sc = scratch_begin(NULL, 0);
        char *pbuf = scratch_push_array(sc.arena, char, 4096);
        StrBuf psb = sb_from_buf(pbuf, 4096);
        plugins_format_list(&psb);
        out_bytes(reply, psb.buf, (usize)psb.len);
        scratch_end(sc);
#else
        out_fmt(reply, "OK plugins=1\nPLUGIN slot=0 name=%s abi=2 gen=%d state_bytes=%llu bounds=%d caps=none app=%s\nEND\n",
                g_rt.guest.plugin_name[0] ? g_rt.guest.plugin_name : "app", g_rt.active_gen,
                (u64)g_rt.guest.app_state_sz, g_rt.use_bounds, g_rt.app_dir);
#endif
        return 1;
    }
    if (cstr_eq(cmd_line, "dump undo")) {
        MediaUndoListing list;
        media_list_undo(&list);
        i32 seq = list.cursor >= list.first && list.cursor < list.first + list.shown ? list.rows[list.cursor - list.first].seq : -1;
        out_fmt(reply, "OK undo cursor=%d seq=%d count=%d first=%d shown=%d\n",
                list.cursor, seq, list.count, list.first, list.shown);
        for (i32 i = 0; i < list.shown; ++i) {
            const MediaUndoRow *row = &list.rows[i];
            out_fmt(reply, "index=%d seq=%d kind=%s playlist_count=%u crop_count=%u has_track=%d track=0x%016llx\n",
                    list.first + i, row->seq, row->playback ? "playback" : "structural",
                    row->playlist_count, row->crop_count, row->has_track, (u64)row->track_hash);
        }
        out_fmt(reply, "END\n");
        return 1;
    }
    if (cstr_eq(cmd_line, "dump layout") || cstr_eq(cmd_line, "dump layout all")) {
        ctl_write_layout_dump(reply, &g_rt.draw_stream, 0);
        return 1;
    }
    if (cstr_eq(cmd_line, "dump layout text")) {
        ctl_write_layout_dump(reply, &g_rt.draw_stream, 1);
        return 1;
    }
    if (cstr_eq(cmd_line, "dump layout rects")) {
        ctl_write_layout_dump(reply, &g_rt.draw_stream, 2);
        return 1;
    }
    if (cstr_eq(cmd_line, "dump layout widgets")) {
        ctl_write_widget_dump(reply);
        return 1;
    }
    if (cstr_eq(cmd_line, "dump layout hash")) {
        ctl_write_layout_hash(reply, &g_rt.draw_stream);
        return 1;
    }
    if (cstr_eq(cmd_line, "audit layout")) {
        ctl_write_layout_audit(reply, &g_rt.draw_stream);
        return 1;
    }
    if (cstr_eq(cmd_line, "dump tooltip")) {
        out_fmt(reply, "OK tooltip=\"%s\"\nEND\n", g_rt.sup.last_tooltip);
        return 1;
    }
    if (cstr_starts_with(cmd_line, "widget_rect ")) {
        const char *q = cmd_line + 12;
        int cx = 0, cy = 0;
        if (fastc_find_widget_center(&g_rt.guest.app, q, &cx, &cy))
            out_fmt(reply, "OK x=%d y=%d\n", cx, cy);
        else
            out_fmt(reply, "ERR widget_not_found key=%s\n", q);
        return 1;
    }
    if (cstr_eq(cmd_line, "dump settings")) {
        const AppSettingsSnapshot *s = &g_rt.guest.committed_settings;
        out_fmt(reply, "OK settings\nwindow.title=%s\nwindow.size=%.9g,%.9g\nwindow.event_driven=%d\ntext.size=%.9g\nEND\n",
                s->title, s->window_size.x, s->window_size.y, s->event_driven ? 1 : 0, s->font_size);
        return 1;
    }
    if (cstr_starts_with(cmd_line, "set settings ")) {
        const char *p = cmd_line + 13;
        while (*p == ' ' || *p == '\t') p++;
        char field[64] = "";
        const char *after_field = NULL;
        if (!parse_one_word(p, field, sizeof field, &after_field)) {
            out_fmt(reply, "ERR bad_args cmd=set_settings expected=\"set settings <field> <value>\" hint=\"help set\"\n");
            return 1;
        }
        const char *val = after_field;
        while (*val == ' ' || *val == '\t') val++;
        int ok = 0;
        if (cstr_eq(field, "text.size")) {
            const char *end = NULL;
            float px = (float)cstr_parse_f64_prefix(val, &end);
            if (end != val && isfinite(px) && px >= 6.0f && px <= 128.0f) {
                g_rt.guest.app.text.size = px;
                ok = 1;
            }
        } else if (cstr_eq(field, "window.size")) {
            float w = 0, h = 0;
            if (parse_two_floats(val, &w, &h, 1) &&
                isfinite(w) && isfinite(h) && w >= 0.0f && h >= 0.0f && w <= 16384.0f && h <= 16384.0f) {
                g_rt.guest.app.window.size = (Vec2){w, h};
                ok = 1;
            }
        } else if (cstr_eq(field, "window.title") && val[0]) {
            char title[256];
            usize len = (usize)cstr_len(val);
            if (len >= 2 && val[0] == '"' && val[len - 1] == '"') {
                val++;
                len -= 2;
            }
            if (len >= sizeof(title)) len = sizeof(title) - 1;
            MemoryCopy(title, val, len);
            title[len] = '\0';
            MemoryCopy(g_rt.guest.app_title, title, len + 1);
            g_rt.guest.app.window.title = g_rt.guest.app_title;
            ok = 1;
        } else if (cstr_eq(field, "window.event_driven")) {
            if (cstr_eq(val, "0") || cstr_eq(val, "1")) {
                g_rt.guest.app.window.event_driven = (val[0] == '1');
                ok = 1;
            }
        }
        if (ok) {
            jit_settings_commit();
            g_rt.force_redraw = 1;
            const AppSettingsSnapshot *s = &g_rt.guest.committed_settings;
            out_fmt(reply, "OK settings\nwindow.title=%s\nwindow.size=%.9g,%.9g\nwindow.event_driven=%d\ntext.size=%.9g\nEND\n",
                    s->title, s->window_size.x, s->window_size.y, s->event_driven ? 1 : 0, s->font_size);
        } else {
            out_fmt(reply, "ERR invalid_setting field=%s valid=text.size,window.size,window.title,window.event_driven\n", field);
        }
        return 1;
    }
    if (cstr_eq(cmd_line, "dump state")) {
        ctl_write_state_dump_parsed(reply, g_rt.guest.state_parsed, g_rt.guest.app_state,
                                    (usize)g_rt.guest.app_state_sz, NULL, "OK");
        return 1;
    }
    if (cstr_starts_with(cmd_line, "dump state ")) {
        ctl_write_state_dump_parsed(reply, g_rt.guest.state_parsed, g_rt.guest.app_state,
                                    (usize)g_rt.guest.app_state_sz, cmd_line + 11, "OK");
        return 1;
    }
    if (cstr_eq(cmd_line, "dump input") || cstr_starts_with(cmd_line, "dump input ")) {
        const char *filter = (cmd_line[10] == ' ') ? cmd_line + 11 : NULL;
        ctl_write_frame_input(reply,
                              g_rt.in.has_prev_input ? &g_rt.in.prev_input : ctx->in_template,
                              filter);
        return 1;
    }
    return 0;
}

static int cmd_handle_step(const CmdCtx *ctx) {
    OutBuf *reply = ctx->reply;
    const char *cmd_line = ctx->cmd_line;
    if (cmd_line[4] != '\0' && cmd_line[4] != ' ') return 0;
    int steps = 1;
    float dt_ms = 16.6667f;
    if (cmd_line[4] == ' ') {
        const char *e1 = NULL, *e2 = NULL;
        i64 psteps = cstr_parse_i64_prefix(cmd_line + 5, &e1);
        int got = (e1 && e1 != cmd_line + 5) ? 1 : 0;
        if (got == 1) {
            steps = (int)psteps;
            f64 pdt = cstr_parse_f64_prefix(e1, &e2);
            if (e2 && e2 != e1) dt_ms = (float)pdt;
        }
        if (got < 1) {
            out_fmt(reply, "ERR bad_args cmd=step expected=\"step <frames:1..6000> [dt_ms:float]\"\n");
            return 1;
        }
    }
    if (steps <= 0) return 1;
    if (!g_rt.is_guest && !host_supervisor_alive() && g_rt.sup.overlay.reported) {
        cmd_emit_guest_dead(reply);
        return 1;
    }
    if (steps > 6000) steps = 6000;
    if (dt_ms <= 0.0f) dt_ms = 16.6667f;
    int crashed = 0;
    FrameOutput last_out;
    MemoryZero(&last_out, sizeof(last_out));
    for (int si = 0; si < steps; si++) {
        FrameInput sin;
        MemoryZero(&sin, sizeof(sin));
        input_prefill_frame(&sin, dt_ms * 0.001f);
        FrameOutput so;
        if (host_supervisor_step(&sin, &so, &crashed) < 0) {
            last_out = so;
            input_commit_frame(&sin);
            break;
        }
        last_out = so;
        input_commit_frame(&sin);
        if (crashed) break;
    }
    if (last_out.did_draw && !g_rt.headless) {
        backend_present(&g_rt.draw_stream, &last_out, g_rt.in.mouse_pos, g_rt.win_w, g_rt.win_h);
    }
    if (last_out.want_continuous_redraw) g_rt.force_redraw = 1;
    if (crashed) {
        cmd_emit_fault_summary(reply, "ERR runtime_crash");
    } else {
        out_fmt(reply, "OK steps=%d dt_ms=%.2f\n", steps, dt_ms);
    }
    return 1;
}

static int cmd_handle_probe(const CmdCtx *ctx) {
    OutBuf *reply = ctx->reply;
    const char *cmd_line = ctx->cmd_line;
    if (!cstr_starts_with(cmd_line, "probe ")) return 0;
    if (!g_rt.is_guest &&
        (cstr_starts_with(cmd_line + 6, "list") || cstr_starts_with(cmd_line + 6, "clear"))) {
        ctl_forward_supervisor(reply, cmd_line);
        return 1;
    }
    char sub[32] = "";
    const char *after_sub = NULL;
    if (!parse_one_word(cmd_line + 6, sub, sizeof sub, &after_sub)) {
        out_fmt(reply, "ERR bad_args cmd=probe expected=\"probe set <slot> <max_hits> <code> | probe list | probe clear [slot]\"\n");
        return 1;
    }
    if (cstr_eq(sub, "list")) {
        int any = 0;
        for (int i = 0; i < PROBE_SLOTS; i++) {
            ProbeSlot *ps = &g_probes[i];
            if (!ps->active && ps->hits == 0) continue;
            any = 1;
            out_fmt(reply, "slot=%d active=%d hits=%d max=%d last_frame=%llu last_hit=%s\n",
                    i, ps->active, ps->hits, ps->max_hits,
                    (u64)ps->last_frame, ps->last_hit);
        }
        if (!any) out_fmt(reply, "(no probes)\n");
        out_fmt(reply, "END\n");
    } else if (cstr_eq(sub, "clear")) {
        int slot = -1;
        const char *es = NULL;
        i64 pslot = cstr_parse_i64_prefix(after_sub, &es);
        if (es && es != after_sub) slot = (int)pslot;
        if (slot >= 0) {
            probe_clear(slot);
            out_fmt(reply, "OK probe_clear slot=%d\n", slot);
        } else {
            probes_shutdown_all();
            out_fmt(reply, "OK probe_clear_all\n");
        }
    } else if (cstr_eq(sub, "set")) {
        int slot = -1, max_hits = 0;
        const char *rest = cmd_line + 9;
        while (*rest == ' ') rest++;
        const char *endp = NULL;
        i64 sv = cstr_parse_i64_prefix(rest, &endp);
        if (!endp || endp == rest) {
            out_fmt(reply, "ERR bad_args cmd=probe_set expected=\"probe set <slot> <max_hits> <code>\"\n");
            return 1;
        }
        slot = (int)sv;
        rest = endp;
        while (*rest == ' ') rest++;
        i64 mh = cstr_parse_i64_prefix(rest, &endp);
        if (endp && endp != rest) {
            max_hits = (int)mh;
            rest = endp;
        }
        while (*rest == ' ') rest++;
        if (!g_rt.is_guest) {
            Scratch sc = scratch_begin(NULL, 0);
            s8 pkt = scratch_fmt(sc.arena, "probe set %d %d %s", slot, max_hits, rest);
            ctl_forward_supervisor(reply, (const char *)pkt.data);
            scratch_end(sc);
        } else {
            out_fmt(reply, "ERR guest_compile_disabled\n");
        }
    } else {
        out_fmt(reply, "ERR unknown_probe_sub got=%s valid=set,list,clear hint=\"help probe\"\n", sub);
    }
    return 1;
}

static void cmd_input_widget_action(OutBuf *reply, const char *raw, int is_click) {
    while (*raw == ' ' || *raw == '\t') raw++;
    char key[128] = "";
    usize len = (usize)cstr_len(raw);
    while (len > 0 && (raw[len - 1] == ' ' || raw[len - 1] == '\t')) len--;
    if (len >= 2 && raw[0] == '"' && raw[len - 1] == '"') {
        raw++;
        len -= 2;
    }
    if (len >= sizeof(key)) len = sizeof(key) - 1;
    MemoryCopy(key, raw, len);
    key[len] = '\0';
    if (!key[0]) {
        out_fmt(reply, "ERR bad_args cmd=input_%s_widget expected=\"input %s-widget <key|label>\" hint=\"dump layout widgets\"\n",
                is_click ? "click" : "hover", is_click ? "click" : "hover");
        return;
    }
    if (!host_supervisor_alive()) {
        cmd_emit_guest_dead(reply);
        return;
    }
    int cx = 0, cy = 0, found = 0;
    {
        char pkt[160], rbuf[256];
        cstr_fmt(pkt, sizeof(pkt), "widget_rect %s", key);
        if (host_supervisor_rpc(pkt, rbuf, sizeof(rbuf)) && parse_ok_xy(rbuf, &cx, &cy))
            found = 1;
    }
    if (!found) {
        out_fmt(reply, "ERR widget_not_found key=%s hint=\"dump layout widgets\"\n", key);
        return;
    }
    g_rt.in.mouse_pos.x = (float)cx;
    g_rt.in.mouse_pos.y = (float)cy;
    if (is_click) {
        g_rt.in.pending_mouse_down |= (1u << MOUSE_BUTTON_LEFT);
        g_rt.in.pending_mouse_up |= (1u << MOUSE_BUTTON_LEFT);
    }
    g_rt.force_redraw = 1;
    out_fmt(reply, "OK %s_widget=%s pos=%d,%d\n", is_click ? "click" : "hover", key, cx, cy);
}

static u32 input_parse_pipe_paths(const char *rest, char **paths, u32 cap) {
    u32 n = 0u;
    const char *cur = rest;
    while (cur && *cur && n < cap) {
        const char *sep = cur;
        while (*sep && *sep != '|') sep++;
        usize len = (usize)(sep - cur);
        while (len > 0u && cur[len - 1u] == ' ') len--;
        if (len > 0u) {
            char *dup = (char *)os_mem_alloc(len + 1u);
            if (dup) {
                MemoryCopy(dup, cur, len);
                dup[len] = '\0';
                paths[n++] = dup;
            }
        }
        cur = (*sep == '|') ? (sep + 1) : sep;
        while (*cur == ' ') cur++;
    }
    return n;
}

static void input_free_paths(char **paths, u32 n) {
    for (u32 i = 0; i < n; ++i) os_mem_free(paths[i]);
}

static int cmd_handle_input(const CmdCtx *ctx) {
    OutBuf *reply = ctx->reply;
    const char *cmd_line = ctx->cmd_line;
    if (cstr_starts_with(cmd_line, "input move ")) {
        int cx = 0, cy = 0;
        if (parse_two_ints(cmd_line + 11, &cx, &cy)) {
            g_rt.in.mouse_pos.x = (float)cx;
            g_rt.in.mouse_pos.y = (float)cy;
            g_rt.force_redraw = 1;
            out_fmt(reply, "OK move=%d,%d\n", cx, cy);
        } else {
            out_fmt(reply, "ERR bad_args cmd=input_move expected=\"input move <x:int> <y:int>\" hint=\"help input\"\n");
        }
        return 1;
    }
    if (cstr_starts_with(cmd_line, "input hover-widget ")) {
        cmd_input_widget_action(reply, cmd_line + 19, 0);
        return 1;
    }
    if (cstr_starts_with(cmd_line, "input click-widget ")) {
        cmd_input_widget_action(reply, cmd_line + 19, 1);
        return 1;
    }
    if (cstr_starts_with(cmd_line, "input mousedown ")) {
        int cx = 0, cy = 0;
        if (parse_two_ints(cmd_line + 16, &cx, &cy)) {
            g_rt.in.mouse_pos.x = (float)cx;
            g_rt.in.mouse_pos.y = (float)cy;
            if ((g_rt.in.held_mouse & (1u << MOUSE_BUTTON_LEFT)) == 0)
                g_rt.in.pending_mouse_down |= (1u << MOUSE_BUTTON_LEFT);
            g_rt.in.held_mouse |= (1u << MOUSE_BUTTON_LEFT);
            g_rt.force_redraw = 1;
            out_fmt(reply, "OK mousedown=%d,%d\n", cx, cy);
        } else {
            out_fmt(reply, "ERR bad_args cmd=input_mousedown expected=\"input mousedown <x:int> <y:int>\" hint=\"help input\"\n");
        }
        return 1;
    }
    if (cstr_starts_with(cmd_line, "input mouseup ")) {
        int cx = 0, cy = 0;
        if (parse_two_ints(cmd_line + 14, &cx, &cy)) {
            g_rt.in.mouse_pos.x = (float)cx;
            g_rt.in.mouse_pos.y = (float)cy;
            if ((g_rt.in.held_mouse & (1u << MOUSE_BUTTON_LEFT)) != 0)
                g_rt.in.pending_mouse_up |= (1u << MOUSE_BUTTON_LEFT);
            g_rt.in.held_mouse &= ~(1u << MOUSE_BUTTON_LEFT);
            g_rt.force_redraw = 1;
            out_fmt(reply, "OK mouseup=%d,%d\n", cx, cy);
        } else {
            out_fmt(reply, "ERR bad_args cmd=input_mouseup expected=\"input mouseup <x:int> <y:int>\" hint=\"help input\"\n");
        }
        return 1;
    }
    if (cstr_starts_with(cmd_line, "input rclick ")) {
        int cx = 0, cy = 0;
        if (parse_two_ints(cmd_line + 13, &cx, &cy)) {
            g_rt.in.mouse_pos.x = (float)cx;
            g_rt.in.mouse_pos.y = (float)cy;
            g_rt.in.pending_mouse_down |= (1u << MOUSE_BUTTON_RIGHT);
            g_rt.in.pending_mouse_up |= (1u << MOUSE_BUTTON_RIGHT);
            g_rt.force_redraw = 1;
            out_fmt(reply, "OK rclick=%d,%d\n", cx, cy);
        } else {
            out_fmt(reply, "ERR bad_args cmd=input_rclick expected=\"input rclick <x:int> <y:int>\" hint=\"help input\"\n");
        }
        return 1;
    }
    if (cstr_eq(cmd_line, "input mouse-back")) {
        g_rt.in.pending_mouse_down |= (1u << MOUSE_BUTTON_BACK);
        g_rt.in.pending_mouse_up |= (1u << MOUSE_BUTTON_BACK);
        g_rt.force_redraw = 1;
        out_fmt(reply, "OK mouse-back\n");
        return 1;
    }
    if (cstr_eq(cmd_line, "input mouse-forward")) {
        g_rt.in.pending_mouse_down |= (1u << MOUSE_BUTTON_FORWARD);
        g_rt.in.pending_mouse_up |= (1u << MOUSE_BUTTON_FORWARD);
        g_rt.force_redraw = 1;
        out_fmt(reply, "OK mouse-forward\n");
        return 1;
    }
    if (cstr_starts_with(cmd_line, "input mclick ")) {
        int cx = 0, cy = 0;
        if (parse_two_ints(cmd_line + 13, &cx, &cy)) {
            g_rt.in.mouse_pos.x = (float)cx;
            g_rt.in.mouse_pos.y = (float)cy;
            g_rt.in.pending_mouse_down |= (1u << MOUSE_BUTTON_MIDDLE);
            g_rt.in.pending_mouse_up |= (1u << MOUSE_BUTTON_MIDDLE);
            g_rt.force_redraw = 1;
            out_fmt(reply, "OK mclick=%d,%d\n", cx, cy);
        } else {
            out_fmt(reply, "ERR bad_args cmd=input_mclick expected=\"input mclick <x:int> <y:int>\" hint=\"help input\"\n");
        }
        return 1;
    }
    if (cstr_starts_with(cmd_line, "input click ")) {
        int cx = 0, cy = 0;
        if (parse_two_ints(cmd_line + 12, &cx, &cy)) {
            g_rt.in.mouse_pos.x = (float)cx;
            g_rt.in.mouse_pos.y = (float)cy;
            g_rt.in.pending_mouse_down |= (1u << MOUSE_BUTTON_LEFT);
            g_rt.in.pending_mouse_up |= (1u << MOUSE_BUTTON_LEFT);
            g_rt.force_redraw = 1;
            out_fmt(reply, "OK click=%d,%d\n", cx, cy);
        } else {
            out_fmt(reply, "ERR bad_args cmd=input_click expected=\"input click <x:int> <y:int>\" hint=\"help input\"\n");
        }
        return 1;
    }
    if (cstr_starts_with(cmd_line, "input nav ")) {
        const char *dir = cmd_line + 10;
        while (*dir == ' ' || *dir == '\t') dir++;
        if (cstr_eq(dir, "back")) {
            g_rt.in.pending_nav_back = 1;
            g_rt.force_redraw = 1;
            out_fmt(reply, "OK nav=back\n");
        } else if (cstr_eq(dir, "forward")) {
            g_rt.in.pending_nav_forward = 1;
            g_rt.force_redraw = 1;
            out_fmt(reply, "OK nav=forward\n");
        } else {
            out_fmt(reply, "ERR bad_args cmd=input_nav expected=\"input nav back|forward\" hint=\"help input\"\n");
        }
        return 1;
    }
    if (cstr_starts_with(cmd_line, "input scroll ")) {
        float sx = 0, sy = 0;
        if (parse_two_floats(cmd_line + 13, &sx, &sy, 0)) {
            g_rt.in.pending_wheel_x += sx;
            g_rt.in.pending_wheel_y += sy;
            g_rt.force_redraw = 1;
            out_fmt(reply, "OK scroll=%.1f,%.1f\n", sx, sy);
        } else {
            out_fmt(reply, "ERR bad_args cmd=input_scroll expected=\"input scroll <dx:float> <dy:float>\" hint=\"help input\"\n");
        }
        return 1;
    }
    if (cstr_starts_with(cmd_line, "input key ")) {
        char kname[32] = "";
        if (parse_one_word(cmd_line + 10, kname, sizeof kname, NULL)) {
            int kc = platform_keyname_to_keycode(kname);
            if (kc != KEY_NONE) {
                platform_key_mask_set(g_rt.in.pending_keys_down, kc);
                g_rt.force_redraw = 1;
                out_fmt(reply, "OK key=%s code=%d\n", kname, kc);
            } else {
                out_fmt(reply, "ERR unknown_key got=%s valid=left,right,up,down,pageup,pagedown,home,end,delete,space,enter,esc,backspace,tab,shift,ctrl,alt,a-z,0-9\n", kname);
            }
        } else {
            out_fmt(reply, "ERR bad_args cmd=input_key expected=\"input key <name>\" hint=\"help input\"\n");
        }
        return 1;
    }
    if (cstr_starts_with(cmd_line, "input keydown ")) {
        char kname[32] = "";
        if (parse_one_word(cmd_line + 14, kname, sizeof kname, NULL)) {
            int kc = platform_keyname_to_keycode(kname);
            if (kc != KEY_NONE) {
                if (!platform_key_mask_get(g_rt.in.held_keys, kc))
                    platform_key_mask_set(g_rt.in.pending_keys_down, kc);
                platform_key_mask_set(g_rt.in.held_keys, kc);
                g_rt.force_redraw = 1;
                out_fmt(reply, "OK keydown=%s code=%d\n", kname, kc);
            } else {
                out_fmt(reply, "ERR unknown_key got=%s\n", kname);
            }
        } else {
            out_fmt(reply, "ERR bad_args cmd=input_keydown expected=\"input keydown <name>\"\n");
        }
        return 1;
    }
    if (cstr_starts_with(cmd_line, "input keyup ")) {
        char kname[32] = "";
        if (parse_one_word(cmd_line + 12, kname, sizeof kname, NULL)) {
            int kc = platform_keyname_to_keycode(kname);
            if (kc != KEY_NONE) {
                if (platform_key_mask_get(g_rt.in.held_keys, kc))
                    platform_key_mask_set(g_rt.in.pending_keys_up, kc);
                platform_key_mask_clear(g_rt.in.held_keys, kc);
                g_rt.force_redraw = 1;
                out_fmt(reply, "OK keyup=%s code=%d\n", kname, kc);
            } else {
                out_fmt(reply, "ERR unknown_key got=%s\n", kname);
            }
        } else {
            out_fmt(reply, "ERR bad_args cmd=input_keyup expected=\"input keyup <name>\"\n");
        }
        return 1;
    }
    if (cstr_starts_with(cmd_line, "input text ")) {
        const char *txt = cmd_line + 11;
        int tlen = (int)(usize)cstr_len(txt);
        u32 room = (u32)HOST_TEXT_INPUT_MAX - g_rt.in.pending_text_len;
        u32 n = Min((u32)tlen, room);
        if (n > 0) {
            MemoryCopy(g_rt.in.pending_text + g_rt.in.pending_text_len, txt, n);
            g_rt.in.pending_text_len += n;
        }
        g_rt.force_redraw = 1;
        out_fmt(reply, "OK text_len=%u queued=%u\n", (unsigned)tlen, (unsigned)n);
        return 1;
    }
    if (cstr_starts_with(cmd_line, "input drop-at ")) {
        const char *p = cmd_line + 14;
        const char *ex = NULL, *ey = NULL;
        i64 dx = cstr_parse_i64_prefix(p, &ex);
        if (!ex || ex == p || *ex != ' ') {
            out_fmt(reply, "ERR bad_args cmd=input_drop_at expected=\"input drop-at <x> <y> <path>\"\n");
            return 1;
        }
        while (*ex == ' ') ex++;
        i64 dy = cstr_parse_i64_prefix(ex, &ey);
        if (!ey || ey == ex || *ey != ' ') {
            out_fmt(reply, "ERR bad_args cmd=input_drop_at expected=\"input drop-at <x> <y> <path>\"\n");
            return 1;
        }
        const char *path = ey;
        while (*path == ' ') path++;
        if (!path[0]) {
            out_fmt(reply, "ERR bad_args cmd=input_drop_at expected=\"input drop-at <x> <y> <path>\"\n");
            return 1;
        }
        host_set_drop_pos((f32)dx, (f32)dy);
        host_push_dropped_path(path);
        char *drops[HOST_DROP_MAX];
        u32 ndrops = host_take_dropped_paths(drops, HOST_DROP_MAX);
        f32 fx = 0.0f, fy = 0.0f;
        int has_pos = host_take_drop_pos(&fx, &fy);
        int handled = 0;
        if (ndrops > 0) {
            handled = media_handle_dropped_paths((const char *const *)drops, ndrops, has_pos, fx, fy);
            for (u32 di = 0; di < ndrops; ++di) os_mem_free(drops[di]);
        }
        g_rt.force_redraw = 1;
        out_fmt(reply, "OK dropped=%u handled=%d x=%lld y=%lld\n", (unsigned)ndrops, handled, (i64)dx, (i64)dy);
        return 1;
    }
    if (cstr_starts_with(cmd_line, "input drop ")) {
        const char *path = cmd_line + 11;
        while (*path == ' ') path++;
        if (!path[0]) {
            out_fmt(reply, "ERR bad_args cmd=input_drop expected=\"input drop <path>\"\n");
            return 1;
        }
        host_push_dropped_path(path);
        char *drops[HOST_DROP_MAX];
        u32 ndrops = host_take_dropped_paths(drops, HOST_DROP_MAX);
        int handled = 0;
        if (ndrops > 0) {
            handled = media_handle_dropped_paths((const char *const *)drops, ndrops, 0, 0.0f, 0.0f);
            for (u32 di = 0; di < ndrops; ++di) os_mem_free(drops[di]);
        }
        g_rt.force_redraw = 1;
        out_fmt(reply, "OK dropped=%u handled=%d\n", (unsigned)ndrops, handled);
        return 1;
    }
    if (cstr_starts_with(cmd_line, "input file-args ")) {
        const char *rest = cmd_line + 16;
        while (*rest == ' ') rest++;
        if (!rest[0]) {
            out_fmt(reply, "ERR bad_args cmd=input_file_args expected=\"input file-args <path1|path2...>\"\n");
            return 1;
        }
        char *paths[HOST_DROP_MAX];
        u32 n = input_parse_pipe_paths(rest, paths, HOST_DROP_MAX);
        int handled = media_handle_file_args((const char *const *)paths, n);
        input_free_paths(paths, n);
        g_rt.force_redraw = 1;
        out_fmt(reply, "OK file_args=%d paths=%u\n", handled, (unsigned)n);
        return 1;
    }
    if (cstr_starts_with(cmd_line, "input drag-hover ")) {
        const char *p = cmd_line + 17;
        const char *ex = NULL, *ey = NULL;
        i64 dx = cstr_parse_i64_prefix(p, &ex);
        if (!ex || ex == p || *ex != ' ') {
            out_fmt(reply, "ERR bad_args cmd=input_drag_hover expected=\"input drag-hover <x> <y> [path1|path2...]\"\n");
            return 1;
        }
        while (*ex == ' ') ex++;
        i64 dy = cstr_parse_i64_prefix(ex, &ey);
        if (!ey || ey == ex) {
            out_fmt(reply, "ERR bad_args cmd=input_drag_hover expected=\"input drag-hover <x> <y> [path1|path2...]\"\n");
            return 1;
        }
        const char *rest = ey;
        while (*rest == ' ') rest++;
        char *paths[HOST_DROP_MAX];
        u32 n = rest[0] ? input_parse_pipe_paths(rest, paths, HOST_DROP_MAX) : 0u;
        media_drag_hover_update((const char *const *)paths, n, 1, (f32)dx, (f32)dy);
        input_free_paths(paths, n);
        g_rt.force_redraw = 1;
        out_fmt(reply, "OK drag_hover=1 paths=%u x=%lld y=%lld\n", (unsigned)n, (i64)dx, (i64)dy);
        return 1;
    }
    if (cstr_eq(cmd_line, "input drag-leave")) {
        media_drag_hover_clear();
        g_rt.force_redraw = 1;
        out_fmt(reply, "OK drag_hover=0\n");
        return 1;
    }
    if (cstr_eq(cmd_line, "input verify-media")) {
        media_verify_presence();
        g_rt.force_redraw = 1;
        out_fmt(reply, "OK verify_submitted=1\n");
        return 1;
    }
    return 0;
}

static int cmd_handle_screenshot(const CmdCtx *ctx) {
    OutBuf *reply = ctx->reply;
    const char *cmd_line = ctx->cmd_line;
    if (!cstr_starts_with(cmd_line, "screenshot ")) return 0;
    const char *out_path = cmd_line + 11;
    FrameInput sin;
    MemoryZero(&sin, sizeof(sin));
    input_prefill_frame(&sin, g_rt.in.has_prev_input ? g_rt.in.prev_input.dt : 0.016f);
    sin.has_events = 1;
    int crashed = 0;
    FrameOutput sout;
    if (host_supervisor_step(&sin, &sout, &crashed) < 0) sout.did_draw = 0;
    input_commit_frame(&sin);
    if (sout.did_draw) {
        backend_present(&g_rt.draw_stream, &sout, g_rt.in.mouse_pos, g_rt.win_w, g_rt.win_h);
    }
    if (backend_save_screenshot(out_path, g_rt.win_w, g_rt.win_h)) {
        out_fmt(reply, "OK path=%s w=%d h=%d\n", out_path, g_rt.win_w, g_rt.win_h);
    } else {
        out_fmt(reply, "ERR screenshot_failed path=%s%s\n", out_path,
                g_rt.headless ? " reason=headless_no_gl" : "");
    }
    return 1;
}

static int cmd_handle_reload(const CmdCtx *ctx) {
    OutBuf *reply = ctx->reply;
    const char *cmd_line = ctx->cmd_line;
    if (cstr_starts_with(cmd_line, "reload plugin ") ||
        cstr_starts_with(cmd_line, "plugin load ") ||
        cstr_starts_with(cmd_line, "plugin unload ")) {
#ifdef USE_LIBTCC_JIT
        if (!host_supervisor_alive()) {
            out_fmt(reply, "ERR guest_unavailable\n");
        } else {
            ctl_forward_supervisor(reply, cmd_line);
        }
#else
        out_fmt(reply, "ERR jit_disabled\n");
#endif
        return 1;
    }
    if (cstr_eq(cmd_line, "reload") || cstr_eq(cmd_line, "reload force")) {
#ifdef USE_LIBTCC_JIT
        int force = cstr_eq(cmd_line, "reload force");
        if (!host_supervisor_alive()) {
            if (host_supervisor_respawn_with_replay() == 0) {
                g_rt.sup.overlay.active = 0;
                out_fmt(reply, "OK guest_respawned replayed=%d gen=%d\n",
                        g_rt.sup.history_len, g_rt.active_gen);
            } else {
                out_fmt(reply, "ERR guest_respawn_failed stage=%s tick=%llu committed_tick=%llu history_total=%llu\n",
                        g_rt.sup.recovery_error_stage[0] ? g_rt.sup.recovery_error_stage : "unknown",
                        (u64)g_rt.sup.recovery_error_tick,
                        (u64)g_rt.committed_tick,
                        (u64)g_rt.sup.history_total);
                if (cstr_eq(g_rt.sup.recovery_error_stage, "reproduced_crash") && g_rt.sup.overlay.active)
                    host_format_fault_report(reply, NULL);
            }
        } else {
            ctl_forward_supervisor(reply, force ? "reload force" : "reload");
        }
#else
        out_fmt(reply, "ERR jit_disabled\n");
#endif
        return 1;
    }
    return 0;
}

typedef struct {
    const char  *verb;
    b32          block_when_paused;
    CmdHandlerFn fn;
} CmdDispatch;

static const CmdDispatch g_cmd_table[] = {
#ifdef USE_LIBTCC_JIT
    { "project",       0, cmd_handle_project },
    { "apps",          0, cmd_handle_apps },
#endif
    { "media-clock",   1, cmd_handle_media_clock },
    { "fixture",       1, cmd_handle_fixture },
    { "rewind",        0, cmd_handle_timeline },
    { "replay",        0, cmd_handle_timeline },
    { "pause",         0, cmd_handle_timeline },
    { "resume",        0, cmd_handle_timeline },
    { "timeline",      0, cmd_handle_timeline },
    { "ping",          0, cmd_handle_status_info },
    { "status",        0, cmd_handle_status_info },
    { "fault",         0, cmd_handle_status_info },
    { "warnings",      0, cmd_handle_status_info },
    { "diff",          0, cmd_handle_status_info },
    { "inspect",       0, cmd_handle_status_info },
    { "guest_kill",    1, cmd_handle_lifecycle },
    { "guest_restart", 1, cmd_handle_lifecycle },
    { "host_restart",  0, cmd_handle_lifecycle },
    { "host_stop",     0, cmd_handle_lifecycle },
    { "host_kill",     0, cmd_handle_lifecycle },
    { "help",          0, cmd_handle_lifecycle },
    { "usage",         0, cmd_handle_lifecycle },
    { "record",        0, cmd_handle_record },
    { "audio_stats",   0, cmd_handle_audio },
    { "audio_tone",    0, cmd_handle_audio },
    { "audio_dump",    0, cmd_handle_audio },
    { "plugins",       0, cmd_handle_dump_set },
    { "dump",          0, cmd_handle_dump_set },
    { "audit",         0, cmd_handle_dump_set },
    { "widget_rect",   0, cmd_handle_dump_set },
    { "set",           0, cmd_handle_dump_set },
    { "step",          1, cmd_handle_step },
    { "probe",         0, cmd_handle_probe },
    { "input",         1, cmd_handle_input },
    { "screenshot",    0, cmd_handle_screenshot },
    { "reload",        1, cmd_handle_reload },
    { "plugin",        0, cmd_handle_reload },
};

/* ---- Core: one text verb line (mutable buffer; offsets into it are used) ---- */
int cmd_execute_line(char *cmd_line, OutBuf *reply, FrameInput *in_template) {
    char verb[24] = "", arg[32] = "";
    int argc = 0;
    const char *after_verb = NULL, *after_arg = NULL;
    if (parse_one_word(cmd_line, verb, sizeof verb, &after_verb)) {
        argc = 1;
        if (parse_one_word(after_verb, arg, sizeof arg, &after_arg)) {
            argc = 2;
            char extra[4];
            if (parse_one_word(after_arg, extra, sizeof extra, NULL)) argc = 3;
        }
    }

    CmdCtx ctx = {
        .cmd_line = cmd_line,
        .verb = verb,
        .arg = arg,
        .argc = argc,
        .reply = reply,
        .in_template = in_template,
    };

    for (usize i = 0; i < ArrayCount(g_cmd_table); ++i) {
        if (!cstr_eq(verb, g_cmd_table[i].verb)) continue;
        if (g_rt.sup.timeline_paused && g_cmd_table[i].block_when_paused) {
            out_fmt(reply, "ERR timeline_paused\n");
            return 1;
        }
        if (g_cmd_table[i].fn(&ctx)) return 1;
        break;
    }

    const char *known[ArrayCount(g_cmd_table)];
    for (usize i = 0; i < ArrayCount(g_cmd_table); ++i) known[i] = g_cmd_table[i].verb;
    const char *sug = platform_suggest(verb, known, (int)ArrayCount(known));
    out_fmt(reply, "ERR unknown_cmd got=%s%s%s valid=ping,reload,step,input,screenshot,dump,inspect,diff,fault,warnings,help hint=\"help\"\n",
            verb, sug ? " did_you_mean=" : "", sug ? sug : "");
    return 1;
}

/* ---- Core: newline-separated command batch -> reply stream ---- */
int cmd_execute_packet(const char *packet, usize len, FrameInput *in_template, OutBuf *reply) {
    Scratch sc = scratch_begin(NULL, 0);
    char *buf = scratch_push_array(sc.arena, char, len + 1);
    MemoryCopy(buf, packet, len);
    buf[len] = '\0';
    char *p = buf;
    while (*p) {
        while (*p == '\r' || *p == '\n') p++;
        if (!*p) break;
        char *line = p;
        while (*p && *p != '\r' && *p != '\n') p++;
        if (*p) *p++ = '\0';
        cmd_execute_line(line, reply, in_template);
    }
    scratch_end(sc);
    return 1;
}
