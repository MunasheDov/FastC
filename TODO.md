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

## 5. In-App Filetype Hue Editor & Config UX
- [ ] Inline UI to inspect/edit filetype Oklch hues and save directly to `.managerc_colors` or `~/.config/managerc/colors.conf`.

## 6. Completed: ManagerC Arbitrary Data Views (`raddbg`-Inspired Multi-Pane System)
- [x] Replace the fixed `[Files | Treemap | Source]` layout with a flat iterative SoA binary split tree (`apps/managerc/views.h`) and unified 32px pane headers with live-preview View switcher dropdowns so any pane can host a Treemap (including independent side-by-side Treemaps), virtualized Git Diff viewer (`apps/managerc/diff_view.h` backed by async Host `git diff`), sortable Metrics Table (`apps/managerc/table_view.h` backed by `-O2` iterative heapsort), Source view, or Files view.
- [x] Persist file metrics and `#include`/import target hashes to disk (`metrics-<hash>.bin`), compute in-project `fan_in`/`fan_out` coupling, and add the live-preview `Coupling` treemap color lens.

## 7. Formal Verification Note: Try CBMC on Pure `-O2` Kernels
- [ ] Evaluate `CBMC` (bounded model checking, `apt install cbmc`) as a `make verify` target for our pure, allocation-free, non-recursive `-O2` kernels (`host/text_ops.c`, `include/treemap.h`, `include/oklab.h`). Keep production C free of proof annotations by placing small symbolic harnesses in `tests/verify/` to prove absence of out-of-bounds accesses, NULL dereferences, signed overflows, and division by zero before ever considering removing `-fsanitize-trap=array-bounds,object-size`.

## Completed Infrastructure Refactors
- [x] Zero-copy read-only `memfd` page-swapped `ProjectView` (`meta` + `tree` pools via `SCM_RIGHTS` + `MAP_FIXED` + `FALLOC_FL_PUNCH_HOLE`).
- [x] Multi-threaded-by-default SPMD lane pool (`host/lanes.c`) and two-phase non-blocking project metric scanner.
- [x] Compiled `-O2` trapping bounds-checked kernels (`host/text_ops.c`, `host/treemap_ops.c`) and `SIGILL` crash handling.
- [x] Per-frame 8-slot project command queue (`GuestShared`) and shared UTF-8 modal line editor (`apps/managerc/modal_input.h`).
