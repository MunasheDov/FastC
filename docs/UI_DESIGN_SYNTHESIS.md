# ManagerC UI Research, Audit & Unified Design Synthesis (Milestone 5)

> **Goal:** Replace the accumulated mish-mash of UI patterns from Milestones 0–4 with one coherent, high-craft visual, widget, and interaction architecture — grounded in **EssenceOS**, **File Pilot**, **`raddbg`**, **web browsers**, **classic OSes (Plan 9/Acme, Oberon, BeOS/Haiku, NeXTSTEP, Ranger Miller columns)**, **Jef Raskin**, and **Edward Tufte** — before building Milestone 6 (Pinnable Tooltips) and Milestone 7 (Perf Plugins).

---

## 1. Research Synthesis: What Actually Works (and Why)

### 1.1 EssenceOS & Luigi (nakst)
- **Task-centric tabbed containers as a universal primitive:** Any view can live inside a tabbed container, split beside another, or float — no artificial divide between "documents" and "tools."
- **Single-strip compactness & progressive disclosure:** Keep primary surfaces uncluttered; tuck secondary controls into contextual popups that appear on demand and disappear immediately.
- **Direct access over deep hierarchies:** Frequent controls stay one click away; flat surfaces over nested modal dialogs.

### 1.2 File Pilot (Voidstar)
- **Clean, dense modern minimalism at native speed:** Strips away heavy OS ribbon chrome in favor of calm geometry, crisp component boundaries, restrained surfaces, and zero-latency response.
- **Context-aware breadcrumb address bar + "GoTo" Omnibar:** Shows exact location as interactive clickable path segments while keeping instant keyboard autocompletion (`GoTo` + Command Palette) at the center of navigation.
- **Split panes + browser-style tab drag-and-drop + built-in Inspector:** Tabs can be reordered, dragged between split panes, or detached; inspection happens in-place without spawning disconnected windows.
- **On-demand chrome & dual mouse/keyboard fluency:** Controls stay visually quiet until interacted with; buttons never fight the data for attention.

### 1.3 `raddbg` (Allen Webster & Ryan Fleury) — The Fat-Struct `UI_Box` Pipeline
- **One unified widget primitive (`UI_Box` fat struct + `UI_BoxFlags`):** Instead of rigid `UI_KIND_*` subclasses with special-cased rendering branches, *every* widget (panel, header, tab, button, checkbox, dropdown, slider, textbox, spacer) is the same fat struct configured by orthogonal behavior/draw flags and style properties through **one rendering & layout pipeline**.
- **"Everything is a View":** No hardcoded privileged sidebars outside the workspace layout system; every view/tool is a first-class citizen of the same pane/tab container tree.
- **Tonal hierarchy over loud boxes:** Controls inside headers and panels stay quiet at rest; importance is communicated via surface elevation, crisp hairlines, typography weight, and restrained accent — not uniform beveled boxes.

### 1.4 Web Browsers (Chrome, Firefox, Arc, Vivaldi)
- **Per-tab navigation history (`Back` / `Forward`):** History belongs to *each tab*, never one global stack that hijacks another pane.
- **Universal tab muscle memory:** `Ctrl+T`, `Ctrl+W`, `Ctrl+Shift+T` (reopen closed), `Ctrl+Tab`, `Ctrl+1..9`, middle-click to open in new tab, middle-click tab to close, drag to reorder / split-dock / tear off.
- **Omnibar as single intent hub:** Unifies location display, open-tab switching, file/folder jump, and `>` command dispatch.
- **Vertical pixel scarcity:** Widescreen monitors are wide and short — never stack 3–4 horizontal bars above data.

### 1.5 Classic & Spatial OSes (Plan 9/Acme, Oberon, BeOS/Haiku, NeXTSTEP, Ranger)
- **Plan 9 / Acme:** Direct manipulation on live text/paths without hunting through menus; small composable tools over one shared workspace model.
- **Oberon:** Radical structural simplicity and live hot-reloading directly inside the environment.
- **BeOS / Haiku:** UI responsiveness as an absolute invariant; native tab-stacking on frames.
- **NeXTSTEP / Ranger (Miller Columns):** Spatial hierarchy at a glance (`[Parent | Current | Child/Preview]`) with effortless left/right keyboard traversal — great for exploring deep trees, though horizontally expensive if permanently pinned open.

