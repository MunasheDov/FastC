# FastC agent workflow

Read WORKFLOW.md first; use `bin/fastc --usage` and protocol `usage [topic]` for progressive discovery. Current APIs are in include/fastc.h; apps/demo is minimal, apps/features is the feature tour, and apps/controlpad demonstrates more UI/audio.

## Build and run
`make fastc`; launch `tools/run-host.sh apps/demo` or `bin/fastc --app apps/demo --stdio`. Keep a persistent Host for app iteration; restart for platform changes, not guest edits. A controller holds ordinary stdin open. Replies use stdout; diagnostics stderr. EOF stops input, not the GUI; `host_stop` ends the session. There is no FIFO ownership/reopening, MCP, or UDP transport.

## Guest code
Use fastc.h and app_state.h. AppState is flat pointer-free Marshal-compatible data. Export optional setup(App *, AppState *) and draw(App *, AppState *). No manual ABI size/version exports, globals for fonts, or microui initialization. Recursion is banned: always use iterative traversals with explicit bounded limits. UI helpers accept App * and return frame-scoped widget pointers. Host settings are separate from AppState. Setup is not rerun on hot reload. See GUEST_API_PLAN.md for current limits. For UI and data display, follow Edward Tufte's *The Visual Display of Quantitative Information* (high data-ink ratio, minimal chrome/chartjunk, proportional visual encodings, direct labeling, and restrained purposeful color), and ensure dropdowns always preview live on hover.

## Inspect and iterate
- `reload [force]`: compile/migrate without restarting Host.
- `warnings`: clang diagnostics.
- `dump state`, `dump settings`, `dump input`: inspect before guessing.
- `dump layout text`: geometry before screenshot; `screenshot <absolute-path.png>` captures via the app.
- `input click 50 70; step 1; dump state`: ordered operations. Commands are plain text, replies END-terminated. Use semicolons for batching; eval bodies contain C semicolons and are exempt.
- `usage eval`, `usage probe`: advanced debugging. Eval is restricted to --no-split. Split probes are Host-compiled observers; put each probe on its own line and reinstall after reload.
- `guest_restart`: recovery; `status`: liveness and attempted/committed progress; `fault`: symbolized location, memory/signal analysis, source snippet, and module call stack for active crashes.

All transport commands funnel through host/cmd_core.c. Never duplicate dispatch in adapters. Commands and protocol help must stay synchronized. Unknown commands should provide discovery hints.

## Verification and safety
Run make test-ui, test-render, test-recovery, and test-project after relevant changes. Use native export with make export APP=demo; WASM requires its linker toolchain. Bounds checking and process isolation aid debugging, but are not a security sandbox. Read RECOVERY_CONTRACT.md: replay does not reproduce arbitrary eval mutations or roll back external effects. Do not advertise universal crash recovery.

HOT_RELOAD_ARCHITECTURE.md is a target design, not implemented behavior. HOST_MODULE_MILESTONE.md records the next loading boundary and feasibility gate. Keep current behavior and future proposals clearly separated.
