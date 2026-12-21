# FastC: start here

## Native scenarios (POSIX)

From the repository root, for an explicitly Python-free subset:

```sh
cmake --preset native -B build/scenarios -DFASTC_NATIVE_SCENARIOS_ONLY=ON
cmake --build build/scenarios --target fc_scenarios check_player_inputs
ctest --test-dir build/scenarios --no-tests=error
bin/fc_scenarios --list
bin/fc_scenarios --id musicplayer.font-cancel --repeat 6
```

`make test-musicplayer` rebuilds the Linux export and runs the native standalone handoff test plus PCM and player shards. For just the standalone test: `cmake --build build/native --target check_player_inputs && bin/fc_standalone_test`. Use isolated headless sessions, not GUI windows on the user’s desktop, unless explicitly requested.

`--group demo` selects the counter fixture. `--seed 1` rotates fixture order. Repeats use the same isolated Host; scenarios must restore their own preconditions. JSON lines report microseconds; setup is shared across repeats. Use the printed replay on failure. Both groups also run under `make test-all`.

[Task index](INDEX.md) · [Headless commands and C rules](AGENTS.md) · [Required UI discovery and tests](UI.md)

FastC runs editable C apps in a supervised Guest. Keep the Host alive while changing an app. Default split mode provides process crash isolation, not a security sandbox.

## ManagerC project browser
Launch `bin/fastc --app apps/managerc --stdio` in split mode. Press Ctrl+O for the project picker. Type a directory prefix, use arrows and Tab to complete it, Enter to open, or Escape to cancel. An empty field lists recent projects. Scroll the file list and source independently with the wheel or draggable scrollbars, and drag the center split divider (undoable with Ctrl+Z/Ctrl+Y); code wraps with a numbered gutter and revision-bound C syntax highlighting + token statistics in the source header (`apps/managerc/tokenize.h`). In the source pane, drag with the mouse or press Ctrl+A to select text, Ctrl+C to copy, and Ctrl+F to open the find bar (`Enter`/`Shift+Enter` for next/previous match, `Escape` to close). Stdio equivalents: `project open <root>`, `project cd <relative-dir>`, `project select <relative-file>`, `project status`. Selection takes effect on a live tick. The Host polls about every 200 ms; replay reads recorded revisions. Limits: 512 entries per directory and a 256 KiB source preview. The per-root Marshal file under XDG state (`managerc`) remembers the selection independently of FastC snapshots. Source files are not copied into project metadata.

## Pick up where you left off
Run `bin/fastc` or `tools/run-host.sh` without an app to reopen the last successful graphical split app (initially demo). Ctrl+P lists recent apps followed by direct `apps/` children with readable `app.c` and `app_state.h`. Use arrows and Enter, click, or Escape. Discovery does not guarantee compilation. Stdio: `apps`, `apps show`, `apps <index>`.

`--app` overrides selection. `--fresh` skips restoring on startup but still saves afterwards. Project-local recents and per-app Marshal snapshots live under XDG state storage. Checkpoints run every five seconds and on switch or graceful shutdown; paused timelines are not saved. Expect to lose recent changes on abrupt exit. Resume restores state and settings after setup, not input, history, or external effects. Headless sessions do not auto-resume.

## Discover only what you need
1. `bin/fastc --usage`: launch options.
2. Stdio `help`: command index; `help <command>`: syntax and examples.
3. `apps/demo/app.c`: minimal current guest API; `apps/controlpad/app.c`: broader widget/audio example.
4. Before UI work, run `find host/ui -type f` and `bin/reuse host/ui vlist scroll` (adapt terms). Inspect the implementation and a caller; check `include/fastc.h` and `include/fastc_widgets.h` for contracts.
5. `docs/RECOVERY_CONTRACT.md`: recovery guarantees and limits.

`usage [topic]` aliases `help [topic]`. `apps/features/app.c` is the concise feature tour (settings, state, layout, widgets, input and explicit audio). Advanced services remain discoverable through help/API headers. Do not infer commands from architecture proposals.

