# Guest API and UI redesign plan

Identity decision (resolved): adopted Anton's [Hashless ImGui](HASHLESS_IMGUI.md) two-tree simultaneous-walk sibling matching with monotonic `UIHandle` lifetime IDs in `host/ui.c`. Drawing primitives remain independent of identity.

Status: first single-app implementation integrated. Demo, ControlPad, and Tetris use setup/draw and the new UI. The broader multi-plugin/shared-memory architecture in HOT_RELOAD_ARCHITECTURE.md is a separate future milestone, not implemented here.

## 1. State and ownership
- AppState is ordinary user-defined persistent data. Marshal supplies schema-driven migration, snapshots, inspection, and editing.
- AppSettings is host-defined persistent desired configuration, stored separately from AppState and exposed through App.
- App provides settings, input, timing, services, and UI access. Runtime pointers and UI caches are excluded from user-state migration.
- Generate schema/ABI adapters; authors do not write size/version exports or ordinary-field registration boilerplate. Verify Marshal's supported state shapes before promising migration guarantees.

## 2. Guest lifecycle
- Optional setup(App *, AppState *); draw(App *, AppState *) returns void.
- Host zero-initializes new user state, initializes UI/fonts, detects setting changes, and handles presentation and scheduling.
- Preserve user state and settings on reload; setup is not rerun automatically. Offer an optional reload hook.
- Start with continuous drawing; later add host-managed event-driven drawing without app-managed redraw counters.

## 3. Box-first UI core, widget-first ergonomics
- Replace microui incrementally with a keyed widget tree rebuilt each frame.
- Use a substantial editable UIWidget struct for layout, style, content, and interaction flags.
- Constructor-like builders take App * directly, create/retrieve keyed widgets in UI-owned storage, attach them to the current parent, and return prefilled UIWidget * pointers. No stack-local descriptions, ui_add submission, or app->ui plumbing in guest code.
- The host owns frame arenas, formatted-text storage, cleanup, and retained keyed interaction state. Authors neither allocate widgets nor reset arenas.
- Treat returned widget pointers as frame-scoped handles; never persist them in Marshal-managed AppState, regardless of internal caching.
- Keep computed geometry and retained interaction bookkeeping separate from author-editable settings. Fields may be edited after construction until layout resolution. Signals use previously resolved geometry; specify first-frame and resize behavior explicitly.
- Support fixed, content-sized, percentage, and flexible sizing. Specify constraint resolution, overflow, and interaction/layout timing explicitly.
- Stable keys are separate from visible labels and scoped by parents.
- Scoped defaults reduce repetitive widget setup: ui_push_size(app, width, height) applies to subsequently built widgets until ui_pop_size(app), restoring previous defaults. Explicit widget field edits override these defaults.
- ui_clicked(app, widget) is shorthand for ui_signal(app, widget).clicked. Builders still return editable pointers; simple button actions can inline construction without local variables.

Example target API:

```c
void draw(App *app, AppState *state) {
    UIWidget *button = ui_button(app, "increment", "Increment");
    button->width = ui_px(140);
    if (ui_signal(app, button).clicked) {
        state->counter++;
    }
}
```

For the demo prototype, App exposes settings as app->window and app->text. ui_column(app, key) and ui_row(app, key) return editable container pointers like other builders. ui_begin(app, container)/ui_end(app) explicitly establish parent scopes; scoped convenience macros can be added later. ui_label(app, key, format, ...) formats text into host-owned frame storage. All UI operations take App * directly (pure value helpers such as ui_px need no context). These spellings remain provisional.

## 4. Marshal tooling
- Present user state and separately described host settings together in inspection tools.
- Provide typed/schema-aware editing and snapshot restoration, with explicit validation hooks where necessary.
- Add generated inspector widgets later; reflected binding is optional, not required for ordinary UI code.
- Keep one-shot effects (audio, file operations) explicit rather than encoding them as sticky settings.

## 5. Migration and validation
- Maintain a pointer-free rendering command boundary for split mode.
- Build the new UI alongside microui temporarily; migrate demo, then Controlpad and Tetris.
- Test layout constraints, stable keys, focus/input, reload migration, snapshots, and settings application.
- Compare split/non-split screenshots and interaction behavior; preserve native/WASM export capability.
- Remove microui and FrameOutput plumbing after replacement coverage is verified.

## Implementation status and remaining work
- JIT generates state-size metadata; setup is optional, draw required. Legacy ABI remains supported internally. Native/WASM exports use a shared adapter.
- Marshal still accepts the existing restricted flat, pointer-free AppState schema; this change does not promise arbitrary pointer graphs. Settings use a separate fixed snapshot, not yet a generated Marshal settings inspector.
- `dump settings`, `set settings <field> <value>`, and eval's `App *app` expose and edit live settings (`window.title`, `window.size`, `window.event_driven`, `text.size`). Successful frames commit settings; snapshots carry them alongside AppState. Titles are copied into owned storage (255-byte limit).
- Optional `on_reload(App *, AppState *)` hook runs after hot-reload migration (not on initial setup or snapshot restore) and is advertised in `ModuleDescriptor` (`plugins` command). Apps can opt into host-managed event-driven drawing by setting `app->window.event_driven = 1`.
- UI uses Anton's hashless two-tree simultaneous-walk storage with monotonic `UIHandle` lifetimes (`host/ui.c`), emitting directly into FastC's growable pointer-free `DrawStream` (`include/draw_stream.h`). `third_party/microui`, the 256 KiB command-list cap, and all legacy `mu_*` widget/input bindings have been removed. FrameOutput is internal to guest code.
- UI limits: 1,023 authored widgets, 64 scopes, 64 KiB frame text; no rich textbox selection/IME or virtualization yet (ManagerC implements custom scrollable/selectable source panes). Text editing supports UTF-8 append/backspace. Editors apply changes during construction using matched prior-tree geometry; disabled state must be established in the preceding frame to suppress construction-time edits.
- ControlPad and Tetris retain core behavior but have simplified visual presentation; Tetris hold/next previews are text rather than miniature blocks.
- New API window-size requests apply in X11; browser canvas sizing remains browser-owned. Native exports build. WASM linking could not be validated locally because `wasm-ld` is not installed.
- Recovery now fails closed on incomplete replay/restore, malformed restore IPC, or history exhaustion (`history_gap`), preserves and directly tests previous input in snapshots, suppresses replay audio, and reports attempted/committed progress. See [RECOVERY_CONTRACT.md](RECOVERY_CONTRACT.md) for guarantees, test coverage, and remaining limits.
- Still deferred: multi-plugin concurrent runtime processes and restrictive sandboxing.