### 1.6 Jef Raskin (*The Humane Interface*) & Edward Tufte (*VDQI* / *Envisioning Information*)
- **Zero invisible modes (Raskin):** Kill hidden boolean states like `source_focus` (toggled by bare `Tab`). Focus must be visually unmistakable and driven strictly by `active_pane` / active widget.
- **Maximize data-ink ratio & Layering/Separation (Tufte):** Erase decorative bevels, double borders, double headers, and double footers. Use restrained Oklab luminance steps and single 1px hairlines so chrome recedes and data (treemap tiles, diffs, code, graphs) comes forward.
- **Direct labeling & Small Multiples (Tufte):** Side-by-side panes with consistent minimal framing let the eye compare files/lenses directly without visual clutter.

---

## 2. Honest Audit of ManagerC's Current UI (What's Broken Today)

1. **`host/ui.c` is only *half* a fat-struct pipeline:**
   - Still relies on `UIKind` special-case branches in `draw_widget_text()` and `fastc_end()` (`UI_KIND_DROPDOWN`, `UI_KIND_TEXTBOX`, `UI_KIND_BUTTON`).
   - `ui_checkbox` literally prints ASCII `"[x] Label"` / `"[ ] Label"` instead of rendering a real vector checkbox!
   - Missing per-widget unified style properties (`bg_hot`, `bg_active`, `border_hot`, `pad_x`/`pad_y`, semantic role/emphasis, `UI_CHECKED` draw flag) — forcing app code to hack raw `background = ACTIVE_BG` onto buttons.
2. **Bad toggle buttons & conflicting blue `Open` button:**
   - `Open Ctrl+O` uses `ACTIVE_BG` blue (`action(..., 1, ...)`), the exact same blue used for active toggles (`Source: On`, `Inbox`, `Options`, `Bins: Off`, `Folders: Off`). Users cannot tell an *important action* from a *boolean state toggled ON*.
   - Boolean filters (`Bins: On/Off`, `Folders: On/Off`, `All files`, `Log/Linear`) are disguised as text-changing toggle buttons instead of clear **labeled checkboxes** (`[✓] Folders`, `[✓] Binaries`, `[✓] All files`) or clean segmented selectors.
3. **Panel chrome still looks clunky:**
   - **Clashing controls inside headers:** Even with the new Oklab header tint, every button inside the header still wears a chunky `EDGE_BG` box with `UI_RAISED` bright top bevel + chamfered border — looking like gray bricks bolted onto a tinted strip.
   - **Border stacking:** `SEAM_BG` gap + `leaf_box` 1px frame border + `hdr` 1px bottom rule + `UI_RAISED` button borders + canvas padding create busy double/triple seams at every junction.
   - **Three clashing color dialects:** Hardcoded sRGB in `host/ui.c`, copied sRGB tables in `app.c` & `plugins/treemap/app.c`, and Oklab in `panel_chrome.h`.
4. **Stacked horizontal chrome & double footer:**
   - Up to **126px** stacked above content (`36px` top bar + `26px` tab strip + `32px` header + `32px` legacy plugin `gr_bar`/`hs_bar`).
   - **50px double footer** (`tm_readout` directly on top of global `footer`).
5. **Unclear file-navigation & location semantics:**
   - Hardcoded 280px left `Files` lister sits permanently outside the pane tree even though Treemap + Quick-Jump already navigate the repo, AND `Files` is duplicated as a pane view.
   - Global singleton `v->selected` / `v->diff_target` prevents two side-by-side Source/Diff panes from showing two different files simultaneously.
   - Global `st->nav_hist[32]` instead of per-tab navigation history.
6. **Fragmented modals & invisible `source_focus` mode:**
   - Three separate modals (`Ctrl+P`, `Ctrl+Shift+P`, `Ctrl+O`) + Source-only `Ctrl+F` + invisible `source_focus` boolean.

---

## 3. Core Architectural & Design Pillars

