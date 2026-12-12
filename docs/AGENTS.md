FASTC — LIVE-C AGENT DEVELOPMENT PLATFORM
==============================================
A 3-5 ms in-memory C JIT app platform for tight live iteration while a human
watches the desktop window.

1. QUICK START
--------------
Build the single `fastc` binary (host + `fastc ctl` client):
  make fastc

Start the host ONCE and keep it running (only restart if you edit host/ or include/):
  ./bin/fastc --app apps/<name> &
  bin/fastc ctl help

Useful host flags: `--size WxH`, `--headless` (no X11, for CI/agent tests),
`--no-watch` (disable 100ms auto-reload), `--udp-port <N>`, `--jit-bench`.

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
    `bin/fastc ctl dump input`.
  - Multi-size fonts: `FONT_REGULAR_TAG`, `FONT_BOLD_TAG`, `FONT_SMALL_TAG`,
    `FONT_LARGE_TAG`, `FONT_TITLE_TAG` (pass `(S32)(usize)font` to `host->measure_text`).
  - RGBA textures: `host->upload_texture(id, w, h, rgba)` drawn via
    `mu_draw_icon(ctx, MU_ICON_TEX(id), rect, tint)`.
  - Time, RNG & saves: `in.dt`, `in.time_ns`, `host->rng_seed()`,
    `host->save_file` / `host->load_file` (scoped to `<app_dir>/.save/`),
    and `out.window_title`.

3. LIVE ITERATION TOOLKIT (SORTED BY UTILITY)
---------------------------------------------
Edit `app.c` or `app_state.h`, then drive the running app without restarting:
  1. `bin/fastc ctl reload`                  Synchronous ~3 ms compile + Marshal migrate + crash replay
                                     (skips if unchanged; use `reload force` to force)
  2. `bin/fastc ctl warnings`                Async `clang -Wall -Wextra -Wshadow -Wconversion` check
  3. `bin/fastc ctl dump layout text|rects`  Exact pixel coords of drawn text/rects (cheap; check before screenshots)
  4. `bin/fastc ctl screenshot /tmp/ui.png`  Fresh framebuffer PNG for visual inspection
  5. `bin/fastc ctl eval '<C statements>'`   ~1.4 ms in-memory C assertions/state setup (`st, arena, ctx, host, procs, in, prev, out`)
  6. `bin/fastc ctl step <N> [dt_ms]`        Run N deterministic frames immediately (no sleep races)
  7. `bin/fastc ctl input key|keydown|keyup <k>` / `click|mousedown|mouseup <x> <y>` / `scroll <dx> <dy>` / `text <str>`
  8. `bin/fastc ctl dump state [field]`      Live Marshal dump of `AppState` (optional field substring filter)
     `bin/fastc ctl dump input`             Live Marshal dump of last completed `FrameInput`
  9. Batch commands in ONE packet (atomic, ordered, replied together):
     `printf 'input key left\nstep 1 16.67\ndump input\n' | bin/fastc ctl --batch`
     (or send `0x01` + binary Marshal packet). Prefer --batch over chaining
     separate `ctl` invocations with `&&` — queued input is consumed exactly
     once, so chained calls observe already-consumed (quiet) frames.

TRANSPORT LAYERING
------------------
All control execution funnels through ONE transport-agnostic core
(host/cmd_core.c: cmd_execute_packet/line/eval/marshal). Adapters are thin:
  - UDP (host/ctl_server.c): socket I/O only — `bin/fastc ctl ...` / `--batch`
  - MCP proxy (mcp/main.c): separate `bin/fastc mcp` process forwarding
    tool calls as ctl packets to a running host
  - MCP direct (mcp/main.c): `--mcp-stdio` on the host itself; stdio lines
    queue and execute on the frame loop via the same core (status lines go
    to stderr so stdout stays pure JSON-RPC)
Swap/add transports by writing an adapter; never duplicate dispatch.

MCP MODE (`fastc mcp`, stdio only)
------------------------------------
Two transports, same tools (see TRANSPORT LAYERING above):
  - Proxy: `bin/fastc mcp` speaks MCP on stdio and forwards to a separately
    running host over UDP. Start the host first, then point a client at it.
  - Direct: launch the host itself with `--mcp-stdio` and point the client
    at THE HOST's stdio (one process, no UDP hop):
      ./bin/fastc --app apps/<name> --mcp-stdio
    Prefer direct for agent loops (no socket, no second process).

Prospero (in ~/.config/prospero/prospero.ini):
  [mcp fastc]
  command = /home/munashe/Projects/FastC_DevTest/bin/fastc mcp

Project `.mcp.json` in the repo root (Claude Code style):
  {"mcpServers": {"fastc": {"command": "bin/fastc", "args": ["mcp"]}}}

Tools (bare names; harnesses expose them namespaced, e.g. Prospero's
mcp__fastc__ping): ping, reload, step, eval, screenshot, dump_state,
dump_input, dump_layout, warnings, input_key, input_click, input_scroll,
input_text, batch. Legacy fastc_-prefixed spellings still dispatch.
With no host reachable, initialize/tools/list still work and calls return
isError "host not reachable". Trust note: eval and batch can mutate live
AppState — leave the server untrusted (asks first) unless the session is
yours alone.

4. SAFETY GUARANTEES (ON BY DEFAULT)
------------------------------------
  - libtcc `-b` array/pointer bounds checking + exact file:line backtraces.
  - Double-buffered `mprotect` frame arenas (dangling frame pointers fault immediately).
  - Automatic rollback of BOTH code and AppState on any trap + crash-frame replay.
  - Plain-text replies + log (`/tmp/fastc.log`), never JSON.
