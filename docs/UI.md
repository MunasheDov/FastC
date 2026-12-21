# FastC UI guide

## Before any UI change

Run both commands from the repository root. Replace the example terms with the interaction you need.

```sh
find host/ui -type f
bin/reuse host/ui vlist scroll
```

Read the closest implementation **and a caller**, not just the header. For example, compare `ui_vlist_update` in `host/ui/vlist.c` with the SoundFont list in `apps/musicplayer/app.c`: the caller supplies geometry and drag state, disables list keys and uses the returned first row. Search call sites if the index misses a macro. Extend the owner rather than copying behavior into an app.

## Interaction map

Check `include/fastc.h` for primitives and `include/fastc_widgets.h` for composites. Under `host/ui/`:

| Owner | Interaction and caller responsibilities |
| --- | --- |
| `core_widgets.c` | Tree construction and snapshots. Use stable sibling keys and frame-local pointers. `ui_clicked` fires on press. |
| `core_controls.c` | Text editing and dropdown preview/commit/cancel. |
| `core_frame.c` | Frame lifecycle, input and undo. Use `key_down_or_repeat` for repeatable movement, not activation or dismissal. |
| `core_layout.c` / `core_draw.c` | Measurement and layout / text, overlays and draw emission. |
| `core_theme.c` | Presets, roles and shared theme defaults. |
| `common.c` | Use shared icon buttons, toggles and hairline separators. |
| `splitter.c` | Drag to resize a ratio or column width; double-click resets to the clamped default. Share drag mode with distinct nonzero IDs. |
| `modal.c` | Pair each successful `ui_modal_begin` with `ui_modal_end`. Honor the open flag on dismissal, including Escape. |
| `toast.c` | Handle action and dismissal separately; output flags reset each call. |
| `scrubber.c` | Distinguish hover position from edits. Drag or wheel changes the interactive fraction within 0–1. |
| `vlist.c` | Keep scroll state across frames. Render `[first_row, end_row)`; enable arrows, Home/End and page keys only for the intended list. |
| `palette.c` | Filter with the query, navigate matches with arrows or Tab/Shift+Tab, and handle the Enter result according to item type. |
| `keybind_sheet.c` | Supply shortcut entries and open state; keep the displayed bindings consistent with app input handling. |

For manual `AppState` edits call `undo_push` before mutation and `undo_commit` once per completed action. Check for built-in undo before adding another group. See [workflow](WORKFLOW.md) for clipboard, drawing and clipping.

## UI & data display style
- Use Edward Tufte's *The Visual Display of Quantitative Information* as the guiding inspiration for UI design and data display:
  - **Maximize data-ink ratio:** Spend pixels on real data, not decorative borders, heavy chrome, or chartjunk.
  - **Proportional integrity:** Areas, lengths, and scales must match the underlying quantities honestly (no distorted proportions).
  - **Direct labeling & layering:** Label data directly where readable instead of relying on detached legends; use subtle value/luminance contrast and hairline separation rather than loud boxes.
  - **High density, restrained color:** Favor muted neutral backgrounds with purposeful, low-saturation accents reserved for meaningful distinctions or active selection.
  - **Live-preview dropdowns:** Dropdowns must always update live — hovering (or keyboard-highlighting) an option immediately updates the display to preview what it will look like if selected, reverting cleanly on cancel/Esc.

## Verify the interaction

```sh
cmake --preset native
cmake --build build/native --target build_tests
ctest --preset native --no-tests=error -R '^test-(ui|widgets|sw-render)$'
```

Add regression coverage at the affected layer and run the affected app tests too. In a [headless session](AGENTS.md), start with `step 1; dump layout widgets`. Target a discovered key with `input click-widget <key>; step 1; dump state`. Check both commit and cancel, including keyboard and pointer paths where supported. Verify preview rollback and undo separately. Run `audit layout`, inspect rendering when pixels matter, and finish with `host_stop`. Run `make check` after edits and `make test-all` before handoff; style lint and repetition advisories are included.