### Pillar 1 — True Unified Fat-Struct Widget Pipeline (`host/ui.c` + `include/fastc.h`)
Upgrade `UIWidget` into a genuine **`raddbg`-style `UI_Box` fat struct** where *every* widget goes through ONE uniform layout, interaction, and rendering pipeline configured by flags + properties (while keeping ergonomic helpers `ui_box`, `ui_button`, `ui_checkbox`, `ui_dropdown`, `ui_slider`, `ui_row`, `ui_column`):

- **Unified orthogonal flags (`UIFlags`):**
  - Layout: `UI_LAYOUT_ROW`, `UI_FLOATING`, `UI_POPUP`, `UI_PASS_THROUGH`
  - Visuals: `UI_DRAW_BACKGROUND`, `UI_DRAW_BORDER`, `UI_DRAW_SHADOW`, `UI_DRAW_CHECKBOX`, `UI_DRAW_HOT_EFFECTS`, `UI_DRAW_ACTIVE_EFFECTS`, `UI_RAISED`, `UI_SUNKEN`
  - State/Text: `UI_INTERACTIVE`, `UI_DISABLED`, `UI_CHECKED`, `UI_BOLD`, `UI_MONO`, `UI_ELLIPSIS`, `UI_ALIGN_LEFT`, `UI_ALIGN_CENTER`
- **Unified per-widget style fields (all optional — zero means derive from `UITheme`):**
  - `DrawColor bg, bg_hot, bg_active;`
  - `DrawColor border, border_hot;`
  - `DrawColor color, icon_color;`
  - `f32 pad_x, pad_y, gap, radius;` (separate horizontal/vertical padding!)
  - `u8 role;` (`UI_ROLE_DEFAULT`, `UI_ROLE_QUIET`, `UI_ROLE_SECONDARY`, `UI_ROLE_PRIMARY`, `UI_ROLE_DANGER`, `UI_ROLE_SUBTLE_SURFACE`)
- **Real Vector Labeled Checkboxes (`ui_checkbox`):**
  - Renders a crisp 14×14 rounded-2px box with 1px hairline border; when checked (`UI_CHECKED`), fills with subtle muted accent and draws `UI_ICON_CHECK` centered, followed by crisp left-aligned label text (`[✓] Folders`, `[✓] Binaries`, `[✓] All files`). Zero ASCII `"[x]"` and zero blue toggle-button confusion!
- **Shared Oklab `UITheme` on `App` / `HostAPI`:**
  - Single palette source of truth shared by `host/ui.c`, ManagerC shell, and all auxiliary plugins (zero duplicated `TM_CHROME_BG` / `EDGE_BG` tables).

### Pillar 2 — Button Importance Hierarchy (File Pilot + `raddbg` Inspired, Zero Blue Conflict)
Strictly separate **action importance** from **boolean state** and **view-open status**:

| Control Type | Visual Treatment at Rest | Hover / Active Treatment | Where Used |
| :--- | :--- | :--- | :--- |
| **Quiet / Ghost Action** (`UI_ROLE_QUIET`) | Transparent background, **zero border**, muted-to-standard ink (`L ≈ 0.72`). | Soft rounded neutral fill (`L + 0.06`), bright ink (`L ≈ 0.94`), optional whisper hairline. | Pane header icons (`+`, `Float`, `Split`, `Close`, `‹`, `›`), secondary toolbar controls (`Options`, `Recent`). |
| **Standard / Secondary Action** (`UI_ROLE_SECONDARY`) | Subtle elevated neutral fill (`L + 0.04`), crisp 1px neutral hairline (`L + 0.14`), crisp ink (`L ≈ 0.88`). **Never blue.** | Slightly brighter fill + crisp hairline lift (`L + 0.22`). | `Open` in top bar, dropdown triggers (`Color`, `Metric`, `View`), modal `Cancel`/`Reset`. |
| **Primary / Commit Action** (`UI_ROLE_PRIMARY`) | High-clarity **luminance + restrained accent** — e.g. crisp light-tinted border + subtle elevated slate-blue or warm-ivory pill reserved *exclusively* for the single primary commit action in a modal/dialog (never sitting permanently blue on the main toolbar!). | Subtle luminance boost on hover, crisp press depression. | Confirm/Open inside Project Picker modal, `Lock Contract`, `Start Recording`. |
| **Labeled Checkbox** (`ui_checkbox`) | Quiet transparent row with crisp 14×14 square box (`1px` hairline) + label. Checked state fills the small 14×14 square only (high signal, minimal visual area!). | Box hairline brightens + subtle row hover tint. | `[✓] Folders`, `[✓] Binaries`, `[✓] All files`, Options booleans. |
| **Segmented Selector** | Connected pill/bar of 2–3 mutually exclusive choices; active segment gets clean elevated surface + crisp text (`Log | Linear`), zero neon blue. | Hover tint on inactive segment. | `Log | Linear`, `Y: Churn | Coupling`, panel chrome quick-switch. |
| **Status / Notification Pill** | Quiet text/badge (`Inbox`) at rest; when pending > 0, shows a small restrained amber/coral count dot/pill (`Inbox · 6`) instead of lighting the whole button solid blue. | Soft neutral hover fill. | `Inbox (6)`, `● REC 00:12`. |

