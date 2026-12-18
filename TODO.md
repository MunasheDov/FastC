# FastC & ManagerC — High-ROI Roadmap TODO

Prioritized roadmap items deferred while we upgrade UI visual quality and text rendering first.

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
- [x] Pair with programmatic headless verification gates (`make gate` / `scripts/verify_gates.py`): Spall latency budgets (`bin/prof_dump --budget` / `--budget-steady` / `--budget-avg`), `audit layout` (duplicate sibling keys, out-of-viewport widgets/text, opaque-occlusion-aware text overlaps), frame-1 visual-effect stale-frame detection (`dump layout hash`), async `clang` zero-error check, and `fastc redirects --check` + `.managerc_contracts` integrity validation.

## Completed Infrastructure Refactors
- [x] Zero-copy read-only `memfd` page-swapped `ProjectView` (`meta` + `tree` pools via `SCM_RIGHTS` + `MAP_FIXED` + `FALLOC_FL_PUNCH_HOLE`).
- [x] Multi-threaded-by-default SPMD lane pool (`host/lanes.c`) and two-phase non-blocking project metric scanner.
- [x] Compiled `-O2` trapping bounds-checked kernels (`host/text_ops.c`, `host/treemap_ops.c`) and `SIGILL` crash handling.
- [x] Per-frame 8-slot project command queue (`GuestShared`) and shared UTF-8 modal line editor (`apps/managerc/modal_input.h`).