## Run and iterate
Build with `make fastc`. Launch `bin/fastc --app apps/demo --stdio`, or `tools/run-host.sh apps/demo`. Commands use ordinary stdin, replies stdout, diagnostics stderr. A persistent controller retains its stdin pipe. EOF ends command intake but leaves the GUI running; send `host_stop` for explicit shutdown. No named-pipe ownership or automatic stdin reopening.

Commands are plain text, one per line; replies end with `END`. Semicolons batch commands on a line (`probe set` bodies are exempt).

- `status`: liveness, attempted/committed progress, fault context (adds `hint=fault` when an overlay/fault is active).
- `fault`: symbolized file/line, memory/signal analysis (region, byte overshoot, nearest `AppState` field, `si_code`), triggering tick/input, 5-line source snippet, and module call stack for the active fault (also embedded directly in `ERR runtime_crash` and `reproduced_crash` replies).
- Edit app code/state, then `reload`; `warnings` for diagnostics.
- `dump state`, `dump settings`, `set settings <field> <value>`, `dump input`, `plugins`: inspect and adjust before guessing.
- `diff state`: compare the last two committed split ticks, including autonomous frames. Only changed fields and array elements appear. Reload and successful recovery start a fresh baseline.
- `dump layout widgets` (interactive widget keys, hitboxes, centers, labels) or `dump layout text` (geometry); `screenshot <absolute-path.png>`: visual verification.
- `input click-widget <key|label>; step 1; dump state` (or `input click 50 70; step 1`, `input move <x> <y>`, `input hover-widget <key|label>`): ordered input/action/inspection.
- `usage probe`: Host-compiled observers. Put `probe set 0 1 return st->counter > 0;` on its own line. Reinstall after reload or restart.
- `timeline` shows snapshot base, cursor and tip. `pause` stops autonomous ticks and watch reload. `rewind [tick]` restores from the latest snapshot; `replay [tick]` advances through recorded input. Targets are absolute, defaulting to base and tip respectively. Both leave execution paused. Use `inspect` for state, not screenshots: replay does not present frames. `resume` discards any remaining future, so replay to tip first to keep it. Split only; external effects and transient UI caches are not rewound.
- `guest_restart`: snapshot/replay recovery; `host_stop`: finish the session.

Guest files use `fastc.h`, an ordinary flat pointer-free `AppState` in `app_state.h`, optional `setup(App *, AppState *)`, and `draw(App *, AppState *)`. The host supplies fonts, widget storage, presentation, and schema/ABI plumbing. Widget pointers are frame-scoped; persistent data belongs in AppState. Setup is not rerun on hot reload. `ui_clicked` aliases `pressed` (fires on mouse press). Inspect the examples rather than copying the older microui lifecycle.

## Undo/redo and clipboard
Call `undo_push(app, ptr, size)` before mutating fields inside `AppState` and `undo_commit(app)` after the action completes. Built-in widgets (`ui_checkbox`, `ui_slider`, `ui_textbox`, `ui_dropdown`) automatically group edits. `ui_dropdown` updates `*preview` live while hovering/arrow-keying options and reverts cleanly on Escape/cancel. `Ctrl+Z` undoes; `Ctrl+Y` or `Ctrl+Shift+Z` redoes. History is bounded (8 MiB), stored as a split-mode snapshot sidecar for recovery/rewind, and cleared on hot reload.

In graphical X11 sessions, `Ctrl+V` pastes X11 `CLIPBOARD` text (`UTF8_STRING` with `XA_STRING` fallback) into text input, and `app->host->set_clipboard(text)` copies UTF-8 text up to 1 MiB (staged Guest→Host on commit in split mode).