### Pillar 3 — Panel Chrome Workshop (Why It Failed & How to Make It Look Great)
Fixing the exact visual flaws in the current panel chrome:
1. **Kill chunky button bricks inside headers:** Switching header controls (`‹`, `›`, `+`, `Float`, `Split`, `Close`) to `UI_ROLE_QUIET` (transparent & borderless at rest, soft rounded hover pill) immediately transforms headers from "cluttered Win98 toolbar" into calm, File Pilot / EssenceOS precision.
2. **Single-seam geometry (zero double borders!):**
   - Inactive panes share a single 1px hairline seam (`SEAM_BG` / `L = 0.28`) — NO extra 1px box border stacked next to a 1px splitter gap!
   - The **active pane** distinguishes itself cleanly without shifting layout:
     - **Style A (`Tonal Lift`, File Pilot / EssenceOS inspired):** Quiet deeper inactive header (`L = 0.20`), gently lifted active header (`L = 0.255`) with brighter header typography, crisp 1px focus hairline drawn *on* the seam (not adding an extra double line!), and fused active tab.
     - **Style B (`Oklab Wrapper`, treemap-directory inspired):** Subtle low-chroma Oklab header tint (`L = 0.27, C = 0.022, H = 246°` — calmer chroma than current `0.032`!) + crisp 1px tinted focus border *replacing* (not doubling) the outer seam, paired with quiet borderless controls inside.
     - **Style C (`Minimal Hairline`, Tufte maximum data-ink):** Identical quiet dark surface across all headers, distinguished *solely* by typography luminance + a crisp 1px active focus top-edge or subtle active tab indicator.
3. **Zero double-headers & zero double-footers:**
   - Migrate `graph`, `hotspots`, and `recorder` to `plugin_draw_header`.
   - Collapse Treemap's 26px `tm_readout` into the single 24px bottom status bar (reclaiming 26px of vertical canvas!).

### Pillar 4 — Unified View URI Architecture + Verb/Noun Dispatch (`raddbg` + Browser + Plan 9 Synthesis)
> **The unifying backbone:** Every tab/panel owns a single addressable **View URI** (`scheme://path?query#fragment`) plus a **per-tab URI history stack**. Every interaction in the app—clicking a tile, clicking a file, peeking a decision, switching a view, promoting a tooltip, or running a command—reduces to **one Verb acting on one URI Noun**. All UI verbs (splits, split-ratio drags, floating/docking, tabs, URI navigation, lens/filter toggles, AND Decisions triage) participate in one unified `Ctrl+Z` / `Ctrl+Y` undo timeline.

#### 4.1 View URI Grammar & Examples
A View URI uniquely describes *what a tab is displaying*:
- `treemap://apps/managerc?color=git_diff&metric=lines` — Treemap zoomed to `apps/managerc` with lens & metric.
- `source://host/ui.c#L142` — Source viewer at `host/ui.c`, line 142.
- `diff://host/ui.c?scope=working` (or `diff://*?scope=working`, or `diff://host/ui.c?base=<ref>`) — Diff viewer (works for git diffs *and* custom/in-house diffs since the scheme + query specify what is compared, not git-specific plumbing).
- `table://apps/managerc?sort=fan_in&desc=1` — Metrics table scoped to `apps/managerc`.
- `miller://apps/managerc` — On-demand Ranger-style 3-column browser rooted/focused at `apps/managerc`.
- `decisions://?scope=working&filter=pending` — Agent Decision Inbox.
- `graph://?style=layered&filter=own` / `hotspots://apps/managerc?y=coupling` / `recorder://` — Auxiliary view plugins (each plugin's name *is* its URI scheme; Milestone 7's `perf://` and `spall://` plug in automatically with zero shell glue!).

