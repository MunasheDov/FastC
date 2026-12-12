FASTC — LIVE-C AGENT DEVELOPMENT PLATFORM
==============================================
A 3-5 ms in-memory C JIT app platform for tight live iteration while a human
watches the desktop window.

1. QUICK START
--------------
Build the single `fastc` binary (host + stdio MCP):
  make fastc

Start the host ONCE and keep it running — it is a persistent workbench, not
a per-test process. Restart it ONLY when you edit platform code (host/,
include/, mcp/, backend). Plugin edits (apps/<name>/) never need a host
restart: they hot-reload in place.
  ./bin/fastc --app apps/<name> --mcp-stdio &
  (MCP tools appear in your harness; no ctl client anymore — UDP removed)

Useful host flags: `--size WxH`, `--headless` (no X11, for CI/agent tests),
`--no-watch` (disable 100ms auto-reload), `--mcp-stdio`, `--split`, `--jit-bench`.

2. WRITING A PLUGIN (`apps/<name>/`)
------------------------------------
Read `include/plugin_api.h` and `apps/demo/app.c` first. Create two files:
  - `app_state.h`: Pure-data `typedef struct { ... } AppState;` using flat
    Dependable C types (`int32`, `uint32`, `uint8`, `float`, `double`, 1D fixed
    arrays). No pointers or `#define` macros inside the struct. Schema changes
    migrate live across reloads via Unravel/Marshal (~0.1 ms).
  - `app.c`: 100% libc-free C (include ONLY `"plugin_api.h"` and `"app_state.h"`).
    Use `include/base.h` (`Arena`, `Temp`, `String8`, `StrBuf`, `Min`/`Max`/`Clamp`)
    and `microui` (`mu_draw_rect`, `mu_draw_box`, `mu_draw_text`, `mu_draw_icon`,
    `mu_button`, `mu_textbox`, etc.). Export:
      U32 app_api_version(void);
      U64 app_state_size(void);
      void app_init(void *state, mu_Context *ctx, const HostAPI *host);
      void app_reloaded(void *state, mu_Context *ctx, const HostAPI *host);
      FrameOutput app_step(void *state, Arena *arena, mu_Context *ctx, FrameInput in, InputPrev prev);
      void app_shutdown(void *state);

Built-in HostAPI & FrameInput highlights:
  - Input (prefilled per frame, karl2d vocabulary): `key_is_held(&in,k)`,
    `key_went_down(&in,k)`, `key_went_up(&in,k)`, `key_repeat(&in,k)`,
    `mouse_button_is_held/went_down/went_up(&in, MOUSE_BUTTON_*)`,
    `get_mouse_position/delta(&in)`, `get_mouse_wheel_delta[_horizontal](&in)`,
    `get_typed_runes(&in,&len)` (`KEY_LEFT/RIGHT/UP/DOWN/SPACE/ENTER/ESCAPE/SHIFT`
    or `'a'..'z'`, `'0'..'9'`). `prev` is the host-retained previous frame
    (NULL on frame 1). Text also feeds microui `mu_textbox`. Inspect with
    the `dump_input` MCP tool.
  - Multi-size fonts: `FONT_REGULAR_TAG`, `FONT_BOLD_TAG`, `FONT_SMALL_TAG`,
    `FONT_LARGE_TAG`, `FONT_TITLE_TAG` (pass `(S32)(usize)font` to `host->measure_text`).
  - RGBA textures: `host->upload_texture(id, w, h, rgba)` drawn via
    `mu_draw_icon(ctx, MU_ICON_TEX(id), rect, tint)`.
  - Time, RNG & saves: `in.dt`, `in.time_ns`, `host->rng_seed()`,
    `host->save_file` / `host->load_file` (scoped to `<app_dir>/.save/`),
    and `out.window_title`.
  - Audio: `host->audio_push(f32 interleaved, frames, channels)`,
    `host->audio_tone(freq_hz, ms, vol)`, `host->audio_stats(&AudioStats)`.
    Introspect headlessly via MCP `audio_stats` (backend, peak/RMS,
    32-band spectrum, xruns), `audio_tone` self-test, `audio_dump_wav`
    (last ~2s as .wav for offline checks). Linux: ALSA (real output);
    Windows/WASM: analysis-only stubs with identical API shape.
  - Standalone export: `make export APP=<name>` (native) and
    `make wasm APP=<name>` (freestanding wasm32, no emscripten; JS host page
    in export/wasm_host.js). Zero IPC/TCC in either.