## Drawing rectangles and clipped text
Linux graphical sessions require OpenGL 3.3 compatibility; headless sessions need no GL context. During `draw`, call `AppRect *r = app_rect(app, x, y, w, h, draw_color(80, 120, 220, 255));` or `app_text(app, x, y, clip, color, flags, fmt, ...)`. Returned `AppRect *` pointers are address-stable for the frame via chunked storage (never persist across frames). Edit `r->colors[4]` and `r->radii[4]` in TL, TR, BR, BL order, `border` for an inward outline and `softness` for edge smoothing. These are screen-clipped overlays after widgets, in submission order. See `apps/features/app.c` and `apps/managerc/treemap_view.h`.

For post-layout drawing call `ui_custom_draw(app, widget, fn, &ctx, sizeof(ctx))` each frame (safely copies `ctx` into frame storage) or set `widget->custom_draw` and `widget->draw_data` to live state. The callback receives `(App *, DrawRect bounds, void *data)` after `draw` returns. Submit only `app_rect` and `app_text` commands in screen coordinates; they are clipped to the visible widget and drawn before its children. Fully clipped widgets skip the callback.

## Verification and safety
Choose the lightest tier that covers your change, and run `make test-all` before handing off C changes:

```bash
make check                          # build + style lint + repetition advisory + units + change-selected native scenarios
make test                           # all units + all native scenarios
make test-all                       # build + full integration suite + gates + repetition advisory + timings
make test-platforms                 # rebuild and check Linux + Win64 exports + portability checks
```

`make check` is conservative: documentation/unit-only edits run every unit test; demo or musicplayer edits build and run only that scenario group; deletions, mixed groups, shared files, unknown paths or a missing base run all native scenarios. It prints the selected groups and reason, always rebuilds selected targets, runs the style linter (via `style_lint` on the build), prints the repetition advisory, and omits integration and full gates. Set `BASE=<commit>` to check/review committed work against that baseline. `make fastc` and `make build-tests` also run the style linter during the build and fail with `path:line` violations. See [Checking, lint and reuse stages](AGENTS.md#checking-lint-and-reuse-stages) for the tools, gates and reuse lookup. For direct CTest runs, configure and build test targets first, then use `--no-tests=error` so an empty selector cannot pass silently:

```bash
cmake --preset native
cmake --build build/native --target build_tests
ctest --preset native --no-tests=error -j$(nproc)
ctest --preset native --no-tests=error -R '^test-musicplayer-'
```

MusicPlayer tests are named `test-musicplayer-*` (three integration shards plus native units/scenarios); there is no single `test-musicplayer` test. Use native export with `make export APP=demo`; WASM requires its linker toolchain. Bounds checking and process isolation aid debugging, but are not a security sandbox. Read RECOVERY_CONTRACT.md: replay does not roll back external effects. Do not advertise universal crash recovery.

## Current versus planned architecture
Current: split Host/Guest runtime using Host-compiled sealed Linux modules, Guest-side loading and native C11 flat-POD schema migration (`host/schema.c` / `FCSC` v1), Host-owned window/audio and input history, co-loaded manifest plugins, and serialized snapshots. Recovery is not a complete log of external effects.

Use `inspect state` for the Host's last committed AppState, even after Guest death. `AppState` is parsed by FastC's native C11 flat-POD schema engine (`host/schema.c` / `FCSC` v1): pointer-free POD structs, nested POD structs, `#define`/`enum` array bounds, comments, no 256-byte field limit, and optional `@schema_version(N)` / `@rename_from(old)` annotations. Multi-plugin manifests/commands and restrictive sandboxing remain future work. `HOT_RELOAD_ARCHITECTURE.md` is a target design, not implemented behavior.

## Agent onboarding acceptance criteria
- A small feature-tour plugin demonstrating settings, persistent state, layout/styles, interaction/input, audio and service requests; group advanced facilities rather than burdening the minimal demo.
- Keep the example synchronized with executable smoke tests and feature-specific help.
- Every public entry point offers a concise usage/index and topic detail. CLI `--usage` and protocol `usage [topic]` must agree with implemented capabilities.
- Unknown commands return a suggestion and discovery hint. Avoid dumping long documentation on normal success.
- Document build/reload/inspect/recover/export paths and their actual limitations; no speculative APIs presented as working.