#### 4.2 What Collapses Into One Primitive (`tab_navigate` / `workspace_open_uri`)
1. **Direct clicks in Treemap (or any view):**
   - Left-click file in Git Diff lens -> `NAVIGATE(current_tab, "diff://host/ui.c")`
   - Left-click file in other lenses -> `NAVIGATE(current_tab, "source://host/ui.c")`
   - Middle-click file -> `OPEN_TAB(current_pane, "diff://host/ui.c")` (or `"source://..."`)
   - Ctrl+Click file -> `OPEN_SPLIT(current_pane, "...")`
   - Click folder -> `NAVIGATE(current_tab, "treemap://apps/managerc?color=...")`
   - **Decision `Peek` button obeys the exact same URI verb grammar as Treemap:**
     - Left-click `Peek` -> `NAVIGATE(current_tab, "source://<path>#L<line>")` (Back returns cleanly to Decisions).
     - Middle-click `Peek` (`UISignal.middle_clicked`) -> `OPEN_TAB(current_pane, "source://<path>#L<line>")`.
     - Shift+Click / Shift+Middle-click `Peek` -> `diff://<path>` (in-place / new tab).
     - Ctrl+Click `Peek` -> `OPEN_SPLIT(current_pane, "source://<path>#L<line>")`.
2. **Per-tab Back / Forward (`Alt+Left`, `Alt+Right`, Mouse Back/Forward):**
   - Literally steps backward/forward in **that tab's URI history stack**.
   - Navigating back from `diff://host/ui.c` pops the stack and restores `treemap://apps/managerc?color=git_diff&metric=lines` with its exact prior zoom and lens — never touching sibling panes or tabs!
3. **Switching views on a tab:**
   - Swaps the URI's **scheme** while preserving its **path** whenever compatible (`source://host/ui.c` ↔ `diff://host/ui.c`; `treemap://apps/managerc` ↔ `table://apps/managerc` ↔ `miller://apps/managerc`).
4. **Universal Plugin Navigation Contract (deleting ad-hoc plugin bridge enums!):**
   - Instead of every plugin inventing bespoke action structs (`TM_ACTION_ENTER_FILE`, `TM_ACTION_OPEN_DIFF_NEW_PANE`, `TM_ACTION_ZOOM_DIR`), any plugin simply emits a universal **`ViewNavRequest { verb: NAVIGATE | OPEN_TAB | OPEN_SPLIT | OPEN_FLOAT | BACK | FORWARD, uri: "..." }`**.
   - Every pane's `PluginPaneParams` receives the tab's active URI (parsed path/query/fragment), so plugins become pure, stateless-ish URI renderers + editors.
5. **Verb + Noun Command Palette / Omnibar (`raddbg`-style):**
   - Every **verb** in the app (navigation, pane/tab/window lifecycle, lens/filter changes, git/decision actions, plugin reloads) is a registered command descriptor in one unified table.
   - Every **noun** (any file, folder, open tab, view scheme, decision, or raw typed URI like `diff://host/ui.c`) is addressable from the same Omnibar.
   - Every action shows its exact canonical verb/shortcut and participates in one unified undoable dispatcher.
6. **Seamless bridge to Milestone 6 (Promotable Tooltips):**
   - A pinned tooltip inspecting a file, diff, or lint detail already carries a View URI — promoting it to a floating panel or tab is literally `OPEN_FLOAT(uri)` / `OPEN_TAB(uri)`.

