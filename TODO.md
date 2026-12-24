# FastC & ManagerC — High-ROI Roadmap TODO

## Next up — Python removal is the near-term priority

- [ ] **1. Remove Python from the verification path.** [Native migration plan](docs/NATIVE_TEST_PLAN.md). Port every scenario and gate to C/CTest, with seeded-defect parity, timing evidence, and a Python-free checkout acceptance test; do not delete Python until parity is proven.
- [ ] **2. Native C scenario harness and memory-first fixtures.** [Native scenarios](docs/NATIVE_TEST_PLAN.md#1-native-scenarios). Prove warm isolation, deterministic media time, failure diagnostics and parity with representative Python scenarios.
- [ ] **3. Tiered CTest/gates and conservative change selection.** [Test tiers and gates](docs/NATIVE_TEST_PLAN.md#2-test-tiers-and-gates). Make the frequent path cheap while retaining explicit exhaustive verification and recorded timing budgets.
- [ ] **4. Keep local builds lean and portable.** [Toolchain, packaging and release](docs/NATIVE_TEST_PLAN.md#3-toolchain-footprint). Keep ordinary pushes CI-free; release artifacts must not require Python.

### Python removal inventory (migration ledger)

- [ ] **Tests to port:** `project_test.py`, `recovery_test.py`, `multi_plugin_test.py`, and `updater_test.py` (still registered CTest integration shards).
- [x] **MusicPlayer shards:** `tests/musicplayer_test.py` core/media/tags → `tests/native/musicplayer_{core,media,tags}.c` with shared `mp_harness` / `mp_fixtures`; Python shard removed.
- [x] **Runners/gates:** native `bin/repetition`, `bin/reuse`, `bin/style_check`, `bin/fc_gates`, `scripts/run_tests.sh`, `scripts/portability_check.sh`, and `scripts/check.sh`; Python runners and callers retired.
- [x] **Generators/tools:** `gen_i18n.py` → `bin/gen_i18n`; `gen_musicplayer_icon.py` → `bin/gen_musicplayer_icon`; `release_ci.py` → `scripts/release_ci.sh`; `record_git_demo.py`, `view_prof.py`, `agent_pilot.py`, `tests/agent_pilot_test.py`, and `tests/agent_pilot/` removed.

## Future fast-subagent experiments

- [ ] **Music Player output device dropdown.** Split backend enumeration, live default/hotplug notifications, mock-device scenarios and UI into independent tasks. Use stable endpoint IDs and a System default option. Refresh off the UI thread, preview safely, roll back on Esc, and handle disconnected outputs with visible fallback and recovery. Test unplug/replug and default changes during playback.
- [ ] **Remove GPU rendering from Music Player.** Use the existing software renderer, omit GPU backend dependencies from its standalone builds, and leave other apps unchanged. Compare rendering fidelity, frame latency, idle CPU, memory and executable size on Linux and Windows.

- [ ] **ManagerC binary cost treemap lens.** Give small agents separate tasks: extract byte attribution from release linker maps, reconcile totals including unattributed bytes, then reuse the existing treemap for file/module cost and regression deltas. Compare correctness, latency and context use against a baseline. Keep analysis data outside shipped binaries.

## Win32 & Standalone Polish

- [x] **Event-driven background wakeups (`backend_wake()`).** Add a lightweight wakeup hook (`PostMessageW(g_hwnd, WM_APP, 0, 0)` on Win32; self-pipe or `eventfd` polled alongside the X11 fd on Linux) so media/scan/updater/treemap workers wake `export/main.c` immediately instead of waiting on the 120ms/250ms poll cap, while keeping idle CPU at ~0%.
- [x] **Stop swallowing Windows system key shortcuts.** Forward unhandled `WM_SYSKEYDOWN` / `WM_SYSKEYUP` combos (such as Alt+F4 and Alt+Space) in `host/backend_win32_d3d11.c` to `DefWindowProcW` instead of unconditionally returning `0`, only suppressing default handling for app-consumed combos like Alt+Left/Alt+Right.
- [x] **Live repainting during Win32 resize/move drags.** Keep rendering during `DefWindowProcW`'s modal `WM_ENTERSIZEMOVE`..`WM_EXITSIZEMOVE` loop (e.g., via a timer or paint callback) so dragging a window border does not freeze/stretch the old backbuffer until mouse-up.
- [x] **Eliminate Win32 startup flash & hardcoded initial title.** Defer `ShowWindow()` until after the first `backend_present()` (or present an initial themed clear frame before showing), and replace the hardcoded `L"Music Player"` initial `CreateWindowExW` title in `host/backend_win32_d3d11.c` with the app's configured name.
- [x] **Win10 dark/light title bar sync & OS-default Music Player theme.** Fall back from `DwmSetWindowAttribute` attribute `20` to `19` for Win10 1809–1909 compatibility, sync the dark/light attribute with `UITheme::is_light` when the user switches themes, and default Music Player to Paper Light / Slate Dark matching the OS (`AppsUseLightTheme` / `WM_SETTINGCHANGE`) until the user explicitly chooses a theme.
- [x] **Automated Win32 icon & IPC validation + `backend_set_window_icon` fallback.** Verify `LoadImageW(..., MAKEINTRESOURCEW(1), IMAGE_ICON, ...)` and `HWND_MESSAGE` single-instance forwarding in `scripts/smoke_win.sh` (or a dedicated Win32 check), clean up loaded class icons on shutdown, and implement `backend_set_window_icon()` via `CreateIconIndirect` so exported Win32 apps without an `.rc` icon still get a taskbar/window icon.

## 0. Completed: UI Look & Feel + Text Rendering (FreeType + Classic Desktop Chrome)
- [x] Upgrade text rendering pipeline (FreeType2 `FT_LOAD_TARGET_LIGHT` hinted UTF-8 glyph atlas with kerning, dark-mode gamma alpha LUT, `JetBrainsMono` fallback, and bundled `Roboto` + `JetBrainsMono` fonts).
- [x] Upgrade UI styling & rendering primitives (tactile `UI_RAISED`/`UI_SUNKEN` bevels, crisp 1px chamfered borders, subtle drop shadows on floating menus/modals, vertical text centering, UTF-8 ellipsis truncation, and batched vertical-gradient `GL_QUADS`).
- [x] Polish ManagerC chrome & Tufte data-display hierarchy (cohesive spacing, aligned toolbar controls, crisp splitter grips, and clean empty/readout strips).

## 1. Completed: ManagerC Git History & Activity/Diff Color Lenses
- [x] Host-owned, revision-bound Git metadata service (`host/git.c`): branch, working-tree diff status, recent commit count/activity heat, recency timestamps, and primary authors on a non-blocking background worker thread.
- [x] Plug Git lenses into ManagerC's live-preview `Color` dropdown (`File type` | `Directory` | `Activity heat` | `Recency` | `Git diff`) using precomputed Oklab ramps and cached filetype/directory colors.
- [x] Persist per-project treemap preferences (hidden relative paths, `Bins: On/Off`, `Folders: On/Off`, `Metric`, `Color`) in `host/project_store.c`.
- [x] Raise `PROJECT_TREE_MAX` to 16,384 nodes (512 KiB names pool) with compact static BFS scan scratch and lazy per-tile coloring so large repos (e.g., `Ramshackle` at 6,002 nodes) load without truncation.

## 2. Completed: Quick-Jump & Typed Command Palette
- [x] `Ctrl+P` fuzzy Quick-Jump over all project files and folders backed by native `-O2` path builder and fuzzy ranker (`host/text_ops.c`).
- [x] `Ctrl+Shift+P` typed command palette discovering commands from descriptors (metric/color with same-frame live preview, hide/show filters, zoom targets, source toggle, open project) sharing a unified undoable command dispatcher with hotkeys and toolbar buttons.

## 3. Completed: Multi-Plugin Runtime & Manifests
- [x] Host multiple co-loaded plugins from a `plugins.conf` manifest (building on `ModuleDescriptor` ABI v2 + `plugins` command + `GMSG_AUX_PLUGIN` sealed `memfd` loading) with independent hot-reload (`reload plugin <name>`), Marshal state migration, copy-out state reads (`plugin_state_copy`), command dispatch (`plugin_send`), and bounded outbox messaging (`plugin_publish`/`plugin_poll_outbox`), covered by `make test-plugins`.
- [ ] Promote treemap, tokenizer, or git engine into independent plugins only where caching, failure isolation, or reload cost justifies it.

## 4. Remove Transitional `microui` Encoder & Enable Event-Driven ManagerC
- [x] Replace `third_party/microui` as the intermediate draw command encoder in `host/ui.c` with a direct FastC pointer-free draw stream (`include/draw_stream.h`, removing `third_party/microui`, the 256 KiB `MU_COMMANDLIST_SIZE` cap, and legacy `SYM(mu_...)` symbols).
- [x] Opt `apps/managerc` into `app->window.event_driven = 1` for ~0% idle CPU while maintaining full VSync responsiveness on pointer motion/scrolling, drag inertia, and Host project polling.

## 5. Completed: Live Options Drawer, Relative Git Diff Ramps & INI Config Sync
- [x] Unobtrusive right-side live Options drawer (`Ctrl+,` / `Options` button) allowing real-time adjustment of relative Git diff color styles (`Intensity`, `Magnitude ramp`, `Net +/- ramp` with distinct non-gray midpoint, log/linear scaling, intensity, center hue/chroma), treemap defaults, font size, animation speed, and filetype Oklch hues (`[colors]`).
- [x] Bidirectional Prospero-style INI synchronization (`~/.config/managerc/managerc.ini` + `<project_root>/.managerc.ini`) with comment/order-preserving in-place edits, live disk reload, and non-fatal diagnostics.

## 6. Completed: ManagerC Arbitrary Data Views (`raddbg`-Inspired Multi-Pane System)
- [x] Replace the fixed `[Files | Treemap | Source]` layout with a flat iterative SoA binary split tree (`apps/managerc/views.h`) and unified 32px pane headers with live-preview View switcher dropdowns so any pane can host a Treemap (including independent side-by-side Treemaps), virtualized Git Diff viewer (`apps/managerc/diff_view.h` backed by async Host `git diff`), sortable Metrics Table (`apps/managerc/table_view.h` backed by `-O2` iterative heapsort), Source view, or Files view.
- [x] Persist file metrics and `#include`/import target hashes to disk (`metrics-<hash>.bin`), compute in-project `fan_in`/`fan_out` coupling, and add the live-preview `Coupling` treemap color lens.

## 7. Formal Verification Note: Try CBMC on Pure `-O2` Kernels
- [ ] Evaluate `CBMC` (bounded model checking, `apt install cbmc`) as a `make verify` target for our pure, allocation-free, non-recursive `-O2` kernels (`host/text_ops.c`, `include/treemap.h`, `include/oklab.h`). Keep production C free of proof annotations by placing small symbolic harnesses in `tests/verify/` to prove absence of out-of-bounds accesses, NULL dereferences, signed overflows, and division by zero before ever considering removing `-fsanitize-trap=array-bounds,object-size`.

## 8. Completed: Agent Decision & Assumption Inbox (Human Judgment Triage)
- [x] Deterministic Host diff-scanner (`host/decisions.c`) extracting high-signal judgment calls from git diffs and commit ranges (`Working tree`, `Last commit`, `Last 5 commits`, `Since checkpoint`): new/changed hard caps & limits, silent drops/fallbacks, external footprint (paths, subprocesses, env vars, bindings), public schema/ABI changes, weakened/removed test assertions, and structured agent decision notes.
- [x] Persistent per-project triage state & checkpoint SHA (`decisions-<hash>.conf`), `.managerc_contracts` promotion for locked rules (feeding programmatic agent verification gates), and one-click clipboard export of structured redirect prompts for agents.
- [x] ManagerC `Decisions` view pane (`apps/managerc/decision_view.h`) with live-preview scope/filter dropdowns, Tufte-density triage cards (`Accept`, `Lock`, `Redirect` with inline note, `Peek` to exact file/line), keyboard navigation, and `fastc ctl` / CLI inspection.

## 9. Completed: Native C Moldable Workbench & Programmatic Verification Gates
- [x] Define a clean `ViewPlugin` pane contract (`plugin_draw_pane`, `plugin_query`, `plugin_info`, live `plugin load` / `reload plugin` / `plugin unload` via `fastc ctl` or `plugins.conf`) so any single-file C visualization or analysis plugin compiles via TCC and hot-loads live into ManagerC with crash isolation and Marshal state migration; shipped Tufte Hotspots & Coupling scatter plot (`apps/managerc/plugins/hotspots/`), hot-reloadable Decision Scanner (`apps/managerc/plugins/decision_scanner/`), and WebM Video Recorder (`apps/managerc/plugins/recorder/`).
- [x] Pair with programmatic headless verification gates (`make gate` / ``bin/fc_gates`, `scripts/check_cross.sh`, `bin/style_check``): Spall latency budgets (`bin/prof_dump --budget` / `--budget-steady` / `--budget-avg`), `audit layout` (duplicate sibling keys, out-of-viewport widgets/text, opaque-occlusion-aware text overlaps), frame-1 visual-effect stale-frame detection (`dump layout hash`), async `clang` zero-error check, and `fastc redirects --check` + `.managerc_contracts` integrity validation.

## 10. Completed: Style/Boundary Cleanup, Linter Lens, Plugin UI Restore & Fast Test Suite
- [x] Normalized typedefs (`i8..i64`, `u8..u64`, `f32/f64`, `b32`, `isize/usize/uptr`, `s8`), eliminated libc calls outside OS boundary files, added `FASTC_PRINTF` / `-Werror=format`, and pushed all POSIX includes out of `host/`, `include/`, `apps/`, and `export/` behind `host/os.h` + `host/os_linux.c`.
- [x] Added native zero-libc C linter (`host/style_lint.h`) + ManagerC `Linter` Oklab heat map lens with line-level violation tooltips.
- [x] Added app-owned auxiliary plugin state + key-path `UIStateSnapshot` (open dropdowns, keyboard highlight, scroll, trigger rect, focus) restoration across restarts, crashes, and hot-reloads (`GuestSnapshotHeader` v2).
- [x] Converted `Makefile` to incremental `.o` builds under `build/.obj/` (`-MMD -MP`), parallelized ``bin/fc_gates`, `scripts/check_cross.sh`, `bin/style_check``, and added parallel `make test-all` with `test_timings.tsv` logging (`25.0s -> 6.7s`).

---

## Active Ordered Milestones

### Milestone 1 — Completed: Quick Polish & UI Ergonomics Foundation
- [x] Linter treemap lens: detect files with linter exclusions (`OS_LAYER_FILES`, `third_party/`, `export/wasm-shim/`, `build/`, `bin/`, `include/base.h`), color them distinctly (muted grayish-blue), and explain the exclusion + source filepath (`scripts/style_check.py`) in their tooltip/readout.
- [x] Remove the needless `"clean"` subtitle non-data ink from treemap tiles (color encoding + hover tooltip already convey clean status).
- [x] Eliminate dead space between elements in lists and list-like widget layouts (`host/ui.c` + dropdowns, file lists, metrics table, decision cards, palette/picker) by assigning every pixel of inter-item gap to an adjacent item's hit region.

### Milestone 2 — Completed: Semantic Compression, `sane_cpp` / Chris Wellons Cleanup & Dual Scratch Arenas
- [x] Add thread-local dual scratch arenas (`host/scratch.h`, `host/scratch.c`, `scratch_begin`/`scratch_end`, 4coder / Allen Webster model) backed by `os_vm_reserve` + on-demand 64 KiB `os_vm_commit`, TLS exit cleanup, high-water-mark tracking, optional `0xCD`/`0xDD` poisoning, Spall commit markers, and `make test-scratch` (ASan/UBSan verified); adopted across `host/project.c`, `host/cmd_core.c`, `host/guest.c`, `host/fault_report.c`, `host/handoff.c`, `host/jit_host.c`, `host/main.c`, and `host/plugins.c`.
- [x] Semantic compression & Chris Wellons cleanup pass: removed remaining `<stdio.h>`/`<stdlib.h>`/`<string.h>` from `host/host_internal.h` via `OutBuf` + `os.h`, split `host/guest.c` (`3,215 -> 2,565` lines) by extracting `host/fault_report.c` and `host/handoff.c`, deduplicated supervisor RPC forwarding (`ctl_forward_supervisor`), tightened `LIBC_CALL_RE` in `scripts/style_check.py` + `host/style_lint.h` to cover all stdio/stdlib/string/mem calls, and locked all 6 style & boundary rules permanently at `0/0`.

### Milestone 3 — Completed: Promote Treemap to a Real Plugin + Direct File-Click Navigation
- [x] Extract Treemap into `apps/managerc/plugins/treemap/` so lens settings live inside the treemap pane instead of the outer app toolbar, supporting multiple independent instances per app.
- [x] Left-clicking a file tile in the treemap enters the file directly (with Back/Forward history returning to the treemap at its prior zoom).
- [x] Middle-clicking a file tile opens it in a new pane/tab (integrated with Milestone 4's tab system).

### Milestone 4 — Completed: EssenceOS Windowing/Tabs Model & Panel Chrome Workshop
- [x] Explore and implement an EssenceOS-inspired windowing/tab UX model (clean tabbed containers, split/floating panes, keyboard & mouse tab lifecycle, middle-click open in new tab).
- [x] Workshop panel selection highlight and pane headers/borders (exploring a treemap-directory-wrapper-inspired subtle Oklab tinted header + crisp hairline border, with an Options drawer toggle to A/B styles live).

### Milestone 5 — Completed: UI Architecture Research, Synthesis & Unified Design System
- [x] Research EssenceOS (nakst / Luigi), File Pilot (Voidstar), `raddbg` (`UI_Box` fat-struct widget pipeline), web browsers (Chrome/Firefox/Arc/Vivaldi), classic OS UIs (Plan 9/Acme, Oberon, BeOS/Haiku, NeXTSTEP/Ranger Miller columns, Xerox Star, Mac HIG), Jef Raskin (*The Humane Interface*), and Edward Tufte (*VDQI* / *Envisioning Information*), and audit ManagerC's current UI fractures in `docs/UI_DESIGN_SYNTHESIS.md`.
- [x] Workshop & align on open UX decisions in `docs/UI_DESIGN_SYNTHESIS.md` (collapsible left file rail `Ctrl+B` + Ranger-style 3-column Miller view `miller://`, clean single-seam panel chrome, semantic button importance roles, classical recessed-square vector checkboxes, internal View URIs exposed in Command Palette/CLI only, universal undo or confirm dialog).
- [x] Phase 5A: Upgraded `host/ui.c` + `include/fastc.h` to a unified `UIWidget` fat-struct pipeline (`UI_DRAW_CHECKBOX`, `UI_CHECKED`, `UI_ICON_RIGHT`, `UI_FOCUS_UNDERLINE`, `UI_LAYOUT_ROW`), semantic `UIRole` styling (`QUIET`/`SECONDARY`/`PRIMARY`/`DANGER`/`CHECKBOX`/`PILL`/`DROPDOWN`), shared Oklab `UITheme` (`ui_theme()`, `ui_apply_role()`, `ui_box()`), and classical 13x13 recessed-square vector checkboxes (`ui_checkbox`), eliminating the blue `Open`/toggle clash across ManagerC.
- [x] Phase 5B: Panel chrome & layout diet (`Tonal lift`, calmed `Oklab wrapper`, `Minimal hairline`, quiet borderless-at-rest header controls, migrated `graph`/`hotspots`/`recorder` to `plugin_draw_header` + `plugin_draw_pane_ex` + `ui_theme()` + classical checkboxes, collapsed Treemap readout into single 24px global footer, removed invisible `source_focus` toggle).
- [x] Phase 5C: Unified `(view, path)` View URI engine (`apps/managerc/view_uri.h`), 4-slot LRU Guest multi-doc/multi-diff cache (`apps/managerc/doc_cache.h`) with zero `/dev/shm` bloat, universal click verbs across Treemap + Decisions `Peek` + Table + Files, unified `Ctrl+Z`/`Ctrl+Y` Decisions undo (`decision_tx` + Host `decision-snap`/`decision-goto`), reusable `MODAL_CONFIRM` gating `Reset managerc.ini`, collapsible `Ctrl+B` file rail, and Ranger-style 3-column Miller view (`apps/managerc/miller_view.h`).
- [x] Phase 5D: Cross-pane tab drag with drop-zone split/dock/tear-off previews (`apps/managerc/views.h` + `app.c`), `Ctrl+Shift+T` closed-tab reopen stack, and unified `Ctrl+P` Omnibar (open tabs + files/folders + `>` commands + `@` recent projects + `view://` URIs).

### Milestone 6 — Completed: Viewer Capabilities, Binary `TargetRef`, & Unified Action/Keymap System
- [x] Extend the Host/Plugin ABI (`include/plugin_api.h`, `host/plugins.c`, `host/jit_host.c`) with flat-POD binary `TargetRef` (24-byte rescan-healing target), `ViewerCap` (format/extension/target capability registration via `plugin_viewer_caps()`), and universal `PluginAction` (`verb`, `placement`, `target`).
- [x] Build ManagerC's unified `ViewerRegistry` capability ranker (`apps/managerc/actions.h`) and declarative `(trigger, require_ctx, forbid_ctx) -> (ActionId, Placement)` keymap engine (`apps/managerc/keymap.h`) with per-frame `ContextBits` (preventing bare-key leaks inside `CTX_TEXT_INPUT`).
- [x] Migrate ManagerC's scattered keyboard/mouse handlers (`app.c`, `palette.h`, `treemap`, `decision_view.h`, `miller_view.h`, `table_view.h`, `source.h`), auto-generate right-click `"Open in <Viewer>"` menus and footer/palette hotkey hints from the single keymap & capability registry, and keep text URIs strictly as an edge adapter (`managerc.ini` `[viewers]` overrides + Command Palette/CLI).

### Milestone 7 — Completed: Music Player UX Polish & Stable Live Font-Size Dropdown
- [x] Replace scrubber-overlapping `[`/`]` crop brackets with dedicated **white** draggable crop pins/knobs cleanly offset from the scrubber rail (no input ambiguity with seeking; accent on hover/drag).
- [x] Remove unused selection semantics in the Music & Playlist listers: single-click plays immediately, gutter drag-paints transfers, and `Shift+click` transfers (add/remove) cleanly with undo.
- [x] Add per-widget `UIWidget.font_px` override (`ui_push_font_px`/`ui_pop_font_px`) in `host/ui.c` + a live-preview **Font Size** dropdown in Music Player whose own trigger and popup stay at a steady 14px font size while the rest of the app scales live on hover/arrow-keys (reverting cleanly on Esc/cancel, persisted + undoable).

### Milestone 8 — Completed: Gemini Helium Music Player Audit, Background Efficiency & Binary Size Diet
- [x] Run Gemini Helium subagent audits on `apps/musicplayer/`, `host/media.c`, and `export/` for fudging/shortcuts, missed reuse of existing platform libraries/utilities, semantic compression opportunities, and standalone binary symbol bloat (`nm --size-sort`).
- [x] Fix background/idle resource consumption in `export/main.c`, `host/audio.c`, and `host/backend_x11_gl.c` (true `event_driven` sleep via `backend_wait_events()`, lazy `audio_init()`, verified `0.000%` idle CPU & `8.79 MB` RSS).
- [x] Apply semantic compression (`include/base.h` reuse, contiguous paint-remove range, shared sort/toggle/modal/crop helpers) and binary-size reductions (`600 KB` → `444 KB` on disk, `6.10 MB` → `1.28 MB` BSS).

### Milestone 9 — Completed: Native Windows Standalone Build (`make export-win`)
- [x] Implement Win32 platform layer (`host/os_win32.c`: UTF-8↔UTF-16 filesystem/dirs, SRWLOCK/CONDITION_VARIABLE/CreateThread/async worker, QPC clock) and Win32/WGL/WASAPI backend (`host/backend_win32_gl.c` + WASAPI shared-mode `AudioStream` in `host/audio.c` + UTF-16 `_w` file opening in `third_party/audio/codecs_impl.c`).
- [x] Cross-compile zero-dependency `459 KB` `bin/musicplayer-standalone.exe` via `make export-win APP=musicplayer` (`x86_64-w64-mingw32-gcc`, links only built-in Windows system DLLs, verified under `wine64`).

### Milestone 10 — Completed: Shared Keymap/Action Engine, YouTube Hotkeys, Scrollbars, MusicPlayer Polish & Exe Icon
- [x] Promote the declarative `(trigger, require_ctx, forbid_ctx) -> (verb, placement, arg)` keymap matcher & shortcut formatter from `apps/managerc/keymap.h` into a shared platform header (`include/fastc_keymap.h`), adding `ui_has_text_focus()` in `host/ui.c` to distinguish active text inputs from button clicks across both ManagerC and Music Player.
- [x] Migrate Music Player (`apps/musicplayer/app.c`) onto the shared keymap/action system with YouTube-style playback hotkeys (`Space`/`K` play/pause, `J`/`L` ±10s, `Left`/`Right` ±5s, `Up`/`Down` volume ±5%, `M` mute, `0`–`9` jump to 0%–90%, `Shift+N`/`Shift+P` next/prev track) and auto-generated Command Palette shortcut hints.
- [x] Add context-aware `Home` / `End` / `PageUp` / `PageDown` scrolling for long Music & Playlist lists (targeting the hovered or last-active list, resolving the old `Home`-to-start conflict via `0`).
- [x] Promote interactive scrollbars (only shown when overflowing, with thumb drag & track click) into a shared UI helper and place them on the right edge of each Music Player list (`Music rows | scrollbar | gap | + gutter | split` and `Playlist rows | scrollbar`) with zero interference against the splitter and `+`/`×` transfer gutters.
- [x] Music Player UI polish: audit & harmonize font sizing across all chrome/rows/controls, make the entire song row clickable across all columns (Name, Modified, Duration), and keep hovered playing tracks distinctly green instead of overridden by plain hover highlight.
- [x] Embed a crisp vector-rendered application icon into `bin/musicplayer-standalone.exe` (Win32 `.ico` + `.rc` resource via `windres` + `WM_SETICON`) and Linux X11 `_NET_WM_ICON`.

### Milestone 11 — Completed: Native Direct3D 11 Backend, HiDPI/SDF Polish, OS Audio/Scroll, Taskbar Controls & Seamless Playback
- [x] Replace Windows WGL OpenGL with a native **Direct3D 11** backend (`host/backend_win32_d3d11.c`: HLSL SM 4.0 instanced SDF + quad pipelines, runtime load & unload of `d3dcompiler_47.dll`, lazy memory-mapped Windows system fonts with EM-to-pixel scaling & cap-height baseline alignment, ~6 Hz playback pacing and 0 Hz minimized GPU idle).
- [x] Upgrade vector icon rendering (`host/backend_x11_icons.h`) with an 8×8 supersampled pixel-aligned SDF rasterizer and add native Per-Monitor HiDPI scaling on Windows (`WM_DPICHANGED`) and Linux X11 (`Xft.dpi` / `FASTC_DPI_SCALE`).
- [x] Upgrade audio & scrolling ergonomics: perceptual cubic volume curve with smooth gain ramp (`host/media.c`), event-driven WASAPI with `FILE_SHARE_DELETE` and resampler seam fix (`host/audio.c`, `third_party/audio/codecs_impl.c`), and smooth sub-pixel scrolling respecting OS system scroll speed (`os_system_scroll_lines`) across Music Player and ManagerC.
- [x] Music Player UX & OS integration: seamless playlist/library playback transitions, unified playback Undo/Redo, auto-scroll to active track, framed neutral transport buttons, modal backdrop-click dismissal (Command Palette & Folder Picker), OS media keys (`KEY_MEDIA_*`), Windows `ITaskbarList3` taskbar thumbnail preview controls (`Prev`, `Play/Pause`, `Next`, active even when minimized via `backend_sync_window()`), and seeded/synced shuffle `Next`/`Prev`.

### Milestone 12 — Completed: Auto-Updater Research & Architecture
- [x] Audit original `/home/munashe/Projects/ManagerC` auto-updating system.
- [x] Research modern & uncommon update mechanisms online (Sparkle/Velopack/TUF, `bsdiff`/`Courgette`/`zstd --patch-from`, advanced rsync-family & CDC HTTP range protocols like `zsync`/`casync`/`desync`/`FastCDC`, atomic Linux `rename`+`execv` vs Windows rename-running-`.exe`) and produce `docs/AUTO_UPDATER_RESEARCH.md`.

### Milestone 13 — Completed: Auto-Updater & Self-Hosted Update Server Implementation
- [x] Implement the signed, atomic, delta-capable auto-updater (`third_party/updater/` Monocypher 4.0.3 Ed25519 + SHA-256 + single-file `zstddeclib.c`, dynamic `WinHTTP` / `dlopen(libcurl)` in `host/os_*.c`, TUF-lite `host/updater.c` with `zstd --patch-from` deltas, atomic swap, direct relaunch, and 2-attempt crash-loop auto-rollback + quarantine) as an optional platform module wired into `apps/musicplayer` (`bin/musicplayer.exe` + Linux standalone) and `apps/managerc` (`bin/fastc`).
- [x] Build the self-hosted HTTP/1.1 update server & Ed25519 release publisher (`host/update_server.c`, `bin/fc_update_server`, `bin/fc_release`, and ManagerC `plugins/update_server/` panel with configurable port persisted in `.server.conf`, per-user revocable keys/telemetry, HTTPS→HTTP→GitHub fallback, and relative-URL manifests so personal IPs/ports/keys are never committed), verified end-to-end by `make test-updater`.

### Milestone 14 — Old World–Style Immediate-Mode Rich Tooltips
- [ ] Add an immediate-mode C rich-flow builder (`ui_rich_*` emitting binary `RichSpan[]` — text, styled spans, inline vector icons, `DRAW_IMAGE` textures, custom draws, and `TargetRef` links) in `host/ui.c` + `host/backend_x11_gl.c` (no string markup DSL).
- [ ] Add mouse-wheel scrolling for tall tooltips (linter violations, git diffs, decision details).
- [ ] Add Old World–style tooltip pinning/stacking (lock-in-place via hover delay / middle-click / hotkey so cursor can enter, scroll, hover `TargetRef` links for nested child tooltips via `ViewerCap`, click/middle-click links via `action_dispatch`, and pop layers with `Esc`).
- [ ] Support promoting a pinned tooltip into a persistent floating panel or window/tab (`ACT_OPEN` + `PLACE_FLOATING` / `PLACE_NEW_TAB`).

### Milestone 15 — Performance Observability Plugins (Perf Trend Graph + Spall Viewer)
- [ ] **15A. Multi-Run Perf Trend Graph plugin:** Automatically archive compact per-zone/per-frame traces from the canonical `gate:perf` battery (`make test-all` / `make gate`), and visualize the last N runs as an unfilled overlaid multi-trace line graph where recency maps to Oklab luminance (newest in near-white, older runs fading out).
- [ ] **15B. Native Spall Trace Viewer plugin:** Native C flamegraph & spike-table viewer plugin in ManagerC backed by our zero-dep Spall v3 parser (`tools/prof_dump.c`), registering `extensions=".spall"` via `ViewerCap`.

### Milestone 16 — Completed: UI/Theme Unification Sweep & Applet Preview Cleanup
- [x] **Dead / Legacy UI & Theming Audit:** Swept remaining legacy/unmigrated UI surfaces onto `include/fastc_widgets.h` + mutable `UITheme`, propagating `FrameOutput.theme_id` across Host/Guest IPC so Host overlays (`render_launcher`, `render_crash_overlay`, `render_clang_badge`, `render_host_update_pill`, tooltips, and canvas clears on X11 & Win32/D3D11), ManagerC's global Options (`[ui] theme` live-preview dropdown + INI sync), panel chrome styles, confirm modal (`ui_modal_begin`/`end`), picker, palette, source/diff/table/decisions/miller views, and all plugins (`treemap`, `hotspots`, `graph`, `recorder`, `host_control`, `applet_preview`, `update_server`) follow all 4 `UITheme` presets cleanly.
- [x] **Applet Preview Window UI/UX Cleanup Pass:** Cleaned up `plugins/applet_preview/app.c` + `host/plugins.c` with theme isolation across embedded previews, compact icon-button header chrome (`ui_icon_button`/`ui_separator_v`), always-visible `ui_toast_bar` stale-compile error banner, 1px live focus hairline + bottom viewport/gen status strip, and a scrollable Tufte applet catalog.

---

## Completed Infrastructure Refactors
- [x] Zero-copy read-only `memfd` page-swapped `ProjectView` (`meta` + `tree` pools via `SCM_RIGHTS` + `MAP_FIXED` + `FALLOC_FL_PUNCH_HOLE`).
- [x] Multi-threaded-by-default SPMD lane pool (`host/lanes.c`) and two-phase non-blocking project metric scanner.
- [x] Compiled `-O2` trapping bounds-checked kernels (`host/text_ops.c`, `host/treemap_ops.c`) and `SIGILL` crash handling.
- [x] Per-frame 8-slot project command queue (`GuestShared`) and shared UTF-8 modal line editor (`apps/managerc/modal_input.h`).