3. LIVE ITERATION TOOLKIT (SORTED BY UTILITY)
---------------------------------------------
Edit `app.c` or `app_state.h`, then drive the running app without restarting:
Via MCP tools (host launched with --mcp-stdio; namespaced mcp__fastc__*):
  1. `reload`                  Synchronous ~3 ms compile + Marshal migrate + crash replay
                                     (skips if unchanged; use force variant to force)
  2. `warnings`                Async `clang -Wall -Wextra -Wshadow -Wconversion` check
  3. `dump_layout text|rects`  Exact pixel coords of drawn text/rects (cheap; check before screenshots)
  4. `screenshot /tmp/ui.png`  Fresh framebuffer PNG for visual inspection
  5. `eval '<C statements>'`   ~1.4 ms in-memory C assertions/state setup (`st, arena, ctx, host, procs, in, prev, out`)
  6. `step <N> [dt_ms]`        Run N deterministic frames immediately (no sleep races)
  7. `input_key/click/scroll/text`  Inject keyboard/mouse/text for the next frame
  8. `dump_state [field]`      Live Marshal dump of `AppState` (optional field substring filter)
     `dump_input`              Live Marshal dump of last completed `FrameInput`
  9. `batch`                   Several newline-separated commands in ONE call
     (atomic, ordered, replied together). Prefer batch over separate calls —
     queued input is consumed exactly once, so separate calls observe
     already-consumed (quiet) frames.
 10. `probe_set/list/clear`    Upload read-only observer C that fires after
     every step (`return 1` = hit; `out` text goes to status log). Slots 0..7,
     optional max_hits budget. In split mode probes live Guest-side and
     reload-respawn clears them (re-upload after recovery).
Scripted sessions (no Python needed): write one JSON-RPC object per line
to a file and feed it to a fresh host's stdin; replies come back one per
line on stdout, status/probe lines on stderr:
  {jsonrpc, id, method:initialize, params:{protocolVersion,...}}
  {jsonrpc, method:notifications/initialized}
  {jsonrpc, id, method:tools/call, params:{name:ping, arguments:{}}}
  ... close stdin to end the session (host_stop also exits cleanly).
Prefer this (or native mcp__fastc__* tools) over ad-hoc Python drivers.

Lifecycle (keep the host running; restart only for platform changes):
  - `status`                   Phase/liveness snapshot (guest pid, gen, history)
  - `guest_kill [grace_ms]`    Kill Guest only (split mode); Host stays up
  - `guest_restart [noreplay]` Respawn Guest + replay history to crashpoint
  - `host_stop`                Graceful Host shutdown — end of session ONLY
  - `host_kill`                Immediate Host exit, no cleanup — last resort
Never stop/kill the host for app-level issues: use guest_restart/reload.

TRANSPORT LAYERING
------------------
All control execution funnels through ONE transport-agnostic core
(host/cmd_core.c: cmd_execute_packet/line/eval/marshal). Adapters are thin:
  - MCP direct (mcp/main.c): `--mcp-stdio` on the host itself; stdio lines
    queue and execute on the frame loop via the same core (status lines go
    to stderr so stdout stays pure JSON-RPC)
  - MCP standalone (mcp/main.c): `bin/fastc mcp` with no host attached
    (initialize/tools work; app-needing calls return guidance errors)
  - UDP transport was REMOVED (2026-12 cleanup); re-add as an adapter later
    if wanted — cmd_core dispatch is untouched by transport choice
Swap/add transports by writing an adapter; never duplicate dispatch.

MCP MODE (`fastc mcp`, stdio only)
------------------------------------
Preferred: launch the host itself with `--mcp-stdio` and point the client
at THE HOST's stdio (one process):
  ./bin/fastc --app apps/<name> --mcp-stdio
`bin/fastc mcp` alone starts a standalone server with no app attached
(tools/list works; live tools return "no host attached" guidance).

Prospero (in ~/.config/prospero/prospero.ini):
  [mcp fastc]
  command = /home/munashe/Projects/FastC_DevTest/bin/fastc mcp

Project `.mcp.json` in the repo root (Claude Code style):
  {"mcpServers": {"fastc": {"command": "bin/fastc", "args": ["mcp"]}}}

Tools (bare names; harnesses expose them namespaced, e.g. Prospero's
mcp__fastc__ping): ping, status, guest_kill, guest_restart, host_stop,
host_kill, reload, step, eval, screenshot, dump_state,
dump_input, dump_layout, warnings, input_key, input_click, input_scroll,
input_text, batch, audio_stats, audio_tone, audio_dump_wav,
probe_set, probe_list, probe_clear. Legacy
fastc_-prefixed spellings still dispatch.
With no host attached (standalone), initialize/tools/list still work and
live calls return isError guidance. Trust note: eval and batch can mutate live
AppState — leave the server untrusted (asks first) unless the session is
yours alone.

4. SAFETY GUARANTEES (ON BY DEFAULT)
------------------------------------
  - libtcc `-b` array/pointer bounds checking + exact file:line backtraces.
  - Double-buffered `mprotect` frame arenas (dangling frame pointers fault immediately).
  - Automatic rollback of BOTH code and AppState on any trap + crash-frame replay.
  - Plain-text replies + log (`/tmp/fastc.log`), never JSON.