#### 4.3 Compact Marshal-Safe Representation & Surface Visibility
To stay 100% flat POD and under Marshal's 256-byte inline field cap:
- A canonical parsed `ViewURI` is stored in compact SoA fields (`scheme: u8`, `node_idx: i32`, `path_hash: u64`, `line: i32`, `arg0/arg1: i32` for lens/metric/scope/sort) and formatted/parsed losslessly via `view_uri_format()` ↔ `view_uri_parse()`.
- **Visibility rule (Tufte restraint — power-user internal, clean GUI by default):** Raw View URIs (`diff://host/ui.c?scope=working`) are **NOT shown permanently in pane headers**. Normal pane headers show only clean human-readable titles and interactive path breadcrumbs (`FastC_DevTest / apps / managerc`, `ui.c`). Users only see or type raw URIs inside the **Command Palette / Omnibar** (or power-user copy/CLI actions); a normal user drives the entire app comfortably through the GUI alone while the Command Palette stays a searchable catalog of everything they can open or do.
- Paired with a **4-slot LRU multi-document & diff cache** in `ProjectView` (`host/project.c`), multiple panes/tabs displaying different `source://` or `diff://` URIs actually render independent files simultaneously with zero flicker.

#### 4.4 File Navigation Workshop (Replacing the Always-On File Lister)
With every tab driven internally by a View URI:
1. **Interactive Breadcrumb Path (0 permanent sidebar pixels, File Pilot style):**
   - Shows the tab's path as clean human-readable clickable segments (`FastC_DevTest / apps / managerc / app.c`); clicking a segment jumps there, clicking its sibling dropdown lists siblings at that level (Miller-column horizontal traversal in 0px!).
2. **On-Demand Miller Columns View (`miller://path`, Ranger / NeXTSTEP style):**
   - First-class 3-column view (`Parent | Current | Child / Live Preview`) with arrow/`hjkl` navigation; takes space *only* when opened as a tab or toggled pane (`Ctrl+B`), never permanently hogging 280px of the treemap.
3. **Unified Command Palette / Omnibar (`Ctrl+P` / `Ctrl+Shift+P`):**
   - Searchable catalog of every verb and noun in the app, and the one place where power users can also see, copy, or type raw View URIs directly.

#### 4.5 Universal Undo / Confirm Invariant (Zero Irreversible Surprises)
- **Strict Law:** Every user action—including all UI layout verbs (split, resize split, float, dock, move/resize floating pane, tab open/close/reorder, URI navigation) *and* project-state actions like **Decisions triage (`Accept`, `Lock`, `Redirect`, `Explain`, `Accept All`, `Mark Checkpoint`)**—must be undoable via the single unified `Ctrl+Z` / `Ctrl+Y` timeline.
- **Confirmation Dialog for Irreversible Actions:** Any action that genuinely cannot be undone (e.g., `Reset managerc.ini to defaults` or destructive external operations) **must present a clean confirmation dialog** (`MODAL_CONFIRM`, using `UI_ROLE_PRIMARY`/`UI_ROLE_DANGER` vs. `UI_ROLE_SECONDARY`) before executing.
- **Unified Undo Architecture for Decisions (Zero Separate Undo Stacks):**
  - `host/decisions.c` keeps a bounded in-memory transaction log (`DECISION_UNDO_MAX = 64`) of `(statuses, notes, checkpoint_sha)` keyed by monotonic `tx_id`.
  - When the user triages a decision or marks a checkpoint, ManagerC pushes `undo_push(&st->decision_tx)` -> increments `st->decision_tx` -> `undo_commit()` alongside sending the command.
  - Pressing `Ctrl+Z` / `Ctrl+Y` restores `st->decision_tx` in exact chronological order with splits, tabs, and treemap edits; ManagerC detects `st->decision_tx != v->decision_tx` and sends `decision-goto <tx_id>`, which atomically restores `decisions-<hash>.conf` and `.managerc_contracts`.

---

## 4. Phased Implementation Plan

