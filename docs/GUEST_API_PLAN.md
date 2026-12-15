# Guest API and UI redesign plan

Status: proposed API, not implemented. The rewritten apps/demo is an executable-design target and intentionally will not build with the current host API.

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
- Use a substantial UIWidget description struct for layout, style, content, and interaction flags.
- Constructor-like helpers return prefilled descriptions for labels, buttons, rows, columns, and panels; authors can edit fields before submission.
- Keep computed geometry and retained interaction bookkeeping separate from descriptions.
- Support fixed, content-sized, percentage, and flexible sizing. Specify constraint resolution, overflow, and interaction/layout timing explicitly.
- Stable keys are separate from visible labels and scoped by parents.

Example target API:

```c
void draw(App *app, AppState *state) {
    UIWidget button = ui_button("Increment");
    button.width = ui_px(140);
    if (ui_add(app->ui, "increment", &button).clicked) {
        state->counter++;
    }
}
```

For the demo prototype, App exposes settings as app->window and app->text; ui_begin/ui_end establish parent scopes using the same editable descriptions. ui_labelf formats text into UI-owned frame storage. These spellings remain provisional. Submission copies descriptions and consumes/copies their text for the frame; stack-local descriptions must be safe.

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

## Immediate milestone
Save and commit this plan first. Then rewrite apps/demo against the proposed API without implementing compatibility shims or the new host API. Keep that rewrite visibly marked as intentionally non-building until the platform catches up.
