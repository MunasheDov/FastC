# FastC & ManagerC — High-ROI Roadmap TODO

Prioritized roadmap items deferred while we upgrade UI visual quality and text rendering first.

## 0. Current Priority: UI Look & Feel + Text Rendering (Dear ImGui → raddbg Quality)
- [ ] Upgrade text rendering pipeline (evaluate FreeType hinted/subpixel vs. `stbtt_PackFontRange` oversampled + gamma-correct alpha vs. Slug/MSDF; add kerning, proper baseline/vertical centering, UTF-8 glyphs, and better UI/mono fonts).
- [ ] Upgrade UI styling & rendering primitives (subtle rounded corners, crisp 1px borders, Oklab-harmonized elevation/surfaces, smooth hover/focus/active states, proper vertical text centering, clean scrollbars, icon glyphs / chevrons / close crosses, and crisp drop shadows on floating menus/modals).
- [ ] Polish ManagerC chrome & Tufte data-display hierarchy (cohesive spacing, aligned toolbar controls, crisp breadcrumb/tab geometry, clean empty/readout strips).

## 1. ManagerC Git History & Activity/Diff Color Lenses
- [ ] Host-owned, revision-bound Git metadata service (`host/git.c` or extension): churn/heat, recency/age, uncommitted working-tree diff status, and author ownership.
- [ ] Plug Git lenses into ManagerC's live-preview `Color` dropdown (`File type` | `Directory` | `Activity heat` | `Recency` | `Git diff`) using `include/oklab.h`.
- [ ] Persist per-project treemap preferences (hidden relative paths, `Bins: On/Off`, `Folders: On/Off`, `Metric`, `Color`) in `host/project_store.c`.
- [ ] Raise or paginate `PROJECT_TREE_MAX` so large repos (e.g., Unity projects like `Ramshackle`) don't hit the 2,048-node cap.

## 2. Typed Command Palette & Action Replay
- [ ] `Ctrl+Shift+P` command palette discovering typed commands from descriptors (hide/show filters, zoom targets, metric/color switches, source toggle, file jump).
- [ ] Emit the same recorded typed actions from hotkeys, clicks, and palette choices for deterministic replay and agent ergonomics.

## 3. Multi-Plugin Runtime & Manifests
- [ ] Host multiple co-loaded plugins from a manifest (building on `ModuleDescriptor` ABI v2 + `plugins` command) with independent hot-reload, copy-out state reads, and typed inbox/outbox commands.
- [ ] Promote treemap, tokenizer, or git engine into independent plugins only where caching, failure isolation, or reload cost justifies it.

## 4. Remove Transitional `microui` Encoder & Enable Event-Driven ManagerC
- [ ] Replace `third_party/microui` as the intermediate draw command encoder in `host/ui.c` with a direct FastC pointer-free draw stream (removing the 256 KiB `MU_COMMANDLIST_SIZE` cap and legacy symbols).
- [ ] Opt `apps/managerc` into `app->window.event_driven = 1` for ~0% idle CPU while maintaining full VSync responsiveness on pointer motion/scrolling.

## 5. In-App Filetype Hue Editor & Config UX
- [ ] Inline UI to inspect/edit filetype Oklch hues and save directly to `.managerc_colors` or `~/.config/managerc/colors.conf`.