### Phase 5A — Unified `UI_Box` Fat-Struct Widget Pipeline & Button/Checkbox Overhaul (`include/fastc.h`, `host/ui.c`, `apps/managerc/`)
- Upgrade `UIWidget` in `include/fastc.h` & `host/ui.c` to a unified fat-struct pipeline:
  - Orthogonal flags (`UI_LAYOUT_ROW`, `UI_DRAW_BORDER`, `UI_DRAW_CHECKBOX`, `UI_CHECKED`, `UI_DRAW_HOT_EFFECTS`, `UI_DRAW_ACTIVE_EFFECTS`), separate `pad_x`/`pad_y`, per-state `bg_hot`/`bg_active`/`border_hot`, and semantic `UIRole` (`QUIET`, `SECONDARY`, `PRIMARY`, `DANGER`).
  - Shared Oklab `UITheme` defaults so `host/ui.c`, shell, and plugins render identically.
  - Real crisp vector **labeled checkboxes** (`ui_checkbox`) replacing `"[x]"` ASCII text and all `"Bins: On"` / `"Folders: On"` / `"All files"` blue toggle buttons.
  - Fix the top-bar `Open` button (quiet/secondary neutral, zero blue conflict with active states) and replace `Inbox` blue toggle with a restrained notification pill.
  - Full unit test coverage in `tests/ui_test.c`.

### Phase 5B — Clean Panel Chrome Workshop, Zero Double-Headers & Single Status Bar (`apps/managerc/`)
- Redesign `panel_chrome.h` with **single-seam geometry** (no double borders) and quiet borderless-at-rest header controls (`Tonal Lift`, `Oklab Wrapper`, `Minimal Hairline`), live-switchable in Options.
- Migrate `plugins/graph`, `plugins/hotspots`, and `plugins/recorder` to `plugin_draw_header` (eliminating all internal plugin toolbar duplication).
- Merge Treemap's bottom readout into the single 24px global bottom status bar (reclaiming 26px).
- Kill invisible `source_focus` mode (keyboard routes strictly to `active_pane`).
- Clean up Options drawer (remove toggles duplicated in pane headers).

### Phase 5C — Unified `(view, path)` Location Semantics, Multi-Document Slots & File Navigation Workshop (`host/project.c`, `apps/managerc/`)
- Add 4-slot LRU document & diff cache in `ProjectView` (`host/project.c` + `include/project_view.h`) so side-by-side Source/Diff panes & tabs show independent files with zero flicker.
- Per-tab `(view, path)` Back/Forward history rings + universal mouse/keyboard verbs across all views.
- Workshop & implement chosen file navigation model:
  - Interactive breadcrumb segments with sibling dropdown popups (zero permanent chrome),
  - Ranger-style `Miller Columns` view (3-column `Parent | Current | Preview` with arrow/`hjkl` nav),
  - Remove (or make optional/off-by-default) the hardcoded left file lister outside the pane tree.

### Phase 5D — Cross-Pane Tab Drag, Drop-Zone Docking & Unified Omnibar (`apps/managerc/`)
- Cross-pane tab dragging with translucent Oklab edge drop-zones (move to tab bar / split-dock on edge / tear off to floating pane) + `Ctrl+Shift+T` reopen closed tab.
- Unified Omnibar (`Ctrl+P` tabs+files, `>` commands, `@` projects) replacing fragmented modals.

---

## 5. Open Questions to Workshop Before Starting Phase 5A

1. **Default startup layout (dropping the fixed file lister):**
   - Start with **full-bleed Treemap (no left file lister)** + interactive breadcrumb sibling dropdowns + `Ctrl+P` Omnibar + on-demand **Miller Columns** view/tab (`Ctrl+B` to toggle a docked Miller/Files pane)? Or do you want a different default?
2. **Location semantics (`(view, path)` per tab):**
   - Should switching a tab's view preserve its `path` (e.g. `Source(host/ui.c)` -> `Git Diff(host/ui.c)`, `Treemap(apps/managerc)` -> `Miller(apps/managerc)` / `Table(apps/managerc)`), and should each tab have its own independent Back/Forward history?
3. **Widget pipeline scope in Phase 5A:**
   - Good to start immediately with **Phase 5A** (upgrading `host/ui.c` to the unified `UI_Box`-style fat struct + real vector labeled checkboxes + `QUIET`/`SECONDARY`/`PRIMARY` button roles + fixing the blue `Open` & toggle buttons + clean single-seam panel chrome in 5B) so you can judge the look & feel live in your window right away before we finalize the file-navigation workshop in 5C?
