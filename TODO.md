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

## 3. Multi-Plugin Runtime & Manifests
- [ ] Host multiple co-loaded plugins from a manifest (building on `ModuleDescriptor` ABI v2 + `plugins` command) with independent hot-reload, copy-out state reads, and typed inbox/outbox commands.
- [ ] Promote treemap, tokenizer, or git engine into independent plugins only where caching, failure isolation, or reload cost justifies it.

## 4. Remove Transitional `microui` Encoder & Enable Event-Driven ManagerC
- [x] Replace `third_party/microui` as the intermediate draw command encoder in `host/ui.c` with a direct FastC pointer-free draw stream (`include/draw_stream.h`, removing `third_party/microui`, the 256 KiB `MU_COMMANDLIST_SIZE` cap, and legacy `SYM(mu_...)` symbols).
- [x] Opt `apps/managerc` into `app->window.event_driven = 1` for ~0% idle CPU while maintaining full VSync responsiveness on pointer motion/scrolling, drag inertia, and Host project polling.

## 5. In-App Filetype Hue Editor & Config UX
- [ ] Inline UI to inspect/edit filetype Oklch hues and save directly to `.managerc_colors` or `~/.config/managerc/colors.conf`.
